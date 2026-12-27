#include "spice/deck_set.hpp"

#include "spice/circuit.hpp"
#include "util/tcl_list.hpp"

#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <system_error>
#include <utility>

namespace sta::spice
{
    Result<std::vector<PathDecks>> path_decks(Engine &engine, const le::ReadView &view, le::StaSpiceSetupId setup, le::StaScenarioId scenario,
                                              std::span<const search::TimingPath> paths, const DeckTypes &types, const DeckOptions &options, int first)
    {
        const le::Root &root = view.root();
        const le::StaScenarioData &data = *root.get_sta_scenario(scenario);
        const auto at = setup_at(root, setup, data.corner);
        if (!at)
            return std::unexpected(at.error());
        const auto netlists = CellNetlists::read(at->cell_netlists);
        if (!netlists)
            return std::unexpected(netlists.error());
        const auto delays = engine.delay_calc(view, scenario);
        if (!delays)
            return std::unexpected(delays.error());
        const auto parasitics = engine.parasitics(view);
        if (!parasitics)
            return std::unexpected(parasitics.error());
        const auto mode = engine.mode_graph(view, data.mode);
        if (!mode)
            return std::unexpected(mode.error());

        DeckWriter writer({root, *at, *netlists, data.corner, data.name, **delays, **parasitics, *mode->arcs, options});
        const auto &vertices = (*delays)->graph().vertices();
        const auto pin = [&](const search::PathPoint &p) { return (*delays)->graph().netlist().pin_name(vertices[p.vertex].pin); };
        std::vector<PathDecks> out;
        for (const search::TimingPath &path : paths)
        {
            const std::string name = std::format("p{}", first++);
            PathDecks &p = out.emplace_back();
            p.scenario = data.name;
            p.spice_setup = at->data.name;
            p.simulator = at->data.simulator;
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
            // A clock made at the register's own pin has no way there.
            if (types.clock && path.capture_clock.size() > 1)
                p.decks.push_back({name + "_clock", writer.capture_clock(path)});
            // An output delay, or a limit from the constraints, has nothing to simulate.
            if (types.constraint && path.check.check != graph::none)
                p.decks.push_back({name + "_constraint", writer.constraint(path)});
        }
        return out;
    }

    std::string manifest(std::span<const PathDecks> paths)
    {
        const auto edge = [](bool rise) { return std::string(rise ? "rise" : "fall"); };
        std::string out = "# STA's SPICE decks: what each one measures, and STA's nominal values.\n"
                          "# Times are in seconds. A measure is a name, what it is, from which pin and edge,\n"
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
