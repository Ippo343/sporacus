#include <unity.h>

#include <string>

#define TEST_SUITE_NAME "test_wiring"
#include "../support/registry.h"
#include "mem-store.h"
#include "wiring.h"

namespace
{
using State = WiringStore::State;
using Saved = WiringStore::Saved;

constexpr Wiring kWiring = {1, 7, 8, 9, 0};

const char* why(Wiring w)
{
    const char* error = invalid(w);
    return error == nullptr ? "" : error;
}

State stateOf(MemStore& store)
{
    WiringStore wiring(store);
    return wiring.load();
}

std::string gpio;  // what was done to the pins
struct Gpio
{
    static void note(const char* what, uint8_t pin, int32_t level)
    {
        gpio += what + std::to_string(pin) + (level < 0 ? "" : "=" + std::to_string(level)) + " ";
    }
    static void latch(uint8_t pin, uint8_t level) { note("latch", pin, level); }
    static void output(uint8_t pin) { note("out", pin, -1); }
    static void write(uint8_t pin, uint8_t level) { note("write", pin, level); }
};
// Refuses some of its writes, and goes on working.
class Flaky : public MemStore
{
   public:
    uint32_t from = 0, count = 0;  // which writes fail, from 1
    bool lands = false;            // and are written all the same

    bool write(const char* key, const uint8_t* data, uint32_t size) override
    {
        const bool fails = ++mCalls >= from && mCalls - from < count;
        if (fails && !lands) return false;
        return MemStore::write(key, data, size) && !fails;
    }
    void fail(uint32_t first, uint32_t many) { mCalls = 0, from = first, count = many; }

   private:
    uint32_t mCalls = 0;
};
}  // namespace

TEST(test_wiring_suggests_pins_and_no_relay_level)
{
    Wiring w;
    TEST_ASSERT_EQUAL_UINT8(4, w.sensorPin);
    TEST_ASSERT_EQUAL_UINT8(5, w.fansPin);
    TEST_ASSERT_EQUAL_UINT8(6, w.misterPin);
    TEST_ASSERT_EQUAL_STRING("say whether the relays switch on with a high or a low signal",
                             why(w));
    w.onLevel = 1;
    TEST_ASSERT_EQUAL_STRING("", why(w));
}

TEST(test_wiring_refuses_with_a_reason)
{
    Wiring w = kWiring;
    w.sensor = 2;
    TEST_ASSERT_EQUAL_STRING("unknown sensor", why(w));
    for (const uint8_t pin : {0, 3, 19, 20, 21, 26, 33, 37, 43, 44, 45, 46, 47, 48, 255})
    {
        Wiring sensor = kWiring, fans = kWiring, mister = kWiring;
        sensor.sensorPin = fans.fansPin = mister.misterPin = pin;
        TEST_ASSERT_EQUAL_STRING("the sensor's pin is not one that may be used", why(sensor));
        TEST_ASSERT_EQUAL_STRING("the fans' pin is not one that may be used", why(fans));
        TEST_ASSERT_EQUAL_STRING("the mister's pin is not one that may be used", why(mister));
    }
    for (const Wiring twice : {Wiring{1, 7, 7, 9, 0}, Wiring{1, 7, 8, 7, 0}, Wiring{1, 7, 8, 8, 0}})
        TEST_ASSERT_EQUAL_STRING("each pin can be used only once", why(twice));
    for (const uint8_t pin : kAllowedPins) TEST_ASSERT_TRUE(pinAllowed(pin));
}

TEST(test_wiring_is_saved_and_read_back)
{
    MemStore store;
    WiringStore wiring(store);
    TEST_ASSERT_TRUE(wiring.load() == State::Unset);
    TEST_ASSERT_TRUE(wiring.save(kWiring) == Saved::Yes);
    TEST_ASSERT_TRUE(wiring.state() == State::Unset);  // only from the next start

    WiringStore next(store);
    TEST_ASSERT_TRUE(next.load() == State::Set);
    TEST_ASSERT_EQUAL_MEMORY(&kWiring, &next.wiring(), sizeof(Wiring));
}

TEST(test_wiring_survives_one_damaged_copy_and_not_two)
{
    MemStore store;
    WiringStore wiring(store);
    wiring.load();
    wiring.save(kWiring);
    store.blobs["wira"][9] ^= 1;
    TEST_ASSERT_TRUE(stateOf(store) == State::Set);
    store.blobs["wirb"][9] ^= 1;
    TEST_ASSERT_TRUE(stateOf(store) == State::Damaged);
    // And can be set again.
    WiringStore again(store);
    again.load();
    TEST_ASSERT_TRUE(again.save(kWiring) == Saved::Yes);
    TEST_ASSERT_TRUE(stateOf(store) == State::Set);
}

TEST(test_wiring_that_reads_but_makes_no_sense_is_damaged)
{
    MemStore store;
    SavedRecord record("wira", "wirb");
    const uint8_t strapping[] = {1, 0, 5, 6, 0};
    record.save(store, strapping, sizeof(strapping));
    TEST_ASSERT_TRUE(stateOf(store) == State::Damaged);
    record.save(store, strapping, 3);
    TEST_ASSERT_TRUE(stateOf(store) == State::Damaged);
}

TEST(test_wiring_power_cut_while_saving_leaves_the_old_or_the_new)
{
    const Wiring other = {1, 10, 11, 12, 1};
    for (const bool first : {true, false})
        for (uint32_t torn = 0; torn < MemStore::kTorn; ++torn)
            for (uint32_t after = 0; after < 2; ++after)
            {
                MemStore store;
                WiringStore wiring(store);
                wiring.load();
                if (!first) wiring.save(kWiring);
                store.torn = static_cast<MemStore::Torn>(torn);
                store.writesLeft = after;
                TEST_ASSERT_TRUE(wiring.save(other) != Saved::Yes);
                store.powerOn();

                WiringStore next(store);
                const State state = next.load();
                if (state != State::Set)
                {
                    TEST_ASSERT_TRUE(first && state == State::Unset);
                    continue;
                }
                const bool isNew = next.wiring().sensorPin == other.sensorPin;
                TEST_ASSERT_EQUAL_MEMORY(isNew ? &other : &kWiring, &next.wiring(), sizeof(Wiring));
                TEST_ASSERT_TRUE(isNew || !first);
            }
}

TEST(test_wiring_a_save_reported_as_failed_does_not_take_effect_later)
{
    const Wiring other = {1, 10, 11, 12, 1};
    for (const State was : {State::Unset, State::Set, State::Damaged})
        for (uint32_t from = 1; from <= 4; ++from)
            for (const uint32_t many : {1U, 100U})
                for (const bool lands : {false, true})
                {
                    Flaky store;
                    WiringStore wiring(store);
                    wiring.load();
                    if (was != State::Unset) wiring.save(kWiring);
                    if (was == State::Damaged)
                        store.blobs["wira"][9] ^= 1, store.blobs["wirb"][9] ^= 1;
                    store.lands = lands;
                    store.fail(from, many);
                    const Saved saved = wiring.save(other);

                    WiringStore next(store);
                    const State state = next.load();
                    const bool isNew =
                        state == State::Set && next.wiring().sensorPin == other.sensorPin;
                    if (saved == Saved::Yes) TEST_ASSERT_TRUE(isNew);
                    if (saved == Saved::No)
                    {
                        TEST_ASSERT_TRUE(state == was);
                        TEST_ASSERT_FALSE(isNew);
                    }
                    // Only a store that keeps refusing leaves it in doubt.
                    if (many == 1) TEST_ASSERT_TRUE(saved != Saved::Maybe);
                }
}

TEST(test_wiring_that_cannot_be_put_back_is_reported_as_in_doubt)
{
    Flaky store;
    WiringStore wiring(store);
    wiring.load();
    wiring.save(kWiring);
    store.fail(2, 100);
    TEST_ASSERT_TRUE(wiring.save({1, 10, 11, 12, 1}) == Saved::Maybe);
}

TEST(test_wiring_relay_pins_are_untouched_until_begun)
{
    gpio.clear();
    RelayPins<Gpio> pins;
    pins.write(true, true);
    TEST_ASSERT_EQUAL_STRING("", gpio.c_str());
}

TEST(test_wiring_relay_pins_start_off_without_a_glitch)
{
    for (const uint8_t on : {0, 1})
    {
        const std::string off = std::to_string(on ^ 1), is = std::to_string(on);
        gpio.clear();
        RelayPins<Gpio> pins;
        pins.begin({1, 7, 8, 9, on});
        TEST_ASSERT_EQUAL_STRING(("latch8=" + off + " out8 latch9=" + off + " out9 ").c_str(),
                                 gpio.c_str());
        gpio.clear();
        pins.write(true, false);
        TEST_ASSERT_EQUAL_STRING(("write8=" + is + " write9=" + off + " ").c_str(), gpio.c_str());
    }
}
