#include "HangWatchdog.h"

#ifndef XA66_TEST

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

#include "EngineProfile.h"

namespace {

constexpr unsigned kRecordCount = 32;
constexpr ULONGLONG kQuietMilliseconds = 5000;
constexpr ULONG kProbeMilliseconds = 400;

struct Record {
    uintptr_t caller;
    int kind;
    int camp;
    int scene;
    unsigned code;
    ULONGLONG tick;
};

Record gRecords[kRecordCount] = {};
volatile LONG gRecordIndex = 0;
volatile LONG64 gLastBeat = 0;
HWND gWindow = nullptr;
HANDLE gStopEvent = nullptr;
HANDLE gThread = nullptr;

ULONGLONG Now() noexcept { return GetTickCount64(); }

// The game directory is the diagnostics root: patch\<profile>\diagnostics,
// the same place that holds runtime.log and presentation-operations.log.
bool BuildDirectory(wchar_t* path, size_t count) noexcept {
    if (!GetModuleFileNameW(nullptr, path, static_cast<DWORD>(count))) return false;
    wchar_t* slash = wcsrchr(path, L'\\');
    if (!slash) return false;
    *slash = 0;
    if (wcscat_s(path, count, L"\\patch")) return false;
    CreateDirectoryW(path, nullptr);
    const EngineProfileId profile = CompiledEngineProfile();
    if (wcscat_s(path, count, profile == EngineProfileId::Ccz64 ? L"\\xiaoan64" :
        profile == EngineProfileId::Ccz65 ? L"\\xiaoan65" : L"\\xiaoan66")) return false;
    CreateDirectoryW(path, nullptr);
    if (wcscat_s(path, count, L"\\diagnostics")) return false;
    CreateDirectoryW(path, nullptr);
    return true;
}

void AppendLine(HANDLE file, const char* text) noexcept {
    DWORD written = 0;
    const size_t length = strlen(text);
    if (length) WriteFile(file, text, static_cast<DWORD>(length), &written, nullptr);
}

// Only the plan lines that explain the byte sites; the file is UTF-16.
void AppendPlanSummary(HANDLE file, const wchar_t* directory) noexcept {
    wchar_t plan[MAX_PATH] = {};
    if (wcscpy_s(plan, directory) || wcscat_s(plan, MAX_PATH, L"\\..\\engine-plan.txt")) return;
    HANDLE source = CreateFileW(plan, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, 0, nullptr);
    if (source == INVALID_HANDLE_VALUE) return;
    wchar_t buffer[4096] = {};
    DWORD read = 0;
    if (ReadFile(source, buffer, sizeof(buffer) - sizeof(wchar_t), &read, nullptr)) {
        buffer[read / sizeof(wchar_t)] = 0;
        AppendLine(file, "[plan]\r\n");
        wchar_t* context = nullptr;
        for (wchar_t* line = wcstok_s(buffer, L"\r\n", &context); line; line = wcstok_s(nullptr, L"\r\n", &context)) {
            if (wcsncmp(line, L"[Site.", 6) && wcsncmp(line, L"Original=", 9) &&
                wcsncmp(line, L"Address=", 8) && wcsncmp(line, L"Capabilities=", 13) &&
                wcsncmp(line, L"Profile=", 8)) continue;
            char text[512] = {};
            const int length = WideCharToMultiByte(CP_ACP, 0, line, -1, text, sizeof(text) - 2, nullptr, nullptr);
            if (length > 1) {
                text[length - 1] = '\r';
                text[length] = '\n';
                text[length + 1] = 0;
                AppendLine(file, text);
            }
        }
    }
    CloseHandle(source);
}

void WriteReport(const wchar_t* directory, ULONGLONG now, ULONGLONG beat, HWND window) noexcept {
    wchar_t path[MAX_PATH] = {};
    if (wcscpy_s(path, _countof(path), directory) ||
        _snwprintf_s(path + wcslen(path), _countof(path) - wcslen(path), _TRUNCATE,
            L"\\hang-%lu-%llu.txt", static_cast<unsigned long>(GetCurrentProcessId()),
            static_cast<unsigned long long>(now))) return;
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    char line[256] = {};
    sprintf_s(line, "pid=%lu quiet_ms=%llu window=%p\r\n",
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long long>(now - beat), static_cast<void*>(window));
    AppendLine(file, line);
    // Oldest record first; the newest wait decision is the last line.
    const LONG start = InterlockedCompareExchange(&gRecordIndex, 0, 0);
    for (LONG age = static_cast<LONG>(kRecordCount); age >= 1; --age) {
        const LONG slot = ((start - age) % static_cast<LONG>(kRecordCount) + static_cast<LONG>(kRecordCount)) %
            static_cast<LONG>(kRecordCount);
        const Record& record = gRecords[slot];
        if (!record.tick) continue;
        sprintf_s(line, "caller=%08X kind=%d camp=%d scene=%d code=%u age_ms=%llu\r\n",
            static_cast<unsigned>(record.caller), record.kind, record.camp, record.scene, record.code,
            static_cast<unsigned long long>(now >= record.tick ? now - record.tick : 0));
        AppendLine(file, line);
    }
    AppendPlanSummary(file, directory);
    CloseHandle(file);
}

// Opt-in: set XA66_HANG_DUMP=1 to also capture a minidump. Writing a dump from
// inside a hung process can itself block, so it stays off by default.
void WriteDump(const wchar_t* directory, ULONGLONG now) noexcept {
    wchar_t flag[8] = {};
    if (!GetEnvironmentVariableW(L"XA66_HANG_DUMP", flag, _countof(flag)) || flag[0] != L'1') return;
    HMODULE module = LoadLibraryW(L"dbghelp.dll");
    if (!module) return;
    using MiniDumpWriteDumpProc = BOOL (WINAPI*)(HANDLE, DWORD, HANDLE, DWORD);
    const auto writeDump = reinterpret_cast<MiniDumpWriteDumpProc>(
        GetProcAddress(module, "MiniDumpWriteDump"));
    if (!writeDump) return;
    // MiniDumpNormal from DbgHelp.h; the header is not part of this build.
    constexpr DWORD kMiniDumpNormal = 0x00000000;
    wchar_t path[MAX_PATH] = {};
    if (wcscpy_s(path, _countof(path), directory) ||
        _snwprintf_s(path + wcslen(path), _countof(path) - wcslen(path), _TRUNCATE,
            L"\\hang-%lu-%llu.dmp", static_cast<unsigned long>(GetCurrentProcessId()),
            static_cast<unsigned long long>(now))) return;
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    writeDump(GetCurrentProcess(), GetCurrentProcessId(), file, kMiniDumpNormal);
    CloseHandle(file);
}

DWORD WINAPI WatchdogProc(LPVOID) noexcept {
    for (;;) {
        if (WaitForSingleObject(gStopEvent, 500) == WAIT_OBJECT_0) return 0;
        const ULONGLONG beat = static_cast<ULONGLONG>(InterlockedCompareExchange64(&gLastBeat, 0, 0));
        if (!beat) continue;
        const ULONGLONG now = Now();
        if (now - beat < kQuietMilliseconds) continue;
        const HWND window = gWindow;
        if (!window || !IsWindow(window)) continue;
        DWORD_PTR ignored = 0;
        if (SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, kProbeMilliseconds, &ignored)) continue;
        wchar_t directory[MAX_PATH] = {};
        if (BuildDirectory(directory, _countof(directory))) {
            WriteReport(directory, now, beat, window);
            WriteDump(directory, now);
        }
        return 0;
    }
}

}  // namespace

void StartHangWatchdog() noexcept {
    if (gStopEvent || gThread) return;
    gRecordIndex = 0;
    ZeroMemory(gRecords, sizeof(gRecords));
    gWindow = nullptr;
    gLastBeat = static_cast<LONG64>(Now());
    gStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!gStopEvent) return;
    gThread = CreateThread(nullptr, 0, WatchdogProc, nullptr, 0, nullptr);
    if (!gThread) {
        CloseHandle(gStopEvent);
        gStopEvent = nullptr;
    }
}

void StopHangWatchdog() noexcept {
    const HANDLE stop = gStopEvent;
    const HANDLE thread = gThread;
    if (!stop) return;
    SetEvent(stop);
    // Bounded wait; never terminate. If the thread is still inside a probe it
    // owns the module state until the process exits.
    if (thread) {
        if (WaitForSingleObject(thread, 2000) == WAIT_OBJECT_0) CloseHandle(thread);
        else return;
    }
    gThread = nullptr;
    gStopEvent = nullptr;
    CloseHandle(stop);
}

void HangWatchdogTick(HWND window) noexcept {
    if (window) {
        const HWND root = GetAncestor(window, GA_ROOT);
        if (root) gWindow = root;
    }
    InterlockedExchange64(&gLastBeat, static_cast<LONG64>(Now()));
}

void HangWatchdogRecord(uintptr_t caller, int kind, int camp, int scene, unsigned code) noexcept {
    const LONG slot = InterlockedIncrement(&gRecordIndex) - 1;
    Record& record = gRecords[slot % static_cast<LONG>(kRecordCount)];
    record.caller = caller;
    record.kind = kind;
    record.camp = camp;
    record.scene = scene;
    record.code = code;
    record.tick = Now();
}

#endif  // !XA66_TEST
