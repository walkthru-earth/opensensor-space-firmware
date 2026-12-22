#pragma once

// Seeds the chart history at boot from this Thing's own finalized Parquet
// files of earlier boots, so a reset does not leave the 2 h and 24 h charts
// empty. Read only, it opens NVS "parquet" with NVS_READONLY and reads the
// card, never writes, renames or deletes anything.
//
// Where rows come from. The dated files of the two newest day folders. A
// ".partial" (a power cut before finalize), an Item and every name that is not
// data_HHMM or data_HHMM_NN are skipped.
//
// Boot order. Monotonic time restarts at 0 each boot, so the file name gives
// the order between boots and the footer says which boot wrote a file. The
// pure ordering is in restore_order.h.
//
// Budget. At most 24 h of rows in total, newest boot first, each boot's
// newest rows first, a restart point between boots. About 8 s at most, the
// rows read by then are kept. Every failure only leaves less history, it
// never stops logging.
//
// Call once from the board task after the card is mounted and before
// oslogger::begin(), so no storage worker shares the card yet, and before the
// UI task that owns `history` starts. Logs one "OS HISTORY" line.

#include "epaper_ui/history.h"

namespace opensensor::crowpanel {

void restore_history(ui::History &history, const char *output_directory);

} // namespace opensensor::crowpanel
