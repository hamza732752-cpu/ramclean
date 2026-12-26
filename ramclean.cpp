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
};

void FormatBytes(unsigned long long bytes, char* buf, size_t bufLen) {
    const double gb = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    if (gb >= 1.0) {
        std::snprintf(buf, bufLen, "%.2f GB", gb);
    } else {
        std::snprintf(buf, bufLen, "%.1f MB", mb);
    }
}

void PrintUsage(const char* exe) {
    std::printf(
        "usage: %s [options]\n"
        "\n"
        "  --no-working-sets   skip per-process working set trim\n"
        "  --no-standby        skip standby list purge\n"
        "  --no-file-cache     skip system file cache reset\n"
        "  --dry-run           report what would run, change nothing\n"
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
        } else {
            std::fprintf(stderr, "ramclean: unknown option '%s'\n", arg);
            PrintUsage(argv[0]);
            return false;
        }
    }
    return true;
}

void PrintStats(const char* label, const memtrim::MemoryStats& s) {
    if (!s.valid) {
        std::printf("%s: unavailable\n", label);
        return;
    }
    char used[32], total[32], avail[32];
    FormatBytes(s.usedBytes, used, sizeof(used));
    FormatBytes(s.totalBytes, total, sizeof(total));
    FormatBytes(s.availBytes, avail, sizeof(avail));
    std::printf("%s: used %s / %s (%lu%%)  available %s\n",
                label, used, total, s.loadPercent, avail);
}

} // namespace

int main(int argc, char** argv) {
    Options opts;
    if (!ParseOptions(argc, argv, opts)) return 2;

    const auto start = std::chrono::steady_clock::now();
    const bool elevated = memtrim::IsElevated();
    const int privileges = memtrim::EnablePrivileges();

    if (!opts.quiet) {
        std::printf("ramclean — Windows memory trimmer\n");
        std::printf("privileges: %d/3 enabled, %s\n",
                    privileges,
                    elevated ? "elevated" : "NOT elevated (run as administrator for full effect)");
        if (opts.dryRun) std::printf("dry run: nothing will be changed\n");
        std::printf("\n");
    }

    const memtrim::MemoryStats before = memtrim::ReadMemoryStats();
    PrintStats("before", before);
    if (!opts.quiet) std::printf("\n");

    int failures = 0;

    if (opts.workingSets) {
        if (opts.dryRun) {
            if (!opts.quiet) std::printf("[working sets] would trim reachable processes\n");
        } else {
            const memtrim::TrimResult r = memtrim::TrimWorkingSets(false);
            if (!r.ok) ++failures;
            if (!opts.quiet) {
                std::printf("[working sets] trimmed %zu of %zu processes (%zu skipped)\n",
                            r.trimmed, r.enumerated, r.skipped);
            }
        }
    }

    if (opts.standby) {
        if (opts.dryRun) {
            if (!opts.quiet) std::printf("[standby list] would purge\n");
        } else {
            const long status = memtrim::PurgeStandbyList();
            if (status != 0) {
                ++failures;
                std::printf("[standby list] failed (NTSTATUS 0x%08lX)\n",
                            static_cast<unsigned long>(status) & 0xFFFFFFFFUL);
            } else if (!opts.quiet) {
                std::printf("[standby list] purged\n");
            }
        }
    }

    if (opts.fileCache) {
        if (opts.dryRun) {
            if (!opts.quiet) std::printf("[file cache]   would reset\n");
        } else {
            const DWORD err = memtrim::TrimSystemFileCache();
            if (err != 0) {
                ++failures;
                std::printf("[file cache]   failed (error %lu)\n",
                            static_cast<unsigned long>(err));
            } else if (!opts.quiet) {
                std::printf("[file cache]   reset\n");
            }
        }
    }

    const auto end = std::chrono::steady_clock::now();
    const long long elapsedMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();

    const memtrim::MemoryStats after = memtrim::ReadMemoryStats();
    if (!opts.quiet) std::printf("\n");
    PrintStats("after", after);

    if (before.valid && after.valid && before.usedBytes > after.usedBytes) {
        char freed[32];
        FormatBytes(before.usedBytes - after.usedBytes, freed, sizeof(freed));
        std::printf("freed: %s in %lld ms\n", freed, elapsedMs);
    } else {
        std::printf("completed in %lld ms\n", elapsedMs);
    }

    if (failures > 0) {
        std::fflush(stdout);
        std::fprintf(stderr, "ramclean: %d operation(s) failed\n", failures);
        return 1;
    }
    return 0;
}
