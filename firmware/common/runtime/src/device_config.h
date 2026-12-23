#pragma once

// Owner-editable device settings, protocol v2
// (docs/shared/ble-sync-protocol.md, "Device configuration"). Stored in the NVS
// namespace `oscfg`, separate from the `parquet` namespace that holds the
// Thing identity. Loaded once at boot on the main task; later reads and
// writes come from the storage worker (the only task that executes control
// requests), so the copy handed out by get() is guarded by a spinlock and
// everything else is single-writer.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

namespace config {
enum class PairMode : std::uint8_t { Random = 0, Fixed = 1, None = 2 };
// The factory default PIN that older images shipped. A saved record that still
// holds it is rotated on load. New devices receive a random per-device fixed
// PIN.
constexpr std::uint32_t kFactoryDefaultPin = 123456;
constexpr std::uint16_t kLanPort = 47390;
constexpr std::size_t kTokenBytes = 32;
constexpr std::size_t kSsidMax = 32;
constexpr std::size_t kPskMax = 63;
constexpr std::size_t kSensorSerialMax = 32;
constexpr std::size_t kNtpServerMax = 253;
constexpr std::size_t kNtpServerCount = 2;

struct NtpSettings {
  bool enabled = true;
  bool dhcp = true;
  bool public_fallback = true;
  std::uint32_t interval_s = 3600;
  char servers[kNtpServerCount][kNtpServerMax + 1]{};
};
// How the Thing moves, `thing.mobility`. The footer `thing.mobility` and the
// STAC `opensensor:mobility` carry the same word (#83, decision 31).
enum class Mobility : std::uint8_t { Fixed = 0, Moving = 1 };
struct LocationSettings {
  std::uint64_t cell = 0; // Only the published cell is retained, zero = unset.
  std::uint8_t resolution = 8; // Always 8, the published H3 resolution (#139).
  char country[3]{};           // Optional owner-declared ISO 3166-1 alpha-2.
  Mobility mobility = Mobility::Fixed;
  // location.phone_cell (#140), the res 8 cell of the phone's own fix, zero
  // when unset. RAM only. The `cfg` record has no field for it, so it is never
  // stored and a reboot clears it, and so does kPhoneCellMaxAgeUs. While it is
  // set a moving Thing writes it with location_source 3. A fixed Thing ignores
  // it for rows.
  std::uint64_t phone_cell = 0;
};

// The board drops location.phone_cell this long after the last accepted
// SET_CONFIG that carried the key, a new value or the same one again (#140,
// owner decision 2026-11-09). Measured on the esp_timer_get_time() clock,
// microseconds since boot, never UTC. BLE and LAN behave the same, and a
// disconnect does not clear it. The app resends it about every 60 s while it
// is connected.
inline constexpr std::int64_t kPhoneCellMaxAgeUs = 300'000'000;
// True once a cell set at `set_mono_us` has reached the age limit. A cell is
// kept for ages up to 299.999999 s and dropped at 300 s exactly. A negative
// age, a reader that read the clock just before a SET_CONFIG landed, keeps it.
// int64 microseconds wrap after about 292,000 years of uptime.
[[nodiscard]] constexpr bool phone_cell_expired(std::int64_t set_mono_us,
                                                std::int64_t now_mono_us) {
  return now_mono_us - set_mono_us >= kPhoneCellMaxAgeUs;
}

// The location half of setup (#147). A fixed Thing without a cell needs one,
// a moving Thing never does. Derived on every read, never stored. The whole
// rule, which also needs the phone's setup record, is setup_pending().
[[nodiscard]] constexpr bool setup_needed(const LocationSettings &location) {
  return location.mobility == Mobility::Fixed && location.cell == 0;
}

struct Settings {
  PairMode pair = PairMode::Random;
  std::uint32_t pin = 0;
  bool display = true; // detected at first boot, then frozen
  bool wifi_on = false;
  char ssid[kSsidMax + 1]{};
  char psk[kPskMax + 1]{};
  bool lan_on = true;
  std::uint8_t token[kTokenBytes]{};
  char sensor_vendor[16]{};
  char sensor_model[16]{};
  char sensor_serial[kSensorSerialMax + 1]{};
  NtpSettings ntp;
  LocationSettings location;
};

// One-shot actions requested through SET_CONFIG; not stored.
struct Actions {
  bool clear_bonds = false;
  bool rotate_token = false;
  bool wifi_changed = false; // ssid/psk/on changed: LAN task must reapply
  bool ble_changed = false;  // pair/pin changed: takes effect at next boot
  bool ntp_changed = false;
  bool location_changed = false;
};

// Loads settings, seeding defaults on first boot from `display_detected`
// (screen -> random passkey, no screen -> random per-device fixed PIN) and
// generating the LAN token. Legacy universal PINs are rotated on load. Returns
// false when NVS was unusable, in which
// case defaults are used and nothing persists.
bool load(bool display_detected);

// Board-owned sensor identity rules. The runtime stores whatever identity the
// owner provisions, but only the board knows which vendor and model are wired
// and what a valid sticker serial looks like. Strings and callbacks must have
// static lifetime. A null `valid_serial` refuses any non-empty serial. Vendor
// and model are compared exactly. An unset policy therefore refuses all sensor
// identity provisioning.
struct SensorPolicy {
  const char *vendor = nullptr;
  const char *model = nullptr;
  bool (*valid_serial)(const char *serial) = nullptr;
};

// Board adapter installs its policy before load/start_links.
void set_sensor_policy(const SensorPolicy &policy);

Settings get();
// The stored device PIN (`ble.pin`) alone, for the serial PIN gate (#171), so
// the caller holds no copy of the PSK or the token. Every mode stores one.
std::uint32_t owner_pin();
// The pairing mode alone, for the same reason.
PairMode pair_mode();

// Why a factory reset step failed. Error only, there is no Ok value.
enum class [[nodiscard]] ResetError : std::uint8_t {
  Config, // opening, erasing or committing the `oscfg` namespace failed
  Upload, // the same for the upload `osup` namespace
  Wifi,   // the same for the Wi-Fi driver's own `nvs.net80211` namespace
  Bonds,  // the same for NimBLE's bond store `nimble_bond`
};
[[nodiscard]] constexpr const char *reset_error_name(ResetError error) {
  switch (error) {
  case ResetError::Config:
    return "config";
  case ResetError::Upload:
    return "upload";
  case ResetError::Wifi:
    return "wifi";
  case ResetError::Bonds:
    return "bonds";
  }
  return "unknown";
}
// The settings half of `parquet factory-reset <pin>` (#170, owner decision
// 2026-12-17). Wipes the live copies of every setting, then erases every key
// of NVS `oscfg` (`cfg` with the Wi-Fi SSID and PSK, the PIN and the LAN
// token, `owner` and `setup`), of `osup` and of `nvs.net80211` when those
// namespaces exist. `nvs.net80211` is where the ESP-IDF Wi-Fi driver keeps
// its own copy of a station SSID and PSK under WIFI_STORAGE_FLASH. This
// firmware runs the driver with WIFI_STORAGE_RAM, but an image flashed before
// it may have left one. Each namespace is erased even when an earlier one
// failed, and the first failure is returned. The next boot is a first boot
// with a new PIN and token. NVS only marks the old entries erased, so their
// bytes stay in flash until NVS reclaims the page. The caller clears the BLE
// bonds and reboots right after.
[[nodiscard]] std::expected<void, ResetError> factory_reset();
// Erases NimBLE's bond store, NVS `nimble_bond`, for a factory reset while
// the BLE host is not running. With CONFIG_BT_NIMBLE_NVS_PERSIST the bonds
// stay in NVS when BLE is off or failed to start, so they still have to go.
// Never call it while the host runs, use ble::clear_bonds() then.
[[nodiscard]] std::expected<void, ResetError> erase_ble_bonds();
// Only the location settings, for tasks that must not copy credentials.
LocationSettings location_settings();
// Runtime view for JSON/UI: whether a `ble.*` change is waiting for a reboot.
bool reboot_required();

// Parses `key=value` lines (see the protocol table), validates all of them,
// then applies and saves. On failure nothing changes and `bad_key` names the
// culprit. `actions` reports what the caller must do next.
bool apply_lines(const char *text, std::size_t length, char *bad_key,
                 std::size_t bad_key_size, Actions &actions);

struct WifiView {
  const char *state; // off | connecting | connected | failed
  const char *ip;    // dotted quad or ""
  int rssi;
  const char *mac;
  unsigned clients;
  const char *host; // mDNS host label
  unsigned bonds;
};
// Builds the CONFIG JSON (<= 480 bytes). Never includes the PSK or token.
std::size_t build_json(char *out, std::size_t size, const WifiView &wifi);
// Board readings page 1 shows beside the stored settings, never stored.
struct PageInputs {
  bool gnss = false; // the board has a receiver, adds location.gnss_cell
  std::uint64_t gnss_cell = 0; // fresh res 8 cell, zero prints ""
};
// Optional GET_CONFIG pages keep the legacy document and 480-byte cap intact.
// 1 = location and the setup record; 2 = NTP policy; 3/4 = one configured NTP
// server; 5 = owner title, provider, url and thing.deployment_id; 6 = owner
// description; 7 = the board keys, {} on a board without them.
std::size_t build_page(char *out, std::size_t size, std::uint8_t page,
                       const PageInputs &inputs = {});
// True when two samples may share a file. Cell, resolution, country and
// mobility must match. The phone cell never splits a file (#140). A fixed
// Thing ignores it and one moving file holds many cells.
bool same_location(const LocationSettings &, const LocationSettings &);

// Owner site configuration (#148). Free text the owner sets over SET_CONFIG for
// the STAC Collection and the footer, kept in its own CRC-checked NVS record
// `owner` beside `cfg`. Values are bounded UTF-8 without control characters.
// An empty value clears the key. The board never prints the free text, it
// appears only in GET_CONFIG pages 5 and 6 and in the footer. The
// thing.deployment_id slug also shows in `parquet status`.
constexpr std::size_t kOwnerTitleMax = 64;
constexpr std::size_t kOwnerDescriptionMax = 160;
constexpr std::size_t kOwnerProviderMax = 64;
constexpr std::size_t kOwnerUrlMax = 96;
constexpr std::size_t kDeploymentIdMax = 32;
// The highest GET_CONFIG page. Pages 5 and 6 hold the owner keys, page 7 the
// board keys.
constexpr std::uint8_t kLastConfigPage = 7;
constexpr std::uint8_t kBoardKeysPage = 7;

enum class OwnerKey : std::uint8_t {
  Title,       // owner.title, the Collection title
  Description, // owner.description
  Provider,    // owner.provider, the producer and licensor provider name
  Url,         // owner.url, https only
  Deployment,  // thing.deployment_id, footer thing.deployment_id
};
// Why one owner value was refused. The request reply names the key only.
enum class [[nodiscard]] OwnerValueError : std::uint8_t {
  TooLong,  // more bytes than the key allows
  Encoding, // not valid UTF-8
  Control,  // a C0 or C1 control character or DEL
  Scheme,   // owner.url without https:// and a host that starts with a
            // letter or digit
  UserInfo, // owner.url with an @ after https:// and before the first /,
            // ? or # or the end
  Charset,  // a byte outside the key's character set
  Reserved, // thing.deployment_id with a hyphen at an end, or "unknown"
};

// Footer thing.deployment_id as the owner set it, empty when unset. Each
// sample carries a copy so a change splits the file and never relabels rows
// already buffered.
struct DeploymentId {
  std::array<char, kDeploymentIdMax + 1> text{};
};

// The serial of the main sensor as the owner typed it, `sensor.serial`, empty
// when unset. Footer sensors[].serial (decision 0008). Each sample carries a
// copy, because a footer has one value per file, so a change splits the file.
// A serial a sensor reports about itself never comes here.
struct SensorSerial {
  std::array<char, kSensorSerialMax + 1> text{};
};

struct OwnerSettings {
  std::array<char, kOwnerTitleMax + 1> title{};
  std::array<char, kOwnerDescriptionMax + 1> description{};
  std::array<char, kOwnerProviderMax + 1> provider{};
  std::array<char, kOwnerUrlMax + 1> url{};
  DeploymentId deployment{};
};

// The SET_CONFIG key for an owner field, or nullopt for any other key.
[[nodiscard]] std::optional<OwnerKey> owner_key(std::string_view key);
// The rules one SET_CONFIG value must pass, also applied to a stored record.
[[nodiscard]] std::expected<void, OwnerValueError>
check_owner_value(OwnerKey key, std::string_view value);
// Copies of the published owner settings, safe from any task.
OwnerSettings owner_settings();
DeploymentId deployment_id();
// True when both name the same deployment, the file split rule.
bool same_deployment(const DeploymentId &, const DeploymentId &);
// True when both hold the same typed serial, the file split rule.
bool same_serial(const SensorSerial &, const SensorSerial &);

// The setup record (decision 0003, #184). Bit i of `ack` marks step i of the
// template firmware.setup done. `version` names that step list. It is the
// first four bytes of SHA-256 over the ordered step ids joined by "\n", read
// big endian with the top bit cleared, and 0 read as 1, so 0x63b0c442 for the
// empty list (tools/plugin_contract.py setup_v). Both are 0 until a phone
// writes the record. That {0, 0} is also its stored unset form, which a write
// back may store and which loads with no warning, while SET_CONFIG refuses
// version 0. It has its own CRC-checked NVS record `setup`
// beside `cfg` and `owner`. GET_CONFIG page 1 reports it as thing.setup_v and
// thing.setup_ack, and SET_CONFIG takes both keys together. The board never
// reads the bits. Required steps stay derived from the config (setup_needed).
constexpr std::uint32_t kSetupMax = 2147483647U;
struct SetupRecord {
  std::uint32_t version = 0; // thing.setup_v, 1 to kSetupMax, 0 while unset
  std::uint32_t ack = 0;     // thing.setup_ack, 0 to kSetupMax
  bool operator==(const SetupRecord &) const = default;
};
// A copy of the published record, safe from any task.
SetupRecord setup_record();

// The location, deployment id and typed sensor serial a sample carries, copied
// under one lock so a row never pairs values of two requests. The
// setup record comes from the same lock, so the recording gate
// (setup_pending) reads the location the row carries.
struct SampleLabels {
  LocationSettings location;
  DeploymentId deployment;
  SensorSerial sensor_serial;
  SetupRecord setup;
};
SampleLabels sample_labels();

// Setup is pending until the location rule holds and the phone wizard wrote
// the setup record (decision record 0005). While it is pending the board
// records nothing. Drives the advert `setup` bit, GET_CONFIG page 1
// `thing.setup` and the `setup_needed` notice. Derived, never stored.
[[nodiscard]] constexpr bool setup_pending(const LocationSettings &location,
                                           const SetupRecord &record) {
  return setup_needed(location) || record.version == 0;
}
// The same rule on the live settings, safe from any task.
[[nodiscard]] bool setup_pending();

// Board keys (decision 0003, #184). A board may own SET_CONFIG keys that the
// template firmware.config_keys declares by name and type. GET_CONFIG page 7
// reads them back, nested by prefix with booleans as true or false. The
// runtime keeps every key with a reserved prefix, ble., wifi., lan.,
// location., thing., owner. and sensor., and ntp. too, so a board never sees
// one. Only the storage worker calls these, one request at a time.
enum class [[nodiscard]] BoardKeyError : std::uint8_t {
  Unknown, // the board has no such key
  Value,   // the value is outside the key's type
};
struct BoardKeys {
  // Starts a request. The board clears its draft.
  void (*begin)() = nullptr;
  // Checks one key and its value into the draft. Live values stay as they are.
  std::expected<void, BoardKeyError> (*stage)(std::string_view key,
                                              std::string_view value) = nullptr;
  // Hands the draft over once the rest of the request is saved. It cannot
  // fail, the board stores the values itself.
  void (*commit)() = nullptr;
  // Writes page 7 and returns its length, 0 when it does not fit `size`.
  std::size_t (*page)(char *out, std::size_t size) = nullptr;
};
// The board installs its keys before start_links. All four must be set, or
// the board keeps none. The functions must have static lifetime.
void set_board_keys(const BoardKeys &keys);
// True for a key the runtime keeps, which no board may own.
[[nodiscard]] bool reserved_key(std::string_view key);

const char *pair_name(PairMode mode);
// "fixed" or "moving", the SET_CONFIG and footer word.
const char *mobility_name(Mobility mobility);
} // namespace config
