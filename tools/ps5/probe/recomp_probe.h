// kar-ps5 probe: what the Kirby recomp's runtime needs from the console.
// SPDX-License-Identifier: MIT
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Runs every check once, logs one line per result and a summary, and releases all it took.
// Called from main() before the starter program draws.
void recomp_probe_run(void);

#ifdef __cplusplus
}
#endif
