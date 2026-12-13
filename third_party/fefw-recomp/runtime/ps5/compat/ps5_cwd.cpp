// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: getcwd and realpath answered from a working folder this layer keeps itself. The console's libc
// versions fault in a title (their kernel half lives in libkernel_sys, which a title does not load): the first call,
// GetFullPathNameA from the controls-language lookup, crashed at start (2026-12-13). libc++'s std::filesystem
// (current_path, absolute, canonical) calls these two, so defining them here covers it as well.
//
// The working folder starts as /app0, where kar_main.cpp puts the process; SetCurrentDirectoryA (win32_user.cpp) is
// the only other place that changes it and reports the change through win32::note_cwd. realpath is lexical: it
// resolves "." and ".." and checks that the path exists, but does not follow symbolic links (a title folder has none).
#include <sys/stat.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "win32_internal.h"

namespace {

std::mutex g_lock;
std::string g_cwd = "/app0";

// An absolute, normalised path: no "." or ".." parts, no doubled or trailing slashes ("/" stays "/").
std::string normalise(const std::string& path, const std::string& base) {
    std::string in = path;
    for (char& c : in)
        if (c == '\\') c = '/';
    if (in.empty() || in[0] != '/') in = base + "/" + in;
    std::vector<std::string> parts;
    size_t i = 0;
    while (i <= in.size()) {
        size_t j = in.find('/', i);
        if (j == std::string::npos) j = in.size();
        std::string part = in.substr(i, j - i);
        i = j + 1;
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            if (!parts.empty()) parts.pop_back();
            continue;
        }
        parts.push_back(std::move(part));
    }
    std::string out;
    for (const std::string& p : parts) out += "/" + p;
    return out.empty() ? "/" : out;
}

std::string cwd_copy() {
    std::lock_guard<std::mutex> lk(g_lock);
    return g_cwd;
}

}  // namespace

namespace win32 {
void note_cwd(const char* path) {
    if (!path || !*path) return;
    std::lock_guard<std::mutex> lk(g_lock);
    g_cwd = normalise(path, g_cwd);
}
}  // namespace win32

extern "C" char* getcwd(char* buf, size_t size) {
    const std::string cwd = cwd_copy();
    if (!buf) {
        const size_t want = size ? size : cwd.size() + 1;
        if (want < cwd.size() + 1) {
            errno = ERANGE;
            return nullptr;
        }
        buf = static_cast<char*>(std::malloc(want));
        if (!buf) {
            errno = ENOMEM;
            return nullptr;
        }
    } else if (size == 0) {
        errno = EINVAL;
        return nullptr;
    } else if (size < cwd.size() + 1) {
        errno = ERANGE;
        return nullptr;
    }
    std::memcpy(buf, cwd.c_str(), cwd.size() + 1);
    return buf;
}

extern "C" char* realpath(const char* path, char* resolved) {
    if (!path) {
        errno = EINVAL;
        return nullptr;
    }
    if (!*path) {
        errno = ENOENT;
        return nullptr;
    }
    const std::string out = normalise(path, cwd_copy());
    struct stat st{};
    if (stat(out.c_str(), &st) != 0) return nullptr;   // errno from stat
    if (out.size() + 1 > 1024) {                       // PATH_MAX on the console
        errno = ENAMETOOLONG;
        return nullptr;
    }
    char* dst = resolved ? resolved : static_cast<char*>(std::malloc(out.size() + 1));
    if (!dst) {
        errno = ENOMEM;
        return nullptr;
    }
    std::memcpy(dst, out.c_str(), out.size() + 1);
    return dst;
}
