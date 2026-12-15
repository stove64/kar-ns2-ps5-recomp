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
#include <sys/stat.h>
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
// Whether /app0/launch.env has this line (xc2_boot.cpp reads the file itself, after the arguments are chosen).
bool launch_env_says(const char* line) {
    FILE* f = std::fopen("/app0/launch.env", "r");
    if (!f) return false;
    char buf[512];
    bool found = false;
    while (!found && std::fgets(buf, sizeof buf, f)) {
        size_t n = std::strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) buf[--n] = 0;
        found = std::strcmp(buf, line) == 0;
    }
    std::fclose(f);
    return found;
}

// The renderer reads many EDEN_* switches in its static initializers (n2den's Debug config, FrameStats), before main and
// so before xc2_boot.cpp puts launch.env into the environment: EDEN_NX2_NVN_STORAGE_BUDGET_MIB, EDEN_NX2_NVN_GPU_PROFILE
// and EDEN_NX2_FRAME_STATS were never seen. This runs ahead of every unprioritized initializer and sets the EDEN_ lines.
__attribute__((constructor(101))) void early_renderer_env() {
    FILE* f = std::fopen("/app0/launch.env", "r");
    if (!f) return;
    char buf[512];
    while (std::fgets(buf, sizeof buf, f)) {
        size_t n = std::strlen(buf);
        while (n && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) buf[--n] = 0;
        if (std::strncmp(buf, "EDEN_", 5) != 0) continue;
        char* eq = std::strchr(buf, '=');
        if (!eq) continue;
        *eq = 0;
        setenv(buf, eq + 1, 1);
    }
    std::fclose(f);
}
}  // namespace

int main(int, char**) {
    // Standard error (RADV's winsys reports, "radv/ps5 submissions: ..." every 10 s, and anything else written there)
    // goes to /app0/user/log/stderr.txt beside n2den's log, where it can be copied off; klog when the file cannot be made.
    // The stream is moved, not descriptor 2 (the console refuses dup2).
    if (!log_to_pc()) {
        mkdir("/app0/user", 0777);
        mkdir("/app0/user/log", 0777);
        if (FILE* f = std::fopen("/app0/user/log/stderr.txt", "w")) {
            setvbuf(f, nullptr, _IOLBF, 0);
            stderr = f;
        } else {
            ps5_klog_capture_stderr("[KAR] ");
        }
    }
    std::fprintf(stderr, "[KAR] Kirby Air Riders on the PS5: starting (splash %d)\n", sceSystemServiceHideSplashScreen());
    // The title starts with flush-to-zero and denormals-are-zero; the game's code expects IEEE arithmetic.
    _mm_setcsr(0x1F80);
    chdir("/app0");
    // n2den (NXRT_NVN_BACKEND=n2den in launch.env) presents on the TV; the runtime's own NVN back end (stage 1) renders
    // off-screen, so the title asks for headless mode only then.
    char exe[] = "/app0/eboot.bin", gfx[] = "--gfx", mode[] = "headless";
    char* argv[] = {exe, gfx, mode, nullptr};
    return xc2_stub_main(launch_env_says("NXRT_NVN_BACKEND=n2den") ? 1 : 3, argv);
}
