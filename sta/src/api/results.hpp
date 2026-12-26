#pragma once
// What is behind the public API's TimingResults, and who is told of new ones.

#include "engine/engine.hpp"
#include "search/slacks.hpp"
#include "sta/timing.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace sta
{
    struct TimingResults::Data
    {
        std::uint64_t version = 0;
        /// @brief Every scenario's is of this one: their graphs have the same vertices.
        std::shared_ptr<const netlist::FlatNetlist> netlist;
        std::vector<le::StaScenarioId> scenarios;
        /// @brief Beside `scenarios`.
        std::vector<std::shared_ptr<const search::Slacks>> slacks;

        const search::Slacks *of(le::StaScenarioId scenario) const;
    };
}

namespace sta::api
{
    /// @brief These scenarios' timing, brought up to date with the view.
    Result<TimingResults::Data> work_out(Engine &engine, const le::ReadView &view, std::vector<le::StaScenarioId> scenarios);

    /// @brief Calls the listeners (Timing::on_update()) that haven't been given this timing yet, unless
    /// this thread is just doing so. Call it without a view open or a lock held.
    void tell(le::ext::ExtensionContext &ctx, const TimingResults::Data &timing);
}
