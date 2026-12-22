#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

// This adapter owns V2 UART1, SDMMC, the gauge I2C bus with the SEN63C and
// SPS30 on it, and the RGB controller.
// It is deliberately local to the Waveshare trial; shared services borrow
// hooks.
namespace board {
// V2 pins, the one copy. board_io.cpp configures them and each app prints
// them in its boot lines.
inline constexpr int kSensorRx = 1; // sensor TX -> host RX
inline constexpr int kSensorTx = 2; // sensor RX <- host TX; V1 gauge conflict
inline constexpr int kSdClk = 5;
inline constexpr int kSdCmd = 4;
inline constexpr int kSdData0 = 6;
inline constexpr int kGaugeSda = 15;
inline constexpr int kGaugeScl = 16;
// The MAX17048, SEN63C and SPS30 share this bus. The SPS30 allows 100 kHz at
// most (datasheet v2.0, section 6).
inline constexpr std::uint32_t kGaugeI2cHz = 100000;
inline constexpr int kIndicatorLed = 38;

bool start_sensor();
int read_sensor();
bool mount_card();
// Storage worker only, under the logger bus lock. Unmount and mount again so
// a reinserted card or space freed elsewhere is seen. Never formats.
bool remount_card();
// True while the SD DMA buffer is reserved. Once reserved it stays, also with
// no card, so a card inserted later can mount after radios start (#168).
bool sd_buffer_reserved();
// True once, the first time no buffer is reserved when a remount fails.
bool sd_buffer_unavailable_once();
std::uint32_t cluster_bytes(); // 0 when unknown
std::uint32_t volume_serial(); // FAT volume serial, 0 when unknown
// Storage worker only, under the logger bus lock. False once the card stops
// answering SD CMD13, as a pulled card does.
bool card_present();
bool storage_free_bytes(std::uint64_t &free_bytes);
std::uint64_t card_bytes();
std::uint64_t storage_total_bytes();
std::uint64_t storage_used_bytes();
// Starts the I2C bus and adds the gauge, the SEN63C and the SPS30. False when
// the bus or the gauge device could not be created.
bool start_gauge();
// Max17048Io::read adapter for the gauge device on I2C_NUM_0. `address` must
// be the device address bound in start_gauge. Keeps the last esp_err_t.
bool gauge_read(void *context, std::uint8_t address, std::uint8_t reg,
                std::span<std::uint8_t> data);
// Max17048Io::write adapter, same device and error tracking. Only the
// shared driver's reset-indicator clear uses it.
bool gauge_write(void *context, std::uint8_t address, std::uint8_t reg,
                 std::span<const std::uint8_t> data);
int gauge_last_error();
// Sen6xIo and Sps30Io adapters on the same bus. `address` must be that of the
// SEN63C or the SPS30. They keep their own last esp_err_t.
bool sensor_write(void *context, std::uint8_t address,
                  std::span<const std::uint8_t> data);
bool sensor_read(void *context, std::uint8_t address,
                 std::span<std::uint8_t> data);
// Blocks the calling task for at least `milliseconds`.
void sensor_delay_ms(void *context, std::uint32_t milliseconds);
int sensor_last_error();
bool start_indicator();
void indicator(std::uint8_t red, std::uint8_t green, std::uint8_t blue);
} // namespace board
