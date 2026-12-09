#include <Windows.h>
#include <tlhelp32.h>
#include <iomanip>
#include <limits>
#include <iostream>
#include <string>
#include <sstream>
#include <vector>
#include <fstream>
#include <cstdio>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include "memory.h"
#include <thread>

std::vector<std::thread> threads;

#ifdef max
#undef max
#endif

// ---------------------------------------------------------------------------
// Startup-race fix
//
// BlackOps3.exe is protected by Arxan: its code is decrypted at startup and
// checksum guards keep verifying it while the game runs. T7Patch turns those
// guards off, but only once t7patchloader.asi has finished its own startup
// thread (wait for the game -> LoadLibrary(t7patch.dll) -> Sleep(2000) ->
// zbr_run_gamemode_lui, which installs the Arxan integrity bypass).
//
// The original plugin wrote its hooks the moment it was loaded, which is
// several seconds before that bypass exists. Whether the game survived
// depended on whether Arxan happened to check (or decrypt) those bytes first,
// so the game booted roughly half the time.
//
// This version waits for T7Patch's bypass before touching any game code.
// ---------------------------------------------------------------------------

static char g_logPath[MAX_PATH] = { 0 };

static void InitLog(HMODULE self)
{
    // Log next to this .asi (plugins\BO3-Mod-Check-Patch.log)
    char path[MAX_PATH] = { 0 };
    if (!GetModuleFileNameA(self, path, MAX_PATH)) return;
    char* dot = strrchr(path, '.');
    if (dot) strcpy_s(dot, MAX_PATH - (dot - path), ".log");
    else return;
    strcpy_s(g_logPath, path);

    FILE* f = nullptr;
    if (fopen_s(&f, g_logPath, "w") == 0 && f) fclose(f); // fresh log each launch
}

static void Log(const char* fmt, ...)
{
    if (!g_logPath[0]) return;
    FILE* f = nullptr;
    if (fopen_s(&f, g_logPath, "a") != 0 || !f) return;

    fprintf(f, "[%8llu ms] ", (unsigned long long)GetTickCount64());
    va_list args;
    va_start(args, fmt);
    vfprintf(f, fmt, args);
    va_end(args);
    fputc('\n', f);
    fclose(f);
}

typedef LONG(NTAPI* NtQueryInformationThread_t)(HANDLE, ULONG, PVOID, ULONG, PULONG);

// Finds the thread that t7patchloader.asi started from its DllMain.
static HANDLE FindThreadStartedInModule(HMODULE mod)
{
    static auto NtQIT = reinterpret_cast<NtQueryInformationThread_t>(
        GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread"));
    if (!NtQIT || !mod) return nullptr;

    const auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(mod);
    const auto nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(reinterpret_cast<const uint8_t*>(mod) + dos->e_lfanew);
    const uintptr_t lo = reinterpret_cast<uintptr_t>(mod);
    const uintptr_t hi = lo + nt->OptionalHeader.SizeOfImage;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return nullptr;

    HANDLE found = nullptr;
    THREADENTRY32 te = { sizeof(te) };
    const DWORD pid = GetCurrentProcessId();
    const DWORD self = GetCurrentThreadId();

    for (BOOL ok = Thread32First(snap, &te); ok && !found; ok = Thread32Next(snap, &te))
    {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;

        HANDLE h = OpenThread(THREAD_QUERY_INFORMATION | SYNCHRONIZE, FALSE, te.th32ThreadID);
        if (!h) continue;

        uintptr_t start = 0;
        // 9 = ThreadQuerySetWin32StartAddress
        if (NtQIT(h, 9, &start, sizeof(start), nullptr) == 0 && start >= lo && start < hi)
        {
            found = h;
            Log("Found t7patchloader startup thread (id %lu)", te.th32ThreadID);
        }
        else
        {
            CloseHandle(h);
        }
    }

    CloseHandle(snap);
    return found;
}

// Returns once T7Patch's Arxan integrity bypass is in place (or we give up).
static void WaitForT7PatchBypass()
{
    const ULONGLONG start = GetTickCount64();
    const ULONGLONG giveUpAt = start + 180000;    // never block forever
    const ULONGLONG fallbackDelay = 5000;         // used if we can't see the loader thread
    ULONGLONG t7patchSeenAt = 0;
    bool loaderThreadHandled = false;

    while (GetTickCount64() < giveUpAt)
    {
        HMODULE loader = GetModuleHandleA("t7patchloader.asi");
        HMODULE t7patch = GetModuleHandleA("t7patch.dll");

        if (loader && !loaderThreadHandled)
        {
            if (HANDLE h = FindThreadStartedInModule(loader))
            {
                // That thread returns right after T7Patch installs its Arxan bypass.
                const DWORD remaining = (DWORD)(giveUpAt - GetTickCount64());
                const DWORD r = WaitForSingleObject(h, remaining);
                CloseHandle(h);
                loaderThreadHandled = true;

                if (r == WAIT_OBJECT_0)
                {
                    Log("t7patchloader finished after %llu ms - T7Patch bypass should be active",
                        (unsigned long long)(GetTickCount64() - start));
                    Sleep(500); // small settle time
                    return;
                }
                Log("Timed out waiting for t7patchloader thread");
                return;
            }
        }

        if (t7patch)
        {
            if (!t7patchSeenAt)
            {
                t7patchSeenAt = GetTickCount64();
                Log("t7patch.dll loaded after %llu ms", (unsigned long long)(t7patchSeenAt - start));
            }

            // Couldn't identify the loader thread (different loader, renamed file, ...):
            // T7Patch's loader waits 2 s before installing the bypass, so give it a margin.
            if (GetTickCount64() - t7patchSeenAt >= fallbackDelay)
            {
                Log("Using fixed %llu ms delay after t7patch.dll load", (unsigned long long)fallbackDelay);
                return;
            }
        }

        Sleep(50);
    }

    Log("Gave up waiting for T7Patch after 180 s - patching anyway");
}

// The 20 call sites are 5-byte "call rel32" instructions (E8 xx xx xx xx).
// Reading E8 at every one of them tells us Arxan has decrypted the code and
// that the offsets still match this game build.
static bool CallSitesLookValid(const std::vector<uintptr_t>& addrs)
{
    for (uintptr_t a : addrs)
    {
        if (*reinterpret_cast<volatile uint8_t*>(a) != 0xE8) return false;
    }
    return true;
}

// ---------------------------------------------------------------------------


// The rank parts of the game are asking if a mod is loaded
// So we run the og func (some mods need it) and return false anyway
bool isModLoadedRedirect()
{
	return false;
}


DWORD WINAPI attach(_In_ LPVOID lpParameter)
{
    InitLog(static_cast<HMODULE>(lpParameter));
    Log("BO3-Mod-Check-Patch (startup-race fix) loaded - waiting for T7Patch");

    WaitForT7PatchBypass();

	bmem::init(nullptr);

    // September 2026 Update Offsets
    uintptr_t isModLoadedFunc1 = 0x1420C9420_offset;

    // These offsets are calls to a func which returns if a mod is loaded or not
    // We replace it with our own func to tell it theres no mods
    const std::vector<uintptr_t> isModLoadedAddrs =
    {
        { 0x1420EAD04_offset },
        { 0x1420EAD24_offset },
        { 0x1420EAC64_offset },
        { 0x1420EAC34_offset },
        { 0x1420EA6D7_offset },
        { 0x1413E6A74_offset },
        { 0x1415E7EDB_offset },
        { 0x1415E87DB_offset },
        { 0x1415EBAE9_offset },
        { 0x1415F1F29_offset },
        { 0x1415F1FD9_offset },
        { 0x1415F20A0_offset },
        { 0x1415F7F60_offset },
        { 0x141A80D1D_offset },
        { 0x141A9AD29_offset },
        { 0x141E93C6B_offset },
        { 0x141E9C1EE_offset },
        { 0x141EA4FA9_offset },
        { 0x141EBF00D_offset },
        { 0x1420EA69D_offset },
    };

    // Don't write into code that isn't what we expect (still encrypted, or a
    // different game build). Give it a little time, then refuse rather than crash.
    bool valid = false;
    for (int i = 0; i < 100 && !(valid = CallSitesLookValid(isModLoadedAddrs)); ++i) Sleep(100);
    if (!valid)
    {
        for (uintptr_t a : isModLoadedAddrs)
        {
            Log("  0x%llX = %02X", (unsigned long long)bmem::derelocate(a), *reinterpret_cast<volatile uint8_t*>(a));
        }
        Log("Call sites don't match this BlackOps3.exe - NOT patching (rank-up disabled this launch)");
        return 0;
    }

    bmem::createJump(isModLoadedFunc1, (uintptr_t)isModLoadedRedirect);

	for (uintptr_t address : isModLoadedAddrs)
	{
		bmem::createCall(address, (uintptr_t)isModLoadedRedirect);
	}

    Log("Patched mod check function + %u call sites", (unsigned)isModLoadedAddrs.size());
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH)
    {
        CreateThread(NULL, NULL, attach, hinstDLL, NULL, NULL);
    }
    else if (fdwReason == DLL_PROCESS_DETACH)
    {

    }

    return true;
}
