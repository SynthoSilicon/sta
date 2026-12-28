#include "results/snapshot.hpp"

#include "incremental/change_tracker.hpp"
#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "model/scenario.hpp"
#include "report/common.hpp"
#include "report/glitches.hpp"
#include "report/path_names.hpp"
#include "report/path_selection.hpp"
#include "results/stored_glitch.hpp"
#include "results/stored_path.hpp"
#include "api/results.hpp"
#include "results/violations.hpp"
#include "search/paths.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <memory>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

namespace sta::results
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::late;
        using util::Quantity;

        const sdc::ArgSpec &spec()
        {
            static const sdc::ArgSpec out = []
            {
                sdc::ArgSpec s;
                report::add_selection_flags(s);
                for (const sdc::FlagSpec &flag : s.flags)
                    if (flag.name != "-scenarios")
                        s.exclusive.push_back({"-no_paths", flag.name});
                s.exclusive.push_back({"-no_paths", "-delay_calculation"});
                for (const char *flag : {"-full", "-no_paths", "-keep", "-delay_calculation"})
                    s.flags.push_back({.name = flag, .type = sdc::ArgType::flag});
                s.flags.push_back({.name = "-max_violations", .type = sdc::ArgType::integer});
                return s;
            }();
            return out;
        }

        // "setup: worst slack 0.123, total negative 0, 0 of 12 endpoints violated"
        std::string line(const search::Slacks &slacks, bool on, int mm, double unit)
        {
            const std::string_view name = report::check_side(mm);
            if (!on)
                return std::format("{} is off", name);
            const search::SlackSummary s = slacks.summary(mm);
            if (!s.endpoints)
                return std::format("{}: no endpoint is constrained", name);
            return std::format("{}: worst slack {:.4f}, total negative {:.4f}, {} of {} endpoint(s) violated", name, s.worst / unit, s.total_negative / unit,
                               s.violations, s.endpoints);
        }

        le::StaSummaryCheck stored(int mm) { return mm == late ? le::StaSummaryCheck::SETUP : le::StaSummaryCheck::HOLD; }
        le::StaSummaryCheck stored(search::PulseKind kind) { return static_cast<le::StaSummaryCheck>(static_cast<int>(le::StaSummaryCheck::HIGH_PULSE_WIDTH) + static_cast<int>(kind)); }
        static_assert(static_cast<int>(le::StaSummaryCheck::SKEW) == static_cast<int>(le::StaSummaryCheck::HIGH_PULSE_WIDTH) + static_cast<int>(search::PulseKind::skew));

        // A snapshot's objects, whose parents aren't made yet.
        struct Objects
        {
            le::StaSnapshotData snapshot;
            std::vector<le::StaSummaryData> summaries;
            std::vector<PathObjects> paths;
            std::vector<ClockCheckObjects> clock_checks;
            std::vector<GlitchObjects> glitches;
            /// By place in `paths`, `clock_checks` and `glitches`.
            std::vector<ViolationObjects> violations;
            /// What all of it is from.
            TimingResults::Data timing;
        };

        void add(const search::SlackSummary &s, le::StaScenarioId scenario, std::string group, le::StaSummaryCheck check, std::vector<le::StaSummaryData> &out)
        {
            if (s.endpoints)
                out.push_back({.scenario = scenario,
                               .group = std::move(group),
                               .check = check,
                               .worst_slack = s.worst,
                               .total_negative_slack = s.total_negative,
                               .failing_endpoints = static_cast<int>(s.violations),
                               .endpoints = static_cast<int>(s.endpoints)});
        }

        // Of each check and path group with endpoints: setup first.
        void add_summaries(const search::Slacks &slacks, le::StaScenarioId scenario, std::vector<le::StaSummaryData> &out)
        {
            for (const int mm : {late, early})
            {
                const std::vector<search::SlackSummary> groups = slacks.summaries(mm);
                for (int g = 0; g < slacks.group_count(); ++g)
                    add(groups[static_cast<std::size_t>(g)], scenario, slacks.group_name(g), stored(mm), out);
            }
        }

        // Of each kind of clock check and each clock with a pin that has it for its worst.
        void add_summaries(const search::Slacks &slacks, const search::PulseChecks &checks, le::StaScenarioId scenario, std::vector<le::StaSummaryData> &out)
        {
            std::array<std::vector<search::SlackSummary>, search::pulse_kinds> all;
            for (auto &groups : all)
                groups.resize(static_cast<std::size_t>(slacks.group_count()));
            for (const search::PulseCheck &c : checks.checks)
                all[static_cast<std::size_t>(c.kind)][static_cast<std::size_t>(c.clock)].add(c.slack());
            for (std::size_t kind = 0; kind < all.size(); ++kind)
                for (int g = 0; g < slacks.group_count(); ++g)
                    add(all[kind][static_cast<std::size_t>(g)], scenario, slacks.group_name(g), stored(static_cast<search::PulseKind>(kind)), out);
        }

        // "high pulse width: worst slack 0.123, 0 of 12 pin(s) violated; ..."
        std::string line(const search::PulseChecks &checks, double unit)
        {
            std::array<search::SlackSummary, search::pulse_kinds> all;
            for (const search::PulseCheck &c : checks.checks)
                all[static_cast<std::size_t>(c.kind)].add(c.slack());
            std::string out;
            for (std::size_t kind = 0; kind < all.size(); ++kind)
                if (const search::SlackSummary &s = all[kind]; s.endpoints)
                    out += std::format("{}{}: worst slack {:.4f}, {} of {} pin(s) violated", out.empty() ? "" : "; ", report::kind_names[report::path_kinds + kind], s.worst / unit, s.violations, s.endpoints);
            if (const auto unchecked = std::ranges::count(checks.unchecked, std::uint8_t{1}))
                out += std::format("{}{} clock pin(s) not checked, their pulse, period or skew isn't known (sta_clock_pulses)", out.empty() ? "" : "; ", unchecked);
            return out;
        }

        // The worst of each kind and clock that the query takes: by kind, by clock, the worst first.
        std::vector<const search::PulseCheck *> worst(const search::PulseChecks &checks, const search::PathQuery &query, const graph::TimingGraph &graph)
        {
            std::vector<const search::PulseCheck *> all;
            for (const search::PulseCheck &c : checks.checks)
                if (search::takes(query, graph, c))
                    all.push_back(&c);
            const auto list = [](const search::PulseCheck *c) { return std::pair(c->kind, c->clock); };
            std::ranges::sort(all, {}, [&](const search::PulseCheck *c) { return std::tuple(c->kind, c->clock, c->slack(), c->pin); });
            std::vector<const search::PulseCheck *> out;
            std::size_t n = 0;
            for (std::size_t i = 0; i < all.size(); ++i)
            {
                n = i && list(all[i]) == list(all[i - 1]) ? n + 1 : 0;
                if (n < query.max_paths)
                    out.push_back(all[i]);
            }
            return out;
        }

        // A scenario's failing glitches, and a line about them.
        Result<void> add_glitches(Engine &engine, const le::ext::ReadView &view, le::StaScenarioId scenario, Objects &out)
        {
            const std::string &name = view.root().get_sta_scenario(scenario)->name;
            const auto failed = [&](const Error &e) { return fail(e.id, std::format("scenario {}: {}", name, e.text)); };
            const auto nets = engine.coupled_nets(view, scenario);
            if (!nets)
                return failed(nets.error());
            if (!nets->coupled)
            {
                report::warn_uncoupled(engine, name, *nets);
                return {};
            }
            const auto all = engine.glitches(view, scenario);
            if (!all)
                return failed(all.error());
            auto found = failing_glitches(**all, engine.executor());
            if (!found)
                return failed(found.error());
            engine.messages().report("STA-SRC-032", util::Severity::info,
                                     std::format("scenario {}: glitches: {} of {} receiver(s) fail{}; {} of {} nets have coupling capacitances{}", name, found->failing, found->receivers,
                                                 found->glitches.empty() ? "" : std::format(", worst slack {:.4f} V", found->glitches.front().glitch.slack), nets->coupled, nets->nets,
                                                 found->unheld ? std::format("; {} not checked, their drivers don't say how strongly they hold them", found->unheld) : ""));
            for (GlitchObjects &g : found->glitches)
                g.glitch.scenario = scenario;
            out.glitches.insert(out.glitches.end(), std::make_move_iterator(found->glitches.begin()), std::make_move_iterator(found->glitches.end()));
            out.snapshot.glitch_scenarios.push_back(scenario);
            return {};
        }

        Result<Objects> find(Engine &engine, const le::ext::ReadView &view, const sdc::ParsedArgs &args)
        {
            const le::Root &root = view.root();
            // Before anything is read: a change that comes meanwhile makes it stale.
            const std::uint64_t version = engine.timing_version();
            const auto ids = report::scenarios(root, args);
            if (!ids)
                return std::unexpected(ids.error());
            const le::StaAnalysisData options = model::options(root);
            const auto check = report::checks(args, {.setup = options.keep_checks != le::StaKeptChecks::HOLD, .hold = options.keep_checks != le::StaKeptChecks::SETUP,
                                                    .pulses = (1U << search::pulse_kinds) - 1},
                                              report::CheckChoice::clocks);
            if (!check)
                return std::unexpected(check.error());
            const auto per_endpoint = report::count(args, "-per_endpoint", options.keep_paths_per_endpoint);
            if (!per_endpoint)
                return std::unexpected(per_endpoint.error());
            const auto count = report::count(args, "-count", std::max<std::int64_t>(options.keep_paths_per_group, static_cast<std::int64_t>(*per_endpoint)));
            if (!count)
                return std::unexpected(count.error());
            const auto recalc = report::path_recalc(args, options);
            if (!recalc)
                return std::unexpected(recalc.error());
            // They cost more than all the rest of an update without paths.
            const auto most_violations = report::count(args, "-max_violations", args.has("-no_paths") ? 0 : options.max_violations, 0);
            if (!most_violations)
                return std::unexpected(most_violations.error());

            // Everything timing keeps hangs from the linked netlist.
            const auto netlist = args.has("-full") ? engine.link(view) : engine.netlist(view);
            if (!netlist)
                return std::unexpected(netlist.error());
            const auto selection = report::PathSelection::of(view, **netlist, *ids, args);
            if (!selection)
                return std::unexpected(selection.error());

            std::vector<std::shared_ptr<const search::Slacks>> timing;
            for (const le::StaScenarioId id : *ids)
            {
                const le::StaScenarioData &data = *root.get_sta_scenario(id);
                auto arrivals = engine.arrivals(view, id);
                if (!arrivals)
                    return fail(arrivals.error().id, std::format("scenario {}: {}", data.name, arrivals.error().text));
                engine.messages().report("STA-SRC-018", util::Severity::info,
                                         std::format("scenario {}: {} clock(s); data arrives at {} of {} pins", data.name,
                                                     (*arrivals)->clocks().network().clocks().size(), (*arrivals)->reached(), (*arrivals)->graph().vertices().size()));
                auto slacks = engine.slacks(view, id);
                if (!slacks)
                    return fail(slacks.error().id, std::format("scenario {}: {}", data.name, slacks.error().text));
                const double unit = model::shown_unit(Quantity::time, *root.get_sta_mode(data.mode), view.user_units());
                engine.messages().report("STA-SRC-025", util::Severity::info,
                                         std::format("scenario {}: {}; {}", data.name, line(**slacks, data.setup, late, unit), line(**slacks, data.hold, early, unit)));
                timing.push_back(std::move(*slacks));
            }
            if (const auto known = selection->check_groups(timing); !known)
                return std::unexpected(known.error());

            const bool paths = !args.has("-no_paths");
            const double time = model::shown_unit(Quantity::time, *root.get_sta_mode(root.get_sta_scenario(ids->front())->mode), view.user_units());
            Objects out{.snapshot = {.design = (*netlist)->top(),
                                     .timing_version = static_cast<int>(version),
                                     .scenarios = *ids,
                                     .setup = check->setup,
                                     .hold = check->hold,
                                     .pulse_width = (check->pulses & search::pulse_bit(search::PulseKind::high)) != 0,
                                     .period = (check->pulses & search::pulse_bit(search::PulseKind::period)) != 0,
                                     .skew = (check->pulses & search::pulse_bit(search::PulseKind::skew)) != 0,
                                     .count = paths ? static_cast<int>(*count) : 0,
                                     .per_endpoint = paths ? static_cast<int>(*per_endpoint) : 0,
                                     .groups = args.list("-in_group"),
                                     .slack_below = args.has("-slack_below") ? std::optional(args.number("-slack_below") * time) : std::nullopt,
                                     .distinct_routes = args.has("-distinct_routes"),
                                     .path_recalc = paths ? *recalc : le::StaPathRecalc::OFF,
                                     .keep = args.has("-keep"),
                                     .max_violations = static_cast<int>(*most_violations)},
                        .timing = {.version = version, .netlist = *netlist, .scenarios = *ids, .slacks = timing}};
            std::vector<std::uint8_t> unchecked; // by pin, in some scenario
            for (std::size_t i = 0; i < ids->size(); ++i)
            {
                const le::StaScenarioData &data = *root.get_sta_scenario((*ids)[i]);
                const search::Slacks &slacks = *timing[i];
                add_summaries(slacks, (*ids)[i], out.summaries);
                const std::size_t first_glitch = out.glitches.size(), first = out.paths.size();
                search::PulseChecks pulses;
                if (check->pulses)
                {
                    pulses = search::check_pulses(root, slacks, check->pulses, true, &engine.executor(), &engine.messages());
                    add_summaries(slacks, pulses, (*ids)[i], out.summaries);
                    unchecked.resize(pulses.unchecked.size(), 0);
                    for (std::size_t pin = 0; pin < unchecked.size(); ++pin)
                        unchecked[pin] |= pulses.unchecked[pin];
                    if (const std::string text = line(pulses, model::shown_unit(Quantity::time, *root.get_sta_mode(data.mode), view.user_units())); !text.empty())
                        engine.messages().report("STA-SRC-033", util::Severity::info, std::format("scenario {}: {}", data.name, text));
                }
                if (options.glitches || data.noise)
                    if (const auto made = add_glitches(engine, view, (*ids)[i], out); !made)
                        return std::unexpected(made.error());
                search::PathQuery q{.setup = check->setup && data.setup,
                                    .hold = check->hold && data.hold,
                                    .by_class = true,
                                    .max_paths = *count,
                                    .nworst = *per_endpoint,
                                    .unique_pins = out.snapshot.distinct_routes,
                                    .slack_lesser_than = out.snapshot.slack_below};
                if (const auto set = report::set_recalc(q, *recalc, options, engine, view, (*ids)[i]); !set)
                    return std::unexpected(set.error());
                std::vector<search::TimingPath> found;
                std::vector<const search::PulseCheck *> clock_checks;
                if (paths && selection->narrow(q, slacks, data.mode))
                {
                    found = search::find_paths(slacks, q, &engine.executor(), &engine.messages());
                    clock_checks = worst(pulses, q, slacks.arrivals().graph());
                }
                const std::size_t first_check = out.clock_checks.size();
                auto failing = violations(engine, view, (*ids)[i], slacks, found, clock_checks, std::span(out.glitches).subspan(first_glitch), *most_violations);
                if (!failing)
                    return fail(failing.error().id, std::format("scenario {}: {}", data.name, failing.error().text));
                for (ViolationObjects &v : *failing)
                {
                    v.violation.scenario = (*ids)[i];
                    v.path = v.path.transform([&](std::size_t p) { return first + p; });
                    v.clock_check = v.clock_check.transform([&](std::size_t c) { return first_check + c; });
                    v.glitch = v.glitch.transform([&](std::size_t g) { return first_glitch + g; });
                    out.violations.push_back(std::move(v));
                }
                const auto shared_names = std::make_shared<const report::LiveNames>(slacks);
                const report::LiveNames &names = *shared_names;
                std::optional<Calculations> calculations;
                if (args.has("-delay_calculation"))
                {
                    const auto crosstalk = engine.crosstalk_details(view, (*ids)[i]);
                    if (!crosstalk)
                        return fail(crosstalk.error().id, std::format("scenario {}: {}", data.name, crosstalk.error().text));
                    auto made = Calculations::of(found, *slacks.arrivals().clocks().delays_ptr(), *crosstalk, engine.executor());
                    if (!made)
                        return fail(made.error().id, std::format("scenario {}: {}", data.name, made.error().text));
                    calculations = std::move(*made);
                }
                const double slew = (options.transition_upper_pct - options.transition_lower_pct) / 100;
                out.clock_checks.resize(first_check + clock_checks.size());
                engine.executor().parallel_for(clock_checks.size(), 8,
                                               [&](std::size_t begin, std::size_t end)
                                               {
                                                   for (std::size_t c = begin; c < end; ++c)
                                                   {
                                                       out.clock_checks[first_check + c] = to_objects(slacks, *clock_checks[c], shared_names, slew);
                                                       out.clock_checks[first_check + c].check.scenario = (*ids)[i];
                                                   }
                                               });
                out.paths.resize(first + found.size());
                engine.executor().parallel_for(found.size(), 8,
                                               [&](std::size_t begin, std::size_t end)
                                               {
                                                   for (std::size_t p = begin; p < end; ++p)
                                                   {
                                                       out.paths[first + p] = to_objects(found[p], names, slew, calculations ? &*calculations : nullptr);
                                                       out.paths[first + p].path.scenario = (*ids)[i];
                                                   }
                                               });
            }
            out.snapshot.unchecked_clock_pins = static_cast<int>(std::ranges::count(unchecked, std::uint8_t{1}));
            return out;
        }

        // Deletes a snapshot with what is in it, which the change log has one entry
        // per class for: it doesn't hold one for each of so many points.
        void remove(le::ext::WriteView &view, le::StaSnapshotId id)
        {
            le::Root &root = view.unrecorded_root();
            root.pause_change_log(true);
            (void)view.delete_sta_snapshot(id);
            root.pause_change_log(false);
            for (const le::ChangeKlass klass : incremental::result_classes)
                root.log_bulk_change(klass);
        }

        // The error is the database's: an object was deleted since it was read.
        std::expected<le::StaSnapshotId, std::string> write(le::ext::WriteView &view, Engine &engine, Objects objects)
        {
            int number = engine.next_snapshot();
            view.root().for_each_sta_snapshot_id([&](le::StaSnapshotId id) { number = std::max(number, view.root().get_sta_snapshot(id)->number + 1); });
            objects.snapshot.number = number;
            objects.snapshot.name = std::format("update_{}", number);
            const auto snapshot = view.create_sta_snapshot(std::move(objects.snapshot));
            if (!snapshot)
                return std::unexpected(snapshot.error());
            const auto failed = [&](const std::string &error)
            {
                remove(view, *snapshot);
                return std::unexpected(error);
            };
            for (le::StaSummaryData &s : objects.summaries)
                s.snapshot = *snapshot;
            if (const auto made = view.create_sta_summary_batch(std::move(objects.summaries)); !made)
                return failed(made.error());

            std::vector<le::StaPathData> paths;
            std::size_t total = 0;
            paths.reserve(objects.paths.size());
            for (PathObjects &p : objects.paths)
            {
                p.path.snapshot = *snapshot;
                paths.push_back(std::move(p.path));
                total += p.points.size() + p.launch_clock.size() + p.capture_clock.size() + p.launch_master.size() + p.capture_master.size();
            }
            const auto ids = view.create_sta_path_batch(std::move(paths));
            if (!ids)
                return failed(ids.error());
            std::vector<le::StaClockCheckData> clock_checks;
            clock_checks.reserve(objects.clock_checks.size());
            for (ClockCheckObjects &c : objects.clock_checks)
            {
                c.check.snapshot = *snapshot;
                clock_checks.push_back(std::move(c.check));
                total += c.start_clock.size() + c.end_clock.size() + c.start_master.size() + c.end_master.size();
            }
            const auto check_ids = view.create_sta_clock_check_batch(std::move(clock_checks));
            if (!check_ids)
                return failed(check_ids.error());
            std::vector<le::StaPathStepData> points;
            points.reserve(total);
            std::vector<std::pair<std::size_t, CalculationObjects>> behind; // by place in `points`
            using Owner = le::StaPathStepOwner;
            const auto add_points = [&](std::vector<le::StaPathStepData> &list, const Owner &owner)
            {
                for (le::StaPathStepData &point : list)
                {
                    point.owner = owner;
                    points.push_back(std::move(point));
                }
            };
            for (std::size_t i = 0; i < check_ids->size(); ++i)
            {
                ClockCheckObjects &c = objects.clock_checks[i];
                const le::StaClockCheckId id = (*check_ids)[i];
                add_points(c.start_clock, Owner::check_start_clock_of(id));
                add_points(c.end_clock, Owner::check_end_clock_of(id));
                add_points(c.start_master, Owner::check_start_master_of(id));
                add_points(c.end_master, Owner::check_end_master_of(id));
            }
            for (std::size_t i = 0; i < ids->size(); ++i)
            {
                PathObjects &p = objects.paths[i];
                const le::StaPathId id = (*ids)[i];
                for (auto &[step, objects_of] : p.calculations)
                    behind.emplace_back(points.size() + step, std::move(objects_of));
                add_points(p.points, Owner::path(id));
                add_points(p.launch_clock, Owner::start_clock_of(id));
                add_points(p.capture_clock, Owner::end_clock_of(id));
                add_points(p.launch_master, Owner::start_master_of(id));
                add_points(p.capture_master, Owner::end_master_of(id));
            }
            const auto steps = view.create_sta_path_step_batch(std::move(points));
            if (!steps)
                return failed(steps.error());
            std::vector<le::StaDelayCalculationData> calculations;
            calculations.reserve(behind.size());
            for (auto &[step, c] : behind)
            {
                c.calculation.step = (*steps)[step];
                calculations.push_back(std::move(c.calculation));
            }
            const auto calculation_ids = view.create_sta_delay_calculation_batch(std::move(calculations));
            if (!calculation_ids)
                return failed(calculation_ids.error());
            std::vector<le::StaDelayNeighbourData> disturbing;
            for (std::size_t i = 0; i < behind.size(); ++i)
                for (le::StaDelayNeighbourData &n : behind[i].second.neighbours)
                {
                    n.calculation = (*calculation_ids)[i];
                    disturbing.push_back(std::move(n));
                }
            if (const auto made = view.create_sta_delay_neighbour_batch(std::move(disturbing)); !made)
                return failed(made.error());

            std::vector<le::StaGlitchData> glitches;
            glitches.reserve(objects.glitches.size());
            for (GlitchObjects &g : objects.glitches)
            {
                g.glitch.snapshot = *snapshot;
                glitches.push_back(std::move(g.glitch));
            }
            const auto glitch_ids = view.create_sta_glitch_batch(std::move(glitches));
            if (!glitch_ids)
                return failed(glitch_ids.error());
            std::vector<le::StaNeighbourData> neighbours;
            for (std::size_t i = 0; i < glitch_ids->size(); ++i)
                for (le::StaNeighbourData &n : objects.glitches[i].neighbours)
                {
                    n.glitch = (*glitch_ids)[i];
                    neighbours.push_back(std::move(n));
                }
            if (const auto made = view.create_sta_neighbour_batch(std::move(neighbours)); !made)
                return failed(made.error());

            std::vector<le::StaViolationData> violations;
            violations.reserve(objects.violations.size());
            for (ViolationObjects &v : objects.violations)
            {
                v.violation.snapshot = *snapshot;
                if (v.path)
                    v.violation.path = (*ids)[*v.path];
                if (v.clock_check)
                    v.violation.clock_check = (*check_ids)[*v.clock_check];
                if (v.glitch)
                    v.violation.glitch = (*glitch_ids)[*v.glitch];
                violations.push_back(std::move(v.violation));
            }
            if (const auto made = view.create_sta_violation_batch(std::move(violations)); !made)
                return failed(made.error());
            return *snapshot;
        }

        // Those not to keep: all but the newest `most`.
        void retain(le::ext::WriteView &view, std::size_t most)
        {
            std::vector<std::pair<int, le::StaSnapshotId>> all;
            view.root().for_each_sta_snapshot_id(
                [&](le::StaSnapshotId id)
                {
                    if (const le::StaSnapshotData &s = *view.root().get_sta_snapshot(id); !s.keep)
                        all.emplace_back(s.number, id);
                });
            std::ranges::sort(all, std::greater<>(), [](const auto &x) { return x.first; });
            for (std::size_t i = most; i < all.size(); ++i)
                remove(view, all[i].second);
        }
    }

    Result<le::StaSnapshotId> run(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args)
    {
        const auto parsed = report::parse(spec(), "sta_run", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        Result<Objects> objects = std::unexpected(Error{});
        std::size_t retention = 0;
        {
            const le::ext::ReadView view = ctx.read();
            engine.sync_concurrency(view);
            objects = find(engine, view, *parsed);
            retention = static_cast<std::size_t>(model::options(view.root()).result_retention);
        }
        if (!objects)
            return std::unexpected(objects.error());
        std::vector<std::string> words{"sta_run"};
        words.insert(words.end(), args.begin(), args.end());
        objects->snapshot.command = util::join_tcl_list(words);

        const TimingResults::Data timing = std::move(objects->timing);
        le::StaSnapshotId out;
        {
            le::ext::WriteView view = ctx.write();
            if (objects->snapshot.keep || retention > 0)
            {
                const auto made = write(view, engine, std::move(*objects));
                if (!made)
                    return fail("STA-SRC-031", "the design changed while it was timed: " + made.error());
                out = *made;
            }
            retain(view, retention);
        }
        api::tell(ctx, timing);
        return out;
    }

    bool stale(Engine &engine, const le::ReadView &view, const le::StaSnapshotData &snapshot)
    {
        return static_cast<int>(engine.timing_version()) != snapshot.timing_version || engine.design_to_time(view) != snapshot.design;
    }

    void register_properties(le::ext::Registry &registry)
    {
        const std::string description = "Whether the design, its constraints or its parasitics changed since";
        registry.add_property<le::StaSnapshotId>({.name = "stale", .description = description},
                                                 [](le::ext::ExtensionContext &ctx, const le::ext::ReadView &view, le::StaSnapshotId id) -> le::ext::ComputedValue
                                                 {
                                                     const auto engine = existing_engine(ctx);
                                                     return !engine || stale(*engine, view, *view.root().get_sta_snapshot(id));
                                                 });
        registry.add_property<le::StaPathId>({.name = "stale", .description = description},
                                                   [](le::ext::ExtensionContext &ctx, const le::ext::ReadView &view, le::StaPathId id) -> le::ext::ComputedValue
                                                   {
                                                       const auto engine = existing_engine(ctx);
                                                       const le::StaSnapshotId snapshot = view.root().get_sta_path(id)->snapshot;
                                                       return !engine || stale(*engine, view, *view.root().get_sta_snapshot(snapshot));
                                                   });
        registry.add_property<le::StaViolationId>({.name = "stale", .description = description},
                                                  [](le::ext::ExtensionContext &ctx, const le::ext::ReadView &view, le::StaViolationId id) -> le::ext::ComputedValue
                                                  {
                                                      const auto engine = existing_engine(ctx);
                                                      const le::StaSnapshotId snapshot = view.root().get_sta_violation(id)->snapshot;
                                                      return !engine || stale(*engine, view, *view.root().get_sta_snapshot(snapshot));
                                                  });
        registry.add_property<le::StaClockCheckId>({.name = "stale", .description = description},
                                                   [](le::ext::ExtensionContext &ctx, const le::ext::ReadView &view, le::StaClockCheckId id) -> le::ext::ComputedValue
                                                   {
                                                       const auto engine = existing_engine(ctx);
                                                       const le::StaSnapshotId snapshot = view.root().get_sta_clock_check(id)->snapshot;
                                                       return !engine || stale(*engine, view, *view.root().get_sta_snapshot(snapshot));
                                                   });
        registry.add_property<le::StaGlitchId>({.name = "stale", .description = description},
                                               [](le::ext::ExtensionContext &ctx, const le::ext::ReadView &view, le::StaGlitchId id) -> le::ext::ComputedValue
                                               {
                                                   const auto engine = existing_engine(ctx);
                                                   const le::StaSnapshotId snapshot = view.root().get_sta_glitch(id)->snapshot;
                                                   return !engine || stale(*engine, view, *view.root().get_sta_snapshot(snapshot));
                                               });
    }
}
