#include "logger_run_board.h"

// See logger_run_waveshare.cpp.
__attribute__((internal_linkage)) bool init_board();
__attribute__((internal_linkage)) void poll_board();
extern "C" __attribute__((internal_linkage)) void app_main();
#pragma clang diagnostic ignored "-Wunused-function"
#include "../firmware/esp-idf-waveshare-epaper-397/logger/main.cpp"

#include "logger_run_epaper.h"

namespace board {
bool rtc_read(std::int64_t &, void *) { return false; }
bool rtc_write(std::int64_t, void *) { return true; }
} // namespace board
bool runboard::restore(const char *) { return false; }
