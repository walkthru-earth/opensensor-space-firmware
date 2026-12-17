// Host tests for the LAN OTA rules in firmware/common/src/ota_transfer.h.

#include "ota_transfer.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ota = opensensor::ota;

namespace {
int failures = 0;

#define CHECK(condition)                                                       \
  do {                                                                         \
    if (!(condition)) {                                                        \
      std::fprintf(stderr, "%s:%d CHECK failed: %s\n", __FILE__, __LINE__,     \
                   #condition);                                                \
      ++failures;                                                              \
    }                                                                          \
  } while (0)

constexpr std::string_view kProject = "opensensor_waveshare";
constexpr std::string_view kRunning = "v1.2.0";
constexpr std::uint16_t kChip = 0x0009;
constexpr std::uint32_t kSlot = 0x600000;

struct FakeFlash {
  std::vector<std::uint8_t> written;
  ota::Digest digest{};
  bool fail_begin = false;
  bool fail_write = false;
  bool fail_digest = false;
  bool fail_finish = false;
  bool fail_activate = false;
  bool fail_revert = false;
  bool fail_staged_version = false;
  // What the slot's app description holds in place of the written header, to
  // prove the OTA_END check reads the slot.
  std::optional<std::string> slot_version;
  int begins = 0;
  int writes = 0;
  int finishes = 0;
  int digests = 0;
  int activates = 0;
  int reverts = 0;
  int aborts = 0;
  int progresses = 0;
  std::uint32_t begun_size = 0;
  // OTA_END steps in order, f finish, d digest, v staged version, a
  // activate, p progress.
  std::string trace;
};

FakeFlash &flash_of(void *context) {
  return *static_cast<FakeFlash *>(context);
}

std::expected<void, ota::SinkError> fail_if(bool fail) {
  if (fail)
    return std::unexpected(ota::SinkError::Failed);
  return {};
}

ota::Sink sink_for(FakeFlash &flash) {
  return {
      .context = &flash,
      .begin =
          [](void *context, std::uint32_t size) {
            auto &f = flash_of(context);
            ++f.begins;
            f.begun_size = size;
            f.written.clear();
            return fail_if(f.fail_begin);
          },
      .write =
          [](void *context, std::span<const std::uint8_t> data) {
            auto &f = flash_of(context);
            ++f.writes;
            if (f.fail_write)
              return fail_if(true);
            f.written.insert(f.written.end(), data.begin(), data.end());
            return fail_if(false);
          },
      .digest = [](void *context, std::uint32_t size)
          -> std::expected<ota::Digest, ota::SinkError> {
        auto &f = flash_of(context);
        ++f.digests;
        f.trace += 'd';
        if (f.fail_digest || size != f.written.size())
          return std::unexpected(ota::SinkError::Failed);
        return f.digest;
      },
      .staged_version = [](void *context)
          -> std::expected<ota::VersionField, ota::SinkError> {
        auto &f = flash_of(context);
        f.trace += 'v';
        ota::VersionField field{};
        if (f.fail_staged_version ||
            f.written.size() < ota::kVersionOffset + ota::kVersionBytes)
          return std::unexpected(ota::SinkError::Failed);
        if (f.slot_version) {
          std::copy_n(f.slot_version->begin(),
                      std::min(f.slot_version->size(), field.size()),
                      field.begin());
          return field;
        }
        std::copy_n(f.written.begin() + ota::kVersionOffset, field.size(),
                    field.begin());
        return field;
      },
      .finish =
          [](void *context) {
            auto &f = flash_of(context);
            ++f.finishes;
            f.trace += 'f';
            return fail_if(f.fail_finish);
          },
      .activate =
          [](void *context) {
            auto &f = flash_of(context);
            ++f.activates;
            f.trace += 'a';
            return fail_if(f.fail_activate);
          },
      .revert =
          [](void *context) {
            auto &f = flash_of(context);
            ++f.reverts;
            return fail_if(f.fail_revert);
          },
      .abort = [](void *context) { ++flash_of(context).aborts; },
      .progress =
          [](void *context) {
            auto &f = flash_of(context);
            ++f.progresses;
            f.trace += 'p';
          },
  };
}

ota::Target target(std::string_view running = kRunning) {
  return {.slot_bytes = kSlot,
          .chip_id = kChip,
          .project_name = {kProject.data(), kProject.size()},
          .version = {running.data(), running.size()}};
}

// A fake app image. The digest is a stand in, the state machine only compares
// what the sink reads back with what OTA_BEGIN declared.
std::vector<std::uint8_t> image(std::size_t size,
                                std::string_view project = kProject,
                                std::uint16_t chip = kChip,
                                std::string_view version = kRunning) {
  std::vector<std::uint8_t> bytes(size);
  for (std::size_t i = 0; i < size; ++i)
    bytes[i] = static_cast<std::uint8_t>(i * 7 + 3);
  bytes[0] = ota::kImageMagic;
  bytes[ota::kChipIdOffset] = static_cast<std::uint8_t>(chip & 0xff);
  bytes[ota::kChipIdOffset + 1] = static_cast<std::uint8_t>(chip >> 8);
  const std::uint32_t magic = ota::kAppDescMagic;
  for (unsigned i = 0; i < 4; ++i)
    bytes[ota::kAppDescOffset + i] =
        static_cast<std::uint8_t>((magic >> (8 * i)) & 0xff);
  std::memset(bytes.data() + ota::kProjectNameOffset, 0,
              ota::kProjectNameBytes);
  std::memcpy(bytes.data() + ota::kProjectNameOffset, project.data(),
              project.size());
  std::memset(bytes.data() + ota::kVersionOffset, 0, ota::kVersionBytes);
  std::memcpy(bytes.data() + ota::kVersionOffset, version.data(),
              std::min(version.size(), ota::kVersionBytes));
  return bytes;
}

ota::Digest digest_a() {
  ota::Digest d{};
  for (std::size_t i = 0; i < d.size(); ++i)
    d[i] = static_cast<std::uint8_t>(0xa0 + i);
  return d;
}

std::vector<std::uint8_t> begin_request(std::uint32_t size,
                                        const ota::Digest &digest) {
  std::vector<std::uint8_t> r{ota::kOpBegin};
  for (unsigned i = 0; i < 4; ++i)
    r.push_back(static_cast<std::uint8_t>((size >> (8 * i)) & 0xff));
  r.insert(r.end(), digest.begin(), digest.end());
  return r;
}

std::vector<std::uint8_t> write_request(std::uint32_t offset,
                                        std::span<const std::uint8_t> data) {
  std::vector<std::uint8_t> r{ota::kOpWrite};
  for (unsigned i = 0; i < 4; ++i)
    r.push_back(static_cast<std::uint8_t>((offset >> (8 * i)) & 0xff));
  r.insert(r.end(), data.begin(), data.end());
  return r;
}

const std::vector<std::uint8_t> kEnd{ota::kOpEnd};
const std::vector<std::uint8_t> kCancel{ota::kOpCancel};
constexpr ota::Owner kOwner = (ota::Owner{1} << 32) | 7;
constexpr ota::Owner kOther = (ota::Owner{2} << 32) | 9;

bool is_error(const std::expected<ota::Progress, ota::Error> &result,
              ota::Error error) {
  return !result && result.error() == error;
}

// Sends the whole image in kMaxChunk slices. Returns the last result.
std::expected<ota::Progress, ota::Error>
send_all(ota::Transfer &transfer, const std::vector<std::uint8_t> &bytes,
         ota::Owner owner = kOwner) {
  std::expected<ota::Progress, ota::Error> last = transfer.progress();
  for (std::size_t offset = 0; offset < bytes.size();
       offset += ota::kMaxChunk) {
    const auto count = std::min(ota::kMaxChunk, bytes.size() - offset);
    last = transfer.handle(write_request(static_cast<std::uint32_t>(offset),
                                         {bytes.data() + offset, count}),
                           owner);
    if (!last)
      return last;
  }
  return last;
}

void test_happy_path() {
  FakeFlash flash;
  flash.digest = digest_a();
  ota::Transfer transfer(target(), sink_for(flash));
  const auto bytes = image(3 * ota::kMaxChunk + 17);
  const auto begun = transfer.handle(
      begin_request(static_cast<std::uint32_t>(bytes.size()), digest_a()),
      kOwner);
  CHECK(begun && begun->phase == ota::Phase::Receiving &&
        begun->next_offset == 0 && begun->size == bytes.size() &&
        begun->slot_bytes == kSlot);
  CHECK(flash.begins == 1 && flash.begun_size == bytes.size());
  const auto sent = send_all(transfer, bytes);
  CHECK(sent && sent->next_offset == bytes.size());
  CHECK(flash.written == bytes);
  const auto done = transfer.handle(kEnd, kOwner);
  CHECK(done && done->phase == ota::Phase::Ready);
  CHECK(flash.finishes == 1 && flash.digests == 1 && flash.activates == 1);
  CHECK(flash.aborts == 0);
  // OTA_END again is idempotent and does not activate twice.
  const auto again = transfer.handle(kEnd, kOwner);
  CHECK(again && again->phase == ota::Phase::Ready && flash.activates == 1);
}

void test_begin_rules() {
  FakeFlash flash;
  ota::Transfer transfer(target(), sink_for(flash));
  CHECK(is_error(transfer.handle(begin_request(0, digest_a()), kOwner),
                 ota::Error::Size));
  CHECK(is_error(
      transfer.handle(begin_request(ota::kHeaderBytes - 1, digest_a()), kOwner),
      ota::Error::Size));
  CHECK(is_error(transfer.handle(begin_request(kSlot + 1, digest_a()), kOwner),
                 ota::Error::Size));
  CHECK(flash.begins == 0);
  // The slot size itself is allowed.
  CHECK(transfer.handle(begin_request(kSlot, digest_a()), kOwner).has_value());
  CHECK(flash.begins == 1);
  CHECK(transfer.handle(kCancel, kOwner).has_value());
  CHECK(!transfer.active() && flash.aborts == 1);
  // Missing digest bytes.
  auto short_begin = begin_request(1000, digest_a());
  short_begin.pop_back();
  CHECK(is_error(transfer.handle(short_begin, kOwner), ota::Error::Malformed));
  // No inactive slot.
  FakeFlash none;
  ota::Target no_slot = target();
  no_slot.slot_bytes = 0;
  ota::Transfer empty(no_slot, sink_for(none));
  CHECK(is_error(empty.handle(begin_request(1000, digest_a()), kOwner),
                 ota::Error::NoTarget));
  // esp_ota_begin failing leaves the machine idle.
  FakeFlash broken;
  broken.fail_begin = true;
  ota::Transfer refused(target(), sink_for(broken));
  CHECK(is_error(refused.handle(begin_request(1000, digest_a()), kOwner),
                 ota::Error::Flash));
  CHECK(!refused.active());
}

// Starts an upload of `bytes` and returns the transfer ready for chunks.
void start(ota::Transfer &transfer, const std::vector<std::uint8_t> &bytes) {
  CHECK(transfer
            .handle(begin_request(static_cast<std::uint32_t>(bytes.size()),
                                  digest_a()),
                    kOwner)
            .has_value());
}

void test_order_rules() {
  const auto bytes = image(2 * ota::kMaxChunk);
  {
    FakeFlash flash;
    ota::Transfer transfer(target(), sink_for(flash));
    CHECK(is_error(transfer.handle(write_request(0, bytes), kOwner),
                   ota::Error::NotActive));
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::NotActive));
  }
  {
    // A gap aborts.
    FakeFlash flash;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(transfer
              .handle(write_request(0, {bytes.data(), ota::kMaxChunk}), kOwner)
              .has_value());
    CHECK(is_error(
        transfer.handle(
            write_request(ota::kMaxChunk + 1, {bytes.data() + 1, 10}), kOwner),
        ota::Error::Offset));
    CHECK(!transfer.active() && flash.aborts == 1);
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::NotActive));
  }
  {
    // An overlap, the same chunk sent twice, aborts.
    FakeFlash flash;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    const auto first = write_request(0, {bytes.data(), ota::kMaxChunk});
    CHECK(transfer.handle(first, kOwner).has_value());
    CHECK(is_error(transfer.handle(first, kOwner), ota::Error::Offset));
    CHECK(!transfer.active() && flash.writes == 1);
  }
  {
    // A chunk past the declared size aborts and never reaches flash.
    FakeFlash flash;
    const auto small = image(ota::kHeaderBytes + 10);
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, small);
    auto longer = small;
    longer.push_back(0);
    CHECK(is_error(transfer.handle(write_request(0, longer), kOwner),
                   ota::Error::Overrun));
    CHECK(!transfer.active() && flash.writes == 0);
  }
  {
    // An empty write is malformed.
    FakeFlash flash;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(is_error(transfer.handle(write_request(0, {}), kOwner),
                   ota::Error::Malformed));
    CHECK(!transfer.active());
  }
  {
    // OTA_END before the last byte aborts.
    FakeFlash flash;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(transfer
              .handle(write_request(0, {bytes.data(), ota::kMaxChunk}), kOwner)
              .has_value());
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::Incomplete));
    CHECK(!transfer.active() && flash.finishes == 0 && flash.activates == 0);
  }
}

void expect_header_rejected(const std::vector<std::uint8_t> &bytes,
                            ota::Error error) {
  FakeFlash flash;
  ota::Transfer transfer(target(), sink_for(flash));
  start(transfer, bytes);
  const auto count = std::min(ota::kMaxChunk, bytes.size());
  CHECK(is_error(
      transfer.handle(write_request(0, {bytes.data(), count}), kOwner), error));
  CHECK(!transfer.active() && flash.writes == 0 && flash.aborts == 1);
}

void test_header_rules() {
  const std::size_t size = 2 * ota::kMaxChunk;
  // A CoreS3 image never lands on a Waveshare board.
  expect_header_rejected(image(size, "opensensor_cores3"), ota::Error::Project);
  // A prefix or a longer name is another project.
  expect_header_rejected(image(size, "opensensor_wave"), ota::Error::Project);
  expect_header_rejected(image(size, "opensensor_waveshare2"),
                         ota::Error::Project);
  // An ESP32 (chip id 0) image.
  expect_header_rejected(image(size, kProject, 0x0000), ota::Error::Chip);
  auto bad_magic = image(size);
  bad_magic[0] = 0xE8;
  expect_header_rejected(bad_magic, ota::Error::Header);
  auto bad_desc = image(size);
  bad_desc[ota::kAppDescOffset] ^= 1;
  expect_header_rejected(bad_desc, ota::Error::Header);
  {
    // A first chunk too short to hold the header.
    FakeFlash flash;
    const auto bytes = image(size);
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(is_error(
        transfer.handle(write_request(0, {bytes.data(), ota::kHeaderBytes - 1}),
                        kOwner),
        ota::Error::Header));
    CHECK(!transfer.active() && flash.writes == 0);
  }
  {
    // The header is checked once. Later chunks may hold any bytes.
    FakeFlash flash;
    flash.digest = digest_a();
    auto bytes = image(size);
    bytes[ota::kMaxChunk] = 0;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
  }
}

void test_finish_rules() {
  const auto bytes = image(ota::kMaxChunk + 40);
  {
    FakeFlash flash;
    flash.digest = digest_a();
    flash.digest[31] ^= 1;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::Digest));
    CHECK(flash.activates == 0 && !transfer.active() && flash.aborts == 1);
  }
  {
    FakeFlash flash;
    flash.digest = digest_a();
    flash.fail_finish = true;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::Verify));
    CHECK(flash.digests == 0 && flash.activates == 0 && !transfer.active());
  }
  {
    FakeFlash flash;
    flash.digest = digest_a();
    flash.fail_digest = true;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::Flash));
    CHECK(flash.activates == 0 && !transfer.active());
  }
  {
    FakeFlash flash;
    flash.digest = digest_a();
    flash.fail_activate = true;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::Activate));
    CHECK(!transfer.active());
  }
  {
    FakeFlash flash;
    flash.fail_write = true;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(is_error(send_all(transfer, bytes), ota::Error::Flash));
    CHECK(!transfer.active() && flash.aborts == 1);
  }
  {
    // OTA_END carries no body.
    FakeFlash flash;
    flash.digest = digest_a();
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    CHECK(is_error(
        transfer.handle(std::vector<std::uint8_t>{ota::kOpEnd, 0}, kOwner),
        ota::Error::Malformed));
    CHECK(!transfer.active() && flash.activates == 0);
  }
}

void test_ownership() {
  const auto bytes = image(2 * ota::kMaxChunk);
  FakeFlash flash;
  flash.digest = digest_a();
  ota::Transfer transfer(target(), sink_for(flash));
  start(transfer, bytes);
  const auto first = write_request(0, {bytes.data(), ota::kMaxChunk});
  // Another session can neither write, end, cancel nor restart it.
  CHECK(is_error(transfer.handle(first, kOther), ota::Error::Busy));
  CHECK(is_error(transfer.handle(kEnd, kOther), ota::Error::Busy));
  CHECK(is_error(transfer.handle(kCancel, kOther), ota::Error::Busy));
  CHECK(is_error(transfer.handle(begin_request(100000, digest_a()), kOther),
                 ota::Error::Busy));
  CHECK(transfer.active() && transfer.owner() == kOwner && flash.aborts == 0);
  CHECK(transfer.handle(first, kOwner).has_value());
  // A dropped owner frees the slot for a new session.
  CHECK(!transfer.drop_owner(kOther));
  CHECK(transfer.drop_owner(kOwner));
  CHECK(!transfer.active() && flash.aborts == 1);
  start(transfer, bytes);
  // The owner may restart, which closes the old handle first.
  CHECK(transfer.handle(first, kOwner).has_value());
  start(transfer, bytes);
  CHECK(flash.aborts == 2 && transfer.progress().next_offset == 0);
  CHECK(send_all(transfer, bytes).has_value());
  CHECK(transfer.handle(kEnd, kOwner).has_value());
  // A staged image blocks a new upload until REBOOT or OTA_CANCEL.
  CHECK(is_error(transfer.handle(begin_request(1000, digest_a()), kOwner),
                 ota::Error::RebootPending));
  CHECK(is_error(transfer.handle(first, kOwner), ota::Error::RebootPending));
  CHECK(!transfer.drop_owner(kOwner));
  // While the staging session is open, another session cannot cancel the
  // staged image.
  CHECK(is_error(transfer.handle(kCancel, kOther), ota::Error::Busy));
  CHECK(transfer.progress().phase == ota::Phase::Ready && flash.reverts == 0);
  // Once that session closed, any session may cancel it. Only the staging
  // owner releases it, and only once.
  CHECK(!transfer.release_staged(kOther));
  CHECK(transfer.release_staged(kOwner));
  CHECK(!transfer.release_staged(kOwner));
  CHECK(transfer.progress().phase == ota::Phase::Ready);
  // OTA_END stays idempotent after the release.
  CHECK(transfer.handle(kEnd, kOther).has_value() && flash.activates == 1);
  const auto cancelled = transfer.handle(kCancel, kOther);
  CHECK(cancelled && cancelled->phase == ota::Phase::Idle &&
        flash.reverts == 1);
  // Cancel when idle is a no-op for any session.
  CHECK(transfer.handle(kCancel, kOther).has_value() && flash.aborts == 2);
  CHECK(!transfer.release_staged(kOwner));
  // Nothing to release while Receiving, drop_owner handles that.
  start(transfer, bytes);
  CHECK(!transfer.release_staged(kOwner));
  // A new staged image is not released by the old one's release.
  CHECK(send_all(transfer, bytes).has_value());
  CHECK(transfer.handle(kEnd, kOwner).has_value());
  CHECK(is_error(transfer.handle(kCancel, kOther), ota::Error::Busy));
  // The staging session cancels its own image. It restores the running slot.
  const auto own = transfer.handle(kCancel, kOwner);
  CHECK(own && own->phase == ota::Phase::Idle && flash.reverts == 2);
  // A failed revert keeps the image staged.
  start(transfer, bytes);
  CHECK(send_all(transfer, bytes).has_value());
  CHECK(transfer.handle(kEnd, kOwner).has_value());
  flash.fail_revert = true;
  CHECK(is_error(transfer.handle(kCancel, kOwner), ota::Error::Activate));
  CHECK(transfer.progress().phase == ota::Phase::Ready);
}

// OTA_END reads the whole image back on the worker. Progress runs on each
// side of esp_ota_end and of the read back, so the worker heartbeat moves.
void test_progress() {
  const auto bytes = image(2 * ota::kMaxChunk);
  {
    FakeFlash flash;
    flash.digest = digest_a();
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    // BEGIN and WRITE are bounded per request and report no progress.
    CHECK(flash.progresses == 0);
    CHECK(transfer.handle(kEnd, kOwner).has_value());
    CHECK(flash.trace == "pfpdpva");
    // A repeated OTA_END reads nothing back.
    CHECK(transfer.handle(kEnd, kOwner).has_value() &&
          flash.trace == "pfpdpva");
  }
  {
    // A failed esp_ota_end still reports once it returns.
    FakeFlash flash;
    flash.digest = digest_a();
    flash.fail_finish = true;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::Verify));
    CHECK(flash.trace == "pfp");
  }
  {
    // A failed read back too.
    FakeFlash flash;
    flash.digest = digest_a();
    flash.fail_digest = true;
    ota::Transfer transfer(target(), sink_for(flash));
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::Flash));
    CHECK(flash.trace == "pfpdp");
  }
  {
    // Progress is optional. A sink without it still stages the image.
    FakeFlash flash;
    flash.digest = digest_a();
    auto sink = sink_for(flash);
    sink.progress = nullptr;
    ota::Transfer transfer(target(), sink);
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    const auto done = transfer.handle(kEnd, kOwner);
    CHECK(done && done->phase == ota::Phase::Ready && flash.trace == "fdva");
  }
  // progress_due() is the read back cadence in ota_lan.cpp. It fires once
  // per kProgressBytes and at the end of the image.
  constexpr std::uint32_t block = ota::kProgressBytes;
  static_assert(block == 65536);
  static_assert(!ota::progress_due(0, 1024, 0x600000));
  static_assert(!ota::progress_due(block - 2048, block - 1024, 0x600000));
  static_assert(ota::progress_due(block - 1024, block, 0x600000));
  static_assert(!ota::progress_due(block, block + 1024, 0x600000));
  static_assert(ota::progress_due(block + 512, 2 * block + 512, 0x600000));
  static_assert(ota::progress_due(1000, 1500, 1500));
  // Count the calls over a full 6 MiB slot read in 1024 byte steps, as the
  // device digest loop runs it.
  int calls = 0;
  constexpr std::uint32_t size = 0x600000 - 100;
  for (std::uint32_t offset = 0; offset < size;) {
    const std::uint32_t count = size - offset < 1024 ? size - offset : 1024;
    if (ota::progress_due(offset, offset + count, size))
      ++calls;
    offset += count;
  }
  CHECK(calls == 96);
}

void test_wire() {
  FakeFlash flash;
  ota::Transfer transfer(target(), sink_for(flash));
  CHECK(is_error(transfer.handle(std::vector<std::uint8_t>{0x11}, kOwner),
                 ota::Error::UnknownOp));
  CHECK(is_error(transfer.handle(std::vector<std::uint8_t>{}, kOwner),
                 ota::Error::Malformed));
  std::array<std::uint8_t, ota::kStateBytes> frame{};
  const ota::Progress progress{.phase = ota::Phase::Receiving,
                               .next_offset = 0x01020304,
                               .size = 0x0a0b0c0d,
                               .slot_bytes = kSlot};
  CHECK(ota::encode_state(progress, frame) == 16);
  const std::array<std::uint8_t, 16> expected{
      0x50, 1,    0x04, 0x03, 0x02, 0x01, 0x0d, 0x0c,
      0x0b, 0x0a, 0x00, 0x00, 0x60, 0x00, 0xfb, 0x01};
  CHECK(frame == expected);
  CHECK(ota::kMaxChunk == 507 && ota::kHeaderBytes == 112);
  CHECK(ota::wire_error(ota::Error::Project).code == 18);
  CHECK(std::string_view(ota::wire_error(ota::Error::Project).detail) ==
        "project");
  CHECK(ota::wire_error(ota::Error::Offset).code == 6);
  CHECK(ota::wire_error(ota::Error::Busy).code == 7);
  CHECK(ota::wire_error(ota::Error::NotActive).code == 5);
  CHECK(ota::wire_error(ota::Error::Flash).code == 8);
  CHECK(ota::wire_error(ota::Error::UnknownOp).code == 11);
}

void test_routing() {
  // Every OTA op is LAN only. BLE never reaches the transfer.
  for (const std::uint8_t op :
       {ota::kOpBegin, ota::kOpWrite, ota::kOpEnd, ota::kOpCancel}) {
    CHECK(ota::route(op, true) == ota::Route::Handle);
    CHECK(ota::route(op, false) == ota::Route::LanOnly);
  }
  // Neighbours stay with the common control handler on both links.
  for (const std::uint8_t op : {0x11, 0x16, 0x0B, 0x50}) {
    CHECK(ota::route(op, true) == ota::Route::NotOta);
    CHECK(ota::route(op, false) == ota::Route::NotOta);
  }
}

void test_stall() {
  CHECK(ota::keep_owner(true, 0) == ota::Keep::Keep);
  CHECK(ota::keep_owner(true, ota::kStallMs - 1) == ota::Keep::Keep);
  CHECK(ota::keep_owner(true, ota::kStallMs) == ota::Keep::Stalled);
  // A closed session loses the upload at once, however recent.
  CHECK(ota::keep_owner(false, 0) == ota::Keep::SessionClosed);
  CHECK(ota::keep_owner(false, ota::kStallMs) == ota::Keep::SessionClosed);
  // The stall bound stays under the 300 s LAN idle close.
  static_assert(ota::kStallMs < 300000);
  // Dropping a stalled owner aborts and frees the slot for another session.
  FakeFlash flash;
  ota::Transfer transfer(target(), sink_for(flash));
  CHECK(transfer.handle(begin_request(4096, digest_a()), kOwner).has_value());
  CHECK(transfer.drop_owner(kOwner));
  CHECK(!transfer.active() && flash.aborts == 1);
  CHECK(
      transfer.handle(begin_request(4096, digest_a()), kOwner + 1).has_value());
}
// The drop_stale() and handle() glue in ota_lan.cpp, decided by stale_action()
// and touch_seen().
void test_stale_owner() {
  constexpr std::uint8_t kPeer = 2;
  constexpr std::uint32_t kGen = 9;
  constexpr ota::Owner owner = ota::lan_owner(kPeer, kGen);
  static_assert(owner == ((ota::Owner{kPeer} << 32) | kGen));
  static_assert(ota::owner_peer(owner) == kPeer);
  static_assert(ota::owner_peer(ota::lan_owner(255, 0xFFFFFFFF)) == 255);
  constexpr ota::Progress receiving{.phase = ota::Phase::Receiving};
  constexpr std::int64_t seen = 5'000'000;
  constexpr std::int64_t stall_us = ota::kStallMs * 1000;

  // Open session, recent request, keeps the upload.
  CHECK(ota::stale_action(receiving, owner, kGen, seen, seen) ==
        ota::Keep::Keep);
  CHECK(ota::stale_action(receiving, owner, kGen, seen + stall_us - 1, seen) ==
        ota::Keep::Keep);
  // Idle time is now minus the owner's last request, not now alone.
  CHECK(ota::stale_action(receiving, owner, kGen, seen + stall_us, seen) ==
        ota::Keep::Stalled);
  CHECK(ota::stale_action(receiving, owner, kGen, stall_us + 1, 0) ==
        ota::Keep::Stalled);
  // A new generation on the slot means the owner's session closed, even when
  // the owner was seen a moment ago.
  CHECK(ota::stale_action(receiving, owner, kGen + 1, seen, seen) ==
        ota::Keep::SessionClosed);
  CHECK(ota::stale_action(receiving, owner, kPeer, seen, seen) ==
        ota::Keep::SessionClosed);
  CHECK(ota::stale_action(receiving, owner, std::nullopt, seen, seen) ==
        ota::Keep::SessionClosed);
  // Idle and a staged image are never dropped as stale.
  for (const auto phase : {ota::Phase::Idle, ota::Phase::Ready}) {
    const ota::Progress still{.phase = phase};
    CHECK(ota::stale_action(still, owner, std::nullopt, seen + stall_us, 0) ==
          ota::Keep::Keep);
  }
  // A staged image is released to any session once its session closed, and
  // never while it is open or in another phase.
  constexpr ota::Progress ready{.phase = ota::Phase::Ready};
  static_assert(ota::owner_open(owner, kGen));
  static_assert(!ota::owner_open(owner, kGen + 1));
  static_assert(!ota::owner_open(owner, std::nullopt));
  CHECK(!ota::release_due(ready, owner, kGen));
  CHECK(ota::release_due(ready, owner, kGen + 1));
  CHECK(ota::release_due(ready, owner, std::nullopt));
  CHECK(!ota::release_due(receiving, owner, std::nullopt));
  CHECK(!ota::release_due({.phase = ota::Phase::Idle}, owner, std::nullopt));

  // owner_generation() is the slot lookup drop_stale() runs. It asks for the
  // owner's own slot and returns what the slot holds now, so a reconnect on
  // that slot closes the owner's session. A slot past the table is never
  // looked up.
  constexpr std::uint8_t kSlots = 3;
  int lookups = 0;
  std::uint8_t asked = 0xFF;
  const auto slot_now = [&](std::uint32_t now_gen) {
    return [&lookups, &asked, now_gen](std::uint8_t peer) {
      ++lookups;
      asked = peer;
      return now_gen;
    };
  };
  CHECK(ota::owner_generation(owner, kSlots, slot_now(kGen)) ==
        std::optional<std::uint32_t>(kGen));
  CHECK(lookups == 1 && asked == kPeer);
  CHECK(ota::owner_generation(owner, kSlots, slot_now(kGen + 1)) ==
        std::optional<std::uint32_t>(kGen + 1));
  CHECK(ota::stale_action(receiving, owner,
                          ota::owner_generation(owner, kSlots, slot_now(kGen)),
                          seen, seen) == ota::Keep::Keep);
  CHECK(ota::stale_action(
            receiving, owner,
            ota::owner_generation(owner, kSlots, slot_now(kGen + 1)), seen,
            seen) == ota::Keep::SessionClosed);
  lookups = 0;
  CHECK(!ota::owner_generation(ota::lan_owner(kSlots, kGen), kSlots,
                               slot_now(kGen))
             .has_value());
  CHECK(
      !ota::owner_generation(ota::lan_owner(255, kGen), kSlots, slot_now(kGen))
           .has_value());
  CHECK(lookups == 0);
  CHECK(ota::owner_generation(ota::lan_owner(kSlots - 1, kGen), kSlots,
                              slot_now(kGen + 2)) ==
        std::optional<std::uint32_t>(kGen + 2));
  CHECK(lookups == 1 && asked == kSlots - 1);

  // Only the requester that owns a Receiving upload moves the seen time.
  constexpr ota::Owner other = ota::lan_owner(kPeer + 1, kGen);
  CHECK(ota::touch_seen(receiving, owner, owner, seen + 7, seen) == seen + 7);
  CHECK(ota::touch_seen(receiving, owner, other, seen + 7, seen) == seen);
  CHECK(ota::touch_seen({.phase = ota::Phase::Idle}, owner, owner, seen + 7,
                        seen) == seen);
  CHECK(ota::touch_seen({.phase = ota::Phase::Ready}, owner, owner, seen + 7,
                        seen) == seen);

  // Through a Transfer, as handle() runs it. BEGIN takes the upload and
  // touches. A busy second session does not touch, so the owner still stalls
  // on time. Each owner request pushes the stall out again.
  FakeFlash flash;
  ota::Transfer transfer(target(), sink_for(flash));
  std::int64_t seen_us = 0;
  std::int64_t now_us = 1'000'000;
  CHECK(transfer.handle(begin_request(4096, digest_a()), owner).has_value());
  seen_us = ota::touch_seen(transfer.progress(), transfer.owner(), owner,
                            now_us, seen_us);
  CHECK(seen_us == now_us);
  now_us += stall_us - 1;
  CHECK(!transfer.handle(begin_request(4096, digest_a()), other).has_value());
  seen_us = ota::touch_seen(transfer.progress(), transfer.owner(), other,
                            now_us, seen_us);
  CHECK(seen_us == 1'000'000);
  CHECK(ota::stale_action(transfer.progress(), transfer.owner(), kGen,
                          now_us + 1, seen_us) == ota::Keep::Stalled);
  CHECK(transfer.handle(begin_request(4096, digest_a()), owner).has_value());
  seen_us = ota::touch_seen(transfer.progress(), transfer.owner(), owner,
                            now_us, seen_us);
  CHECK(ota::stale_action(transfer.progress(), transfer.owner(), kGen,
                          now_us + 1, seen_us) == ota::Keep::Keep);
}
} // namespace

std::expected<ota::Version, ota::VersionError> parse(std::string_view text) {
  return ota::parse_version(text);
}

// a < b in Semantic Versioning precedence, and both directions agree.
bool older(std::string_view a, std::string_view b) {
  const auto left = parse(a);
  const auto right = parse(b);
  return left && right && ota::compare_versions(*left, *right) < 0 &&
         ota::compare_versions(*right, *left) > 0;
}

bool same(std::string_view a, std::string_view b) {
  const auto left = parse(a);
  const auto right = parse(b);
  return left && right && ota::compare_versions(*left, *right) == 0 &&
         ota::compare_versions(*right, *left) == 0;
}

bool refused(std::string_view text, ota::VersionError error) {
  const auto parsed = parse(text);
  return !parsed && parsed.error() == error;
}

void test_version_parse() {
  {
    const auto v = parse("v1.2.3-rc.1+build.5");
    CHECK(v && v->core == (std::array<std::uint32_t, 3>{1, 2, 3}) &&
          v->pre_release == "rc.1");
    const auto plain = parse("10.20.30");
    CHECK(plain && plain->core == (std::array<std::uint32_t, 3>{10, 20, 30}) &&
          plain->pre_release.empty());
  }
  // Release tags, and git describe output of a later commit or a dirty tree.
  for (const std::string_view ok :
       {"v0.0.1-rc.1", "v1.2.0", "v1.2.0-3-gabc1234", "v1.2.0-3-gabc1234-dirty",
        "v1.2.0-dirty", "0.0.0", "1.0.0-0A.is.legal", "1.0.0-x-y-z.--",
        "1.0.0+0.build.1-rc.10000aaa-kk-0.1", "1.0.0-alpha+001",
        "4294967295.4294967295.4294967295"})
    CHECK(parse(ok).has_value());
  // git describe of an untagged commit, ESP-IDF's fallback "1", and other
  // text that is not Semantic Versioning.
  for (const std::string_view bad :
       {"",          "v",           "0f9e027",    "0f9e027-dirty", "1",
        "1.2",       "1.2.3.4",     "v1.2",       "V1.2.3",        "vv1.2.3",
        " 1.2.3",    "1.2.3 ",      "1.2.3\n",    "-1.2.3",        "+1.2.3",
        "01.2.3",    "1.02.3",      "1.2.03",     "1.2.3-",        "1.2.3+",
        "1.2.3-01",  "1.2.3-rc.01", "1.2.3-a..b", "1.2.3-.a",      "1.2.3-a.",
        "1.2.3-a_b", "1.2.3+a..b",  "1.2.3+a_b",  "1.2.3-alpha+",  "1..2.3",
        "1.2.",      ".1.2.3",      "a.b.c",      "1.2.3a",        "1.2.3--+",
        "1.2.3-é"})
    CHECK(refused(bad, ota::VersionError::Syntax));
  // MAJOR, MINOR and PATCH fit a u32. One more is refused, never wrapped.
  for (const std::string_view big :
       {"4294967296.0.0", "0.4294967296.0", "0.0.4294967296", "42949672950.0.0",
        "99999999999999999999.0.0", "v18446744073709551617.0.0-rc.1"})
    CHECK(refused(big, ota::VersionError::Overflow));
  // The 32 byte field ends at its first NUL. One with no NUL is refused.
  {
    ota::VersionField field{};
    std::fill(field.begin(), field.end(), '1');
    const auto unterminated = ota::parse_version_field(field);
    CHECK(!unterminated &&
          unterminated.error() == ota::VersionError::Unterminated);
    constexpr std::string_view text = "v1.2.0";
    std::fill(field.begin(), field.end(), 'x');
    std::copy(text.begin(), text.end(), field.begin());
    field[text.size()] = '\0';
    const auto parsed = ota::parse_version_field(field);
    CHECK(parsed && parsed->core == (std::array<std::uint32_t, 3>{1, 2, 0}));
    field = {};
    const auto empty = ota::parse_version_field(field);
    CHECK(!empty && empty.error() == ota::VersionError::Syntax);
    // A 31 character version, the longest ESP-IDF stores.
    constexpr std::string_view longest = "v1.2.3-aaaaaaaaaaaaaaaaaaaaaaaa";
    static_assert(longest.size() == ota::kVersionBytes - 1);
    field = {};
    std::copy(longest.begin(), longest.end(), field.begin());
    CHECK(ota::parse_version_field(field).has_value());
  }
}

void test_version_order() {
  // Semantic Versioning 2.0.0 section 11, in order, plus core order.
  constexpr std::array<std::string_view, 15> ordered{
      "0.0.0",       "0.0.1-rc.1",    "0.0.1",
      "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta",
      "1.0.0-beta",  "1.0.0-beta.2",  "1.0.0-beta.11",
      "1.0.0-rc.1",  "1.0.0",         "1.9.0",
      "1.10.0",      "2.0.0",         "4294967295.0.0"};
  for (std::size_t i = 0; i < ordered.size(); ++i) {
    CHECK(same(ordered[i], ordered[i]));
    for (std::size_t j = i + 1; j < ordered.size(); ++j)
      if (!older(ordered[i], ordered[j])) {
        std::fprintf(stderr, "expected %.*s < %.*s\n",
                     static_cast<int>(ordered[i].size()), ordered[i].data(),
                     static_cast<int>(ordered[j].size()), ordered[j].data());
        ++failures;
      }
  }
  // Numeric identifiers compare as numbers, of any length, and rank below
  // alphanumeric ones. Alphanumeric ones compare in ASCII order.
  CHECK(older("1.0.0-2", "1.0.0-10"));
  CHECK(older("1.0.0-99999999999999999999", "1.0.0-100000000000000000000"));
  CHECK(older("1.0.0-99999999999999999998", "1.0.0-99999999999999999999"));
  CHECK(older("1.0.0-999", "1.0.0-a"));
  CHECK(older("1.0.0-999", "1.0.0-0a"));
  CHECK(older("1.0.0-B", "1.0.0-a"));
  CHECK(older("1.0.0-a.b", "1.0.0-a-b"));
  CHECK(older("1.0.0-rc.1", "1.0.0-rc.1.0"));
  // The patch level decides before the pre-release.
  CHECK(older("1.0.0", "1.0.1-alpha"));
  CHECK(older("1.0.1-alpha", "1.0.1"));
  // A 'v' and build metadata never change precedence.
  CHECK(same("v1.2.0", "1.2.0"));
  CHECK(same("1.2.0+a", "1.2.0+b"));
  CHECK(same("1.2.0-rc.1+a", "v1.2.0-rc.1"));
}

// git describe --always --tags --dirty, as ESP-IDF builds PROJECT_VER.
void test_describe_order() {
  // A build N commits after a tag ranks above the tag, by N, and below the
  // next tag, release or pre-release.
  constexpr std::array<std::string_view, 9> ordered{
      "v1.2.0",
      "v1.2.0-1-gabc1234",
      "v1.2.0-3-gdef5678",
      "v1.2.0-12-g0a1b2c3",
      "v1.2.1-rc.1",
      "v1.2.1-rc.1-1-gabcd",
      "v1.2.1-rc.1-40-gabcdef0123456789abcdef0123456789abcdef01",
      "v1.2.1-rc.2",
      "v1.2.1"};
  for (std::size_t i = 0; i < ordered.size(); ++i)
    for (std::size_t j = i + 1; j < ordered.size(); ++j)
      if (!older(ordered[i], ordered[j])) {
        std::fprintf(stderr, "expected %.*s < %.*s\n",
                     static_cast<int>(ordered[i].size()), ordered[i].data(),
                     static_cast<int>(ordered[j].size()), ordered[j].data());
        ++failures;
      }
  // The hash and the dirty mark never count.
  CHECK(same("v1.2.0-3-gabc1234", "v1.2.0-3-gdef5678"));
  CHECK(same("v1.2.0-3-gabc1234", "v1.2.0-3-gabc1234-dirty"));
  CHECK(same("v1.2.0-dirty", "v1.2.0"));
  {
    const auto v = parse("v1.2.0-3-gabc1234-dirty");
    CHECK(v && v->core == (std::array<std::uint32_t, 3>{1, 2, 0}) &&
          v->pre_release.empty() && v->commits == 3);
    const auto rc = parse("v1.2.1-rc.1-40-gabc1234");
    CHECK(rc && rc->pre_release == "rc.1" && rc->commits == 40);
    // A tag "v1.2.0-rc" with 3 commits after it.
    const auto dashed = parse("v1.2.0-rc-3-gabc1234");
    CHECK(dashed && dashed->pre_release == "rc" && dashed->commits == 3);
    // A tag whose pre-release already holds "-g". Only the last "-g" starts
    // the hash, so the tag "v1.0.0-rc-gold" with 3 commits after it.
    const auto gold = parse("v1.0.0-rc-gold-3-gabcd");
    CHECK(gold && gold->pre_release == "rc-gold" && gold->commits == 3);
    CHECK(older("v1.0.0-rc-gold", "v1.0.0-rc-gold-3-gabcd"));
    CHECK(older("v1.0.0-rc-gold-3-gabcd", "v1.0.0-rc-gold-4-gabcd"));
  }
  // Text that only looks like a git describe suffix is a Semantic Versioning
  // pre-release, so it ranks below the tag and counts no commits. git never
  // writes a hash shorter than 4 or with capitals, a count with a leading
  // zero, or a count after a '.'.
  for (const std::string_view look_alike :
       {"v1.2.0-3-gxyz1234", "v1.2.0-3-gABC1234", "v1.2.0-1-gabc",
        "v1.2.0-03-gabc1234", "v1.2.0-3-g", "v1.2.0-gabc1234"}) {
    const auto v = parse(look_alike);
    CHECK(v && v->commits == 0 && !v->pre_release.empty());
    CHECK(older(look_alike, "v1.2.0"));
  }
  {
    const auto dotted = parse("v1.2.0-rc.3-gabc1234");
    CHECK(dotted && dotted->commits == 0 &&
          dotted->pre_release == "rc.3-gabc1234");
    // 65 hex digits is longer than any git hash.
    const auto long_hash =
        parse("1.0.0-3-g0123456789abcdef0123456789abcdef0123456789abcdef"
              "0123456789abcdef0");
    CHECK(long_hash && long_hash->commits == 0);
  }
  // Every tag release.yml accepts (GOOD_TAGS in tools/test_release_workflow.py)
  // parses as a tag with no commits after it, so a release build always has
  // the version rule on and ranks as its own tag.
  for (const std::string_view tag :
       {"v1.2.0", "v0.0.1-rc.1", "v0.1.0-rc.1", "v1.2.1-rc.1", "v0.0.0",
        "v999999999.999999999.0", "v1.0.0-alpha.beta.1", "v1.0.0-0.3.7",
        "v1.0.0-x-y-z--", "v1.0.0-rc-gold", "v1.0.0-gabcd", "v1.0.0-3-gabc",
        "v1.0.0-3-gABCD", "v1.0.0-03-gabcd", "v1.0.0-dirty.1"}) {
    const auto v = parse(tag);
    CHECK(v && v->commits == 0);
    CHECK(same(tag, tag));
  }
  // The tags release.yml refuses for their ending would read as commits
  // after a shorter tag, or lose their -dirty.
  for (const std::string_view tag :
       {"v1.2.0-3-gabc1234", "v1.2.0-rc-3-gabcd", "v1.2.0-rc.1-12-g0a1b2c3"}) {
    const auto v = parse(tag);
    CHECK(v && v->commits != 0);
  }
  CHECK(same("v1.2.0-rc.1-dirty", "v1.2.0-rc.1"));
  // The count fits a u32. One more is refused, never wrapped.
  {
    const auto max = parse("v1.2.0-4294967295-gabc1234");
    CHECK(max && max->commits == 4294967295U);
  }
  CHECK(refused("v1.2.0-4294967296-gabc1234", ota::VersionError::Overflow));
  CHECK(refused("v1.2.0-99999999999999999999-gabc1234-dirty",
                ota::VersionError::Overflow));
  // The tag before the suffix must still parse. An untagged build's bare
  // hash, with or without the dirty mark, never does.
  for (const std::string_view bad :
       {"0f9e027-3-gabc1234", "-3-gabc1234", "3-gabc1234", "v1.2-3-gabc1234",
        "v1.2.0--3-gabc1234", "-dirty", "dirty", "0f9e027-dirty",
        "HEAD-HASH-NOTFOUND", "GIT-NOTFOUND"})
    CHECK(refused(bad, ota::VersionError::Syntax));
}

// Runs one upload of an image with `version` to a board on `running`.
struct VersionRun {
  FakeFlash flash;
  std::expected<ota::Progress, ota::Error> begun = ota::Progress{};
  std::expected<ota::Progress, ota::Error> sent = ota::Progress{};
  std::expected<ota::Progress, ota::Error> ended = ota::Progress{};
  bool active = false;
};

VersionRun push(std::string_view version, std::string_view running = kRunning,
                std::optional<std::string> slot_version = std::nullopt) {
  VersionRun run;
  run.flash.digest = digest_a();
  run.flash.slot_version = std::move(slot_version);
  ota::Transfer transfer(target(running), sink_for(run.flash));
  const auto bytes = image(2 * ota::kMaxChunk, kProject, kChip, version);
  run.begun = transfer.handle(
      begin_request(static_cast<std::uint32_t>(bytes.size()), digest_a()),
      kOwner);
  if (run.begun) {
    run.sent = send_all(transfer, bytes);
    if (run.sent)
      run.ended = transfer.handle(kEnd, kOwner);
  }
  run.active = transfer.active();
  return run;
}

bool staged(const VersionRun &run) {
  return run.ended && run.ended->phase == ota::Phase::Ready &&
         run.flash.activates == 1;
}

// Refused on the first chunk, before any byte reaches flash.
bool refused_at_header(const VersionRun &run, ota::Error error) {
  return run.begun && is_error(run.sent, error) && run.flash.writes == 0 &&
         run.flash.aborts == 1 && run.flash.finishes == 0 &&
         run.flash.activates == 0 && !run.active;
}

void test_version_rules() {
  // An equal version is a reflash of the same release.
  CHECK(staged(push("v1.2.0")));
  CHECK(staged(push("1.2.0")));
  CHECK(staged(push("v1.2.0+other-build")));
  // Newer, including a pre-release of a later version.
  CHECK(staged(push("v1.2.1")));
  CHECK(staged(push("v1.10.0")));
  CHECK(staged(push("v2.0.0-alpha")));
  CHECK(staged(push("v1.2.1-rc.1", "v1.2.1-beta.9")));
  CHECK(staged(push("v1.2.0-rc.1", "v1.2.0-rc.1")));
  // Older is refused with a typed error.
  CHECK(refused_at_header(push("v1.1.9"), ota::Error::Downgrade));
  CHECK(refused_at_header(push("v0.9.0"), ota::Error::Downgrade));
  CHECK(refused_at_header(push("v1.2.0-rc.9"), ota::Error::Downgrade));
  CHECK(refused_at_header(push("v1.2.0", "v1.2.0-3-gabc1234"),
                          ota::Error::Downgrade));
  CHECK(refused_at_header(push("v1.2.0-2-gdef5678", "v1.2.0-3-gabc1234"),
                          ota::Error::Downgrade));
  CHECK(refused_at_header(push("v1.2.0-3-gxyz1234"), ota::Error::Downgrade));
  // git describe builds after the running one, or the same commit count.
  CHECK(staged(push("v1.2.0-3-gabc1234")));
  CHECK(staged(push("v1.2.0-4-gdef5678-dirty", "v1.2.0-3-gabc1234")));
  CHECK(staged(push("v1.2.0-3-gdef5678", "v1.2.0-3-gabc1234-dirty")));
  CHECK(staged(push("v1.2.1-rc.1", "v1.2.0-12-gabc1234")));
  CHECK(refused_at_header(push("v1.9.0", "v1.10.0"), ota::Error::Downgrade));
  CHECK(refused_at_header(push("v1.2.0-beta.11", "v1.2.0-rc.1"),
                          ota::Error::Downgrade));
  // A version that does not parse, including a plain git hash.
  CHECK(refused_at_header(push("0f9e027"), ota::Error::Version));
  CHECK(refused_at_header(push(""), ota::Error::Version));
  CHECK(refused_at_header(push("v1.3"), ota::Error::Version));
  CHECK(refused_at_header(push("v4294967296.0.0"), ota::Error::Version));
  CHECK(refused_at_header(push(std::string(ota::kVersionBytes, '1')),
                          ota::Error::Version));
  // An untagged running build cannot order an image, so the rule is off
  // and any image is staged, even one whose version does not parse, in the
  // first chunk or in the slot.
  for (const std::string_view running :
       {"0f9e027", "0f9e027-dirty", "1", "", "HEAD-HASH-NOTFOUND"}) {
    CHECK(ota::version_rule({running.data(), running.size()}) ==
          ota::VersionRule::OffRunningUntagged);
    CHECK(staged(push("v0.0.1", running)));
    CHECK(staged(push("0f9e027", running)));
    CHECK(staged(push("v0.0.1", running, "garbage")));
    FakeFlash flash;
    const ota::Transfer transfer(target(running), sink_for(flash));
    CHECK(transfer.version_rule() == ota::VersionRule::OffRunningUntagged);
  }
  {
    FakeFlash flash;
    const ota::Transfer transfer(target(), sink_for(flash));
    CHECK(transfer.version_rule() == ota::VersionRule::On);
    CHECK(ota::version_rule({kRunning.data(), kRunning.size()}) ==
          ota::VersionRule::On);
  }
  // OTA_END checks the app description read from the slot again, before the
  // boot partition moves. Refused there, it aborts like any OTA_END failure.
  {
    const auto run = push("v1.3.0", kRunning, "v1.1.0");
    CHECK(run.sent.has_value());
    CHECK(is_error(run.ended, ota::Error::Downgrade));
    CHECK(run.flash.activates == 0 && !run.active && run.flash.aborts == 1);
    CHECK(run.flash.trace == "pfpdpv");
  }
  {
    const auto run = push("v1.3.0", kRunning, "garbage");
    CHECK(is_error(run.ended, ota::Error::Version));
    CHECK(run.flash.activates == 0 && !run.active);
  }
  {
    const auto run = push("v1.3.0", kRunning, std::string(32, '7'));
    CHECK(is_error(run.ended, ota::Error::Version));
    CHECK(run.flash.activates == 0 && !run.active);
  }
  CHECK(staged(push("v1.1.0", "v1.0.0", "v1.0.0")));
  {
    FakeFlash flash;
    flash.digest = digest_a();
    flash.fail_staged_version = true;
    ota::Transfer transfer(target(), sink_for(flash));
    const auto bytes = image(2 * ota::kMaxChunk);
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::Flash));
    CHECK(flash.activates == 0 && !transfer.active());
  }
  {
    // The digest is checked before the version, so a wrong image reports
    // digest, and the slot is not read.
    FakeFlash flash;
    flash.digest = digest_a();
    flash.digest[0] ^= 1;
    flash.slot_version = "v0.0.1";
    ota::Transfer transfer(target(), sink_for(flash));
    const auto bytes = image(2 * ota::kMaxChunk);
    start(transfer, bytes);
    CHECK(send_all(transfer, bytes).has_value());
    CHECK(is_error(transfer.handle(kEnd, kOwner), ota::Error::Digest));
    CHECK(flash.trace == "pfpdp");
  }
  {
    // After a refusal the owner may start again with a newer image.
    FakeFlash flash;
    flash.digest = digest_a();
    ota::Transfer transfer(target(), sink_for(flash));
    const auto old_image = image(2 * ota::kMaxChunk, kProject, kChip, "v1.0.0");
    start(transfer, old_image);
    CHECK(is_error(send_all(transfer, old_image), ota::Error::Downgrade));
    const auto new_image = image(2 * ota::kMaxChunk, kProject, kChip, "v1.2.0");
    start(transfer, new_image);
    CHECK(send_all(transfer, new_image).has_value());
    CHECK(transfer.handle(kEnd, kOwner).has_value() && flash.activates == 1);
  }
  // The wire answer is ERROR 18 with its own detail.
  const auto detail = [](ota::Error error) {
    const auto wire = ota::wire_error(error);
    return wire.code == 18 && wire.detail ? std::string_view(wire.detail)
                                          : std::string_view();
  };
  CHECK(detail(ota::Error::Downgrade) == "downgrade");
  CHECK(detail(ota::Error::Version) == "version");
}

int main() {
  test_version_parse();
  test_version_order();
  test_describe_order();
  test_version_rules();
  test_happy_path();
  test_begin_rules();
  test_order_rules();
  test_header_rules();
  test_finish_rules();
  test_ownership();
  test_progress();
  test_wire();
  test_routing();
  test_stall();
  test_stale_owner();
  if (failures) {
    std::fprintf(stderr, "%d OTA transfer check(s) failed\n", failures);
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
