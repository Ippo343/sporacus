#pragma once

// The time of day: unknown until NTP or a phone says it, never guessed. NTP counts for more: once
// it has spoken, a phone is ignored until the next restart. A newer time of the same or a better
// source replaces the old one, forwards or back. Only records and texts use it, never control.

#include <cstdint>

#include "history.h"

enum class ClockSource : uint8_t
{
    Unknown,
    Phone,
    Ntp,
};

class WallClock
{
   public:
    static constexpr uint32_t kMaxUnix = 4102444800;  // 2100
    // How long after the last note a restart may be, for the running clock to count.
    static constexpr uint32_t kMaxRestartS = 60;

    // Kept where a restart without power loss leaves it, written every second.
    struct Note
    {
        uint32_t magic;
        uint32_t unixS;
        uint32_t source;
        uint32_t check;
    };

    // False if the time cannot be real, or a better source has spoken.
    bool set(ClockSource from, uint32_t unixS, uint32_t uptimeS)
    {
        if (from < mSource || from == ClockSource::Unknown) return false;
        if (unixS < History::kMinUnix || unixS >= kMaxUnix || unixS <= uptimeS) return false;
        mOffset = unixS - uptimeS;
        mSource = from;
        return true;
    }

    ClockSource source() const { return mSource; }
    // 0 while unknown.
    uint32_t unixAt(uint32_t uptimeS) const
    {
        return mSource == ClockSource::Unknown ? 0 : mOffset + uptimeS;
    }

    // systemUnix: what the chip's clock says, which restore() will compare with.
    Note note(uint32_t systemUnix) const
    {
        Note note{kMagic, systemUnix, static_cast<uint32_t>(mSource), 0};
        note.check = checkOf(note);
        return note;
    }

    // After a restart: whether the chip's clock ran on. warm: the reset kept power. It must have
    // the note intact and read no earlier than the note, and not much later.
    bool restore(const Note& note, bool warm, uint32_t systemUnix, uint32_t uptimeS)
    {
        if (!warm || note.magic != kMagic || note.check != checkOf(note)) return false;
        if (note.source != static_cast<uint32_t>(ClockSource::Phone) &&
            note.source != static_cast<uint32_t>(ClockSource::Ntp))
            return false;
        if (systemUnix < note.unixS || systemUnix - note.unixS > kMaxRestartS) return false;
        return set(static_cast<ClockSource>(note.source), systemUnix, uptimeS);
    }

   private:
    static constexpr uint32_t kMagic = 0x434C4B31;

    static uint32_t checkOf(const Note& note)
    {
        return ~(note.magic ^ (note.unixS * 2654435761U) ^ (note.source << 24));
    }

    ClockSource mSource = ClockSource::Unknown;
    uint32_t mOffset = 0;  // unix time at boot
};
