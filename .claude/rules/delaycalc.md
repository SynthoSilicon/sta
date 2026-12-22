---
paths:
  - "sta/src/delaycalc/**"
  - "sta/tests/unit/delay_calc_test.cpp"
---

# Delay calculation

Delay calculation (STA-050, plan §5.7): `engine->delay_calc(view, scenario)` is the
scenario's `delaycalc::DelayCalc` (`src/delaycalc/delay_calc.hpp`), kept until the
database changes. It holds per-edge `EdgeTiming` (`delay`/`slew[min_max][in_rf][out_rf]`,
NaN where the edge has no such transition), vertex slews (canonical: the full 0-to-1
ramp; convert with `Thresholds::to_table`/`to_canonical`), loads, port drives and ideal
nets. `src/delaycalc/nldm.hpp` is the table side (`arc_delay`, `transitions`, `lookup`
with extrapolation), plain values in, so test it without a design. The corner binding
gives each leaf's library (`CornerBinding::libraries`); each library's `Thresholds`
(with its conversion factors: call `derive()` after changing one by hand) is worked out
once per run and looked up per leaf. Slews stay full ramps inside; transitions users
give or reports show are in the `transition_*_pct` measure (10–90 % by default). Tests compute
expected values from the synthetic library's closed forms
(`tests/unit/delay_calc_test.cpp`).
