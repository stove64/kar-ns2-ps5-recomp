// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: Win32 files, strings, modules, environment and registry (win32_api.h), on the
// console's POSIX file calls. Paths are UTF-8; backslashes are turned into slashes.
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "win32_internal.h"

using win32::as;
using win32::Object;
using win32::set_error_from_errno;

namespace {

struct File final : Object {
    int fd = -1;
    ~File() override {
        if (fd >= 0) close(fd);
    }
};

std::string native(const char* path) {
    std::string s = path ? path : "";
    for (char& c : s)
        if (c == '\\') c = '/';
    return s;
}

std::string native(const wchar_t* path) { return native(win32::utf8(path).c_str()); }

bool access_ok(const std::string& path) { return access(path.c_str(), F_OK) == 0; }

HANDLE open_file(const std::string& path, DWORD access, DWORD disposition) {
    int flags = (access & GENERIC_WRITE) ? ((access & GENERIC_READ) ? O_RDWR : O_WRONLY) : O_RDONLY;
    switch (disposition) {
        case CREATE_NEW: flags |= O_CREAT | O_EXCL; break;
        case CREATE_ALWAYS: flags |= O_CREAT | O_TRUNC; break;
        case OPEN_ALWAYS: flags |= O_CREAT; break;
        case TRUNCATE_EXISTING: flags |= O_TRUNC; break;
        default: break;   // OPEN_EXISTING
    }
    const bool existed = access_ok(path);
    const int fd = open(path.c_str(), flags | O_CLOEXEC, 0666);
    if (fd < 0) {
        set_error_from_errno(errno);
        return INVALID_HANDLE_VALUE;
    }
    auto* f = new File;
    f->fd = fd;
    // As Windows reports it: CREATE_ALWAYS / OPEN_ALWAYS over an existing file.
    SetLastError((disposition == CREATE_ALWAYS || disposition == OPEN_ALWAYS) && existed ? ERROR_ALREADY_EXISTS
                                                                                         : ERROR_SUCCESS);
    return f;
}

void filetime_of(const timespec& t, FILETIME* out) {
    const uint64_t v = 116444736000000000ull + uint64_t(t.tv_sec) * 10000000ull + uint64_t(t.tv_nsec) / 100;
    out->dwLowDateTime = DWORD(v);
    out->dwHighDateTime = DWORD(v >> 32);
}

BOOL attributes_ex(const std::string& path, LPVOID data) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) {
        set_error_from_errno(errno);
        return FALSE;
    }
    auto* d = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(data);
    std::memset(d, 0, sizeof(*d));
    d->dwFileAttributes = S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    filetime_of(st.st_mtim, &d->ftLastWriteTime);
    filetime_of(st.st_atim, &d->ftLastAccessTime);
    filetime_of(st.st_ctim, &d->ftCreationTime);
    d->nFileSizeHigh = DWORD(uint64_t(st.st_size) >> 32);
    d->nFileSizeLow = DWORD(st.st_size);
    return TRUE;
}

DWORD attributes(const std::string& path) {
    struct stat st{};
    if (stat(path.c_str(), &st) != 0) {
        set_error_from_errno(errno);
        return INVALID_FILE_ATTRIBUTES;
    }
    return S_ISDIR(st.st_mode) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}

BOOL move(const std::string& from, const std::string& to, DWORD flags) {
    if (!(flags & MOVEFILE_REPLACE_EXISTING) && access_ok(to)) {
        SetLastError(ERROR_ALREADY_EXISTS);
        return FALSE;
    }
    if (rename(from.c_str(), to.c_str()) != 0) {
        set_error_from_errno(errno);
        return FALSE;
    }
    return TRUE;
}

// Decode one UTF-8 sequence; -1 when it is not valid.
int32_t decode(const unsigned char*& p, const unsigned char* end) {
    const unsigned c = *p++;
    if (c < 0x80) return int32_t(c);
    int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : -1;
    if (extra < 0 || c >= 0xF8 || end - p < extra) return -1;
    int32_t v = int32_t(c & (0x3F >> extra));
    for (int i = 0; i < extra; ++i) {
        if ((*p & 0xC0) != 0x80) return -1;
        v = (v << 6) | (*p++ & 0x3F);
    }
    return v;
}

int encode(uint32_t v, char* out) {
    if (v < 0x80) { out[0] = char(v); return 1; }
    if (v < 0x800) { out[0] = char(0xC0 | (v >> 6)); out[1] = char(0x80 | (v & 0x3F)); return 2; }
    if (v < 0x10000) {
        out[0] = char(0xE0 | (v >> 12)); out[1] = char(0x80 | ((v >> 6) & 0x3F)); out[2] = char(0x80 | (v & 0x3F));
        return 3;
    }
    out[0] = char(0xF0 | (v >> 18)); out[1] = char(0x80 | ((v >> 12) & 0x3F));
    out[2] = char(0x80 | ((v >> 6) & 0x3F)); out[3] = char(0x80 | (v & 0x3F));
    return 4;
}

}  // namespace

// ---- strings --------------------------------------------------------------------------------------
std::string win32::utf8(const wchar_t* text, int length) {
    std::string out;
    if (!text) return out;
    const size_t n = length < 0 ? wcslen(text) : size_t(length);
    out.reserve(n);
    char buf[4];
    for (size_t i = 0; i < n; ++i) out.append(buf, encode(uint32_t(text[i]), buf));
    return out;
}

std::wstring win32::wide(const char* text, int length) {
    std::wstring out;
    if (!text) return out;
    const auto* p = reinterpret_cast<const unsigned char*>(text);
    const auto* end = p + (length < 0 ? std::strlen(text) : size_t(length));
    while (p < end) {
        const int32_t v = decode(p, end);
        out.push_back(v < 0 ? L'\xFFFD' : wchar_t(v));
    }
    return out;
}

int MultiByteToWideChar(UINT, DWORD flags, LPCSTR in, int in_length, LPWSTR out, int out_length) {
    if (!in) return 0;
    // -1: the input is NUL-terminated and the NUL is counted, as on Windows.
    const size_t n = in_length < 0 ? std::strlen(in) + 1 : size_t(in_length);
    const auto* p = reinterpret_cast<const unsigned char*>(in);
    const auto* end = p + n;
    int count = 0;
    while (p < end) {
        int32_t v = decode(p, end);
        if (v < 0) {
            if (flags & MB_ERR_INVALID_CHARS) {
                SetLastError(ERROR_NO_UNICODE_TRANSLATION);
                return 0;
            }
            v = 0xFFFD;
        }
        if (out_length) {
            if (count >= out_length) {
                SetLastError(ERROR_INSUFFICIENT_BUFFER);
                return 0;
            }
            out[count] = wchar_t(v);
        }
        ++count;
    }
    return count;
}

int WideCharToMultiByte(UINT, DWORD, LPCWSTR in, int in_length, LPSTR out, int out_length, LPCSTR, BOOL* used_default) {
    if (!in) return 0;
    if (used_default) *used_default = FALSE;
    const size_t n = in_length < 0 ? wcslen(in) + 1 : size_t(in_length);
    int count = 0;
    char buf[4];
    for (size_t i = 0; i < n; ++i) {
        const int k = encode(uint32_t(in[i]), buf);
        if (out_length) {
            if (count + k > out_length) {
                SetLastError(ERROR_INSUFFICIENT_BUFFER);
                return 0;
            }
            std::memcpy(out + count, buf, size_t(k));
        }
        count += k;
    }
    return count;
}

// ---- files ----------------------------------------------------------------------------------------
HANDLE CreateFileA(LPCSTR path, DWORD access, DWORD, LPSECURITY_ATTRIBUTES, DWORD disposition, DWORD, HANDLE) {
    return open_file(native(path), access, disposition);
}
HANDLE CreateFileW(LPCWSTR path, DWORD access, DWORD, LPSECURITY_ATTRIBUTES, DWORD disposition, DWORD, HANDLE) {
    return open_file(native(path), access, disposition);
}
HANDLE CreateFileW(const char* path, DWORD access, DWORD, LPSECURITY_ATTRIBUTES, DWORD disposition, DWORD, HANDLE) {
    return open_file(native(path), access, disposition);
}

// With an OVERLAPPED the read is at its offset (the runtime opens no file for overlapped I/O, so it is
// the positional read Windows does for a synchronous handle), and the file position does not move.
BOOL ReadFile(HANDLE file, LPVOID buffer, DWORD bytes, LPDWORD read_bytes, LPOVERLAPPED overlapped) {
    auto* f = as<File>(file);
    if (!f) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    ssize_t n;
    if (overlapped) {
        const off_t at = off_t(uint64_t(overlapped->OffsetHigh) << 32 | overlapped->Offset);
        n = pread(f->fd, buffer, bytes, at);
        if (n == 0 && bytes) {
            if (read_bytes) *read_bytes = 0;
            SetLastError(ERROR_HANDLE_EOF);
            return FALSE;
        }
    } else {
        n = read(f->fd, buffer, bytes);
    }
    if (n < 0) {
        set_error_from_errno(errno);
        if (read_bytes) *read_bytes = 0;
        return FALSE;
    }
    if (read_bytes) *read_bytes = DWORD(n);
    return TRUE;
}

BOOL WriteFile(HANDLE file, LPCVOID buffer, DWORD bytes, LPDWORD written, LPOVERLAPPED overlapped) {
    auto* f = as<File>(file);
    if (!f) {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }
    const ssize_t n = overlapped
        ? pwrite(f->fd, buffer, bytes, off_t(uint64_t(overlapped->OffsetHigh) << 32 | overlapped->Offset))
        : write(f->fd, buffer, bytes);
    if (n < 0) {
        set_error_from_errno(errno);
        if (written) *written = 0;
        return FALSE;
    }
    if (written) *written = DWORD(n);
    return TRUE;
}

BOOL SetFilePointerEx(HANDLE file, LARGE_INTEGER distance, PLARGE_INTEGER position, DWORD method) {
    auto* f = as<File>(file);
    if (!f) return FALSE;
    const int whence = method == FILE_CURRENT ? SEEK_CUR : method == FILE_END ? SEEK_END : SEEK_SET;
    const off_t at = lseek(f->fd, off_t(distance.QuadPart), whence);
    if (at < 0) {
        set_error_from_errno(errno);
        return FALSE;
    }
    if (position) position->QuadPart = at;
    return TRUE;
}

BOOL GetFileSizeEx(HANDLE file, PLARGE_INTEGER size) {
    auto* f = as<File>(file);
    struct stat st{};
    if (!f || fstat(f->fd, &st) != 0) return FALSE;
    size->QuadPart = st.st_size;
    return TRUE;
}

BOOL FlushFileBuffers(HANDLE file) {
    auto* f = as<File>(file);
    return f && fsync(f->fd) == 0;
}

BOOL SetEndOfFile(HANDLE file) {
    auto* f = as<File>(file);
    if (!f) return FALSE;
    const off_t at = lseek(f->fd, 0, SEEK_CUR);
    return at >= 0 && ftruncate(f->fd, at) == 0;
}

BOOL DeleteFileA(LPCSTR path) {
    if (unlink(native(path).c_str()) != 0) {
        set_error_from_errno(errno);
        return FALSE;
    }
    return TRUE;
}
BOOL DeleteFileW(LPCWSTR path) { return DeleteFileA(native(path).c_str()); }

DWORD GetFileAttributesA(LPCSTR path) { return attributes(native(path)); }
DWORD GetFileAttributesW(LPCWSTR path) { return attributes(native(path)); }
BOOL GetFileAttributesExA(LPCSTR path, GET_FILEEX_INFO_LEVELS, LPVOID data) { return attributes_ex(native(path), data); }
BOOL GetFileAttributesExW(LPCWSTR path, GET_FILEEX_INFO_LEVELS, LPVOID data) { return attributes_ex(native(path), data); }
BOOL GetFileAttributesExW(const char* path, GET_FILEEX_INFO_LEVELS, LPVOID data) {
    return attributes_ex(native(path), data);
}

BOOL CreateDirectoryA(LPCSTR path, LPSECURITY_ATTRIBUTES) {
    if (mkdir(native(path).c_str(), 0777) != 0) {
        set_error_from_errno(errno);
        return FALSE;
    }
    return TRUE;
}
BOOL CreateDirectoryW(LPCWSTR path, LPSECURITY_ATTRIBUTES a) { return CreateDirectoryA(native(path).c_str(), a); }

BOOL MoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) { return move(native(from), native(to), flags); }
BOOL MoveFileExW(LPCWSTR from, LPCWSTR to, DWORD flags) { return move(native(from), native(to), flags); }
BOOL MoveFileExW(const char* from, const char* to, DWORD flags) { return move(native(from), native(to), flags); }

DWORD GetFullPathNameA(LPCSTR path, DWORD length, LPSTR buffer, LPSTR* file_part) {
    std::string p = native(path);
    if (p.empty() || p[0] != '/') {
        char cwd[1024];
        if (!getcwd(cwd, sizeof cwd)) return 0;
        p = std::string(cwd) + "/" + p;
    }
    if (p.size() + 1 > length) return DWORD(p.size() + 1);
    std::memcpy(buffer, p.c_str(), p.size() + 1);
    if (file_part) {
        char* slash = std::strrchr(buffer, '/');
        *file_part = slash ? slash + 1 : buffer;
    }
    return DWORD(p.size());
}

FILE* _wfopen(const wchar_t* path, const wchar_t* mode) {
    return std::fopen(native(path).c_str(), win32::utf8(mode).c_str());
}
FILE* _wfopen(const char* path, const wchar_t* mode) {
    return std::fopen(native(path).c_str(), win32::utf8(mode).c_str());
}

// The one INI read the runtime makes this way: [section] key = value, ';' or '#' comments.
DWORD GetPrivateProfileStringA(LPCSTR section, LPCSTR key, LPCSTR fallback, LPSTR out, DWORD size, LPCSTR file) {
    std::string value = fallback ? fallback : "";
    if (FILE* f = std::fopen(native(file).c_str(), "r")) {
        char line[1024];
        bool in_section = false;
        while (std::fgets(line, sizeof line, f)) {
            std::string s = line;
            while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
            size_t b = s.find_first_not_of(" \t");
            if (b == std::string::npos || s[b] == ';' || s[b] == '#') continue;
            s = s.substr(b);
            if (s[0] == '[') {
                const size_t e = s.find(']');
                in_section = e != std::string::npos && strncasecmp(s.c_str() + 1, section, e - 1) == 0 &&
                             std::strlen(section) == e - 1;
                continue;
            }
            const size_t eq = s.find('=');
            if (!in_section || eq == std::string::npos) continue;
            std::string k = s.substr(0, eq);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            if (strcasecmp(k.c_str(), key) != 0) continue;
            std::string v = s.substr(eq + 1);
            const size_t vb = v.find_first_not_of(" \t");
            value = vb == std::string::npos ? "" : v.substr(vb);
            break;
        }
        std::fclose(f);
    }
    if (!size) return 0;
    const size_t n = value.size() < size - 1 ? value.size() : size - 1;
    std::memcpy(out, value.data(), n);
    out[n] = '\0';
    return DWORD(n);
}

// ---- modules, processes, environment, registry ----------------------------------------------------
HMODULE LoadLibraryA(LPCSTR) {
    SetLastError(ERROR_FILE_NOT_FOUND);
    return nullptr;
}
HMODULE LoadLibraryW(LPCWSTR) { return LoadLibraryA(nullptr); }
// The program's own module is its ELF image: its handle is where the image starts (the dispatcher keeps
// host functions as 32-bit offsets from it). DLLs are never found.
extern "C" const char __ehdr_start[];   // the linker's start of the loaded image
HMODULE GetModuleHandleA(LPCSTR name) { return name ? nullptr : reinterpret_cast<HMODULE>(const_cast<char*>(__ehdr_start)); }
HMODULE GetModuleHandleW(LPCWSTR name) { return name ? nullptr : reinterpret_cast<HMODULE>(const_cast<char*>(__ehdr_start)); }
FARPROC GetProcAddress(HMODULE, LPCSTR) {
    SetLastError(127);   // ERROR_PROC_NOT_FOUND
    return nullptr;
}
BOOL FreeLibrary(HMODULE) { return TRUE; }

// The title's executable, as the console mounts the title folder.
DWORD GetModuleFileNameA(HMODULE, LPSTR out, DWORD size) {
    static const char kPath[] = "/app0/eboot.bin";
    if (!size) return 0;
    const DWORD n = DWORD(sizeof kPath - 1) < size - 1 ? DWORD(sizeof kPath - 1) : size - 1;
    std::memcpy(out, kPath, n);
    out[n] = '\0';
    return n;
}

HANDLE OpenThread(DWORD, BOOL, DWORD) {
    SetLastError(ERROR_NOT_SUPPORTED);
    return nullptr;
}
HANDLE OpenProcess(DWORD, BOOL, DWORD) {
    SetLastError(ERROR_NOT_SUPPORTED);
    return nullptr;
}

BOOL GetThreadIdealProcessorEx(HANDLE, PPROCESSOR_NUMBER ideal) {
    if (ideal) *ideal = PROCESSOR_NUMBER{0, 0, 0};
    return FALSE;
}

DWORD GetEnvironmentVariableA(LPCSTR name, LPSTR out, DWORD size) {
    const char* v = std::getenv(name);
    if (!v) {
        SetLastError(203);   // ERROR_ENVVAR_NOT_FOUND
        return 0;
    }
    const size_t n = std::strlen(v);
    if (n + 1 > size) return DWORD(n + 1);
    std::memcpy(out, v, n + 1);
    return DWORD(n);
}

LSTATUS RegGetValueA(HKEY, LPCSTR, LPCSTR, DWORD, LPDWORD, PVOID, LPDWORD) { return ERROR_FILE_NOT_FOUND; }

LANGID GetUserDefaultUILanguage() { return MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US); }

void OutputDebugStringA(LPCSTR text) {
    if (text) std::fputs(text, stderr);
}

BOOL GetModuleHandleExA(DWORD, LPCSTR, HMODULE* module) {
    if (module) *module = GetModuleHandleA(nullptr);
    return TRUE;
}
BOOL GetModuleHandleExW(DWORD, LPCWSTR, HMODULE* module) {
    if (module) *module = GetModuleHandleA(nullptr);
    return TRUE;
}

BOOL CopyFileA(LPCSTR from, LPCSTR to, BOOL fail_if_exists) {
    const std::string src = native(from), dst = native(to);
    if (fail_if_exists && access_ok(dst)) {
        SetLastError(ERROR_ALREADY_EXISTS);
        return FALSE;
    }
    FILE* in = std::fopen(src.c_str(), "rb");
    if (!in) {
        set_error_from_errno(errno);
        return FALSE;
    }
    FILE* out = std::fopen(dst.c_str(), "wb");
    if (!out) {
        set_error_from_errno(errno);
        std::fclose(in);
        return FALSE;
    }
    char buf[1 << 16];
    bool ok = true;
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, in)) > 0;) ok &= std::fwrite(buf, 1, n, out) == n;
    std::fclose(in);
    ok &= std::fclose(out) == 0;
    return ok;
}

DWORD GetModuleFileNameW(HMODULE module, LPWSTR out, DWORD size) {
    char path[MAX_PATH];
    const DWORD n = GetModuleFileNameA(module, path, sizeof path);
    if (!size) return 0;
    DWORD i = 0;
    for (; i < n && i + 1 < size; ++i) out[i] = wchar_t(static_cast<unsigned char>(path[i]));
    out[i] = L'\0';
    return i;
}

// ---- for the C++ library: pathconf -----------------------------------------------------------------
// libc++'s <filesystem> asks pathconf for the longest path; the console exports no pathconf, and an import of it would
// be null at run time. The console's limits are FreeBSD's.
extern "C" long pathconf(const char*, int name) {
    switch (name) {
        case _PC_PATH_MAX: return 1024;
        case _PC_NAME_MAX: return 255;
        case _PC_LINK_MAX: return 32767;
        case _PC_PIPE_BUF: return 512;
        default:
            errno = EINVAL;
            return -1;
    }
}
