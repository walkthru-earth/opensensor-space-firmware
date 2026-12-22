#include "os_upload_device.h"

#include "sdkconfig.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_tls_errors.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <new>

namespace opensensor::upload {

bool enabled() {
#if defined(CONFIG_OS_UPLOAD_ENABLE)
  return true;
#else
  return false;
#endif
}

namespace {

static_assert(sizeof(psa_hash_operation_t) <= 256);
static_assert(alignof(psa_hash_operation_t) <= 8);

psa_hash_operation_t &operation(std::uint8_t *storage) {
  return *std::launder(reinterpret_cast<psa_hash_operation_t *>(storage));
}

bool iequals(const char *a, std::string_view b) {
  for (const char c : b) {
    const char x = *a++;
    const auto lower = [](char v) {
      return v >= 'A' && v <= 'Z' ? static_cast<char>(v - 'A' + 'a') : v;
    };
    if (x == '\0' || lower(x) != lower(c))
      return false;
  }
  return *a == '\0';
}

// Copies a view into a NUL terminated buffer. False when it does not fit.
template <std::size_t N>
bool terminated(std::string_view text, std::array<char, N> &out) {
  if (text.size() + 1 > N)
    return false;
  std::copy(text.begin(), text.end(), out.begin());
  out[text.size()] = '\0';
  return true;
}

esp_err_t on_event(esp_http_client_event_t *event) {
  if (event->event_id != HTTP_EVENT_ON_HEADER || event->user_data == nullptr ||
      event->header_key == nullptr || event->header_value == nullptr)
    return ESP_OK;
  if (!iequals(event->header_key, "etag"))
    return ESP_OK;
  auto &response = *static_cast<HttpResponse *>(event->user_data);
  const std::string_view value(event->header_value);
  // An oversized ETag is dropped, the ledger then records "-".
  if (value.size() <= response.etag.size()) {
    std::copy(value.begin(), value.end(), response.etag.begin());
    response.etag_bytes = value.size();
  }
  return ESP_OK;
}

// The contract class of a failed open (dns, connect, tls or timeout), from
// the esp-tls error the client kept. Only the error code is read, never a
// message, so nothing of the request reaches a log.
TransportError open_error(esp_http_client_handle_t client, esp_err_t opened) {
  if (opened == ESP_ERR_HTTP_EAGAIN)
    return TransportError::Timeout;
  int tls_code = 0;
  int tls_flags = 0;
  const esp_err_t last = esp_http_client_get_and_clear_last_tls_error(
      client, &tls_code, &tls_flags);
  switch (last) {
  case ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME:
    return TransportError::Dns;
  case ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT:
  case ESP_ERR_ESP_TLS_SERVER_HANDSHAKE_TIMEOUT:
    return TransportError::Timeout;
  case ESP_ERR_ESP_TLS_CANNOT_CREATE_SOCKET:
  case ESP_ERR_ESP_TLS_UNSUPPORTED_PROTOCOL_FAMILY:
  case ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST:
  case ESP_ERR_ESP_TLS_SOCKET_SETOPT_FAILED:
  case ESP_ERR_ESP_TLS_TCP_CLOSED_FIN:
  case ESP_OK:
    return TransportError::Connect;
  default:
    // The mbedtls handshake and certificate errors.
    return TransportError::Tls;
  }
}

// A write or read that failed after the connection opened. A socket
// timeout is the contract's `timeout`, anything else a broken connection.
TransportError io_error(esp_http_client_handle_t client) {
  const int error = esp_http_client_get_errno(client);
  return error == EAGAIN || error == ETIMEDOUT ? TransportError::Timeout
                                               : TransportError::Io;
}

} // namespace

PsaSha256::PsaSha256() {
  ok_ = psa_crypto_init() == PSA_SUCCESS;
  new (operation_) psa_hash_operation_t(PSA_HASH_OPERATION_INIT);
}

PsaSha256::~PsaSha256() {
  psa_hash_abort(&operation(operation_));
  operation(operation_).~psa_hash_operation_t();
}

void PsaSha256::begin() {
  psa_hash_operation_t &op = operation(operation_);
  psa_hash_abort(&op);
  op = PSA_HASH_OPERATION_INIT;
  ok_ = psa_crypto_init() == PSA_SUCCESS &&
        psa_hash_setup(&op, PSA_ALG_SHA_256) == PSA_SUCCESS;
}

void PsaSha256::update(std::span<const std::uint8_t> data) {
  if (ok_ && !data.empty())
    ok_ = psa_hash_update(&operation(operation_), data.data(), data.size()) ==
          PSA_SUCCESS;
}

bool PsaSha256::finish(Digest &out) {
  if (!ok_) {
    psa_hash_abort(&operation(operation_));
    return false;
  }
  std::size_t length = 0;
  ok_ = psa_hash_finish(&operation(operation_), out.data(), out.size(),
                        &length) == PSA_SUCCESS &&
        length == out.size();
  return ok_;
}

std::expected<HttpResponse, TransportFailure>
HttpsTransport::send(const HttpRequest &request, std::span<char> body_out) {
  // Every return before the write loop ends has sent less than the body.
  const auto refused = [](TransportError error) {
    return std::unexpected(TransportFailure{.error = error});
  };
  if (request.body_bytes > static_cast<std::uint64_t>(INT_MAX) ||
      (request.body_bytes > 0 && request.body == nullptr) ||
      !request.path.starts_with('/'))
    return refused(TransportError::Body);
  // The lease wipes every buffer of the scratch on each return below.
  TransportScratch &scratch = scratch_;
  const ScratchLease lease(scratch);
  if (!lease.owned())
    return refused(TransportError::Busy);
  esp_http_client_method_t method = HTTP_METHOD_GET;
  if (request.method == "PUT")
    method = HTTP_METHOD_PUT;
  else if (request.method == "POST")
    method = HTTP_METHOD_POST;
  else if (request.method != "GET")
    return refused(TransportError::Body);

  // Checked again here, so no caller can send a body over plain http to a
  // host that is not an RFC 1918 IPv4 literal.
  if (!http_allowed(request.scheme, request.host))
    return refused(TransportError::Connect);
  const bool https = request.scheme == Scheme::Https;
  // Host, path and query go in separately (esp_http_client_init takes the
  // host and path branch). A URL in the config would go through the
  // client's URL setter, which logs the whole URL, the SAS query with it,
  // when it fails to parse one (esp_http_client.c at the pinned ESP-IDF).
  // tools/test_upload.py refuses any URL use in this file.
  if (!terminated(request.host, scratch.host) ||
      !terminated(request.path, scratch.path) ||
      !terminated(request.query, scratch.query))
    return refused(TransportError::Body);

#if CONFIG_LOG_MAXIMUM_LEVEL > 3
  // A build that compiles debug logs in also compiles the client's
  // "Write header" line, which prints the request line (the SAS) and every
  // header (Authorization, the STS token). Keep that tag at INFO.
  esp_log_level_set("HTTP_CLIENT", ESP_LOG_INFO);
#endif

  HttpResponse response;
  // Zeroed, then set by name. The SDK struct grows between releases.
  esp_http_client_config_t config{};
  config.host = scratch.host.data();
  config.port = request.port;
  config.path = scratch.path.data();
  // An empty query means none, a NULL leaves the request line without '?'.
  config.query = request.query.empty() ? nullptr : scratch.query.data();
  config.user_agent = "opensensor-space-firmware";
  config.method = method;
  config.timeout_ms = timeout_ms_;
  config.disable_auto_redirect = true;
  config.event_handler = on_event;
  config.transport_type =
      https ? HTTP_TRANSPORT_OVER_SSL : HTTP_TRANSPORT_OVER_TCP;
  // The request line holds the encoded path and the SAS query, and every
  // header line must fit too (kTxBufferBytes in os_upload_scratch.h).
  config.buffer_size_tx = static_cast<int>(kTxBufferBytes);
  config.user_data = &response;
  if (!request.ca_pem.empty()) {
    // up.ca. The owner's CA alone, never the bundle as well. The PEM sits
    // in a NUL terminated TargetText, and cert_len counts the NUL as
    // esp_tls wants for PEM.
    config.cert_pem = request.ca_pem.data();
    config.cert_len = request.ca_pem.size() + 1;
  } else {
    config.crt_bundle_attach = esp_crt_bundle_attach;
  }
  config.keep_alive_enable = false;
  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (client == nullptr)
    return refused(TransportError::Connect);
  // The lease wipes the scratch after this returns.
  bool body_sent = false;
  const auto fail = [&](TransportError error) {
    esp_http_client_cleanup(client);
    return std::unexpected(
        TransportFailure{.error = error, .body_sent = body_sent});
  };

  for (const Header &header : request.headers) {
    // The client writes Host and Content-Length itself.
    if (header.name == "host" || header.name == "content-length")
      continue;
    // A CR or LF in a value would split the request (header injection).
    if (!text::header_safe(header.name, header.value) ||
        !terminated(header.name, scratch.name) ||
        !terminated(header.value, scratch.value) ||
        esp_http_client_set_header(client, scratch.name.data(),
                                   scratch.value.data()) != ESP_OK)
      return fail(TransportError::Body);
  }
  // The token and signature are copied by the client, drop ours now.
  text::secure_zero(scratch.value);

  const int length = static_cast<int>(request.body_bytes);
  if (const esp_err_t opened = esp_http_client_open(client, length);
      opened != ESP_OK)
    return fail(open_error(client, opened));
  std::uint64_t offset = 0;
  while (offset < request.body_bytes) {
    const auto got = request.body->read(offset, scratch.chunk);
    if (!got || *got == 0)
      return fail(TransportError::Body);
    const int want = static_cast<int>(
        std::min<std::uint64_t>(*got, request.body_bytes - offset));
    int written = 0;
    while (written < want) {
      const int n = esp_http_client_write(
          client,
          reinterpret_cast<const char *>(scratch.chunk.data()) + written,
          want - written);
      if (n <= 0)
        return fail(io_error(client));
      written += n;
    }
    offset += static_cast<std::uint64_t>(want);
  }
  // From here on the store may have the object, whatever comes back (0007).
  body_sent = true;

  if (const auto fetched = esp_http_client_fetch_headers(client); fetched < 0)
    return fail(fetched == -ESP_ERR_HTTP_EAGAIN ? TransportError::Timeout
                                                : io_error(client));
  response.status = esp_http_client_get_status_code(client);
  // The body is kept for the caller and never logged.
  while (response.body_bytes < body_out.size()) {
    const int n = esp_http_client_read(
        client, body_out.data() + response.body_bytes,
        static_cast<int>(std::min<std::size_t>(
            body_out.size() - response.body_bytes, INT_MAX)));
    if (n < 0) {
      // The status is in. A body that cannot be read counts as cut short,
      // so the caller still classifies the reply by its status (a 403
      // stops whether or not its body reads).
      response.truncated = true;
      break;
    }
    if (n == 0)
      break;
    response.body_bytes += static_cast<std::size_t>(n);
  }
  if (response.body_bytes == body_out.size() &&
      !esp_http_client_is_complete_data_received(client))
    response.truncated = true;
  esp_http_client_close(client);
  esp_http_client_cleanup(client);
  return response;
}

bool certificate_ok(std::span<const std::uint8_t> der) {
  mbedtls_x509_crt crt;
  mbedtls_x509_crt_init(&crt);
  const bool ok = !der.empty() &&
                  mbedtls_x509_crt_parse_der(&crt, der.data(), der.size()) == 0;
  mbedtls_x509_crt_free(&crt);
  return ok;
}

} // namespace opensensor::upload
