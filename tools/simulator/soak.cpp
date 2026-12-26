// The long random run (test/support/soak.h): see README.md.

#include "soak.h"

#include <cstdio>
#include <cstdlib>

int main(int argc, char** argv)
{
    const auto arg = [&](int32_t i, uint32_t otherwise)
    { return argc > i ? static_cast<uint32_t>(std::strtoul(argv[i], nullptr, 10)) : otherwise; };
    const uint32_t first = arg(1, 1);
    const uint32_t days = arg(2, 28);
    const uint32_t count = arg(3, 1);
    Soak::Totals all;
    uint32_t failed = 0;
    for (uint32_t seed = first; seed < first + count; ++seed)
    {
        const auto run = std::make_unique<Soak::Run>(seed);
        const std::string error = run->run(days * Soak::kDay);
        const Soak::Totals& t = run->totals;
        all.simulatedMs += t.simulatedMs;
        all.cuts += t.cuts;
        all.cutsInWrite += t.cutsInWrite;
        all.commands += t.commands;
        all.calms += t.calms;
        all.reports += t.reports;
        all.edits += t.edits;
        if (error.empty()) continue;
        ++failed;
        std::printf("seed %u: %s\n", seed, error.c_str());
    }
    std::printf(
        "seeds %u to %u, %.0f days, %u power cuts (%u in a write), %u commands, %u calms, "
        "%u reports, %u diary changes, %u failed\n",
        first, first + count - 1, all.simulatedMs / static_cast<double>(Soak::kDay), all.cuts,
        all.cutsInWrite, all.commands, all.calms, all.reports, all.edits, failed);
    return failed != 0;
}
