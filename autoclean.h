#pragma once
// When should auto-clean fire? Once per high-memory episode, so it can't
// hammer the PC every minute when cleaning doesn't bring usage down.

struct AutoCleanPolicy {
    bool armed = true;
    unsigned long long lastFire = 0;

    bool ShouldFire(unsigned load, unsigned threshold, unsigned long long nowMs) {
        if (load + 5 <= threshold) armed = true;                  // usage recovered
        if (load < threshold) return false;
        if (lastFire != 0 && nowMs - lastFire < 60000) return false;   // 60 s minimum
        if (!armed && nowMs - lastFire < 600000) return false;         // else 10 min
        armed = false;
        lastFire = nowMs;
        return true;
    }
};
