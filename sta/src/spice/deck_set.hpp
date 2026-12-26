#pragma once
// The decks of some timing paths, and the files they are written to (plan §5.16.3):
// one .sp for each deck, and manifest.tcl, which says what each one measures.

#include "engine/engine.hpp"
#include "search/paths.hpp"
#include "spice/decks.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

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
    };

    struct NamedDeck
    {
        /// @brief The file's name without its .sp: `p<path>_s<stage>`, `p<path>_path`,
        /// `p<path>_clock` or `p<path>_constraint`, counted from 1.
        std::string name;
        Result<Deck> deck;
    };

    /// @brief One path's.
    struct PathDecks
    {
        std::string scenario;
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
    /// setup, or its cell netlists.
    Result<std::vector<PathDecks>> path_decks(Engine &engine, const le::ReadView &view, le::StaSpiceSetupId setup, le::StaScenarioId scenario,
                                              std::span<const search::TimingPath> paths, const DeckTypes &types, const DeckOptions &options, int first = 1);

    /// @brief manifest.tcl's text: a `sta_spice_deck` command for each deck, times in
    /// seconds; those that couldn't be made have -error in place of -measures.
    std::string manifest(std::span<const PathDecks> paths);

    /// @brief Writes them all into `directory`, made if need be; files of the same
    /// names are replaced. STA-SPC-014 when one can't be written.
    Result<void> write_decks(const std::string &directory, std::span<const PathDecks> paths);
}
