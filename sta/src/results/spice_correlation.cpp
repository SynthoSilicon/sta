#include "results/spice_correlation.hpp"

#include "report/common.hpp"
#include "results/live_path.hpp"
#include "results/snapshot.hpp"
#include "spice/correlation.hpp"
#include "spice/deck_set.hpp"
#include "spice/setup.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace sta::results
{
    using spice::ListedDeck;
    using spice::Quantity;
    using spice::SpiceResult;

    namespace
    {
        using T = sdc::ArgType;

        const sdc::ArgSpec &write_spec()
        {
            static const sdc::ArgSpec out{.flags = {{.name = "-setup", .type = T::string, .unit = {}, .required = true, .since = {}},
                                                    {.name = "-paths", .type = T::list, .unit = {}, .required = true, .since = {}},
                                                    {.name = "-dir", .type = T::string, .unit = {}, .required = true, .since = {}},
                                                    {.name = "-type", .type = T::list, .unit = {}, .since = {}},
                                                    {.name = "-side_loads", .type = T::string, .unit = {}, .since = {}},
                                                    {.name = "-with_clocks", .unit = {}, .since = {}}},
                                          .positionals = {},
                                          .exclusive = {}};
            return out;
        }

        std::string absolute(const std::string &directory)
        {
            std::error_code error;
            const auto out = std::filesystem::absolute(directory, error).lexically_normal();
            const std::string text = error ? directory : out.string();
            return text.size() > 1 && text.ends_with('/') ? text.substr(0, text.size() - 1) : text;
        }

        // The path of a snapshot that a deck is of: the newest where its ends and slack match.
        class StoredPaths
        {
        public:
            explicit StoredPaths(const le::Root &root) : root_(root)
            {
                root.for_each_sta_path_id(
                    [&](le::StaPathId id)
                    {
                        const le::StaPathData &p = *root.get_sta_path(id);
                        const auto *scenario = root.get_sta_scenario(p.scenario);
                        if (scenario)
                            paths_[{scenario->name, p.check != le::StaPathCheck::HOLD, p.start, p.end, p.start_rf != le::StaRiseFall::FALL, p.end_rf != le::StaRiseFall::FALL}].push_back(id);
                    });
            }

            std::optional<le::StaPathId> find(const ListedDeck &d) const
            {
                const auto at = paths_.find({d.scenario, d.late, d.startpoint, d.endpoint, d.start_rise, d.end_rise});
                if (at == paths_.end())
                    return std::nullopt;
                std::optional<le::StaPathId> out;
                int newest = -1;
                for (const le::StaPathId id : at->second)
                {
                    const le::StaPathData &p = *root_.get_sta_path(id);
                    const auto *snapshot = root_.get_sta_snapshot(p.snapshot);
                    // The file has nine digits of it.
                    if (std::abs(p.slack - d.slack) > 1e-15 + 1e-8 * std::abs(p.slack) || !snapshot || snapshot->number <= newest)
                        continue;
                    newest = snapshot->number;
                    out = id;
                }
                return out;
            }

        private:
            using Key = std::tuple<std::string, bool, std::string, std::string, bool, bool>;
            const le::Root &root_;
            std::map<Key, std::vector<le::StaPathId>> paths_;
        };

        le::StaCorrelationQuantity quantity(Quantity::Kind kind)
        {
            switch (kind)
            {
            case Quantity::Kind::delay:
                return le::StaCorrelationQuantity::DELAY;
            case Quantity::Kind::slew:
                return le::StaCorrelationQuantity::SLEW;
            case Quantity::Kind::arrival:
                return le::StaCorrelationQuantity::ARRIVAL;
            case Quantity::Kind::margin:
                break;
            }
            return le::StaCorrelationQuantity::MARGIN;
        }

        Result<le::StaCorrelationRunId> make_objects(le::ext::ExtensionContext &ctx, const std::string &directory, std::span<const ListedDeck> decks, std::vector<SpiceResult> results)
        {
            const auto rf = [](bool rise) { return rise ? le::StaRiseFall::RISE : le::StaRiseFall::FALL; };
            le::ext::WriteView view = ctx.write();
            const le::Root &root = view.root();
            int number = 1;
            std::vector<le::StaCorrelationRunId> old;
            root.for_each_sta_correlation_run_id(
                [&](le::StaCorrelationRunId id)
                {
                    const le::StaCorrelationRunData &r = *root.get_sta_correlation_run(id);
                    number = std::max(number, std::atoi(r.name.c_str() + r.name.rfind('_') + 1) + 1);
                    if (r.directory == directory)
                        old.push_back(id);
                });
            const auto missing = std::ranges::count_if(decks, [](const ListedDeck &d) { return !d.error.empty(); });
            const auto run = view.create_sta_correlation_run({.name = std::format("decks_{}", number),
                                                              .directory = directory,
                                                              .setup = decks.empty() ? "" : decks.front().setup,
                                                              .decks = static_cast<int>(static_cast<std::ptrdiff_t>(decks.size()) - missing),
                                                              .missing = static_cast<int>(missing)});
            if (!run)
                return fail("STA-SPC-022", "can't store the results: " + run.error());
            const StoredPaths stored(root);
            std::map<std::string, std::pair<const ListedDeck *, std::optional<le::StaPathId>>> by_file;
            for (const ListedDeck &d : decks)
                by_file.emplace(d.file, std::pair(&d, stored.find(d)));
            std::vector<le::StaCorrelationResultData> all;
            all.reserve(results.size());
            for (SpiceResult &r : results)
            {
                const auto &[deck, path] = by_file.at(r.deck);
                all.push_back({.run = *run,
                               .deck = r.deck,
                               .measure = r.quantity.name,
                               .quantity = quantity(r.quantity.kind),
                               .scenario_name = deck->scenario,
                               .path = path.value_or(le::StaPathId{}),
                               .from_name = r.quantity.from,
                               .from_rf = rf(r.quantity.from_rise),
                               .to_name = r.quantity.to,
                               .to_rf = rf(r.quantity.to_rise),
                               .sta_value = r.quantity.value,
                               .spice_value = r.value,
                               .error = r.error(),
                               .relative_error = r.relative_error(),
                               .slack = r.slack,
                               .message = std::move(r.message)});
            }
            if (const auto made = view.create_sta_correlation_result_batch(std::move(all)); !made)
            {
                (void)view.delete_sta_correlation_run(*run);
                return fail("STA-SPC-022", "can't store the results: " + made.error());
            }
            for (const le::StaCorrelationRunId id : old)
                (void)view.delete_sta_correlation_run(id);
            return *run;
        }
    }

    Result<void> write_spice_decks(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args)
    {
        const auto parsed = report::parse(write_spec(), "sta_write_spice_decks", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        const auto types = report::chosen(*parsed, "-type", std::array{"stage", "path", "clock", "constraint", "all"});
        if (!types)
            return std::unexpected(types.error());
        spice::DeckTypes wanted{.stage = true, .path = true, .clock = false, .constraint = true};
        if (parsed->has("-type"))
            wanted = {.stage = (*types)[0] || (*types)[4], .path = (*types)[1] || (*types)[4], .clock = (*types)[2] || (*types)[4], .constraint = (*types)[3] || (*types)[4]};
        const std::string loads = parsed->text("-side_loads", "cells");
        if (loads != "cells" && loads != "capacitances")
            return fail("STA-RPT-001", std::format("-side_loads {}: expected cells or capacitances", loads));
        const spice::DeckOptions options{.load_cells = loads == "cells", .clock_tree = parsed->has("-with_clocks")};

        std::vector<spice::PathDecks> decks;
        std::vector<std::string> command;
        {
            const le::ext::ReadView view = ctx.read();
            engine.sync_concurrency(view);
            const le::Root &root = view.root();
            // Its token or its name.
            const std::string name = parsed->text("-setup");
            const auto token = view.resolve_token<le::StaSpiceSetupId>(name);
            const auto setup = token ? std::optional(*token) : spice::find_setup(root, name);
            if (!setup)
                return fail("STA-SPC-018", std::format("no SPICE setup is named {}", name));

            // The paths, in runs of one scenario.
            std::vector<std::pair<le::StaScenarioId, std::vector<le::StaPathId>>> groups;
            std::set<le::StaSnapshotId> fresh;
            for (const std::string &word : parsed->list("-paths"))
            {
                const auto id = view.resolve_token<le::StaPathId>(word);
                if (!id)
                    return fail("STA-SPC-018", std::format("-paths: {} isn't a path of a snapshot ([get_sta_paths])", word));
                const le::StaPathData &p = *root.get_sta_path(*id);
                const le::StaSnapshotData &snapshot = *root.get_sta_snapshot(p.snapshot);
                if (!fresh.contains(p.snapshot) && stale(engine, view, snapshot))
                    return fail("STA-SPC-018", std::format("the design or its constraints changed since {} was made: run sta_run and take its paths", snapshot.name));
                fresh.insert(p.snapshot);
                if (!root.get_sta_scenario(p.scenario))
                    return fail("STA-SPC-018", std::format("{}: its scenario was deleted", word));
                if (groups.empty() || groups.back().first != p.scenario)
                    groups.emplace_back(p.scenario, std::vector<le::StaPathId>());
                groups.back().second.push_back(*id);
            }
            if (groups.empty())
                return fail("STA-SPC-018", "-paths is empty");

            int first = 1;
            for (const auto &[scenario, ids] : groups)
            {
                const le::StaScenarioData &data = *root.get_sta_scenario(scenario);
                const auto at = spice::setup_at(root, *setup, data.corner);
                if (!at)
                    return std::unexpected(at.error());
                command = at->command;
                const auto delays = engine.delay_calc(view, scenario);
                if (!delays)
                    return std::unexpected(delays.error());
                const auto mode = engine.mode_graph(view, data.mode);
                if (!mode)
                    return std::unexpected(mode.error());
                std::vector<search::TimingPath> paths;
                for (const le::StaPathId id : ids)
                {
                    auto path = live_path(root, id, **delays, *mode->arcs);
                    if (!path)
                        return fail(path.error().id, std::format("{}: {}", view.format_token(id), path.error().text));
                    paths.push_back(std::move(*path));
                }
                auto made = spice::path_decks(engine, view, *setup, scenario, paths, wanted, options, first);
                if (!made)
                    return std::unexpected(made.error());
                first += static_cast<int>(ids.size());
                std::ranges::move(*made, std::back_inserter(decks));
            }
        }

        const std::string directory = parsed->text("-dir");
        if (const auto done = spice::write_decks(directory, decks, command); !done)
            return done;
        std::size_t written = 0, failed = 0;
        std::string why;
        for (const spice::PathDecks &p : decks)
            for (const spice::NamedDeck &d : p.decks)
            {
                ++(d.deck ? written : failed);
                if (!d.deck && why.empty())
                    why = std::format("{}: [{}] {}", d.name, d.deck.error().id, d.deck.error().text);
            }
        engine.messages().report("STA-SPC-019", util::Severity::info, std::format("{} deck(s) of {} path(s) in {}", written, decks.size(), directory));
        if (failed)
            engine.messages().report("STA-SPC-020", util::Severity::warning, std::format("{} deck(s) couldn't be made, as manifest.tcl says; the first is {}", failed, why));
        return {};
    }

    Result<le::StaCorrelationRunId> run_spice_correlation(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args)
    {
        static const sdc::ArgSpec spec{.flags = {{.name = "-dir", .type = T::string, .unit = {}, .required = true, .since = {}}, {.name = "-jobs", .type = T::integer, .unit = {}, .since = {}}},
                                       .positionals = {},
                                       .exclusive = {}};
        const auto parsed = report::parse(spec, "sta_run_spice_correlation", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        const std::string directory = absolute(parsed->text("-dir"));
        const auto decks = spice::read_manifest(directory);
        if (!decks)
            return std::unexpected(decks.error());
        spice::Simulator simulator;
        std::size_t jobs = 1;
        {
            const le::ext::ReadView view = ctx.read();
            engine.sync_concurrency(view);
            const auto wanted = report::count(*parsed, "-jobs", static_cast<std::int64_t>(engine.executor().concurrency()));
            if (!wanted)
                return std::unexpected(wanted.error());
            jobs = *wanted;
            if (!decks->empty())
            {
                const std::string &name = decks->front().setup;
                const auto id = spice::find_setup(view.root(), name);
                if (!id)
                    return fail("STA-SPC-018", std::format("no SPICE setup is named {}, which the decks were made with", name));
                auto found = spice::simulator_of(view.root(), *id);
                if (!found)
                    return std::unexpected(found.error());
                simulator = std::move(*found);
                for (const ListedDeck &d : *decks)
                    if (d.setup != name || d.simulator != le::to_string(simulator.kind))
                        return fail("STA-SPC-018", std::format("{} is for {} with SPICE setup {}, which is for {} now: write the decks again", d.file, d.simulator, d.setup,
                                                               le::to_string(simulator.kind)));
            }
        }

        std::vector<SpiceResult> results = spice::simulate_decks(directory, *decks, simulator, jobs);
        if (const auto done = spice::write_spice_results(directory, results); !done)
            return std::unexpected(done.error());
        const auto failed = std::ranges::count_if(results, [](const SpiceResult &r) { return !r.value; });
        std::string text = std::format("{} value(s) measured in {}", static_cast<std::ptrdiff_t>(results.size()) - failed, directory);
        if (failed)
        {
            const SpiceResult &first = *std::ranges::find_if(results, [](const SpiceResult &r) { return !r.value; });
            text += std::format("; {} failed, the first {} in {}: {}", failed, first.quantity.name, first.deck, first.message);
        }
        engine.messages().report("STA-SPC-021", failed ? util::Severity::warning : util::Severity::info, text);
        return make_objects(ctx, directory, *decks, std::move(results));
    }

    Result<le::StaCorrelationRunId> read_spice_correlation(le::ext::ExtensionContext &ctx, Engine &, std::span<const std::string> args)
    {
        static const sdc::ArgSpec spec{.flags = {{.name = "-dir", .type = T::string, .unit = {}, .required = true, .since = {}}}, .positionals = {}, .exclusive = {}};
        const auto parsed = report::parse(spec, "sta_read_spice_correlation", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        const std::string directory = absolute(parsed->text("-dir"));
        const auto decks = spice::read_manifest(directory);
        if (!decks)
            return std::unexpected(decks.error());
        auto results = spice::read_spice_results(directory);
        if (!results)
            return std::unexpected(results.error());
        if (const auto same = spice::check_results(*decks, *results); !same)
            return std::unexpected(same.error());
        return make_objects(ctx, directory, *decks, std::move(*results));
    }
}
