# Plugins

A plugin is a module that a program loads while it runs, without knowing it beforehand. `plugin.hpp` finds plugins, loads
what they depend on, starts them in the right order, and lets them offer services to the program and to each other.

| Header | What it does |
|---|---|
| `plugin.hpp` | The manager, in memory of the caller, without an operating system; helpers to write plugins in C++; the loader for plugins that are linked into the program |
| `plugin_directory.hpp` | The loader for `.so`, `.dylib` and `.dll` files in a set of directories |
| `plugin_abi.h` | What both sides agree on, in plain C, for plugins in C or another language |
| `dynamic_library.hpp` | Only opens one module and finds its symbols, on POSIX systems and Windows |

> **Warning:** a plugin is code of the program, with all its rights. The manager checks what a plugin says about itself,
> but not whether to trust it. Load only from places that nobody else can write to, or check signatures in `approve`.

## An interface

A header that the program and its plugins share:

```cpp
struct codec {
  virtual reloco::result<std::size_t> decode(reloco::span<const std::byte> in, reloco::span<std::byte> out) const
      noexcept = 0;
protected:
  ~codec() = default;
};
RELOCO_PLUGIN_INTERFACE(codec, "acme::codec", "1.2.0");
```

Interfaces are found by their type, as reloco's own type ids do it, without RTTI. The type stands for the name and version
given here. Both sides must also agree about the layout of classes: the kind of C++ ABI, the sizes of pointers and of
reloco's own types, and `RELOCO_PLUGIN_ABI_SALT`. If they do not, the interface is not found, instead of being called
wrongly. Give the salt a new value whenever types that your interfaces pass change.

Add functions only after all others, and count up the minor version then. Any other change needs a new major version.

## A plugin

```cpp
class flac : public codec {
public:
  static reloco::result<flac> start(const reloco::plugin_host &host) noexcept;
  reloco::result<std::size_t> decode(...) const noexcept override;
};

static constexpr reloco::array<reloco_plugin_dependency, 2> needs{
    {reloco::plugin_needs("dsp", "^2.1"), reloco::plugin_needs("gpu", "*", true)}}; // the second is optional
static constexpr reloco::array<reloco_plugin_service, 1> offers{{reloco::plugin_offer<flac, codec>()}};
RELOCO_PLUGIN(reloco::plugin_descriptor<flac>("flac", "1.0.3", needs.as_span(), offers.as_span()));
```

`start` makes the one object of the plugin; it is destroyed when the plugin stops. With `host.interface_of<T>()` it finds
services of the program and of the plugins it depends on. It may keep them, as they outlive it. A service of a plugin that
it does not name as a dependency is not found.

In C, a plugin is a `reloco_plugin_descriptor` with the name `reloco_plugin_entry`, and offers tables of functions; see
`tests/plugins/tone.c`. In C++, `plugin_function<&my_class::method>` makes functions for such a table.

## The program

```cpp
reloco::plugin_directories places;
RELOCO_UNSAFE("only our own packages put files there") {
  (void)places.add("/home/me/.local/lib/player"); // the first ones win
  (void)places.add("/usr/lib/player");
}
reloco::array<reloco::plugin_slot<reloco::plugin_directory_tag>, 32> memory;
reloco::array<reloco::plugin_host_service, 1> own{{reloco::plugin_host_service::of<settings>(my_settings)}};
reloco::plugin_manager<reloco::plugin_directory_tag> plugins(places, memory.as_span(), own.as_span());

auto n = plugins.load_all([](const reloco::plugin_failure &f) noexcept { report(f); }); // all that are there
auto id = plugins.load("flac", "^1.0");                                                 // or one, by its name

plugins.for_each_interface<codec>([&](reloco::plugin_id, const codec &c) noexcept { ... });
```

- What a plugin depends on is loaded with it, from the same places. If the version in one directory will not do, the next
  directory is tried.
- `load` does all or nothing: if anything fails, what came with this call is stopped and unloaded again.
  `last_failure()` says which plugin was the reason, who needed it, and what its `start` returned.
- `unload` gives `busy` as long as another plugin depends on it. `unload_unused` removes what came only as a dependency.
- What a plugin offers borrows the manager: reloco-tidy reports an interface that is used after an `unload`.
- The manager is not made for several threads at once. Keep it in a `guarded_mutex` if there are.

## Plugins of a kernel, or of another system

How modules get into memory is up to `plugin_loader_traits<Tag>`. A kernel, a firmware or a program with its own linker
defines it for a tag of its own:

```cpp
struct kernel_tag {};
template <>
struct RELOCO_UNSAFE("modules are signed, and mapped until unload") reloco::plugin_loader_traits<kernel_tag> {
  using context_type = module_area;
  using module_type = module_handle;
  static result<module_type> try_load(value_ref<context_type>, const plugin_request &) noexcept;
  static result<const reloco_plugin_descriptor &> descriptor(value_ref<context_type>, const module_type &) noexcept;
  static void unload(value_ref<context_type>, module_type) noexcept;
};
```

These three are all that it needs. Each of the others is used only if it is there:

| Function | What for |
|---|---|
| `next` | Lists what there is, for `load_all`: files of an initial RAM disk, a table of modules |
| `approve` | Refuses a plugin before any of its functions runs: signatures, a list of what is allowed |
| `start`, `stop` | Call the plugin in a way of the system: on another stack, in another protection domain, with a watchdog |
| `may_unload` | Refuses to unload what the system still uses: an interrupt handler, an open file |

`unload` may wait until nobody runs code of the module any more. The manager itself allocates nothing, does not recurse,
and uses no more of the system than this.

Without any loading, `static_plugins` takes descriptors that are linked into the program:

```cpp
static const reloco::array<reloco::value_ref<const reloco_plugin_descriptor>, 2> linked{
    {reloco::value_ref<const reloco_plugin_descriptor>(uart_plugin),
     reloco::value_ref<const reloco_plugin_descriptor>(spi_plugin)}};
reloco::static_plugins all(linked.as_span());
reloco::plugin_manager<reloco::static_plugin_tag> plugins(all, memory.as_span());
```
