// SPDX-License-Identifier: GPL-3.0-or-later
// The PS5 title's start: what a console title must do first, then the boot code's direct start
// (xc2/src/xc2_boot.cpp: no --exefs, a launch.env beside the executable), which sets up everything from the title's
// folder, /app0: the ExeFS, romfs/, save/, work/logs/, the shader cache.
//
// Standard error, where the runtime logs, goes to the PC named in /app0/log-host.txt ("address" or "address:port",
// tools/ps5/log_server.py receives it) when that answers within two seconds, else to klog.
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <xmmintrin.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <ps5platform/klog.h>

int xc2_stub_main(int argc, char** argv);   // xc2/src/xc2_stub.cpp's main, renamed by the build

extern "C" {
int sceSystemServiceHideSplashScreen(void);
int sceSystemServiceLoadExec(const char* path, const char* const* argv);
int sceKernelUsleep(uint32_t microseconds);

// After main returns (PS5_Vulkan's CRT calls this): a title asks the shell to close it and waits; exit() would be
// reported as a crash.
void catchReturnFromMain(int status) {
    std::fprintf(stderr, "[KAR] exit status %d: asking the shell to close the title\n", status);
    std::fflush(nullptr);
    sceSystemServiceLoadExec("exit", nullptr);
    for (;;) sceKernelUsleep(100000);
}
}

namespace {
// Standard error to the PC's log receiver; false when there is none.
bool log_to_pc() {
    FILE* f = std::fopen("/app0/log-host.txt", "r");
    if (!f) return false;
    char line[128] = {};
    const bool read = std::fgets(line, sizeof line, f) != nullptr;
    std::fclose(f);
    if (!read) return false;
    int port = 9944;
    if (char* colon = std::strchr(line, ':')) {
        *colon = '\0';
        port = std::atoi(colon + 1);
    }
    for (char* p = line; *p; ++p)
        if (*p == '\n' || *p == '\r' || *p == ' ') *p = '\0';
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, line, &address.sin_addr) != 1) return false;
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    bool ok = connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0;
    if (!ok && errno == EINPROGRESS) {
        pollfd p{fd, POLLOUT, 0};
        int error = 0;
        socklen_t length = sizeof error;
        ok = poll(&p, 1, 2000) == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) == 0 && error == 0;
    }
    if (!ok) {
        close(fd);
        return false;
    }
    fcntl(fd, F_SETFL, flags);
    std::fflush(stderr);
    dup2(fd, STDERR_FILENO);
    close(fd);
    setvbuf(stderr, nullptr, _IOLBF, 0);
    return true;
}
}  // namespace

int main(int, char**) {
    if (!log_to_pc()) ps5_klog_capture_stderr("[KAR] ");
    std::fprintf(stderr, "[KAR] Kirby Air Riders on the PS5: starting (splash %d)\n", sceSystemServiceHideSplashScreen());
    // The title starts with flush-to-zero and denormals-are-zero; the game's code expects IEEE arithmetic.
    _mm_setcsr(0x1F80);
    chdir("/app0");
    // Stage 1 (docs/PS5-PORT.md): the runtime's own NVN back end, rendering off-screen.
    char exe[] = "/app0/eboot.bin", gfx[] = "--gfx", mode[] = "headless";
    char* argv[] = {exe, gfx, mode, nullptr};
    return xc2_stub_main(3, argv);
}
