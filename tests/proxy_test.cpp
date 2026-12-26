// Loads the built mod DLL like a game would and calls a function through it: proves the export forwarders reach the
// real system DLL. Usage: ds2coop-proxytest <path to the built proxy dll> <an export name> [seconds to stay running]
// (the wait lets the mod run, as in a game, when a ds2coop.ini sits next to the dll)
#include <windows.h>

#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv) {
    if (argc != 3 && argc != 4) {
        std::printf("usage: ds2coop-proxytest <dll> <export> [seconds]\n");
        return 2;
    }
    HMODULE m = LoadLibraryA(argv[1]);
    if (!m) {
        std::printf("FAIL: LoadLibrary(%s) error %lu\n", argv[1], GetLastError());
        return 1;
    }
    FARPROC f = GetProcAddress(m, argv[2]);
    if (!f) {
        std::printf("FAIL: %s not exported (error %lu)\n", argv[2], GetLastError());
        return 1;
    }
    HMODULE owner = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCSTR>(f), &owner);
    char path[MAX_PATH] = {};
    GetModuleFileNameA(owner, path, MAX_PATH);
    if (owner == m) {
        std::printf("FAIL: %s resolved inside the proxy itself, not forwarded\n", argv[2]);
        return 1;
    }
    std::printf("ok: %s forwards to %s\n", argv[2], path);

    // version.dll: call it for real
    if (lstrcmpiA(argv[2], "GetFileVersionInfoSizeW") == 0) {
        using Fn = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
        DWORD handle = 0;
        const DWORD size = reinterpret_cast<Fn>(f)(L"kernel32.dll", &handle);
        std::printf("GetFileVersionInfoSizeW(kernel32.dll) = %lu\n", size);
        if (size == 0) return 1;
    }
    if (argc == 4) Sleep(static_cast<DWORD>(atoi(argv[3])) * 1000);
    return 0;
}
