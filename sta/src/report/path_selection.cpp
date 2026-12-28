#include "report/path_selection.hpp"

#include "report/common.hpp"
#include "search/pulses.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <string_view>

namespace sta::report
{
    using netlist::FlatNetlist;
    using netlist::Index;

    namespace
    {
        class Resolver
        {
        public:
            Resolver(const le::ext::ReadView &view, const FlatNetlist &netlist, std::set<le::StaModeId> modes)
                : view_(view), n_(netlist), modes_(std::move(modes))
            {
            }

            // `through`: nets rather than clocks.
            Result<Named> operator()(std::string_view flag, const std::vector<std::string> &words, bool through) const
            {
                Named out;
                out.rf = flag.starts_with("-rise") ? le::StaRiseFall::RISE : flag.starts_with("-fall") ? le::StaRiseFall::FALL : le::StaRiseFall::BOTH;
                if (words.empty())
                    return fail("STA-RPT-003", std::format("{} names no object", flag));
                for (const std::string &word : words)
                    if (auto ok = add(flag, word, through, out); !ok)
                        return std::unexpected(ok.error());
                return out;
            }

        private:
            const le::ext::ReadView &view_;
            const FlatNetlist &n_;
            std::set<le::StaModeId> modes_;

            static bool is_token(std::string_view word)
            {
                const std::size_t colon = word.find(':');
                return colon != std::string_view::npos && colon != 0 &&
                       std::ranges::all_of(word.substr(0, colon), [](char c) { return std::islower(static_cast<unsigned char>(c)) || c == '_'; });
            }

            Result<void> add(std::string_view flag, const std::string &word, bool through, Named &out) const
            {
                // A nested list ([list [get_ports a] [get_ports {b c}]]): its elements.
                if (word.find_first_of(" \t\n{") != std::string::npos)
                    if (auto inner = util::split_tcl_list(word); inner && (inner->size() != 1 || inner->front() != word))
                    {
                        for (const std::string &w : *inner)
                            if (auto ok = add(flag, w, through, out); !ok)
                                return ok;
                        return {};
                    }
                return is_token(word) ? token(flag, word, through, out) : name(flag, word, through, out);
            }

            Result<void> token(std::string_view flag, const std::string &word, bool through, Named &out) const
            {
                const auto resolved = view_.resolve_occurrence_token(word);
                if (!resolved)
                    return fail("STA-RPT-003", std::format("{}: {}", flag, resolved.error()));
                const le::ObjectId &id = resolved->id;
                const le::Occurrence &occurrence = resolved->occurrence;
                const auto missing = [&] { return fail("STA-RPT-003", std::format("{}: {} isn't in the timed design {}", flag, word, n_.top_name())); };
                if (const auto *clock = std::get_if<le::StaClockId>(&id); clock && !through)
                {
                    const le::StaClockData &data = *view_.root().get_sta_clock(*clock);
                    if (!modes_.contains(data.mode))
                        return fail("STA-RPT-003", std::format("{}: {} isn't a clock of a scenario reported here", flag, word));
                    out.mode_clocks.emplace_back(data.mode, data.name);
                    return {};
                }
                if (const auto *instance = std::get_if<le::InstanceId>(&id))
                {
                    if (const Index leaf = n_.instance({*instance, occurrence}); leaf != netlist::none)
                    {
                        out.targets.instances.push_back(leaf);
                        return {};
                    }
                    le::Occurrence path = occurrence;
                    path.path.push_back(*instance);
                    const Index hier = n_.hier_instance(path);
                    return hier == netlist::none || hier == 0 ? missing() : block(flag, hier, through, out);
                }
                if (const auto *pin = std::get_if<le::PinId>(&id))
                {
                    const Index leaf = n_.pin({*pin, occurrence});
                    if (leaf == netlist::none)
                    {
                        const bool hier = std::ranges::any_of(n_.hier_pins(), [&](const netlist::HierPin &p)
                                                              { return p.pin == *pin && n_.path(n_.hier_instances()[p.hier_instance].parent) == occurrence; });
                        return hier ? hier_pin(flag, word) : missing();
                    }
                    out.targets.pins.push_back(leaf);
                    return {};
                }
                if (const auto *port = std::get_if<le::PortId>(&id))
                {
                    const Index p = n_.port(*port);
                    if (p == netlist::none)
                        return missing();
                    out.targets.pins.push_back(p);
                    return {};
                }
                if (const auto *net = std::get_if<le::NetId>(&id); net && through)
                {
                    const Index flat = n_.net({*net, occurrence});
                    if (flat == netlist::none)
                        return missing();
                    out.targets.nets.push_back(flat);
                    return {};
                }
                return wrong(flag, std::format("{} isn't", word), through);
            }

            // In the order SDC looks names up in: clocks, ports, pins, cells, nets.
            Result<void> name(std::string_view flag, const std::string &word, bool through, Named &out) const
            {
                if (!through)
                    for (const le::StaModeId mode : modes_)
                        for (const le::StaClockId clock : view_.root().get_sta_mode_clocks(mode))
                            if (view_.root().get_sta_clock(clock)->name == word)
                            {
                                out.targets.clocks.push_back(word);
                                return {};
                            }
                if (const Index pin = n_.find_pin(word); pin != netlist::none)
                    out.targets.pins.push_back(pin);
                else if (n_.find_hier_pin(word) != netlist::none)
                    return hier_pin(flag, word);
                else if (const Index instance = n_.find_instance(word); instance != netlist::none)
                    out.targets.instances.push_back(instance);
                else if (const Index hier = n_.find_hier_instance(word); hier != netlist::none && hier != 0)
                    return block(flag, hier, through, out);
                else if (const Index net = through ? n_.find_net(word) : netlist::none; net != netlist::none)
                    out.targets.nets.push_back(net);
                else
                    return wrong(flag, std::format("nothing is named {} that is", word), through);
                return {};
            }

            static Result<void> wrong(std::string_view flag, const std::string &what, bool through)
            {
                return fail("STA-RPT-003", std::format("{}: {} a {}port, pin or cell{}", flag, what, through ? "" : "clock, ", through ? ", or a net" : ""));
            }
            static Result<void> hier_pin(std::string_view flag, const std::string &word)
            {
                return fail("STA-RPT-003", std::format("{}: {} is a hierarchical cell's pin, which timing doesn't stop at: name leaf pins or a net", flag, word));
            }

            // A hierarchical cell: from or to the leaf cells in it.
            Result<void> block(std::string_view flag, Index hier, bool through, Named &out) const
            {
                if (through)
                    return fail("STA-RPT-003", std::format("{}: {} is a hierarchical cell: name its leaf cells or pins", flag, n_.hier_instances()[hier].name));
                for (Index i = 0; i < n_.instances().size(); ++i)
                    for (Index h = n_.instances()[i].hier_parent; h != netlist::none; h = n_.hier_instances()[h].parent)
                        if (h == hier)
                        {
                            out.targets.instances.push_back(i);
                            break;
                        }
                return {};
            }
        };
    }

    void add_selection_flags(sdc::ArgSpec &spec)
    {
        using T = sdc::ArgType;
        for (const char *flag : {"-from", "-rise_from", "-fall_from", "-to", "-rise_to", "-fall_to"})
            spec.flags.push_back({.name = flag, .type = T::objects});
        for (const char *flag : {"-through", "-rise_through", "-fall_through"})
            spec.flags.push_back({.name = flag, .type = T::objects, .repeatable = true});
        for (const char *flag : {"-in_group", "-scenarios", "-check"})
            spec.flags.push_back({.name = flag, .type = T::list});
        for (const char *flag : {"-count", "-per_endpoint"})
            spec.flags.push_back({.name = flag, .type = T::integer});
        // In the report's units, which depend on -scenarios.
        spec.flags.push_back({.name = "-slack_below", .type = T::real});
        spec.flags.push_back({.name = "-distinct_routes", .type = T::flag});
        spec.flags.push_back({.name = "-path_recalc", .type = T::string});
        spec.exclusive.push_back({"-from", "-rise_from", "-fall_from"});
        spec.exclusive.push_back({"-to", "-rise_to", "-fall_to"});
    }

    Result<Checks> checks(const sdc::ParsedArgs &args, Checks fallback, CheckChoice choice)
    {
        using search::PulseKind;
        if (!args.has("-check"))
            return fallback;
        const auto read = [&](const auto &names) -> Result<Checks>
        {
            const auto chose = chosen(args, "-check", names);
            if (!chose)
                return std::unexpected(chose.error());
            const auto on = [&](std::size_t i) { return i < chose->size() && (*chose)[i]; };
            return Checks{.setup = on(0) || on(2),
                          .hold = on(1) || on(2),
                          .pulses = static_cast<std::uint8_t>((on(3) ? search::pulse_bit(PulseKind::high) | search::pulse_bit(PulseKind::low) : 0) |
                                                              (on(4) ? search::pulse_bit(PulseKind::period) : 0) | (on(5) ? search::pulse_bit(PulseKind::skew) : 0)),
                          .unconstrained = on(6)};
        };
        switch (choice)
        {
        case CheckChoice::paths:
            return read(std::array{"setup", "hold", "both"});
        case CheckChoice::clocks:
            return read(std::array{"setup", "hold", "both", "pulse_width", "period", "skew"});
        case CheckChoice::unconstrained:
            break;
        }
        return read(std::array{"setup", "hold", "both", "pulse_width", "period", "skew", "unconstrained"});
    }

    Result<le::StaPathRecalc> path_recalc(const sdc::ParsedArgs &args, const le::StaAnalysisData &options)
    {
        if (!args.has("-path_recalc"))
            return options.path_recalc;
        const std::string word = args.text("-path_recalc");
        if (word == "off")
            return le::StaPathRecalc::OFF;
        if (word == "listed")
            return le::StaPathRecalc::LISTED;
        if (word == "worst")
            return le::StaPathRecalc::WORST;
        return fail("STA-RPT-001", std::format("-path_recalc {}: expected one of off, listed, worst", word));
    }

    Result<void> set_recalc(search::PathQuery &query, le::StaPathRecalc recalc, const le::StaAnalysisData &options, Engine &engine, const le::ReadView &view, le::StaScenarioId scenario)
    {
        query.recalc = recalc == le::StaPathRecalc::OFF ? search::Recalc::off : recalc == le::StaPathRecalc::LISTED ? search::Recalc::listed : search::Recalc::worst;
        query.recalc_limit = static_cast<std::size_t>(options.path_recalc_limit);
        if (query.recalc == search::Recalc::off)
            return {};
        auto crosstalk = engine.path_crosstalk(view, scenario);
        if (!crosstalk)
            return fail(crosstalk.error().id, std::format("scenario {}: {}", view.root().get_sta_scenario(scenario)->name, crosstalk.error().text));
        query.crosstalk = std::move(*crosstalk);
        return {};
    }

    Result<Named> name_objects(const le::ext::ReadView &view, const FlatNetlist &netlist, std::span<const le::StaScenarioId> scenarios, std::string_view flag,
                               const std::vector<std::string> &words, bool through)
    {
        std::set<le::StaModeId> modes;
        for (const le::StaScenarioId id : scenarios)
            modes.insert(view.root().get_sta_scenario(id)->mode);
        return Resolver(view, netlist, std::move(modes))(flag, words, through);
    }

    Result<PathSelection> PathSelection::of(const le::ext::ReadView &view, const FlatNetlist &netlist, std::span<const le::StaScenarioId> scenarios,
                                             const sdc::ParsedArgs &args)
    {
        std::set<le::StaModeId> modes;
        for (const le::StaScenarioId id : scenarios)
            modes.insert(view.root().get_sta_scenario(id)->mode);
        const Resolver resolve(view, netlist, std::move(modes));
        PathSelection out;
        for (const auto &[flag, value] : args.all_of({"-from", "-rise_from", "-fall_from", "-through", "-rise_through", "-fall_through", "-to", "-rise_to", "-fall_to"}))
        {
            const bool is_through = flag.ends_with("through");
            auto named = resolve(flag, value->list, is_through);
            if (!named)
                return std::unexpected(named.error());
            if (is_through)
                out.through_.push_back(std::move(*named));
            else
                (flag.ends_with("from") ? out.from_ : out.to_) = std::move(*named);
        }
        for (std::string name : args.list("-in_group"))
            out.groups_.insert(std::move(name));
        if (args.has("-in_group") && out.groups_.empty())
            return fail("STA-RPT-001", "-in_group is empty");
        return out;
    }

    Result<void> PathSelection::check_groups(std::span<const std::shared_ptr<const search::Slacks>> scenarios) const
    {
        for (const std::string &name : groups_)
            if (std::ranges::none_of(scenarios, [&](const auto &slacks)
                                     {
                                         for (int g = 0; g < slacks->group_count(); ++g)
                                             if (slacks->group_name(g) == name)
                                                 return true;
                                         return false;
                                     }))
                return fail("STA-RPT-004", std::format("-in_group: there is no path group {}", name));
        return {};
    }

    bool PathSelection::narrow(search::PathQuery &query, const search::Slacks &slacks, le::StaModeId mode) const
    {
        const search::ClockNetwork &network = slacks.arrivals().clocks().network();
        if (from_)
            query.from = from_->in(network, mode);
        if (to_)
            query.to = to_->in(network, mode);
        for (const Named &t : through_)
            query.through.push_back(t.in(network, mode));
        for (int g = 0; g < slacks.group_count(); ++g)
            if (groups_.contains(slacks.group_name(g)))
                query.groups.push_back(g);
        return groups_.empty() || !query.groups.empty();
    }
}
