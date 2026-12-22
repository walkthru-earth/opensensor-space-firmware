#pragma once

// Request buffers for the HTTPS transport (#81). Pure, so the host test can
// prove the wipe. The STS form body carries the API key, and the headers
// carry the session token and the signature, so every buffer is zeroed when
// a lease ends on any exit path.
//
// The scratch may live in PSRAM. At ESP-IDF 6.1.1 nothing below send() needs
// it in internal or DMA memory. esp_http_client copies the host, path, query
// and header strings to its own heap. A body chunk is copied by
// mbedtls_ssl_write into the TLS record buffer (ssl_msg.c) and, on plain
// http, by lwip_send, which always passes NETCONN_COPY (sockets.c). No hash
// reads the scratch, the engine hashes from its own chunk.

#include "os_upload_engine.h"
#include "os_upload_text.h"

#include <array>
#include <atomic>
#include <cstdint>

namespace opensensor::upload {

// The body chunk the transport copies into the socket.
inline constexpr std::size_t kTransportChunkBytes = 1024;
// esp_http_client buffer_size_tx. The request line and each single header
// line must fit it, else the client cuts the header without an error
// (esp_http_client.c and lib/http_header.c at the pinned ESP-IDF, unless
// CONFIG_ESP_HTTP_CLIENT_STRICT_HEADER_BUFFER). The longest header is the
// source.coop session token.
inline constexpr std::size_t kTxBufferBytes = 2560;
inline constexpr std::size_t kHeaderLineSlack = 3;
static_assert(sizeof("x-amz-security-token: \r\n") - 1 + kSessionTokenMax +
                      kHeaderLineSlack <=
                  kTxBufferBytes,
              "a full STS session token must fit one esp_http_client header");
// A request line longer than the buffer fails with "Out of buffer" and is
// never sent cut, so only the header needs the assert above.

struct TransportScratch {
  // The host, path and query, each with its NUL. The client gets them as
  // separate fields, never as one URL, so no URL with the SAS query ever
  // reaches its parser, which logs a URL it cannot parse at ERROR level.
  // The SAS is a secret too.
  std::array<char, kMaxHost + 1> host{};
  std::array<char, kPathMax + 1> path{};
  std::array<char, kMaxSas + 1> query{};
  std::array<char, 64> name{};
  // The longest header value, the STS session token, and its NUL.
  std::array<char, kSessionTokenMax + 1> value{};
  std::array<std::uint8_t, kTransportChunkBytes> chunk{};
  std::atomic<bool> busy{false};

  void wipe() {
    text::secure_zero(host);
    text::secure_zero(path);
    text::secure_zero(query);
    text::secure_zero(name);
    text::secure_zero(value);
    text::secure_zero(chunk);
  }
};

// Holds the scratch for one request. Only one lease at a time, a second one
// reports owned() == false and must not touch the buffers. The destructor
// wipes every buffer, so an early return cannot leave a secret behind.
class ScratchLease {
public:
  explicit ScratchLease(TransportScratch &scratch)
      : scratch_(scratch),
        owned_(!scratch.busy.exchange(true, std::memory_order_acquire)) {}
  ~ScratchLease() {
    if (!owned_)
      return;
    scratch_.wipe();
    scratch_.busy.store(false, std::memory_order_release);
  }
  ScratchLease(const ScratchLease &) = delete;
  ScratchLease &operator=(const ScratchLease &) = delete;

  [[nodiscard]] bool owned() const { return owned_; }

private:
  TransportScratch &scratch_;
  bool owned_;
};

} // namespace opensensor::upload
