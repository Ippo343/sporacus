#pragma once

// PLAN.md "Repeated crashes": how long ago the last crash restarts were, counted in running time,
// so no clock is needed. The note is kept where a restart without power loss leaves it.

#include <cstdint>

class CrashLog
{
   public:
    static constexpr uint32_t kCrashes = 3;
    static constexpr uint32_t kWindowS = 3600;

    struct Note
    {
        uint32_t magic;
        uint32_t ageS[kCrashes];  // newest first
        uint32_t check;
    };

    // At start. `warm`: the reset kept memory. `crash`: it was a panic or a watchdog.
    void boot(const Note& note, bool warm, bool crash)
    {
        const bool kept = warm && note.magic == kMagic && note.check == checkOf(note);
        for (uint32_t i = 0; i < kCrashes; ++i) mAgeS[i] = kept ? note.ageS[i] : kNone;
        mUptimeS = 0;
        if (!crash) return;
        for (uint32_t i = kCrashes - 1; i > 0; --i) mAgeS[i] = mAgeS[i - 1];
        mAgeS[0] = 0;
    }

    void update(uint32_t uptimeS)
    {
        const uint32_t passed = uptimeS - mUptimeS;
        mUptimeS = uptimeS;
        for (uint32_t& age : mAgeS) age = passed > kNone - age ? kNone : age + passed;
    }

    Note note() const
    {
        Note note{kMagic, {}, 0};
        for (uint32_t i = 0; i < kCrashes; ++i) note.ageS[i] = mAgeS[i];
        note.check = checkOf(note);
        return note;
    }

    // Crashes within the last hour.
    uint32_t recent() const
    {
        uint32_t count = 0;
        for (const uint32_t age : mAgeS) count += age < kWindowS ? 1 : 0;
        return count;
    }
    bool looping() const { return recent() == kCrashes; }

   private:
    static constexpr uint32_t kMagic = 0x43525331;
    static constexpr uint32_t kNone = UINT32_MAX;

    static uint32_t checkOf(const Note& note)
    {
        uint32_t check = ~note.magic;
        for (const uint32_t age : note.ageS) check = check * 2654435761U + age;
        return check;
    }

    uint32_t mAgeS[kCrashes] = {kNone, kNone, kNone};
    uint32_t mUptimeS = 0;
};
