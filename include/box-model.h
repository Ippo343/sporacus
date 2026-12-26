#pragma once

// The fruiting box for the simulator: humidity and temperature relax towards the room's, mist is
// droplets that evaporate over tens of seconds, running fans speed up the exchange, the mister has
// a finite tank and a heating mat holds a minimum temperature. Condensation, the wet substrate and
// the effect of temperature on relative humidity are left out.

#include <cmath>

// GUESSES, none measured on a real box: every result of the simulator depends on them.
struct BoxConstants
{
    double mistRhPerSecond = 1.0;   // % RH a second of misting adds, once evaporated
    double evaporateSeconds = 40;   // time constant of the droplets
    double leakSeconds = 2400;      // humidity towards the room's, fans off
    double heatLeakSeconds = 3600;  // the same for temperature
    double fanSeconds = 180;        // extra exchange with the fans on
    double matHoldsC = 27;          // the mat heats below this
    double matDegreesPerSecond = 0.02;
    double tankSeconds = 100000;  // of misting when full
};

struct AirState
{
    double humidity;     // % RH
    double temperature;  // degrees C
};

class BoxModel
{
   public:
    BoxConstants constants;
    AirState room = {55, 21};
    AirState air = {55, 21};
    double droplets = 0;  // % RH still to evaporate
    double tankLeftSeconds = 0;

    void refill() { tankLeftSeconds = constants.tankSeconds; }

    void step(double seconds, bool fans, bool mister)
    {
        if (mister && tankLeftSeconds > 0)
        {
            const double used = seconds < tankLeftSeconds ? seconds : tankLeftSeconds;
            tankLeftSeconds -= used;
            droplets += used * constants.mistRhPerSecond;
        }
        const double evaporated = droplets * (1 - std::exp(-seconds / constants.evaporateSeconds));
        droplets -= evaporated;
        air.humidity += evaporated;

        const double fan = fans ? 1 / constants.fanSeconds : 0;
        air.humidity +=
            (room.humidity - air.humidity) * seconds * (1 / constants.leakSeconds + fan);
        air.humidity = air.humidity > 100 ? 100 : air.humidity < 0 ? 0 : air.humidity;
        air.temperature +=
            (room.temperature - air.temperature) * seconds * (1 / constants.heatLeakSeconds + fan);
        if (air.temperature < constants.matHoldsC)
            air.temperature = std::fmin(constants.matHoldsC,
                                        air.temperature + constants.matDegreesPerSecond * seconds);
    }
};
