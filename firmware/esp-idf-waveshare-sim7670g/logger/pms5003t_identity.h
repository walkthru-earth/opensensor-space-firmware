#pragma once

// Waveshare V2 sensor identity rules for the wired Plantower PMS5003T. The
// shared runtime only stores an owner-provisioned identity. This board decides
// which sticker serials are acceptable and installs the rules through
// config::set_sensor_policy. Pure and host-testable.

#include <cstdint>
#include <cstring>

namespace pms5003t {
constexpr const char *kVendor = "Plantower";
constexpr const char *kModel = "PMS5003T";
constexpr const char *kSerialPrefix = "PMS5003T-";
constexpr std::size_t kSerialPrefixLength = 9;

// `PMS5003T-` + a real YYYYMMDD (year >= 2000) + 1..9 unit digits.
inline bool valid_serial(const char *serial) {
  if (!serial)
    return false;
  const auto length = std::strlen(serial);
  if (length < 18 || length > 26 ||
      std::strncmp(serial, kSerialPrefix, kSerialPrefixLength) != 0)
    return false;
  for (const char *p = serial + kSerialPrefixLength; *p; ++p)
    if (*p < '0' || *p > '9')
      return false;
  const int year = (serial[9] - '0') * 1000 + (serial[10] - '0') * 100 +
                   (serial[11] - '0') * 10 + serial[12] - '0';
  const int month = (serial[13] - '0') * 10 + serial[14] - '0';
  const int day = (serial[15] - '0') * 10 + serial[16] - '0';
  if (year < 2000 || month < 1 || month > 12)
    return false;
  constexpr int days[] = {0, 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  return day >= 1 && day <= days[month] + (month == 2 && leap ? 1 : 0);
}

inline bool wired_identity(const char *vendor, const char *model) {
  return vendor && model && std::strcmp(vendor, kVendor) == 0 &&
         std::strcmp(model, kModel) == 0;
}

} // namespace pms5003t
