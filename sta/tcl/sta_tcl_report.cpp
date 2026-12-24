// SWIG-facing C functions for the timing reports (plan §5.13).

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "model/scenario.hpp"
#include "report/delay_calculation.hpp"
#include "sta_tcl_common.hpp"

#include <format>
#include <string>
#include <variant>

namespace
{
    // The flat pin a token (pin:u1/A, port:in) or a bare full name names.
    sta::Result<sta::netlist::Index> flat_pin(const le::ReadView &view, const sta::netlist::FlatNetlist &netlist, const std::string &word)
    {
        sta::netlist::Index found = sta::netlist::none;
        if (word.find(':') != std::string::npos)
        {
            auto resolved = view.resolve_occurrence_token(word);
            if (!resolved)
                return sta::fail("STA-DLY-008", resolved.error());
            if (const auto *pin = std::get_if<le::PinId>(&resolved->id))
                found = netlist.pin({*pin, resolved->occurrence});
            else if (const auto *port = std::get_if<le::PortId>(&resolved->id))
                found = netlist.port(*port);
        }
        else
            found = netlist.find_pin(word);
        if (found == sta::netlist::none)
            return sta::fail("STA-DLY-008", std::format("{} isn't a leaf pin or top port of the linked design", word));
        return found;
    }

    // The scenario named (a name or token), else the current one, else the
    // first active one.
    sta::Result<le::StaScenarioId> scenario_of(const le::ReadView &view, std::string name)
    {
        const le::Root &root = view.root();
        if (name.empty())
        {
            if (const le::StaScenarioId current = view.current_sta_scenario(); root.get_sta_scenario(current))
                return current;
            const auto active = sta::model::active_scenarios(root);
            if (active.empty())
                return sta::fail("STA-SCN-009", "no scenario is active: use sta_set_active_scenarios");
            return active.front();
        }
        constexpr std::string_view prefix = "sta_scenario:";
        if (name.starts_with(prefix))
            name.erase(0, prefix.size());
        if (const auto found = sta::model::find_scenario(root, name))
            return *found;
        return sta::fail("STA-SCN-005", std::format("no scenario named {}", name));
    }
}

int sta_report_delay_calculation_cmd(const char *from, const char *to, const char *scenario, int min)
{
    le::ext::ExtensionContext ctx = sta::tcl::context();
    auto engine = sta::engine(ctx);
    bool none = false;
    {
        le::ext::ReadView view = ctx.read();
        none = sta::model::scenarios(view.root()).empty();
    }
    if (none)
    {
        le::ext::WriteView view = ctx.write("sta_report_delay_calculation");
        if (auto made = sta::model::ensure_scenarios(view); !made)
        {
            view.fail();
            return sta::tcl::error(ctx, sta::model::describe(made.error()));
        }
    }
    sta::Result<std::string> text;
    {
        le::ext::ReadView view = ctx.read();
        engine->sync_concurrency(view);
        text = [&]() -> sta::Result<std::string>
        {
            const auto id = scenario_of(view, scenario);
            if (!id)
                return std::unexpected(id.error());
            const auto delays = engine->delay_calc(view, *id);
            if (!delays)
                return std::unexpected(delays.error());
            const sta::netlist::FlatNetlist &netlist = (*delays)->graph().netlist();
            const auto u = flat_pin(view, netlist, from), v = flat_pin(view, netlist, to);
            if (!u)
                return std::unexpected(u.error());
            if (!v)
                return std::unexpected(v.error());
            auto crosstalk = engine->crosstalk_details(view, *id);
            if (!crosstalk)
                return std::unexpected(crosstalk.error());
            auto body = sta::report::delay_calculation(
                **delays, *u, *v,
                {.min_max = min ? sta::delaycalc::early : sta::delaycalc::late,
                 .units = view.user_units(),
                 .digits = sta::model::options(view.root()).report_significant_digits + 3,
                 .crosstalk = std::move(*crosstalk)});
            if (!body)
                return body;
            return std::format("Delay calculation from {} to {}\nScenario {}, {} delays\n{}", netlist.pin_name(*u), netlist.pin_name(*v),
                               view.root().get_sta_scenario(*id)->name, min ? "min" : "max", *body);
        }();
    }
    if (!text)
        return sta::tcl::error(ctx, sta::model::describe(text.error()));
    sta::tcl::result(ctx, std::move(*text));
    return 0;
}
