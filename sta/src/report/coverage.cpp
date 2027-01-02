#include "report/coverage.hpp"

#include "model/analysis.hpp"
#include "report/constraints.hpp"
#include "report/request.hpp"
#include "report/table.hpp"
#include "search/coverage.hpp"

#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

namespace sta::report
{
    namespace
    {
        using netlist::Index;
        using search::Cause;
        using search::Covered;
        using search::Untimed;

        // The reasons of one scenario, and that they differ between scenarios.
        constexpr std::size_t reasons = search::untimed_reasons.size() + 1, differs = reasons - 1;
        constexpr std::array<const char *, reasons> reason_names = []
        {
            std::array<const char *, reasons> out{};
            for (std::size_t k = 0; k < search::untimed_reasons.size(); ++k)
                out[k] = search::untimed_reasons[k].name;
            out[differs] = "differs";
            return out;
        }();
        const char *meaning(std::size_t reason) { return reason == differs ? "each scenario has a reason of its own" : search::untimed_reasons[reason].meaning; }

        // A reason as it is printed: the same for every check it is behind.
        struct Text
        {
            std::size_t reason = 0;
            std::string what, source;
            friend auto operator<=>(const Text &, const Text &) = default;
        };

        class Texts
        {
        public:
            std::uint32_t number(Text text)
            {
                const auto [it, added] = numbers_.try_emplace(std::move(text), static_cast<std::uint32_t>(all_.size()));
                if (added)
                    all_.push_back(&it->first);
                return it->second;
            }
            const Text &operator[](std::uint32_t i) const { return *all_[i]; }
            std::size_t size() const { return all_.size(); }

        private:
            std::map<Text, std::uint32_t> numbers_;
            std::vector<const Text *> all_;
        };

        // The causes of one scenario as text.
        struct Teller
        {
            const le::Root &root;
            const netlist::FlatNetlist &n;
            const netlist::LeafCells &leaves;
            const power::PowerState *power;

            Text operator()(const Cause &cause) const
            {
                Text out{.reason = static_cast<std::size_t>(cause.why), .what = {}, .source = {}};
                struct
                {
                    const Teller &t;
                    const Cause &cause;
                    Text &out;

                    void operator()(std::monostate) const
                    {
                        if (cause.pin == netlist::none || cause.why == Untimed::no_library_time || cause.why == Untimed::pulse_unknown || cause.why == Untimed::other)
                            return;
                        const netlist::FlatPin &pin = t.n.pins()[cause.pin];
                        out.what = cause.why == Untimed::black_box && !pin.is_port() ? t.n.instances()[pin.instance].name : t.n.pin_name(cause.pin);
                    }
                    void operator()(const le::StaDisableTimingData *d) const
                    {
                        out.what = "set_disable_timing " + few(d->objects) + (d->from_pin.empty() ? "" : " from " + d->from_pin) + (d->to_pin.empty() ? "" : " to " + d->to_pin);
                        out.source = d->source;
                    }
                    void operator()(const le::StaCaseAnalysisData *d) const
                    {
                        out.what = (d->logic ? "set_logic on " : "set_case_analysis on ") + few(d->objects);
                        out.source = d->source;
                    }
                    void operator()(le::StaExceptionId id) const
                    {
                        out.what = "set_false_path " + paths_of(t.root, id);
                        out.source = t.root.get_sta_exception(id)->source;
                    }
                    void operator()(const le::StaClockGroupsData *d) const
                    {
                        std::vector<std::string> groups;
                        for (const std::string &group : d->groups)
                            groups.push_back("{" + group + "}");
                        out.what = "set_clock_groups " + few(groups);
                        out.source = d->source;
                    }
                    void operator()(const le::StaClockSenseData *d) const
                    {
                        out.what = "set_sense on " + few(d->objects);
                        out.source = d->source;
                    }
                    void operator()(const le::StaIoDelayData *d) const
                    {
                        out.what = std::format("{} on {}", d->output ? "set_output_delay" : "set_input_delay", few(d->objects));
                        if (cause.why == Untimed::no_delay) // only for the other analysis
                            out.what += d->min_max == le::StaMinMax::MAX ? " without -min" : " without -max";
                        out.source = d->source;
                    }
                    void operator()(const search::Tie &tie) const
                    {
                        const le::liberty::CompiledCell *cell = t.leaves.leaves[tie.instance].cell;
                        out.what = "tie cell " + (cell ? cell->name : t.n.instances()[tie.instance].name);
                    }
                    void operator()(const search::SupplyOff &off) const
                    {
                        out.what = std::format("{} in {}", t.power->supplies()->name(off.supply), t.power->name());
                        out.source = t.power->source(off.supply);
                    }
                    void operator()(const search::IsolatedBy &by) const
                    {
                        const le::UpfIsolationData *d = t.root.get_upf_isolation(by.strategy);
                        out.what = std::format("isolation {} in {}", d ? d->name : "", t.power->name());
                        out.source = d ? d->source : "";
                    }
                } const tell{*this, cause, out};
                std::visit(tell, cause.by);
                return out;
            }
        };

        // Adds one scenario's checks to those of the scenarios before.
        void merge(std::vector<Covered> &all, std::vector<Covered> more)
        {
            if (all.empty())
            {
                all = std::move(more);
                return;
            }
            const auto same = [&]
            {
                return std::ranges::equal(all, more, {}, &Covered::check, &Covered::check);
            };
            if (same())
            {
                for (std::size_t i = 0; i < all.size(); ++i)
                    all[i].timed |= more[i].timed;
                return;
            }
            std::vector<Covered> out;
            out.reserve(std::max(all.size(), more.size()));
            auto a = all.begin();
            for (const Covered &b : more)
            {
                for (; a != all.end() && a->check < b.check; ++a)
                    out.push_back(*a);
                out.push_back(b);
                if (a != all.end() && a->check == b.check)
                    out.back().timed |= a++->timed;
            }
            out.insert(out.end(), a, all.end());
            all = std::move(out);
        }

        // 100.0 only when it is all of them.
        std::string percent(std::size_t part, std::size_t all)
        {
            if (!all)
                return "-";
            const double value = 100.0 * static_cast<double>(part) / static_cast<double>(all);
            return std::format("{:.1f}", part == all ? value : std::min(value, 99.9));
        }

        struct Totals
        {
            std::size_t checks = 0, timed = 0, off = 0;
            std::vector<std::string> cells() const { return {std::to_string(checks), std::to_string(timed), std::to_string(checks - timed), percent(timed, checks)}; }
        };

        // The states no scenario's mode has. Those of supply sets are only parts of others.
        std::string unused_states(const le::Root &root, const std::shared_ptr<const power::Supplies> &supplies, const std::set<std::string> &used, std::size_t most)
        {
            std::vector<std::shared_ptr<const power::PowerState>> left;
            for (auto &state : power::PowerState::all(root, supplies))
                if (!state->of_supply_set() && !used.contains(state->name()))
                    left.push_back(std::move(state));
            if (left.empty())
                return "";
            if (!most)
                return std::format("Power states that no scenario is in: {}\n\n", left.size());
            Table table({{.title = "Power state"}, {.title = "Set at"}});
            table.section(std::format("Power states that no scenario is in: {}", left.size()));
            for (const auto &state : std::span(left).first(std::min(left.size(), most)))
                table.row({state->name(), state->source()});
            return table.text() + (left.size() > most ? std::format("{} more; -count shows more of them\n\n", left.size() - most) : "");
        }
    }

    Result<std::string> coverage(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        using T = sdc::ArgType;
        static const sdc::ArgSpec spec = request_spec({{.name = "-kinds", .type = T::list}, {.name = "-reasons", .type = T::list}, {.name = "-count", .type = T::integer}}, {}, false);
        const auto r = request(engine, view, spec, "sta_coverage", args);
        if (!r)
            return std::unexpected(r.error());
        const auto most = count(r->args, "-count", 10, 0);
        if (!most)
            return std::unexpected(most.error());
        const auto kinds = chosen(r->args, "-kinds", search::cover_kinds);
        if (!kinds)
            return std::unexpected(kinds.error());
        const auto chosen_reasons = chosen(r->args, "-reasons", reason_names);
        if (!chosen_reasons)
            return std::unexpected(chosen_reasons.error());
        const auto listed = [&](std::size_t reason) { return !r->args.has("-reasons") || (*chosen_reasons)[reason]; };
        const le::Root &root = view.root();
        const netlist::FlatNetlist &n = *r->netlist;
        const auto leaves = engine.leaf_cells(view);
        if (!leaves)
            return std::unexpected(leaves.error());
        const auto supplies = engine.supplies(view);
        if (!supplies)
            return std::unexpected(supplies.error());

        // Every check, and whether any scenario times it.
        std::vector<Covered> all;
        std::vector<std::size_t> scenarios; // those that can be timed
        std::string failures;
        for (std::size_t s = 0; s < r->scenarios.size(); ++s)
        {
            const auto slacks = engine.slacks(view, r->scenarios[s]);
            if (!slacks)
            {
                failures += std::format("Scenario {} can't be timed and isn't counted: [{}] {}\n", r->names[s], slacks.error().id, slacks.error().text);
                if (s + 1 == r->scenarios.size() && scenarios.empty())
                    return fail(slacks.error().id, std::format("scenario {}: {}", r->names[s], slacks.error().text));
                continue;
            }
            scenarios.push_back(s);
            auto here = search::covered(root, **slacks, &engine.executor());
            if (r->args.has("-kinds"))
                std::erase_if(here, [&](const Covered &c) { return !(*kinds)[static_cast<std::size_t>(c.check.kind)]; });
            merge(all, std::move(here));
        }
        std::vector<search::DesignCheck> never;
        for (const Covered &c : all)
            if (!c.timed)
                never.push_back(c.check);

        // By scenario, and by those checks: the reason's number.
        constexpr std::uint32_t none = netlist::none;
        Texts texts;
        std::vector<std::vector<std::uint32_t>> why;
        for (const std::size_t s : scenarios)
        {
            const le::StaScenarioData &data = *root.get_sta_scenario(r->scenarios[s]);
            const auto slacks = engine.slacks(view, r->scenarios[s]);
            if (!slacks)
                return std::unexpected(slacks.error());
            const auto power = engine.power_state(view, data.mode);
            if (!power)
                return std::unexpected(power.error());
            const auto causes = search::why_untimed(
                root, {.slacks = **slacks, .leaves = **leaves, .preset_clear = model::options(root).async_pin_to_output_paths, .power = power->get(), .executor = &engine.executor()}, never);
            if (!causes)
                return fail(causes.error().id, std::format("scenario {}: {}", data.name, causes.error().text));
            const Teller tell{root, n, **leaves, power->get()};
            std::vector<std::uint32_t> &here = why.emplace_back();
            here.reserve(never.size());
            const Cause *last = nullptr;
            for (const Cause &cause : *causes)
            {
                // Checks next to each other often have the same.
                if (last && last->why == cause.why && last->pin == cause.pin && last->by == cause.by)
                    here.push_back(here.back());
                else
                    here.push_back(cause.why == Untimed::absent ? none : texts.number(tell(cause)));
                last = &cause;
            }
        }
        // The one reason of each check. An analysis that is off in one scenario says nothing when another does it.
        const std::uint32_t several = texts.number({.reason = differs, .what = {}, .source = {}});
        // The same reason with another cause is both causes. By text: what it was put together from.
        std::map<std::uint32_t, std::vector<std::uint32_t>> parts;
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> joined;
        const auto join = [&](std::uint32_t a, std::uint32_t b)
        {
            if (texts[a].reason != texts[b].reason)
                return several;
            const auto [it, added] = joined.try_emplace({a, b}, a);
            if (!added)
                return it->second;
            std::vector<std::uint32_t> of = parts.contains(a) ? parts[a] : std::vector{a};
            if (std::ranges::contains(of, b))
                return a;
            of.push_back(b);
            Text both = texts[a];
            both.what += (both.what.empty() || texts[b].what.empty() ? "" : "; ") + texts[b].what;
            std::set<std::string> lines;
            both.source.clear();
            for (const std::uint32_t part : of)
                if (const std::string &line = texts[part].source; !line.empty() && lines.insert(line).second)
                    both.source += (both.source.empty() ? "" : "; ") + line;
            it->second = texts.number(std::move(both));
            parts.emplace(it->second, std::move(of));
            return it->second;
        };
        std::vector<std::uint32_t> reason(never.size(), none);
        for (std::size_t i = 0; i < never.size(); ++i)
        {
            const auto is_off = [&](std::uint32_t t) { return texts[t].reason == static_cast<std::size_t>(Untimed::analysis_off); };
            for (const auto &here : why)
                if (const std::uint32_t t = here[i]; t != none && t != reason[i] && (reason[i] == none || !is_off(t)))
                    reason[i] = reason[i] == none || is_off(reason[i]) ? t : join(reason[i], t);
        }

        // The numbers.
        std::array<Totals, search::cover_kinds.size()> by_kind;
        Totals total;
        std::vector<Totals> by_domain((*supplies)->domains().size() + 1); // the last: none
        std::array<std::size_t, reasons> by_reason{};
        std::vector<std::size_t> by_text(texts.size(), 0);
        for (std::size_t i = 0, k = 0; i < all.size(); ++i)
        {
            const Covered &c = all[i];
            const Index instance = n.pins()[c.check.pin].instance;
            const Index domain = instance == netlist::none ? (*supplies)->hier_domain(0) : (*supplies)->domain(instance);
            Totals &in = by_domain[std::min<std::size_t>(domain, by_domain.size() - 1)];
            for (Totals *t : {&by_kind[static_cast<std::size_t>(c.check.kind)], &total, &in})
            {
                ++t->checks;
                t->timed += c.timed;
            }
            if (c.timed)
                continue;
            const std::uint32_t text = reason[k++];
            ++by_text[text];
            ++by_reason[texts[text].reason];
            in.off += texts[text].reason == static_cast<std::size_t>(Untimed::off);
        }

        std::string out = r->header("sta_coverage", args, date, "");
        if (!failures.empty())
            out += failures + "\n";
        Table summary({{.title = "Checks", .number = true, .min_width = 8}, {.title = "Timed", .number = true, .min_width = 8}, {.title = "Never", .number = true, .min_width = 8}, {.title = "Timed %", .number = true}, {.title = "Kind"}});
        summary.section("Checks that some scenario times");
        const auto line = [](const Totals &t, std::string name)
        {
            std::vector<std::string> cells = t.cells();
            cells.push_back(std::move(name));
            return cells;
        };
        for (std::size_t k = 0; k < by_kind.size(); ++k)
            if (by_kind[k].checks)
                summary.row(line(by_kind[k], search::cover_kinds[k]));
        summary.row(line(total, "all"));
        out += summary.text();

        if (!never.empty())
        {
            Table table({{.title = "Checks", .number = true, .min_width = 8}, {.title = "Reason"}, {.title = "Meaning"}});
            table.section("Why the others never are");
            for (std::size_t k = 0; k < reasons; ++k)
                if (by_reason[k])
                    table.row({std::to_string(by_reason[k]), reason_names[k], meaning(k)});
            out += table.text();
        }
        if (!(*supplies)->domains().empty())
        {
            Table table({{.title = "Checks", .number = true, .min_width = 8}, {.title = "Timed", .number = true, .min_width = 8}, {.title = "Never", .number = true, .min_width = 8}, {.title = "Timed %", .number = true},
                         {.title = "Always off", .number = true}, {.title = "Power domain"}});
            table.section("Power domains");
            for (std::size_t d = 0; d < by_domain.size(); ++d)
                if (const bool rest = d + 1 == by_domain.size(); !rest || by_domain[d].checks)
                {
                    std::vector<std::string> cells = by_domain[d].cells();
                    cells.push_back(std::to_string(by_domain[d].off));
                    cells.push_back(rest ? "none" : (*supplies)->domains()[d].name);
                    table.row(std::move(cells));
                }
            out += table.text();
            std::set<std::string> used;
            for (const le::StaModeId mode : r->modes(root))
                if (const auto state = engine.power_state(view, mode); state && *state)
                    used.insert((*state)->name());
            out += unused_states(root, *supplies, used, *most);
        }
        if (!*most)
            return out;

        // What is behind the most of them.
        std::vector<std::uint32_t> causes;
        for (std::uint32_t t = 0; t < texts.size(); ++t)
            if (by_text[t] && listed(texts[t].reason) && !texts[t].what.empty())
                causes.push_back(t);
        std::ranges::sort(causes, [&](std::uint32_t a, std::uint32_t b) { return by_text[a] != by_text[b] ? by_text[a] > by_text[b] : texts[a] < texts[b]; });
        const auto more = [](std::size_t left) { return left ? std::format("{} more; -count shows more of them\n\n", left) : std::string(); };
        if (!causes.empty())
        {
            const std::size_t shown = std::min(causes.size(), *most);
            Table table({{.title = "Checks", .number = true, .min_width = 8}, {.title = "Reason"}, {.title = "Cause"}, {.title = "Set at"}});
            table.section(std::format("Causes: {}", causes.size()));
            for (const std::uint32_t t : std::span(causes).first(shown))
                table.row({std::to_string(by_text[t]), reason_names[texts[t].reason], texts[t].what, texts[t].source.empty() ? "-" : texts[t].source});
            out += table.text() + more(causes.size() - shown);
        }

        // The checks themselves.
        std::array<std::vector<std::size_t>, reasons> first;
        for (std::size_t i = 0; i < never.size(); ++i)
            if (auto &of = first[texts[reason[i]].reason]; of.size() < *most)
                of.push_back(i);
        for (std::size_t k = 0; k < reasons; ++k)
        {
            if (first[k].empty() || !listed(k))
                continue;
            Table table({{.title = "Kind"}, {.title = "Cause"}, {.title = "Against"}, {.title = "Pin"}, {.title = "Set at"}});
            table.section(std::format("{}: {}", reason_names[k], by_reason[k]));
            for (const std::size_t i : first[k])
            {
                const search::DesignCheck &check = never[i];
                std::string what = texts[reason[i]].what, source = texts[reason[i]].source;
                if (k == differs)
                {
                    for (std::size_t s = 0; s < why.size(); ++s)
                        if (const std::uint32_t t = why[s][i]; t != none)
                        {
                            what += std::format("{}{}: {}", what.empty() ? "" : "; ", r->names[scenarios[s]], reason_names[texts[t].reason]);
                            if (!texts[t].what.empty())
                                what += " (" + texts[t].what + (texts[t].source.empty() ? "" : " at " + texts[t].source) + ")";
                        }
                }
                table.row({search::cover_kinds[static_cast<std::size_t>(check.kind)], what.empty() ? "-" : what,
                           check.related == netlist::none ? "-" : n.pin_name(check.related), n.pin_name(check.pin), source.empty() ? "-" : source});
            }
            out += table.text() + more(by_reason[k] - first[k].size());
        }
        return out;
    }
}
