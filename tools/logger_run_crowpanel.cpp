#include "logger_run_board.h"

// See logger_run_waveshare.cpp.
__attribute__((internal_linkage)) bool init_board();
__attribute__((internal_linkage)) void poll_board();
extern "C" __attribute__((internal_linkage)) void app_main();
#pragma clang diagnostic ignored "-Wunused-function"
#include "../firmware/esp-idf-crowpanel-epaper/logger/main.cpp"

#include "logger_run_epaper.h"

// The real history_restore.cpp on the files of the run. One line with each
// PM2.5 point of the 2 hour chart, oldest first, the empty ones left out.
bool runboard::restore(const char *directory) {
  static ui::History charts;
  opensensor::crowpanel::restore_history(charts, directory);
  const auto series = charts.series(ui::Metric::Pm25, ui::Window::Recent);
  std::printf("CHART");
  for (std::size_t i = 0; i < series.size(); ++i)
    if (const float value = series[i]; std::isfinite(value))
      std::printf(" %g", static_cast<double>(value));
  std::printf("\n");
  return true;
}
