// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdio>
#include "windows.h"
static LPVOID main_fiber, a, b; static int trace[16], n = 0;
static void WINAPI fa(LPVOID p) { for (int i = 0; i < 3; ++i) { trace[n++] = 10 + i; double d = 1.5 * i; SwitchToFiber(b); trace[n++] = int(d * 2); } SwitchToFiber(main_fiber); }
static void WINAPI fb(LPVOID p) { for (;;) { trace[n++] = 20; SwitchToFiber(a); } }
int main() { main_fiber = ConvertThreadToFiber(nullptr); a = CreateFiber(0, fa, nullptr); b = CreateFiber(64 << 10, fb, nullptr);
  SwitchToFiber(a); int want[] = {10, 20, 0, 11, 20, 3, 12, 20, 6}; bool ok = n == 9;
  for (int i = 0; i < 9 && ok; ++i) ok = trace[i] == want[i];
  DeleteFiber(a); DeleteFiber(b); std::printf("fibers %s (n=%d)\n", ok ? "ok" : "FAILED", n); return !ok; }
