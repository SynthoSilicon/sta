#include "report/request.hpp"

#include "model/analysis.hpp"
#include "report/table.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace sta::report
{
    using util::Quantity;

    std::string Request::value(double x, Quantity quantity) const { return x == x ? number(x / units.scale(quantity), digits) : "-"; }

    bool Request::wants(const std::string &clock, le::StaModeId mode) const
    {
        return !clocks || std::ranges::find(clocks->targets.clocks, clock) != clocks->targets.clocks.end() ||
               std::ranges::find(clocks->mode_clocks, std::pair(mode, clock)) != clocks->mode_clocks.end();
    }

    std::vector<le::StaModeId> Request::modes(const le::Root &root) const
    {
        std::vector<le::StaModeId> out;
        for (const le::StaScenarioId id : scenarios)
            if (const le::StaModeId mode = root.get_sta_scenario(id)->mode; std::ranges::find(out, mode) == out.end())
                out.push_back(mode);
        return out;
    }

    le::StaScenarioId Request::scenario_of(const le::Root &root, le::StaModeId mode) const
    {
        return *std::ranges::find_if(scenarios, [&](le::StaScenarioId id) { return root.get_sta_scenario(id)->mode == mode; });
    }

    std::string Request::header(const std::string &command, std::span<const std::string> given, const std::string &date) const
    {
        return header(command, given, date, std::format("times in {}", units.name(Quantity::time)));
    }
    std::string Request::header(const std::string &command, std::span<const std::string> given, const std::string &date, const std::string &shown) const
    {
        return report::header(command, given, netlist->top_name(), names, shown, date) + "\n";
    }

    sdc::ArgSpec request_spec(std::initializer_list<sdc::FlagSpec> more, std::initializer_list<sdc::PositionalSpec> positionals, bool digits)
    {
        sdc::ArgSpec s;
        s.flags.push_back({.name = "-scenarios", .type = sdc::ArgType::list});
        if (digits)
            s.flags.push_back({.name = "-digits", .type = sdc::ArgType::integer});
        s.flags.insert(s.flags.end(), more);
        s.positionals = positionals;
        return s;
    }

    Result<Request> request(Engine &engine, const le::ext::ReadView &view, const sdc::ArgSpec &spec, const std::string &command, std::span<const std::string> args)
    {
        const le::Root &root = view.root();
        auto parsed = parse(spec, command, args);
        if (!parsed)
            return std::unexpected(parsed.error());
        const auto decimals = digits(*parsed, model::options(root));
        if (!decimals)
            return std::unexpected(decimals.error());
        auto ids = report::scenarios(root, *parsed);
        if (!ids)
            return std::unexpected(ids.error());
        auto netlist = engine.netlist(view);
        if (!netlist)
            return std::unexpected(netlist.error());
        Request out{.args = std::move(*parsed), .digits = *decimals, .scenarios = std::move(*ids), .netlist = std::move(*netlist)};
        for (const le::StaScenarioId id : out.scenarios)
            out.names.push_back(root.get_sta_scenario(id)->name);
        out.units = shown_units(view, out.scenarios, {Quantity::time, Quantity::capacitance, Quantity::resistance});
        if (out.args.has("-clocks"))
        {
            auto named = name_objects(view, *out.netlist, out.scenarios, "-clocks", out.args.list("-clocks"), false);
            if (!named)
                return std::unexpected(named.error());
            if (!named->targets.pins.empty() || !named->targets.instances.empty())
                return fail("STA-RPT-003", "-clocks: name clocks only");
            out.clocks = std::move(*named);
        }
        return out;
    }

    std::string few(const std::vector<std::string> &names)
    {
        constexpr std::size_t most = 3;
        if (names.size() <= most + 1)
            return joined(names);
        return joined(std::span(names).first(most)) + std::format(" and {} more", names.size() - most);
    }
}
