// Minimal ASI loader (dsound.dll) for Call of Duty: Black Ops III.
//
// A drop-in replacement for Ultimate ASI Loader's dsound.dll in the T7Patch + Rank Up
// Plugin install. It loads the same .asi files from the same places (game folder,
// scripts\, plugins\), but does nothing to BlackOps3.exe while it starts up.
//
// Ultimate ASI Loader rewrites the exe's import table (and suspends/edits threads) so
// it can load ASIs later. It does that while Arxan is still unpacking the game, and
// Arxan sometimes kills the process for it - after the September 2026 update roughly
// 1 in 3 launches died before boot. This loader only starts one thread while the game
// starts, and that thread loads the ASIs.
//
// All DirectSound exports are passed straight through to Windows' own dsound.dll.

#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstring>

// ---------------------------------------------------------------------------
// DirectSound pass-through
// ---------------------------------------------------------------------------

static const char* const kExportNames[] = {
#include "names.inc"
};
constexpr size_t kExportCount = sizeof(kExportNames) / sizeof(kExportNames[0]);

extern "C" { void* g_real[kExportCount]; }

static HRESULT WINAPI MissingExport() { return E_NOTIMPL; }

static void LoadRealDsound()
{
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (n == 0 || n > MAX_PATH - 12) path[0] = 0;
    wcscat_s(path, L"\\dsound.dll");

    HMODULE real = LoadLibraryW(path);
    for (size_t i = 0; i < kExportCount; ++i)
    {
        void* p = real ? reinterpret_cast<void*>(GetProcAddress(real, kExportNames[i])) : nullptr;
        g_real[i] = p ? p : reinterpret_cast<void*>(&MissingExport);
    }
}

// ---------------------------------------------------------------------------
// Log (asi-loader.log next to this dll; file names only, no paths)
// ---------------------------------------------------------------------------

static char g_dir[MAX_PATH] = { 0 };     // game folder, with trailing backslash
static char g_logPath[MAX_PATH] = { 0 };
static ULONGLONG g_t0 = 0;

static void Log(const char* fmt, ...)
{
    if (!g_logPath[0]) return;
    FILE* f = nullptr;
    if (fopen_s(&f, g_logPath, "a") != 0 || !f) return;
    fprintf(f, "[+%6llu ms] ", (unsigned long long)(GetTickCount64() - g_t0));
    va_list a;
    va_start(a, fmt);
    vfprintf(f, fmt, a);
    va_end(a);
    fputc('\n', f);
    fclose(f);
}

static void Init(HMODULE self)
{
    g_t0 = GetTickCount64();
    if (!GetModuleFileNameA(self, g_dir, MAX_PATH)) { g_dir[0] = 0; return; }
    char* slash = strrchr(g_dir, '\\');
    if (!slash) { g_dir[0] = 0; return; }
    slash[1] = 0;

    sprintf_s(g_logPath, "%sasi-loader.log", g_dir);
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
        fprintf(f, "\n===== Launch %04u-%02u-%02u %02u:%02u:%02u =====\n",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        fclose(f);
    }
}

// ---------------------------------------------------------------------------
// ASI loading
// ---------------------------------------------------------------------------

static void LoadAsiFolder(const char* sub)   // sub = "" or "scripts\\" or "plugins\\"
{
    char pattern[MAX_PATH];
    sprintf_s(pattern, "%s%s*.asi", g_dir, sub);

    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do
    {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;

        char path[MAX_PATH];
        sprintf_s(path, "%s%s%s", g_dir, sub, fd.cFileName);
        if (GetModuleHandleA(path)) continue;   // already loaded

        if (LoadLibraryA(path))
            Log("Loaded %s%s", sub, fd.cFileName);
        else
            Log("FAILED to load %s%s (error %lu)", sub, fd.cFileName, GetLastError());
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static DWORD WINAPI Worker(LPVOID)
{
    // Same folders as Ultimate ASI Loader; game folder first so t7patchloader.asi
    // is running before plugins load.
    LoadAsiFolder("");
    LoadAsiFolder("scripts\\");
    LoadAsiFolder("plugins\\");
    Log("Done loading ASIs");
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        Init(hinst);
        LoadRealDsound();
        Log("dsound ASI loader loaded");
        HANDLE h = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
        if (h) CloseHandle(h);
    }
    return TRUE;
}
