#pragma once
// A synthetic library again with the currents (CCS) that give its delay and
// transition tables, and with receivers whose capacitance changes as they
// switch, for the tests of current source drivers.

#include "design_fixture.hpp"

#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace sta::test
{
    // The synthetic NLDM library's text. A design fixture given a text of a library
    // with its name uses that one in its place.
    inline std::string standard_library()
    {
        std::ifstream in(liberty_data_dir / "sta_tt_0p9v_nldm.lib");
        return {std::istreambuf_iterator<char>(in), {}};
    }

    struct CurrentLibrary
    {
        // The output charges as through a resistor, else with a constant current.
        bool curved = false;
        // Input pins have receiver capacitances: `before` and `after` times their capacitance, and
        // `by_slew` pF more for each ns of their transition.
        bool receivers = false;
        double before = 0.9, after = 1.4, by_slew = 0.002;
        // The arcs of these cells have their own, with `by_load` pF more for each pF they drive.
        std::string arcs_of;
        double by_load = 0.05;
        // Whether an arc gets currents, by its cell and its input pin.
        std::function<bool(const std::string &cell, const std::string &from)> given = [](auto &, auto &) { return true; };
    };

    inline std::string with_currents(const std::string &library, const CurrentLibrary &options = {})
    {
        std::istringstream in(library);
        std::string out, line, cell, pin, from, table;
        std::map<std::string, double> capacitance, percent;
        std::map<std::string, std::vector<double>> tables;
        std::vector<double> slews, loads;
        bool in_timing = false, templates = false;
        const auto numbers = [](const std::string &text)
        {
            std::vector<double> found;
            for (std::size_t i = 0; i < text.size();)
                if (std::isdigit(static_cast<unsigned char>(text[i])) || (text[i] == '-' && i + 1 < text.size() && std::isdigit(static_cast<unsigned char>(text[i + 1]))))
                {
                    std::size_t used = 0;
                    found.push_back(std::stod(text.substr(i), &used));
                    i += used;
                }
                else
                    ++i;
            return found;
        };
        const auto inside = [](const std::string &text, char open, char close)
        {
            const std::size_t a = text.find(open), b = text.find(close, a + 1);
            return text.substr(a + 1, b - a - 1);
        };
        const auto list = [](const std::vector<double> &values)
        {
            std::string text;
            for (const double v : values)
                text += (text.empty() ? "" : ", ") + std::format("{:.12g}", v);
            return "\"" + text + "\"";
        };
        const auto receiver = [&](double farads, const char *part, const char *rf, double times, bool by_load)
        {
            std::string rows;
            std::vector<double> one;
            for (const double s : slews)
                if (by_load)
                {
                    std::vector<double> row;
                    for (const double c : loads)
                        row.push_back(farads * times + options.by_slew * s + options.by_load * c);
                    rows += (rows.empty() ? "" : ", ") + list(row);
                }
                else
                    one.push_back(farads * times + options.by_slew * s);
            if (!by_load)
                rows = list(one);
            return std::format("receiver_capacitance{}_{} ({}) {{ values ({}); }}\n", part, rf, by_load ? "delay_5x5" : "receiver_5", rows);
        };
        const auto currents = [&](const std::string &rf)
        {
            const std::vector<double> &delays = tables["cell_" + rf], &transitions = tables[rf + "_transition"];
            const double lower = percent["slew_lower_threshold_pct_" + rf] / 100, upper = percent["slew_upper_threshold_pct_" + rf] / 100;
            const double low = rf == "rise" ? lower : 1 - upper, high = rf == "rise" ? upper : 1 - lower;
            std::string text = "output_current_" + rf + " () {\n";
            for (std::size_t i = 0; i < slews.size(); ++i)
                for (std::size_t j = 0; j < loads.size(); ++j)
                {
                    const double delay = delays[i * loads.size() + j], transition = std::max(transitions[i * loads.size() + j], 1e-6), reference = slews[i];
                    std::vector<double> times, amps;
                    const double sign = rf == "rise" ? 1 : -1;
                    if (options.curved)
                    {
                        const double tau = transition / std::log((1 - low) / (1 - high));
                        for (int k = 0; k <= 60; ++k)
                        {
                            const double u = 0.002 * k * k; // to 7.2
                            times.push_back(reference + delay + tau * (u - std::log(2.0)));
                            amps.push_back(sign * loads[j] * 0.9 / tau * std::exp(-u));
                        }
                    }
                    else
                    {
                        const double ramp = transition / (high - low);
                        times = {reference + delay - ramp / 2, reference + delay + ramp / 2};
                        amps.assign(2, sign * loads[j] * 0.9 / ramp);
                    }
                    text += std::format("vector (ccs_current) {{ reference_time : {:.12g}; index_1 (\"{:.12g}\"); index_2 (\"{:.12g}\"); index_3 ({}); values ({}); }}\n", reference,
                                        slews[i], loads[j], list(times), list(amps));
                }
            return text + "}\n";
        };
        while (std::getline(in, line))
        {
            const std::size_t colon = line.find(" : ");
            if (line.contains("_threshold_pct_"))
                percent[line.substr(2, colon - 2)] = numbers(line.substr(colon))[0];
            else if (line.starts_with("  cell ("))
                cell = inside(line, '(', ')');
            else if (line.starts_with("    pin ("))
                pin = inside(line, '(', ')');
            else if (line.starts_with("      timing ("))
            {
                in_timing = true;
                tables.clear();
            }
            else if (line.contains("related_pin : \""))
                from = inside(line, '"', '"');
            else if (slews.empty() && line.contains("index_1 ("))
                slews = numbers(line.substr(line.find('(')));
            else if (loads.empty() && line.contains("index_2 ("))
                loads = numbers(line.substr(line.find('(')));
            else if (in_timing && line.starts_with("        ") && line.ends_with(") {"))
                table = line.substr(8, line.find(' ', 8) - 8);
            else if (in_timing && line.starts_with("            \""))
                for (const double v : numbers(line))
                    tables[table].push_back(v);
            else if (in_timing && line == "      }")
            {
                in_timing = false;
                for (const std::string rf : {"rise", "fall"})
                    if (tables.contains("cell_" + rf) && tables.contains(rf + "_transition") && options.given(cell, from))
                        out += currents(rf);
                if (!options.arcs_of.empty() && cell.starts_with(options.arcs_of) && (tables.contains("cell_rise") || tables.contains("cell_fall")))
                    for (const char *rf : {"rise", "fall"})
                        out += receiver(capacitance[from], "1", rf, options.before, true) + receiver(capacitance[from], "2", rf, options.after, true);
            }
            out += line + "\n";
            if (!templates && line == "  }" && !loads.empty())
            {
                templates = true;
                out += "  output_current_template (ccs_current) { variable_1 : input_net_transition; variable_2 : total_output_net_capacitance; variable_3 : time; }\n"
                       "  lu_table_template (receiver_5) { variable_1 : input_net_transition; index_1 (" +
                       list(slews) + "); }\n";
            }
            if (options.receivers && line.starts_with("      capacitance : "))
            {
                const double farads = capacitance[pin] = numbers(line.substr(line.find(" : ")))[0];
                out += "receiver_capacitance () {\n";
                for (const char *rf : {"rise", "fall"})
                    out += receiver(farads, "1", rf, options.before, false) + receiver(farads, "2", rf, options.after, false);
                out += "}\n";
            }
        }
        return out;
    }
}
