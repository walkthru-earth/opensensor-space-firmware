#include "os_logger_upload_config.h"

#include "debug_log.h"
#include "device_config.h"
#include "flash_volume.h"
#include "os_crc32.h"
#include "os_logger.h"
#include "os_logger_copy_back.h"
#include "os_upload_config.h"
#include "os_upload_device.h"
#include "os_upload_status.h"
#include "os_upload_task.h"
#include "wifi_link.h"

#include <dirent.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <nvs.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <new>

namespace oslogger::upload_port::config_port {
namespace {

namespace up = opensensor::upload;
namespace conf = opensensor::upload::conf;

constexpr const char *kNamespace = "osup";
// "/flash/osup/ca_a.pem.tmp" and the like.
constexpr std::size_t kCaPathMax = 48;
// An image built without the flash volume never mounts /flash, so it never
// held a CA file.
#if CONFIG_OS_LOGGER_FLASH_FALLBACK
constexpr bool kFlashVolume = true;
#else
constexpr bool kFlashVolume = false;
#endif

class ScopedBus {
public:
  ScopedBus() { lock_bus(); }
  ~ScopedBus() { unlock_bus(); }
  ScopedBus(const ScopedBus &) = delete;
  ScopedBus &operator=(const ScopedBus &) = delete;
};

// NVS keys are short literals. Copied so nvs_* always gets a C string.
struct Key {
  std::array<char, 16> text{};
  explicit Key(std::string_view key) {
    const std::size_t n = std::min(key.size(), text.size() - 1);
    std::memcpy(text.data(), key.data(), n);
  }
  [[nodiscard]] const char *c_str() const { return text.data(); }
};

bool ca_path(std::array<char, kCaPathMax> &out, conf::Slot slot,
             const char *suffix) {
  const char letter = slot == conf::Slot::A ? 'a' : 'b';
  const int n =
      std::snprintf(out.data(), out.size(), "%s/ca_%c.pem%s",
                    opensensor::storage::kFlashUploadDirectory, letter, suffix);
  return slot != conf::Slot::None && n > 0 &&
         static_cast<std::size_t>(n) < out.size();
}

std::uint32_t crc_of(std::span<const std::uint8_t> data) {
  return opensensor::crc::crc32(data);
}

// NVS `osup` and the CA files in /flash/osup/. The storage worker alone
// calls the CA methods.
class DeviceStore final : public conf::Store {
public:
  std::expected<std::size_t, conf::StoreError>
  get(std::string_view key, std::span<std::uint8_t> out) override {
    nvs_handle_t handle;
    const esp_err_t opened = nvs_open(kNamespace, NVS_READONLY, &handle);
    if (opened == ESP_ERR_NVS_NOT_FOUND)
      return std::unexpected(conf::StoreError::NotFound);
    if (opened != ESP_OK)
      return std::unexpected(conf::StoreError::Io);
    std::size_t size = out.size();
    const esp_err_t got =
        nvs_get_blob(handle, Key(key).c_str(), out.data(), &size);
    nvs_close(handle);
    if (got == ESP_ERR_NVS_NOT_FOUND)
      return std::unexpected(conf::StoreError::NotFound);
    if (got != ESP_OK)
      return std::unexpected(conf::StoreError::Io);
    return size;
  }
  bool put(std::string_view key, std::span<const std::uint8_t> value) override {
    nvs_handle_t handle;
    if (nvs_open(kNamespace, NVS_READWRITE, &handle) != ESP_OK)
      return false;
    const bool ok = nvs_set_blob(handle, Key(key).c_str(), value.data(),
                                 value.size()) == ESP_OK &&
                    nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return ok;
  }
  bool erase(std::string_view key) override {
    nvs_handle_t handle;
    const esp_err_t opened = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (opened == ESP_ERR_NVS_NOT_FOUND)
      return true;
    if (opened != ESP_OK)
      return false;
    const esp_err_t erased = nvs_erase_key(handle, Key(key).c_str());
    const bool ok = (erased == ESP_OK || erased == ESP_ERR_NVS_NOT_FOUND) &&
                    nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return ok;
  }
  bool ca_available() override { return copy_back::worker::flash_mounted(); }
  bool ca_write(conf::Slot slot, std::span<const std::uint8_t> pem) override {
    std::array<char, kCaPathMax> path{}, tmp{};
    if (!ca_available() || !ca_path(path, slot, "") ||
        !ca_path(tmp, slot, ".tmp"))
      return false;
    if (!copy_back::worker::make_directories(
            opensensor::storage::kFlashUploadDirectory))
      return false;
    ScopedBus bus;
    if (std::remove(path.data()) != 0 && errno != ENOENT)
      return false;
    FILE *file = std::fopen(tmp.data(), "wb");
    if (!file)
      return false;
    bool ok = std::fwrite(pem.data(), 1, pem.size(), file) == pem.size() &&
              std::fflush(file) == 0 && ::fsync(fileno(file)) == 0;
    ok = std::fclose(file) == 0 && ok;
    // Read back against the CRC of what was meant.
    if (ok) {
      file = std::fopen(tmp.data(), "rb");
      ok = file != nullptr;
      std::uint32_t crc = opensensor::crc::kCrc32Init;
      std::size_t total = 0;
      std::array<std::uint8_t, 256> chunk{};
      while (ok) {
        const std::size_t got = std::fread(chunk.data(), 1, chunk.size(), file);
        crc = opensensor::crc::crc32_update(crc, std::span(chunk).first(got));
        total += got;
        if (got < chunk.size()) {
          ok = std::ferror(file) == 0;
          break;
        }
      }
      if (file)
        std::fclose(file);
      ok = ok && total == pem.size() &&
           opensensor::crc::crc32_finish(crc) == crc_of(pem);
    }
    ok = ok && std::rename(tmp.data(), path.data()) == 0;
    if (!ok)
      std::remove(tmp.data());
    return ok;
  }
  std::expected<std::size_t, conf::StoreError>
  ca_read(conf::Slot slot, std::span<std::uint8_t> out) override {
    std::array<char, kCaPathMax> path{};
    if (!ca_available() || !ca_path(path, slot, ""))
      return std::unexpected(conf::StoreError::Io);
    ScopedBus bus;
    FILE *file = std::fopen(path.data(), "rb");
    if (!file)
      return std::unexpected(errno == ENOENT ? conf::StoreError::NotFound
                                             : conf::StoreError::Io);
    const std::size_t got = std::fread(out.data(), 1, out.size(), file);
    // A file longer than `out` is not the one cfg names.
    const bool longer = std::fgetc(file) != EOF;
    const bool failed = std::ferror(file) != 0;
    std::fclose(file);
    if (failed || longer)
      return std::unexpected(conf::StoreError::Io);
    return got;
  }
  bool ca_remove(conf::Slot slot) override {
    std::array<char, kCaPathMax> path{};
    // A volume that is not mounted now may still hold the file, so the
    // erase failed and up.forget answers nvs (#284 review).
    if (!ca_available())
      return !kFlashVolume;
    if (!ca_path(path, slot, ""))
      return false;
    ScopedBus bus;
    return std::remove(path.data()) == 0 || errno == ENOENT;
  }
  void ca_clean() override {
    if (!ca_available())
      return;
    // The folder holds at most two CA files and their .tmp by contract.
    constexpr std::size_t kMaxEntries = 32;
    ScopedBus bus;
    DIR *directory = opendir(opensensor::storage::kFlashUploadDirectory);
    if (!directory)
      return;
    std::array<char, kCaPathMax> path{};
    for (std::size_t seen = 0; seen < kMaxEntries; ++seen) {
      const dirent *entry = readdir(directory);
      if (!entry)
        break;
      const std::string_view name(entry->d_name);
      if (!name.ends_with(".tmp"))
        continue;
      const int n = std::snprintf(path.data(), path.size(), "%s/%s",
                                  opensensor::storage::kFlashUploadDirectory,
                                  entry->d_name);
      if (n > 0 && static_cast<std::size_t>(n) < path.size())
        std::remove(path.data());
    }
    closedir(directory);
  }
};

std::atomic<std::uint32_t> published_generation{0};
std::atomic<std::uint32_t> published_reloads{0};
std::atomic<bool> published_on{false};

class DeviceHost final : public conf::Host {
public:
  bool provider_ok(std::string_view value) override {
    return ::config::check_owner_value(::config::OwnerKey::Provider, value)
        .has_value();
  }
  bool url_ok(std::string_view value) override {
    return ::config::check_owner_value(::config::OwnerKey::Url, value)
        .has_value();
  }
  bool certificate_ok(std::span<const std::uint8_t> der) override {
    return up::certificate_ok(der);
  }
  std::size_t owner_provider(std::span<char> out) override {
    const auto settings = ::config::owner_settings();
    const std::size_t n =
        std::min(std::strlen(settings.provider.data()), out.size());
    std::memcpy(out.data(), settings.provider.data(), n);
    return n;
  }
  std::int64_t utc_s() override {
    const ClockView view = clock_view();
    const auto from = static_cast<up::ClockSource>(view.source);
    if (from != up::ClockSource::Host && from != up::ClockSource::Network)
      return 0;
    return view.utc_ns / 1000000000;
  }
  bool link_open(const conf::Caller &owner) override {
    switch (owner.origin) {
    case conf::Origin::Ble:
      return ble::connection_generation() == owner.generation;
    case conf::Origin::Lan:
      return lan::connection_generation(owner.peer) == owner.generation;
    case conf::Origin::Console:
      // The console has no session, only the idle limit ends its draft.
      return true;
    }
    return false;
  }
  conf::TestStart test() override {
    return up::task_test() ? conf::TestStart::Started : conf::TestStart::Busy;
  }
  void retry() override { up::task_retry(); }
  void changed() override { up::task_wake(); }
};

struct Memory {
  DeviceStore store;
  DeviceHost host;
  up::PsaSha256 hash;
  conf::Config config{store, host, hash};
};

Memory *memory = nullptr;
SemaphoreHandle_t lock = nullptr;
// Set once memory and lock are ready, read by the worker and the task.
std::atomic<bool> ready{false};
bool booted = false;

class Locked {
public:
  Locked() { xSemaphoreTake(lock, portMAX_DELAY); }
  ~Locked() { xSemaphoreGive(lock); }
  Locked(const Locked &) = delete;
  Locked &operator=(const Locked &) = delete;
};

void publish() {
  published_on.store(memory->config.on());
  published_generation.store(memory->config.generation());
  published_reloads.store(memory->config.reloads());
  // After the values above, so a task this wakes or starts reads them.
  up::task_settings({.on = memory->config.on(),
                     .target = memory->config.target_state(),
                     .generation = memory->config.generation(),
                     .reloads = memory->config.reloads()});
}

// Storage worker only, under the lock.
void boot_once() {
  if (booted)
    return;
  booted = true;
  memory->config.boot();
  publish();
  oslog.printf("UPLOAD config gen=%lu on=%u complete=%u\n",
               static_cast<unsigned long>(memory->config.generation()),
               memory->config.on() ? 1U : 0U,
               memory->config.complete() ? 1U : 0U);
}

std::uint64_t mono_us() {
  return static_cast<std::uint64_t>(esp_timer_get_time());
}

class Source final : public up::TargetSource {
public:
  std::uint32_t generation() const override {
    return published_generation.load();
  }
  std::uint32_t reloads() const override { return published_reloads.load(); }
  bool on() const override { return published_on.load(); }
  std::expected<void, up::LoadError> load(up::StoredTarget &out) override {
    if (!ready.load(std::memory_order_acquire))
      return std::unexpected(up::LoadError::NoTarget);
    Locked locked;
    if (!booted)
      return std::unexpected(up::LoadError::NoTarget);
    return memory->config.load(out);
  }
};
Source source;

std::size_t page(std::uint8_t page_number, std::span<char> out) {
  Locked locked;
  boot_once();
  if (page_number == 11) {
    // This is the storage worker, so no task starts or ends in between.
    auto status = up::task_status();
    if (!up::task_running()) {
      const auto owner = ::config::owner_settings();
      status.collection = memory->config.collection_state(owner.provider.data(),
                                                          owner.url.data());
    }
    const auto n = up::format_status_json(status, out);
    return n ? *n : 0;
  }
  return memory->config.page(page_number, out, mono_us());
}

ossync::UploadReply set(const ble::ControlRequest &request,
                        std::string_view body) {
  conf::Caller caller{};
  if (request.console) {
    caller.origin = conf::Origin::Console;
  } else if (request.link == ble::Link::Lan) {
    caller.origin = conf::Origin::Lan;
    caller.peer = request.peer;
  } else {
    caller.origin = conf::Origin::Ble;
    // Bonded, encrypted and authenticated, with a pairing mode that asks
    // for a PIN, so the link may carry a secret. The link judged is the one
    // the request arrived on, not one that connected since (#284 review).
    const std::uint32_t before = ble::connection_generation();
    const bool authenticated = ble::link().authenticated;
    caller.authenticated = conf::ble_link_authenticated(
        request.link_generation, before, authenticated,
        ble::connection_generation(),
        ble::pair_mode() != ::config::PairMode::None);
  }
  caller.generation = request.link_generation;
  conf::Reply reply{};
  {
    Locked locked;
    boot_once();
    reply = memory->config.set(caller, body, mono_us());
    publish();
  }
  if (reply.code == conf::Code::Ok)
    return {.ok = true, .code = ble::kErrInvalidConfig, .detail = nullptr};
  // Details are static strings, so the view is NUL terminated.
  return {.ok = false,
          .code = static_cast<ble::Error>(reply.code),
          .detail = reply.detail.data()};
}

constexpr ossync::UploadConfig kHooks{.page = page, .set = set};

} // namespace

bool begin() {
  if (memory)
    return true;
  lock = xSemaphoreCreateMutex();
  void *block =
      heap_caps_malloc(sizeof(Memory), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!lock || !block) {
    oslog.printf("UPLOAD ERROR operation=allocate mem=psram bytes=%u "
                 "purpose=config\n",
                 unsigned(sizeof(Memory)));
    if (block)
      heap_caps_free(block);
    return false;
  }
  memory = new (block) Memory();
  ready.store(true, std::memory_order_release);
  return true;
}

up::TargetSource &target() { return source; }

void service() {
  if (!ready.load(std::memory_order_acquire))
    return;
  Locked locked;
  boot_once();
  memory->config.service(mono_us());
}

const ossync::UploadConfig *hooks() {
  return ready.load(std::memory_order_acquire) ? &kHooks : nullptr;
}

} // namespace oslogger::upload_port::config_port
