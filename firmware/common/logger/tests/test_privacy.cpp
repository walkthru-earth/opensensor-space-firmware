#include "mdns_txt.h"
#include "os_logger_device_id.h"
#include "os_logger_pin_gate.h"
#include "os_logger_secret_slot.h"
#include "os_logger_thing_id.h"
#include <os_wipe.h>

#include <array>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// The privacy round of #170, #171 and #172. The golden hashes come from
// Python hashlib (tools/test_privacy.py prints the recipe), so a change to a
// domain string, the byte order or the truncation fails here.
namespace {
namespace pg = oslogger::pin_gate;
namespace di = oslogger::device_id;
namespace sc = oslogger::secret_command;
namespace ti = oslogger::thing_id;

// --- wipe -----------------------------------------------------------------
void wipe() {
  struct Secret {
    std::uint32_t pin;
    std::array<char, 64> psk;
  } secret{.pin = 123456, .psk = {}};
  std::memset(secret.psk.data(), 'x', secret.psk.size());
  opensensor::wipe_bytes(secret);
  const auto *bytes = reinterpret_cast<const unsigned char *>(&secret);
  for (std::size_t i = 0; i < sizeof(secret); ++i)
    assert(bytes[i] == 0);
  std::array<std::byte, 5> raw{};
  raw.fill(std::byte{0x5a});
  opensensor::wipe_span(std::span<std::byte>{raw}.first(3));
  assert(raw[2] == std::byte{0} && raw[3] == std::byte{0x5a});
}

// --- PIN gate ---------------------------------------------------------------
static_assert(pg::lockout_us(0) == 0 && pg::lockout_us(2) == 0);
static_assert(pg::lockout_us(3) == 30'000'000);
static_assert(pg::lockout_us(4) == 60'000'000);
static_assert(pg::lockout_us(8) == 900'000'000); // 960 s capped
static_assert(pg::lockout_us(UINT32_MAX) == pg::kMaxLockoutUs);
static_assert(pg::same_pin("012345", 12345));
static_assert(pg::same_pin("000000", 0));
static_assert(!pg::same_pin("12345", 12345));
static_assert(!pg::same_pin("0123456", 123456));
static_assert(!pg::same_pin("012346", 12345));
static_assert(!pg::same_pin("112345", 12345));
static_assert(!pg::same_pin("000000", 1'000'000)); // no 7 digit PIN matches
static_assert(pg::well_formed("098765") && !pg::well_formed("09876a") &&
              !pg::well_formed("09876") && !pg::well_formed(" 98765"));

constexpr std::uint32_t kPin = 246810;
constexpr std::int64_t kSecond = 1'000'000;

void pin_gate() {
  // A cold start fills RTC memory with noise, the gate starts at zero.
  pg::Retained noise{.magic = 0xdeadbeef, .failures = 7, .check = 1};
  pg::Gate gate{noise, 5 * kSecond};
  assert(gate.failures() == 0 && gate.retry_after_s(5 * kSecond) == 0);
  assert(pg::intact(noise));
  // A good magic with a bad check word is noise too.
  pg::Retained forged{.magic = pg::kMagic, .failures = 9, .check = 0};
  assert(pg::Gate(forged, 0).failures() == 0);

  // Two failures are free, the third locks for 30 s.
  std::int64_t now = 10 * kSecond;
  auto result = gate.check("111111", kPin, now);
  assert(!result && result.error() == pg::Refusal::Wrong);
  result = gate.check("24681", kPin, now);
  assert(!result && result.error() == pg::Refusal::Malformed);
  assert(gate.retry_after_s(now) == 0);
  result = gate.check("24681x", kPin, now);
  assert(!result && result.error() == pg::Refusal::Malformed);
  assert(gate.failures() == 3 && gate.retry_after_s(now) == 30);

  // A locked attempt is refused without a compare, even the right PIN, and
  // does not count.
  result = gate.check("246810", kPin, now + 29 * kSecond);
  assert(!result && result.error() == pg::Refusal::Locked);
  assert(gate.failures() == 3);
  assert(gate.retry_after_s(now + 29 * kSecond + 1) == 1);

  // A chip reset keeps the count and the lockout starts again in full.
  pg::Gate after_reset{noise, 2 * kSecond};
  assert(after_reset.failures() == 3);
  assert(after_reset.retry_after_s(2 * kSecond) == 30);
  result = after_reset.check("246810", kPin, 31 * kSecond);
  assert(!result && result.error() == pg::Refusal::Locked);

  // After the lockout a fourth failure doubles it.
  result = after_reset.check("135790", kPin, 32 * kSecond);
  assert(!result && result.error() == pg::Refusal::Wrong);
  assert(after_reset.failures() == 4);
  assert(after_reset.retry_after_s(32 * kSecond) == 60);

  // The right PIN after the lockout clears everything.
  assert(after_reset.check("246810", kPin, 92 * kSecond).has_value());
  assert(after_reset.failures() == 0 && pg::intact(noise));
  assert(after_reset.check("246810", kPin, 92 * kSecond).has_value());

  // Leading zeros matter.
  pg::Retained small{};
  pg::Gate zero{small, 0};
  assert(zero.check("004321", 4321, 0).has_value());
  assert(!zero.check("4321", 4321, 0));

  // A factory reset clears the count.
  for (int i = 0; i < 3; ++i)
    (void)zero.check("999999", 4321, 0);
  assert(zero.failures() == 3 && zero.retry_after_s(0) == 30);
  zero.clear();
  assert(zero.failures() == 0 && zero.retry_after_s(0) == 0);
  assert(pg::Gate(small, 0).failures() == 0);

  // The count saturates and the lockout stays capped.
  pg::Retained many{.magic = pg::kMagic,
                    .failures = UINT32_MAX,
                    .check = pg::check_word(UINT32_MAX)};
  pg::Gate capped{many, 0};
  assert(capped.retry_after_s(0) == 900);
  (void)capped.check("000000", kPin, 901 * kSecond);
  assert(capped.failures() == UINT32_MAX);
}

// --- secret slot and the serial verbs ---------------------------------------
static_assert(sc::carries_secret("parquet config-hex 123456 00"));
static_assert(sc::carries_secret("parquet erase-archive"));
static_assert(sc::carries_secret("parquet factory-reset 123456"));
static_assert(sc::carries_secret("Parquet  CONFIG-HEX 123456 00"));
static_assert(sc::carries_secret("xx erase-archive"));
static_assert(!sc::carries_secret("parquet status"));
static_assert(!sc::carries_secret("parquet owner-pin"));
static_assert(!sc::carries_secret("parquet wifi-profile"));
static_assert(!sc::carries_secret("parquet config-he"));

void parse() {
  auto parsed = sc::parse("parquet erase-archive 123456");
  assert(parsed && parsed->verb == sc::Verb::EraseArchive &&
         parsed->pin == "123456" && parsed->hex.empty());
  parsed = sc::parse("parquet factory-reset 000001");
  assert(parsed && parsed->verb == sc::Verb::FactoryReset &&
         parsed->pin == "000001");
  parsed = sc::parse("parquet config-hex 123456 77696669");
  assert(parsed && parsed->verb == sc::Verb::ConfigHex &&
         parsed->pin == "123456" && parsed->hex == "77696669");
  // The old CONFIRM word is not a PIN, the gate refuses it as malformed.
  parsed = sc::parse("parquet erase-archive CONFIRM");
  assert(parsed && parsed->pin == "CONFIRM" && !pg::well_formed(parsed->pin));
  const auto refused = [](std::string_view line, sc::ParseError error) {
    const auto result = sc::parse(line);
    assert(!result && result.error() == error);
  };
  refused("parquet erase-archive", sc::ParseError::Missing);
  refused("parquet erase-archive ", sc::ParseError::Missing);
  refused("parquet erase-archive  123456", sc::ParseError::Missing);
  refused("parquet erase-archive 123456 now", sc::ParseError::Extra);
  refused("parquet factory-reset 123456 ", sc::ParseError::Extra);
  refused("parquet config-hex 123456", sc::ParseError::Missing);
  refused("parquet config-hex 123456 ", sc::ParseError::Missing);
  refused("parquet config-hex", sc::ParseError::Missing);
  refused("Parquet erase-archive 123456", sc::ParseError::Unknown);
  refused("parquet erase-archivex 123456", sc::ParseError::Unknown);
  assert(std::string_view{sc::parse_error_name(sc::ParseError::Extra)} ==
         "extra-argument");
}

void secret_slot() {
  oslogger::SecretSlot<std::array<char, 16>> slot;
  std::array<char, 16> psk{};
  std::memcpy(psk.data(), "hunter2-psk", 11);
  // No storage attached, as after a failed PSRAM allocation, refuses all.
  assert(!slot.put(psk) && !slot.busy() && slot.held() == nullptr);
  slot.release();
  std::array<char, 16> storage{};
  slot.attach(&storage);
  assert(!slot.busy() && slot.held() == nullptr);
  assert(slot.put(psk) && slot.held() == &storage);
  assert(slot.busy() && slot.held() &&
         std::memcmp(slot.held()->data(), "hunter2-psk", 11) == 0);
  // A second secret while the first waits is refused, not overwritten.
  std::array<char, 16> other{};
  other.fill('o');
  assert(!slot.put(other));
  assert(std::memcmp(slot.held()->data(), "hunter2-psk", 11) == 0);
  // release() wipes the storage itself, not only the state.
  slot.release();
  assert(!slot.busy() && slot.held() == nullptr);
  for (const char c : storage)
    assert(c == 0);
  assert(slot.put(other) && (*slot.held())[0] == 'o');
  slot.release();

  // Producers race for the slot, exactly one wins each round.
  for (int round = 0; round < 200; ++round) {
    std::array<int, 4> won{};
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t)
      threads.emplace_back([&, t] {
        std::array<char, 16> mine{};
        mine.fill(static_cast<char>('a' + t));
        won[t] = slot.put(mine) ? 1 : 0;
      });
    for (auto &thread : threads)
      thread.join();
    assert(won[0] + won[1] + won[2] + won[3] == 1);
    const auto *held = slot.held();
    assert(held);
    for (int t = 0; t < 4; ++t)
      if (won[t])
        for (const char c : *held)
          assert(c == 'a' + t);
    slot.release();
  }
}

// --- salted device id -------------------------------------------------------
struct SaltStore {
  int open_result = di::kOk;
  int get_result = di::kOk;
  int set_result = di::kOk;
  int commit_result = di::kOk;
  std::optional<std::vector<std::uint8_t>> stored;
  int opens = 0, closes = 0, sets = 0, commits = 0;

  int open() {
    ++opens;
    return open_result;
  }
  int get(std::span<std::uint8_t, di::kSaltBytes> out, std::size_t &length) {
    if (get_result != di::kOk)
      return get_result;
    if (!stored)
      return di::kNotFound;
    if (stored->size() > length)
      return 0x110c; // ESP_ERR_NVS_INVALID_LENGTH
    std::memcpy(out.data(), stored->data(), stored->size());
    length = stored->size();
    return di::kOk;
  }
  int set(std::span<const std::uint8_t, di::kSaltBytes> salt) {
    ++sets;
    if (set_result == di::kOk)
      stored = std::vector<std::uint8_t>(salt.begin(), salt.end());
    return set_result;
  }
  int commit() {
    ++commits;
    return commit_result;
  }
  void close() { ++closes; }
};

void counting_salt(di::Salt &salt) {
  for (std::size_t i = 0; i < salt.size(); ++i)
    salt[i] = static_cast<std::uint8_t>(i);
}
void ones_salt(di::Salt &salt) { salt.fill(0xff); }

constexpr di::Mac kMac = {0x24, 0x6f, 0x28, 0xaa, 0xbb, 0xcc};

std::string text_of(std::int64_t id) {
  std::array<char, di::kTextBytes> text{};
  di::format(id, text);
  return text.data();
}

void device_id() {
  // First boot makes and stores a salt, later boots read it back.
  SaltStore store;
  di::Salt salt{};
  assert(di::load_or_create(store, salt, counting_salt).has_value());
  assert(store.sets == 1 && store.commits == 1 && store.opens == store.closes);
  di::Salt again{};
  assert(di::load_or_create(store, again, ones_salt).has_value());
  assert(store.sets == 1 && again == salt);

  const auto id = di::derive(salt, kMac);
  assert(id.has_value());
  // sha256("opensensor-device-id-v1" || 00..0f || 246f28aabbcc)[:6]
  assert(text_of(*id) == "87b024fd92c9");
  // Stable for the same salt, never the MAC itself.
  assert(*di::derive(again, kMac) == *id);
  assert(text_of(*id) != "246f28aabbcc");
  assert(*id >= 0 && *id < (std::int64_t{1} << 48));

  // A new salt (factory reset) gives another id for the same MAC.
  assert(di::renew(store, ones_salt).has_value());
  assert(store.sets == 2 && store.commits == 2);
  di::Salt renewed{};
  assert(di::load_or_create(store, renewed, counting_salt).has_value());
  assert(renewed[0] == 0xff && renewed[15] == 0xff);
  assert(text_of(*di::derive(renewed, kMac)) == "16fb595888e9");

  // Errors never write and leave the salt zeroed.
  const auto fails = [](SaltStore &bad, di::Stage stage, int code) {
    di::Salt out{};
    out.fill(0x77);
    const auto result = di::load_or_create(bad, out, counting_salt);
    assert(!result && result.error().stage == stage &&
           result.error().code == code);
    assert(out == di::Salt{});
    assert(bad.sets == 0);
  };
  SaltStore closed;
  closed.open_result = 0x1101;
  fails(closed, di::Stage::Open, 0x1101);
  assert(closed.closes == 0);
  SaltStore unreadable;
  unreadable.get_result = 0x1103;
  fails(unreadable, di::Stage::Read, 0x1103);
  SaltStore longer;
  longer.stored = std::vector<std::uint8_t>(17, 1);
  fails(longer, di::Stage::Read, 0x110c);
  SaltStore shorter;
  shorter.stored = std::vector<std::uint8_t>(15, 1);
  fails(shorter, di::Stage::Format, di::kOk);
  assert(shorter.stored->size() == 15); // never rewritten

  SaltStore full;
  full.set_result = 0x1105;
  di::Salt lost{};
  const auto write = di::load_or_create(full, lost, counting_salt);
  assert(!write && write.error().stage == di::Stage::Write &&
         write.error().code == 0x1105 && lost == di::Salt{});
  SaltStore uncommitted;
  uncommitted.commit_result = 0x1105;
  const auto renew_failed = di::renew(uncommitted, ones_salt);
  assert(!renew_failed && renew_failed.error().stage == di::Stage::Write);

  assert(std::string_view{di::stage_name(di::Stage::Format)} == "format");
  assert(text_of(0) == "000000000000");
  assert(text_of(0xabcdef012345) == "abcdef012345");
}

// --- Thing id renew ---------------------------------------------------------
struct ThingStore {
  int open_result = ti::kOk;
  int set_result = ti::kOk;
  std::string stored = "11111111-1111-4111-8111-111111111111";
  int sets = 0, commits = 0, closes = 0;
  int open() { return open_result; }
  int set(const char *text) {
    ++sets;
    if (set_result == ti::kOk)
      stored = text;
    return set_result;
  }
  int commit() {
    ++commits;
    return ti::kOk;
  }
  void close() { ++closes; }
};

void pattern(std::array<std::uint8_t, 16> &bytes) {
  for (std::size_t i = 0; i < bytes.size(); ++i)
    bytes[i] = static_cast<std::uint8_t>(0xf0 + i);
}

void thing_renew() {
  ThingStore store;
  std::array<char, ti::kTextBytes> text{};
  assert(ti::renew(store, text, pattern).has_value());
  assert(std::string_view{text.data()} ==
         "f0f1f2f3-f4f5-46f7-b8f9-fafbfcfdfeff");
  assert(store.stored == text.data() && store.commits == 1 &&
         ti::valid(text.data()));
  ThingStore broken;
  broken.set_result = 0x1105;
  const auto failed = ti::renew(broken, text, pattern);
  assert(!failed && failed.error().stage == ti::Stage::Write && !text[0]);
  assert(broken.stored == "11111111-1111-4111-8111-111111111111");
}

// --- mDNS TXT ---------------------------------------------------------------
void mdns_txt() {
  ossync::mdns::ThingHash hash{};
  assert(ossync::mdns::thing_hash("fixture", hash));
  assert(std::string_view{hash.data()} == "bb8d19f2");
  assert(
      ossync::mdns::thing_hash("0f1e2d3c-4b5a-4978-8695-a4b3c2d1e0f0", hash));
  assert(std::string_view{hash.data()} == "7f346482");
  const auto items = ossync::mdns::txt_items("3", hash.data(), "fw");
  static_assert(items.size() == 3);
  for (std::size_t i = 0; i < items.size(); ++i) {
    assert(items[i].key == ossync::mdns::kTxtKeys[i]);
    assert(std::string_view{items[i].key} != "dev");
    assert(std::string_view{items[i].key} != "thing");
  }
  // The Thing id is never in the record.
  for (const auto &item : items)
    assert(std::string_view{item.value}.find("0f1e2d3c") ==
           std::string_view::npos);
}
} // namespace

int main() {
  wipe();
  pin_gate();
  parse();
  secret_slot();
  device_id();
  thing_renew();
  mdns_txt();
}
