#pragma once
// The options os_logger.cpp and the board files read. The worker watchdog and
// the uploader stay off, no test here covers them.
#define CONFIG_SPIRAM 1
#define CONFIG_OS_LOGGER_HOLD_HOURS 24
#define CONFIG_OS_LOGGER_HOLD_MAX_KIB 2048
