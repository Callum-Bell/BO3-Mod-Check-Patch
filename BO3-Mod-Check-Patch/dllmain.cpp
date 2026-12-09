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
#include <cctype>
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
static ULONGLONG g_t0 = 0;

static void Log(const char* fmt, ...)
{
    if (!g_logPath[0]) return;
    FILE* f = nullptr;
    if (fopen_s(&f, g_logPath, "a") != 0 || !f) return;

    fprintf(f, "[+%6llu ms] ", (unsigned long long)(GetTickCount64() - g_t0));
    va_list args;
    va_start(args, fmt);
    vfprintf(f, fmt, args);
    va_end(args);
    fputc('\n', f);
    fclose(f);
}

static void InitLog(HMODULE self)
{
    g_t0 = GetTickCount64();

    // Log next to this .asi (plugins\BO3-Mod-Check-Patch.log), kept across launches
    char path[MAX_PATH] = { 0 };
    if (!GetModuleFileNameA(self, path, MAX_PATH)) return;
    char* dot = strrchr(path, '.');
    if (dot) strcpy_s(dot, MAX_PATH - (dot - path), ".log");
    else return;
    strcpy_s(g_logPath, path);

    // Start over once it gets big
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExA(g_logPath, GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 256 * 1024)
    {
        FILE* f = nullptr;
        if (fopen_s(&f, g_logPath, "w") == 0 && f) fclose(f);
    }

    SYSTEMTIME st;
    GetLocalTime(&st);
    FILE* f = nullptr;
    if (fopen_s(&f, g_logPath, "a") == 0 && f)
    {
        fprintf(f, "\n===== Launch %04u-%02u-%02u %02u:%02u:%02u (pid %lu) =====\n",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, GetCurrentProcessId());
        fclose(f);
    }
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

    // t7patchloader waits for this game variable to become non-zero before loading t7patch.dll
    const auto gameBase = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    const auto loaderTrigger = reinterpret_cast<volatile uint64_t*>(gameBase + 0x1686E948);
    bool triggerSeen = false;

    while (GetTickCount64() < giveUpAt)
    {
        HMODULE loader = GetModuleHandleA("t7patchloader.asi");
        HMODULE t7patch = GetModuleHandleA("t7patch.dll");

        if (!triggerSeen && *loaderTrigger)
        {
            triggerSeen = true;
            Log("Game variable t7patchloader waits on is now set (0x%llX)", (unsigned long long)*loaderTrigger);
        }

        if (loader && !loaderThreadHandled)
        {
            if (HANDLE h = FindThreadStartedInModule(loader))
            {
                // That thread returns right after T7Patch installs its Arxan bypass.
                DWORD r = WAIT_TIMEOUT;
                bool t7Logged = false;
                while (GetTickCount64() < giveUpAt && (r = WaitForSingleObject(h, 50)) == WAIT_TIMEOUT)
                {
                    if (!triggerSeen && *loaderTrigger)
                    {
                        triggerSeen = true;
                        Log("Game variable t7patchloader waits on is now set (0x%llX)", (unsigned long long)*loaderTrigger);
                    }
                    if (!t7Logged && GetModuleHandleA("t7patch.dll"))
                    {
                        t7Logged = true;
                        Log("t7patch.dll loaded - T7Patch installs its Arxan bypass ~2 s from now");
                    }
                }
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


// ---------------------------------------------------------------------------
// Compatibility list
//
// Some mods (e.g. EXTINCTION, which has its own ranks/prestige and keeps its loadouts
// in the mod's offline stats) need the game to know a mod is loaded. With the rank-up
// patch the session runs as online/ranked instead, and their map freezes on the loading
// screen. While a mod from the list is loaded, the hooks below give the game's real
// answer, so the mod runs exactly as it would without the plugin. Every other mod
// still gets rank-up.
//
// List: plugins\BO3-Mod-Check-Patch.ini (workshop IDs or mod folder names).
// ---------------------------------------------------------------------------

static const char* const kBuiltInIncompatible[] = {
    "3838619905",   // EXTINCTION BlackOpsIII MOD (own rank/prestige system)
};

static std::vector<std::string> g_incompatible;   // lower-case IDs + folder names
static const volatile char* g_activeMod = nullptr; // game's "loaded mod" name, if verified
static volatile LONG g_compatCacheHash = 0;
static volatile LONG g_compatCacheResult = 0;

static std::string ToLower(std::string v)
{
    for (char& c : v) c = (char)tolower((unsigned char)c);
    return v;
}

static std::string Trim(const std::string& v)
{
    size_t a = v.find_first_not_of(" \t\r\n\"");
    if (a == std::string::npos) return "";
    size_t b = v.find_last_not_of(" \t\r\n\"");
    return v.substr(a, b - a + 1);
}

// <library>\steamapps\workshop\content\311210\<id>\workshop.json -> "FolderName"
static std::string FolderNameForWorkshopId(const std::string& id)
{
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(GetModuleHandleA(nullptr), path, MAX_PATH);   // ...\steamapps\common\<game>\BlackOps3.exe
    std::string p = path;
    size_t at = ToLower(p).rfind("\\steamapps\\common\\");
    if (at == std::string::npos) return "";
    p = p.substr(0, at) + "\\steamapps\\workshop\\content\\311210\\" + id + "\\workshop.json";

    FILE* f = nullptr;
    if (fopen_s(&f, p.c_str(), "rb") != 0 || !f) return "";
    std::string json;
    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0 && json.size() < 64 * 1024) json.append(buf, n);
    fclose(f);

    size_t k = json.find("\"FolderName\"");
    if (k == std::string::npos) return "";
    size_t colon = json.find(':', k);
    if (colon == std::string::npos) return "";
    size_t q1 = json.find('"', colon + 1);
    size_t q2 = q1 == std::string::npos ? q1 : json.find('"', q1 + 1);
    if (q2 == std::string::npos) return "";
    return json.substr(q1 + 1, q2 - q1 - 1);
}

static void AddIncompatible(const std::string& entry)
{
    std::string e = ToLower(Trim(entry));
    if (e.empty()) return;
    g_incompatible.push_back(e);
    if (e.find_first_not_of("0123456789") == std::string::npos)
    {
        std::string folder = ToLower(FolderNameForWorkshopId(e));
        if (!folder.empty())
        {
            g_incompatible.push_back(folder);
            Log("Compatibility list: %s (folder \"%s\")", e.c_str(), folder.c_str());
            return;
        }
        Log("Compatibility list: %s (not installed, or no workshop.json)", e.c_str());
        return;
    }
    Log("Compatibility list: \"%s\"", e.c_str());
}

static void LoadCompatList(HMODULE self)
{
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(self, path, MAX_PATH);
    char* dot = strrchr(path, '.');
    if (dot) strcpy_s(dot, MAX_PATH - (dot - path), ".ini");

    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f)
    {
        Log("No BO3-Mod-Check-Patch.ini - using the built-in compatibility list");
        for (const char* e : kBuiltInIncompatible) AddIncompatible(e);
        return;
    }
    char line[512];
    while (fgets(line, sizeof(line), f))
    {
        std::string l = line;
        size_t c = l.find_first_of(";#");
        if (c != std::string::npos) l = l.substr(0, c);
        l = Trim(l);
        if (l.empty() || l[0] == '[') continue;
        AddIncompatible(l);
    }
    fclose(f);
}

// The game keeps the loaded mod's name in a global string; both of its "is a mod
// loaded?" functions just test it for non-empty. Its address is taken from an
// unhooked instruction (cmp byte ptr [rip+x], 0 in the mod fastfile loader) so a
// different game build can't make us read the wrong memory.
static void FindActiveModString()
{
    const uint8_t* ins = reinterpret_cast<const uint8_t*>(0x1420C927D_offset);
    const uintptr_t expected = 0x15670DDA4_offset;
    if (ins[0] == 0x80 && ins[1] == 0x3D && ins[6] == 0x00)
    {
        int32_t rel;
        memcpy(&rel, ins + 2, 4);
        if (reinterpret_cast<uintptr_t>(ins) + 7 + rel == expected)
        {
            g_activeMod = reinterpret_cast<const volatile char*>(expected);
            return;
        }
    }
    Log("Couldn't verify the game's loaded-mod variable - compatibility list disabled");
}

static void CopyActiveMod(char* out, size_t outSize)
{
    out[0] = 0;
    if (!g_activeMod) return;
    size_t i = 0;
    for (; i + 1 < outSize; ++i)
    {
        char c = g_activeMod[i];
        if (!c) break;
        out[i] = c;
    }
    out[i] = 0;
}

static LONG HashName(const char* v)
{
    uint32_t h = 2166136261u;
    for (; *v; ++v) h = (h ^ (uint8_t)tolower((unsigned char)*v)) * 16777619u;
    return (LONG)(h | 1);
}

// True while a mod from the compatibility list is loaded. Called from the hooks, so no I/O.
static bool CompatModActive()
{
    if (!g_activeMod || !g_activeMod[0]) return false;
    char name[128];
    CopyActiveMod(name, sizeof(name));
    const LONG h = HashName(name);
    if (h == g_compatCacheHash) return g_compatCacheResult != 0;

    const std::string n = ToLower(name);
    bool hit = false;
    for (const auto& e : g_incompatible)
    {
        // match "extinction", "mods/extinction", "...\3838619905", etc.
        if (n == e || (n.size() > e.size() && n.compare(n.size() - e.size(), e.size(), e) == 0 &&
            (n[n.size() - e.size() - 1] == '/' || n[n.size() - e.size() - 1] == '\\')))
        {
            hit = true;
            break;
        }
    }
    InterlockedExchange(&g_compatCacheResult, hit ? 1 : 0);
    InterlockedExchange(&g_compatCacheHash, h);
    return hit;
}

// Logs when the loaded mod changes, so it's easy to see what name to put in the .ini
static void WatchActiveMod()
{
    std::string last = "\x01";
    for (;;)
    {
        char name[128];
        CopyActiveMod(name, sizeof(name));
        if (last != name)
        {
            last = name;
            if (!name[0]) Log("No mod loaded - rank-up active");
            else Log("Mod loaded: \"%s\" - %s", name,
                CompatModActive() ? "on the compatibility list, rank-up OFF for this mod" : "rank-up active");
        }
        Sleep(1000);
    }
}

// ---------------------------------------------------------------------------

using IsModLoaded_t = bool (*)();
static IsModLoaded_t g_origModCheck1 = nullptr;   // trampoline for 0x1420C9420
static IsModLoaded_t g_modCheck2 = nullptr;       // 0x1420C88A0 (what the 20 call sites call)

// The rank parts of the game are asking if a mod is loaded - tell them no,
// unless the loaded mod needs the real answer (compatibility list)
static bool isModLoadedRedirect()
{
    if (CompatModActive() && g_origModCheck1) return g_origModCheck1();
    return false;
}

static bool isModLoadedCallSiteRedirect()
{
    if (CompatModActive() && g_modCheck2) return g_modCheck2();
    return false;
}


DWORD WINAPI attach(_In_ LPVOID lpParameter)
{
    Log("Plugin thread running - waiting for T7Patch (t7patchloader.asi %s, t7patch.dll %s)",
        GetModuleHandleA("t7patchloader.asi") ? "loaded" : "not loaded yet",
        GetModuleHandleA("t7patch.dll") ? "loaded" : "not loaded yet");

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

    LoadCompatList(static_cast<HMODULE>(lpParameter));
    FindActiveModString();
    g_modCheck2 = reinterpret_cast<IsModLoaded_t>(0x1420C88A0_offset);

    if (MH_CreateHook(reinterpret_cast<LPVOID>(isModLoadedFunc1), reinterpret_cast<LPVOID>(&isModLoadedRedirect),
        reinterpret_cast<LPVOID*>(&g_origModCheck1)) == MH_OK)
        MH_EnableHook(reinterpret_cast<LPVOID>(isModLoadedFunc1));

	for (uintptr_t address : isModLoadedAddrs)
	{
		bmem::createCall(address, (uintptr_t)isModLoadedCallSiteRedirect);
	}

    Log("Patched mod check function + %u call sites", (unsigned)isModLoadedAddrs.size());

    if (g_activeMod) WatchActiveMod();   // runs for the rest of the session
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    if (fdwReason == DLL_PROCESS_ATTACH)
    {
        InitLog(hinstDLL);
        Log("BO3-Mod-Check-Patch (startup-race fix) loaded");
        CreateThread(NULL, NULL, attach, hinstDLL, NULL, NULL);
    }
    else if (fdwReason == DLL_PROCESS_DETACH)
    {
        // Not reached if the process is killed with TerminateProcess
        Log("Process exiting normally");

    }

    return true;
}
