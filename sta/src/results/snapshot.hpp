#pragma once
// sta_run: brings timing up to date and stores what it found, as a
// StaSnapshot (plan §3.5.2, §5.8.10).

#include "engine/engine.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>

namespace sta::results
{
    /// @brief sta_run with its arguments (without its name; COMMANDS.md
    /// lists them). There has to be an active scenario. Says what it timed
    /// (STA-SRC-018, -025, -033) in the engine's messages, then makes the snapshot and deletes the ones
    /// that the option result_retention doesn't keep: nothing of it can be undone. Gives
    /// the snapshot, or an invalid id when none is to be kept. Takes its own views.
    Result<le::StaSnapshotId> run(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args);

    /// @brief Whether a change since may have made the snapshot's timing another, or
    /// another design is the one to time now. Works nothing out.
    bool stale(Engine &engine, const le::ReadView &view, const le::StaSnapshotData &snapshot);

    /// @brief `.stale` of snapshots, their paths, clock checks and glitches.
    void register_properties(le::ext::Registry &registry);
}
