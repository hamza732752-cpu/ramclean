#pragma once
// memtrim.h — shared Windows memory trimming core (Win32, header-only).

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <psapi.h>
#include <winternl.h>
#include <tlhelp32.h>
#include <wchar.h>

#include <vector>

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

// Not exported by any public header; ntdll.dll always exports it.
extern "C" NTSTATUS NTAPI NtSetSystemInformation(
    int SystemInformationClass,
    PVOID SystemInformation,
    ULONG SystemInformationLength);

namespace memtrim {

// SYSTEM_INFORMATION_CLASS::SystemMemoryListInformation on Win10/11.
inline constexpr int kSystemMemoryListInformation = 80;
// SYSTEM_MEMORY_LIST_COMMAND::MemoryPurgeStandbyList.
inline constexpr int kMemoryPurgeStandbyList = 4;
inline constexpr size_t kMaxProcessEntries = 65536;

struct MemoryStats {
    unsigned long long totalBytes = 0;
    unsigned long long availBytes = 0;
    unsigned long long usedBytes = 0;
    unsigned long loadPercent = 0;
    bool valid = false;
};

struct TrimResult {
    size_t enumerated = 0;
    size_t trimmed = 0;
    size_t skipped = 0;
    bool ok = true;
};

inline MemoryStats ReadMemoryStats() {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    MemoryStats out;
    if (!GlobalMemoryStatusEx(&ms)) return out;
    out.totalBytes = ms.ullTotalPhys;
    out.availBytes = ms.ullAvailPhys;
    out.usedBytes = ms.ullTotalPhys - ms.ullAvailPhys;
    out.loadPercent = ms.dwMemoryLoad;
    out.valid = true;
    return out;
}

inline bool EnablePrivilege(HANDLE token, const char* name) {
    LUID luid{};
    if (!LookupPrivilegeValueA(nullptr, name, &luid)) return false;
    TOKEN_PRIVILEGES tp{};
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    SetLastError(ERROR_SUCCESS);
    if (!AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr)) return false;
    // AdjustTokenPrivileges reports success even when the privilege is not held.
    return GetLastError() == ERROR_SUCCESS;
}

inline bool IsElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elevation{};
    DWORD cb = sizeof(elevation);
    const BOOL ok = GetTokenInformation(token, TokenElevation, &elevation, cb, &cb);
    CloseHandle(token);
    return ok && elevation.TokenIsElevated != 0;
}

// Returns how many of the three privileges ended up enabled.
inline int EnablePrivileges() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) {
        return 0;
    }
    int enabled = 0;
    if (EnablePrivilege(token, SE_DEBUG_NAME)) ++enabled;
    if (EnablePrivilege(token, SE_PROF_SINGLE_PROCESS_NAME)) ++enabled;
    if (EnablePrivilege(token, SE_INCREASE_QUOTA_NAME)) ++enabled;
    CloseHandle(token);
    return enabled;
}

inline bool TrimPid(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_INFORMATION, FALSE, pid);
    if (!h) {
        h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    }
    if (!h) return false;
    const bool ok = K32EmptyWorkingSet(h) != FALSE;
    CloseHandle(h);
    return ok;
}

inline TrimResult TrimWorkingSets(bool dryRun) {
    TrimResult result;
    std::vector<DWORD> pids(1024);
    for (;;) {
        DWORD needed = 0;
        if (!EnumProcesses(pids.data(),
                           static_cast<DWORD>(pids.size() * sizeof(DWORD)),
                           &needed)) {
            result.ok = false;
            return result;
        }
        const size_t count = needed / sizeof(DWORD);
        if (count < pids.size() || pids.size() >= kMaxProcessEntries) {
            pids.resize(count);
            break;
        }
        pids.resize(pids.size() * 2);
    }

    // Leave ourselves and the app in front alone: trimming it causes stutter.
    DWORD frontPid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &frontPid);
    const DWORD selfPid = GetCurrentProcessId();

    for (const DWORD pid : pids) {
        if (pid == 0 || pid == 4) continue; // Idle and System
        if (pid == selfPid || pid == frontPid) continue;
        ++result.enumerated;
        if (dryRun) continue;
        if (TrimPid(pid)) {
            ++result.trimmed;
        } else {
            ++result.skipped;
        }
    }
    return result;
}

inline bool EqualsIgnoreCase(const wchar_t* a, const wchar_t* b) {
    return _wcsicmp(a, b) == 0;
}

inline std::vector<DWORD> FindProcessIdsByName(const wchar_t* const* names,
                                               size_t nameCount) {
    std::vector<DWORD> out;
    const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            for (size_t i = 0; i < nameCount; ++i) {
                if (EqualsIgnoreCase(pe.szExeFile, names[i])) {
                    out.push_back(pe.th32ProcessID);
                    break;
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return out;
}

inline TrimResult TrimProcessesByName(const wchar_t* const* names, size_t nameCount) {
    TrimResult result;
    const std::vector<DWORD> pids = FindProcessIdsByName(names, nameCount);
    for (const DWORD pid : pids) {
        if (pid == 0 || pid == 4) continue;
        ++result.enumerated;
        if (TrimPid(pid)) {
            ++result.trimmed;
        } else {
            ++result.skipped;
        }
    }
    return result;
}

// Returns 0 on success, otherwise the (negative) NTSTATUS value.
inline long PurgeStandbyList() {
    int command = kMemoryPurgeStandbyList;
    const NTSTATUS status = NtSetSystemInformation(
        kSystemMemoryListInformation, &command, sizeof(command));
    return NT_SUCCESS(status) ? 0 : static_cast<long>(status);
}

// Returns 0 on success, otherwise the GetLastError() value.
inline DWORD TrimSystemFileCache() {
    SetLastError(ERROR_SUCCESS);
    if (!SetSystemFileCacheSize(static_cast<SIZE_T>(-1),
                                static_cast<SIZE_T>(-1), 0)) {
        return GetLastError();
    }
    return 0;
}

} // namespace memtrim
