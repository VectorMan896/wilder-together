#include "mod/crashlog.hpp"

#include <windows.h>
// clang-format off
#include <dbghelp.h>
// clang-format on

#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>

#include "mod/log.hpp"

namespace ds2coop::crashlog {

namespace {

wchar_t g_dir[MAX_PATH] = {};
HMODULE g_self = nullptr;
std::atomic<int> g_logged{0};
std::atomic<bool> g_dumped{false};
std::atomic<bool> g_hang_dumped{false};
std::atomic<std::uint64_t> g_frame_ms{0}, g_present_ms{0};
std::atomic<DWORD> g_frame_thread{0}, g_present_thread{0};

void Where(std::uintptr_t addr, char* out, std::size_t size) {
    HMODULE m = nullptr;
    wchar_t path[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(addr), &m) &&
        GetModuleFileNameW(m, path, MAX_PATH)) {
        const wchar_t* name = wcsrchr(path, L'\\');
        std::snprintf(out, size, "%ls+0x%llX", name ? name + 1 : path,
                      static_cast<unsigned long long>(addr - reinterpret_cast<std::uintptr_t>(m)));
    } else {
        std::snprintf(out, size, "%p", reinterpret_cast<void*>(addr));
    }
}

bool InModule(std::uintptr_t addr) {
    HMODULE m = nullptr;
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              reinterpret_cast<LPCWSTR>(addr), &m) &&
           m;
}

// The return addresses on a stack: the words that point into a loaded .exe / .dll (a rough backtrace).
void LogStack(std::uintptr_t rsp, const char* tag) {
    const auto* sp = reinterpret_cast<const std::uintptr_t*>(rsp);
    int found = 0;
    for (int i = 0; i < 256 && found < 16; ++i) {
        std::uintptr_t v = 0;
        SIZE_T got = 0;
        if (!ReadProcessMemory(GetCurrentProcess(), sp + i, &v, sizeof(v), &got) || got != sizeof(v)) break;
        if (v < 0x10000 || !InModule(v)) continue;
        char w[128];
        Where(v, w, sizeof(w));
        if (!std::strstr(w, ".exe+") && !std::strstr(w, ".dll+")) continue;
        LOG("%s stack +0x%X: %s", tag, i * 8, w);
        ++found;
    }
}

bool Fatal(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_STACK_OVERFLOW:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        case 0xC0000374:  // heap corruption
        case 0xC0000409:  // stack buffer overrun
            return true;
        default:
            return false;
    }
}

void WriteDump(EXCEPTION_POINTERS* ep, const wchar_t* kind = L"crash") {
    if (!g_dir[0]) return;
    wchar_t path[MAX_PATH];
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::swprintf(path, MAX_PATH, L"%ls\\ds2coop-%ls-%04u-%02u-%02u-%02u-%02u-%02u.dmp", g_dir, kind, t.wYear, t.wMonth,
                  t.wDay, t.wHour, t.wMinute, t.wSecond);
    const HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        LOG("[crash] could not create %ls (error %lu)", path, GetLastError());
        return;
    }
    MINIDUMP_EXCEPTION_INFORMATION mei{GetCurrentThreadId(), ep, FALSE};
    const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithThreadInfo |
                                                 MiniDumpWithUnloadedModules | MiniDumpScanMemory);
    const BOOL ok = MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f, type, ep ? &mei : nullptr,
                                      nullptr, nullptr);
    CloseHandle(f);
    LOG("[crash] %s %ls", ok ? "dump written:" : "dump FAILED:", path);
}

void Report(EXCEPTION_POINTERS* ep, const char* what);

LONG CALLBACK Handler(EXCEPTION_POINTERS* ep) {
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    if (!Fatal(er->ExceptionCode)) return EXCEPTION_CONTINUE_SEARCH;
    const auto ip = reinterpret_cast<std::uintptr_t>(er->ExceptionAddress);
    HMODULE m = nullptr;
    // Our own guarded reads (ReadMemory, __try blocks in the mod) fault on purpose: not crashes.
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(ip), &m) &&
        m == g_self)
        return EXCEPTION_CONTINUE_SEARCH;
    if (g_logged.fetch_add(1) < 20) Report(ep, "the game may still catch it");
    return EXCEPTION_CONTINUE_SEARCH;
}

void Report(EXCEPTION_POINTERS* ep, const char* what) {
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    const auto ip = reinterpret_cast<std::uintptr_t>(er->ExceptionAddress);
    char at[128];
    Where(ip, at, sizeof(at));
    const CONTEXT* c = ep->ContextRecord;
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        LOG("[crash] exception %08lX (access violation %s %p) at %s on thread %lu (%s)",
            er->ExceptionCode, er->ExceptionInformation[0] == 1 ? "writing" : er->ExceptionInformation[0] == 8 ? "executing" : "reading",
            reinterpret_cast<void*>(er->ExceptionInformation[1]), at, GetCurrentThreadId(), what);
    else
        LOG("[crash] exception %08lX at %s on thread %lu (%s)", er->ExceptionCode, at, GetCurrentThreadId(), what);
    LOG("[crash]   rax %llX rbx %llX rcx %llX rdx %llX rsi %llX rdi %llX rbp %llX rsp %llX", c->Rax, c->Rbx, c->Rcx,
        c->Rdx, c->Rsi, c->Rdi, c->Rbp, c->Rsp);
    LOG("[crash]   r8 %llX r9 %llX r10 %llX r11 %llX r12 %llX r13 %llX r14 %llX r15 %llX", c->R8, c->R9, c->R10,
        c->R11, c->R12, c->R13, c->R14, c->R15);
    LogStack(c->Rsp, "[crash]  ");
    log::Flush();
    if (!g_dumped.exchange(true)) WriteDump(ep);
}

// A fault nobody caught, the mod's own too: the game's filter ends the process, and what faults while it shuts down
// (NVIDIA's frame generation, 2026-12-27) looked like the cause.
LPTOP_LEVEL_EXCEPTION_FILTER g_game_filter = nullptr;
LONG WINAPI Unhandled(EXCEPTION_POINTERS* ep) {
    static std::atomic<bool> s_once{false};
    if (!s_once.exchange(true)) Report(ep, "NOBODY caught it: this ends the game");
    return g_game_filter ? g_game_filter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

// A thread that stopped: where it is. While it is suspended only lock-free work is done (its context, then a raw copy
// of its stack words); it is resumed before anything is logged or resolved: a thread suspended inside the logger, the
// heap or the loader lock would otherwise block this one forever and turn a stall into a freeze (issue #1).
void LogThread(DWORD id, const char* what) {
    if (!id) return;
    const HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, id);
    if (!h) {
        LOG("[hang]   %s (thread %lu): could not open it (error %lu)", what, id, GetLastError());
        return;
    }
    CONTEXT c{};
    std::uintptr_t words[256];
    std::size_t got_words = 0;
    bool have = false;
    if (SuspendThread(h) != static_cast<DWORD>(-1)) {
        c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        have = GetThreadContext(h, &c) != 0;
        if (have) {
            SIZE_T got = 0;  // ReadProcessMemory takes no user-mode lock the game thread could hold
            ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(c.Rsp), words, sizeof(words), &got);
            got_words = got / sizeof(std::uintptr_t);  // a partial copy (near the stack's top) still counts
        }
        ResumeThread(h);
    }
    CloseHandle(h);
    if (!have) {
        LOG("[hang]   %s (thread %lu): its context could not be read", what, id);
        return;
    }
    char at[128];
    Where(c.Rip, at, sizeof(at));
    LOG("[hang]   %s (thread %lu) is at %s; rcx %llX rdx %llX r8 %llX", what, id, at, c.Rcx, c.Rdx, c.R8);
    int found = 0;
    for (std::size_t i = 0; i < got_words && found < 16; ++i) {
        const std::uintptr_t v = words[i];
        if (v < 0x10000 || !InModule(v)) continue;
        char w[128];
        Where(v, w, sizeof(w));
        if (!std::strstr(w, ".exe+") && !std::strstr(w, ".dll+")) continue;
        LOG("[hang]   stack +0x%zX: %s", i * 8, w);
        ++found;
    }
}

DWORD WINAPI WatchThread(void*) {
    constexpr std::uint64_t kStill = 10000;
    bool frozen = false;
    for (;;) {
        Sleep(1000);
        const std::uint64_t now = GetTickCount64(), frame = g_frame_ms.load(), present = g_present_ms.load();
        if (!frame) continue;  // no frame yet (start-up)
        const bool still = now - frame > kStill && (!present || now - present > kStill);
        if (!still) {
            if (frozen) LOG("[hang] the game runs again (frames and Present are back)");
            frozen = false;
            continue;
        }
        if (frozen) continue;
        frozen = true;
        LOG("[hang] the game has drawn nothing and run no frame for %llu s (last frame %llu s ago, last Present %s): "
            "where its threads are",
            static_cast<unsigned long long>(kStill / 1000), static_cast<unsigned long long>((now - frame) / 1000),
            present ? "over 10 s ago" : "never seen");
        LogThread(g_frame_thread.load(), "the game thread (the mod's frame tick)");
        if (g_present_thread.load() != g_frame_thread.load()) LogThread(g_present_thread.load(), "the thread that presents");
        log::Flush();
        if (!g_hang_dumped.exchange(true)) WriteDump(nullptr, L"hang");
        log::Flush();
    }
}

}  // namespace

void Install(const std::wstring& dir) {
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&Install), &g_self);
    CreateDirectoryW(dir.c_str(), nullptr);
    wcsncpy_s(g_dir, dir.c_str(), _TRUNCATE);
    AddVectoredExceptionHandler(0, Handler);  // last in line: after the game's own vectored handlers
    if (const HANDLE t = CreateThread(nullptr, 0, WatchThread, nullptr, 0, nullptr)) CloseHandle(t);
    LOG("[crash] crash logger on: a fault outside the mod is logged here, with one dump per run in %ls; a freeze of "
        "10 s too (ds2coop-hang-*.dmp)", g_dir);
}

void NoteFrame() {
    // Here, not at the start: the game sets its own filter while it starts.
    static const bool s_filter = [] {
        g_game_filter = SetUnhandledExceptionFilter(Unhandled);
        LOG("[crash] faults nobody catches are logged too, the mod's own as well");
        return true;
    }();
    static_cast<void>(s_filter);
    g_frame_ms.store(GetTickCount64(), std::memory_order_relaxed);
    g_frame_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
}

void NotePresent() {
    g_present_ms.store(GetTickCount64(), std::memory_order_relaxed);
    g_present_thread.store(GetCurrentThreadId(), std::memory_order_relaxed);
}

}  // namespace ds2coop::crashlog
