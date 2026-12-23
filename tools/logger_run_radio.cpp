// Doubles of the radios, OTA and the uploader for logger-run-test. The logger
// calls them, but no row and no footer depends on an answer. The links count as
// started and no phone is connected.

#include <ble_sync.h>
#include <flash_volume.h>
#include <os_logger_provision.h>
#include <os_logger_upload.h>
#include <ota_lan.h>
#include <sync_service.h>
#include <wifi_link.h>

namespace ble {
BondClear clear_bonds() { return BondClear::NotRunning; }
std::uint16_t payload_max() { return 244; }
void publish_live(const char *, std::size_t) {}
void publish_status(const char *, std::size_t) {}
void publish_advert(const AdvertState &) {}
void disconnect_and_wait(DisconnectReason, std::uint32_t) {}
std::uint32_t connection_generation() { return 0; }
bool deliver(const std::uint8_t *, std::size_t, std::uint32_t, WaitStep,
             void *) {
  return false;
}
bool deliver_error(Op, Error, const char *, std::uint32_t, WaitStep, void *) {
  return false;
}
} // namespace ble

namespace lan {
std::uint16_t payload_max(std::uint8_t) { return 1024; }
void drop_session(ble::DisconnectReason) {}
std::size_t encode_error(std::uint8_t *, ble::Op, ble::Error, const char *) {
  return 0;
}
void publish_live(const char *, std::size_t) {}
void publish_status(const char *, std::size_t) {}
std::uint32_t connection_generation(std::uint8_t) { return 0; }
Status status() { return {}; }
bool deliver(const std::uint8_t *, std::size_t, std::uint8_t, std::uint32_t,
             WaitStep, void *) {
  return false;
}
} // namespace lan

namespace ossync {
StartResult begin(const ble::Identity &, ble::RequestHandler, bool,
                  const ServiceConfig &) {
  return {.settings_loaded = true, .ble_started = true, .lan_started = false};
}
bool handle_common_control(const ble::ControlRequest &,
                           const ControlReplies &) {
  return false;
}
namespace ota {
bool handle(const ble::ControlRequest &, const ControlReplies &) {
  return false;
}
} // namespace ota
} // namespace ossync

namespace opensensor::storage {
// No board of the test starts with a flash volume.
std::expected<FlashSpace, FlashSpaceError> flash_volume_space() {
  return std::unexpected(FlashSpaceError{});
}
} // namespace opensensor::storage

namespace oslogger {
ProvisionResult apply_config_hex(const char *, const ossync::UploadConfig *) {
  return {};
}
namespace upload_port {
void start(const StartConfig &) {}
void service_task() {}
bool service(bool) { return false; }
void finalized(const char *, bool) {}
void copied_back(const char *) {}
void mounted() {}
const ossync::UploadConfig *config_hooks() { return nullptr; }
bool stopped() { return false; }
long stack_free() { return -1; }
} // namespace upload_port
} // namespace oslogger
