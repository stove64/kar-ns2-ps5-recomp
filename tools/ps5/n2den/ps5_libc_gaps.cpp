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
