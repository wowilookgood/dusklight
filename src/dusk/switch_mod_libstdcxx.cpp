// aleks2: the few libstdc++ pieces a mod expects and devkitA64's does not ship.
// Kept free of the game's precompiled header: standard-library territory.
#ifdef __SWITCH__
#include <chrono>
#include <condition_variable>
#include <cwchar>
#include <istream>
#include <locale>
#include <mutex>

std::basic_istream<char>* dusk_istream_seekg(std::basic_istream<char>* self,
                                             std::fpos<mbstate_t> position)
    __asm__("_ZNSi5seekgESt4fposI11__mbstate_tE");

std::basic_istream<char>* dusk_istream_seekg(std::basic_istream<char>* self,
                                             std::fpos<mbstate_t> position) {
    return &self->seekg(position);
}

std::locale::id dusk_codecvt_char16_id __asm__("_ZNSt7codecvtIDsc11__mbstate_tE2idE");

// A condvar, not a poll: hen_app.c can end a thread that waits on one at exit.
namespace {
std::mutex s_futexMutex;
std::condition_variable s_futexChanged;

template <typename Clock>
bool futex_wait(unsigned* addr, unsigned value, bool hasTimeout, std::chrono::seconds seconds,
                std::chrono::nanoseconds nanoseconds) {
    const typename Clock::time_point deadline{
        std::chrono::duration_cast<typename Clock::duration>(seconds + nanoseconds)};
    std::unique_lock<std::mutex> lock(s_futexMutex);
    while (__atomic_load_n(addr, __ATOMIC_ACQUIRE) == value) {
        if (hasTimeout && Clock::now() >= deadline) {
            return false;
        }
        // Bounded: the value can change without a notify, and the deadline must be re-read.
        s_futexChanged.wait_for(lock, std::chrono::milliseconds{2});
    }
    return true;
}
}  // namespace

namespace std {

__thread void* __once_callable;
__thread void (*__once_call)();

// Non-static members, as in <bits/atomic_futex.h>: `this` takes x0. Only notify_all is static.
struct __atomic_futex_unsigned_base {
    bool _M_futex_wait_until(unsigned* addr, unsigned value, bool hasTimeout,
                             chrono::seconds seconds, chrono::nanoseconds nanoseconds);
    bool _M_futex_wait_until_steady(unsigned* addr, unsigned value, bool hasTimeout,
                                    chrono::seconds seconds, chrono::nanoseconds nanoseconds);
    static void _M_futex_notify_all(unsigned* addr);
};

bool __atomic_futex_unsigned_base::_M_futex_wait_until(
    unsigned* addr, unsigned value, bool hasTimeout,
    chrono::seconds seconds, chrono::nanoseconds nanoseconds) {
    return futex_wait<chrono::system_clock>(addr, value, hasTimeout, seconds, nanoseconds);
}

bool __atomic_futex_unsigned_base::_M_futex_wait_until_steady(
    unsigned* addr, unsigned value, bool hasTimeout,
    chrono::seconds seconds, chrono::nanoseconds nanoseconds) {
    return futex_wait<chrono::steady_clock>(addr, value, hasTimeout, seconds, nanoseconds);
}

void __atomic_futex_unsigned_base::_M_futex_notify_all(unsigned*) {
    { lock_guard<mutex> lock(s_futexMutex); }
    s_futexChanged.notify_all();
}

void ios_base_library_init() {}

}  // namespace std
#endif
