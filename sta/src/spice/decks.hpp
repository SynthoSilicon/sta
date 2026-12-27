#pragma once
// SPICE decks that measure what STA calculated (plan §5.16.2, §5.16.3): one stage
// (a cell's arc and the net it drives), a whole path, a clock's way to a register, a
// register's setup or hold time, or one library cell at a slew and a load.
//
// The values to compare with are nominal: worked out again along the deck's own cells
// from the slew it starts with, without derates or crosstalk, so that a difference is
// one between the models and not between worst cases.

#include "delaycalc/delay_calc.hpp"
#include "search/mode_arcs.hpp"
#include "search/paths.hpp"
#include "spice/cell_logic.hpp"
#include "spice/cell_netlists.hpp"
#include "spice/constraint.hpp"
#include "spice/setup.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::spice
{
    enum class DeckType
    {
        stage, ///< an arc and the net it drives, or an input port's net
        path,  ///< a path, from its startpoint or its clock's source
        clock, ///< the capturing clock's way to the endpoint's clock pin
        constraint, ///< the endpoint's setup, hold, recovery or removal
        arc,   ///< a library cell on its own
    };
    std::string_view to_string(DeckType type);

    /// @brief One value a deck measures, under `name` in the simulator's results.
    struct Quantity
    {
        enum class Kind
        {
            delay,   ///< from `from`'s delay threshold to `to`'s
            slew,    ///< between the slew thresholds of `to`'s library, not scaled by its derate
            arrival, ///< a delay from the deck's first pin
            margin,  ///< the least time from `from` to `to` that a check passes with, found by many simulations
        };
        Kind kind = Kind::delay;
        /// @brief `d_<n>`, `s_<n>` or `a_<n>`; `t_pair` for a margin.
        std::string name;
        std::string from, to;
        bool from_rise = false, to_rise = false;
        /// @brief STA's, in seconds.
        double value = 0;
        bool operator==(const Quantity &) const = default;
    };
    std::string_view to_string(Quantity::Kind kind);

    /// @brief Where in a library's tables a deck of one of its cells is. Slews are as the
    /// tables have them, in seconds.
    struct LibraryPoint
    {
        std::string library, cell;
        std::string when; ///< the arc's
        /// @brief The input's; for a check the constrained pin's.
        double slew = 0;
        std::optional<double> related_slew; ///< a check's
        double load = 0;                    ///< in farads
        bool operator==(const LibraryPoint &) const = default;
    };

    struct Deck
    {
        DeckType type = DeckType::stage;
        std::string text;
        std::vector<Quantity> quantities;
        /// @brief How to find a constraint deck's margin.
        std::optional<ConstraintDeck> constraint;
    };

    struct DeckOptions
    {
        /// @brief A net's other loads are cells; else their pins' capacitances.
        bool load_cells = true;
        /// @brief A path starts at its clock's source, through the clock's cells; else at
        /// the register's clock pin. One that starts at a latch's data pin always starts there.
        bool clock_tree = false;
    };

    /// @brief What decks of one scenario are made from. Everything is kept by the caller.
    struct DeckInputs
    {
        const le::Root &root;
        const Setup &setup;
        const CellNetlists &netlists;
        le::StaCornerId corner;
        std::string scenario;
        const delaycalc::DelayCalc &delays;
        const parasitics::ParasiticCache &parasitics;
        const search::ModeArcs &arcs;
        DeckOptions options;
    };

    class DeckWriter
    {
    public:
        explicit DeckWriter(DeckInputs inputs) : in_(std::move(inputs)) {}

        /// @brief One deck for each arc of the path with the net it drives, first to
        /// last; a path from an input port has one for its net first. Each starts with
        /// STA's worst slew there. An error in place of one that can't be made: an arc
        /// that can't switch (STA-SPC-009, -010), or a cell without a netlist or
        /// supply voltage (STA-SPC-012, -013).
        std::vector<Result<Deck>> stages(const search::TimingPath &path);
        /// @brief The path in one deck. Also STA-SPC-011.
        Result<Deck> path(const search::TimingPath &path);
        /// @brief The capturing clock's way; for a path that has one of two points or more.
        Result<Deck> capture_clock(const search::TimingPath &path);

        /// @brief The endpoint's cell, with the path's last stage and its net driving the pin
        /// that is checked. Its clock comes as a ramp at the clock pin with STA's slew, or
        /// with `clock_tree` through the clock's cells. Either way what is simulated starts
        /// at the output of a cell that doesn't just follow its input, such as a register. STA-SPC-010 for an endpoint without a check in the
        /// library, and where the data and the clock share a cell or a net there.
        Result<Deck> constraint(const search::TimingPath &path);

    private:
        friend class PathDeck;
        DeckInputs in_;
        std::map<const liberty::CompiledCell *, Result<CellLogic>> logic_;
        const Result<CellLogic> &logic(const liberty::CompiledCell &cell);
    };

    /// @brief A library cell's arc at one point of its tables. The supplies have the
    /// corner's voltages, which for the library's own are those of a corner without any.
    struct ArcPoint
    {
        const liberty::CompiledLibrary &library;
        const liberty::CompiledCell &cell;
        const liberty::CompiledArc &arc;
        bool from_rise = false, to_rise = false;
        /// @brief The input's canonical slew, and the output's load.
        double slew = 0;
        double load = 0;
    };
    Result<Deck> arc_deck(const le::Root &root, const Setup &setup, const CellNetlists &netlists, le::StaCornerId corner, const ArcPoint &point);
}
