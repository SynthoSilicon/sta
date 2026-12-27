#pragma once
// A small library at one voltage, for tests that interpolate between several: an inverter
// and a register, with every value given.

#include "design_fixture.hpp"

#include <cctype>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

namespace sta::test
{
    struct VoltageLibrary
    {
        std::string name = "v";
        double volts = 0.9;
        /// @brief The inverter's falling output, and the register's, in ps.
        double delay = 70, slew = 40;
        /// @brief The inverter's rising output's delay is a table: this times 1, 2, 3 and 4.
        double table = 10;
        double setup = 20;
        double capacitance = 1; ///< of the inverter's input, in fF
        double temperature = 25;
        double other_volts = 1.8; ///< of the register's second supply
        std::string extra;        ///< more cells
    };

    inline std::string text_of(const VoltageLibrary &l)
    {
        const auto values = [](const char *group, double x) { return std::format("        {} (scalar) {{ values (\"{}\"); }}\n", group, x); };
        return std::format(R"(library ({}) {{
  delay_model : table_lookup;
  time_unit : "1ps";
  voltage_unit : "1V";
  capacitive_load_unit (1, ff);
  nom_process : 1; nom_voltage : {}; nom_temperature : {};
  voltage_map (VDD, {}); voltage_map (VPW, {}); voltage_map (VIO, {}); voltage_map (VSS, 0);
  lu_table_template (grid) {{ variable_1 : input_net_transition; variable_2 : total_output_net_capacitance; index_1 ("10, 100"); index_2 ("1, 5"); }}
  cell (INV) {{
    pg_pin (VDD) {{ pg_type : primary_power; voltage_name : VDD; }}
    pg_pin (VPW) {{ pg_type : nwell; voltage_name : VPW; }}
    pg_pin (VSS) {{ pg_type : primary_ground; voltage_name : VSS; }}
    pin (A) {{ direction : input; capacitance : {}; }}
    pin (Z) {{ direction : output; function : "!A";
      timing () {{ related_pin : "A"; timing_sense : negative_unate;
)",
                           l.name, l.volts, l.temperature, l.volts, l.volts, l.other_volts, l.capacitance) +
               std::format("        cell_rise (grid) {{ values (\"{}, {}\", \"{}, {}\"); }}\n", l.table, 2 * l.table, 3 * l.table, 4 * l.table) + values("cell_fall", l.delay) +
               values("rise_transition", l.slew) + values("fall_transition", l.slew) + std::format(R"(      }}
    }}
  }}
  cell (DFF) {{
    pg_pin (VDD) {{ pg_type : primary_power; voltage_name : VDD; }}
    pg_pin (VIO) {{ pg_type : backup_power; voltage_name : VIO; }}
    pg_pin (VSS) {{ pg_type : primary_ground; voltage_name : VSS; }}
    ff (IQ, IQN) {{ clocked_on : "CK"; next_state : "D"; }}
    pin (CK) {{ direction : input; clock : true; capacitance : 0; }}
    pin (D) {{ direction : input; capacitance : 0;
      timing () {{ related_pin : "CK"; timing_type : setup_rising;
{}{}      }}
    }}
    pin (Q) {{ direction : output; function : "IQ";
      timing () {{ related_pin : "CK"; timing_type : rising_edge;
{}{}{}{}      }}
    }}
  }}
{}}}
)",
                                                                                                             values("rise_constraint", l.setup), values("fall_constraint", l.setup),
                                                                                                             values("cell_rise", l.delay), values("cell_fall", l.delay),
                                                                                                             values("rise_transition", l.slew), values("fall_transition", l.slew), l.extra);
    }

    /// @brief The liberty extension's test library `text`, of 0.9 V, at another voltage, with
    /// every value of its tables times `factor`.
    inline std::string at_voltage(std::string text, const std::string &name, double volts, double factor)
    {
        const auto replace = [&](std::string_view from, const std::string &to)
        {
            for (std::size_t at = 0; (at = text.find(from, at)) != std::string::npos; at += to.size())
                text.replace(at, from.size(), to);
        };
        replace("library (sta_tt_0p9v)", std::format("library ({})", name));
        replace("voltage : 0.9;", std::format("voltage : {};", volts));
        replace("(VDD, 0.9)", std::format("(VDD, {})", volts));
        std::string out;
        std::size_t from = 0;
        while (true)
        {
            const std::size_t start = text.find("values (", from);
            if (start == std::string::npos)
                return out + text.substr(from);
            const std::size_t end = text.find(')', start);
            out += text.substr(from, start + 8 - from);
            for (std::size_t at = start + 8; at < end;)
            {
                if (!std::isdigit(static_cast<unsigned char>(text[at])) && text[at] != '-')
                {
                    out += text[at++];
                    continue;
                }
                char *rest = nullptr;
                out += std::format("{}", factor * std::strtod(text.c_str() + at, &rest));
                at = static_cast<std::size_t>(rest - text.c_str());
            }
            from = end;
        }
    }

    /// @brief at_voltage() of the test library itself.
    inline std::string library_at(const std::string &name, double volts, double factor)
    {
        std::ifstream in(liberty_data_dir / "sta_tt_0p9v_nldm.lib");
        return at_voltage(std::string(std::istreambuf_iterator<char>(in), {}), name, volts, factor);
    }
}
