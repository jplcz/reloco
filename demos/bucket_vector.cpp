#include "print.hpp"

#include <reloco/array.hpp>
#include <reloco/bucket_allocator.hpp>
#include <reloco/default_allocator.hpp>
#include <reloco/expected.hpp>
#include <reloco/mutex.hpp>
#include <reloco/string.hpp>
#include <reloco/vector.hpp>

using namespace reloco;

int main() {
  demo::say("--- Reloco Bucket Allocator & Vector Demo ---");

  // Initialize the Bucket Allocator
  // Buckets: 32, 64, 128, 256 bytes.
  // Alignment: 8. Upstream slabs: 64KB.
  bucket_allocator<mutex, 32, 64, 128, 256> pool(8, default_allocator(), 65536);

  // Grab the type-erased reference to pass around
  allocator_ref alloc = pool.ref();

  // Fallibly allocate the Vector itself from the pool
  // We use .expect() from your new expected.hpp to safely unwrap or assert!
  auto vec = vector<string>::try_allocate(alloc, 4).expect("Fatal: Failed to allocate vector");

  const reloco::array<string_view, 3> messages{
      "Short string",                      // fits in the 32-byte bucket
      "This is a slightly longer string.", // the 64-byte one
      "This string is definitively much longer and will require a larger capacity to hold its contents.", // 128 bytes
  };

  for (const string_view msg : messages) {
    // Fallibly allocate the string's character buffer from the same pool
    auto str = string::try_allocate(alloc, msg).expect("Fatal: Failed to allocate string");

    // Fallibly push to the vector (automatically resizes vector via pool if needed)
    vec.try_push_back(std::move(str)).expect("Fatal: Failed to push string to vector");
  }

  // Iterate and Print
  demo::say();
  demo::say("Contents of reloco::vector:");
  for (std::size_t i = 0; i < vec.size(); ++i) {
    demo::say("[", i, "] (", vec[i].size(), " chars) : ", vec[i]);
  }

  // Demonstrate Zero-Copy Expansion
  demo::say();
  demo::say("--- Zero-Copy Expansion Test ---");

  // The first string is 12 chars + null terminator = 13 bytes.
  // It was allocated in the 32-byte bucket.
  // We can append more characters, and because the new total length
  // STILL fits inside the 32-byte physical block, bucket_allocator's
  // `try_expand_in_place` will succeed instantly with ZERO memory copying!
  vec[0].try_append(" (Expanded!)").expect("Fatal: Failed to append to string");

  demo::say("Successfully appended: ", vec[0]);

  // As `vec` goes out of scope, it destroys the strings, and all memory
  // automatically routes back to the correct physical buckets in the pool.
  return 0;
}