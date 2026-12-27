#pragma once
// SPICE decks on disk (plan §5.16.7): what a directory's manifest.tcl says of them, a
// run of the simulator over them, and results.tcl, which keeps what it measured.

#include "spice/constraint.hpp"
#include "spice/decks.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <cmath>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::spice
{
    /// @brief One deck of a manifest.
    struct ListedDeck
    {
        std::string file; ///< in the manifest's directory
        std::string type; ///< empty for one that couldn't be made
        std::string setup, simulator, scenario;
        bool late = true; ///< of a setup path, else a hold path
        std::string startpoint, endpoint;
        bool start_rise = false, end_rise = false;
        double slack = 0;
        /// @brief Of a library cell on its own, which has none of the path's above, from `scenario` on.
        std::optional<LibraryPoint> point;
        std::vector<Quantity> quantities;
        /// @brief How to find a constraint deck's margin. Its text is in the file.
        std::optional<ConstraintDeck> search;
        /// @brief Why it couldn't be made.
        std::string error;
        /// @brief Of a glitch, which has none of the path's above but the scenario.
        std::optional<GlitchPoint> glitch = std::nullopt;
    };

    /// @brief One value that was measured, or wasn't.
    struct SpiceResult
    {
        std::string deck;
        Quantity quantity; ///< with STA's value
        std::optional<double> value;
        std::optional<double> slack; ///< a path's, with the margin found
        std::string message;         ///< why there is no value

        /// @brief STA's value less the simulator's; empty without one.
        std::optional<double> error() const { return value ? std::optional(quantity.value - *value) : std::nullopt; }
        /// @brief That as a fraction of the simulator's. Empty for a margin too, which may
        /// be near 0, and says nothing about the pins' delay.
        std::optional<double> relative_error() const
        {
            return value && *value != 0 && quantity.kind != Quantity::Kind::margin ? std::optional(*error() / std::abs(*value)) : std::nullopt;
        }
        bool operator==(const SpiceResult &) const = default;
    };

    /// @brief A manifest's decks. The file is Tcl, but only its own command is read and
    /// nothing in it is run. STA-SPC-017 for anything else.
    Result<std::vector<ListedDeck>> parse_manifest(std::string_view text);
    /// @brief The same for results.tcl.
    Result<std::vector<SpiceResult>> parse_spice_results(std::string_view text);
    std::string spice_results(std::span<const SpiceResult> results);

    /// @brief `directory`'s manifest.tcl and results.tcl. STA-SPC-017 when there is none.
    Result<std::vector<ListedDeck>> read_manifest(const std::string &directory);
    Result<std::vector<SpiceResult>> read_spice_results(const std::string &directory);
    /// @brief STA-SPC-017 when a result isn't one of the decks', which were written anew.
    Result<void> check_results(std::span<const ListedDeck> decks, std::span<const SpiceResult> results);
    /// @brief STA-SPC-014 when it can't be written.
    Result<void> write_spice_results(const std::string &directory, std::span<const SpiceResult> results);

    /// @brief What a run needs of a setup.
    struct Simulator
    {
        le::StaSpiceSimulator kind{};
        std::vector<std::string> command;
        double time_limit = 600;
    };

    /// @brief STA-SPC-003 when the setup has no command and its simulator has no default one.
    Result<Simulator> simulator_of(const le::Root &root, le::StaSpiceSetupId setup);

    /// @brief Simulates the decks, at most `at_once` (1 or more) together, and gives every
    /// value of each in the manifest's order. A deck that fails has the reason with each
    /// of its values; the others go on. A glitch's is simulated a second time, as
    /// `<deck>_half.sp`, for its width at half of the height that the first found.
    std::vector<SpiceResult> simulate_decks(const std::string &directory, std::span<const ListedDeck> decks, const Simulator &simulator, std::size_t at_once);
}
