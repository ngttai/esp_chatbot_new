#pragma once

namespace sd_logger {

// Starts copying log output into memory. Call once, before the first log line of interest.
void install();

// Starts the task that writes the captured output to /sdcard/logs.
void start();

} // namespace sd_logger
