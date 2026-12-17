#pragma once

#include "ble_sync.h"

#include <span>
#include <string_view>

namespace ossync {
// The answer to a SET_CONFIG body with up. keys. `ok`, or the ERROR code and
// a static detail that is never request text or a secret.
struct UploadReply {
  bool ok = false;
  ble::Error code = ble::kErrInvalidConfig;
  const char *detail = nullptr;
};

// The up. keys and GET_CONFIG pages 8 to 12 (#144, ble-sync-protocol.md
// Upload target), run on the worker.
struct UploadConfig {
  // Page 8 to 12 as compact JSON in `out`, at most ble::kMaxJson bytes and
  // no NUL counted. 0 answers ERROR malformed json.
  std::size_t (*page)(std::uint8_t page, std::span<char> out) = nullptr;
  // One SET_CONFIG body in which a line starts with up.
  UploadReply (*set)(const ble::ControlRequest &request,
                     std::string_view body) = nullptr;
};

// Synchronous worker-side replies; may wrap the same BLE/LAN response adapters
// used by ArchiveSession. A reply can block on transport back-pressure, so this
// service must never execute on a radio callback task.
struct ControlReplies {
  void *context = nullptr;
  std::uint16_t (*payload_max)(void *, ble::Link) = nullptr;
  bool (*respond)(void *, ble::Link, const std::uint8_t *,
                  std::size_t) = nullptr;
  bool (*error)(void *, ble::Link, ble::Op, ble::Error, const char *) = nullptr;
  // The board template GET_DESCRIPTOR serves, without its NUL. It must live
  // in .rodata for the program's lifetime. Empty answers ERROR no-descriptor.
  std::span<const char> descriptor{};
  // GET_CONFIG page 1 location.gnss_cell (#147). Returns the newest fresh fix
  // as a res 8 cell, or 0 for none. Runs on the worker, so it must not block.
  // nullptr means the board has no receiver and the key is omitted.
  std::uint64_t (*gnss_cell)(void *) = nullptr;
  // Long control work on the worker, such as OTA_END reading the whole image
  // back, calls this between bounded steps. The worker stamps its heartbeat
  // and takes queued samples. nullptr means nothing to do.
  void (*progress)(void *) = nullptr;
  // The upload config, or nullptr on an image without the uploader. Then
  // pages 8 to 12 answer ERROR malformed page and an up. key unknown-key.
  const UploadConfig *upload = nullptr;
};

// Executes GET/SET_CONFIG, LOG_TAIL, GET_DIAG, idle ABORT, GET_TOKEN,
// GET_DESCRIPTOR and busy WIFI_SCAN replies.
// Clock, STATUS, flush and reboot remain runtime operations. One command worker
// owns this service and config writes; returns false for a runtime operation.
bool handle_common_control(const ble::ControlRequest &request,
                           const ControlReplies &replies);
} // namespace ossync
