// kar-ps5 probe: log lines to klog and, when a PC is listening, over TCP to it.
// SPDX-License-Identifier: MIT
#include "log_sink.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "kar_probe_config.h"
#include "platform.h"

namespace {
int g_socket = -1;
std::mutex g_mutex;

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    return s;
}

// "address" or "address:port"
bool parse_target(const std::string& text, std::string& host, int& port) {
    const auto colon = text.find(':');
    host = trim(text.substr(0, colon));
    if (colon != std::string::npos) port = std::atoi(text.c_str() + colon + 1);
    return !host.empty() && port > 0 && port < 65536;
}

int connect_with_timeout(const char* host, int port, int timeout_ms) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, host, &address.sin_addr) != 1) {
        say("kar-probe: log host '%s' is not an IPv4 address", host);
        return -1;
    }
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        say("kar-probe: socket failed: %s", std::strerror(errno));
        return -1;
    }
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int result = connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address));
    if (result != 0 && errno == EINPROGRESS) {
        pollfd p{fd, POLLOUT, 0};
        result = poll(&p, 1, timeout_ms) == 1 ? 0 : -1;
        int error = 0;
        socklen_t length = sizeof(error);
        if (result == 0 && (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) != 0 || error != 0)) {
            errno = error;
            result = -1;
        }
    }
    if (result != 0) {
        say("kar-probe: no log server at %s:%d (%s): klog only", host, port, std::strerror(errno));
        close(fd);
        return -1;
    }
    fcntl(fd, F_SETFL, flags);  // blocking writes from here on
    return fd;
}
}  // namespace

void log_sink_open() {
    std::string host = KAR_LOG_HOST;
    int port = KAR_LOG_PORT;
    if (FILE* file = std::fopen("/app0/log-host.txt", "r")) {
        char line[128] = {};
        if (std::fgets(line, sizeof(line), file)) {
            std::string file_host;
            int file_port = KAR_LOG_PORT;
            if (parse_target(line, file_host, file_port)) {
                host = file_host;
                port = file_port;
            }
        }
        std::fclose(file);
    }
    if (host.empty()) {
        say("kar-probe: no log host (log-host.txt or LOG_HOST): klog only");
        return;
    }
    const int fd = connect_with_timeout(host.c_str(), port, 2000);
    std::lock_guard lock(g_mutex);
    g_socket = fd;
}

void log_sink_close() {
    std::lock_guard lock(g_mutex);
    if (g_socket >= 0) close(g_socket);
    g_socket = -1;
}

void plog(const char* format, ...) {
    char line[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    say("%s", line);
    std::lock_guard lock(g_mutex);
    if (g_socket < 0) return;
    const size_t length = std::strlen(line);
    line[length] = '\n';
    const char* p = line;
    size_t left = length + 1;
    while (left) {
        const ssize_t sent = send(g_socket, p, left, 0);
        if (sent <= 0) {
            close(g_socket);
            g_socket = -1;
            return;
        }
        p += sent;
        left -= static_cast<size_t>(sent);
    }
}
