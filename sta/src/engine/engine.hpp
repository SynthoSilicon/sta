#pragma once
// The timing engine of one session (§3.3). Reached only through
// SessionHolder in the extension's data<T>(); internally synchronized.

#include "incremental/change_tracker.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <memory>
#include <shared_mutex>

namespace sta
{
    class Engine
    {
    public:
        Engine() = default;
        Engine(const Engine &) = delete;
        Engine &operator=(const Engine &) = delete;

        /// @brief Called by the mutation listener: records the change, never
        /// updates timing.
        void note_changes(const le::ext::MutationEvent &event) { changes_.note(event); }
        incremental::ChangeTracker &changes() { return changes_; }
        /// @brief The session's diagnostics (plan §4.5); thread-safe.
        util::MessageLog &messages() { return messages_; }
        /// @brief Runs the engine's parallel work (plan §4.3).
        util::Executor &executor() { return executor_; }
        /// @brief Sizes the executor from Layout Engine's `max_concurrency`;
        /// called at the start of each update, with the update's view.
        void sync_concurrency(const le::ReadView &view) { executor_.set_concurrency(view.max_concurrency()); }

    private:
        // Queries take it shared, updates exclusive. Compiled inputs and
        // results (§3.3) are added by later issues.
        mutable std::shared_mutex mutex_;
        incremental::ChangeTracker changes_;
        util::MessageLog messages_;
        util::Executor executor_;
    };

    /// @brief data<T>() slot holding the session's engine. Always used
    /// through with_data<SessionHolder>().
    struct SessionHolder
    {
        std::shared_ptr<Engine> engine;
    };

    /// @brief The session's engine, created on first use.
    std::shared_ptr<Engine> engine(le::ext::ExtensionContext &ctx);
    /// @brief The session's engine, or null if none was created yet.
    std::shared_ptr<Engine> existing_engine(le::ext::ExtensionContext &ctx);
}
