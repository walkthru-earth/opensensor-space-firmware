#include "ota_transfer.h"

#include "sync_codec.h"

#include <algorithm>
#include <compare>
#include <cstdint>
#include <optional>

namespace opensensor::ota {
namespace {
using sync::get_u16;
using sync::get_u32;
using sync::put_u16;
using sync::put_u32;

// ble::Error values, kept in step by static_asserts in ota_lan.cpp.
constexpr std::uint8_t kCodeMalformed = 1;
constexpr std::uint8_t kCodeBadHandle = 5;
constexpr std::uint8_t kCodeRange = 6;
constexpr std::uint8_t kCodeBusy = 7;
constexpr std::uint8_t kCodeStorage = 8;
constexpr std::uint8_t kCodeUnknownOp = 11;
constexpr std::uint8_t kCodeImageRejected = 18;

bool sink_complete(const Sink &sink) {
  return sink.begin && sink.write && sink.digest && sink.staged_version &&
         sink.finish && sink.activate && sink.revert && sink.abort;
}

constexpr bool is_digit(char c) { return c >= '0' && c <= '9'; }
constexpr bool is_identifier_char(char c) {
  return is_digit(c) || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         c == '-';
}
bool all_digits(std::string_view text) {
  return !text.empty() && std::all_of(text.begin(), text.end(), is_digit);
}

// A dot separated identifier list, each identifier non empty and of
// [0-9A-Za-z-]. A numeric pre-release identifier has no leading zero, a build
// identifier may.
bool valid_identifiers(std::string_view list, bool leading_zero_ok) {
  while (true) {
    const auto dot = list.find('.');
    const auto id = list.substr(0, dot);
    if (id.empty() || !std::all_of(id.begin(), id.end(), is_identifier_char) ||
        (!leading_zero_ok && all_digits(id) && id.size() > 1 && id[0] == '0'))
      return false;
    if (dot == std::string_view::npos)
      return true;
    list.remove_prefix(dot + 1);
  }
}

std::expected<std::uint32_t, VersionError> parse_number(std::string_view text) {
  if (!all_digits(text) || (text.size() > 1 && text[0] == '0'))
    return std::unexpected(VersionError::Syntax);
  std::uint32_t value = 0;
  for (const char c : text) {
    const auto digit = static_cast<std::uint32_t>(c - '0');
    if (value > (UINT32_MAX - digit) / 10)
      return std::unexpected(VersionError::Overflow);
    value = value * 10 + digit;
  }
  return value;
}

constexpr bool is_hex_lower(char c) {
  return is_digit(c) || (c >= 'a' && c <= 'f');
}

// git describe's "-N-g<hash>" at the end of `text`, abbreviated to 4 to 64
// lowercase hex digits (SHA-1 or SHA-256), N without leading zeros.
struct Describe {
  std::string_view tag;   // text before the suffix
  std::string_view count; // N
};
std::optional<Describe> split_describe(std::string_view text) {
  constexpr std::size_t kMinHash = 4;
  constexpr std::size_t kMaxHash = 64;
  const auto g = text.rfind("-g");
  if (g == std::string_view::npos || g == 0)
    return std::nullopt;
  const auto hash = text.substr(g + 2);
  if (hash.size() < kMinHash || hash.size() > kMaxHash ||
      !std::all_of(hash.begin(), hash.end(), is_hex_lower))
    return std::nullopt;
  const auto dash = text.rfind('-', g - 1);
  if (dash == std::string_view::npos)
    return std::nullopt;
  const auto count = text.substr(dash + 1, g - dash - 1);
  if (!all_digits(count) || (count.size() > 1 && count[0] == '0'))
    return std::nullopt;
  return Describe{.tag = text.substr(0, dash), .count = count};
}

// One pre-release identifier against another, Semantic Versioning 2.0.0
// section 11.4.1 to 11.4.3.
std::strong_ordering compare_identifier(std::string_view a,
                                        std::string_view b) {
  const bool a_number = all_digits(a);
  const bool b_number = all_digits(b);
  if (a_number && b_number) {
    // No leading zeros, so the longer number is the larger one. Compared as
    // text, any length orders without overflow.
    if (a.size() != b.size())
      return a.size() <=> b.size();
    return a <=> b;
  }
  if (a_number != b_number)
    return a_number ? std::strong_ordering::less
                    : std::strong_ordering::greater;
  return a <=> b;
}
} // namespace

std::expected<Version, VersionError> parse_version(std::string_view text) {
  if (text.starts_with('v'))
    text.remove_prefix(1);
  // git describe --dirty marks a tree with uncommitted changes. It is not
  // part of the order.
  if (text.ends_with("-dirty"))
    text.remove_suffix(6);
  std::uint32_t commits = 0;
  if (const auto describe = split_describe(text)) {
    const auto count = parse_number(describe->count);
    if (!count)
      return std::unexpected(count.error());
    commits = *count;
    text = describe->tag;
  }
  if (const auto plus = text.find('+'); plus != std::string_view::npos) {
    if (!valid_identifiers(text.substr(plus + 1), true))
      return std::unexpected(VersionError::Syntax);
    text = text.substr(0, plus);
  }
  Version version{.commits = commits};
  if (const auto dash = text.find('-'); dash != std::string_view::npos) {
    version.pre_release = text.substr(dash + 1);
    if (!valid_identifiers(version.pre_release, false))
      return std::unexpected(VersionError::Syntax);
    text = text.substr(0, dash);
  }
  for (std::size_t i = 0; i < version.core.size(); ++i) {
    const auto dot = text.find('.');
    const bool last = i + 1 == version.core.size();
    if (last != (dot == std::string_view::npos))
      return std::unexpected(VersionError::Syntax);
    const auto number = parse_number(text.substr(0, dot));
    if (!number)
      return std::unexpected(number.error());
    version.core[i] = *number;
    if (!last)
      text.remove_prefix(dot + 1);
  }
  return version;
}

std::expected<Version, VersionError>
parse_version_field(std::span<const char, kVersionBytes> field) {
  const auto end = std::find(field.begin(), field.end(), '\0');
  if (end == field.end())
    return std::unexpected(VersionError::Unterminated);
  return parse_version(
      {field.data(), static_cast<std::size_t>(end - field.begin())});
}

namespace {
// Semantic Versioning precedence of the tags alone.
std::strong_ordering compare_tags(const Version &a, const Version &b) {
  if (const auto core = a.core <=> b.core; core != 0)
    return core;
  // A release ranks above every pre-release of the same core.
  const bool a_release = a.pre_release.empty();
  const bool b_release = b.pre_release.empty();
  if (a_release && b_release)
    return std::strong_ordering::equal;
  if (a_release || b_release)
    return a_release ? std::strong_ordering::greater
                     : std::strong_ordering::less;
  auto left = a.pre_release;
  auto right = b.pre_release;
  while (true) {
    const auto left_dot = left.find('.');
    const auto right_dot = right.find('.');
    const auto order = compare_identifier(left.substr(0, left_dot),
                                          right.substr(0, right_dot));
    if (order != 0)
      return order;
    const bool left_done = left_dot == std::string_view::npos;
    const bool right_done = right_dot == std::string_view::npos;
    // Equal so far, so the shorter list ranks lower.
    if (left_done && right_done)
      return std::strong_ordering::equal;
    if (left_done || right_done)
      return left_done ? std::strong_ordering::less
                       : std::strong_ordering::greater;
    left.remove_prefix(left_dot + 1);
    right.remove_prefix(right_dot + 1);
  }
}
} // namespace

std::strong_ordering compare_versions(const Version &a, const Version &b) {
  if (const auto tag = compare_tags(a, b); tag != 0)
    return tag;
  return a.commits <=> b.commits;
}

VersionRule version_rule(std::span<const char> running) {
  return parse_version({running.data(), running.size()})
             ? VersionRule::On
             : VersionRule::OffRunningUntagged;
}

WireError wire_error(Error error) {
  switch (error) {
  case Error::Malformed:
    return {.code = kCodeMalformed, .detail = "ota"};
  case Error::UnknownOp:
    return {.code = kCodeUnknownOp, .detail = nullptr};
  case Error::NoTarget:
    return {.code = kCodeStorage, .detail = "no-slot"};
  case Error::Busy:
    return {.code = kCodeBusy, .detail = "ota-owner"};
  case Error::RebootPending:
    return {.code = kCodeBusy, .detail = "reboot-pending"};
  case Error::NotActive:
    return {.code = kCodeBadHandle, .detail = "ota-idle"};
  case Error::Size:
    return {.code = kCodeRange, .detail = "size"};
  case Error::Offset:
    return {.code = kCodeRange, .detail = "offset"};
  case Error::Overrun:
    return {.code = kCodeRange, .detail = "overrun"};
  case Error::Header:
    return {.code = kCodeImageRejected, .detail = "header"};
  case Error::Chip:
    return {.code = kCodeImageRejected, .detail = "chip"};
  case Error::Project:
    return {.code = kCodeImageRejected, .detail = "project"};
  case Error::Incomplete:
    return {.code = kCodeRange, .detail = "incomplete"};
  case Error::Digest:
    return {.code = kCodeImageRejected, .detail = "digest"};
  case Error::Flash:
    return {.code = kCodeStorage, .detail = "flash"};
  case Error::Verify:
    return {.code = kCodeImageRejected, .detail = "verify"};
  case Error::Activate:
    return {.code = kCodeStorage, .detail = "boot"};
  case Error::Version:
    return {.code = kCodeImageRejected, .detail = "version"};
  case Error::Downgrade:
    return {.code = kCodeImageRejected, .detail = "downgrade"};
  }
  return {.code = kCodeMalformed, .detail = "ota"};
}

Progress Transfer::progress() const {
  return {.phase = phase_,
          .next_offset = next_,
          .size = size_,
          .slot_bytes = target_.slot_bytes};
}

void Transfer::reset() {
  phase_ = Phase::Idle;
  owner_ = 0;
  released_ = false;
  size_ = 0;
  next_ = 0;
  declared_ = {};
}

void Transfer::note_progress() const {
  if (sink_.progress)
    sink_.progress(sink_.context);
}

Error Transfer::fail(Error error) {
  if (phase_ == Phase::Receiving) {
    sink_.abort(sink_.context);
    reset();
  }
  return error;
}

bool Transfer::drop_owner(Owner gone) {
  if (phase_ != Phase::Receiving || owner_ != gone)
    return false;
  static_cast<void>(fail(Error::Busy));
  return true;
}

bool Transfer::release_staged(Owner gone) {
  if (phase_ != Phase::Ready || owner_ != gone || released_)
    return false;
  released_ = true;
  return true;
}

std::expected<void, Error>
Transfer::check_header(std::span<const std::uint8_t> first) const {
  if (first.size() < kHeaderBytes || first[0] != kImageMagic ||
      get_u32(first.data() + kAppDescOffset) != kAppDescMagic)
    return std::unexpected(Error::Header);
  if (get_u16(first.data() + kChipIdOffset) != target_.chip_id)
    return std::unexpected(Error::Chip);
  // project_name is NUL padded. It must equal ours exactly, so a prefix such
  // as "opensensor" never matches "opensensor_cores3".
  const auto *name = first.data() + kProjectNameOffset;
  const auto &ours = target_.project_name;
  if (ours.size() >= kProjectNameBytes ||
      !std::equal(ours.begin(), ours.end(), name,
                  [](char a, std::uint8_t b) {
                    return static_cast<std::uint8_t>(a) == b;
                  }) ||
      name[ours.size()] != 0)
    return std::unexpected(Error::Project);
  VersionField staged{};
  std::copy_n(first.begin() + kVersionOffset, kVersionBytes, staged.begin());
  return check_version(staged);
}

std::expected<void, Error>
Transfer::check_version(std::span<const char, kVersionBytes> staged) const {
  const auto running =
      parse_version({target_.version.data(), target_.version.size()});
  // An untagged running build has no order to keep, so the rule is off and
  // any image is taken (VersionRule::OffRunningUntagged).
  if (!running)
    return {};
  const auto image = parse_version_field(staged);
  if (!image)
    return std::unexpected(Error::Version);
  // An equal version is a reflash of the same release and is allowed.
  if (compare_versions(*image, *running) < 0)
    return std::unexpected(Error::Downgrade);
  return {};
}

std::expected<Progress, Error>
Transfer::begin(std::span<const std::uint8_t> body, Owner requester) {
  if (phase_ == Phase::Ready)
    return std::unexpected(Error::RebootPending);
  if (phase_ == Phase::Receiving && owner_ != requester)
    return std::unexpected(Error::Busy);
  // The owner may restart. Close the old handle before the new one opens.
  static_cast<void>(fail(Error::Busy));
  if (body.size() != kBeginBodyBytes)
    return std::unexpected(Error::Malformed);
  if (!target_.slot_bytes || target_.project_name.empty() ||
      !sink_complete(sink_))
    return std::unexpected(Error::NoTarget);
  const std::uint32_t size = get_u32(body.data());
  if (size < kHeaderBytes || size > target_.slot_bytes)
    return std::unexpected(Error::Size);
  if (!sink_.begin(sink_.context, size))
    return std::unexpected(Error::Flash);
  phase_ = Phase::Receiving;
  owner_ = requester;
  released_ = false;
  size_ = size;
  next_ = 0;
  std::copy_n(body.begin() + 4, kDigestBytes, declared_.begin());
  return progress();
}

std::expected<Progress, Error>
Transfer::write(std::span<const std::uint8_t> body) {
  if (body.size() <= 4 || body.size() - 4 > kMaxChunk)
    return std::unexpected(fail(Error::Malformed));
  const std::uint32_t offset = get_u32(body.data());
  const auto data = body.subspan(4);
  if (offset != next_)
    return std::unexpected(fail(Error::Offset));
  if (data.size() > size_ - next_)
    return std::unexpected(fail(Error::Overrun));
  if (next_ == 0) {
    if (const auto header = check_header(data); !header)
      return std::unexpected(fail(header.error()));
  }
  if (!sink_.write(sink_.context, data))
    return std::unexpected(fail(Error::Flash));
  next_ += static_cast<std::uint32_t>(data.size());
  return progress();
}

std::expected<Progress, Error> Transfer::finish() {
  if (next_ != size_)
    return std::unexpected(fail(Error::Incomplete));
  // esp_ota_end first, so every buffered byte is in flash before the read
  // back, and the image has passed ESP-IDF's own checks. Both read the whole
  // image, so progress runs on each side of them.
  note_progress();
  const auto finished = sink_.finish(sink_.context);
  note_progress();
  if (!finished)
    return std::unexpected(fail(Error::Verify));
  const auto digest = sink_.digest(sink_.context, size_);
  note_progress();
  if (!digest)
    return std::unexpected(fail(Error::Flash));
  if (*digest != declared_)
    return std::unexpected(fail(Error::Digest));
  // The version rule again, on the app description the bootloader will boot,
  // read from the slot. Refused here, otadata is never written.
  const auto staged = sink_.staged_version(sink_.context);
  if (!staged)
    return std::unexpected(fail(Error::Flash));
  if (const auto version = check_version(*staged); !version)
    return std::unexpected(fail(version.error()));
  if (!sink_.activate(sink_.context))
    return std::unexpected(fail(Error::Activate));
  phase_ = Phase::Ready;
  return progress();
}

std::expected<Progress, Error> Transfer::cancel() {
  if (phase_ == Phase::Ready) {
    if (!sink_.revert(sink_.context))
      return std::unexpected(Error::Activate);
    reset();
    return progress();
  }
  static_cast<void>(fail(Error::Busy));
  return progress();
}

std::expected<Progress, Error>
Transfer::handle(std::span<const std::uint8_t> request, Owner requester) {
  if (request.empty())
    return std::unexpected(Error::Malformed);
  const std::uint8_t op = request[0];
  const auto body = request.subspan(1);
  if (op == kOpBegin)
    return begin(body, requester);
  if (op != kOpWrite && op != kOpEnd && op != kOpCancel)
    return std::unexpected(Error::UnknownOp);
  // Cancel with nothing staged is a no-op for any session. A staged image is
  // cancelled by the session that staged it, or by any session once that one
  // closed (release_staged), so another app cannot undo a running update.
  if (op == kOpCancel && phase_ == Phase::Idle)
    return cancel();
  if (op == kOpCancel && phase_ == Phase::Ready) {
    if (requester != owner_ && !released_)
      return std::unexpected(Error::Busy);
    return cancel();
  }
  if (phase_ == Phase::Idle)
    return std::unexpected(Error::NotActive);
  if (phase_ == Phase::Ready)
    return op == kOpEnd ? std::expected<Progress, Error>(progress())
                        : std::unexpected(Error::RebootPending);
  if (requester != owner_)
    return std::unexpected(Error::Busy);
  if (op == kOpWrite)
    return write(body);
  if (op == kOpCancel)
    return cancel();
  if (!body.empty())
    return std::unexpected(fail(Error::Malformed));
  return finish();
}

std::size_t encode_state(const Progress &progress,
                         std::span<std::uint8_t, kStateBytes> out) {
  out[0] = kFrameState;
  out[1] = static_cast<std::uint8_t>(progress.phase);
  put_u32(out.data() + 2, progress.next_offset);
  put_u32(out.data() + 6, progress.size);
  put_u32(out.data() + 10, progress.slot_bytes);
  put_u16(out.data() + 14, static_cast<std::uint16_t>(kMaxChunk));
  return kStateBytes;
}

} // namespace opensensor::ota
