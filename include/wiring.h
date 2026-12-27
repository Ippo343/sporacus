#pragma once

// PLAN.md "Wiring": which sensor, on which pins, and the relay signal; how that is saved, and the
// relay pins driven by it. Pure.

#include <cstdint>
#include <cstring>

#include "dht11-decoder.h"
#include "saved-record.h"

struct SensorType
{
    uint8_t id;  // saved: never reused
    const char* name;
    TrustedRange trusted;
};
constexpr SensorType kSensorTypes[] = {{1, "dht11", Dht11Decoder::kTrustedRange}};

constexpr uint8_t kNoPin = 0xFF;
constexpr uint8_t kNoLevel = 0xFF;

// Broken out on the Waveshare ESP32-S3-Zero, less strapping (0, 3, 45, 46), USB (19, 20), flash and
// PSRAM (26 to 37), the status LED (21) and UART0, which prints at boot (43, 44). From
// waveshare.com/wiki/ESP32-S3-Zero and Espressif's ESP32-S3 datasheet.
constexpr uint8_t kAllowedPins[] = {1,  2,  4,  5,  6,  7,  8,  9,  10, 11, 12,
                                    13, 14, 15, 16, 17, 18, 38, 39, 40, 41, 42};

// As constructed: what is suggested. The relay signal has no suggestion.
struct Wiring
{
    uint8_t sensor = kSensorTypes[0].id;
    uint8_t sensorPin = 4;
    uint8_t fansPin = 5;
    uint8_t misterPin = 6;
    uint8_t onLevel = kNoLevel;  // what switches a relay on: 0 or 1
};

inline const SensorType* findSensor(uint8_t id)
{
    for (const SensorType& type : kSensorTypes)
        if (type.id == id) return &type;
    return nullptr;
}

inline const SensorType* findSensor(const char* name)
{
    for (const SensorType& type : kSensorTypes)
        if (name != nullptr && std::strcmp(type.name, name) == 0) return &type;
    return nullptr;
}

inline bool pinAllowed(uint8_t pin)
{
    for (const uint8_t allowed : kAllowedPins)
        if (pin == allowed) return true;
    return false;
}

// Why it is refused, or nullptr.
inline const char* invalid(const Wiring& w)
{
    if (findSensor(w.sensor) == nullptr) return "unknown sensor";
    if (!pinAllowed(w.sensorPin)) return "the sensor's pin is not one that may be used";
    if (!pinAllowed(w.fansPin)) return "the fans' pin is not one that may be used";
    if (!pinAllowed(w.misterPin)) return "the mister's pin is not one that may be used";
    if (w.sensorPin == w.fansPin || w.sensorPin == w.misterPin || w.fansPin == w.misterPin)
        return "each pin can be used only once";
    if (w.onLevel > 1) return "say whether the relays switch on with a high or a low signal";
    return nullptr;
}

constexpr uint8_t relayLevel(bool on, uint8_t onLevel) { return on ? onLevel : onLevel ^ 1; }

// The two relay pins: nothing is configured or written before begin(). Gpio has latch(pin, level),
// for a pin that has no mode yet, output(pin) and write(pin, level).
template <class Gpio>
class RelayPins
{
   public:
    void begin(const Wiring& wiring)
    {
        mWiring = wiring;
        // The level first, so that neither relay sees a glitch.
        for (const uint8_t pin : {wiring.fansPin, wiring.misterPin})
        {
            Gpio::latch(pin, relayLevel(false, wiring.onLevel));
            Gpio::output(pin);
        }
        mBegun = true;
    }
    void write(bool fans, bool mister)
    {
        if (!mBegun) return;
        Gpio::write(mWiring.fansPin, relayLevel(fans, mWiring.onLevel));
        Gpio::write(mWiring.misterPin, relayLevel(mister, mWiring.onLevel));
    }

   private:
    Wiring mWiring;
    bool mBegun = false;
};

// The saved wiring, a record of its own. Damaged counts as not set, never as the suggestions.
class WiringStore
{
   public:
    enum class State : uint8_t
    {
        Unset,
        Set,
        Damaged,
    };

    explicit WiringStore(Store& store) : mStore(store) {}

    // Once, at the start: the pins in use do not change while running.
    State load()
    {
        mState = read(mRecord, mWiring);
        return mState;
    }
    State state() const { return mState; }
    const Wiring& wiring() const { return mWiring; }  // if Set

    enum class Saved : uint8_t
    {
        Yes,
        No,     // the next start finds what it would have found before
        Maybe,  // failed, but the next start may still find the new one
    };

    // For the next start. `wiring` is valid.
    Saved save(const Wiring& wiring)
    {
        Wiring before;
        const State was = reread(before);
        if (write(wiring, kBytes) && holds(State::Set, wiring)) return Saved::Yes;
        if (holds(was, before)) return Saved::No;
        // Put back what was there.
        write(before, was == State::Set ? kBytes : was == State::Unset ? 0 : 1);
        return holds(was, before) ? Saved::No : Saved::Maybe;
    }

   private:
    static constexpr uint32_t kBytes = 5;  // only append
    static constexpr char kKeyA[] = "wira";
    static constexpr char kKeyB[] = "wirb";

    // Nothing of it: not set. One byte: damaged.
    bool write(const Wiring& wiring, uint32_t size)
    {
        const uint8_t data[kBytes] = {wiring.sensor, wiring.sensorPin, wiring.fansPin,
                                      wiring.misterPin, wiring.onLevel};
        return mRecord.save(mStore, data, size);
    }

    State reread(Wiring& wiring)
    {
        SavedRecord record{kKeyA, kKeyB};
        return read(record, wiring);
    }

    bool holds(State state, const Wiring& wiring)
    {
        Wiring saved;
        if (reread(saved) != state) return false;
        return state != State::Set || std::memcmp(&saved, &wiring, sizeof(saved)) == 0;
    }

    State read(SavedRecord& record, Wiring& wiring)
    {
        uint8_t data[SavedRecord::kMaxPayload];
        uint32_t size = 0;
        bool redundant = false;
        const SavedRecord::Load load = record.load(mStore, data, size, redundant);
        if (load == SavedRecord::Load::Empty || (load == SavedRecord::Load::Ok && size == 0))
            return State::Unset;
        if (load != SavedRecord::Load::Ok || size < kBytes) return State::Damaged;
        const Wiring saved{data[0], data[1], data[2], data[3], data[4]};
        if (invalid(saved) != nullptr) return State::Damaged;
        wiring = saved;
        return State::Set;
    }

    Store& mStore;
    SavedRecord mRecord{kKeyA, kKeyB};
    Wiring mWiring;
    State mState = State::Unset;
};
