# Simulator

The firmware's real controller and OutputGuard against a model of the box, on a virtual clock.
The model's constants (`include/box-model.h`, `include/sim-sensor.h`) are **guesses**: use it to
check the rules and compare settings, not to predict a real box.

```
mkdir .pio   # if it is not there
g++ -std=c++17 -O2 -Wall -Wextra -Werror -static -I include tools/simulator/simulate.cpp -o .pio/simulate.exe
.pio\simulate.exe                          # lists the scenarios
.pio\simulate.exe dry 7 .pio\dry.csv 1     # scenario, days, CSV (a row every 10 s), seed
```

It prints a summary. The same scenarios are tested in `test/test_native_suite/test_simulator.cpp`.
The test scenarios also cut the power (`Simulation::powerCut`): the board then starts from what it had saved.
