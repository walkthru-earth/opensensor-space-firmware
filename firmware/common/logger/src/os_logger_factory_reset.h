#pragma once

// The order of `parquet factory-reset <pin>` (#170, owner decision
// 2026-12-17). The storage worker runs it after the PIN check through a Steps
// object whose members do the device work. The host test drives the same
// order with a fake (logger/tests/test_privacy.cpp), and tools/test_privacy.py
// checks that the device Steps call the right functions and never touch the
// archive. The order is
//
// clang-format off
//   finish_file      the open Parquet file finishes under the old Thing id
//   stop             no new row, request or line from here on
//   clear_bonds      every BLE bond, through the host or in NVS `nimble_bond`
//   erase_settings   NVS `oscfg`, `osup` and `nvs.net80211`, and the RAM copies
//   remove_ca        the upload CA files in /flash/osup/
//   renew_thing      a new Thing id in NVS `parquet/thing`
//   renew_device     a new device_id salt in NVS `parquet/devsalt`
//   clear_gate       the PIN failure count
//   report           the `OS FACTORY_RESET` line
//   settle           the line leaves the console
//   release_secrets  the secret slots and the parked request are wiped
//   restart          the device restarts into first boot setup
// clang-format on
//
// The archive, the flash fallback files and finalized Parquet are not steps,
// they stay. A step that fails does not stop the later ones, every secret
// still goes, and `ok` is 1 only when every step worked.
namespace oslogger::factory_reset {

// One step's outcome. `name` is the word the log prints for it.
struct Step {
  bool ok = false;
  const char *name = "error";
};

struct Report {
  bool file_closed = false; // false leaves a .partial the next boot quarantines
  Step bonds;
  Step settings;
  Step ca;
  Step thing;
  Step device;

  // A .partial file is not a failure of the reset, its rows are kept.
  [[nodiscard]] constexpr bool ok() const {
    return bonds.ok && settings.ok && ca.ok && thing.ok && device.ok;
  }
};

template <typename Steps> Report run(Steps &steps) {
  Report report;
  report.file_closed = steps.finish_file();
  steps.stop();
  report.bonds = steps.clear_bonds();
  report.settings = steps.erase_settings();
  report.ca = steps.remove_ca();
  report.thing = steps.renew_thing();
  report.device = steps.renew_device();
  steps.clear_gate();
  steps.report(report);
  steps.settle();
  // Last before the restart, so a secret that a producer put while the line
  // was printed is wiped too. PSRAM keeps its bytes over a software reset.
  steps.release_secrets();
  steps.restart();
  return report;
}

} // namespace oslogger::factory_reset
