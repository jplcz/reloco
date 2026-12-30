// SPDX-FileCopyrightText: 2026 Jarosław Pelczar
//
// SPDX-License-Identifier: BSD-2-Clause

// jpeg.hpp. The samples were made for these tests, and their pixels compared with those that libjpeg makes.

#include <reloco/array.hpp>
#include <reloco/base64.hpp>
#include <reloco/crc.hpp>
#include <reloco/error.hpp>
#include <reloco/jpeg.hpp>
#include <reloco/picture.hpp>
#include <reloco/pixel_convert.hpp>
#include <reloco/span.hpp>
#include <reloco/string_view.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <vector>

namespace {

using reloco::array;
using reloco::error;
using reloco::jpeg_colors;
using reloco::jpeg_reader;
using reloco::picture;
using reloco::picture_format;
using reloco::span;
using reloco::string_view;
using bytes = std::vector<std::byte>;

struct RELOCO_POINTER sample {
  string_view name;
  std::uint32_t width;
  std::uint32_t height;
  std::uint32_t crc; // of the pixels as rgb8
  string_view file;  // in base64
};
constexpr array<sample, 8> samples{{
    {"gray", 9, 5, 0x292FEE4C,
     "/9j/4AAQSkZJRgABAQAAAQABAAD/"
     "2wBDAA0JCgsKCA0LCgsODg0PEyAVExISEyccHhcgLikxMC4pLSwzOko+MzZGNywtQFdBRkxOUlNSMj5aYVpQYEpRUk//wAALCAAFAAkBAREA/"
     "8QAFQABAQAAAAAAAAAAAAAAAAAABAX/xAAfEAABAwMFAAAAAAAAAAAAAAACAAEFBAYRFjJBUaH/2gAIAQEAAD8AbGWtQCACzbucK5pOP68X/9k="},
    {"colours", 11, 10, 0xD425EF1D,
     "/9j/4AAQSkZJRgABAQAAAQABAAD/"
     "2wBDAAoHBwgHBgoICAgLCgoLDhgQDg0NDh0VFhEYIx8lJCIfIiEmKzcvJik0KSEiMEExNDk7Pj4+JS5ESUM8SDc9Pjv/"
     "2wBDAQoLCw4NDhwQEBw7KCIoOzs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozs7Ozv/"
     "wAARCAAKAAsDAREAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAABgX/xAAhEAACAQIGAwAAAAAAAAAAAAABAgMAIQUGESJBURITMf/"
     "EABgBAAMBAQAAAAAAAAAAAAAAAAQGBwMF/8QAJhEAAQIFAgYDAAAAAAAAAAAAAQACAwQFESESMSIzQVFhcaGx4f/"
     "aAAwDAQACEQMRAD8AkYZlLxVIxHdhe3FFzM2YMNsszdwzvgfuR6vjKxpVUuQbpNHliONAphYkDgCgYlalZdxhOBJHa1vvpsfKfoVScWA3SPBkQzHV"
     "Qd3VcyXcXTsQuN+I/BUNphOkJDBGnoTYvzqleDywqExx0jK//9k="},
    {"two share a colour, restarts", 35, 9, 0x15C527D1,
     "/9j/4AAQSkZJRgABAQAAAQABAAD/"
     "2wBDABsSFBcUERsXFhceHBsgKEIrKCUlKFE6PTBCYFVlZF9VXVtqeJmBanGQc1tdhbWGkJ6jq62rZ4C8ybqmx5moq6T/"
     "2wBDARweHigjKE4rK06kbl1upKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKT/"
     "wAARCAAJACMDASEAAhEBAxEB/8QAGAAAAwEBAAAAAAAAAAAAAAAAAAMEBQH/xAAfEAACAQQCAwAAAAAAAAAAAAAAAQIFESEyEnEDIjH/"
     "xAAYAQADAQEAAAAAAAAAAAAAAAADBAUAAf/EACIRAAEDAgYDAAAAAAAAAAAAAAABAgMEMhQhMUGBwXGR0f/dAAQAAf/"
     "aAAwDAQACEQMRAD8AjjTbJLj9Gxp2bWwgqy7cdi8VQf/Q5CnZu1hDYU6yvxyzjp9+ekGYqg//0aY0vC9QMiZFPEn/0robjPFq+hd13sixH//"
     "T11quxy2XRPd8F4j/1N+ewEGW93kKmh//2Q=="},
    {"four share a colour, turned", 18, 17, 0x2FD41180,
     "/9j/4AAQSkZJRgABAQAAAQABAAD/4QAiRXhpZgAATU0AKgAAAAgAAQESAAMAAAABAAYAAAAAAAD/"
     "2wBDABsSFBcUERsXFhceHBsgKEIrKCUlKFE6PTBCYFVlZF9VXVtqeJmBanGQc1tdhbWGkJ6jq62rZ4C8ybqmx5moq6T/"
     "2wBDARweHigjKE4rK06kbl1upKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKT/"
     "wAARCAARABIDASIAAhEBAxEB/8QAGAABAQEBAQAAAAAAAAAAAAAAAAQFAgP/xAAhEAACAQMEAwEAAAAAAAAAAAAAAQMEESECMTJxExRiwf/"
     "EABcBAAMBAAAAAAAAAAAAAAAAAAEDBQb/xAAfEQABAwMFAAAAAAAAAAAAAAAAAQIEAxTBMVKBofD/2gAMAwEAAhEDEQA/"
     "AMuOmskktyuOmylbCLIqdpXtllUdNZLSl2F9b2ARpBB4fkGv6+lY/AKuHb06KlweMfJdFkXMASuvODNRjtbAAmFc/9k="},
    {"progressive", 18, 17, 0x696660AF,
     "/9j/4AAQSkZJRgABAQAAAQABAAD/"
     "2wBDABALDA4MChAODQ4SERATGCgaGBYWGDEjJR0oOjM9PDkzODdASFxOQERXRTc4UG1RV19iZ2hnPk1xeXBkeFxlZ2P/"
     "2wBDARESEhgVGC8aGi9jQjhCY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2NjY2P/"
     "wgARCAARABIDASIAAhEBAxEB/8QAGAABAQEBAQAAAAAAAAAAAAAAAAQFAgP/xAAWAQEBAQAAAAAAAAAAAAAAAAAFAQP/"
     "2gAMAwEAAhADEAAAAc6mqmyJqMkPKkzB7B6X/8QAGBAAAwEBAAAAAAAAAAAAAAAAAAECEjH/2gAIAQEAAQUCUCgyTAoMC7PT/"
     "8QAFxEBAQEBAAAAAAAAAAAAAAAAAwAQE//aAAgBAwEBPwEHu0Gf/8QAHBEAAgAHAAAAAAAAAAAAAAAAAAECAxATUrHB/9oACAECAQE/"
     "AYppeeWh9p//xAAWEAADAAAAAAAAAAAAAAAAAAAQIDH/2gAIAQEABj8CEf8A/8QAGBAAAwEBAAAAAAAAAAAAAAAAABBBETH/"
     "2gAIAQEAAT8hnhNVaTMHJn//2gAMAwEAAgADAAAAEPM3ff/EABcRAQADAAAAAAAAAAAAAAAAABAhMUH/2gAIAQMBAT8Qqk5P/"
     "8QAGxEAAgIDAQAAAAAAAAAAAAAAAAExgVGhsfD/2gAIAQIBAT8QV7SuWPHEqcYj/8QAHRAAAgMAAgMAAAAAAAAAAAAAAAERITFBYXGBof/"
     "aAAgBAQABPxCNJLPSdqFLSHEl5GJUthGkit6R09XR8Br6FiP/2Q=="},
    {"progressive, restarts", 20, 9, 0xCD9E94D4,
     "/9j/4AAQSkZJRgABAQAAAQABAAD/"
     "2wBDABsSFBcUERsXFhceHBsgKEIrKCUlKFE6PTBCYFVlZF9VXVtqeJmBanGQc1tdhbWGkJ6jq62rZ4C8ybqmx5moq6T/"
     "2wBDARweHigjKE4rK06kbl1upKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKSkpKT/"
     "wgARCAAJABQDAREAAhEBAxEB/8QAFgABAQEAAAAAAAAAAAAAAAAAAwIE/8QAGQEAAwADAAAAAAAAAAAAAAAAAgMEAAEF/90ABAAC/"
     "9oADAMBAAIQAxAAAAEiUg0f/9CwpXOR/9HZOldu/8QAFxABAQEBAAAAAAAAAAAAAAAAAAEDE//aAAgBAQABBQKZpm//0OaP/9GI/"
     "8QAGBEAAwEBAAAAAAAAAAAAAAAAAAIDARD/2gAIAQMBAT8BWgtD/9DKCn//0c5//8QAHBEAAwABBQAAAAAAAAAAAAAAAAECMREhMkFC/"
     "9oACAECAQE/AXWmw66P/9B23g9n/9GeJOD/xAAUEAEAAAAAAAAAAAAAAAAAAAAQ/9oACAEBAAY/Aj//0D//0T//"
     "xAAXEAEBAQEAAAAAAAAAAAAAAAAAMRBh/9oACAEBAAE/IeOH/9Ap/9GUP//aAAwDAQACAAMAAAAQW//Qr//Rb//"
     "EABkRAQACAwAAAAAAAAAAAAAAAAABMRAhQf/aAAgBAwEBPxDpg//Q0KP/0bof/8QAHREAAgIBBQAAAAAAAAAAAAAAAAERQRAxUXGBsf/"
     "aAAgBAgEBPxCElsne1H//0G0tCLdeH//R1uHg/8QAGhABAAIDAQAAAAAAAAAAAAAAAQARECExcf/aAAgBAQABPxCgA6m2q0T/0Bpoax//0enk4T//"
     "2Q=="},
    {"CMYK", 9, 8, 0xAD0B87B2,
     "/9j/7gAOQWRvYmUAZAAAAAAA/"
     "9sAQwAUDg8SDw0UEhASFxUUGB4yIR4cHB49LC4kMklATEtHQEZFUFpzYlBVbVZFRmSIZW13e4GCgU5gjZeMfZZzfoF8/"
     "8AAFAgACAAJBEMRAE0RAFkRAEsRAP/EABgAAAIDAAAAAAAAAAAAAAAAAAAGAgME/"
     "8QAJRAAAAUBBwUAAAAAAAAAAAAAAAECAxEEBQYVFmNxoSExQlFi/9oADgRDAE0AWQBLAAA/"
     "AKLq+AMp6fAipg6Wmas9lMOVCZcV1I0onsW8GWxH7DmHoGU9Pga8B+AD/9k="},
    {"RGB", 9, 8, 0xAD0B87B2,
     "/9j/7gAOQWRvYmUAZAAAAAAA/"
     "9sAQwAUDg8SDw0UEhASFxUUGB4yIR4cHB49LC4kMklATEtHQEZFUFpzYlBVbVZFRmSIZW13e4GCgU5gjZeMfZZzfoF8/"
     "8AAEQgACAAJA1IRAEcRAEIRAP/EABgAAAIDAAAAAAAAAAAAAAAAAAACAwQG/8QAJRAAAAUBBwUAAAAAAAAAAAAAAAECAxEEBQYVFmNxoSExQlFi/"
     "9oADANSAEcAQgAAPwCC6vgDKenwFUwdLTNWeymHKhMuK6kaUT2LeDLYj9jdAynp8C3gPwP/2Q=="},
}};

bytes file_of(const sample &s) {
  bytes file(reloco::base64_decoded_max_size(s.file.size()));
  const auto n = reloco::base64_decode(s.file, file);
  EXPECT_TRUE(n);
  file.resize(n ? *n : 0);
  return file;
}
/** The error of reading the file, into exactly the memory that it asks for; `error{}` if there is none. */
error read(span<const std::byte> file, bytes &pixels, picture_format f = picture_format::rgb8) {
  std::vector<reloco::jpeg_read_workspace> work(1); // too large for the stack
  const auto j = jpeg_reader::open(file);
  if (!j) {
    return j.error();
  }
  bytes memory(j->room(f));
  const auto p = j->read(f, memory, work.at(0));
  error e{};
  if (p) {
    EXPECT_TRUE(p->is_valid());
    EXPECT_EQ(p->pixels.size(), picture_size(j->width(), j->height(), f));
    pixels.assign(p->pixels.begin(), p->pixels.end());
  } else {
    e = p.error();
  }
  return e;
}
/** A picture with soft colours, some noise, and one hard edge. */
bytes drawing(std::uint32_t width, std::uint32_t height) {
  bytes out;
  std::uint32_t noise = 1;
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      noise = noise * 1103515245U + 12345U;
      const std::uint32_t n = noise >> 16U & 7U;
      const bool box = x > width / 2 && y > height / 2;
      out.push_back(static_cast<std::byte>(box ? 200 : x * 200 / width + n));
      out.push_back(static_cast<std::byte>(box ? 30 : y * 200 / height + n));
      out.push_back(static_cast<std::byte>(box ? 40 : 100 + n));
    }
  }
  return out;
}
double difference(span<const std::byte> a, span<const std::byte> b) {
  EXPECT_EQ(a.size(), b.size());
  double sum = 0;
  for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
    sum += std::abs(std::to_integer<int>(a[i]) - std::to_integer<int>(b[i]));
  }
  return sum / static_cast<double>(a.size());
}

TEST(Jpeg, ReadsAllKinds) {
  for (const sample &s : samples) {
    SCOPED_TRACE(std::string(s.name));
    const bytes file = file_of(s);
    const auto j = jpeg_reader::open(file);
    ASSERT_TRUE(j);
    EXPECT_EQ(j->width(), s.width);
    EXPECT_EQ(j->height(), s.height);
    EXPECT_EQ(j->is_gray(), s.name == "gray");
    EXPECT_EQ(j->is_progressive(), s.name.starts_with("progressive"));
    EXPECT_EQ(j->orientation(), s.name.ends_with("turned") ? 6U : 1U);
    bytes pixels;
    ASSERT_EQ(read(file, pixels), error{});
    EXPECT_EQ(reloco::crc32::compute(span<const std::byte>(pixels)), s.crc);
    bytes others; // the same, whatever the format
    ASSERT_EQ(read(file, others, picture_format::rgb565), error{});
    picture p;
    p.pixels = pixels;
    p.width = s.width;
    p.height = s.height;
    p.format = picture_format::rgb8;
    bytes converted(others.size());
    ASSERT_TRUE(convert_picture(p, picture_format::rgb565, converted));
    EXPECT_EQ(others, converted);
  }
}

TEST(Jpeg, DamagedFiles) {
  bytes pixels;
  for (const sample &s : samples) {
    SCOPED_TRACE(std::string(s.name));
    const bytes file = file_of(s);
    for (std::size_t n = 0; n + 2 < file.size(); ++n) { // all but the end marker is needed, or what is there is wrong
      const error e = read(span<const std::byte>(file).first(n), pixels);
      EXPECT_TRUE(e == error::bad_message || (e == error{} && s.name.starts_with("progressive"))) << n;
    }
    EXPECT_EQ(read(span<const std::byte>(file).first(file.size() - 2), pixels), error{});
    for (std::size_t i = 0; i < file.size(); ++i) { // whatever comes out, nothing else is touched
      bytes wrong = file;
      wrong.at(i) ^= static_cast<std::byte>(1U << i % 8U);
      if (const auto j = jpeg_reader::open(wrong); j && j->room(picture_format::rgb8) < 1U << 20U) {
        (void)read(wrong, pixels);
      }
    }
  }
  EXPECT_EQ(read({}, pixels), error::bad_message);
}

TEST(Jpeg, WhatIsNotSupported) {
  bytes file = file_of(samples[1]);
  const auto at = [&file](unsigned marker) {
    for (std::size_t i = 0; i + 1 < file.size(); ++i) {
      if (file.at(i) == std::byte{0xFF} && file.at(i + 1) == static_cast<std::byte>(marker)) {
        return i;
      }
    }
    return std::size_t{0};
  };
  bytes pixels;
  const std::size_t frame = at(0xC0);
  ASSERT_NE(frame, 0U);
  file.at(frame + 1) = std::byte{0xC9}; // arithmetic coding
  EXPECT_EQ(read(file, pixels), error::unsupported_operation);
  file.at(frame + 1) = std::byte{0xC1};
  EXPECT_EQ(read(file, pixels), error{});
  file.at(frame + 4) = std::byte{12};
  EXPECT_EQ(read(file, pixels), error::unsupported_operation);
}

TEST(Jpeg, SaysHowMuchMemoryItNeeds) {
  const bytes file = file_of(samples[1]); // 11 by 10, all colours for each pixel
  const auto j = jpeg_reader::open(file);
  ASSERT_TRUE(j);
  EXPECT_EQ(j->room(picture_format::rgb8), 11U * 10U * 3U + 3U * 16U * 8U);
  bytes memory(j->room(picture_format::rgb8) - 1);
  std::vector<reloco::jpeg_read_workspace> work(1); // too large for the stack
  EXPECT_EQ(j->read(picture_format::rgb8, memory, work.at(0)).error(), error::capacity_exceeded);

  bytes huge = file_of(samples[4]);
  for (std::size_t i = 0; i + 1 < huge.size(); ++i) {
    if (huge.at(i) == std::byte{0xFF} && huge.at(i + 1) == std::byte{0xC2}) {
      for (std::size_t n = 5; n < 9; ++n) {
        huge.at(i + n) = std::byte{0xFF};
      }
      break;
    }
  }
  const auto h = jpeg_reader::open(huge);
  ASSERT_TRUE(h);
  EXPECT_EQ(h->width(), 65535U);
  // More than 4 GiB: no memory of a small machine is enough.
  EXPECT_GE(h->room(picture_format::rgba8), std::numeric_limits<std::uint32_t>::max());
}

TEST(Jpeg, WritesWhatItReads) {
  std::vector<reloco::jpeg_write_workspace> work(1);
  for (const auto &[width, height] : {array<std::uint32_t, 2>{1, 1}, array<std::uint32_t, 2>{8, 16},
                                      array<std::uint32_t, 2>{17, 15}, array<std::uint32_t, 2>{70, 45}}) {
    const bytes pixels = drawing(width, height);
    picture p;
    p.pixels = pixels;
    p.width = width;
    p.height = height;
    p.format = picture_format::rgb8;
    for (const jpeg_colors colors : {jpeg_colors::all, jpeg_colors::half, jpeg_colors::quarter}) {
      std::size_t before = 0;
      for (const std::uint8_t quality : {std::uint8_t{1}, std::uint8_t{60}, std::uint8_t{95}, std::uint8_t{100}}) {
        bytes out(pixels.size() * 2 + 1000);
        const auto size = write_jpeg(p, out, work.at(0), {quality, colors});
        ASSERT_TRUE(size);
        if (width > 60) {
          EXPECT_GT(*size, before); // better takes more
        }
        before = *size;
        out.resize(*size);
        bytes back;
        ASSERT_EQ(read(out, back), error{});
        const double limit = quality == 1 ? 60 : colors == jpeg_colors::all ? (quality == 100 ? 1.0 : 8.0) : 16.0;
        EXPECT_LT(difference(back, pixels), limit) << width << ' ' << int{quality};
        for (const std::size_t less : {std::size_t{1}, *size / 2, *size}) {
          bytes small(*size - less);
          EXPECT_EQ(write_jpeg(p, small, work.at(0), {quality, colors}).error(), error::capacity_exceeded);
        }
      }
    }
  }
}

TEST(Jpeg, WritesGraysAsGray) {
  std::vector<reloco::jpeg_write_workspace> work(1);
  bytes pixels(40 * 20);
  for (std::size_t i = 0; i < pixels.size(); ++i) {
    pixels.at(i) = static_cast<std::byte>(i % 40 * 6);
  }
  picture p;
  p.pixels = pixels;
  p.width = 33;
  p.height = 20;
  p.stride = 40;
  p.format = picture_format::gray8;
  bytes out(4000);
  const auto size = write_jpeg(p, out, work.at(0), {100, jpeg_colors::quarter});
  ASSERT_TRUE(size);
  const auto j = jpeg_reader::open(span<const std::byte>(out).first(*size));
  ASSERT_TRUE(j);
  EXPECT_TRUE(j->is_gray());
  bytes back;
  ASSERT_EQ(read(span<const std::byte>(out).first(*size), back, picture_format::gray8), error{});
  for (std::uint32_t y = 0; y < p.height; ++y) {
    EXPECT_LT(difference(span<const std::byte>(back).subspan(y * std::size_t{33}, 33), p.row(y)), 1.0);
  }
}

TEST(Jpeg, RefusesWhatIsNoPicture) {
  std::vector<reloco::jpeg_write_workspace> work(1);
  const bytes pixels(70000);
  bytes out(100);
  picture p;
  p.pixels = pixels;
  p.format = picture_format::gray8;
  EXPECT_EQ(write_jpeg(p, out, work.at(0)).error(), error::invalid_argument);
  p.width = 65536;
  p.height = 1;
  EXPECT_EQ(write_jpeg(p, out, work.at(0)).error(), error::invalid_argument);
  p.width = 8;
  EXPECT_EQ(write_jpeg(p, out, work.at(0), {0, jpeg_colors::all}).error(), error::invalid_argument);
  EXPECT_EQ(write_jpeg(p, out, work.at(0), {101, jpeg_colors::all}).error(), error::invalid_argument);
}

} // namespace
