#pragma once
// sta_write_spice_decks, sta_run_spice_correlation, sta_read_spice_correlation
// (plan §5.16.7) and sta_run_spice_library_check (§5.16.9): from stored paths to decks, and from what the simulator measured to
// StaCorrelationRun objects.

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::results
{
    /// @brief Writes the decks of stored paths into a directory. Timing has to be as it
    /// was when they were stored (STA-SPC-018). Says how many (STA-SPC-019), and why some
    /// couldn't be made (STA-SPC-020), in the engine's messages. Takes its own views.
    Result<void> write_spice_decks(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args);

    /// @brief Simulates a directory's decks, writes results.tcl beside them and makes the
    /// run's objects in place of those of an earlier run there. Holds no lock while the
    /// simulator runs. A deck that fails doesn't stop the others (STA-SPC-021 says how many).
    Result<le::StaCorrelationRunId> run_spice_correlation(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args);

    /// @brief Writes decks of library cells on their own into a directory, then does as
    /// run_spice_correlation(). Needs no design. With voltages between those of the libraries
    /// it also stores the voltage model that the errors of interpolation make (plan §5.11.6;
    /// STA-UPF-027 says which, or why there is none).
    Result<le::StaCorrelationRunId> run_spice_library_check(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args);

    /// @brief Makes the objects again from a directory's files, such as in another session.
    Result<le::StaCorrelationRunId> read_spice_correlation(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args);
}
