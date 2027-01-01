// Timing exceptions and path groups on paths (STA-063, plan §5.8.5): every kind
// of exception, point, transition and priority against a listing of every
// path to which the same exceptions are applied one path at a time; hand values
// for each kind; delays without clocks and without clock latency; hierarchical
// pins and cells; what is refused or ignored; and everything a kept result
// follows.

#include "path_listing.hpp"

#include "model/analysis.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <unistd.h>
#include <vector>

namespace
{
    using namespace sta::test;
    using Kind = le::StaExceptionKind;
    using RF = le::StaRiseFall;

    constexpr std::size_t every = 1000000;

    struct Timed : Paths
    {
        using Paths::Paths;

        std::string refused()
        {
            le::ext::ReadView view = session.read();
            auto result = engine->slacks(view, scenario);
            return result ? "" : result.error().id + " " + result.error().text;
        }
        void undo(int times = 1)
        {
            for (int i = 0; i < times; ++i)
                ASSERT_TRUE(session.write().undo());
        }
        void redo() { ASSERT_TRUE(session.write().redo()); }
        std::string message(std::string_view id)
        {
            std::string out;
            for (const std::string &line : engine->messages().take_output())
                if (line.contains(id))
                    out = line;
            return out;
        }
        // The worst check at a pin, of a group or any; nothing for none.
        std::optional<Check> worst(std::string_view pin, int mm, int rf = -1)
        {
            const Slacks &s = slacks();
            std::optional<Check> out;
            s.for_each_check(s.arrivals().graph().vertex(netlist->find_pin(pin), false),
                             [&](const Check &c)
                             {
                                 if (c.mm == mm && (rf < 0 || c.rf == rf) && (!out || c.slack() < out->slack()))
                                     out = c;
                             });
            return out;
        }
        double slack(std::string_view pin, int mm)
        {
            const auto c = worst(pin, mm);
            return c ? c->slack() : std::numeric_limits<double>::infinity();
        }
        std::vector<TimingPath> paths(PathQuery q = {})
        {
            q.max_paths = q.nworst = every;
            return find_paths(slacks(), q);
        }
    };
    constexpr double none = std::numeric_limits<double>::infinity();

    // d -> r1 -> inverter -> r2 -> q.
    const char *const stage = R"(
module stage (clk, d, q);
  input clk, d;
  output q;
  wire a, b;
  DFF_X1 r1 (.D(d), .CK(clk), .Q(a));
  INV_X1 u (.A(a), .Z(b));
  DFF_X1 r2 (.D(b), .CK(clk), .Q(q));
endmodule
)";
    const char *const clock5 = "create_clock -name clk -period 5 [get_ports clk]";

    // With every case of each input and output delay, so that every path has clocks.
    void constrain_all(Timed &f)
    {
        constrain(f);
        f.sdc({"set_input_delay -fall 0.21 -clock slow -clock_fall [get_ports b]", "set_output_delay -min 0.05 -clock clk [get_ports z]"});
        // Every endpoint's slack exact.
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "shared_clock_credit_below", "1000"));
    }

    // An object named in an exception: how SDC says it, and what it is.
    struct Object
    {
        std::string sdc;
        sta::sdc::CompiledTargets targets;
    };
    Object pin(const Timed &f, const char *name) { return {std::format("[get_pins {}]", name), f.pins({name})}; }
    Object port(const Timed &f, const char *name) { return {std::format("[get_ports {}]", name), f.pins({name})}; }
    Object cell(const Timed &f, const char *name)
    {
        Object out{std::format("[get_cells {}]", name), {}};
        out.targets.instances = {f.netlist->find_instance(name)};
        return out;
    }
    Object net(const Timed &f, const char *name)
    {
        Object out{std::format("[get_nets {}]", name), {}};
        out.targets.nets = {f.netlist->find_net(name)};
        return out;
    }
    Object clock(const char *name)
    {
        Object out{std::format("[get_clocks {}]", name), {}};
        out.targets.clocks = {name};
        return out;
    }

    // An exception as the listing applies it.
    struct Rule
    {
        Kind kind = Kind::FALSE_PATH;
        bool setup = true, hold = true;
        RF rf = RF::BOTH;
        int multiplier = 0;
        bool start = false, end = false;
        double value = 0;
        bool ignore = false;
        std::string group;
        PathQuery points;
        int score = 0;
        std::string command;
    };

    struct End
    {
        const Object *object = nullptr;
        RF rf = RF::BOTH;
    };
    const char *edge(RF rf) { return rf == RF::RISE ? "-rise_" : rf == RF::FALL ? "-fall_" : "-"; }

    // Completes a rule and its command with its points.
    void point(const Timed &f, Rule &r, End from, std::vector<End> through, End to)
    {
        if (from.object)
        {
            r.points.from = f.set(from.object->targets, from.rf);
            r.command += std::format(" {}from {}", edge(from.rf), from.object->sdc);
            r.score += from.object->targets.clocks.empty() ? 16 : 2;
        }
        for (const End &t : through)
        {
            r.points.through.push_back(f.set(t.object->targets, t.rf));
            r.command += std::format(" {}through {}", edge(t.rf), t.object->sdc);
        }
        r.score += through.empty() ? 0 : 4;
        if (to.object)
        {
            r.points.to = f.set(to.object->targets, to.rf);
            r.command += std::format(" {}to {}", edge(to.rf), to.object->sdc);
            r.score += to.object->targets.clocks.empty() ? 8 : 1;
        }
    }

    struct Applied
    {
        double slack;
        std::string group;
        // The clock reconvergence pessimism given back in `slack`.
        double credit;
    };
    // A path as the listing without exceptions has it, with the rules applied;
    // nothing for a false path.
    std::optional<Applied> apply(const Timed &f, const Slacks &base, const Whole &w, const std::vector<Rule> &rules)
    {
        const bool setup = w.check.mm == late;
        auto best = [&](auto wanted) -> const Rule *
        {
            const Rule *out = nullptr;
            for (const Rule &r : rules) // the later wins a tie
                if (wanted(r) && (r.rf == RF::BOTH || (r.rf == RF::RISE) == (w.check.rf == rise)) && matches(w, r.points) && (!out || r.score >= out->score))
                    out = &r;
            return out;
        };
        const bool Rule::*const now = setup ? &Rule::setup : &Rule::hold;
        if (best([&](const Rule &r) { return r.kind == Kind::FALSE_PATH && r.*now; }))
            return std::nullopt;
        const Rule *group = best([](const Rule &r) { return r.kind == Kind::GROUP_PATH; });
        const std::string in = group ? group->group : base.group_name(w.check.group);
        const auto &clocks = base.arrivals().clocks();
        const Tag tag = Arrivals::tag(w.check.launch);
        double required = w.check.required, arrival = w.arrival, credit = w.check.credit;
        if (const Rule *d = best([&](const Rule &r) { return r.kind == (setup ? Kind::MAX_DELAY : Kind::MIN_DELAY); }))
        {
            required += d->value - w.check.relation;
            if (d->ignore)
            {
                required -= w.check.clock_arrival;
                // Nothing of the clocks is left to share.
                required -= setup ? credit : -credit;
                credit = 0;
                const Point &first = w.points.front();
                if (first.edge == sta::graph::none && w.points.size() > 1 && !tag.clock_as_data)
                {
                    const auto &network = clocks.network();
                    if (const int p = network.point(tag.clock, first.v); p >= 0 && network.graph().in_edges(w.points[1].v).size() && f.name(first.v).ends_with("/CK"))
                        arrival -= clocks.arrival(tag.clock, p, w.check.mm, tag.edge, first.rf);
                    else
                        base.arrivals().for_each_fanin(first.v,
                                                       [&](const Fanin &x)
                                                       {
                                                           if (x.kind == Fanin::Kind::start && x.tag == w.check.launch && x.mm == w.check.mm && x.rf == first.rf)
                                                               arrival -= x.reference;
                                                       });
                }
            }
        }
        else
        {
            const double from = clocks.network().clocks()[static_cast<std::size_t>(tag.clock)].period,
                         to = clocks.network().clocks()[static_cast<std::size_t>(w.check.clock)].period;
            const Rule *s = best([](const Rule &r) { return r.kind == Kind::MULTICYCLE && r.setup; });
            const Rule *h = best([](const Rule &r) { return r.kind == Kind::MULTICYCLE && r.hold; });
            if (s)
                required += (s->multiplier - 1) * (s->start ? from : to);
            if (h && !h->setup && !setup)
                required -= h->multiplier * (h->end ? to : from);
        }
        return Applied{setup ? required - arrival : arrival - required, in, credit};
    }

    // The paths found with the rules in force against the listing's.
    void compare(Timed &f, const std::shared_ptr<const Slacks> &base, const std::vector<Whole> &all, const std::vector<Rule> &rules)
    {
        std::string what;
        for (const Rule &r : rules)
        {
            what += r.command + "\n";
            f.sdc({r.command.c_str()});
        }
        SCOPED_TRACE(what);
        const Slacks &s = f.slacks();
        auto key = [](const Check &c, const std::vector<Point> &points)
        {
            Tag tag = Arrivals::tag(c.launch);
            tag.state = 0;
            tag.no_latency = false;
            return std::tuple(c.mm, Arrivals::id(tag), c.clock, c.clock_edge, c.kind, points);
        };
        std::map<decltype(key(all.front().check, {})), Applied> expected;
        std::map<std::pair<VertexId, int>, double> through;
        std::map<std::tuple<VertexId, int, std::string>, double> ends;
        for (const Whole &w : all)
            if (const auto timed = apply(f, *base, w, rules))
            {
                expected[key(w.check, w.points)] = *timed;
                for (const Point &p : w.points)
                {
                    // A pin's slack keeps what its paths get back.
                    const double plain = timed->slack - timed->credit;
                    const auto at = through.try_emplace({p.v, w.check.mm}, plain).first;
                    at->second = std::min(at->second, plain);
                }
                const auto at = ends.try_emplace({w.points.back().v, w.check.mm, timed->group}, timed->slack).first;
                at->second = std::min(at->second, timed->slack);
            }
        const auto found = f.paths();
        EXPECT_EQ(found.size(), expected.size());
        // The worst of each endpoint and group, and only those from, through and to a place.
        PathQuery one;
        one.max_paths = every;
        EXPECT_EQ(find_paths(s, one).size(), ends.size());
        for (const TimingPath &p : find_paths(s, one))
            EXPECT_NEAR(p.slack(), (ends[{p.check.endpoint, p.check.mm, s.group_name(p.check.group)}]), 1e-19);
        for (const PathQuery &q : {PathQuery{.from = f.set({"r1/CK"})}, PathQuery{.through = {f.set({"x1/Z"}), f.set({"g1/Z"})}}, PathQuery{.from = f.set({"b"}), .to = f.set({"r3/D"})}})
            EXPECT_EQ(static_cast<std::ptrdiff_t>(f.paths(q).size()),
                      std::ranges::count_if(all, [&](const Whole &w) { return matches(w, q) && expected.contains(key(w.check, w.points)); }));
        for (const TimingPath &p : found)
        {
            std::vector<Point> points;
            for (const PathPoint &x : p.points)
                points.push_back({x.vertex, x.rf, x.edge});
            const auto it = expected.find(key(p.check, points));
            if (it == expected.end())
            {
                ADD_FAILURE() << "a path to " << f.name(p.check.endpoint) << " is false or came twice";
                continue;
            }
            EXPECT_NEAR(p.slack(), it->second.slack, 1e-19) << f.name(p.points.front().vertex) << " to " << f.name(p.check.endpoint) << " " << p.check.mm;
            EXPECT_EQ(s.group_name(p.check.group), it->second.group);
            expected.erase(it);
        }
        // Slack at each pin is that of the worst path through it.
        for (VertexId v = 0; v < s.arrivals().graph().vertices().size(); ++v)
            for (int mm : {early, late})
                if (!s.arrivals().at(v).empty())
                {
                    const auto it = through.find({v, mm});
                    const double at = s.slack(v, mm);
                    if (it == through.end())
                    {
                        EXPECT_TRUE(std::isnan(at)) << f.name(v);
                    }
                    else
                    {
                        EXPECT_NEAR(at, it->second, 1e-19) << f.name(v) << " " << mm;
                    }
                }
        EXPECT_EQ(s.endpoints().size(), ends.size());
        for (const EndpointSlack &e : s.endpoints())
            EXPECT_NEAR(e.slack, (ends[{e.endpoint, e.mm, s.group_name(e.group)}]), 1e-19);
        f.undo(static_cast<int>(rules.size()));
    }

    Rule rule(Kind kind, int variant)
    {
        Rule r{.kind = kind};
        const int checks = variant % 3;
        if (kind == Kind::FALSE_PATH || kind == Kind::MULTICYCLE)
        {
            r.setup = checks != 1;
            r.hold = checks != 0;
        }
        r.rf = variant % 5 == 3 ? RF::RISE : variant % 5 == 4 ? RF::FALL : RF::BOTH;
        const std::string flags = (r.setup && r.hold ? "" : r.setup ? " -setup" : " -hold") + std::string(r.rf == RF::RISE ? " -rise" : r.rf == RF::FALL ? " -fall" : "");
        const std::string only_rf = r.rf == RF::RISE ? " -rise" : r.rf == RF::FALL ? " -fall" : "";
        switch (kind)
        {
        case Kind::FALSE_PATH:
            r.command = "set_false_path" + flags;
            break;
        case Kind::MULTICYCLE:
            r.multiplier = variant % 4;
            r.start = variant % 7 == 1;
            r.end = variant % 7 == 2;
            r.command = std::format("set_multicycle_path {}{}{}", r.multiplier, flags, r.start ? " -start" : r.end ? " -end" : "");
            break;
        case Kind::MAX_DELAY:
        case Kind::MIN_DELAY:
        {
            const int value = 1 + variant % 3;
            r.setup = kind == Kind::MAX_DELAY;
            r.hold = !r.setup;
            r.value = value * 0.25 * ns;
            r.ignore = variant % 2;
            r.command = std::format("{} {}{}{}", r.setup ? "set_max_delay" : "set_min_delay", value * 0.25, only_rf, r.ignore ? " -ignore_clock_latency" : "");
            break;
        }
        case Kind::GROUP_PATH:
            r.rf = RF::BOTH;
            r.group = variant % 4 == 0 ? "clk" : variant % 4 == 1 ? "auto_default" : std::format("g{}", variant % 4);
            r.command = r.group == "auto_default" ? "group_path -default" : "group_path -name " + r.group;
            break;
        }
        return r;
    }
    constexpr Kind kinds[] = {Kind::FALSE_PATH, Kind::MULTICYCLE, Kind::MAX_DELAY, Kind::MIN_DELAY, Kind::GROUP_PATH};
}

// Every kind, with each kind of point and each transition in each place.
TEST(Exceptions, EachKindAndPoint)
{
    Timed f("web", web);
    constrain_all(f);
    f.slacks();
    const auto base = f.timed;
    const auto all = f.all();
    ASSERT_GT(all.size(), 300u);
    const Object from[] = {pin(f, "r1/CK"), pin(f, "r1/Q"), cell(f, "r2"), port(f, "a"), port(f, "b"), port(f, "ck"), clock("clk"), clock("other")};
    const Object through[] = {pin(f, "x1/Z"), cell(f, "g1"), net(f, "n2")};
    const Object to[] = {pin(f, "r3/D"), cell(f, "r2"), port(f, "y"), clock("clk"), clock("slow")};
    int variant = 0;
    for (const Kind kind : kinds)
    {
        auto check = [&](End a, std::vector<End> b, End c)
        {
            Rule r = rule(kind, variant++);
            if (kind == Kind::MIN_DELAY && a.object == &from[1])
                return; // refused
            point(f, r, a, std::move(b), c);
            compare(f, base, all, {r});
        };
        for (const RF rf : {RF::BOTH, RF::RISE, RF::FALL})
        {
            for (const Object &o : from)
                check({&o, rf}, {}, {});
            for (const Object &o : through)
                check({}, {{&o, rf}}, {});
            for (const Object &o : to)
                check({}, {}, {&o, rf});
        }
        check({&from[0]}, {{&through[0], RF::FALL}, {&through[1]}}, {&to[0]});
        check({&from[1], RF::RISE}, {{&through[0], RF::FALL}, {&through[1]}}, {&to[0]});
        check({&from[1]}, {}, {&to[3]});
        check({&from[6]}, {{&through[1]}, {&through[2]}}, {&to[3], RF::RISE});
        check({}, {{&through[2]}, {&through[0]}}, {}); // the wrong way round
        check({&from[6]}, {}, {&to[3]});
        check({&from[3]}, {}, {&to[2]});
    }
}

// Which of two wins: by kind, then by how specific, then by which came later.
TEST(Exceptions, EachPairOfKindsAndPoints)
{
    Timed f("web", web);
    constrain_all(f);
    f.slacks();
    const auto base = f.timed;
    const auto all = f.all();
    const Object from = cell(f, "r1"), from_clock = clock("clk"), through = pin(f, "x1/Z"), to = pin(f, "r3/D"), to_clock = clock("other");
    const auto points = [&](Rule &r, int which)
    {
        switch (which)
        {
        case 0:
            return point(f, r, {&from}, {}, {});
        case 1:
            return point(f, r, {}, {}, {&to});
        case 2:
            return point(f, r, {}, {{&through}}, {});
        case 3:
            return point(f, r, {&from_clock}, {}, {});
        case 4:
            return point(f, r, {}, {}, {&to_clock});
        default:
            return point(f, r, {&from_clock}, {{&through}}, {&to_clock});
        }
    };
    int variant = 0;
    for (const Kind a : kinds)
        for (const Kind b : kinds)
            for (int x = 0; x < 6; ++x)
            {
                const int y = (x + 1 + variant % 5) % 6;
                Rule first = rule(a, ++variant), second = rule(b, variant + 1);
                points(first, x);
                points(second, y);
                compare(f, base, all, {first, second});
                // The same points: the later command.
                if (x < 2)
                {
                    Rule again = rule(b, variant + 2);
                    points(again, x);
                    if (again.kind != first.kind || again.setup != first.setup || again.hold != first.hold || again.rf != first.rf)
                        compare(f, base, all, {first, again});
                }
            }
}

// Several at once, at random.
TEST(Exceptions, RandomSets)
{
    Timed f("web", web);
    constrain_all(f);
    f.slacks();
    const auto base = f.timed;
    const auto all = f.all();
    const std::vector<Object> from{pin(f, "r1/Q"), pin(f, "r2/Q"), pin(f, "r1/CK"), pin(f, "r2/CK"), cell(f, "r3"), port(f, "a"), port(f, "b"), port(f, "ck"), clock("clk"), clock("slow"), clock("other")};
    const std::vector<Object> through{pin(f, "x1/Z"), pin(f, "x1/A"), cell(f, "g1"), cell(f, "g2"), net(f, "n1"), net(f, "n2"), pin(f, "m1/I1"), cell(f, "x3"), pin(f, "r3/D")};
    const std::vector<Object> to{pin(f, "r2/D"), pin(f, "r3/D"), cell(f, "r1"), port(f, "y"), port(f, "z"), clock("clk"), clock("slow"), clock("other")};
    for (unsigned seed = 1; seed <= 60; ++seed)
    {
        SCOPED_TRACE(seed);
        std::mt19937 random(seed);
        auto pick = [&](std::size_t n) { return static_cast<std::size_t>(random() % n); };
        auto rf = [&] { return pick(4) == 0 ? RF::RISE : pick(4) == 0 ? RF::FALL : RF::BOTH; };
        std::vector<Rule> rules;
        std::set<std::string> seen;
        const std::size_t count = 2 + pick(6);
        while (rules.size() < count)
        {
            Rule r = rule(kinds[pick(5)], static_cast<int>(pick(1000)));
            const std::string head = r.command;
            End a, c;
            std::vector<End> b;
            if (pick(2))
                a = {&from[r.kind == Kind::MIN_DELAY ? 2 + pick(from.size() - 2) : pick(from.size())], rf()};
            for (std::size_t n = pick(3); n > 0; --n)
                b.push_back({&through[pick(through.size())], rf()});
            if (pick(2) || (!a.object && b.empty()))
                c = {&to[pick(to.size())], rf()};
            point(f, r, a, b, c);
            // One on the points of another may replace it: that is SDC's to test.
            if (seen.insert(r.command.substr(head.size())).second)
                rules.push_back(std::move(r));
        }
        compare(f, base, all, rules);
    }
}

TEST(Exceptions, HandValues)
{
    Timed f("stage", stage);
    f.sdc({clock5, "set_input_delay 1 -clock clk [get_ports d]", "set_output_delay 1 -clock clk [get_ports q]", "set_clock_uncertainty 0.1 clk"});
    const double setup = f.slack("r2/D", late), hold = f.slack("r2/D", early);

    f.sdc({"set_false_path -from [get_cells r1] -to [get_cells r2]"});
    EXPECT_EQ(f.slack("r2/D", late), none);
    EXPECT_EQ(f.slack("r2/D", early), none);
    EXPECT_NE(f.slack("r1/D", late), none);
    f.undo();

    // Setup moves, and hold with it; -hold moves that back.
    f.sdc({"set_multicycle_path 3 -setup -to [get_pins r2/D]"});
    expect_near(f.slack("r2/D", late), setup + 10 * ns);
    expect_near(f.slack("r2/D", early), hold - 10 * ns);
    f.sdc({"set_multicycle_path 2 -hold -to [get_pins r2/D]"});
    expect_near(f.slack("r2/D", late), setup + 10 * ns);
    expect_near(f.slack("r2/D", early), hold);
    f.undo(2);
    // Without -setup or -hold: setup's, and a hold multiplier of 0.
    f.sdc({"set_multicycle_path 1 -hold -to [get_clocks clk]", "set_multicycle_path 2 -to [get_pins r2/D]"});
    expect_near(f.slack("r2/D", late), setup + 5 * ns);
    expect_near(f.slack("r2/D", early), hold - 5 * ns);
    f.undo(2);

    // A delay in place of the period; uncertainty and setup time still count.
    f.sdc({"set_max_delay 2 -from [get_cells r1]"});
    expect_near(f.slack("r2/D", late), setup - 3 * ns);
    expect_near(f.slack("r2/D", early), hold);
    const auto c = f.worst("r2/D", late);
    EXPECT_TRUE(c->delay);
    expect_near(c->relation, 2 * ns);
    expect_near(c->uncertainty, 0.1 * ns);
    f.sdc({"set_min_delay 0.5 -from [get_cells r1]"});
    expect_near(f.slack("r2/D", early), hold - 0.5 * ns);
    f.undo(2);

    // Clock latencies count, unless it says not.
    f.sdc({"set_clock_latency 0.4 clk", "set_clock_latency -source -early 0.2 clk", "set_clock_latency -source -late 0.3 clk", "set_max_delay 2 -to [get_pins r2/D]"});
    expect_near(f.slack("r2/D", late), setup - 3 * ns - 0.1 * ns);
    f.undo();
    f.sdc({"set_max_delay 2 -ignore_clock_latency -to [get_pins r2/D]", "set_max_delay 3 -ignore_clock_latency -to [get_pins r1/D]"});
    expect_near(f.slack("r2/D", late), setup - 3 * ns);
    EXPECT_TRUE(f.worst("r2/D", late)->no_latency);
    const auto in = f.paths({.to = f.set({"r1/D"}), .hold = false});
    ASSERT_FALSE(in.empty());
    expect_near(in.front().check.arrival, 1 * ns);
    expect_near(in.front().input_external, 1 * ns);
    EXPECT_EQ(in.front().input_reference, 0);
    EXPECT_TRUE(f.paths({.to = f.set({"r2/D"}), .hold = false}).front().launch_clock.empty());
}

// Clocks kept apart by set_clock_groups stay apart, whatever else is said.
TEST(Exceptions, ClockGroupsComeFirst)
{
    Timed f("multiclock");
    f.sdc({"create_clock -name a -period 1 [get_ports clk_a]", "create_clock -name b -period 0.8 [get_ports clk_b]",
           "set_output_delay 0.1 -clock b [get_ports out]", "set_max_delay 1 -from [get_clocks a] -to [get_clocks b]"});
    auto crossing = [&] { return std::ranges::count_if(f.paths(), [](const TimingPath &p) { return p.check.delay.has_value(); }); };
    EXPECT_GT(crossing(), 0);
    f.sdc({"set_clock_groups -asynchronous -group a -group b"});
    EXPECT_EQ(crossing(), 0);
}

// A max or min delay needs no clocks: inputs without an input delay start at 0,
// and outputs without an output delay end the path as they are.
TEST(Exceptions, DelaysWithoutClocks)
{
    Timed f("chain");
    f.slacks();
    EXPECT_TRUE(f.timed->endpoints().empty());
    f.sdc({"set_max_delay 1 -from [get_ports in] -to [get_ports out]", "set_min_delay 0.05 -from [get_ports in] -to [get_ports out]"});
    const auto paths = f.paths();
    ASSERT_EQ(paths.size(), 4u); // two transitions, early and late
    for (const TimingPath &p : paths)
    {
        EXPECT_EQ(p.check.clock, -1);
        EXPECT_EQ(f.name(p.points.front().vertex), "in");
        expect_near(p.check.required, p.check.mm == late ? 1 * ns : 0.05 * ns);
        EXPECT_EQ(f.timed->group_name(p.check.group), "auto_default");
        EXPECT_GT(p.check.arrival, 0);
    }
    const double free = f.slack("out", late);
    // An output delay without a clock is part of it.
    f.sdc({"set_output_delay 0.2 [get_ports out]"});
    expect_near(f.slack("out", late), free - 0.2 * ns);
    f.undo();
    // One for rising data alone leaves the falling as it was.
    f.sdc({"set_output_delay 0.2 -rise [get_ports out]"});
    expect_near(f.worst("out", late, rise)->value, 0.2 * ns);
    expect_near(f.worst("out", late, fall)->value, 0);
    f.undo();
    f.sdc({"set_input_delay 0.3 [get_ports in]"});
    expect_near(f.slack("out", late), free - 0.3 * ns);
    f.undo();
    // What delays with a clock leave out starts at 0, or has none to subtract.
    const double quick = f.slack("out", early);
    f.sdc({"create_clock -name v -period 10", "set_input_delay -max 0.3 -clock v [get_ports in]", "set_output_delay -max 0.2 -clock v [get_ports out]"});
    expect_near(f.slack("out", late), free - 0.5 * ns);
    expect_near(f.slack("out", early), quick);
    EXPECT_EQ(f.worst("out", early)->clock, -1);
    f.undo(3);
    // One end with a clock.
    f.sdc({"create_clock -name v -period 10", "set_clock_latency 0.4 v", "set_output_delay 0.2 -clock v [get_ports out]"});
    expect_near(f.slack("out", late), free + 0.4 * ns - 0.2 * ns);
    EXPECT_EQ(f.timed->group_name(f.worst("out", late)->group), "v");
    f.undo();
    f.sdc({"set_input_delay 0.3 -clock v [get_ports in]"});
    expect_near(f.slack("out", late), free - 0.3 * ns - 0.4 * ns);
    f.undo(3);
    // Only paths it matches.
    f.undo(2);
    f.sdc({"set_max_delay 1 -rise -to [get_ports out]"});
    EXPECT_EQ(f.paths().size(), 1u);
    EXPECT_FALSE(f.worst("out", late, fall));

    // A register without a clock still has its setup time.
    Timed g("stage", stage);
    g.sdc({"set_max_delay 1 -to [get_pins r1/D]"});
    const auto c = g.worst("r1/D", late);
    ASSERT_TRUE(c);
    EXPECT_EQ(c->clock, -1);
    EXPECT_GT(c->value, 0.03 * ns);
    expect_near(c->slack(), 1 * ns - c->value - c->arrival);
}

TEST(Exceptions, Hierarchy)
{
    Timed f("hier");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_input_delay 0.1 -clock clk [get_ports d]", "set_output_delay 0.2 -clock clk [concat [get_ports q1] [get_ports q2]]"});
    const char *const ends[] = {"u_mid1/u_leaf/u_ff/D", "u_mid2/u_leaf/u_ff/D", "q1", "q2"};
    auto left = [&](const char *command)
    {
        f.sdc({command});
        std::string out;
        for (const char *end : ends)
            out += f.slack(end, late) == none ? "-" : "x";
        EXPECT_EQ(f.message("STA-SRC-011"), "") << command;
        f.undo();
        return out;
    };
    EXPECT_EQ(left("set_false_path -to [get_pins u_mid2/u_leaf/u_ff/D]"), "x-xx");
    // m1 goes into u_mid2 and to u_out: only the way in goes through the pin.
    EXPECT_EQ(left("set_false_path -through [get_pins u_mid2/d]"), "x-xx");
    EXPECT_EQ(left("set_false_path -through [get_pins u_mid1/q]"), "x-x-");
    EXPECT_EQ(left("set_false_path -through [get_pins u_mid2/u_leaf/d]"), "x-xx");
    EXPECT_EQ(left("set_false_path -through [get_nets m1]"), "x-x-");
    EXPECT_EQ(left("set_false_path -through [get_cells u_mid2]"), "x--x");
    // From and to a hierarchical cell: the registers in it.
    EXPECT_EQ(left("set_false_path -from [get_cells u_mid1]"), "x-x-");
    EXPECT_EQ(left("set_false_path -to [get_cells u_mid1]"), "-xxx");
    EXPECT_EQ(left("set_max_delay 1 -from [get_cells u_mid1]"), "xxxx");

    // Two pins of a block on one net: which of them a path takes isn't known,
    // unless all of the block's pins are meant.
    Timed g("joined", R"(
module two (i, j, o, p);
  input i, j;
  output o, p;
  INV_X1 u1 (.A(i), .Z(o));
  INV_X1 u2 (.A(j), .Z(p));
endmodule
module wire_through (i, o);
  input i;
  output o;
  INV_X1 k (.A(i));
endmodule
module joined (a, x, y, z);
  input a;
  output x, y, z;
  wire t;
  two b (.i(a), .j(a), .o(x), .p(y));
  wire_through w (.i(a), .o(t));
  INV_X1 u (.A(t), .Z(z));
endmodule
)");
    {
        // Its two ports are one net.
        le::ext::WriteView view = g.session.write("join");
        const le::Root &root = view.root();
        const auto inside = root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_joined"), "wire_through"));
        ASSERT_TRUE(view.update_port(root.get_port_by_name(inside, "o"), {.net = root.get_port(root.get_port_by_name(inside, "i"))->net}));
    }
    g.sdc({"create_clock -name v -period 1", "set_input_delay 0.1 -clock v [get_ports a]", "set_output_delay 0.1 -clock v [all_outputs]"});
    auto through = [&](const char *object)
    {
        g.message("");
        g.sdc({std::format("set_false_path -through {}", object).c_str()});
        std::string out;
        for (const char *end : {"x", "y", "z"})
            out += g.slack(end, late) == none ? "-" : "x";
        out += g.message("STA-SRC-011").empty() ? "" : " said";
        g.undo();
        return out;
    };
    EXPECT_EQ(through("[get_pins b/o]"), "-xx");
    EXPECT_EQ(through("[get_pins b/i]"), "xxx said");
    EXPECT_EQ(through("[get_cells b]"), "--x");
    EXPECT_EQ(through("[get_pins w/o]"), "xxx said");
    EXPECT_EQ(through("[get_cells w]"), "xxx said");
}

// What can't be honoured is an error, and what does nothing is said.
TEST(Exceptions, FromRegisterOutputs)
{
    // Two outputs: only the paths that leave through the one named.
    const std::string lib = R"(library (two) {
  time_unit : "1ns"; capacitive_load_unit (1, pf);
  cell (DFFQN_T) {
    ff (IQ, IQN) { next_state : "D"; clocked_on : "CK"; }
    pin (D) { direction : input; capacitance : 0.001; }
    pin (CK) { direction : input; capacitance : 0.001; clock : true; }
    pin (Q) { direction : output; function : "IQ";
      timing () { related_pin : "CK"; timing_type : rising_edge; cell_rise (scalar) { values ("0.1"); } cell_fall (scalar) { values ("0.15"); }
        rise_transition (scalar) { values ("0.01"); } fall_transition (scalar) { values ("0.01"); } } }
    pin (QN) { direction : output; function : "IQN";
      timing () { related_pin : "CK"; timing_type : rising_edge; cell_rise (scalar) { values ("0.1"); } cell_fall (scalar) { values ("0.1"); }
        rise_transition (scalar) { values ("0.01"); } fall_transition (scalar) { values ("0.01"); } } }
  }
})";
    Timed f("both", R"(
module DFFQN_T (D, CK, Q, QN);
  input D, CK;
  output Q, QN;
endmodule
module both (clk, d, x, y);
  input clk, d;
  output x, y;
  DFFQN_T r (.D(d), .CK(clk), .Q(x), .QN(y));
endmodule
)",
            {lib});
    f.sdc({clock5, "set_clock_latency 0.4 clk", "set_output_delay 1 -clock clk [all_outputs]"});
    const double x = f.slack("x", late), y = f.slack("y", late);
    f.sdc({"set_false_path -from [get_pins r/Q]"});
    EXPECT_EQ(f.slack("x", late), none);
    EXPECT_EQ(f.slack("y", late), y);
    f.undo();
    // Its own transition there, not the clock pin's.
    f.sdc({"set_false_path -fall_from [get_pins r/Q]"});
    EXPECT_FALSE(f.worst("x", late, fall));
    EXPECT_TRUE(f.worst("x", late, rise));
    f.undo();
    // The clock pin comes before the output.
    f.sdc({"set_false_path -from [get_pins r/Q] -through [get_pins r/CK]"});
    EXPECT_EQ(f.slack("x", late), x);
    f.undo();
    f.sdc({"set_false_path -from [get_pins r/Q] -through [get_pins r/Q]"});
    EXPECT_EQ(f.slack("x", late), none);
    f.undo();
    // As specific as the clock pin or the cell: the later wins. More than a clock.
    f.sdc({"set_multicycle_path 2 -setup -from [get_pins r/Q]", "set_multicycle_path 3 -setup -from [get_pins r/CK]"});
    expect_near(f.slack("x", late), x + 10 * ns);
    f.sdc({"set_multicycle_path 2 -setup -from [get_pins r/Q]", "set_multicycle_path 4 -setup -from [get_clocks clk]"});
    expect_near(f.slack("x", late), x + 5 * ns);
    expect_near(f.slack("y", late), y + 10 * ns);
    f.undo(4);
    // A max delay from there has the launching clock's latency and the register's delay in it.
    f.sdc({"set_max_delay 2 -from [get_pins r/Q]"});
    expect_near(f.slack("x", late), x - 3 * ns);
    EXPECT_EQ(f.name(f.paths({.to = f.set({"x"}), .hold = false}).front().points.front().vertex), "r/CK");
    f.undo();
    f.sdc({"set_max_delay 2 -ignore_clock_latency -from [get_pins r/Q]"});
    expect_near(f.slack("x", late), 2 * ns - 1 * ns - 0.15 * ns);
    f.undo();
    f.sdc({"set_min_delay 1 -from [get_pins r/Q]"});
    EXPECT_TRUE(f.refused().starts_with("STA-SRC-019") && f.refused().contains("use r/CK")) << f.refused();

    // A latch's too.
    Timed g("latchy");
    g.sdc({"create_clock -name clk -period 4 [get_ports clk]", "set_input_delay 0.2 -clock clk [get_ports d]"});
    const double lb = g.slack("lb/D", late), r3 = g.slack("r3/D", late);
    ASSERT_NE(lb, none);
    g.sdc({"set_false_path -from [get_pins la/Q]"});
    EXPECT_EQ(g.slack("lb/D", late), none);
    EXPECT_EQ(g.slack("r3/D", late), r3);
}

TEST(Exceptions, RefusesAndIgnores)
{
    Timed f("stage", stage);
    f.sdc({clock5});
    const double base = f.slack("r2/D", late);
    for (const char *command : {"set_max_delay 1 -from [get_pins u/Z]", "set_max_delay 1 -to [get_pins u/A]", "set_min_delay 1 -from [get_pins r1/Q]",
                                "set_max_delay 1 -to [get_cells u]", "set_max_delay 1 -probe -to [get_pins r2/D]"})
    {
        f.sdc({command});
        EXPECT_TRUE(f.refused().starts_with("STA-SRC-019")) << command << ": " << f.refused();
        f.undo();
        EXPECT_EQ(f.slack("r2/D", late), base);
    }
    f.message("");
    // With what to name instead.
    const std::pair<const char *, const char *> ignored[] = {{"set_false_path -from [get_pins r1/D]", "(use r1/CK)"},
                                                             {"set_false_path -from [get_pins u/Z]", "(use -through)"},
                                                             {"set_false_path -to [get_pins r2/CK]", "(use r2/D)"},
                                                             {"set_false_path -to [get_pins r2/Q]", "(use r2/D)"},
                                                             {"set_multicycle_path 2 -to [get_cells u]", "(use -through)"},
                                                             {"group_path -name g -to [get_pins u/Z]", "(use -through)"}};
    for (const auto &[command, instead] : ignored)
    {
        f.sdc({command});
        EXPECT_EQ(f.slack("r2/D", late), base);
        const std::string said = f.message("STA-SRC-027");
        EXPECT_TRUE(said.contains(instead)) << command << ": " << said;
        f.undo();
    }
    // The object goes: the exception matches nothing, not everything.
    f.sdc({"set_false_path -to [get_pins r1/D]", "set_false_path -from [get_ports d]"});
    f.message("");
    {
        le::ext::WriteView view = f.session.write("delete");
        ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, "r1")));
    }
    f.slacks();
    EXPECT_NE(f.message("STA-SRC-011"), "");
}

// Data that waits for a latch to open; a multicycle gives it other edges.
TEST(Exceptions, Latches)
{
    Timed f("latchy");
    f.sdc({"create_clock -name clk -period 4 [get_ports clk]", "set_input_delay 0.2 -clock clk [get_ports d]"});
    EXPECT_EQ(f.refused(), "");
    f.sdc({"set_false_path -from [get_clocks clk] -to [get_ports q]"});
    EXPECT_EQ(f.refused(), "");
    f.undo();
    // A cycle earlier the latch is open already.
    const auto to_la = [&]
    {
        Check out{.required = none};
        const Slacks &s = f.slacks();
        const auto &graph = s.arrivals().graph();
        s.for_each_check(graph.vertex(graph.netlist().find_pin("la/D")),
                         [&](const Check &c)
                         {
                             if (c.mm == late && c.slack() < out.slack())
                                 out = c;
                         });
        return out;
    };
    const Check before = to_la();
    EXPECT_EQ(before.borrowed(), 0);
    f.sdc({"set_multicycle_path 0 -setup -to [get_cells la]"});
    const Check after = to_la();
    expect_near(after.relation, before.relation - 4 * ns);
    expect_near(after.opens, before.opens - 4 * ns);
    expect_near(after.borrowed(), after.arrival + 2 * ns);
}

TEST(Exceptions, PathGroups)
{
    Timed f("stage", stage);
    f.sdc({clock5, "set_input_delay 1 -clock clk [get_ports d]", "set_output_delay 1 -clock clk [get_ports q]"});
    f.sdc({"group_path -name in -from [get_ports d]", "group_path -name clk -to [get_ports q]", "group_path -default -to [get_pins r2/D]"});
    const Slacks &s = f.slacks();
    std::map<std::string, std::string> groups;
    for (const TimingPath &p : f.paths())
        groups[f.name(p.check.endpoint)] = s.group_name(p.check.group);
    EXPECT_EQ(groups, (std::map<std::string, std::string>{{"r1/D", "in"}, {"r2/D", "auto_default"}, {"q", "clk"}}));
    EXPECT_EQ(s.group_count(), 5);
    EXPECT_EQ(s.summary(late, 4).endpoints, 1u);
    EXPECT_EQ(s.summary(late).endpoints, 3u);
}

// Many exceptions at many pins, so that levels are computed in several chunks
// that each come across new states.
TEST(Exceptions, SameForAnyThreadCount)
{
    std::string ports, outs, body;
    for (int i = 0; i < 300; ++i)
    {
        ports += std::format(", o{}", i);
        outs += std::format("  output o{};\n", i);
        body += std::format("  wire q{0}, n{0};\n  DFF_X1 r{0} (.D(o{0}), .CK(clk), .Q(q{0}));\n  NAND2_X1 g{0} (.A(q{0}), .B({1}), .Z(n{0}));\n"
                            "  XOR2_X1 x{0} (.A(n{0}), .B(d), .Z(o{0}));\n",
                            i, i ? std::format("n{}", i / 2 == i ? 0 : i / 2) : "d");
    }
    Timed f("wide", "module wide (clk, d" + ports + ");\n  input clk, d;\n" + outs + body + "endmodule\n");
    f.sdc({clock5, "set_input_delay 1 -clock clk [get_ports d]", "set_output_delay 1 -clock clk [all_outputs]"});
    for (int i = 0; i < 300; i += 11)
        f.sdc({std::format("set_multicycle_path {} -from [get_cells r{}] -through [get_pins g{}/Z] -to [get_cells r{}]", 2 + i % 3, i, i / 2, (i * 7) % 300).c_str(),
               std::format("set_false_path -from [get_cells r{}] -to [get_ports o{}]", i + 1, i).c_str()});
    f.slacks();
    const auto kept = f.timed;
    std::set<std::uint32_t> states;
    for (VertexId v = 0; v < kept->arrivals().graph().vertices().size(); ++v)
        for (const Arrival &a : kept->arrivals().at(v))
            states.insert(Arrivals::tag(a.tag).state);
    EXPECT_GT(states.size(), 20u);
    for (int threads : {1, 8})
    {
        sta::util::Executor executor(threads);
        le::ext::ReadView view = f.session.read();
        const auto again = Arrivals::run(view.root(), kept->arrivals().clocks_ptr(), {}, &executor, nullptr);
        ASSERT_TRUE(again);
        for (VertexId v = 0; v < kept->arrivals().graph().vertices().size(); ++v)
        {
            const auto a = kept->arrivals().at(v), b = (*again)->at(v);
            ASSERT_EQ(a.size(), b.size());
            for (std::size_t i = 0; i < a.size(); ++i)
            {
                EXPECT_EQ(a[i].tag, b[i].tag);
                for (int mm : {early, late})
                    for (int rf : {rise, fall})
                        EXPECT_TRUE(a[i].v[mm][rf] == b[i].v[mm][rf] || (!is_set(a[i].v[mm][rf]) && !is_set(b[i].v[mm][rf])));
            }
        }
    }
}

// Read, change one thing the kept result depends on, read again; then undo it,
// redo it and undo it.
TEST(Exceptions, FollowsEachDependency)
{
    Timed f("web", web);
    constrain_all(f);
    using Seen = std::vector<std::tuple<std::string, int, std::string, double>>;
    auto see = [&]
    {
        Seen out;
        const Slacks &s = f.slacks();
        for (const EndpointSlack &e : s.endpoints())
            out.emplace_back(f.name(e.endpoint), e.mm, s.group_name(e.group), e.slack);
        return out;
    };
    auto follows = [&](const char *what, auto change)
    {
        SCOPED_TRACE(what);
        const Seen base = see();
        EXPECT_EQ(f.engine->slacks(f.session.read(), f.scenario).value(), f.timed); // kept
        change();
        const Seen changed = see();
        EXPECT_FALSE(changed == base);
        f.undo();
        EXPECT_TRUE(see() == base);
        f.redo();
        EXPECT_TRUE(see() == changed);
        f.undo();
        EXPECT_TRUE(see() == base);
    };
    auto sdc = [&](const char *command) { return [&f, command] { f.sdc({command}); }; };
    auto change = [&](le::StaExceptionChanges changes)
    {
        return [&f, changes]
        {
            le::ext::WriteView view = f.session.write("change");
            const auto listed = view.root().get_sta_mode_exceptions(f.mode);
            ASSERT_TRUE(view.update_sta_exception(*std::prev(listed.end()), changes));
        };
    };
    auto change_point = [&](le::StaExceptionPointChanges changes)
    {
        return [&f, changes]
        {
            le::ext::WriteView view = f.session.write("change");
            const auto listed = view.root().get_sta_mode_exceptions(f.mode);
            const auto points = view.root().get_sta_exception_points(*std::prev(listed.end()));
            ASSERT_TRUE(view.update_sta_exception_point(*points.begin(), changes));
        };
    };
    follows("a false path", sdc("set_false_path -from [get_cells r1]"));
    follows("a multicycle", sdc("set_multicycle_path 2 -through [get_pins x1/Z]"));
    follows("a max delay", sdc("set_max_delay 0.1 -to [get_pins r3/D]"));
    follows("a min delay", sdc("set_min_delay 0.1 -to [get_pins r3/D]"));
    follows("a group", sdc("group_path -name g -to [get_pins r3/D]"));

    f.sdc({"set_multicycle_path 2 -setup -to [get_pins r3/D]"});
    follows("the multiplier", change({.multiplier = 3}));
    follows("the checks", change({.setup_hold = le::StaSetupHold::HOLD}));
    follows("the transition", change({.rf = RF::RISE}));
    follows("-start", change({.start = true}));
    follows("the kind", change({.kind = Kind::FALSE_PATH}));
    follows("the point's transition", change_point({.rf = RF::FALL}));
    follows("the point's role", change_point({.pins = std::vector<le::OccurrenceOf<le::PinId>>{f.netlist->pin_occurrence(f.netlist->find_pin("x1/Z"))}, .role = le::StaPointRole::THROUGH}));
    follows("the point's pins", change_point({.pins = std::vector<le::OccurrenceOf<le::PinId>>{f.netlist->pin_occurrence(f.netlist->find_pin("r2/D"))}}));
    follows("the point itself",
            [&]
            {
                le::ext::WriteView view = f.session.write("delete");
                const auto points = view.root().get_sta_exception_points(*std::prev(view.root().get_sta_mode_exceptions(f.mode).end()));
                ASSERT_TRUE(view.delete_sta_exception_point(*points.begin()));
            });
    follows("no exception", [&] { STA_DELETE(f, exception, exceptions, all_objects); });
    follows("the clocks", sdc("create_clock -name other -period 0.5 [get_ports cb]"));
    f.undo();
    f.sdc({"set_multicycle_path 2 -hold -to [get_pins r3/D]"});
    follows("-end", change({.end = true}));
    f.undo();
    f.sdc({"set_max_delay 0.5 -to [get_clocks other]"});
    follows("the delay", change({.value = 0.6 * ns}));
    follows("-ignore_clock_latency", change({.ignore_clock_latency = true}));
    follows("the point's clocks", change_point({.clocks = std::vector<std::string>{"clk"}}));
    f.undo();
    f.sdc({"group_path -name g -to [get_pins r3/D]"});
    follows("the group's name", change({.group = std::string("h")}));
    follows("-default", change({.default_group = true}));
    f.undo();
    // The later of two alike.
    f.sdc({"set_multicycle_path 2 -setup -to [get_pins r3/D]", "set_multicycle_path 3 -to [get_pins r3/D]"});
    follows("the order", change({.sequence = 0}));
    f.undo(2);

    f.sdc({"set_multicycle_path 2 -setup -from [get_pins r2/CK]"});
    follows("a register's output for its clock pin",
            change_point({.pins = std::vector<le::OccurrenceOf<le::PinId>>{f.netlist->pin_occurrence(f.netlist->find_pin("r1/Q"))}}));
    f.undo();
    f.sdc({"set_multicycle_path 2 -setup -through [get_cells g1]"});
    follows("the point's cells", change_point({.cells = std::vector<le::OccurrenceOf<le::InstanceId>>{{f.netlist->instances()[f.netlist->find_instance("g2")].instance, {}}}}));
    f.undo();
    f.sdc({"set_multicycle_path 2 -setup -through [get_nets n3]"});
    follows("the point's nets", change_point({.nets = std::vector<le::OccurrenceOf<le::NetId>>{f.netlist->net_occurrence(f.netlist->find_net("n2"))}}));
    f.undo();
    f.sdc({"set_max_delay 0.01 -to [get_ports y]"});
    follows("the point's ports", change_point({.ports = std::vector<le::PortId>{f.netlist->pins()[f.netlist->find_pin("z")].port}}));
    EXPECT_EQ(f.refused(), "");
    change({.probe = true})();
    EXPECT_TRUE(f.refused().starts_with("STA-SRC-019"));
    f.undo();
    EXPECT_EQ(f.refused(), "");
    f.undo();
    // The design: the cell a path has to start at, or pass, goes.
    f.sdc({"set_multicycle_path 2 -setup -from [get_cells r2]", "set_multicycle_path 3 -setup -through [get_cells g1]"});
    for (const char *name : {"r2", "g1"})
        follows(name,
                [&]
                {
                    le::ext::WriteView view = f.session.write("delete");
                    ASSERT_TRUE(view.delete_instance(view.root().get_instance_by_name(f.schematic, name)));
                });
    f.undo(2);
    // Where data starts without an input delay.
    // (A delay short enough for its paths to be the worst.)
    f.sdc({"set_max_delay 0.01 -from [get_ports b]"});
    follows("an input delay", [&] { STA_DELETE(f, io_delay, io_delays, on("b")); });
    follows("an output delay", [&] { STA_DELETE(f, io_delay, io_delays, on("y")); });
    follows("clock groups", sdc("set_clock_groups -asynchronous -group clk -group slow"));
    f.undo();

    // Without a clock.
    Timed g("chain");
    g.sdc({"set_max_delay 1 -to [get_ports out]"});
    const double base = g.slack("out", late);
    g.sdc({"set_input_delay 0.3 [get_ports in]"});
    expect_near(g.slack("out", late), base - 0.3 * ns);
    g.undo();
    EXPECT_EQ(g.slack("out", late), base);
    g.sdc({"set_output_delay 0.3 [get_ports out]"});
    expect_near(g.slack("out", late), base - 0.3 * ns);
    g.undo();
    EXPECT_EQ(g.slack("out", late), base);
}

// Saved, and read into a new session with the library: the same slack.
TEST(Exceptions, SavedAndReopened)
{
    Timed f("web", web);
    constrain_all(f);
    f.sdc({"set_false_path -hold -from [get_cells r1]", "set_multicycle_path 2 -rise_from [get_clocks clk] -through [get_pins x1/Z] -to [get_cells r3]",
           "set_max_delay 0.4 -ignore_clock_latency -to [get_ports y]", "group_path -name g -through [get_nets n2]"});
    f.slacks();
    const auto before = f.timed;
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_exceptions_{}.led", getpid());
    ASSERT_TRUE(f.session.write().write_db(path.string()));
    le::Session reopened;
    le::StaScenarioId scenario;
    {
        le::ext::WriteView view = reopened.write("reopen");
        const auto read = view.read_db(path.string());
        std::filesystem::remove(path);
        ASSERT_TRUE(read) << read.error();
        const std::vector<std::string> libs{(liberty_data_dir / "sta_tt_0p9v_nldm.lib").string()};
        ASSERT_TRUE(le::liberty::load_libraries(view, le::liberty::build_files(libs), libs));
        const le::Root &root = view.root();
        ASSERT_TRUE(view.set_current_schematic(root.get_design_schematic(root.get_design_by_name(root.get_library_by_name("d_web"), "web"))));
        scenario = (*sta::model::ensure_scenarios(view)).front();
    }
    le::ext::ExtensionContext ctx{reopened.handle(), "sta"};
    le::ext::ReadView view = reopened.read();
    const auto after = sta::engine(ctx)->slacks(view, scenario);
    ASSERT_TRUE(after) << after.error().text;
    ASSERT_EQ((*after)->endpoints().size(), before->endpoints().size());
    std::multiset<std::pair<std::string, double>> x, y;
    for (const EndpointSlack &e : before->endpoints())
        x.emplace(before->group_name(e.group), e.slack);
    for (const EndpointSlack &e : (*after)->endpoints())
        y.emplace((*after)->group_name(e.group), e.slack);
    EXPECT_EQ(x, y);
}

// Slack with many exceptions, and with derates: STA_BENCH=1 to run it.
TEST(Exceptions, BenchManyExceptions)
{
    if (!std::getenv("STA_BENCH"))
        GTEST_SKIP() << "a benchmark: set STA_BENCH=1";
    constexpr int bits = 128, stages = 60;
    std::string body, ports;
    for (int b = 0; b < bits; ++b)
    {
        ports += std::format(", d{0}, q{0}", b);
        body += std::format("  input d{0};\n  output q{0};\n  BUF_X1 i{0} (.A(d{0}), .Z(s0_{0}));\n  BUF_X1 o{0} (.A(s{1}_{0}), .Z(q{0}));\n", b, stages);
    }
    // Between registers, eight levels that mix each bit with others.
    for (int s = 0; s < stages; ++s)
        for (int b = 0; b < bits; ++b)
        {
            if (b == 0)
                body += std::format("  wire ks{0};\n  CKBUF_X1 cs{0} (.A({1}), .Z(ks{0}));\n", s, s < 2 ? "clk" : std::format("ks{}", s / 2));
            if (b % 16 == 0)
                body += std::format("  wire k{0}_{1};\n  CKBUF_X1 c{0}_{1} (.A(ks{0}), .Z(k{0}_{1}));\n", s, b / 16);
            body += std::format("  DFF_X1 r{0}_{1} (.D(s{0}_{1}), .CK(k{0}_{2}), .Q(n{0}_0_{1}));\n", s, b, b / 16);
            for (int l = 0; l < 8; ++l)
                body += std::format("  NAND2_X1 g{0}_{1}_{2} (.A(n{0}_{1}_{2}), .B(n{0}_{1}_{3}), .Z({4}));\n", s, l, b, (b + (1 << (l % 7))) % bits,
                                    l == 7 ? std::format("s{}_{}", s + 1, b) : std::format("n{}_{}_{}", s, l + 1, b));
        }
    std::string wires;
    for (int s = 0; s <= stages; ++s)
        for (int b = 0; b < bits; ++b)
        {
            wires += std::format("  wire s{}_{};\n", s, b);
            for (int l = 0; s < stages && l < 8; ++l)
                wires += std::format("  wire n{}_{}_{};\n", s, l, b);
        }
    Timed f("bench_exceptions", "module bench_exceptions (clk" + ports + ");\n  input clk;\n" + wires + body + "endmodule\n");
    f.sdc({clock5, "set_input_delay 1 -clock clk [all_inputs]", "set_output_delay 1 -clock clk [all_outputs]"});
    auto time = [&](const char *what)
    {
        const le::ext::ReadView view = f.session.read();
        ASSERT_TRUE(f.engine->delay_calc(view, f.scenario));
        const auto start = std::chrono::steady_clock::now();
        ASSERT_TRUE(f.engine->clock_arrivals(view, f.scenario));
        const auto t0 = std::chrono::steady_clock::now();
        const auto data = f.engine->arrivals(view, f.scenario);
        const auto t1 = std::chrono::steady_clock::now();
        const auto slacks = f.engine->slacks(view, f.scenario);
        const auto t2 = std::chrono::steady_clock::now();
        ASSERT_TRUE(slacks) << slacks.error().text;
        std::size_t most = 0, all = 0;
        for (VertexId v = 0; v < (*data)->graph().vertices().size(); ++v)
        {
            most = std::max(most, (*data)->at(v).size());
            all += (*data)->at(v).size();
        }
        std::cout << std::format("{:40} clocks {:8.1f} ms  arrivals {:8.1f} ms  slack {:8.1f} ms  {} arrivals, at most {} at a pin\n", what,
                                 std::chrono::duration<double, std::milli>(t0 - start).count(),
                                 std::chrono::duration<double, std::milli>(t1 - t0).count(), std::chrono::duration<double, std::milli>(t2 - t1).count(), all, most);
    };
    time("no exceptions");
    f.sdc({"set_timing_derate -late 1.05", "set_timing_derate -early 0.95"});
    time("derates of the design");
    f.sdc({"set_timing_derate -late 1.1 [get_cells g*]"});
    time("and of 61440 cells");
    f.undo(3);
    // Clock reconvergence pessimism: with no violations, some and only violations.
    for (const char *period : {"5", "0.55", "0.3"})
    {
        f.sdc({std::format("create_clock -name clk -period {} [get_ports clk]", period).c_str(), "set_input_delay 0.1 -clock clk [all_inputs]", "set_output_delay 0.1 -clock clk [all_outputs]",
               "set_propagated_clock clk", "set_timing_derate -late 1.05", "set_timing_derate -early 0.95"});
        for (const char *enabled : {"false", "true"})
        {
            {
                le::ext::WriteView view = f.session.write("option");
                ASSERT_TRUE(sta::model::set_option(view, "shared_clock_credit", enabled));
            }
            time(std::format("period {}, shared_clock_credit {}", period, enabled).c_str());
            const Slacks &s = f.slacks();
            const auto start = std::chrono::steady_clock::now();
            const std::size_t found = find_paths(s, {.max_paths = 1000, .nworst = 10}).size();
            std::cout << std::format("{:40} {} of {} endpoints violated, {} paths in {:.1f} ms\n", "", s.summary(late).violations, s.endpoints().size(), found,
                                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        f.undo(8);
    }
    int made = 0;
    auto add = [&](int count, auto command)
    {
        for (int i = 0; i < count; ++i, ++made)
            f.sdc({command(i).c_str()});
    };
    add(1000, [&](int i) { return std::format("set_false_path -to [get_pins r{}_{}/D]", 1 + i % (stages - 1), (i * 7) % bits); });
    time("1000 -to a pin");
    f.undo(made);
    made = 0;
    add(1000, [&](int i) { return std::format("set_multicycle_path 2 -setup -through [get_pins g{}_4_{}/Z]", i % stages, (i * 7) % bits); });
    time("1000 -through a pin");
    f.undo(made);
    made = 0;
    add(1000, [&](int i) { return std::format("set_multicycle_path 2 -setup -from [get_cells r{}_{}] -to [get_cells r{}_{}]", i % (stages - 1), (i * 7) % bits, i % (stages - 1) + 1, (i * 11) % bits); });
    time("1000 -from a cell -to a cell");
    f.undo(made);
}
