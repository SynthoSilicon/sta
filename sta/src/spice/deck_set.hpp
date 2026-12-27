#pragma once
// The decks of some timing paths or glitches, and the files they are written to (plan §5.16.3):
// one .sp for each deck, and manifest.tcl, which says what each one measures.

#include "engine/engine.hpp"
#include "search/paths.hpp"
#include "spice/decks.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sta::spice
{
    struct DeckTypes
    {
        bool stage = true;
        bool path = true;
        /// @brief The capturing clock's way, for paths that have one.
        bool clock = false;
        /// @brief The endpoint's setup, hold, recovery or removal, for paths that end at one.
        bool constraint = false;
        /// @brief What the neighbours do to each stage, for a scenario with crosstalk.
        bool crosstalk = false;
        /// @brief Whether it is an error that a scenario has none.
        bool needs_crosstalk = false;
    };

    struct NamedDeck
    {
        /// @brief The file's name without its .sp: `p<path>_s<stage>`, `p<path>_path`,
        /// `p<path>_x<stage>`, `p<path>_clock` or `p<path>_constraint`, or `g<glitch>`,
        /// counted from 1.
        std::string name;
        Result<Deck> deck;
        /// @brief Of a library cell on its own (library_check.hpp); else of a path.
        std::optional<LibraryPoint> point = std::nullopt;
        /// @brief Of a glitch.
        std::optional<GlitchPoint> glitch = std::nullopt;
        /// @brief Of a library cell between two voltages: what linear interpolation gives for
        /// each of the deck's quantities, whose own value is by the logarithm. Not written.
        std::vector<double> linear = {};
    };

    /// @brief One path's; or one library cell's, which have a `point`, or one glitch's, which
    /// has a `glitch`: they leave what a path has empty, but for a glitch's scenario.
    struct PathDecks
    {
        std::string scenario;
        /// @brief The SPICE setup's name, and the simulator the decks are for.
        std::string spice_setup;
        le::StaSpiceSimulator simulator{};
        /// @brief Of a setup path, else a hold path.
        bool setup = true;
        std::string startpoint, endpoint;
        bool start_rise = false, end_rise = false;
        /// @brief STA's, with derates and crosstalk, in seconds.
        double slack = 0;
        /// @brief Those that couldn't be made say why.
        std::vector<NamedDeck> decks;
    };

    /// @brief Makes them, numbering the paths from `first`. The paths are of the
    /// scenario's timing under `view`. An error is one no deck could be made with: the
    /// setup, its cell netlists, or crosstalk that is needed and off (STA-SPC-018).
    Result<std::vector<PathDecks>> path_decks(Engine &engine, const le::ReadView &view, le::StaSpiceSetupId setup, le::StaScenarioId scenario,
                                              std::span<const search::TimingPath> paths, const DeckTypes &types, const DeckOptions &options, int first = 1);

    /// @brief A deck for each of some of the scenario's glitches, numbered from `first`; of
    /// several drivers of a net the one with the worst there is. STA-SPC-018 also for one that
    /// timing under `view` doesn't have.
    Result<std::vector<PathDecks>> glitch_decks(Engine &engine, const le::ReadView &view, le::StaSpiceSetupId setup, le::StaScenarioId scenario,
                                                std::span<const GlitchPoint> glitches, const DeckOptions &options, int first = 1);

    /// @brief manifest.tcl's text: a `sta_spice_deck` command for each deck, times in
    /// seconds; those that couldn't be made have -error in place of -measures.
    std::string manifest(std::span<const PathDecks> paths);

    /// @brief A shell script that runs the simulator on each deck in turn, for a farm or a
    /// look at a deck: `command` is the setup's. It doesn't look for margins: of those decks
    /// it runs the one try with ample margin.
    std::string run_script(std::span<const PathDecks> paths, const std::vector<std::string> &command);

    /// @brief Writes them all into `directory`, made if need be, with manifest.tcl and
    /// run_all.sh; files of the same names are replaced, and the results of earlier decks
    /// deleted. STA-SPC-014 when one can't be written.
    Result<void> write_decks(const std::string &directory, std::span<const PathDecks> paths, const std::vector<std::string> &command);
}
