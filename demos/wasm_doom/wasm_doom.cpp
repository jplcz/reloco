// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

/** @file wasm_doom.cpp
 * @brief Doom as a plugin: `wasm.hpp` runs it, and SDL 3 shows it and plays its sounds. Nothing of Doom is in reloco;
 * `play.py` gets it.
 *
 * What it shows: a module that nobody here compiled, and that has megabytes of somebody else's C in it, sees 10
 * functions and 20 MiB of memory, and nothing else of this program. It runs in pieces, so the window can be closed
 * while it is busy. It calculates without a register for floats, as it would in a kernel.
 *
 *     wasm_doom MODULE [FRAMES]        ends by itself after so many frames, for tests
 */

#include "../print.hpp"
#include "doom_sound.hpp"

#include <reloco/array.hpp>
#include <reloco/digest.hpp>
#include <reloco/expected.hpp>
#include <reloco/optional.hpp>
#include <reloco/span.hpp>
#include <reloco/string.hpp>
#include <reloco/string_view.hpp>
#include <reloco/vector.hpp>
#include <reloco/wasm.hpp>

#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <utility>

namespace {
namespace wasm = reloco::wasm;
using demo::complain;
using demo::say;
using reloco::span;
using reloco::string_view;

/** @brief The functions that the module asks for. */
enum : std::uint32_t { game_init, wad_sizes, read_wads, now, draw_frame, save_size, read_save, write_save, tell, warn };
constexpr reloco::array<wasm::host_function, 10> functions{{
    {"loading", "onGameInit", "ii>", game_init},
    {"loading", "wadSizes", "ii>", wad_sizes},
    {"loading", "readWads", "ii>", read_wads},
    {"runtimeControl", "timeInMilliseconds", ">I", now},
    {"ui", "drawFrame", "i>", draw_frame},
    {"gameSaving", "sizeOfSaveGame", "i>i", save_size},
    {"gameSaving", "readSaveGame", "ii>i", read_save},
    {"gameSaving", "writeSaveGame", "iii>i", write_save},
    {"console", "onInfoMessage", "ii>", tell},
    {"console", "onErrorMessage", "ii>", warn},
}};

/** @brief Which key of SDL is which constant of the module. All others are the characters on them. */
struct key_name {
  SDL_Keycode key{0};
  string_view name{};
};
constexpr reloco::array<key_name, 18> keys{{
    {SDLK_LEFT, "KEY_LEFTARROW"},
    {SDLK_RIGHT, "KEY_RIGHTARROW"},
    {SDLK_UP, "KEY_UPARROW"},
    {SDLK_DOWN, "KEY_DOWNARROW"},
    {SDLK_COMMA, "KEY_STRAFE_L"},
    {SDLK_PERIOD, "KEY_STRAFE_R"},
    {SDLK_LCTRL, "KEY_FIRE"},
    {SDLK_RCTRL, "KEY_FIRE"},
    {SDLK_SPACE, "KEY_USE"},
    {SDLK_LSHIFT, "KEY_SHIFT"},
    {SDLK_RSHIFT, "KEY_SHIFT"},
    {SDLK_TAB, "KEY_TAB"},
    {SDLK_ESCAPE, "KEY_ESCAPE"},
    {SDLK_RETURN, "KEY_ENTER"},
    {SDLK_KP_ENTER, "KEY_ENTER"},
    {SDLK_BACKSPACE, "KEY_BACKSPACE"},
    {SDLK_LALT, "KEY_ALT"},
    {SDLK_RALT, "KEY_ALT"},
}};

/**
 * @brief Version 0.1.0 of the module, as `play.py` changes it: it does not make its picture larger, which took 97 of
 * 100 steps and is nearly nothing for SDL, and its sound driver calls this program. Here is what that needs to know.
 */
struct known_module {
  static constexpr string_view sha256 = "2e1c8fcdeb6204996c611aaed643d8b94d79584b2744fb45485f2189bdd963e1";
  static constexpr std::uint32_t pixels = 4588256; // in its memory: the address of the pixels, 8 bits each
  static constexpr std::uint32_t colors = 4588272; // and 256 colors: blue, green, red, nothing
  static constexpr std::uint32_t width = 320;
  static constexpr std::uint32_t height = 200;
  static constexpr std::uint32_t effect_name = 4;  // what it knows of an effect: 9 bytes of name
  static constexpr std::uint32_t effect_link = 20; // and the address of another one, whose recording it uses
  static constexpr std::uint32_t effect_size = 48;
};

/** @brief What the sound driver in the module wants, instead of the number of a saved game. */
enum sound_call : std::uint32_t {
  start_effect = 0x100, ///< + the channel: the effect, volume | side << 8
  place_effect = 0x200, ///< the channel, volume | side << 8
  stop_effect,          ///< the channel
  ask_effect,           ///< the channel: is it still heard?
  load_song = 0x300,    ///< the address, the size
  play_song,            ///< the song, whether again and again
  stop_song,            ///<
  pause_song,           ///< 1 or 0
  set_music_volume,     ///< up to 127
};

/** @brief Whether @p digest is what @p hex says. */
[[nodiscard]] bool is(const reloco::sha256_digest &digest, string_view hex) noexcept {
  constexpr string_view digits = "0123456789abcdef";
  bool same = hex.size() == digest.size() * 2;
  for (std::size_t i = 0; same && i < digest.size(); ++i) {
    const auto b = std::to_integer<std::size_t>(digest[i]);
    same = hex[i * 2] == digits[b >> 4U] && hex[i * 2 + 1] == digits[b & 15U];
  }
  return same;
}

/** @brief A number of the plugin's memory. */
[[nodiscard]] std::uint32_t number_at(span<const std::byte> b) noexcept {
  std::uint32_t v = 0;
  for (std::size_t i = 4; i-- > 0;) {
    v = v << 8U | std::to_integer<std::uint32_t>(b[i]);
  }
  return v;
}

/** @brief The whole file @p name. */
[[nodiscard]] reloco::result<reloco::vector<std::byte>> file(const reloco::string &name) {
  reloco::vector<std::byte> out;
  RELOCO_UNSAFE("SDL gives `size` bytes, which are copied before they are freed") {
    std::size_t size = 0;
    void *const all = SDL_LoadFile(name.unsafe_c_str(), &size);
    if (all == nullptr) {
      return reloco::unexpected(reloco::error::not_found);
    }
    const auto copied = out.try_append(span<const std::byte>(static_cast<const std::byte *>(all), size));
    SDL_free(all);
    if (!copied) {
      return reloco::unexpected(copied.error());
    }
  }
  return out;
}

/** @brief Replaces a file by @p all: it is the old one or the new one, whatever happens. */
[[nodiscard]] bool write_file(const reloco::string &name, span<const std::byte> all) {
  reloco::string fresh;
  if (!fresh.try_append(name.view()) || !fresh.try_append(".new")) {
    return false;
  }
  RELOCO_UNSAFE("SDL writes `size` bytes, and the names end in NUL") {
    return SDL_SaveFile(fresh.unsafe_c_str(), all.data(), all.size()) &&
           SDL_RenamePath(fresh.unsafe_c_str(), name.unsafe_c_str());
  }
}

/** @brief What running Doom costs, as an average of each half second. F12 hides it. */
class metrics {
public:
  /** @brief The plugin was busy for so long, without the time that this program took to answer. */
  void ran(std::uint64_t nanoseconds) noexcept { busy_ += nanoseconds; }
  /** @brief One more picture. @p steps and @p memory are all that the plugin has taken until now. */
  void frame(std::uint64_t steps, std::size_t memory) noexcept {
    ++frames_;
    const std::uint64_t t = SDL_GetTicksNS();
    const std::uint64_t took = t - since_;
    if (took < 500'000'000U) {
      return;
    }
    const std::uint64_t done = steps - steps_;
    for (demo::line &l : lines_) {
      l.clear();
    }
    add(lines_[0], tenths(frames_ * 10'000'000'000U / took), " frames/s");
    add(lines_[1], tenths(busy_ / frames_ / 100'000U), " ms in WebAssembly per frame, ", busy_ * 100U / took, "%");
    add(lines_[2], tenths(done / frames_ / 100'000U), " M steps per frame");
    add(lines_[3], tenths(busy_ * 10U / std::max<std::uint64_t>(done, 1)), " ns per step, ",
        done * 1000U / std::max<std::uint64_t>(busy_, 1), " M steps/s");
    add(lines_[4], memory >> 20U, " MiB of memory");
    since_ = t;
    steps_ = steps;
    busy_ = 0;
    frames_ = 0;
  }
  void hide_or_show() noexcept { shown_ = !shown_; }
  /** @brief What to show: nothing if it is hidden. */
  [[nodiscard]] span<const demo::line> lines() const noexcept RELOCO_LIFETIMEBOUND {
    return shown_ && !lines_[0].empty() ? lines_.as_span() : span<const demo::line>();
  }

private:
  /** @brief A number with one digit after the point, which is given as ten times as much. */
  struct tenths {
    explicit tenths(std::uint64_t all) noexcept : value(all) {}
    std::uint64_t value;
  };
  static void put(demo::line &out, const tenths &t) noexcept {
    demo::put(out, t.value / 10U);
    demo::put(out, ".");
    demo::put(out, t.value % 10U);
  }
  template <typename T> static void put(demo::line &out, const T &part) noexcept { demo::put_part(out, part); }
  template <typename... Parts> static void add(demo::line &out, const Parts &...parts) noexcept {
    (put(out, parts), ...);
  }

  reloco::array<demo::line, 5> lines_{};
  std::uint64_t since_{0};
  std::uint64_t steps_{0}; // that it had taken then
  std::uint64_t busy_{0};
  std::uint64_t frames_{0};
  bool shown_{true};
};

/** @brief The window, and the picture in it. */
class RELOCO_OWNER screen {
public:
  screen() noexcept = default;
  screen(const screen &) = delete;
  screen &operator=(const screen &) = delete;
  ~screen() {
    RELOCO_UNSAFE("each is null or was made by open, and is used no more") {
      SDL_DestroyTexture(picture_);
      SDL_DestroyRenderer(renderer_);
      SDL_DestroyWindow(window_);
    }
  }
  /** @brief Opens the window. The pixels of Doom are a little higher than they are wide: the picture is 4:3. */
  [[nodiscard]] bool open() noexcept {
    RELOCO_UNSAFE("the addresses are of members, and the title is a literal") {
      return SDL_CreateWindowAndRenderer("Doom, in reloco's WebAssembly", 960, 720, SDL_WINDOW_RESIZABLE, &window_,
                                         &renderer_) &&
             SDL_SetRenderLogicalPresentation(renderer_, 640, 480, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    }
  }
  /** @brief Shows @p pixels: rows of @p width, 4 bytes each: blue, green, red, nothing. And @p lines over them. */
  [[nodiscard]] bool show(span<const std::byte> pixels, std::uint32_t width, std::uint32_t height,
                          span<const demo::line> lines) noexcept {
    if (width == 0 || width > 4096 || height == 0 || height > 4096 ||
        pixels.size() != std::size_t{width} * height * 4) {
      return false;
    }
    RELOCO_UNSAFE("open was good; the texture has the size of the picture, and SDL copies as many bytes") {
      if (width != width_ || height != height_) {
        SDL_DestroyTexture(picture_);
        picture_ = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_BGRX32, SDL_TEXTUREACCESS_STREAMING,
                                     static_cast<int>(width), static_cast<int>(height));
        if (picture_ == nullptr) {
          return false;
        }
        (void)SDL_SetTextureScaleMode(picture_, SDL_SCALEMODE_NEAREST);
        width_ = width;
        height_ = height;
      }
      return SDL_UpdateTexture(picture_, nullptr, pixels.data(), static_cast<int>(width * 4U)) &&
             SDL_RenderClear(renderer_) && SDL_RenderTexture(renderer_, picture_, nullptr, nullptr) && write(lines) &&
             SDL_RenderPresent(renderer_);
    }
  }

private:
  /** @brief Writes @p lines into the upper left corner, on a darker ground. */
  [[nodiscard]] bool write(span<const demo::line> lines) noexcept {
    constexpr std::size_t size = SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE;
    constexpr std::size_t height = size + 3U;
    std::size_t widest = 0;
    for (const demo::line &l : lines) {
      widest = std::max(widest, l.size());
    }
    if (widest == 0) {
      return true;
    }
    const SDL_FRect ground{4.0F, 4.0F, static_cast<float>(widest * size + 8U),
                           static_cast<float>(lines.size() * height + 5U)};
    bool good = true;
    RELOCO_UNSAFE("open was good; a line ends in NUL, and SDL copies what it is given") {
      good = SDL_SetRenderDrawBlendMode(renderer_, SDL_BLENDMODE_BLEND) &&
             SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 160) && SDL_RenderFillRect(renderer_, &ground) &&
             SDL_SetRenderDrawColor(renderer_, 255, 255, 255, 255);
      for (std::size_t i = 0; good && i < lines.size(); ++i) {
        good = SDL_RenderDebugText(renderer_, 8.0F, static_cast<float>(8U + i * height), lines[i].data());
      }
      good = SDL_SetRenderDrawColor(renderer_, 0, 0, 0, 255) && good; // for what is beside the picture
    }
    return good;
  }

  SDL_Window *window_{nullptr};
  SDL_Renderer *renderer_{nullptr};
  SDL_Texture *picture_{nullptr};
  std::uint32_t width_{0};
  std::uint32_t height_{0};
};

/** @brief What is heard. Without a device for sound, nothing is. */
class RELOCO_OWNER speaker {
public:
  speaker() noexcept = default;
  speaker(const speaker &) = delete;
  speaker &operator=(const speaker &) = delete;
  ~speaker() {
    RELOCO_UNSAFE("it is null or was made by open, and is used no more") { SDL_DestroyAudioStream(out_); }
  }
  void open() noexcept {
    RELOCO_UNSAFE("the description is copied") {
      static const SDL_AudioSpec how{SDL_AUDIO_S16, 2, static_cast<int>(demo::sound_rate)};
      out_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &how, nullptr, nullptr);
      if (out_ == nullptr || !SDL_ResumeAudioStreamDevice(out_)) {
        say("no sound: ", string_view(SDL_GetError()));
      }
    }
  }
  /** @brief Makes as much as is heard in the next 70 ms. To be called often. */
  void go_on() noexcept {
    RELOCO_UNSAFE("the stream is there, and copies the block") {
      while (out_ != nullptr && SDL_GetAudioStreamQueued(out_) < ahead) {
        const demo::sound_block b = all_.next();
        if (!SDL_PutAudioStreamData(out_, b.data(), static_cast<int>(b.size() * sizeof(std::int16_t)))) {
          break;
        }
      }
    }
  }

  /** @brief Does what the sound driver in @p i wants, and says what it gives back. */
  [[nodiscard]] std::int32_t answer(std::uint32_t what, wasm::instance &i) {
    const auto a = i.argument<std::uint32_t>(1);
    const auto b = i.argument<std::uint32_t>(2);
    switch (what) {
    case place_effect:
      all_.effects.place(a, b & 255U, b >> 8U);
      return 0;
    case stop_effect:
      all_.effects.stop(a);
      return 0;
    case ask_effect:
      return all_.effects.is_playing(a) ? 1 : 0;
    case load_song:
      song_.clear();
      if (const auto song = i.bytes(a, b); song && song_.try_append(*song)) {
        return 1;
      }
      return 0;
    case play_song:
      plays_ = true;
      repeats_ = b != 0;
      all_.music.start(demo::bytes(song_), repeats_);
      return 0;
    case stop_song:
      plays_ = false;
      all_.music.stop();
      return 0;
    case pause_song:
      all_.music.pause(a != 0);
      return 0;
    case set_music_volume:
      volume_ = a;
      all_.music.set_volume(a);
      return 0;
    default:
      if (what >= start_effect && what - start_effect < demo::effects::channels) {
        start(what - start_effect, a, b, i);
      }
      return static_cast<std::int32_t>(what & 255U);
    }
  }
  /** @brief Appends what plays to @p out, for a saved game: the song, whether it is repeated, and how loud it is. */
  [[nodiscard]] bool save(reloco::vector<std::byte> &out) const {
    return demo::put_u32(out, volume_) && demo::put_u32(out, plays_ ? repeats_ ? 2U : 1U : 0U) &&
           demo::put_u32(out, static_cast<std::uint32_t>(song_.size())) &&
           out.try_append(demo::bytes(song_)).has_value();
  }
  /** @brief Plays what `save` has written, the song from its beginning: gives what follows that in @p all. */
  [[nodiscard]] reloco::optional<demo::bytes> restore(demo::bytes all RELOCO_LIFETIMEBOUND) {
    const auto song = demo::part_of(all, 12, demo::u32_at(all, 8));
    if (!song) {
      return reloco::nullopt;
    }
    for (std::size_t k = 0; k < demo::effects::channels; ++k) {
      all_.effects.stop(k);
    }
    all_.music.stop();
    song_.clear();
    if (!song_.try_append(*song)) {
      return reloco::nullopt;
    }
    volume_ = demo::u32_at(all, 0);
    all_.music.set_volume(volume_);
    plays_ = demo::u32_at(all, 4) != 0;
    repeats_ = demo::u32_at(all, 4) == 2;
    if (plays_) {
      all_.music.start(demo::bytes(song_), repeats_);
    }
    return all.subspan(12U + song->size());
  }
  /** @brief Finds the data of the game in the memory of @p i. */
  void look(wasm::instance &i) {
    const auto wad = demo::find_wad(i.memory());
    const auto instruments =
        wad ? demo::find_lump(i.memory().subspan(*wad), "", "GENMIDI") : reloco::optional<demo::bytes>();
    wad_ = wad;
    if (!instruments || !all_.music.set_instruments(*instruments)) {
      say("no music: there are no instruments");
    }
  }

private:
  static constexpr int ahead = static_cast<int>(demo::sound_rate * 4U * 7U / 100U); // bytes

  void start(std::size_t channel, std::uint32_t effect, std::uint32_t how, wasm::instance &i) {
    auto all = i.bytes(effect, known_module::effect_size);
    if (all) {
      if (const std::uint32_t link = demo::u32_at(*all, known_module::effect_link); link != 0) {
        all = i.bytes(link, known_module::effect_size);
      }
    }
    if (!all || !wad_) {
      return;
    }
    string_view name = string_view::from_bytes(all->subspan(known_module::effect_name, 8));
    name = name.substr(0, std::min(name.find('\0'), name.size()));
    if (const auto lump = demo::find_lump(i.memory().subspan(*wad_), "DS", name)) {
      all_.effects.start(channel, *lump, how & 255U, how >> 8U);
    }
  }

  SDL_AudioStream *out_{nullptr};
  demo::sounds all_;
  reloco::vector<std::byte> song_;
  std::uint32_t volume_{127};
  bool plays_{false};
  bool repeats_{false};
  reloco::optional<std::size_t> wad_{};
};

/** @brief What this program does for the plugin. */
class RELOCO_OWNER host {
public:
  explicit host(bool is_known) noexcept : known_(is_known) {}

  [[nodiscard]] bool open() noexcept {
    if (known_) {
      speaker_.open();
    }
    return screen_.open();
  }
  [[nodiscard]] std::uint64_t frames() const noexcept { return frames_; }
  [[nodiscard]] metrics &costs() noexcept RELOCO_LIFETIMEBOUND { return metrics_; }

  /** @brief The time. Doom asks again and again until it is time for the next frame; it need not keep a processor busy.
   */
  [[nodiscard]] std::int64_t time() noexcept {
    speaker_.go_on();
    std::uint64_t t = SDL_GetTicks();
    if (t == last_) {
      SDL_Delay(1);
      t = SDL_GetTicks();
    }
    last_ = t;
    return static_cast<std::int64_t>(t);
  }

  /** @brief What the plugin thinks the time is. It must not go back, so it goes on from that of a saved game. */
  [[nodiscard]] std::int64_t game_time() noexcept { return time() + ahead_; }

  /** @brief Appends what this program knows, and the plugin does not, to @p out. */
  [[nodiscard]] bool save(reloco::vector<std::byte> &out) {
    const auto t = static_cast<std::uint64_t>(game_time());
    return demo::put_u32(out, static_cast<std::uint32_t>(t & 0xFFFFFFFFU)) &&
           demo::put_u32(out, static_cast<std::uint32_t>(t >> 32U)) && speaker_.save(out);
  }
  /** @brief Takes it back: gives what follows that in @p all. */
  [[nodiscard]] reloco::optional<demo::bytes> restore(demo::bytes all RELOCO_LIFETIMEBOUND) {
    if (all.size() < 20) {
      return reloco::nullopt;
    }
    const std::uint64_t t = demo::u32_at(all, 0) | std::uint64_t{demo::u32_at(all, 4)} << 32U;
    const auto rest = speaker_.restore(all.subspan(8));
    if (rest) {
      ahead_ = static_cast<std::int64_t>(t & 0xFFFFFFFFFFFFU) - time();
    }
    return rest;
  }

  /** @brief Answers one call; false ends the plugin. */
  [[nodiscard]] bool answer(std::uint32_t id, wasm::instance &i) {
    switch (id) {
    case game_init:
      width_ = i.argument<std::uint32_t>(0);
      height_ = i.argument<std::uint32_t>(1);
      if (known_) {
        speaker_.look(i);
      }
      return i.give().has_value();
    case now:
      return i.give(game_time()).has_value();
    case draw_frame:
      ++frames_;
      metrics_.frame(i.steps_taken(), i.memory().size());
      return (known_ ? show_small(i) : show_large(i)) && i.give().has_value();
    case tell:
    case warn:
      return print(i, id == warn) && i.give().has_value();
    case write_save:
      if (const auto what = i.argument<std::uint32_t>(0); known_ && what >= start_effect) {
        const std::int32_t back = speaker_.answer(what, i);
        return i.give(back).has_value();
      }
      [[fallthrough]];
    case save_size: // Doom's own menu finds no saved games: see `game::save`
    case read_save:
      return i.give(std::int32_t{0}).has_value();
    default: // it has its own data: the shareware episode
      return i.give().has_value();
    }
  }

private:
  [[nodiscard]] static bool print(wasm::instance &i, bool failure) noexcept {
    const auto text = i.bytes(i.argument<std::uint32_t>(0), i.argument<std::uint32_t>(1));
    if (!text) {
      return false; // it is not in its memory
    }
    string_view line = string_view::from_bytes(*text);
    while (!line.empty() && line[line.size() - 1U] == '\n') {
      line = line.substr(0, line.size() - 1U);
    }
    if (failure) {
      complain("doom: ", line);
    } else {
      say("doom: ", line);
    }
    return true;
  }
  /** @brief Shows the picture that the plugin made. */
  [[nodiscard]] bool show_large(wasm::instance &i) noexcept {
    const auto size = std::uint64_t{width_} * height_ * 4U;
    const auto pixels = size <= 1U << 26U ? i.bytes(i.argument<std::uint32_t>(0), static_cast<std::uint32_t>(size))
                                          : reloco::unexpected(reloco::error::out_of_range);
    return pixels && screen_.show(*pixels, width_, height_, metrics_.lines());
  }
  /** @brief Shows the picture of 8 bits for each pixel; see `known_module`. */
  [[nodiscard]] bool show_small(wasm::instance &i) noexcept {
    const auto at = i.bytes(known_module::pixels, 4);
    if (!at) {
      return false;
    }
    const std::uint32_t where = number_at(*at);
    reloco::array<std::byte, 1024> colors{};
    if (const auto all = i.bytes(known_module::colors, 1024)) {
      std::copy(all->begin(), all->end(), colors.begin());
    }
    const auto pixels = i.bytes(where, known_module::width * known_module::height);
    if (!pixels || (small_.empty() && !small_.try_resize(pixels->size() * 4U))) {
      return false;
    }
    for (std::size_t k = 0; k < pixels->size(); ++k) {
      const auto color = colors.as_span().subspan(std::to_integer<std::size_t>((*pixels)[k]) * 4U, 4);
      std::copy(color.begin(), color.end(), span<std::byte>(small_).subspan(k * 4U, 4).begin());
    }
    return screen_.show(span<std::byte>(small_), known_module::width, known_module::height, metrics_.lines());
  }

  screen screen_;
  speaker speaker_;
  metrics metrics_;
  reloco::vector<std::byte> small_;
  bool known_;
  std::uint32_t width_{0};
  std::uint32_t height_{0};
  std::uint64_t frames_{0};
  std::uint64_t last_{0};
  std::int64_t ahead_{0};
};

/** @brief Doom, and what it needs to run. */
class game {
public:
  game(const wasm::program &m RELOCO_LIFETIMEBOUND, wasm::instance i RELOCO_LIFETIMEBOUND, host &h RELOCO_LIFETIMEBOUND,
       const reloco::string &saved RELOCO_LIFETIMEBOUND) noexcept
      : program_(m), instance_(i), host_(h), saved_(saved) {}
  [[nodiscard]] std::uint64_t frames() const noexcept { return host_.frames(); }
  void wait_until(std::uint64_t t) noexcept {
    while (host_.time() < static_cast<std::int64_t>(t)) {
      SDL_Delay(1);
    }
  }

  /** @brief Calls a function of the module. False once it is over, or the window was closed. */
  template <typename... T> [[nodiscard]] bool call(string_view name, T... arguments) {
    const auto f = program_.find_function(name);
    if (!f || !instance_.begin(*f, arguments...)) {
      complain("the module has no such function: ", name);
      return false;
    }
    for (;;) {
      // So many steps take about a tenth of a second.
      std::uint64_t from = SDL_GetTicksNS();
      const wasm::stop s = instance_.finish(50'000'000, [this, &from](std::uint32_t id, wasm::instance &i) {
        host_.costs().ran(SDL_GetTicksNS() - from);
        const bool answered = host_.answer(id, i);
        from = SDL_GetTicksNS();
        return answered;
      });
      host_.costs().ran(SDL_GetTicksNS() - from);
      if (s == wasm::stop::done) {
        return true;
      }
      if (s != wasm::stop::out_of_steps) {
        complain("doom was stopped at ", instance_.where(), ", for reason ", static_cast<int>(instance_.why()));
        return false;
      }
      if (SDL_PumpEvents(); SDL_HasEvent(SDL_EVENT_QUIT)) {
        return false;
      }
    }
  }

  /** @brief Saves the game: all that the plugin has, as it has no say in it, and what this program knows. */
  void save() {
    const auto all = state();
    if (all && write_file(saved_, demo::bytes(*all))) {
      say("saved in ", saved_.view());
    } else {
      complain("it could not be saved in ", saved_.view());
    }
  }
  /** @brief Goes on with the saved game. If that is damaged, the one that is played goes on. */
  [[nodiscard]] bool load() {
    const auto saved = file(saved_);
    if (!saved) {
      complain("there is no saved game: ", saved_.view());
      return true;
    }
    const auto before = state();
    if (!before || !go_back(demo::bytes(*saved))) {
      complain("no good: ", saved_.view());
      return before && go_back(demo::bytes(*before));
    }
    for (const key_name &k : keys) { // those that were held when it was saved
      const auto number = number_of(k.key);
      if (number && !call("reportKeyUp", *number)) {
        return false;
      }
    }
    return true;
  }

  /** @brief Tells Doom what the player did. */
  [[nodiscard]] bool play() {
    SDL_Event e{};
    for (;;) {
      bool some = false;
      std::uint32_t type = 0;
      SDL_Keycode key = 0;
      bool again = false;
      RELOCO_UNSAFE("the event is a local, and its type says which of its parts there is") {
        some = SDL_PollEvent(&e);
        type = e.type;
        if (some && (type == SDL_EVENT_KEY_DOWN || type == SDL_EVENT_KEY_UP)) {
          key = e.key.key;
          again = e.key.repeat;
        }
      }
      if (!some) {
        return true;
      }
      if (type == SDL_EVENT_QUIT) {
        return false;
      }
      if (key == SDLK_F12) { // Doom uses those before it
        if (type == SDL_EVENT_KEY_DOWN && !again) {
          host_.costs().hide_or_show();
        }
        continue;
      }
      if (key == SDLK_PAGEDOWN || key == SDLK_PAGEUP) {
        if (type != SDL_EVENT_KEY_DOWN || again) {
          continue;
        }
        if (key == SDLK_PAGEDOWN) {
          save();
        } else if (!load()) {
          return false;
        }
        continue;
      }
      const auto number = key == 0 || again ? reloco::nullopt : number_of(key);
      if (number && !call(type == SDL_EVENT_KEY_DOWN ? "reportKeyDown" : "reportKeyUp", *number)) {
        return false;
      }
    }
  }

private:
  [[nodiscard]] reloco::optional<reloco::vector<std::byte>> state() {
    reloco::vector<std::byte> out;
    const bool good = host_.save(out) && instance_
                                             .save_with([&out](demo::bytes b) noexcept -> reloco::result<void> {
                                               RELOCO_RETURN_IF_ERROR(out.try_append(b));
                                               return {};
                                             })
                                             .has_value();
    return good ? reloco::optional<reloco::vector<std::byte>>(std::move(out)) : reloco::nullopt;
  }
  [[nodiscard]] bool go_back(demo::bytes all) {
    const auto rest = host_.restore(all);
    return rest && instance_.restore(*rest, {}); // no function runs between two calls, so it needs no words
  }
  /** @brief What Doom calls a key. */
  [[nodiscard]] reloco::optional<std::int32_t> number_of(SDL_Keycode key) const noexcept {
    for (const key_name &k : keys) {
      if (k.key == key) {
        const auto g = program_.find_global(k.name);
        return g ? reloco::optional<std::int32_t>(instance_.global(*g).as<std::int32_t>().value_or(0))
                 : reloco::nullopt;
      }
    }
    if (key >= SDLK_F1 && key <= SDLK_F10) {
      return static_cast<std::int32_t>(0xBBU + (key - SDLK_F1));
    }
    return key > 32U && key < 127U ? reloco::optional<std::int32_t>(static_cast<std::int32_t>(key)) : reloco::nullopt;
  }

  const wasm::program &program_;
  wasm::instance instance_;
  host &host_;
  const reloco::string &saved_;
};

/** @brief Loads the module, and plays until the window is closed, or for @p frames. */
[[nodiscard]] bool run(string_view path, std::uint64_t frames) {
  reloco::string name;
  reloco::string saved;
  if (!name.try_append(path) || !saved.try_append(path) || !saved.try_append(".saved")) {
    complain("there is not enough memory");
    return false;
  }
  const auto code = file(name);
  if (!code) {
    complain("there is no such file; play.py downloads it");
    return false;
  }
  const auto digest = reloco::sha256(span<const std::byte>(*code));
  const bool known = digest && is(*digest, known_module::sha256);
  if (!known) {
    say("not the module that play.py makes: it has no sound, and makes its pictures itself, which is slow");
  }

  // Twice as many as the module has bytes would always do; it needs 8348. So begin small.
  reloco::vector<std::uint64_t> words;
  std::size_t room = 1U << 15U;
  while (words.try_resize(room)) {
    const auto m = wasm::program::load(span<const std::byte>(*code), span<std::uint64_t>(words));
    if (!m && m.error().code == reloco::error::no_space && room < 1U << 26U) {
      room *= 2U;
      continue;
    }
    if (!m) {
      complain("refused at byte ", m.error().at, ": ", m.error().what);
      return false;
    }
    reloco::vector<std::uint64_t> stack;
    reloco::vector<std::byte> memory; // 16 MiB are what it takes for the episode that it has
    if (!stack.try_resize(static_cast<std::size_t>(m->words_for(1U << 15U))) || !memory.try_resize(320U << 16U)) {
      complain("there is not enough memory");
      return false;
    }
    auto i = wasm::instance::make(*m, wasm::host{functions, {}}, span<std::uint64_t>(stack), span<std::byte>(memory));
    if (!i) {
      complain("it does not fit: ", i.error().what);
      return false;
    }
    host h(known);
    if (!h.open()) {
      RELOCO_UNSAFE("SDL's text ends in NUL") { complain("no window: ", string_view(SDL_GetError())); }
      return false;
    }
    game doom(*m, *i, h, saved);
    bool good = doom.call("initGame");
    const std::uint64_t start = SDL_GetTicks();
    while (good && (frames == 0 || doom.frames() < frames)) {
      // Doom counts 35 steps of its world in a second, and nothing changes between them.
      const std::uint64_t next = SDL_GetTicks() + 1000 / 35;
      good = doom.play() && doom.call("tickGame");
      if (good) {
        doom.wait_until(next);
      }
    }
    const std::uint64_t took = std::max<std::uint64_t>(SDL_GetTicks() - start, 1);
    say(doom.frames(), " frames in ", took, " ms");
    return good || frames == 0;
  }
  complain("there is not enough memory");
  return false;
}
} // namespace

int main(int count, char **arguments) {
  if (count < 2) {
    complain("usage: wasm_doom MODULE [FRAMES]");
    return 2;
  }
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
    RELOCO_UNSAFE("SDL's text ends in NUL") { complain("SDL: ", string_view(SDL_GetError())); }
    return 1;
  }
  bool good = false;
  RELOCO_UNSAFE("there are `count` arguments, which end in NUL") {
    good = run(string_view(arguments[1]), count > 2 ? std::strtoull(arguments[2], nullptr, 10) : 0);
  }
  SDL_Quit();
  return good ? 0 : 1;
}
