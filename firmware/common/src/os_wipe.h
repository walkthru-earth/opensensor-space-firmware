#pragma once

// The one secret wipe of the firmware (#171). Every copy of a Wi-Fi PSK, a
// device PIN, a LAN token, an upload secret or a raw GNSS position is zeroed
// with wipe_bytes once it is no longer needed. The stores go through a
// volatile pointer, so the compiler cannot drop them as dead stores to an
// object that is about to go out of scope. A plain memset, std::fill or `= {}`
// before a return may be removed by the optimiser, so never use one to wipe.
// tools/test_privacy.py fails when another file defines its own volatile wipe
// loop or this helper loses its volatile store.

#include <cstddef>
#include <span>
#include <type_traits>

namespace opensensor {

// Zeroes every byte of `bytes`.
inline void wipe_span(std::span<std::byte> bytes) {
  volatile std::byte *out = bytes.data();
  for (std::size_t i = 0; i < bytes.size(); ++i)
    out[i] = std::byte{0};
}

// Zeroes every byte of one trivially copyable object, a struct, an array or a
// std::array.
template <typename T> void wipe_bytes(T &object) {
  static_assert(std::is_trivially_copyable_v<T>);
  static_assert(!std::is_const_v<T>);
  wipe_span(std::as_writable_bytes(std::span<T, 1>{&object, 1}));
}

} // namespace opensensor
