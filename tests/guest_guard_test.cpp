// The guest space's guard: an address past the 4 GB guest space, up to another 4 GB on, is reserved and faults,
// so a guest address plus a guest length cannot reach host memory.
// clang++ -std=c++20 -O1 -Isdk/runtime tests/guest_guard_test.cpp sdk/runtime/kernel/memory.cpp -o guard.exe
#include <cstdarg>
#include <cstdio>

#include "core/log.h"
#include "kernel/memory.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

void logx::Write(Level, const char* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    std::vprintf(fmt, a);
    va_end(a);
    std::printf("\n");
}

// a write in a call of its own, so clang's __try sees the fault without -fasync-exceptions
__declspec(noinline) static void Poke(volatile uint8_t* p) { *p = 1; }

static bool Faults(volatile uint8_t* p) {
    __try {
        Poke(p);
        return false;
    } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return true;
    }
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (!mem::Init()) return 1;
    uint8_t* b = mem::Base();
    int failures = 0;
    for (uint64_t at : {0x100000000ull, 0x100001000ull, 0x180000000ull, 0x1FFFFFFFFull}) {
        MEMORY_BASIC_INFORMATION mi{};
        VirtualQuery(b + at, &mi, sizeof(mi));
        bool reserved = mi.State == MEM_RESERVE;
        bool faults = Faults(b + at);
        std::printf("base+%llX: %s, %s\n", at, reserved ? "reserved" : "NOT reserved", faults ? "faults" : "WRITABLE");
        failures += !reserved || !faults;
    }
    // the guest's own physical window still works
    bool physical = !Faults(b + mem::kContiguousBase);
    std::printf("physical window: %s\n", physical ? "writable" : "FAULTS");
    failures += !physical;
    std::printf(failures ? "FAIL\n" : "ok\n");
    return failures;
}
