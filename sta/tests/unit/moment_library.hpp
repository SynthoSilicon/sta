#pragma once
// A synthetic library again with LVF moments of its delays and of its checks: a delay's are
// shares of it, so that a test knows them from the plain tables; a check's, whose time may be
// negative, are the same all over.

#include "current_library.hpp"

#include <cmath>
#include <format>
#include <sstream>
#include <string>
#include <vector>

namespace sta::test
{
    // What a check's moments are shares of, in ns.
    inline constexpr double check_unit = 0.05;

    // Shares of the plain time (of check_unit for a check): the mean shift and the standard deviation. `skew` is of the
    // deviation: the cube root of the skewness.
    struct Moments
    {
        double shift, deviation, skew;
    };

    // What with_moments() gives the times of a cell. They lean both ways, some further than counts.
    inline Moments moments_of(const std::string &cell, bool fall, bool late, bool check = false)
    {
        const double other = fall ? -0.8 : 1;
        if (check)
            return {0.02, 0.06, 0.7 * other};
        if (cell.starts_with("XOR2") || cell.starts_with("MUX2"))
            return {0.05, 0.25, 0.95 * other};
        if (cell.starts_with("CKBUF"))
            return {0.03, late ? 0.12 : 0.09, late != fall ? 0.8 : -0.75};
        if (cell.starts_with("NAND2"))
            return {-0.02, 0.1, -0.9 * other};
        if (cell.starts_with("INV"))
            return {0.01, 0.2, 1.3 * other};
        return {0.01, 0.06, 0.5};
    }

    // `transitions`: the standard deviation of output transitions, as a share of them; 0 for no tables of it.
    inline std::string with_moments(const std::string &library, double transitions = 0)
    {
        std::istringstream in(library);
        std::string out, line, cell, table, shape;
        std::vector<std::vector<double>> rows;
        while (std::getline(in, line))
        {
            out += line + "\n";
            if (line.starts_with("  cell ("))
                cell = line.substr(8, line.find(')') - 8);
            else if (line.starts_with("        ") && line.ends_with(") {") && line[8] != ' ')
            {
                const std::size_t open = line.find(" (");
                table = line.substr(8, open - 8);
                shape = line.substr(open + 2, line.size() - open - 5);
                rows.clear();
            }
            else if (line.starts_with("            \"") && !table.empty())
            {
                std::istringstream values(line.substr(13, line.find('"', 13) - 13));
                rows.emplace_back();
                for (std::string v; std::getline(values, v, ',');)
                    rows.back().push_back(std::stod(v));
            }
            else if (line == "        }" && !table.empty())
            {
                const bool check = table.ends_with("_constraint");
                if (check || table.starts_with("cell_"))
                    for (const bool late : {false, true})
                    {
                        // (Checks' tables have no sigma_type.)
                        if (check && late)
                            continue;
                        const Moments m = moments_of(cell, table.contains("fall"), late, check);
                        for (const auto &[name, share] : {std::pair("mean_shift", m.shift), std::pair("std_dev", m.deviation), std::pair("skewness", m.deviation * m.skew)})
                        {
                            out += std::format("        ocv_{}_{} ({}) {{\n{}          values ( \\\n", name, table, shape,
                                               check ? "" : late ? "          sigma_type : late;\n" : "          sigma_type : early;\n");
                            for (std::size_t i = 0; i < rows.size(); ++i)
                            {
                                out += "            \"";
                                for (std::size_t j = 0; j < rows[i].size(); ++j)
                                    out += std::format("{}{:.17g}", j ? ", " : "", share * (check ? check_unit : rows[i][j]));
                                out += i + 1 < rows.size() ? "\", \\\n" : "\" \\\n";
                            }
                            out += "          );\n        }\n";
                        }
                    }
                else if (transitions > 0 && table.ends_with("_transition"))
                {
                    out += std::format("        ocv_std_dev_{} ({}) {{\n          values ( \\\n", table, shape);
                    for (std::size_t i = 0; i < rows.size(); ++i)
                    {
                        out += "            \"";
                        for (std::size_t j = 0; j < rows[i].size(); ++j)
                            out += std::format("{}{:.17g}", j ? ", " : "", transitions * rows[i][j]);
                        out += i + 1 < rows.size() ? "\", \\\n" : "\" \\\n";
                    }
                    out += "          );\n        }\n";
                }
                table.clear();
            }
        }
        return out;
    }
}
