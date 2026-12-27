#pragma once

// Putting the saved wiring to use, and the one way it is shown and set: the console's and the web
// app's.

#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "control.h"
#include "wiring.h"

namespace WiringSetup
{
inline const char* stateName(WiringStore::State state)
{
    constexpr const char* kNames[] = {"unset", "set", "damaged"};
    return kNames[static_cast<uint8_t>(state)];
}

// At the start, before the saved grow is restored.
inline void apply(const WiringStore& store, Control& control)
{
    const bool set = store.state() == WiringStore::State::Set;
    control.useWiring(set, (set ? findSensor(store.wiring().sensor) : kSensorTypes)->trusted);
    if (store.state() == WiringStore::State::Damaged) control.faults |= Condition::kWiringDamaged;
}

// As given: what is missing or unknown is left for invalid() to refuse.
inline Wiring make(const char* sensor, uint32_t sensorPin, uint32_t fansPin, uint32_t misterPin,
                   const char* level)
{
    const auto pin = [](uint32_t n) { return n < kNoPin ? static_cast<uint8_t>(n) : kNoPin; };
    const SensorType* type = findSensor(sensor);
    Wiring w;
    w.sensor = type == nullptr ? 0 : type->id;
    w.sensorPin = pin(sensorPin);
    w.fansPin = pin(fansPin);
    w.misterPin = pin(misterPin);
    if (level != nullptr && std::strcmp(level, "high") == 0) w.onLevel = 1;
    if (level != nullptr && std::strcmp(level, "low") == 0) w.onLevel = 0;
    return w;
}

// Returns why not, or nullptr: then the box has to restart. Without wiring nothing runs, so it may
// be set even with a grow on.
inline const char* set(WiringStore& store, const Control& control, const Wiring& wiring)
{
    if (control.fast.on()) return "not on the fast clock: restart first";
    if (control.wired && control.finishing) return "the grow is being finished";
    if (control.wired && control.grow) return "a grow is on: finish or stop it first";
    const char* error = invalid(wiring);
    if (error != nullptr) return error;
    switch (store.save(wiring))
    {
        case WiringStore::Saved::Yes:
            return nullptr;
        case WiringStore::Saved::No:
            return "could not save the wiring";
        case WiringStore::Saved::Maybe:
            break;
    }
    return "could not save the wiring, and the new one may still apply after a restart";
}

template <typename Reply>
void addPins(Reply& reply, const Wiring& w)
{
    reply.add("\"sensor\":\"%s\",\"sensor_pin\":%u,\"fans_pin\":%u,\"mister_pin\":%u",
              findSensor(w.sensor)->name, w.sensorPin, w.fansPin, w.misterPin);
}

// The wiring in use, what is suggested and what there is to choose from.
template <typename Reply>
void describe(const WiringStore& store, Reply& reply)
{
    reply.add(",\"state\":\"%s\",", stateName(store.state()));
    if (store.state() == WiringStore::State::Set)
    {
        addPins(reply, store.wiring());
        reply.add(",\"relay_on\":\"%s\"", store.wiring().onLevel != 0 ? "high" : "low");
    }
    else
        reply.add(
            "\"sensor\":null,\"sensor_pin\":null,\"fans_pin\":null,\"mister_pin\":null,"
            "\"relay_on\":null");
    reply.add(",\"suggested\":{");
    addPins(reply, Wiring());
    const char* separator = "},\"sensors\":[";
    for (const SensorType& type : kSensorTypes)
    {
        reply.add("%s\"%s\"", separator, type.name);
        separator = ",";
    }
    separator = "],\"allowed_pins\":[";
    for (const uint8_t pin : kAllowedPins)
    {
        reply.add("%s%u", separator, pin);
        separator = ",";
    }
    reply.add("]");
}
}  // namespace WiringSetup
