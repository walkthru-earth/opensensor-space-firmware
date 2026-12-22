#pragma once
// The fields of ESP-IDF v6.1.1 the two panel drivers name, in its order.
#include <cstddef>
#include <cstdint>

#include "esp_err.h"
enum spi_host_device_t { SPI1_HOST, SPI2_HOST, SPI3_HOST };
enum spi_dma_chan_t { SPI_DMA_CH_AUTO = 3 };
enum esp_intr_cpu_affinity_t { ESP_INTR_CPU_AFFINITY_AUTO };
enum spi_clock_source_t { SPI_CLK_SRC_DEFAULT };
enum spi_sampling_point_t { SPI_SAMPLING_POINT_PHASE_0 };
struct spi_bus_config_t {
  int mosi_io_num;
  int miso_io_num;
  int sclk_io_num;
  int quadwp_io_num;
  int quadhd_io_num;
  int data4_io_num;
  int data5_io_num;
  int data6_io_num;
  int data7_io_num;
  bool data_io_default_level;
  int max_transfer_sz;
  std::uint32_t dma_burst_size;
  std::uint32_t flags;
  esp_intr_cpu_affinity_t isr_cpu_id;
  int intr_flags;
};
struct spi_transaction_t {
  std::uint32_t flags;
  std::uint16_t cmd;
  std::uint64_t addr;
  std::size_t length;
  std::size_t rxlength;
  void *user;
  const void *tx_buffer;
  void *rx_buffer;
};
using transaction_cb_t = void (*)(spi_transaction_t *);
struct spi_device_interface_config_t {
  std::uint8_t command_bits;
  std::uint8_t address_bits;
  std::uint8_t dummy_bits;
  std::uint8_t mode;
  spi_clock_source_t clock_source;
  std::uint16_t duty_cycle_pos;
  std::uint16_t cs_ena_pretrans;
  std::uint8_t cs_ena_posttrans;
  int clock_speed_hz;
  int input_delay_ns;
  spi_sampling_point_t sample_point;
  int spics_io_num;
  std::uint32_t flags;
  int queue_size;
  transaction_cb_t pre_cb;
  transaction_cb_t post_cb;
};
struct spi_device_t;
using spi_device_handle_t = spi_device_t *;
esp_err_t spi_bus_initialize(spi_host_device_t host,
                             const spi_bus_config_t *config,
                             spi_dma_chan_t dma);
esp_err_t spi_bus_free(spi_host_device_t host);
esp_err_t spi_bus_add_device(spi_host_device_t host,
                             const spi_device_interface_config_t *config,
                             spi_device_handle_t *handle);
esp_err_t spi_bus_remove_device(spi_device_handle_t handle);
esp_err_t spi_device_polling_transmit(spi_device_handle_t handle,
                                      spi_transaction_t *transaction);
