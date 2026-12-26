#include "spice/constraint.hpp"

#include "delaycalc/ceff.hpp"
#include "spice/runner.hpp"
#include "spice/sensitize.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>

namespace sta::spice
{
    using delaycalc::fall;
    using delaycalc::rise;
    using delaycalc::Thresholds;

    namespace
    {
        const std::string parameter = "sta_margin";

        // Settled within a tenth of the swing.
        constexpr double settled = 0.1;

        // Adds a transition that crosses its threshold at `time`.
        void add_edge(std::vector<std::pair<double, double>> &wave, const Shape &shape, double threshold, double time, const Swing &swing, bool to)
        {
            const double from_volts = swing.rail(!to).volts, volts = swing.rail(to).volts, begin = time - when(shape, threshold);
            for (const auto &[fraction, at] : shape)
                wave.emplace_back(begin + at, from_volts + fraction * (volts - from_volts));
        }
    }

    std::optional<double> check_value(const liberty::CompiledArc &arc, const Thresholds &thresholds, int related_rf, int rf, double related_slew, double constrained_slew)
    {
        const auto *table = arc.table(rf == rise ? le::LibertyTableKind::RISE_CONSTRAINT : le::LibertyTableKind::FALL_CONSTRAINT);
        if (!table)
            return std::nullopt;
        return delaycalc::lookup(*table, {.related_transition = thresholds.to_table(related_slew, related_rf), .constrained_transition = thresholds.to_table(constrained_slew, rf)}).value;
    }

    bool ConstraintDeck::adjustable() const { return text.find(std::format(".param {}=", parameter)) != std::string::npos; }

    std::string ConstraintDeck::at(double margin) const
    {
        const std::string line = std::format(".param {}=", parameter);
        const std::size_t from = text.find(line) + line.size();
        return text.substr(0, from) + number(margin) + text.substr(text.find('\n', from));
    }

    Result<Capture> ConstraintDeck::read(const Measurements &results) const
    {
        const auto find = [&](std::string_view name) -> std::optional<double>
        {
            for (const Measurement &m : results)
                if (m.name == name)
                    return m.value;
            return std::nullopt;
        };
        const auto pair = find("t_pair"), end = find("v_end"), least = find("v_least"), most = find("v_most");
        if (!pair || !end || !least || !most)
            return fail("STA-SPC-007", "the results don't have the time between the check's edges and the output's voltages");
        const double swing = high - low, wanted = ends_high ? high : low;
        Capture out{.margin = *pair};
        out.level = std::abs(*end - wanted) <= settled * swing;
        if (switches)
            out.delay = find("d_out");
        else
            out.glitch = std::max(0.0, (ends_high ? high - *least : *most - low) / swing);
        return out;
    }

    bool ConstraintDeck::passes(const Capture &at, const Capture &ample) const
    {
        if (!at.level || !ample.level)
            return false;
        if (!switches)
            return at.glitch <= glitch_threshold;
        return at.delay && ample.delay && *at.delay <= *ample.delay + pushout * std::abs(*ample.delay);
    }

    void set_slack(ConstraintDeck &deck, const search::Check &check)
    {
        if (check.mm == delaycalc::early)
        {
            deck.slack_at_none = check.slack() + check.value;
            return;
        }
        deck.slack_at_none = check.required + check.limited + check.value - check.arrival - check.margin();
        deck.most_slack = check.required - check.credit + check.most_credit - check.arrival - check.margin();
    }

    Result<ConstraintDeck> constraint_deck(const Setup &setup, CheckBench check)
    {
        const liberty::CompiledCell &cell = *check.cell.cell;
        const liberty::CompiledArc &arc = check.arc;
        const Sensitization &way = check.way;
        Circuit &circuit = check.bench.circuit;
        const Thresholds thresholds = Thresholds::of(check.cell.library);
        const int related_rf = check.related_rise ? rise : fall, rf = check.constrained_rise ? rise : fall;

        // What the output does in the pair's window: switch with the edge that makes it,
        // or stay.
        const Level first = way.levels[way.levels.size() - 3], middle = way.levels[way.levels.size() - 2], last = way.levels.back();
        if (last == Level::floating || (first != last && (first == Level::floating || middle == Level::floating)))
            return fail("STA-SPC-010", std::format("{}: an output that is switched off has no level to measure", check.name));

        // The slowest way through the cell, from its own tables.
        double slowest = std::max(check.related.slew, check.constrained.slew), total = 0;
        for (const auto &other : cell.arcs)
            if (other.to_pin == way.output)
                for (const int from : {rise, fall})
                    for (const int to : {rise, fall})
                        if (const auto t = delaycalc::arc_delay(other, thresholds, from, to, slowest, check.load))
                        {
                            total = std::max(total, t->delay);
                            slowest = std::max(slowest, std::min(t->slew, 10 * total));
                        }
        // A check is well under a clock-to-output delay and the slews. Everything before
        // the pair has a gap to settle in, and the pair a span to either side.
        const double lags = std::max(check.related.lag, 0.0) + std::max(check.constrained.lag, 0.0);
        const double span = total + lags + 2 * slowest + 100e-12, gap = 2 * (total + lags) + 4 * slowest + 100e-12;

        ConstraintDeck out;
        out.ample = span;
        out.none = -span;
        out.value = check.value;
        out.resolution = setup.data.resolution;
        out.pushout = setup.data.pushout;
        out.glitch_threshold = setup.data.glitch_threshold;

        const std::size_t before = way.changes.size() - 2;
        const bool constrained_first = way.changes[before].pin == arc.to_pin;
        const double related = static_cast<double>(before + 1) * gap + span;
        struct Source
        {
            std::string node;
            Swing swing;
            bool inverted = false;
            double slew = 0;
            std::vector<std::pair<double, double>> wave;
        };
        std::map<int, Source> sources;
        const auto start = [&](int pin, Source source)
        {
            source.wave = {{0, source.swing.rail(*way.start[pin] != source.inverted).volts}};
            sources.emplace(pin, std::move(source));
        };
        for (const auto &[pin, own] : {std::pair(arc.from_pin, &check.related), std::pair(arc.to_pin, &check.constrained)})
            start(pin, {own->source, own->source_swing, own->inverted, own->slew, {}});
        for (std::size_t c = 0; c < before; ++c)
        {
            const Change &change = way.changes[c];
            if (!sources.contains(change.pin))
            {
                auto swing = check.bench.swing(check.cell, change.pin);
                if (!swing)
                    return std::unexpected(swing.error());
                check.nodes[change.pin] = circuit.name(std::format("{}_{}", check.name, cell.pins[change.pin].name));
                start(change.pin, {check.nodes[change.pin], std::move(*swing), false, check.constrained.slew, {}});
            }
            Source &source = sources.at(change.pin);
            add_edge(source.wave, ramp(source.slew), 0.5, static_cast<double>(c + 1) * gap, source.swing, change.rise != source.inverted);
        }
        Source &still = sources.at(arc.from_pin), &moves = sources.at(arc.to_pin);
        add_edge(still.wave, check.related.shape, check.related.crossing, related - check.related.lag, still.swing, check.related_rise != still.inverted);
        std::vector<std::pair<double, double>> edge;
        add_edge(edge, check.constrained.shape, check.constrained.crossing, related - check.constrained.lag, moves.swing, check.constrained_rise != moves.inverted);
        circuit.parameter(parameter, out.ample);
        for (const auto &[pin, source] : sources)
        {
            circuit.comment(std::format("{} {}", check.name, cell.pins[pin].name));
            if (&source == &moves)
                circuit.source(source.node, source.wave, edge, parameter, constrained_first ? -1 : 1);
            else
                circuit.source(source.node, source.wave);
        }

        const auto swing = check.bench.swing(check.cell, way.output), related_swing = check.bench.swing(check.cell, arc.from_pin),
                   constrained_swing = check.bench.swing(check.cell, arc.to_pin);
        for (const auto *s : {&swing, &related_swing, &constrained_swing})
            if (!*s)
                return std::unexpected(s->error());
        const std::string node = check.nodes[way.output];
        if (auto done = check.bench.place(check.cell, check.name, std::move(check.nodes), way.start); !done)
            return std::unexpected(done.error());

        out.low = swing->low.volts;
        out.high = swing->high.volts;
        out.ends_high = last == Level::high;
        out.switches = first != last;
        const double from = related - span - slowest - lags, end = related + span + gap;
        const Crossing at_related{check.related.pin, related_swing->at(thresholds.input[related_rf]), check.related_rise},
            at_constrained{check.constrained.pin, constrained_swing->at(thresholds.input[rf]), check.constrained_rise};
        circuit.measure("t_pair", constrained_first ? at_constrained : at_related, constrained_first ? at_related : at_constrained, from);
        if (out.switches)
        {
            // From the second edge where that makes it switch, else from the first.
            const bool by_related = (middle != last) == constrained_first;
            const int to = out.ends_high ? rise : fall;
            circuit.measure("d_out", by_related ? at_related : at_constrained, {node, swing->at(thresholds.output[to]), out.ends_high}, from);
        }
        circuit.voltage("v_end", node, end);
        circuit.extreme("v_least", node, false, from, end);
        circuit.extreme("v_most", node, true, from, end);

        const std::vector<std::string> title{std::format("STA {} deck: {} {} {} against {} {}", le::to_string(arc.timing_type), check.name, cell.pins[arc.to_pin].name,
                                                         rf == rise ? "rise" : "fall", cell.pins[arc.from_pin].name, related_rf == rise ? "rise" : "fall"),
                                             check.where, std::format("{} is how long the first edge comes before the second. STA's limit: {} s", parameter, number(out.value))};
        out.text = circuit.text(title, run_end(end, still.wave.back().first, setup.data.step));
        return out;
    }

    Result<ConstraintDeck> constraint_deck(const le::Root &root, const Setup &setup, const CellNetlists &netlists, le::StaCornerId corner, const ConstraintPoint &point)
    {
        const liberty::CompiledCell &cell = point.cell;
        const liberty::CompiledArc &arc = point.arc;
        const int related_rf = point.related_rise ? rise : fall, rf = point.constrained_rise ? rise : fall;
        const Thresholds thresholds = Thresholds::of(&point.library);
        const auto logic = CellLogic::build(root, cell);
        if (!logic)
            return std::unexpected(logic.error());
        const auto way = sensitize(*logic, cell, arc, point.related_rise, point.constrained_rise);
        if (!way)
            return std::unexpected(way.error());
        const auto value = check_value(arc, thresholds, related_rf, rf, point.related_slew, point.constrained_slew);
        if (!value)
            return fail("STA-SPC-010", std::format("cell {}: the check has no table for this transition", cell.name));
        Bench bench(root, setup, netlists, corner);
        const auto placed = bench.find(cell, point.library);
        if (!placed)
            return std::unexpected(placed.error());
        std::vector<std::string> nodes(cell.pins.size());
        const auto drive = [&](int pin, int edge, double slew) -> Result<PairPin>
        {
            auto swing = bench.swing(*placed, pin);
            if (!swing)
                return std::unexpected(swing.error());
            slew = std::max(slew, setup.data.step);
            const std::string node = nodes[pin] = bench.circuit.name(cell.pins[pin].name);
            return PairPin{.source = node,
                           .source_swing = std::move(*swing),
                           .shape = driver_shape(point.library, thresholds, cell.pins[pin], edge, slew),
                           .crossing = delaycalc::progress(thresholds.input[edge], edge),
                           .pin = node,
                           .slew = slew};
        };
        auto related = drive(arc.from_pin, related_rf, point.related_slew), constrained = drive(arc.to_pin, rf, point.constrained_slew);
        if (!related || !constrained)
            return std::unexpected((related ? constrained : related).error());
        nodes[way->output] = bench.circuit.name(cell.pins[way->output].name);
        bench.circuit.capacitor(nodes[way->output], point.load);
        std::string where = std::format("Cell {} of library {}{}{}, slews {} s and {} s (0 to 100 %), load {} F", cell.name, point.library.name(), arc.when.empty() ? "" : " when ",
                                        arc.when, number(constrained->slew), number(related->slew), number(point.load));
        return constraint_deck(setup, {bench, *placed, arc, *way, point.related_rise, point.constrained_rise, std::move(*related), std::move(*constrained), std::move(nodes), point.load,
                                       cell.name, std::move(where), *value});
    }

    std::vector<Result<Constraint>> measure_constraints(std::span<const ConstraintDeck> decks, std::span<const std::string> names, const Setup &setup,
                                                        const std::string &directory, std::size_t at_once)
    {
        // The simulators run in the directory, so a name has to mean the same there.
        std::error_code unknown;
        const std::filesystem::path absolute = std::filesystem::absolute(directory, unknown);
        const std::string where = unknown ? directory : absolute.string();
        std::vector<MarginSearch> searches;
        for (const ConstraintDeck &d : decks)
            searches.emplace_back(d.ample, d.none, d.resolution);
        std::vector<std::optional<Capture>> ample(decks.size());
        std::vector<double> margins(decks.size()); // of the last that passed, which came closest
        std::vector<int> tries(decks.size());
        run_searches(searches,
                     [&](std::span<const Try> wanted)
                     {
                         std::vector<Job> jobs;
                         std::vector<std::string> files, logs;
                         std::vector<bool> written;
                         for (const Try &t : wanted)
                         {
                             const std::string name = (std::filesystem::path(where) / std::format("{}_{}", names[t.search], ++tries[t.search])).string();
                             std::ofstream file(name + ".sp", std::ios::binary);
                             file << decks[t.search].at(t.margin);
                             file.close();
                             written.push_back(static_cast<bool>(file));
                             files.push_back(name + ".sp");
                             logs.push_back(name + ".log");
                             // Results left by an earlier run aren't this one's.
                             std::error_code ignored;
                             std::filesystem::remove(results_file(setup.data.simulator, files.back(), logs.back()), ignored);
                             // One that couldn't be written isn't run.
                             if (written.back())
                                 jobs.push_back({.command = command_for(setup.command, files.back(), logs.back(), where), .directory = where, .output = "", .time_limit = setup.data.time_limit});
                         }
                         const std::vector<Outcome> outcomes = run_jobs(jobs, at_once);
                         std::vector<Result<bool>> out;
                         std::size_t job = 0;
                         for (std::size_t i = 0; i < wanted.size(); ++i)
                         {
                             const std::size_t d = wanted[i].search;
                             if (!written[i])
                             {
                                 out.push_back(fail("STA-SPC-014", std::format("can't write {}", files[i])));
                                 continue;
                             }
                             if (const Outcome &o = outcomes[job++]; o.status != Outcome::Status::done)
                             {
                                 out.push_back(fail("STA-SPC-016", std::format("the simulation of {} didn't work: {}", files[i], o.why)));
                                 continue;
                             }
                             const auto results = read_results(setup.data.simulator, results_file(setup.data.simulator, files[i], logs[i]));
                             if (!results)
                             {
                                 out.push_back(std::unexpected(results.error()));
                                 continue;
                             }
                             const auto capture = decks[d].read(results->front());
                             if (!capture)
                             {
                                 out.push_back(std::unexpected(capture.error()));
                                 continue;
                             }
                             if (!ample[d])
                                 ample[d] = *capture;
                             out.push_back(decks[d].passes(*capture, *ample[d]));
                             if (*out.back())
                                 margins[d] = capture->margin;
                         }
                         return out;
                     });
        std::vector<Result<Constraint>> out;
        for (std::size_t i = 0; i < searches.size(); ++i)
            if (const auto limit = searches[i].limit())
                out.push_back(Constraint{margins[i], searches[i].tries()});
            else
                out.push_back(std::unexpected(limit.error()));
        return out;
    }
}
