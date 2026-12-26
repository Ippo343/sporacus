// The simulator on the command line: see README.md.

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "console.h"
#include "simulator.h"

using namespace Sim;

namespace
{
constexpr uint64_t kRowMs = 10000;

int usage()
{
    std::puts("simulate <scenario> [days] [file.csv] [seed]\n\nscenarios:");
    for (const Scenario& s : kScenarios)
        std::printf("  %-12s %u days: %s\n", s.name, s.days, s.about);
    return 1;
}

void row(std::FILE* csv, const Simulation& sim)
{
    const Control& control = sim.board->control;
    const SensorReading& reading = control.sensor.reading();
    const ClimateDecision& d = control.decision();
    std::fprintf(csv, "%llu,%.1f,", static_cast<unsigned long long>(sim.timeMs / 1000),
                 sim.box.air.humidity);
    if (reading.state == SensorState::Ok) std::fprintf(csv, "%.1f", reading.humidityTenths / 10.0);
    std::fprintf(csv, ",%.1f,", sim.box.air.temperature);
    if (reading.state == SensorState::Ok)
        std::fprintf(csv, "%.1f", reading.temperatureTenths / 10.0);
    std::fprintf(csv, ",%d,%d,%s,%s\n", control.outputs().fans, control.outputs().mister,
                 Console::detail::fanReasonName(d.fanReason),
                 Console::detail::misterReasonName(d.misterReason));
}

void summary(const Scenario& scenario, uint32_t days, const Stats& s)
{
    std::printf("%s, %u days: %s\n", scenario.name, days, scenario.about);
    std::printf(
        "The box and sensor constants are guesses: compare runs, don't trust the figures.\n\n");
    if (s.growMs == 0)
    {
        std::puts("No grow was on: nothing to report.");
        return;
    }
    std::printf(
        "humidity       average %.1f %%, at least 85 %% %.0f %% of the time, at least 90 %% "
        "%.0f %%, lowest %.0f %%\n",
        s.averageHumidity(), s.share(s.humidMs85), s.share(s.humidMs90), s.minHumidity);
    std::printf("temperature    %.1f to %.1f C\n", s.minTemperature, s.maxTemperature);
    std::printf("mist           %.0f s a day, %.0f s in all with an empty tank\n",
                s.perDaySeconds(s.mistMs), s.dryMistMs / 1000.0);
    std::printf("fans           %.0f s a day, %.1f runs a day, longest without %.0f min\n",
                s.perDaySeconds(s.fanMs), s.freshRuns * static_cast<double>(kDay) / s.growMs,
                s.longestGapMs / 60000.0);
    std::printf("faults         sensor failed %.1f h, tank suspected empty %.1f h\n",
                s.goneMs / static_cast<double>(kHour), s.suspectedMs / static_cast<double>(kHour));
    std::printf(
        "safety         longest mist run %.1f s, shortest rest %.1f s, blind misting "
        "%.0f s, mist during fresh air %.1f s\n",
        s.longestRunMs / 1000.0, s.shortestRestMs == kNone ? 0.0 : s.shortestRestMs / 1000.0,
        s.blindMistMs / 1000.0, s.mistInFreshMs / 1000.0);
    constexpr const char* kFaults[] = {"sensor", "tank",    "cold",   "hot",
                                       "dry",    "crashes", "storage"};
    static_assert(sizeof(kFaults) / sizeof(*kFaults) == kFaultCount);
    std::printf("alerts         starts, messages:");
    for (uint32_t i = 0; i < kFaultCount; ++i)
    {
        uint32_t messages = 0;
        for (const uint32_t kind : s.messages[i]) messages += kind;
        if (s.alertStarts[i] != 0)
            std::printf(" %s %u, %u;", kFaults[i], static_cast<unsigned>(s.alertStarts[i]),
                        static_cast<unsigned>(messages));
    }
    std::puts("");
}
}  // namespace

int main(int argc, char** argv)
{
    const Scenario* scenario = nullptr;
    for (const Scenario& s : kScenarios)
        if (argc > 1 && std::strcmp(argv[1], s.name) == 0) scenario = &s;
    if (scenario == nullptr) return usage();
    const uint32_t days =
        argc > 2 ? static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 10)) : scenario->days;
    if (days == 0) return usage();
    const uint32_t seed = argc > 4 ? static_cast<uint32_t>(std::strtoul(argv[4], nullptr, 10)) : 1;
    std::FILE* csv = nullptr;
    if (argc > 3)
    {
        csv = std::fopen(argv[3], "w");
        if (csv == nullptr)
        {
            std::perror(argv[3]);
            return 1;
        }
        std::fputs(
            "seconds,humidity,measured_humidity,temperature,measured_temperature,fans,mister,"
            "fan_reason,mister_reason\n",
            csv);
    }

    Simulation sim(seed, scenario->startMs);
    while (sim.timeMs < days * kDay)
    {
        run(sim, *scenario, sim.timeMs + kRowMs);
        if (csv != nullptr) row(csv, sim);
    }
    if (csv != nullptr) std::fclose(csv);
    summary(*scenario, days, sim.stats);
}
