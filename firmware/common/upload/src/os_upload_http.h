#pragma once

// The request and response a Transport carries (#81). Pure types, so the
// session and the request builders run on the host against fakes. The
// device transport is os_upload_device.h.

#include "os_upload_ledger.h"
#include "os_upload_sigv4.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>

namespace opensensor::upload {

enum class IoError : std::uint8_t { Failed };

class BodySource {
public:
  [[nodiscard]] virtual std::expected<std::size_t, IoError>
  read(std::uint64_t offset, std::span<std::uint8_t> out) = 0;

protected:
  ~BodySource() = default;
};

// Plain http is only ever built for an RFC 1918 IPv4 literal host behind
// Target::allow_http_lan, see os_upload_target.h. The transport checks the
// host again before it connects.
enum class Scheme : std::uint8_t { Https, Http };

struct HttpRequest {
  std::string_view method{};
  Scheme scheme = Scheme::Https;
  std::string_view host{};
  // 0 is the scheme default. esp_http_client writes "Host: host:port" for
  // any port but 80 and 443, which is the value the signer signs.
  std::uint16_t port = 0;
  // Already encoded, sent as is.
  std::string_view path{};
  // Sent after '?' when not empty. An Azure SAS is a secret, so the
  // transport never logs the URL.
  std::string_view query{};
  // Sent as given. `host` and `content-length` come from the transport.
  std::span<const Header> headers{};
  std::uint64_t body_bytes = 0;
  BodySource *body = nullptr;
  // up.ca, a PEM the target trusts instead of the certificate bundle. Empty
  // uses the bundle. Not a secret.
  std::string_view ca_pem{};
};

struct HttpResponse {
  int status = 0;
  std::size_t body_bytes = 0;
  // The body filled body_out before it ended, or could not be read to its
  // end. The status still holds.
  bool truncated = false;
  std::array<char, kMaxEtag + 4> etag{};
  std::size_t etag_bytes = 0;

  [[nodiscard]] std::string_view etag_view() const {
    return {etag.data(), etag_bytes};
  }
};

// Why a request got no reply. Dns, Connect, Tls and Timeout are the
// contract classes of the same names. Io is a connection that broke after it
// opened, Body a request the transport refused or a body source that failed,
// Busy a second request while one is in flight.
enum class TransportError : std::uint8_t {
  Connect,
  Io,
  Body,
  Busy,
  Dns,
  Tls,
  Timeout,
};

// A request with no reply. `body_sent` says the whole body was written first,
// so the store may hold it although no answer came (0007).
struct TransportFailure {
  TransportError error = TransportError::Connect;
  bool body_sent = false;
};

class Transport {
public:
  // Sends the request, then reads up to `body_out.size()` response bytes. A
  // reply means the whole body was written.
  [[nodiscard]] virtual std::expected<HttpResponse, TransportFailure>
  send(const HttpRequest &request, std::span<char> body_out) = 0;

protected:
  ~Transport() = default;
};

} // namespace opensensor::upload
