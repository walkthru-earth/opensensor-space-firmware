#pragma once

// One upload step (#81). Ties the policy, the target, the STS exchange, the
// request builder and the ledger together behind small interfaces, so the
// whole flow runs on the host against fakes for every target kind. The
// device supplies an HTTPS transport
// (os_upload_device.h) and, in the integration PR, an archive and a ledger
// routed through the storage worker, the only task that touches files.

#include "os_upload_http.h"
#include "os_upload_ledger.h"
#include "os_upload_policy.h"
#include "os_upload_request.h"
#include "os_upload_sigv4.h"
#include "os_upload_sts.h"
#include "os_upload_target.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>

namespace opensensor::upload {

// Credentials closer than this to expiry are refreshed first.
inline constexpr std::int64_t kRefreshMarginSeconds = 300;
inline constexpr std::size_t kResponseMax = 4096;
inline constexpr std::size_t kChunkBytes = 1024;

class Archive {
public:
  // Offers every file below the archive root to `next`. False on I/O error.
  [[nodiscard]] virtual bool list(NextFile &next) = 0;
  [[nodiscard]] virtual std::expected<std::size_t, IoError>
  read(std::string_view name, std::uint64_t offset,
       std::span<std::uint8_t> out) = 0;

protected:
  ~Archive() = default;
};

class Ledger : public LedgerView {
public:
  // Appends one line, adding a newline first after a torn tail. Never
  // rewrites or truncates earlier lines.
  [[nodiscard]] virtual bool append(const LedgerEntry &entry) = 0;

protected:
  ~Ledger() = default;
};

// The write only secrets of a target (upload round decision 3). Only the
// ones of the target kind are read.
struct Secrets {
  // SourceCoop. The board API key, a `<sck key>`. Only ever sent in the STS
  // body.
  std::string_view api_key{};
  // S3. A static access key, and a session token only when the store issued
  // temporary credentials.
  std::string_view access_key_id{};
  std::string_view secret_access_key{};
  std::string_view session_token{};
  // AzureSas. The container SAS query string, sent only as the PUT query.
  std::string_view sas{};
};

struct SessionConfig {
  Target target;
  // The key tree below the target prefix.
  Destination destination;
  // SourceCoop only.
  std::string_view role_arn{};
  std::string_view session_name{};
  Secrets secrets;
};

struct StepResult {
  Gate gate = Gate::Disabled;
  // Meaningful only when `gate == Gate::Run`.
  Outcome outcome = Outcome::NothingPending;
};

class Session {
public:
  Session(const SessionConfig &config, Sha256 &hash, Transport &transport,
          Archive &archive, Ledger &ledger)
      : config_(config), hash_(hash), transport_(transport), archive_(archive),
        ledger_(ledger) {}

  // At most one file per call. `utc_s` is only read when the gate opens.
  StepResult step(const Inputs &in, std::int64_t utc_s);

  [[nodiscard]] const PolicyState &state() const { return state_; }
  [[nodiscard]] bool has_credentials() const { return creds_.present(); }
  void forget_credentials() { creds_.wipe(); }

private:
  Outcome run(std::int64_t utc_s);
  // nullopt when fresh credentials are in place, else the failure.
  std::optional<Outcome> refresh(const ResolvedTarget &target,
                                 std::int64_t utc_s);
  Outcome put(std::string_view name, std::uint64_t bytes, std::int64_t utc_s);

  const SessionConfig &config_;
  Sha256 &hash_;
  Transport &transport_;
  Archive &archive_;
  Ledger &ledger_;
  PolicyState state_{};
  // SourceCoop STS credentials.
  Credentials creds_{};
  PutRequest request_{};
  std::array<char, kMaxObjectKey> key_{};
  std::array<char, kResponseMax> response_{};
  std::array<std::uint8_t, kChunkBytes> chunk_{};
};

} // namespace opensensor::upload
