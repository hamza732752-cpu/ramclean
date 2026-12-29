#pragma once
// When should auto-clean fire? Once per high-memory episode, so it can't
// hammer the PC every minute when cleaning doesn't bring usage down.

#include <cstdint>

class AutoCleanPolicy {
public:
    // Minimum gap between any two auto-clean fires.
    static constexpr unsigned long long kMinFireIntervalMs = 60ULL * 1000ULL;
    // Gap before firing again while usage never dropped back below threshold.
    static constexpr unsigned long long kRearmIntervalMs = 600ULL * 1000ULL;
    // Usage must fall this far below the threshold to count as recovered.
    static constexpr unsigned kRearmMargin = 5;

    // Fresh arm. markFiredAt: start the minimum-interval clock at now (used when
    // the user changes a setting, so a toggle/threshold click at high load can't
    // trigger an immediate clean before the minimum interval elapses).
    void Reset(unsigned long long nowMs = 0, bool markFiredAt = false) {
        armed_ = true;
        hasFired_ = markFiredAt;
        lastFireMs_ = markFiredAt ? nowMs : 0;
    }

    bool ShouldFire(unsigned load, unsigned threshold, unsigned long long nowMs) {
        if (load + kRearmMargin <= threshold) armed_ = true; // usage recovered
        if (load < threshold) return false;
        if (hasFired_ && nowMs - lastFireMs_ < kMinFireIntervalMs) return false;
        if (!armed_ && hasFired_ && nowMs - lastFireMs_ < kRearmIntervalMs) return false;
        armed_ = false;
        hasFired_ = true;
        lastFireMs_ = nowMs;
        return true;
    }

private:
    bool armed_ = true;
    bool hasFired_ = false;
    unsigned long long lastFireMs_ = 0; // GetTickCount64() ms
};
