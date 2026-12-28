#pragma once
// The synthetic NLDM library with CCS noise stages, of gates simple enough to work out what they do.

#include "design_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace sta::test
{
    // A stage that pulls its output through a conductance to where its input takes it: the supply for
    // an input up to `off`, ground from `on` on, straight between. In V, mA/V, pF and ns, as the library is.
    struct SimpleStage
    {
        double off = 0.35, on = 0.5, conductance = 1, own = 0.002, miller = 0.0002;
        bool inverts = true;
        static constexpr double supply = 0.9;

        double current(double in, double out) const
        {
            const double low = std::clamp((in - off) / (on - off), 0.0, 1.0);
            return conductance * (supply * (inverts ? 1 - low : low) - out);
        }
        // The output at `times`, for an input given as a function of time, by steps of `step`.
        std::vector<double> output(const std::function<double(double)> &in, const std::vector<double> &times, double load, double before, double step) const
        {
            std::vector<double> out;
            double t = std::min(0.0, times.front()), v = before;
            for (const double wanted : times)
            {
                while (t < wanted)
                {
                    const double h = std::min(step, wanted - t);
                    v += (h * current(in(t + h / 2), v) + miller * (in(t + h) - in(t))) / (own + miller + load);
                    t = h < step ? wanted : t + h;
                }
                out.push_back(v);
            }
            return out;
        }
        std::string text(const char *group, const std::vector<double> &loads) const
        {
            const auto list = [](const auto &values)
            {
                std::string out;
                for (const double v : values)
                    out += std::format("{}{:.12g}", out.empty() ? "" : ", ", v);
                return out;
            };
            const std::vector<double> ins{-0.9, off, on, 1.8}, outs{-0.9, 0, 0.9, 1.8};
            std::string rows;
            for (const double in : ins)
            {
                std::vector<double> row;
                for (const double out : outs)
                    row.push_back(current(in, out));
                rows += std::format("{}\"{}\"", rows.empty() ? "" : ", ", list(row));
            }
            std::string waves;
            for (const bool rises : {true, false})
            {
                waves += std::format("output_voltage_{} () {{\n", rises ? "rise" : "fall");
                for (const double ramp : {0.02, 0.1})
                    for (const double load : loads)
                    {
                        const bool from = rises == inverts;
                        const auto in = [&](double t) { return supply * (from ? 1 - std::clamp(t / ramp, 0.0, 1.0) : std::clamp(t / ramp, 0.0, 1.0)); };
                        // From where the input matters until the output is nearly there.
                        std::vector<double> times;
                        for (int i = 0; i <= 60; ++i)
                            times.push_back(ramp * 0.3 + i / 60.0 * (ramp + 4 * (own + load) / conductance));
                        waves += std::format("vector (stage_ov) {{ index_1 (\"{}\"); index_2 (\"{}\"); index_3 (\"{}\"); values (\"{}\"); }}\n", ramp, load, list(times),
                                             list(output(in, times, load, rises ? 0 : supply, ramp / 2000)));
                    }
                waves += "}\n";
            }
            return std::format("{} () {{ is_needed : true; is_inverting : {}; stage_type : both; miller_cap_rise : {}; miller_cap_fall : {};\n"
                               "dc_current (stage_dc) {{ index_1 (\"{}\"); index_2 (\"{}\"); values ({}); }}\n{}}}\n",
                               group, inverts, miller, miller, list(ins), list(outs), rows, waves);
        }
    };

    // The inner load of the buffers' first stage.
    constexpr double inner_load = 0.001;

    // The NLDM library with stages in the arcs of these cells: one for an inverting arc, two for
    // another. `size`: other names for its cells, as in sized_library().
    inline std::string staged_library(const std::vector<std::string> &cells, const SimpleStage &stage = {}, const std::string &name = "", const std::string &size = "")
    {
        std::istringstream in(size.empty() ? [] { std::ifstream file(liberty_data_dir / "sta_tt_0p9v_nldm.lib"); std::stringstream all; all << file.rdbuf(); return all.str(); }() : sized_library(name, size, 1));
        std::string out;
        bool wanted = false, templates = false;
        for (std::string line; std::getline(in, line);)
        {
            if (line.contains(" cell ("))
            {
                if (!templates)
                    out += "dc_current_template (stage_dc) { variable_1 : input_voltage; variable_2 : output_voltage; index_1 (\"0, 1\"); index_2 (\"0, 1\"); }\n"
                           "output_voltage_template (stage_ov) { variable_1 : input_net_transition; variable_2 : total_output_net_capacitance; variable_3 : time; }\n";
                templates = true;
                wanted = std::ranges::any_of(cells, [&](const std::string &c) { return line.contains("(" + c + ")"); });
            }
            out += line + "\n";
            if (wanted && line.contains("timing_sense : negative_unate;"))
                out += stage.text("ccsn_first_stage", {0.001, 0.01, 0.05});
            if (wanted && line.contains("timing_sense : positive_unate;"))
                out += stage.text("ccsn_first_stage", {inner_load}) + stage.text("ccsn_last_stage", {0.001, 0.01, 0.05});
        }
        return out;
    }
}
