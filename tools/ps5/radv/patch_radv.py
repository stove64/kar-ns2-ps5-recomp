#!/usr/bin/env python3
"""Patches PS5_Vulkan's RADV source tree (.deps/work/radv-src, PS5_Mesa at PS5_Vulkan's pin) for Kirby.

1. The console's AGC submission on a thread of its own. radv_ps5_submit flushed the submission's words from the CPU's
   caches and called sceAgcDriverSubmitDcb on the submitting thread: in City Trial ~0.4 ms a call, 2.0-2.5 s of every
   10 s (run 1797368702's "radv/ps5 submissions": agc_ms), all of it on n2den's one replay thread, which is the frame's
   bottleneck. A FIFO worker now makes the flush and the call in order; radv_ps5_submit queues and returns. The words
   stay valid (the ring range and a dedicated block are released only once the queue's marker passes the submission,
   which it cannot before it is made), and every wait on the queue already waits for the marker. A failed AGC call is
   returned by the next radv_ps5_submit.

    python3 patch_radv.py <radv-src>     (idempotent)
"""
import sys
from pathlib import Path

MARK = "kar-ns2-ps5-recomp: async AGC"
SIG = "int\nradv_ps5_submit(uint32_t *words, uint32_t count, volatile uint32_t *marker, uint32_t marker_value)\n{"

ASYNC = r'''
/* %s: the flush and sceAgcDriverSubmitDcb on a thread of their own, in
 * submission order (tools/ps5/radv/patch_radv.py in kar-ns2-ps5-recomp). */
#define RADV_PS5_AGC_JOBS 512
static struct {
   uint32_t *words;
   uint32_t count;
} radv_ps5_agc_jobs[RADV_PS5_AGC_JOBS];
static uint64_t radv_ps5_agc_head, radv_ps5_agc_tail;
static mtx_t radv_ps5_agc_lock;
static cnd_t radv_ps5_agc_wanted, radv_ps5_agc_room;
static once_flag radv_ps5_agc_once = ONCE_FLAG_INIT;
static int32_t radv_ps5_agc_failed;

static int
radv_ps5_agc_body(void *unused)
{
   (void)unused;
   mtx_lock(&radv_ps5_agc_lock);
   for (;;) {
      while (radv_ps5_agc_head == radv_ps5_agc_tail)
         cnd_wait(&radv_ps5_agc_wanted, &radv_ps5_agc_lock);
      uint32_t *const words = radv_ps5_agc_jobs[radv_ps5_agc_head %% RADV_PS5_AGC_JOBS].words;
      const uint32_t count = radv_ps5_agc_jobs[radv_ps5_agc_head %% RADV_PS5_AGC_JOBS].count;
      mtx_unlock(&radv_ps5_agc_lock);
      const int result = radv_ps5_submit_direct(words, count, NULL, 0);
      if (result != 0) {
         fprintf(stderr, "radv/ps5: sceAgcDriverSubmitDcb failed (async): 0x%%08x\n", (unsigned)result);
         p_atomic_set(&radv_ps5_agc_failed, result);
      }
      mtx_lock(&radv_ps5_agc_lock);
      radv_ps5_agc_head++;
      cnd_broadcast(&radv_ps5_agc_room);
   }
   return 0;
}

static void
radv_ps5_agc_start(void)
{
   mtx_init(&radv_ps5_agc_lock, mtx_plain);
   cnd_init(&radv_ps5_agc_wanted);
   cnd_init(&radv_ps5_agc_room);
   thrd_t thread;
   if (thrd_create(&thread, radv_ps5_agc_body, NULL) == thrd_success)
      thrd_detach(thread);
}

int
radv_ps5_submit(uint32_t *words, uint32_t count, volatile uint32_t *marker, uint32_t marker_value)
{
   (void)marker;
   (void)marker_value;
   const int32_t failed = p_atomic_read(&radv_ps5_agc_failed);
   if (failed != 0)
      return failed;
   call_once(&radv_ps5_agc_once, radv_ps5_agc_start);
   mtx_lock(&radv_ps5_agc_lock);
   while (radv_ps5_agc_tail - radv_ps5_agc_head >= RADV_PS5_AGC_JOBS)
      cnd_wait(&radv_ps5_agc_room, &radv_ps5_agc_lock);
   radv_ps5_agc_jobs[radv_ps5_agc_tail %% RADV_PS5_AGC_JOBS].words = words;
   radv_ps5_agc_jobs[radv_ps5_agc_tail %% RADV_PS5_AGC_JOBS].count = count;
   radv_ps5_agc_tail++;
   cnd_signal(&radv_ps5_agc_wanted);
   mtx_unlock(&radv_ps5_agc_lock);
   return 0;
}
''' % MARK


def main():
    path = Path(sys.argv[1]) / "src/amd/vulkan/winsys/ps5/radv_ps5_platform.c"
    text = path.read_text()
    if MARK in text:
        print("patch_radv.py: already patched")
        return 0
    start = text.find(SIG)
    prospero = text.find("#if defined(__PROSPERO__)", text.find("#if defined(__PROSPERO__)") + 1)
    if start < 0 or prospero < 0 or start < prospero:
        print("patch_radv.py: radv_ps5_submit (console) not found where expected", file=sys.stderr)
        return 1
    # The console's function becomes radv_ps5_submit_direct; its end is the first "\n}\n" after it.
    end = text.index("\n}\n", start) + 3
    body = text[start:end].replace("int\nradv_ps5_submit(", "static int\nradv_ps5_submit_direct(", 1)
    text = text[:start] + body + ASYNC + text[end:]
    path.write_text(text)
    print("patch_radv.py: radv_ps5_submit now queues to an AGC thread")
    return 0


if __name__ == "__main__":
    sys.exit(main())
