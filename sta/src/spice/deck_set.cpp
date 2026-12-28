#include "spice/deck_set.hpp"

#include "spice/circuit.hpp"
#include "util/tcl_list.hpp"

#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <memory>
#include <system_error>
#include <utility>

namespace sta::spice
{
    namespace
    {
        // What the decks of one scenario are made with.
        struct Sources
        {
            Setup setup;
            CellNetlists netlists;
            std::shared_ptr<const delaycalc::DelayCalc> delays;
            std::shared_ptr<const parasitics::ParasiticCache> parasitics;
            std::shared_ptr<const search::ModeArcs> arcs;
            std::shared_ptr<const power::Supplies> supplies;
            std::shared_ptr<const power::PowerState> state;
            std::vector<power::SupplyVoltage> volts;

            static Result<Sources> of(Engine &engine, const le::ReadView &view, le::StaSpiceSetupId setup, const le::StaScenarioData &data, le::StaScenarioId scenario)
            {
                auto at = setup_at(view.root(), setup, data.corner);
                if (!at)
                    return std::unexpected(at.error());
                auto netlists = CellNetlists::read(at->cell_netlists);
                if (!netlists)
                    return std::unexpected(netlists.error());
                auto delays = engine.delay_calc(view, scenario);
                if (!delays)
                    return std::unexpected(delays.error());
                auto parasitics = engine.parasitics(view);
                if (!parasitics)
                    return std::unexpected(parasitics.error());
                auto mode = engine.mode_graph(view, data.mode);
                if (!mode)
                    return std::unexpected(mode.error());
                auto supplies = engine.supplies(view);
                if (!supplies)
                    return std::unexpected(supplies.error());
                auto state = engine.power_state(view, data.mode);
                if (!state)
                    return std::unexpected(state.error());
                auto volts = power::voltages(view.root(), **supplies, state->get(), data.mode, data.corner);
                return Sources{std::move(*at), std::move(*netlists), std::move(*delays), std::move(*parasitics), mode->arcs, std::move(*supplies), std::move(*state), std::move(volts)};
            }
            DeckWriter writer(const le::Root &root, const le::StaScenarioData &data, const DeckOptions &options) const
            {
                return DeckWriter({root, setup, netlists, data.corner, data.name, *delays, *parasitics, *arcs, options, supplies.get(), volts, state.get()});
            }
        };
    }

    Result<std::vector<PathDecks>> path_decks(Engine &engine, const le::ReadView &view, le::StaSpiceSetupId setup, le::StaScenarioId scenario,
                                              std::span<const search::TimingPath> paths, const DeckTypes &types, const DeckOptions &options, int first)
    {
        const le::Root &root = view.root();
        const le::StaScenarioData &data = *root.get_sta_scenario(scenario);
        const auto sources = Sources::of(engine, view, setup, data, scenario);
        if (!sources)
            return std::unexpected(sources.error());
        Engine::CrosstalkDetails behind;
        if (types.crosstalk)
        {
            auto found = engine.crosstalk_details(view, scenario);
            if (!found)
                return std::unexpected(found.error());
            behind = std::move(*found);
            if (!behind && types.needs_crosstalk)
                return fail("STA-SPC-018", std::format("scenario {} has no crosstalk to simulate: sta_set_option crosstalk true, or the scenario's crosstalk", data.name));
        }

        DeckWriter writer = sources->writer(root, data, options);
        const auto &graph = sources->delays->graph();
        const auto pin = [&](const search::PathPoint &p) { return graph.netlist().pin_name(graph.vertices()[p.vertex].pin); };
        std::vector<PathDecks> out;
        for (const search::TimingPath &path : paths)
        {
            const std::string name = std::format("p{}", first++);
            PathDecks &p = out.emplace_back();
            p.scenario = data.name;
            p.spice_setup = sources->setup.data.name;
            p.simulator = sources->setup.data.simulator;
            p.setup = path.check.mm == delaycalc::late;
            p.startpoint = pin(path.points.front());
            p.endpoint = pin(path.points.back());
            p.start_rise = path.points.front().rf == delaycalc::rise;
            p.end_rise = path.points.back().rf == delaycalc::rise;
            p.slack = path.slack();
            if (types.stage)
                for (Result<Deck> &deck : writer.stages(path))
                    p.decks.push_back({std::format("{}_s{}", name, p.decks.size() + 1), std::move(deck)});
            if (types.path)
                p.decks.push_back({name + "_path", writer.path(path)});
            if (behind)
                for (auto &[stage, deck] : writer.crosstalk(path, behind))
                    p.decks.push_back({std::format("{}_x{}", name, stage), std::move(deck)});
            // A clock made at the register's own pin has no way there.
            if (types.clock && path.capture_clock.size() > 1)
                p.decks.push_back({name + "_clock", writer.capture_clock(path)});
            // An output delay, or a limit from the constraints, has nothing to simulate.
            if (types.constraint && path.check.check != graph::none)
                p.decks.push_back({name + "_constraint", writer.constraint(path)});
        }
        return out;
    }

    Result<std::vector<PathDecks>> glitch_decks(Engine &engine, const le::ReadView &view, le::StaSpiceSetupId setup, le::StaScenarioId scenario,
                                                std::span<const GlitchPoint> glitches, const DeckOptions &options, int first)
    {
        const le::Root &root = view.root();
        const le::StaScenarioData &data = *root.get_sta_scenario(scenario);
        const auto sources = Sources::of(engine, view, setup, data, scenario);
        if (!sources)
            return std::unexpected(sources.error());
        const auto all = engine.glitches(view, scenario);
        if (!all)
            return std::unexpected(all.error());
        const auto &graph = sources->delays->graph();
        std::map<std::pair<netlist::Index, le::StaGlitchType>, const si::Glitch *> worst;
        for (const si::Glitch &g : (*all)->all())
        {
            const si::Glitch *&one = worst[{graph.vertices()[graph.edges()[g.edge].to].pin, si::glitch_type(g.region)}];
            if (!one || std::tuple(!g.fails(), g.slack(), g.edge) < std::tuple(!one->fails(), one->slack(), one->edge))
                one = &g;
        }
        DeckWriter writer = sources->writer(root, data, options);
        std::vector<PathDecks> out;
        for (const GlitchPoint &wanted : glitches)
        {
            const auto found = worst.find({graph.netlist().find_pin(wanted.receiver), wanted.type});
            if (found == worst.end())
                return fail("STA-SPC-018", std::format("{} has no {} glitch in scenario {}", wanted.receiver, le::to_string(wanted.type), data.name));
            const auto detail = (*all)->detail(*found->second);
            if (!detail)
                return std::unexpected(detail.error());
            PathDecks &p = out.emplace_back();
            p.scenario = data.name;
            p.spice_setup = sources->setup.data.name;
            p.simulator = sources->setup.data.simulator;
            p.decks.push_back({std::format("g{}", first++), writer.glitch(*detail), std::nullopt, wanted});
        }
        return out;
    }

    std::string manifest(std::span<const PathDecks> paths)
    {
        const auto edge = [](bool rise) { return std::string(rise ? "rise" : "fall"); };
        std::string out = "# STA's SPICE decks: what each one measures, and STA's nominal values.\n"
                          "# Times are in seconds, heights in volts. A measure is a name, what it is, from which pin and edge,\n"
                          "# to which pin and edge, and STA's value. A margin is found with many values of the\n"
                          "# deck's sta_margin; -search says between which, and what passes.\n";
        for (const PathDecks &p : paths)
            for (const NamedDeck &d : p.decks)
            {
                std::vector<std::string> words{"sta_spice_deck", "-deck", d.name + ".sp"};
                const auto add = [&](const char *flag, std::string value)
                {
                    words.emplace_back(flag);
                    words.push_back(std::move(value));
                };
                if (d.deck)
                    add("-type", std::string(to_string(d.deck->type)));
                add("-setup", p.spice_setup);
                add("-simulator", std::string(le::to_string(p.simulator)));
                if (d.point)
                {
                    add("-library", d.point->library);
                    add("-cell", d.point->cell);
                    add("-when", d.point->when);
                    add("-slew", number(d.point->slew));
                    if (d.point->related_slew)
                        add("-related_slew", number(*d.point->related_slew));
                    add("-load", number(d.point->load));
                    if (d.point->volts)
                    {
                        add("-library_above", d.point->library_above);
                        add("-voltage", number(*d.point->volts));
                    }
                }
                else if (d.glitch)
                {
                    add("-scenario", p.scenario);
                    add("-net", d.glitch->net);
                    add("-receiver", d.glitch->receiver);
                    add("-glitch", std::string(le::to_string(d.glitch->type)));
                }
                else
                {
                    add("-scenario", p.scenario);
                    add("-check", p.setup ? "setup" : "hold");
                    add("-startpoint", p.startpoint);
                    add("-start_edge", edge(p.start_rise));
                    add("-endpoint", p.endpoint);
                    add("-end_edge", edge(p.end_rise));
                    add("-slack", number(p.slack));
                }
                if (d.deck)
                {
                    std::vector<std::string> measures;
                    for (const Quantity &q : d.deck->quantities)
                        measures.push_back(util::join_tcl_list(
                            std::vector<std::string>{q.name, std::string(to_string(q.kind)), q.from, edge(q.from_rise), q.to, edge(q.to_rise), number(q.value)}));
                    add("-measures", util::join_tcl_list(measures));
                    if (const auto &c = d.deck->constraint)
                    {
                        std::vector<std::string> search{"ample",    number(c->ample),   "none",             number(c->none),
                                                        "value",    number(c->value),   "resolution",       number(c->resolution),
                                                        "pushout",  number(c->pushout), "glitch_threshold", number(c->glitch_threshold),
                                                        "switches", c->switches ? "1" : "0", "low",         number(c->low),
                                                        "high",     number(c->high),    "ends_high",        c->ends_high ? "1" : "0"};
                        if (!std::isnan(c->slack_at_none))
                            search.insert(search.end(), {"slack_at_none", number(c->slack_at_none)});
                        if (std::isfinite(c->most_slack))
                            search.insert(search.end(), {"most_slack", number(c->most_slack)});
                        add("-search", util::join_tcl_list(search));
                    }
                }
                else
                    add("-error", d.deck.error().id + " " + d.deck.error().text);
                out += util::join_tcl_list(words) + "\n";
            }
        return out;
    }

    std::string run_script(std::span<const PathDecks> paths, const std::vector<std::string> &command)
    {
        const auto quoted = [](const std::string &word)
        {
            std::string out = "'";
            for (const char c : word)
                out += c == '\'' ? std::string("'\\''") : std::string(1, c);
            return out + "'";
        };
        std::string out = "#!/bin/sh\n# Simulates each deck once. STA's own command reads the results; this is for a look at them.\ncd \"$(dirname \"$0\")\" || exit 1\n";
        // A program's relative path is from here, not from the script's directory.
        std::vector<std::string> from_there = command;
        std::error_code error;
        if (!command.empty() && command.front().contains('/'))
            if (const auto program = std::filesystem::absolute(command.front(), error); !error)
                from_there.front() = program.string();
        for (const PathDecks &p : paths)
            for (const NamedDeck &d : p.decks)
                if (d.deck)
                {
                    std::string line;
                    for (const std::string &word : command_for(from_there, d.name + ".sp", d.name + ".log", "."))
                        line += (line.empty() ? "" : " ") + quoted(word);
                    out += line + "\n";
                }
        return out;
    }

    Result<void> write_decks(const std::string &directory, std::span<const PathDecks> paths, const std::vector<std::string> &command)
    {
        const std::filesystem::path to = directory;
        std::error_code error;
        std::filesystem::create_directories(to, error);
        if (error)
            return fail("STA-SPC-014", std::format("can't make {}: {}", directory, error.message()));
        const auto write = [&](const std::string &name, const std::string &text) -> Result<void>
        {
            std::ofstream out(to / name, std::ios::binary);
            out << text;
            out.close();
            if (!out)
                return fail("STA-SPC-014", std::format("can't write {}", (to / name).string()));
            return {};
        };
        for (const char *old : {"manifest.tcl", "results.tcl"})
            std::filesystem::remove(to / old, error);
        for (const PathDecks &p : paths)
            for (const NamedDeck &d : p.decks)
                if (d.deck)
                    if (auto done = write(d.name + ".sp", d.deck->text); !done)
                        return done;
        if (auto done = write("run_all.sh", run_script(paths, command)); !done)
            return done;
        std::filesystem::permissions(to / "run_all.sh", std::filesystem::perms::owner_exec, std::filesystem::perm_options::add, error);
        // Last, so that it names no deck that isn't there.
        return write("manifest.tcl", manifest(paths));
    }
}
