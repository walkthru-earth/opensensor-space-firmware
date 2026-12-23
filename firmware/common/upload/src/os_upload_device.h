#pragma once

// Device glue for the uploader (#81, #144). A PSA SHA-256 and an HTTPS
// transport on esp_http_client with the certificate bundle, or the owner's
// up.ca when one is set. The upload task (os_upload_task.h) owns both. Off
// unless CONFIG_OS_UPLOAD_ENABLE.

#include "os_upload_engine.h"
#include "os_upload_scratch.h"
#include "os_upload_sigv4.h"

#include <cstdint>

namespace opensensor::upload {

// True only when the image was built with CONFIG_OS_UPLOAD_ENABLE.
[[nodiscard]] bool enabled();

#if defined(ESP_PLATFORM)

class PsaSha256 final : public Sha256 {
public:
  PsaSha256();
  ~PsaSha256();
  PsaSha256(const PsaSha256 &) = delete;
  PsaSha256 &operator=(const PsaSha256 &) = delete;

  void begin() override;
  void update(std::span<const std::uint8_t> data) override;
  using Sha256::update;
  [[nodiscard]] bool finish(Digest &out) override;

private:
  // Opaque PSA operation, sized for psa_hash_operation_t.
  alignas(8) std::uint8_t operation_[256];
  bool ok_ = false;
};

// One DER certificate parses as X.509 (mbedtls_x509_crt_parse_der), the
// up.ca check. Heap for the parse only, freed before it returns.
[[nodiscard]] bool certificate_ok(std::span<const std::uint8_t> der);

// One HTTPS request per send(). The response body is never logged. The
// request buffers are a member, about 6 KiB, so the owner decides where they
// live. The upload task keeps the transport in its PSRAM block (#297). Never
// put one on a stack or in a static object, that is internal RAM.
class HttpsTransport final : public Transport {
public:
  // 30 s per request, the contract's `timeout` class.
  explicit HttpsTransport(int timeout_ms = 30000) : timeout_ms_(timeout_ms) {}

  [[nodiscard]] std::expected<HttpResponse, TransportFailure>
  send(const HttpRequest &request, std::span<char> body_out) override;

private:
  int timeout_ms_;
  TransportScratch scratch_{};
};

#endif

} // namespace opensensor::upload
