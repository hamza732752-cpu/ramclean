// ramclean.cpp — Windows memory trimmer (CLI).
// Trims every reachable process working set, purges the standby list, and resets
// the system file cache. Win10/11 x64. Elevated prompt for full effect.

#include "memtrim.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

struct Options {
    bool workingSets = true;
    bool standby = true;
    bool fileCache = true;
    bool dryRun = false;
    bool quiet = false;
    bool json = false;
};

void PrintUsage(const char* exe) {
    std::printf(
        "usage: %s [options]\n"
        "\n"
        "  --no-working-sets   skip per-process working set trim\n"
        "  --no-standby        skip standby list purge\n"
        "  --no-file-cache     skip system file cache reset\n"
        "  --dry-run           report what would run, change nothing\n"
        "  --json              print one machine-readable JSON object\n"
        "  --quiet             print only the summary\n"
        "  --help              show this text\n"
        "\n"
        "Run from an elevated prompt; without admin the trims are partial.\n",
        exe);
}

bool ParseOptions(int argc, char** argv, Options& opts) {
    for (int i = 1; i < argc; ++i) {
        const char* arg = argv[i];
        if (std::strcmp(arg, "--help") == 0 || std::strcmp(arg, "-h") == 0) {
            PrintUsage(argv[0]);
            std::exit(0);
        } else if (std::strcmp(arg, "--no-working-sets") == 0) {
            opts.workingSets = false;
        } else if (std::strcmp(arg, "--no-standby") == 0) {
            opts.standby = false;
        } else if (std::strcmp(arg, "--no-file-cache") == 0) {
            opts.fileCache = false;
        } else if (std::strcmp(arg, "--dry-run") == 0) {
            opts.dryRun = true;
        } else if (std::strcmp(arg, "--quiet") == 0 || std::strcmp(arg, "-q") == 0) {
            opts.quiet = true;
        } else if (std::strcmp(arg, "--json") == 0) {
            opts.json = true;
        } else {
            std::fprintf(stderr, "ramclean: unknown option '%s'\n", arg);
            PrintUsage(argv[0]);
            return false;
        }
    }
    if (opts.json) opts.quiet = true; // JSON replaces the human-readable stream
    return true;
}

void PrintStats(const char* label, const memtrim::MemoryStats& s) {
    if (!s.valid) {
        std::printf("%s: unavailable\n", label);
        return;
    }
    char used[32], total[32], avail[32];
    memtrim::FormatBytesAscii(s.usedBytes, used, sizeof(used));
    memtrim::FormatBytesAscii(s.totalBytes, total, sizeof(total));
    memtrim::FormatBytesAscii(s.availBytes, avail, sizeof(avail));
    std::printf("%s: used %s / %s (%lu%%)  available %s\n",
                label, used, total, s.loadPercent, avail);
}

using Clock = std::chrono::steady_clock;

long long ElapsedMs(Clock::time_point since) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - since).count();
}

void PrintJson(const Options& opts, bool elevated, const memtrim::MemoryStats& before,
               const memtrim::MemoryStats& after, const memtrim::TrimResult& ws,
               bool wsRan, bool standbyRan, long standbyStatus, bool cacheRan,
               DWORD cacheErr, long long wsMs, long long standbyMs, long long cacheMs,
               long long elapsedMs) {
    const bool beforeValid = before.valid;
    const bool afterValid = after.valid;
    const unsigned long long freed =
        (beforeValid && afterValid && before.usedBytes > after.usedBytes)
            ? before.usedBytes - after.usedBytes
            : 0;

    std::printf("{");
    std::printf("\"elevated\":%s,", elevated ? "true" : "false");
    std::printf("\"dryRun\":%s,", opts.dryRun ? "true" : "false");
    std::printf("\"before\":{\"valid\":%s,\"totalBytes\":%llu,\"availBytes\":%llu,"
                "\"usedBytes\":%llu,\"loadPercent\":%lu},",
                beforeValid ? "true" : "false", before.totalBytes, before.availBytes,
                before.usedBytes, before.loadPercent);
    std::printf("\"after\":{\"valid\":%s,\"totalBytes\":%llu,\"availBytes\":%llu,"
                "\"usedBytes\":%llu,\"loadPercent\":%lu},",
                afterValid ? "true" : "false", after.totalBytes, after.availBytes,
                after.usedBytes, after.loadPercent);
    std::printf("\"freedBytes\":%llu,", freed);
    std::printf("\"workingSets\":{\"ran\":%s,\"ok\":%s,\"enumerated\":%zu,\"trimmed\":%zu,"
                "\"skipped\":%zu,\"denied\":%zu,\"failed\":%zu,\"ms\":%lld},",
                wsRan ? "true" : "false", ws.ok ? "true" : "false", ws.enumerated,
                ws.trimmed, ws.skipped, ws.denied, ws.failed, wsMs);
    std::printf("\"standby\":{\"ran\":%s,\"ok\":%s,\"ntstatus\":%ld,\"ms\":%lld},",
                standbyRan ? "true" : "false", (standbyRan && standbyStatus == 0) ? "true" : "false",
                standbyStatus, standbyMs);
    std::printf("\"fileCache\":{\"ran\":%s,\"ok\":%s,\"error\":%lu,\"ms\":%lld},",
                cacheRan ? "true" : "false", (cacheRan && cacheErr == 0) ? "true" : "false",
                static_cast<unsigned long>(cacheErr), cacheMs);
    std::printf("\"elapsedMs\":%lld", elapsedMs);
    std::printf("}\n");
}

} // namespace

int main(int argc, char** argv) {
    Options opts;
    if (!ParseOptions(argc, argv, opts)) return 2;

    const bool elevated = memtrim::IsElevated();
    const int privileges = memtrim::EnablePrivileges();

    if (!opts.quiet) {
        std::printf("ramclean — Windows memory trimmer\n");
        std::printf("account: %s | process privileges enabled: %d/3\n",
                    elevated ? "administrator (full effect)" : "standard user (partial effect)",
                    privileges);
        if (opts.dryRun) std::printf("dry run: nothing will be changed\n");
        std::printf("\n");
    }

    const auto start = Clock::now();
    const memtrim::MemoryStats before = memtrim::ReadMemoryStats();
    if (!opts.quiet) PrintStats("before", before);

    // One trim pass at a time across CLI and GUI; a dry run changes nothing so it
    // doesn't need the gate.
    memtrim::TrimGate gate;
    if (!opts.dryRun && !gate.Acquire(0)) {
        if (opts.json) {
            std::printf("{\"error\":\"busy\",\"message\":\"another trim is already running\"}\n");
        } else {
            std::fprintf(stderr, "ramclean: another trim is already running\n");
        }
        return 1;
    }

    int failures = 0;

    memtrim::TrimResult ws;
    bool wsRan = false;
    long long wsMs = 0;

    bool standbyRan = false;
    long standbyStatus = 0;
    long long standbyMs = 0;

    bool cacheRan = false;
    DWORD cacheErr = 0;
    long long cacheMs = 0;

    if (opts.workingSets) {
        if (opts.dryRun) {
            if (!opts.quiet) std::printf("[working sets] would trim reachable processes\n");
        } else {
            const auto t0 = Clock::now();
            ws = memtrim::TrimWorkingSets(false);
            wsMs = ElapsedMs(t0);
            wsRan = true;
            if (!ws.ok) ++failures;
            if (!opts.quiet) {
                std::printf("[working sets] trimmed %zu of %zu processes "
                            "(%zu skipped: %zu denied, %zu failed) in %lld ms\n",
                            ws.trimmed, ws.enumerated, ws.skipped, ws.denied, ws.failed, wsMs);
            }
        }
    }

    if (opts.standby) {
        if (opts.dryRun) {
            if (!opts.quiet) std::printf("[standby list] would purge\n");
        } else {
            const auto t0 = Clock::now();
            standbyStatus = memtrim::PurgeStandbyList();
            standbyMs = ElapsedMs(t0);
            standbyRan = true;
            if (standbyStatus != 0) {
                ++failures;
                if (!opts.quiet) {
                    std::printf("[standby list] failed (NTSTATUS 0x%08lX)\n",
                                static_cast<unsigned long>(standbyStatus) & 0xFFFFFFFFUL);
                }
            } else if (!opts.quiet) {
                std::printf("[standby list] purged in %lld ms\n", standbyMs);
            }
        }
    }

    if (opts.fileCache) {
        if (opts.dryRun) {
            if (!opts.quiet) std::printf("[file cache]   would reset\n");
        } else {
            const auto t0 = Clock::now();
            cacheErr = memtrim::TrimSystemFileCache();
            cacheMs = ElapsedMs(t0);
            cacheRan = true;
            if (cacheErr != 0) {
                ++failures;
                if (!opts.quiet) {
                    std::printf("[file cache]   failed (error %lu%s)\n",
                                static_cast<unsigned long>(cacheErr),
                                (cacheErr == ERROR_PRIVILEGE_NOT_HELD ||
                                 cacheErr == ERROR_ACCESS_DENIED)
                                    ? " — needs an elevated prompt"
                                    : "");
                }
            } else if (!opts.quiet) {
                std::printf("[file cache]   reset in %lld ms\n", cacheMs);
            }
        }
    }

    const long long elapsedMs = ElapsedMs(start);
    const memtrim::MemoryStats after = memtrim::ReadMemoryStats();

    if (opts.json) {
        PrintJson(opts, elevated, before, after, ws, wsRan, standbyRan, standbyStatus,
                  cacheRan, cacheErr, wsMs, standbyMs, cacheMs, elapsedMs);
    } else {
        std::printf("\n");
        PrintStats("after", after);
        if (before.valid && after.valid && before.usedBytes > after.usedBytes) {
            char freed[32];
            memtrim::FormatBytesAscii(before.usedBytes - after.usedBytes, freed, sizeof(freed));
            std::printf("freed: %s in %lld ms\n", freed, elapsedMs);
        } else {
            std::printf("completed in %lld ms\n", elapsedMs);
        }
    }

    gate.Release();

    if (failures > 0) {
        std::fflush(stdout);
        std::fprintf(stderr, "ramclean: %d operation(s) failed\n", failures);
        return 1;
    }
    return 0;
}
