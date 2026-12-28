# Firmware updates

Three headers work together, and each is useful on its own:

| Header | What it does |
|---|---|
| `firmware_update.hpp` | Two places for the program in flash memory: a new version starts on trial, and the old one comes back if it fails |
| `suit.hpp` | A signed manifest (IETF SUIT) says what image is for which device, where to get it, and how to check it |
| `cose.hpp` | The signatures under a manifest |
| `delta.hpp` | Sends only what changed since the version that runs |

> **Warning:** without a `RELOCO_CRYPTO_*` macro, reloco's own code does the cryptography. It is not meant for
> security. Choose a proper crypto library for every product; see `digest.hpp`.

## On the machine that builds

The payload is the header for the slots, with the image after it. The manifest has the digest of both.

```cpp
auto header = reloco::make_firmware_header({product, version, size, image_digest}, slot_signer);
// payload = *header + image

reloco::suit_update u;
u.sequence = version;                      // higher each time
u.vendor = vendor_id;                      // uuid::from_name(uuid_namespace::dns, "example.com")
u.device_class = class_id;                 // uuid::from_name(vendor, "thermostat 2")
u.component = "app";
u.digest = payload_digest;
u.size = payload_size;
u.uri = "coaps://updates.example.com/thermostat-2.bin";

auto manifest = reloco::write_suit_update(u, manifest_room);
auto sent = reloco::suit_sign(*manifest, manifest_signer, envelope_room, work);
```

The two signatures have different purposes. The one of the manifest says that this device shall install that payload now.
The one in the header is what the boot loader checks at every start, without any manifest. They may use the same key.

## On the device

```cpp
struct my_device : reloco::suit_device {
  bool has(const reloco::suit_component &c) noexcept { return c.is("app"); }
  bool is(reloco::suit_identity what, reloco::span<const std::byte> id) noexcept;

  reloco::result<void> fetch(const reloco::suit_component &, const reloco::suit_parameters &p) noexcept {
    // Ask for p.uri. Its first 112 bytes are the header: slots.begin(running, header) checks it and says how much of the
    // image is there already, after an interruption. Give the rest to slots.write, piece by piece.
    // Return try_again as long as something is missing: the processor asks again.
  }
  reloco::result<void> read(const reloco::suit_component &, std::uint64_t at, reloco::span<std::byte> out) noexcept;
};

auto manifest = reloco::suit_open(received, manifest_key, last_sequence, work);
reloco::suit_processor<my_device> update(*manifest, work);
auto r = update.run(device, reloco::suit_procedure::update);
while (!r && r.error() == reloco::error::try_again) {
  wait_for_the_network();
  r = update.resume(device);
}
if (r && slots.finish(work)) {
  remember(manifest->sequence());          // the lowest that suit_open takes from now on
  restart();
}
```

`read` gives the payload back as it is stored now: first the header, then the image in the slot. That is what the
manifest's check of the digest reads, so it also finds errors of the flash memory.

After the restart, the boot loader starts the new image as a trial. Once it works, the program calls `slots.confirm`.

## Send only what changed

`make_delta(old_image, new_image)` gives a patch, usually much smaller than the image. On the device, a `delta_patcher`
puts the new image together from the one that runs and the patch, and writes it into the slot that is free:

```cpp
auto image = slots.info(running);                    // the image that runs starts at image->at in the flash
flash_image old{flash, image->at};                   // yours: read(at, out) reads from there on
auto already = slots.begin(running, new_header);     // how much is there, after an interruption
reloco::delta_patcher patcher(work, *already);
while (...) patcher.write(old, slots, piece);        // the patch, always from its start
patcher.finish();
slots.finish(work);                                  // checks the image against its signed header
```

The header is that of the new image, so its signature protects the result, whatever the patch was.

## What a manifest can say

Besides that one image: several components, alternatives (`try-each`) for the slot that is free, copies, swaps, small
contents that are written directly, and commands of your own with negative numbers. A device has only the functions that
it defines; a manifest that needs another one ends with `unsupported_operation`.

Not included: encrypted payloads, dependencies between manifests, and digests other than SHA-256.
