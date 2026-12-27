#pragma once
// The text of one SPICE deck (plan §5.16.3): cells, wires, supplies, sources and
// measurements, in the syntax all the simulators read. It knows no timing.

#include "spice/cell_netlists.hpp"
#include "spice/setup.hpp"

#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::spice
{
    /// @brief A node's voltage passing a level.
    struct Crossing
    {
        std::string node;
        double volts = 0;
        bool rise = true;
        /// @brief The last time it does, else the first.
        bool last = false;
        /// @brief The deck's parameter that is the level, in place of `volts`.
        std::string parameter = {};
    };

    class Circuit
    {
    public:
        explicit Circuit(const Setup &setup) : setup_(setup) {}

        /// @brief A new node's name, or an element's: `wanted` with what SPICE can't
        /// have in a name replaced, and a number after it when that is taken. SPICE
        /// doesn't tell cases apart.
        std::string name(std::string_view wanted);
        /// @brief The node of a supply, held at `volts` against ground.
        std::string supply(std::string_view net, double volts);

        void comment(std::string_view text);
        void resistor(const std::string &a, const std::string &b, double ohms);
        /// @brief To ground; none for 0.
        void capacitor(const std::string &node, double farads);
        /// @brief Between two nodes; none for 0.
        void coupling(const std::string &a, const std::string &b, double farads);
        /// @brief Holds `node` at the voltage of `plus` less that of `minus`, without loading them.
        void difference(const std::string &node, const std::string &plus, const std::string &minus);
        /// @brief `nodes` in the .subckt's port order.
        void cell(std::string_view name, const Subckt &subckt, std::span<const std::string> nodes);
        /// @brief A voltage source along (time, volts) points.
        void source(const std::string &node, std::span<const std::pair<double, double>> points);
        /// @brief One that goes on after `points` with `moving`, whose times are later by
        /// `sign` (1 or -1) times a parameter.
        void source(const std::string &node, std::span<const std::pair<double, double>> points, std::span<const std::pair<double, double>> moving, const std::string &parameter,
                    int sign);
        void parameter(const std::string &name, double value);
        /// @brief Measures the time from one crossing to another, both after `start`.
        void measure(const std::string &name, const Crossing &from, const Crossing &to, double start);

        /// @brief A node's voltage at a time.
        void voltage(const std::string &name, const std::string &node, double time);
        /// @brief A node's highest (`most`) or lowest voltage between two times.
        void extreme(const std::string &name, const std::string &node, bool most, double from, double to);

        /// @brief The deck, simulated to `stop`. `title` is its first lines.
        std::string text(std::span<const std::string> title, double stop) const;

    private:
        const Setup &setup_;
        std::set<std::string> taken_{"0", "gnd", "gnd!", "ground"};
        std::map<std::pair<std::string, double>, std::string> supplies_;
        std::set<std::string> saved_;
        std::string supply_text_, body_, measures_;
        int elements_ = 0;
    };

    /// @brief A number as SPICE and Tcl read it: as short as it can be without
    /// losing anything a measurement would show (9 digits).
    std::string number(double value);

    /// @brief A deck's text with another value for a parameter of it; empty when it has none of that name.
    std::optional<std::string> with_parameter(std::string_view text, std::string_view name, double value);
}
