// aleks2: the glibc-shaped corners a published mod expects to find.
//
// Native mods ship lib/linux-aarch64/mod.so, built against glibc, and we run on
// newlib. Almost all of it matches by name, but a handful of names are glibc's
// alone (checked against dusklight.symbols.json).
//
// Nothing in the game calls any of it, so --gc-sections would drop the lot;
// they stay because ModAbiExports.cmake names them from mod_required_symbols.txt.
// (pipe is defined in hen/platform/hen_pipe.c; dlopen/dlsym/dlerror in hen/platform/hen_posix.c.)
#ifdef __SWITCH__
#include <switch.h>

#include <cctype>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <pthread.h>

namespace {

// glibc's ctype tables are indexed from -128, so the arrays carry the negative
// half in front and the pointer handed out points at element 128.
constexpr int kCtypeLow = 128;
constexpr int kCtypeSize = 384;

// From glibc's <ctype.h>: _ISbit(n) is (1 << n) << 8 below 8, (1 << n) >> 8 above.
enum : unsigned short {
    kUpper = 0x0100,
    kLower = 0x0200,
    kAlpha = 0x0400,
    kDigit = 0x0800,
    kXdigit = 0x1000,
    kSpace = 0x2000,
    kPrint = 0x4000,
    kGraph = 0x8000,
    kBlank = 0x0001,
    kCntrl = 0x0002,
    kPunct = 0x0004,
    kAlnum = 0x0008,
};

struct CtypeTables {
    unsigned short classes[kCtypeSize];
    int lower[kCtypeSize];
    int upper[kCtypeSize];

    CtypeTables() {
        for (int i = 0; i < kCtypeSize; i++) {
            const int c = i - kCtypeLow;
            classes[i] = 0;
            lower[i] = c;
            upper[i] = c;
            if (c < 0 || c > 255) {
                continue;
            }
            unsigned short bits = 0;
            if (std::isupper(c)) bits |= kUpper;
            if (std::islower(c)) bits |= kLower;
            if (std::isalpha(c)) bits |= kAlpha;
            if (std::isdigit(c)) bits |= kDigit;
            if (std::isxdigit(c)) bits |= kXdigit;
            if (std::isspace(c)) bits |= kSpace;
            if (std::isprint(c)) bits |= kPrint;
            if (std::isgraph(c)) bits |= kGraph;
            if (c == ' ' || c == '\t') bits |= kBlank;
            if (std::iscntrl(c)) bits |= kCntrl;
            if (std::ispunct(c)) bits |= kPunct;
            if (std::isalnum(c)) bits |= kAlnum;
            classes[i] = bits;
            lower[i] = std::tolower(c);
            upper[i] = std::toupper(c);
        }
    }
};

const CtypeTables& ctype_tables() {
    static const CtypeTables tables;
    return tables;
}

}  // namespace

extern "C" {

const unsigned short** __ctype_b_loc() {
    static thread_local const unsigned short* pointer = ctype_tables().classes + kCtypeLow;
    return &pointer;
}

const int** __ctype_tolower_loc() {
    static thread_local const int* pointer = ctype_tables().lower + kCtypeLow;
    return &pointer;
}

const int** __ctype_toupper_loc() {
    static thread_local const int* pointer = ctype_tables().upper + kCtypeLow;
    return &pointer;
}

long __isoc23_strtol(const char* text, char** end, int base) {
    return std::strtol(text, end, base);
}

long long __isoc23_strtoll(const char* text, char** end, int base) {
    return std::strtoll(text, end, base);
}

unsigned long __isoc23_strtoul(const char* text, char** end, int base) {
    return std::strtoul(text, end, base);
}

unsigned long long __isoc23_strtoull(const char* text, char** end, int base) {
    return std::strtoull(text, end, base);
}

int __isoc23_sscanf(const char* text, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const int result = vsscanf(text, format, args);
    va_end(args);
    return result;
}

int __isoc99_sscanf(const char* text, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const int result = vsscanf(text, format, args);
    va_end(args);
    return result;
}

int __printf_chk(int, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const int result = std::vprintf(format, args);
    va_end(args);
    return result;
}

int __fprintf_chk(FILE* stream, int, const char* format, ...) {
    va_list args;
    va_start(args, format);
    const int result = std::vfprintf(stream, format, args);
    va_end(args);
    return result;
}

int __vfprintf_chk(FILE* stream, int, const char* format, va_list args) {
    return std::vfprintf(stream, format, args);
}

char __libc_single_threaded = 0;

unsigned long __getauxval(unsigned long) {
    return 0;
}

ssize_t getrandom(void* buffer, size_t length, unsigned int) {
    if (buffer == nullptr) {
        errno = EFAULT;
        return -1;
    }
    randomGet(buffer, length);
    return static_cast<ssize_t>(length);
}

int prctl(int, ...) {
    errno = ENOSYS;
    return -1;
}

struct ifaddrs;

int getifaddrs(struct ifaddrs** list) {
    if (list != nullptr) {
        *list = nullptr;
    }
    errno = ENOSYS;
    return -1;
}

void freeifaddrs(struct ifaddrs*) {}

unsigned long long ZSTD_trace_compress_begin(void*) { return 0; }
void ZSTD_trace_compress_end(unsigned long long, const void*) {}
unsigned long long ZSTD_trace_decompress_begin(void*) { return 0; }
void ZSTD_trace_decompress_end(unsigned long long, const void*) {}

}  // extern "C"

extern "C" {
FILE* dusk_glibc_stdout __asm__("stdout") = nullptr;
FILE* dusk_glibc_stderr __asm__("stderr") = nullptr;
}

namespace {
struct StdioAliases {
    StdioAliases() {
        dusk_glibc_stdout = stdout;
        dusk_glibc_stderr = stderr;
    }
};
const StdioAliases s_stdioAliases;
}  // namespace
#endif
