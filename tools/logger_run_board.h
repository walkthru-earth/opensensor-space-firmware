#pragma once

// One board in logger-run-test. Each logger_run_<board>.cpp includes the board
// file that holds the logger config and the hooks, unchanged, and gives the
// test these five calls.

#include <cstdint>

namespace runboard {
// Starts the logger with the config and the hooks of the board.
bool begin();
// What the sensors of the board have to say for the next row. Before
// `answered` no sensor has reported.
void sensors(std::int64_t now_us, bool answered);
// Settings that a phone sends to a new board, and later ones that start a new
// file. Only a board with a sensor policy takes a typed serial.
const char *label(bool changed);
// The board loop, as far as the logger goes.
void poll();
// Reads the charts back from `directory` and prints them. False on a board
// without that feature.
bool restore(const char *directory);
} // namespace runboard
