#pragma once
// What the decks have in common: a circuit with cells on their corner's supplies, and
// the waveforms that drive it (plan §5.16.3).

#include "delaycalc/nldm.hpp"
#include <le/liberty.hpp>
#include "spice/cell_logic.hpp"
#include "spice/cell_netlists.hpp"
#include "spice/circuit.hpp"
#include "spice/setup.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace sta::spice
{
    struct Rail
    {
        std::string net;
        double volts = 0;
    };
    /// @brief A signal's levels.
    struct Swing
    {
        Rail low, high;
        double at(double fraction) const { return low.volts + fraction * (high.volts - low.volts); }
        const Rail &rail(bool level) const { return level ? high : low; }
    };

    /// @brief A cell with its .subckt.
    struct Netlisted
    {
        const le::liberty::CompiledCell *cell = nullptr;
        const le::liberty::CompiledLibrary *library = nullptr;
        const Subckt *subckt = nullptr;
        std::vector<CellPort> ports;
        /// @brief By pg_pin, the design's supply it is on, where that and its voltage are known.
        std::vector<std::optional<Rail>> rails = {};
    };

    /// @brief The supplies of a corner's cells, or with no corner (an invalid id) as the library
    /// has them, but for the setup's own voltages. STA-SPC-013 for one that nothing gives a
    /// voltage.
    class Supplies
    {
    public:
        Supplies(const le::Root &root, const Setup &setup, le::StaCornerId corner);

        /// @brief A pg_pin's: the design's supply it is on; else the corner's voltage for the supply or for the pin, by name;
        /// then the corner's own, for what has the library's nominal voltage; then the
        /// library's.
        Result<Rail> of(const Netlisted &c, int pg_pin) const;
        /// @brief One the library doesn't have as a pg_pin.
        Result<Rail> of(const le::liberty::CompiledCell &cell, const le::liberty::CompiledLibrary &library, const std::string &net) const;
        Result<Swing> swing(const Netlisted &c, int pin) const;

    private:
        const le::StaCornerData *corner_; // null for none
        std::map<std::string, double, std::less<>> given_;
        std::optional<double> nominal_; // for what has the library's nominal voltage

        std::optional<double> scaled(std::optional<double> volts, const le::liberty::CompiledLibrary &library) const;
        std::unexpected<Error> unknown(const le::liberty::CompiledCell &cell, const std::string &net) const;
    };

    /// @brief The circuit and the supplies of its cells.
    class Bench
    {
    public:
        Bench(const le::Root &root, const Setup &setup, const CellNetlists &netlists, le::StaCornerId corner)
            : circuit(setup), setup_(setup), netlists_(netlists), supplies_(root, setup, corner)
        {
        }

        Circuit circuit;

        /// @brief STA-SPC-012 for a cell without a netlist.
        Result<Netlisted> find(const le::liberty::CompiledCell &cell, const le::liberty::CompiledLibrary &library) const;
        Result<Swing> swing(const Netlisted &c, int pin) const { return supplies_.swing(c, pin); }
        std::string rail(const Rail &r) { return circuit.supply(r.net, r.volts); }

        /// @brief `nodes`: by the cell's pin index; a pin without one is tied to `levels`,
        /// or left open where that is empty.
        Result<void> place(const Netlisted &c, const std::string &name, std::vector<std::string> nodes, std::span<const Bit> levels);

    private:
        const Setup &setup_;
        const CellNetlists &netlists_;
        Supplies supplies_;
    };

    /// @brief A transition: the part of it done, and when.
    using Shape = std::vector<std::pair<double, double>>;
    Shape ramp(double slew);
    /// @brief When `fraction` of it is done.
    double when(const Shape &shape, double fraction);
    /// @brief The waveform an input was characterized with, where its library says so,
    /// made to have this canonical slew; else a ramp.
    Shape driver_shape(const le::liberty::CompiledLibrary &library, const delaycalc::Thresholds &thresholds, const le::liberty::CompiledPin &pin, int rf, double slew);

    /// @brief Where a simulation wanted until `wanted` ends: up to two steps later, but
    /// not a whole number of tenths of a step after `corner`, the last corner of its
    /// sources. ngspice may land beside such an end by a rounding error and give up with
    /// "timestep too small".
    double run_end(double wanted, double corner, double step);
}
