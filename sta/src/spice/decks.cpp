#include "spice/decks.hpp"

#include "delaycalc/ceff.hpp"
#include "parasitics/topology.hpp"
#include "spice/bench.hpp"
#include "spice/chain.hpp"
#include "spice/sensitize.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <optional>
#include <set>
#include <utility>

namespace sta::spice
{
    namespace
    {
        using delaycalc::fall;
        using delaycalc::progress;
        using delaycalc::rise;
        using delaycalc::Thresholds;
        using graph::VertexId;
        using liberty::CompiledCell;
        using liberty::CompiledLibrary;
        using netlist::Index;
        using search::PathPoint;

        const char *edge_name(bool rise) { return rise ? "rise" : "fall"; }

        // When a deck's changes happen: one every `gap`, the first after one.
        struct Schedule
        {
            Chain chain;
            double gap = 0;
            double slew = 0;      // of every change, canonical
            Shape source[2] = {}; // the source's, by edge; empty for a ramp

            double at(std::size_t phase) const { return static_cast<double>(phase + 1) * gap; }
            double measured() const { return at(chain.phases.size() - 1); }
            double stop(double step) const
            {
                const Shape &own = source[chain.phases.back().rise ? rise : fall];
                return run_end(at(chain.phases.size()), measured() + (own.empty() ? slew : own.back().second), step);
            }
            // The waveform of the source (link -1) or of another input.
            std::vector<std::pair<double, double>> wave(int link, int pin, bool start, const Swing &swing) const
            {
                std::vector<std::pair<double, double>> out{{0, swing.rail(start).volts}};
                for (std::size_t p = 0; p < chain.phases.size(); ++p)
                    if (const Phase &phase = chain.phases[p]; phase.link == link && (link < 0 || phase.pin == pin))
                    {
                        const Shape &own = source[phase.rise ? rise : fall];
                        const double from = swing.rail(!phase.rise).volts, to = swing.rail(phase.rise).volts;
                        for (const auto &[fraction, time] : link < 0 && !own.empty() ? own : ramp(slew))
                            out.emplace_back(at(p) + time, from + fraction * (to - from));
                    }
                return out;
            }
        };

        // Long enough for everything to settle after each change: `total` is the whole
        // row's delay, `slowest` its slowest slew.
        double gap(double total, double slowest) { return 2 * std::max(total, 0.0) + 4 * slowest + 100e-12; }

        std::string transition(const std::string &pin, bool rise) { return pin + " " + edge_name(rise); }

        std::vector<std::string> title(DeckType type, const Quantity &last, const std::string &where, std::span<const Quantity> quantities)
        {
            std::vector<std::string> out{std::format("STA {} deck: {} to {}", to_string(type), transition(last.from, last.from_rise), transition(last.to, last.to_rise)), where,
                                         "Measured, with STA's nominal value in seconds:"};
            for (const Quantity &q : quantities)
                out.push_back(q.kind == Quantity::Kind::slew
                                  ? std::format("  {} = {} {} {}", q.name, number(q.value), to_string(q.kind), transition(q.to, q.to_rise))
                                  : std::format("  {} = {} {} {} to {}", q.name, number(q.value), to_string(q.kind), transition(q.from, q.from_rise), transition(q.to, q.to_rise)));
            return out;
        }

        // Where a pin's transition is measured.
        struct Probe
        {
            std::string node, pin;
            Swing swing;
            const Thresholds *thresholds = nullptr;
            bool rise = false;
            bool driver = false; // measured with its library's output thresholds

            Crossing delay() const { return {node, swing.at((driver ? thresholds->output : thresholds->input)[rise ? delaycalc::rise : fall]), rise}; }
            Crossing slew(bool first) const
            {
                const int rf = rise ? delaycalc::rise : fall;
                return {node, swing.at(first == rise ? thresholds->lower[rf] : thresholds->upper[rf]), rise};
            }
            // A canonical slew between those two.
            double measured(double canonical) const
            {
                const int rf = rise ? delaycalc::rise : fall;
                return canonical * (thresholds->upper[rf] - thresholds->lower[rf]);
            }
        };

        // What a deck measures, collected with STA's values.
        struct Measured
        {
            Circuit &circuit;
            double start;
            std::vector<Quantity> quantities;

            void delay(Quantity::Kind kind, int n, const Probe &from, const Probe &to, double value)
            {
                add({kind, std::format("{}_{}", kind == Quantity::Kind::arrival ? "a" : "d", n), from.pin, to.pin, from.rise, to.rise, value}, from.delay(), to.delay());
            }
            void slew(int n, const Probe &at, double canonical)
            {
                add({Quantity::Kind::slew, std::format("s_{}", n), at.pin, at.pin, at.rise, at.rise, at.measured(canonical)}, at.slew(true), at.slew(false));
            }

        private:
            void add(Quantity quantity, const Crossing &from, const Crossing &to)
            {
                circuit.measure(quantity.name, from, to, start);
                quantities.push_back(std::move(quantity));
            }
        };
    }

    std::string_view to_string(DeckType type)
    {
        switch (type)
        {
        case DeckType::stage:
            return "stage";
        case DeckType::path:
            return "path";
        case DeckType::clock:
            return "clock";
        case DeckType::constraint:
            return "constraint";
        case DeckType::arc:
            return "arc";
        }
        return "";
    }

    std::string_view to_string(Quantity::Kind kind)
    {
        switch (kind)
        {
        case Quantity::Kind::delay:
            return "delay";
        case Quantity::Kind::slew:
            return "slew";
        case Quantity::Kind::arrival:
            return "arrival";
        case Quantity::Kind::margin:
            return "margin";
        }
        return "";
    }

    const Result<CellLogic> &DeckWriter::logic(const CompiledCell &cell)
    {
        const auto found = logic_.find(&cell);
        return found != logic_.end() ? found->second : logic_.emplace(&cell, CellLogic::build(in_.root, cell)).first->second;
    }

    // One deck over consecutive points of a path: a stage, or all of them.
    class PathDeck
    {
    public:
        PathDeck(DeckWriter &writer, int mm)
            : w_(writer), in_(writer.in_), d_(in_.delays), g_(d_.graph()), n_(g_.netlist()), mm_(mm), bench_(in_.root, in_.setup, in_.netlists, in_.corner)
        {
        }

        // `slew`: the first point's, canonical. A stage is measured at every load of
        // its net, else each point is.
        Result<Deck> make(DeckType type, std::span<const PathPoint> points, double slew)
        {
            slew = std::max(slew, in_.setup.data.step);
            // The cells, and what each does.
            std::vector<Link> links;
            for (std::size_t i = 1; i < points.size(); ++i)
                if (is_cell(points[i]))
                {
                    auto link = link_of(points[i - 1], points[i]);
                    if (!link)
                        return std::unexpected(link.error());
                    links.push_back(std::move(*link));
                    on_path_.insert(pin_of(points[i]).instance);
                }
            auto phases = chain(links, points.front().rf == rise);
            if (!phases)
                return std::unexpected(phases.error());

            // STA's values along it.
            std::vector<Timing> timing{{0, slew}};
            double slowest = slew;
            for (std::size_t i = 1; i < points.size(); ++i)
            {
                const auto t = nominal(points[i], points[i - 1].rf, timing.back().slew);
                if (!t)
                    return fail("STA-SPC-010", std::format("{} to {} has no delay in this corner", n_.pin_name(g_.vertices()[points[i - 1].vertex].pin),
                                                           n_.pin_name(g_.vertices()[points[i].vertex].pin)));
                slowest = std::max(slowest, t->slew);
                timing.push_back({timing.back().delay + t->delay, t->slew});
            }
            std::vector<std::pair<PathPoint, Timing>> loads;
            double total = timing.back().delay;
            if (type == DeckType::stage)
                g_.for_each_out(points.back().vertex,
                                [&](graph::EdgeId e)
                                {
                                    const PathPoint load{.vertex = g_.edges()[e].to, .rf = points.back().rf, .edge = e};
                                    if (g_.edges()[e].kind != graph::EdgeKind::net)
                                        return;
                                    const auto t = nominal(load, load.rf, timing.back().slew);
                                    if (!t)
                                        return;
                                    loads.emplace_back(load, *t);
                                    slowest = std::max(slowest, t->slew);
                                    total = std::max(total, timing.back().delay + t->delay);
                                });
            Schedule schedule{std::move(*phases), gap(total, slowest), slew};
            if (points.size() > 1 && is_cell(points[1]))
                for (const int rf : {rise, fall})
                {
                    const Index pin = pin_index(points.front()), instance = n_.pins()[pin].instance;
                    schedule.source[rf] = driver_shape(*d_.binding(mm_).libraries[instance], d_.thresholds(mm_, instance), *d_.lib_pin(pin, mm_), rf, slew);
                }

            const auto laid = lay(points, links, schedule,
                                  [&](const std::string &node, const Swing &swing)
                                  {
                                      bench_.circuit.comment(std::format("{}: {} at {} s", n_.pin_name(pin_index(points.front())), edge_name(points.front().rf == rise),
                                                                         number(schedule.measured())));
                                      bench_.circuit.source(node, schedule.wave(-1, -1, schedule.chain.start, swing));
                                  });
            if (!laid)
                return std::unexpected(laid.error());
            const std::vector<Probe> &probes = *laid;

            Measured measured{bench_.circuit, schedule.measured(), {}};
            if (type == DeckType::stage)
            {
                if (points.size() > 1)
                {
                    measured.delay(Quantity::Kind::delay, 0, probes.front(), probes.back(), timing.back().delay);
                    measured.slew(0, probes.back(), timing.back().slew);
                }
                int n = 0;
                for (const auto &[load, t] : loads)
                {
                    const auto at = probe_of(load, nodes_.at(pin_index(load)));
                    if (!at)
                        return std::unexpected(at.error());
                    measured.delay(Quantity::Kind::delay, ++n, probes.front(), *at, timing.back().delay + t.delay);
                    measured.slew(n, *at, t.slew);
                }
            }
            else
                for (std::size_t i = 1; i < points.size(); ++i)
                {
                    const int n = static_cast<int>(i);
                    measured.delay(Quantity::Kind::arrival, n, probes.front(), probes[i], timing[i].delay);
                    measured.delay(Quantity::Kind::delay, n, probes[i - 1], probes[i], timing[i].delay - timing[i - 1].delay);
                    measured.slew(n, probes[i], timing[i].slew);
                }
            Quantity whole{.from = probes.front().pin, .to = probes.back().pin, .from_rise = probes.front().rise, .to_rise = probes.back().rise};
            const auto lines = title(type, whole, std::format("Scenario {}, {} delays", in_.scenario, mm_ == delaycalc::late ? "late" : "early"), measured.quantities);
            return Deck{type, bench_.circuit.text(lines, schedule.stop(in_.setup.data.step)), std::move(measured.quantities), {}};
        }

        // The check at the end of a path (DeckWriter::constraint).
        Result<Deck> constraint(const search::TimingPath &path, bool clock_tree)
        {
            const search::Check &check = path.check;
            const std::string end = n_.pin_name(pin_index(path.points.back()));
            if (check.check == graph::none || d_.binding(mm_).check_arc(check.check) < 0)
                return fail("STA-SPC-010", std::format("{}: no library check to measure", end));
            const graph::CheckArc &at = g_.checks()[check.check];
            const CompiledCell &cell = *cell_of(at.instance);
            const liberty::CompiledArc &arc = cell.arcs[static_cast<std::size_t>(d_.binding(mm_).check_arc(check.check))];
            const std::string &name = n_.instances()[at.instance].name;
            const int own_mm = mm_, related_mm = 1 - mm_;
            const int rf = check.rf, related_rf = check.clock_vertex == graph::none ? check.against_rf : check.clock_rf;
            const auto netlisted = netlisted_of(at.instance);
            if (!netlisted)
                return std::unexpected(netlisted.error());
            const Result<CellLogic> &logic = w_.logic(cell);
            if (!logic)
                return std::unexpected(logic.error());
            const auto way = sensitize(*logic, cell, arc, related_rf == rise, rf == rise, constants(at.instance));
            if (!way)
                return fail(way.error().id, std::format("{}: {}", name, way.error().text));
            const double slew = d_.slew(at.constrained, own_mm, rf), related_slew = d_.slew(at.related, related_mm, related_rf);
            const auto value = check_value(arc, d_.thresholds(own_mm, at.instance), related_rf, rf, related_slew, slew);
            if (!value)
                return fail("STA-SPC-010", std::format("{}: the check has no table for this transition", end));

            // What drives the two pins: the path's last cell, and the clock's from the last
            // that takes more than its input to switch.
            const PathPoint pin{.vertex = at.constrained, .rf = rf}, related_pin{.vertex = at.related, .rf = related_rf};
            std::span<const PathPoint> data(&pin, 1), clock(&related_pin, 1);
            if (path.points.size() > 1)
                data = path.points;
            if (clock_tree && path.capture_clock.size() > 1 && path.capture_clock.back().vertex == at.related && path.capture_clock.back().rf == related_rf)
                clock = path.capture_clock;
            std::vector<Link> data_links, clock_links;
            const auto trim = [&](std::span<const PathPoint> &points, std::vector<Link> &links, std::size_t most, bool start) -> Result<void>
            {
                // `start`: the last point's level at first, then that of each one before.
                for (std::size_t i = points.size(); i-- > 1;)
                    if (is_cell(points[i]))
                    {
                        auto link = link_of(points[i - 1], points[i]);
                        if (!link)
                            return std::unexpected(link.error());
                        start = (start == link->to_rise) == link->from_rise;
                        const bool passes = follows(*link, start);
                        if (passes)
                            links.insert(links.begin(), std::move(*link));
                        if (!passes || links.size() == most)
                        {
                            points = points.subspan(passes ? i - 1 : i);
                            break;
                        }
                    }
                return {};
            };
            if (auto done = trim(data, data_links, 1, *way->start[arc.to_pin]); !done)
                return std::unexpected(done.error());
            mm_ = related_mm;
            if (auto done = trim(clock, clock_links, clock.size(), *way->start[arc.from_pin]); !done)
                return std::unexpected(done.error());
            std::set<Index> nets;
            on_path_.insert(at.instance);
            for (const std::span<const PathPoint> points : {data, clock})
                for (std::size_t i = 0; i < points.size(); ++i)
                {
                    const netlist::FlatPin &p = pin_of(points[i]);
                    const bool twice = (i > 0 && is_cell(points[i]) && !on_path_.insert(p.instance).second) ||
                                       (points.size() > 1 && g_.vertices()[points[i].vertex].drives && !nets.insert(p.net).second);
                    if (twice)
                        return fail("STA-SPC-010", std::format("{}: its data and its clock both come through {}", end, n_.pin_name(pin_index(points[i]))));
                }
            checked_ = {pin_index(pin), pin_index(related_pin)};

            // Each, from its source to the pin.
            std::vector<std::string> nodes(cell.pins.size());
            const auto drive = [&](std::span<const PathPoint> points, std::span<const Link> links, int mm) -> Result<PairPin>
            {
                mm_ = mm;
                const PathPoint &front = points.front(), &back = points.back();
                PairPin out;
                out.slew = std::max(d_.slew(front.vertex, mm, front.rf), in_.setup.data.step);
                out.inverted = front.rf != back.rf;
                const Index first = pin_index(front), instance = n_.pins()[first].instance;
                const bool driver = g_.vertices()[front.vertex].drives;
                const Thresholds &t = d_.thresholds(mm, instance);
                out.shape = driver ? ramp(out.slew) : driver_shape(*d_.binding(mm).libraries[instance], t, *d_.lib_pin(first, mm), front.rf, out.slew);
                out.crossing = progress((driver ? t.output : t.input)[front.rf], front.rf);
                double at_point = out.slew;
                for (std::size_t i = 1; i < points.size(); ++i)
                {
                    const auto step = nominal(points[i], points[i - 1].rf, at_point);
                    if (!step)
                        return fail("STA-SPC-010", std::format("{} to {} has no delay in this corner", n_.pin_name(pin_index(points[i - 1])), n_.pin_name(pin_index(points[i]))));
                    out.lag += step->delay;
                    at_point = step->slew;
                }
                if (points.size() == 1)
                {
                    auto swing = swing_of(front);
                    if (!swing)
                        return std::unexpected(swing.error());
                    out.source_swing = std::move(*swing);
                    out.source = out.pin = bench_.circuit.name(n_.pin_name(first));
                    return out;
                }
                const auto laid = lay(points, links, {},
                                      [&](const std::string &node, const Swing &swing)
                                      {
                                          out.source = node;
                                          out.source_swing = swing;
                                      });
                if (!laid)
                    return std::unexpected(laid.error());
                out.pin = laid->back().node;
                return out;
            };
            auto constrained = drive(data, data_links, own_mm);
            if (!constrained)
                return std::unexpected(constrained.error());
            auto related = drive(clock, clock_links, related_mm);
            if (!related)
                return std::unexpected(related.error());
            mm_ = own_mm;
            nodes[arc.to_pin] = constrained->pin;
            nodes[arc.from_pin] = related->pin;
            load_outputs(at.instance, nodes, -1);
            double load = 0;
            const auto &leaf = n_.instances()[at.instance];
            for (Index p = leaf.first_pin; p < leaf.first_pin + leaf.pin_count; ++p)
                if (cell_pin(p) == way->output)
                    load = d_.load(g_.vertex(p, true), mm_, rise);
            if (nodes[way->output].empty())
                nodes[way->output] = bench_.circuit.name(name + "_" + cell.pins[way->output].name);

            auto deck = constraint_deck(in_.setup, {bench_, *netlisted, arc, *way, related_rf == rise, rf == rise, std::move(*related), std::move(*constrained), std::move(nodes), load,
                                                          name, std::format("Scenario {}, {} data", in_.scenario, mm_ == delaycalc::late ? "late" : "early"), *value});
            if (!deck)
                return std::unexpected(deck.error());
            set_slack(*deck, check);
            // From the edge that should come first.
            const std::string other = n_.pin_name(pin_index(related_pin));
            Quantity margin{.kind = Quantity::Kind::margin, .name = "t_pair", .from = end, .to = other, .from_rise = rf == rise, .to_rise = related_rf == rise, .value = *value};
            if (way->changes.back().pin == arc.to_pin)
            {
                std::swap(margin.from, margin.to);
                std::swap(margin.from_rise, margin.to_rise);
            }
            std::string text = deck->text;
            return Deck{DeckType::constraint, std::move(text), {std::move(margin)}, std::move(*deck)};
        }

    private:
        struct Timing
        {
            double delay = 0, slew = 0;
        };

        DeckWriter &w_;
        const DeckInputs &in_;
        const delaycalc::DelayCalc &d_;
        const graph::TimingGraph &g_;
        const netlist::FlatNetlist &n_;
        int mm_;
        Bench bench_;
        std::map<Index, std::string> nodes_; // of the loads placed so far, by flat pin
        std::set<Index> on_path_;            // the instances the deck is about
        std::set<Index> checked_;            // the pins of a check, whose cell comes last

        // The circuit of a row of points, from the front, whose source `drive` makes; gives
        // where each point is measured.
        Result<std::vector<Probe>> lay(std::span<const PathPoint> points, std::span<const Link> links, const Schedule &schedule,
                                       const std::function<void(const std::string &node, const Swing &swing)> &drive)
        {
            auto front = swing_of(points.front());
            if (!front)
                return std::unexpected(front.error());
            std::string node; // the last point's
            std::vector<Probe> probes;
            std::size_t link = 0;
            const bool from_cell_input = points.size() > 1 && is_cell(points[1]);
            if (from_cell_input)
            {
                node = bench_.circuit.name(n_.pin_name(pin_index(points.front())));
                drive(node, *front);
            }
            for (std::size_t i = 0; i < points.size(); ++i)
            {
                if (i > 0 && is_cell(points[i]))
                {
                    if (auto placed = place(points[i - 1], points[i], links[link], static_cast<int>(link), node, schedule); !placed)
                        return std::unexpected(placed.error());
                    else
                        node = std::move(*placed);
                    ++link;
                }
                else if (i > 0)
                    node = nodes_.at(pin_index(points[i]));
                if (!(i == 0 && from_cell_input) && g_.vertices()[points[i].vertex].drives && (i == 0 || is_cell(points[i])))
                {
                    // It drives a net: with it, its loads.
                    const PathPoint *next = i + 1 < points.size() ? &points[i + 1] : nullptr;
                    const Link *next_link = next && i + 2 < points.size() && link < links.size() ? &links[link] : nullptr;
                    auto driver = wires(points[i], node, next, next_link);
                    if (!driver)
                        return std::unexpected(driver.error());
                    node = std::move(*driver);
                    if (i == 0)
                        drive(node, *front);
                }
                auto probe = probe_of(points[i], node);
                if (!probe)
                    return std::unexpected(probe.error());
                probes.push_back(std::move(*probe));
            }
            return probes;
        }

        bool is_cell(const PathPoint &p) const { return p.edge != graph::none && g_.edges()[p.edge].kind == graph::EdgeKind::cell; }
        Index pin_index(const PathPoint &p) const { return g_.vertices()[p.vertex].pin; }
        const netlist::FlatPin &pin_of(const PathPoint &p) const { return n_.pins()[pin_index(p)]; }
        const CompiledCell *cell_of(Index instance) const { return instance == netlist::none ? nullptr : d_.binding(mm_).cells[instance]; }
        // A pin's index in its corner cell.
        int cell_pin(Index pin) const
        {
            const auto *p = d_.lib_pin(pin, mm_);
            const CompiledCell *cell = cell_of(n_.pins()[pin].instance);
            return p && cell ? static_cast<int>(p - cell->pins.data()) : -1;
        }

        Result<Netlisted> netlisted_of(Index instance) const { return bench_.find(*cell_of(instance), *d_.binding(mm_).libraries[instance]); }

        // The case constants of an instance's inputs, by its cell's pins.
        std::vector<Bit> constants(Index instance) const
        {
            const auto &leaf = n_.instances()[instance];
            std::vector<Bit> out(cell_of(instance)->pins.size());
            for (Index pin = leaf.first_pin; pin < leaf.first_pin + leaf.pin_count; ++pin)
                if (const int i = cell_pin(pin); i >= 0 && n_.pins()[pin].loads())
                    out[i] = in_.arcs.value(g_.vertex(pin, false));
            return out;
        }

        Result<Link> link_of(const PathPoint &from, const PathPoint &to)
        {
            const Index instance = pin_of(to).instance;
            const std::string &name = n_.instances()[instance].name;
            const liberty::CompiledArc *arc = d_.arc(to.edge, mm_);
            if (!arc)
                return fail("STA-SPC-010", std::format("{}: the corner's library doesn't have this arc", name));
            const Result<CellLogic> &logic = w_.logic(*cell_of(instance));
            if (!logic)
                return std::unexpected(logic.error());
            const std::vector<Bit> fixed = constants(instance);
            auto way = sensitize(*logic, *cell_of(instance), *arc, from.rf == rise, to.rf == rise, fixed);
            if (!way)
                return fail(way.error().id, std::format("{}: {}", name, way.error().text));
            if (way->levels.back() == Level::floating)
                return fail("STA-SPC-010", std::format("{}: an output that is switched off has no level to measure", name));
            return Link{&*logic, arc->from_pin, arc->to_pin, from.rf == rise, to.rf == rise, std::move(*way), name};
        }

        // An edge's delay and slew from the slew before it, as delay calculation has
        // them, but for crosstalk.
        std::optional<Timing> nominal(const PathPoint &to, int from_rf, double slew) const
        {
            const graph::Edge &edge = g_.edges()[to.edge];
            const Index from = n_.pins()[g_.vertices()[edge.from].pin].instance;
            const Thresholds &driver = d_.thresholds(mm_, from);
            if (edge.kind == graph::EdgeKind::cell)
            {
                const auto t = delaycalc::arc_delay(*d_.arc(to.edge, mm_), driver, from_rf, to.rf, slew, d_.driver_load(to.vertex, mm_, to.rf));
                return t ? std::optional(Timing{t->delay, t->slew}) : std::nullopt;
            }
            if (d_.ideal(pin_of(to).net))
                return Timing{0, slew};
            const Thresholds &load = d_.thresholds(mm_, pin_of(to).instance);
            const auto t = delaycalc::wire_timing(d_.wire_model(to.edge, mm_, to.rf), slew, progress(driver.output[to.rf], to.rf), delaycalc::load_fractions(load, to.rf));
            return Timing{t.delay, t.slew};
        }

        // A port has the levels of the first cell pin on its net.
        Result<Swing> swing_of(const PathPoint &p) const { return swing_of(pin_index(p)); }
        Result<Swing> swing_of(Index pin) const
        {
            const auto of = [&](Index leaf_pin) -> Result<Swing>
            {
                const auto cell = netlisted_of(n_.pins()[leaf_pin].instance);
                if (!cell)
                    return std::unexpected(cell.error());
                return bench_.swing(*cell, cell_pin(leaf_pin));
            };
            if (cell_pin(pin) >= 0)
                return of(pin);
            if (n_.pins()[pin].net != netlist::none)
                for (const Index other : n_.nets()[n_.pins()[pin].net].pins)
                    if (cell_pin(other) >= 0)
                        return of(other);
            return fail("STA-SPC-013", std::format("no cell gives the voltage of {}", n_.pin_name(pin)));
        }

        Result<Probe> probe_of(const PathPoint &p, const std::string &node) const
        {
            auto swing = swing_of(p);
            if (!swing)
                return std::unexpected(swing.error());
            return Probe{node, n_.pin_name(pin_index(p)), std::move(*swing), &d_.thresholds(mm_, pin_of(p).instance), p.rf == rise, g_.vertices()[p.vertex].drives};
        }

        // A cell of the path, its input on `node`; gives its output's.
        Result<std::string> place(const PathPoint &from, const PathPoint &to, const Link &link, int index, const std::string &node, const Schedule &schedule)
        {
            const Index instance = pin_of(to).instance;
            const auto cell = netlisted_of(instance);
            if (!cell)
                return std::unexpected(cell.error());
            const std::string &name = n_.instances()[instance].name;
            bench_.circuit.comment(std::format("{}: {} {} to {} {}", name, cell->cell->pins[link.from_pin].name, edge_name(from.rf == rise), cell->cell->pins[link.to_pin].name,
                                               edge_name(to.rf == rise)));
            std::vector<std::string> nodes(cell->cell->pins.size());
            nodes[link.from_pin] = node;
            const std::string out = nodes[link.to_pin] = bench_.circuit.name(name + "_" + cell->cell->pins[link.to_pin].name);
            std::set<int> moving;
            for (const Phase &phase : schedule.chain.phases)
                if (phase.link == index)
                    moving.insert(phase.pin);
            for (const int pin : moving)
            {
                const auto swing = bench_.swing(*cell, pin);
                if (!swing)
                    return std::unexpected(swing.error());
                nodes[pin] = bench_.circuit.name(name + "_" + cell->cell->pins[pin].name);
                bench_.circuit.source(nodes[pin], schedule.wave(index, pin, *link.way.start[pin], *swing));
            }
            load_outputs(instance, nodes, link.to_pin);
            if (link.way.levels[link.way.levels.size() - 2] == Level::floating)
            {
                // So that it starts from the other level; too weak to matter.
                const auto swing = bench_.swing(*cell, link.to_pin);
                if (!swing)
                    return std::unexpected(swing.error());
                bench_.circuit.resistor(out, bench_.rail(swing->rail(!link.to_rise)), 1e6);
            }
            if (auto placed = bench_.place(*cell, name, std::move(nodes), link.way.start); !placed)
                return std::unexpected(placed.error());
            return out;
        }

        // Puts the loads STA has on a cell's outputs, but for `except`.
        void load_outputs(Index instance, std::vector<std::string> &nodes, int except)
        {
            const auto &leaf = n_.instances()[instance];
            for (Index pin = leaf.first_pin; pin < leaf.first_pin + leaf.pin_count; ++pin)
                if (const int i = cell_pin(pin); i >= 0 && i != except && nodes[i].empty() && n_.pins()[pin].direction == netlist::PinDirection::output)
                {
                    nodes[i] = bench_.circuit.name(n_.pin_name(pin));
                    bench_.circuit.capacitor(nodes[i], d_.load(g_.vertex(pin, true), mm_, rise));
                }
        }

        // The net a point drives, with its loads: `next`, the path's next point, only
        // gets its node, since its cell comes later (`next_link`; without one it is a load like
        // the others). `node`: the driver's, or empty for a new one, which it gives.
        Result<std::string> wires(const PathPoint &driver, std::string node, const PathPoint *next, const Link *next_link)
        {
            const Index pin = pin_index(driver), net = n_.pins()[pin].net;
            if (net == netlist::none)
                return node.empty() ? bench_.circuit.name(n_.pin_name(pin)) : node;
            const auto &flat = n_.nets()[net];
            bench_.circuit.comment(std::format("net {}", flat.name));
            std::function<std::string(Index)> node_of;
            if (const auto rc = resistive(driver, net))
            {
                std::vector<double> caps = rc->ground_caps(d_.options().coupling_factor);
                std::vector<std::uint32_t> a(rc->res_a.begin(), rc->res_a.end()), b(rc->res_b.begin(), rc->res_b.end());
                std::vector<double> ohms(rc->res_ohms.begin(), rc->res_ohms.end());
                double scale = rc->scales.r;
                std::uint32_t count = rc->node_count, root = 0;
                std::function<std::uint32_t(Index)> at;
                if (rc->reduced_only())
                {
                    double couplings = 0;
                    for (const double c : caps)
                        couplings += c;
                    caps = {rc->reduced->c_near, rc->reduced->c_far + couplings};
                    a = {0};
                    b = {1};
                    ohms = {rc->reduced->r};
                    scale = 1;
                    count = 2;
                    at = [pin](Index p) { return p == pin ? 0u : 1u; };
                }
                else
                {
                    // Timing has refused a net with a pin that isn't on its network.
                    root = *rc->node_of(pin);
                    at = [rc](Index p) { return *rc->node_of(p); };
                }
                const auto shape = parasitics::Topology::of(count, {.a = a, .b = b, .ohms = ohms, .scale = scale}, root);
                if (!shape)
                    return std::unexpected(shape.error());
                std::vector<std::string> names(shape->count);
                if (!node.empty())
                    names[shape->driver] = node;
                for (std::uint32_t i = 0; i < shape->count; ++i)
                    if (names[i].empty())
                        names[i] = bench_.circuit.name(std::format("{}_{}", flat.name, i));
                for (const parasitics::Edge &e : shape->edges)
                    bench_.circuit.resistor(names[e.a], names[e.b], e.ohms);
                const std::vector<double> lumped = shape->lump(caps);
                for (std::uint32_t i = 0; i < shape->count; ++i)
                    bench_.circuit.capacitor(names[i], lumped[i]);
                node = names[shape->driver];
                node_of = [names, at, where = shape->node](Index p) { return names[where[at(p)]]; };
            }
            else
            {
                if (node.empty())
                    node = bench_.circuit.name(flat.name);
                if (!d_.ideal(net))
                    bench_.circuit.capacitor(node, d_.wire_capacitance(net, mm_, driver.rf));
                node_of = [node](Index) { return node; };
            }

            for (const Index load : flat.pins)
            {
                if (load == pin)
                    continue;
                const std::string at = nodes_[load] = node_of(load);
                if ((next && load == pin_index(*next) && next_link) || checked_.contains(load))
                    continue;
                if (n_.pins()[load].is_port())
                    bench_.circuit.capacitor(at, d_.pin_capacitance(load, mm_, driver.rf) + d_.port_wire_capacitance(load, mm_, driver.rf));
                else if (auto placed = side_load(load, at, driver.rf); !placed)
                    return std::unexpected(placed.error());
            }
            return node;
        }

        // A load off the path: its cell with its other inputs still, or its capacitance;
        // that also for a pin of a cell the path goes through, which is there already.
        Result<void> side_load(Index pin, const std::string &node, int rf)
        {
            const Index instance = n_.pins()[pin].instance;
            const int at = cell_pin(pin);
            if (!in_.options.load_cells || at < 0 || !n_.pins()[pin].loads() || on_path_.contains(instance))
            {
                bench_.circuit.capacitor(node, d_.pin_capacitance(pin, mm_, rf));
                return {};
            }
            const auto cell = netlisted_of(instance);
            if (!cell)
                return std::unexpected(cell.error());
            const Result<CellLogic> &logic = w_.logic(*cell->cell);
            std::vector<Bit> levels = constants(instance);
            for (std::size_t i = 0; i < levels.size(); ++i)
                if (!levels[i] && cell->cell->pins[i].direction == le::LibertyPinDirection::INPUT)
                    levels[i] = logic ? logic->normal(static_cast<int>(i)).value_or(false) : false;
            std::vector<std::string> nodes(levels.size());
            nodes[at] = node;
            load_outputs(instance, nodes, -1);
            return bench_.place(*cell, n_.instances()[instance].name, std::move(nodes), levels);
        }

        // The net's RC, when delay calculation timed this driver with it.
        std::shared_ptr<const parasitics::NetRc> resistive(const PathPoint &driver, Index net) const
        {
            bool used = false;
            g_.for_each_out(driver.vertex, [&](graph::EdgeId e) { used = used || (g_.edges()[e].kind == graph::EdgeKind::net && d_.wire(e, mm_, driver.rf)); });
            return used && d_.rc_corner(mm_) ? in_.parasitics.find(net, *d_.rc_corner(mm_)) : nullptr;
        }
    };

    std::vector<Result<Deck>> DeckWriter::stages(const search::TimingPath &path)
    {
        std::vector<Result<Deck>> out;
        const auto &points = path.points;
        const int mm = path.check.mm;
        const auto &edges = in_.delays.graph().edges();
        const auto is_cell = [&](std::size_t i) { return edges[points[i].edge].kind == graph::EdgeKind::cell; };
        const auto slew = [&](std::size_t i) { return in_.delays.slew(points[i].vertex, mm, points[i].rf); };
        if (points.size() > 1 && !is_cell(1))
            out.push_back(PathDeck(*this, mm).make(DeckType::stage, std::span(points).first(1), slew(0)));
        for (std::size_t i = 1; i < points.size(); ++i)
            if (is_cell(i))
                out.push_back(PathDeck(*this, mm).make(DeckType::stage, std::span(points).subspan(i - 1, 2), slew(i - 1)));
        return out;
    }

    Result<Deck> DeckWriter::path(const search::TimingPath &path)
    {
        std::vector<PathPoint> points;
        // The clock's way ends at the startpoint, but for data that came to an open latch.
        const auto pin = [&](const PathPoint &p) { return in_.delays.graph().vertices()[p.vertex].pin; };
        if (in_.options.clock_tree && !path.launch_clock.empty() && pin(path.launch_clock.back()) == pin(path.points.front()))
            points = path.launch_clock;
        points.insert(points.end(), path.points.begin() + (points.empty() ? 0 : 1), path.points.end());
        return PathDeck(*this, path.check.mm).make(DeckType::path, points, in_.delays.slew(points.front().vertex, path.check.mm, points.front().rf));
    }

    Result<Deck> DeckWriter::capture_clock(const search::TimingPath &path)
    {
        // The early clock captures late data, and the other way round.
        const int mm = 1 - path.check.mm;
        const auto &points = path.capture_clock;
        return PathDeck(*this, mm).make(DeckType::clock, points, in_.delays.slew(points.front().vertex, mm, points.front().rf));
    }

    Result<Deck> DeckWriter::constraint(const search::TimingPath &path) { return PathDeck(*this, path.check.mm).constraint(path, in_.options.clock_tree); }

    Result<Deck> arc_deck(const le::Root &root, const Setup &setup, const CellNetlists &netlists, le::StaCornerId corner, const ArcPoint &point)
    {
        const CompiledCell &cell = point.cell;
        const liberty::CompiledArc &arc = point.arc;
        const int in = point.from_rise ? rise : fall, out_rf = point.to_rise ? rise : fall;
        const Thresholds thresholds = Thresholds::of(&point.library);
        const double slew = std::max(point.slew, setup.data.step);

        const auto logic = CellLogic::build(root, cell);
        if (!logic)
            return std::unexpected(logic.error());
        auto way = sensitize(*logic, cell, arc, point.from_rise, point.to_rise);
        if (!way)
            return std::unexpected(way.error());
        if (way->levels.back() == Level::floating)
            return fail("STA-SPC-010", std::format("cell {}: an output that is switched off has no level to measure", cell.name));
        const auto value = delaycalc::arc_delay(arc, thresholds, in, out_rf, slew, point.load);
        if (!value)
            return fail("STA-SPC-010", std::format("cell {}: the arc has no delay table for this transition", cell.name));
        Bench bench(root, setup, netlists, corner);
        const auto placed = bench.find(cell, point.library);
        if (!placed)
            return std::unexpected(placed.error());

        const std::vector<Bit> start = way->start;
        const bool floats = way->levels[way->levels.size() - 2] == Level::floating;
        const Link link{&*logic, arc.from_pin, arc.to_pin, point.from_rise, point.to_rise, std::move(*way), cell.name};
        auto phases = chain(std::span(&link, 1), point.from_rise);
        if (!phases)
            return std::unexpected(phases.error());
        Schedule schedule{std::move(*phases), gap(value->delay, std::max(slew, value->slew)), slew};
        for (const int rf : {rise, fall})
            schedule.source[rf] = driver_shape(point.library, thresholds, cell.pins[arc.from_pin], rf, slew);
        std::vector<std::string> nodes(cell.pins.size());
        const auto from = bench.swing(*placed, arc.from_pin), to = bench.swing(*placed, arc.to_pin);
        if (!from || !to)
            return std::unexpected((from ? to : from).error());
        nodes[arc.from_pin] = bench.circuit.name(cell.pins[arc.from_pin].name);
        nodes[arc.to_pin] = bench.circuit.name(cell.pins[arc.to_pin].name);
        bench.circuit.source(nodes[arc.from_pin], schedule.wave(-1, -1, schedule.chain.start, *from));
        for (const Phase &phase : schedule.chain.phases)
            if (phase.link == 0 && nodes[phase.pin].empty())
            {
                const auto swing = bench.swing(*placed, phase.pin);
                if (!swing)
                    return std::unexpected(swing.error());
                nodes[phase.pin] = bench.circuit.name(cell.pins[phase.pin].name);
                bench.circuit.source(nodes[phase.pin], schedule.wave(0, phase.pin, *start[phase.pin], *swing));
            }
        bench.circuit.capacitor(nodes[arc.to_pin], point.load);
        if (floats)
            bench.circuit.resistor(nodes[arc.to_pin], bench.rail(to->rail(!point.to_rise)), 1e6);
        const Probe input{nodes[arc.from_pin], cell.pins[arc.from_pin].name, *from, &thresholds, point.from_rise, false},
            output{nodes[arc.to_pin], cell.pins[arc.to_pin].name, *to, &thresholds, point.to_rise, true};
        if (auto done = bench.place(*placed, cell.name, std::move(nodes), start); !done)
            return std::unexpected(done.error());
        Measured measured{bench.circuit, schedule.measured(), {}};
        measured.delay(Quantity::Kind::delay, 0, input, output, value->delay);
        measured.slew(0, output, value->slew);
        const auto lines = title(DeckType::arc, measured.quantities.front(),
                                 std::format("Cell {} of library {}{}{}, input slew {} s, load {} F", cell.name, point.library.name(), arc.when.empty() ? "" : " when ", arc.when,
                                             number(input.measured(slew)), number(point.load)),
                                 measured.quantities);
        return Deck{DeckType::arc, bench.circuit.text(lines, schedule.stop(setup.data.step)), std::move(measured.quantities), {}};
    }
}
