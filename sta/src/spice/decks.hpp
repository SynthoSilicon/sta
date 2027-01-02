#pragma once
// SPICE decks that measure what STA calculated (plan §5.16.2, §5.16.3): one stage
// (a cell's arc and the net it drives), a whole path, a clock's way to a register, a
// register's setup or hold time, one library cell at a slew and a load, or what a net's
// neighbours do to it (plan §5.16.6).
//
// The values to compare with are nominal: worked out again along the deck's own cells
// from the slew it starts with, without derates or crosstalk, so that a difference is
// one between the models and not between worst cases. Only the decks of crosstalk and
// glitches have neighbours that switch.

#include "delaycalc/delay_calc.hpp"
#include "engine/engine.hpp"
#include "search/mode_arcs.hpp"
#include "search/paths.hpp"
#include "spice/cell_logic.hpp"
#include "spice/cell_netlists.hpp"
#include "spice/constraint.hpp"
#include "spice/setup.hpp"
#include "upf/voltages.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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
        crosstalk, ///< a stage twice: its neighbours still, and switching at STA's worst times
        glitch,    ///< a net that is held, with its neighbours switching at STA's worst times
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
            crosstalk, ///< what the neighbours add to the delay to `to`; negative for less
            height,    ///< a glitch's at `to`, from the net's level: in volts
            width,     ///< how long a glitch is above half its height
        };
        Kind kind = Kind::delay;
        /// @brief `d_<n>`, `s_<n>`, `a_<n>`, `x_<n>`, `v_<n>` or `w_<n>`; `t_pair` for a margin.
        std::string name;
        std::string from, to;
        bool from_rise = false, to_rise = false;
        /// @brief STA's, in seconds or volts.
        double value = 0;
        bool operator==(const Quantity &) const = default;
    };
    std::string_view to_string(Quantity::Kind kind);
    inline constexpr std::array quantity_kinds{Quantity::Kind::delay,  Quantity::Kind::slew,      Quantity::Kind::arrival, Quantity::Kind::margin,
                                               Quantity::Kind::crosstalk, Quantity::Kind::height, Quantity::Kind::width};
    /// @brief Whether values of this kind are voltages; else they are times.
    inline bool in_volts(Quantity::Kind kind) { return kind == Quantity::Kind::height; }

    /// @brief A glitch deck's parameter: the level its width is measured at. It is half of
    /// STA's height until the deck was simulated once.
    inline constexpr std::string_view half_height = "sta_half_height";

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
        /// @brief For a cell between the voltages of two libraries: the one of the higher
        /// voltage (`library` has the lower one, and the tables that slews and load are from),
        /// and the voltage.
        std::string library_above;
        std::optional<double> volts;
        bool operator==(const LibraryPoint &) const = default;
    };

    /// @brief The glitch a deck is of.
    struct GlitchPoint
    {
        std::string net, receiver;
        le::StaGlitchType type{};
        bool operator==(const GlitchPoint &) const = default;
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
        /// @brief Which supply each pin has, its voltage in the scenario, and which the mode's
        /// power state has off; null where that isn't known.
        const power::Supplies *supplies = nullptr;
        std::span<const power::SupplyVoltage> volts = {};
        const power::PowerState *state = nullptr;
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

        /// @brief What the neighbours do to each stage of the path, by the stage's number as
        /// stages() counts them from 1; only of those with a neighbour that `behind` (what
        /// is behind a net edge's delta) lets switch then. The neighbours are ramps as STA
        /// has them, at the times it found to be worst. STA-SPC-010 also for the net of an
        /// input port, which nothing but STA's own ramp drives.
        std::vector<std::pair<int, Result<Deck>>> crosstalk(const search::TimingPath &path, const Engine::CrosstalkDetails &behind);
        /// @brief A glitch: the net's driver holds it, having switched to that level through
        /// the arc that is weakest by the library, and its neighbours switch at the worst
        /// times. STA-SPC-010 for a driver without an arc to that level.
        Result<Deck> glitch(const si::GlitchDetail &detail);

    private:
        friend class PathDeck;
        DeckInputs in_;
        std::map<const le::liberty::CompiledCell *, Result<CellLogic>> logic_;
        const Result<CellLogic> &logic(const le::liberty::CompiledCell &cell);
    };

    /// @brief A library cell's arc at one point of its tables. The supplies have the
    /// corner's voltages, which for the library's own are those of a corner without any.
    struct ArcPoint
    {
        const le::liberty::CompiledLibrary &library;
        const le::liberty::CompiledCell &cell;
        const le::liberty::CompiledArc &arc;
        bool from_rise = false, to_rise = false;
        /// @brief The input's canonical slew, and the output's load.
        double slew = 0;
        double load = 0;
    };
    Result<Deck> arc_deck(const le::Root &root, const Setup &setup, const CellNetlists &netlists, le::StaCornerId corner, const ArcPoint &point);
}
