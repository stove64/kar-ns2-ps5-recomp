// kar-ps5 probe: log lines to klog and, when a PC is listening, over TCP to it.
// SPDX-License-Identifier: MIT
#pragma once

// Connect to the PC named in /app0/log-host.txt ("address" or "address:port"), else the
// build's KAR_LOG_HOST:KAR_LOG_PORT. Without either, or when the PC does not answer
// within two seconds, lines go to klog only.
void log_sink_open();
void log_sink_close();

// One line: to klog (the template's say) and to the PC, flushed at once.
void plog(const char* format, ...) __attribute__((format(printf, 1, 2)));
