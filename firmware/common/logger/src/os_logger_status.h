#pragma once

#include <cstddef>
#include <cstdint>
#include <os_notices.h>
#include <parquet_writer.h>
#include <storage_governor.h>
#include <string_view>

namespace oslogger {
// Pure snapshot/formatter shared by the runtime and host boundary tests.
struct StatusSnapshot {
  std::uint32_t uptime_seconds = 0;
  std::uint32_t interval_seconds = 0;
  std::uint32_t buffered = 0;
  std::uint32_t finalized = 0;
  std::uint32_t dropped = 0;
  std::uint32_t errors = 0;
  std::int64_t missed = 0;
  bool failed = false;
  telemetry::Codec codec = telemetry::Codec::Uncompressed;
  bool utc = false;
  std::int32_t generation = 0;
  // Small codes (clk 0 to 3, rtc 0 to 2) printed as u8 so the worst-case
  // object keeps headroom under ble::kMaxJson.
  std::uint8_t clock_source = 0;
  std::uint8_t rtc_state = 0;
  std::int64_t utc_ms = 0;
  std::int64_t clock_age_seconds = 0;
  bool storage_ok = false;
  storage::State sd_state = storage::State::Retry;
  std::uint32_t total_kib = 0;
  std::uint32_t used_kib = 0;
  std::uint32_t heap_free = 0;
  std::uint32_t partials = 0;
  std::uint32_t quarantined = 0;
  std::uint64_t quarantine_bytes = 0;
  std::uint32_t open_rows = 0;
  std::uint32_t open_groups = 0;
  // Sessions closed since boot (BLE and LAN, saturating like the DIAG counts)
  // and the newest ble::DisconnectReason code; "dr" is null until the first
  // close. A u16 keeps the worst-case object within ble::kMaxJson.
  // Contract in docs/shared/ble-sync-protocol.md, "Protocol 3 contract"
  // (#protocol-3-contract), and the `status` table (#status-read-notify).
  std::uint16_t disconnects = 0;
  std::uint8_t last_disconnect = 0;
  // "ls", the LIST_SINCE mount epoch (FAT volume serial, 0 when unknown).
  // The key's presence tells the phone the board serves LIST_SINCE.
  std::uint32_t mount_epoch = 0;
  // "nt", the opensensor::notice::Set bits (decision record 0005). STATUS is
  // full with it, so a new notice takes a bit here, never a new key.
  std::uint16_t notices = 0;
};
// Returns zero on insufficient capacity, never reports truncated JSON as valid.
std::size_t format_status(const StatusSnapshot &, char *, std::size_t capacity);

// A UART erase-archive parks the writer with the card still mounted until a
// reboot, whether the erase succeeds or not.
enum class ArchiveErase : std::uint8_t { None, Running, Erased, Failed };

// Whether rows reach the card, for a board screen (#165). The inputs are the
// same state as STATUS "ok", "fail" and "sd". `started` is a successful
// begin(). `archive_erase` is the outcome of a UART erase-archive. The result
// is empty while rows are written, else why they are not.
struct LoggingState {
  bool started = false;
  ArchiveErase archive_erase = ArchiveErase::None;
  bool storage_ok = false;
  bool failed = false;
  storage::State sd_state = storage::State::Retry;
  // A critical battery on no external power paused recording (#167).
  bool battery_paused = false;
};
[[nodiscard]] constexpr std::string_view
logging_stopped_reason(const LoggingState &state) {
  return !state.started                                 ? "not started"
         : state.archive_erase == ArchiveErase::Running ? "erasing"
         : state.archive_erase == ArchiveErase::Erased  ? "erased, reboot"
         : state.archive_erase == ArchiveErase::Failed  ? "erase failed, reboot"
         : state.battery_paused                         ? "battery low"
         : !state.storage_ok                            ? "no card"
         : state.sd_state == storage::State::Full       ? "card full"
         : state.sd_state == storage::State::Retry      ? "card retry"
         : state.failed                                 ? "writer stopped"
                                                        : "";
}

// The logger state the notices come from (decision record 0005), read by
// notices() from any task.
struct NoticeInputs {
  bool setup_pending = false;   // config::setup_pending()
  bool storage_decided = false; // the worker finished one pass
  bool rows_writable = false;   // the card or the flash fallback takes rows
  bool writer_parked = false;   // a UART archive erase parked the writer
  bool anchored = false;        // a UTC anchor on this boot
  bool hold_dropped = false;    // the hold queue dropped a row
  bool rows_to_flash = false;   // new rows go to the flash fallback (#216)
  bool battery_paused = false;  // a critical battery paused recording (#167)
  bool upload_stopped = false;  // the uploader is in state stopped (#144)
};
[[nodiscard]] constexpr opensensor::notice::Set
derive_notices(const NoticeInputs &in) {
  using enum opensensor::notice::Notice;
  opensensor::notice::Set set;
  if (in.battery_paused)
    set.raise(BatteryLow);
  if (in.setup_pending)
    set.raise(SetupNeeded);
  // Nothing about storage before the worker's first decision, so a boot does
  // not flash "Not saving". A board spooling to flash is not stopped.
  const bool stopped =
      in.writer_parked || (in.storage_decided && !in.rows_writable);
  if (stopped)
    set.raise(StorageStopped);
  // Rows still reach a file, the internal flash volume, so StorageStopped
  // stays clear and the owner learns the card is not taking them (#216).
  else if (in.storage_decided && in.rows_to_flash)
    set.raise(FlashFallback);
  if (!in.anchored)
    set.raise(TimeNeeded);
  // Its line says there is still no time, so only while that is true.
  if (!in.anchored && in.hold_dropped)
    set.raise(HoldFull);
  if (in.upload_stopped)
    set.raise(UploadStopped);
  return set;
}
} // namespace oslogger
