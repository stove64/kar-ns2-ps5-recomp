// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build of n2den only: two C library functions the console does not have, which Eden's code reaches on paths that
// mean nothing to a title. Each answers "none", as the function does when there is nothing to find.
#include <net/if.h>
#include <pwd.h>

#include <cerrno>

extern "C" {

// Boost.Asio (n2den's debug server) for a scoped IPv6 address ("fe80::1%eth0"): no named interfaces here.
unsigned int if_nametoindex(const char*) {
    errno = ENXIO;
    return 0;
}

// Common::FS::GetHomeDirectory when $HOME is unset: a title has no user account.
struct passwd* getpwuid(uid_t) {
    return nullptr;
}

}

// The thread-local wrappers' init functions for n2den's three record-ahead flags (video_core/nvn/prerec_probe.h). An
// extern thread_local variable is read through a weak reference to its init function, which exists only when the
// definition needs dynamic initialisation; these are constants (false, false, 0 in prerec_probe.cpp), so the reference
// stays undefined and resolves to null on Linux. The console's title converter refuses any undefined import, weak or
// not, and lld 18 has no -z nodynamic-undefined-weak: empty init functions are what the variables need.
extern "C" {
void _ZTHN11VideoCommon3Nvn6PreRec6Detail8ra_aheadE() {}
void _ZTHN11VideoCommon3Nvn6PreRec6Detail8ra_traceE() {}
void _ZTHN11VideoCommon3Nvn6PreRec6Detail14ra_trace_firedE() {}
}
