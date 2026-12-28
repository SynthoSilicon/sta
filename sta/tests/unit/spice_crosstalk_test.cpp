// SPICE decks of what a net's neighbours do to it (STA-124, plan §5.16.6): the delay they
// add to a stage, and the glitches they make on a net that is held.
//
// The golden decks are written by
//   sta_tests --gtest_also_run_disabled_tests --gtest_filter='*WriteGoldenCrosstalkDecks*'

#include "spice_correlation_fixture.hpp"

#include "model/analysis.hpp"
#include "si/crosstalk.hpp"
#include "si/glitches.hpp"

namespace
{
    // Two rows from register to register, whose nets v and g are neighbours.
    const char *const two_paths = R"(
module coupled (clk, a, b);
  input clk, a, b;
  wire q1, q2, v, g, x, y;
  DFF_X1 r1 (.D(a), .CK(clk), .Q(q1));
  NAND2_X1 u1 (.A(q1), .B(q1), .Z(v));
  INV_X1 u2 (.A(v), .Z(x));
  DFF_X1 r2 (.D(x), .CK(clk), .Q());
  DFF_X1 r3 (.D(b), .CK(clk), .Q(q2));
  INV_X1 w1 (.A(q2), .Z(g));
  INV_X1 w2 (.A(g), .Z(y));
  DFF_X1 r4 (.D(y), .CK(clk), .Q());
endmodule
)";

    struct Coupled : Correlated
    {
        le::NetParasiticsId neighbour;

        explicit Coupled(bool crosstalk = true) : Correlated("coupled", two_paths)
        {
            sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_input_transition 0.05 [all_inputs]", "set_propagated_clock [all_clocks]",
                 "set_input_delay 0.1 -clock clk [get_ports {a b}]"});
            neighbour = couple("g", "w1/Z", "w2/A", {}, 0);
            couple("v", "u1/Z", "u2/A", neighbour, 3);
            if (crosstalk)
                option("crosstalk", "1");
            option("glitches", "1");
            option("glitch_min_height", "0.0001");
        }

        // A wire of three nodes, with `coupling` fF from its middle and as much from its end.
        le::NetParasiticsId couple(const char *net, const char *from, const char *to, le::NetParasiticsId other, double coupling, double unknown = 0)
        {
            std::shared_ptr<const FlatNetlist> netlist;
            {
                le::ext::ReadView view = session.read();
                netlist = *engine->netlist(view);
            }
            le::ext::WriteView view = session.write("extract");
            le::ext::ParasiticsBuilder rc;
            const std::uint32_t x = rc.add_node(), middle = rc.add_node(), y = rc.add_node();
            rc.add_pin(x, netlist->pin_occurrence(netlist->find_pin(from)));
            rc.add_pin(y, netlist->pin_occurrence(netlist->find_pin(to)));
            rc.add_resistor(x, middle, 200);
            rc.add_resistor(middle, y, 200);
            for (const std::uint32_t node : {x, middle, y})
                rc.add_capacitor(node, 1 * ff);
            if (coupling > 0)
                for (const std::uint32_t node : {middle, y})
                    rc.add_coupling(node, other, node, coupling * ff);
            if (unknown > 0)
                rc.add_coupling(x, {}, 0, unknown * ff);
            const auto made = rc.create(view, rc_corner, netlist->net_occurrence(netlist->find_net(net)), "ours");
            EXPECT_TRUE(made);
            return *made;
        }
        void option(const char *name, const char *value)
        {
            le::ext::WriteView view = session.write("option");
            ASSERT_TRUE(sta::model::set_option(view, name, value));
        }

        // A deck of the worst path from r1 to r2, or a glitch's.
        sta::Result<Deck> crosstalk_deck(const std::string &name = "p1_x2", bool late_path = true, DeckTypes types = {.stage = false, .path = false, .crosstalk = true})
        {
            const auto of = path("r1/CK", "r2/D", late_path);
            if (of.empty())
                return sta::fail("none", "no path");
            const auto all = decks(of, types);
            if (!all)
                return std::unexpected(all.error());
            for (const NamedDeck &d : all->front().decks)
                if (d.name == name)
                    return d.deck;
            return sta::fail("none", name);
        }
        sta::Result<Deck> glitch_deck(le::StaGlitchType type, const std::string &receiver = "u2/A")
        {
            le::ext::ReadView view = session.read();
            const std::vector<GlitchPoint> one{{"v", receiver, type}};
            const auto all = glitch_decks(*engine, view, setup, scenario, one, {});
            return all ? all->front().decks.front().deck : std::unexpected(all.error());
        }

        // Stores a snapshot, and gives its glitches.
        std::vector<le::StaGlitchId> glitches(const std::string &receiver = "u2/A")
        {
            store({"-count", "1"});
            std::vector<le::StaGlitchId> out;
            le::ext::ReadView view = session.read();
            view.root().for_each_sta_glitch_id(
                [&](le::StaGlitchId id)
                {
                    if (view.root().get_sta_glitch(id)->receiver == receiver)
                        out.push_back(id);
                });
            return out;
        }
        std::string glitch_tokens(const std::vector<le::StaGlitchId> &ids)
        {
            le::ext::ReadView view = session.read();
            Args out;
            for (const auto id : ids)
                out.push_back(view.format_token(id));
            return sta::util::join_tcl_list(out);
        }
        sta::Result<void> write_all(const Args &more)
        {
            Args args{"-setup", "ours", "-dir", (dir / "decks").string()};
            args.insert(args.end(), more.begin(), more.end());
            return sta::results::write_spice_decks(ctx, *engine, args);
        }
    };

    std::size_t count(const std::string &text, const std::string &what)
    {
        std::size_t n = 0;
        for (std::size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1))
            ++n;
        return n;
    }

    // The points of a voltage source.
    std::vector<std::pair<double, double>> wave_of(const std::string &text, const std::string &node)
    {
        std::vector<std::pair<double, double>> out;
        const std::size_t at = text.find("\nV_" + node + " ");
        EXPECT_NE(at, std::string::npos) << node;
        if (at == std::string::npos)
            return out;
        const std::size_t from = text.find("PWL(", at) + 4;
        std::string points = text.substr(from, text.find(')', from) - from);
        std::ranges::replace(points, '+', ' ');
        std::istringstream in(points);
        for (double t = 0, v = 0; in >> t >> v;)
            out.emplace_back(t, v);
        return out;
    }

    // All the capacitance between a net's nodes and `to`: nodes are called after it.
    double farads(const std::string &text, const std::string &to)
    {
        double sum = 0;
        std::istringstream lines(text);
        for (std::string line; std::getline(lines, line);)
        {
            std::istringstream words(line);
            std::string name, a, b;
            double value = 0;
            if (line.starts_with("C") && words >> name >> a >> b >> value && b == to)
                sum += value;
        }
        return sum;
    }
}

TEST(SpiceCircuitParts, CouplingsDifferencesAndParameters)
{
    sta::spice::Setup setup;
    Circuit c(setup);
    c.coupling("a", "b", 2e-15);
    c.coupling("a", "b", 0);
    c.difference("n", "a", "b");
    c.parameter("half", 0.25);
    c.measure("w", {.node = "n", .rise = true, .parameter = "half"}, {.node = "a", .volts = 0.5, .rise = false, .last = true}, 0);
    const std::string text = c.text({}, 1e-9);
    EXPECT_TRUE(text.contains("\nC1 a b 2e-15\nE2 n 0 a b 1\n")) << text;
    EXPECT_TRUE(text.contains(".meas tran w TRIG v(n) VAL='half' TD=0 RISE=1\n+ TARG v(a) VAL=0.5 TD=0 FALL=LAST\n")) << text;
    EXPECT_TRUE(with_parameter(text, "half", 0.5)->contains("\n.param half=0.5\n"));
    EXPECT_EQ(*with_parameter(text, "half", 0.25), text);
    EXPECT_EQ(*with_parameter(".param half=1", "half", 2), ".param half=2");
    EXPECT_FALSE(with_parameter(text, "hal", 0.5));
}

// The stage twice, once with couplings to a neighbour that switches against it when STA says.
TEST(SpiceCrosstalk, DeckOfAStage)
{
    Coupled f;
    for (const bool late_path : {true, false})
    {
        SCOPED_TRACE(late_path ? "setup" : "hold");
        const auto deck = f.crosstalk_deck("p1_x2", late_path);
        ASSERT_TRUE(deck) << why(deck);
        const std::string &text = deck->text;
        const auto path = f.path("r1/CK", "r2/D", late_path);
        const auto &points = path.front().points;
        const int mm = late_path ? late : early;
        le::ext::ReadView view = f.session.read();
        const auto delays = *f.engine->delay_calc(view, f.scenario);
        const auto &graph = delays->graph();
        std::size_t at = 0;
        while (f.engine->netlist(view).value()->pin_name(graph.vertices()[points[at].vertex].pin) != "u2/A")
            ++at;
        const int rf = points[at].rf;
        const auto detail = *(*f.engine->crosstalk_details(view, f.scenario))(points[at].edge, mm, rf);
        ASSERT_EQ(detail.aggressors.size(), 1u);
        ASSERT_NE(detail.delta.delay, 0);

        const Quantities &q = deck->quantities;
        ASSERT_EQ(q.size(), 3u);
        EXPECT_EQ(q[0].name, "d_1");
        EXPECT_EQ(q[0].kind, Quantity::Kind::delay);
        EXPECT_TRUE(q[0].from.starts_with("u1/")) << q[0].from;
        EXPECT_EQ(q[0].to, "u2/A");
        EXPECT_EQ(q[1].name, "x_1");
        EXPECT_EQ(q[1].kind, Quantity::Kind::crosstalk);
        EXPECT_NEAR(q[1].value, delays->crosstalk(points[at].edge)->delay[mm][rf], 1e-18);
        EXPECT_EQ(late_path, q[1].value > 0);
        EXPECT_EQ(q[2].name, "s_1");
        // What timing has with crosstalk, both parts.
        EXPECT_NEAR(q[2].value, 0.6 * delays->edge(points[at].edge).slew[mm][rf][rf], 2e-15);

        EXPECT_EQ(count(text, "\nXu1"), 2u);
        EXPECT_EQ(count(text, "\nXu2"), 2u);
        // Both copies have the whole capacitance; in one, 6 fF of it goes to the neighbour.
        EXPECT_NEAR(farads(text, "neighbour_g"), 6 * ff, 1e-20);
        EXPECT_NEAR(farads(text, "0"), (9 + 3) * ff + 2 * delays->load(graph.vertex(graph.netlist().find_pin("u2/Z"), true), mm, rise), 1e-19) << text;
        const auto wave = wave_of(text, "neighbour_g");
        ASSERT_EQ(wave.size(), 3u);
        EXPECT_NEAR(wave[2].first - wave[1].first, detail.aggressors[0].ramp, 1e-17);
        // Against it to make it late, with it to make it early.
        EXPECT_EQ(wave[2].second > wave[1].second, (rf == rise) != late_path);
        EXPECT_NEAR(std::abs(wave[2].second - wave[1].second), 0.9, 1e-9);
        EXPECT_EQ(text.contains("RISE=LAST") || text.contains("FALL=LAST"), late_path);
        // Its start, from the change at u1's input through STA's delay.
        const auto source = wave_of(text, std::string(q[0].from) == "u1/A" ? "u1_A" : "u1_B");
        const double input = (source[source.size() - 2].first + source.back().first) / 2;
        const double output = input + delays->cell_case(points[at - 1].edge, mm, points[at - 2].rf, rf, delays->slew(points[at - 2].vertex, mm, points[at - 2].rf))->delay;
        EXPECT_NEAR(wave[1].first, output - delays->slew(points[at - 1].vertex, mm, rf) / 2 + detail.delta.starts[0], 0.01 * ps);
        EXPECT_GT(wave[1].first, 0);
    }
}

// Stages without a neighbour that switches have no deck, and the numbers are the stage decks'.
TEST(SpiceCrosstalk, OnlyWhereNeighboursSwitch)
{
    Coupled f;
    const auto names = [&](DeckTypes types)
    {
        std::vector<std::string> out;
        const auto all = f.decks(f.path("r1/CK", "r2/D"), types);
        EXPECT_TRUE(all) << (all ? "" : all.error().text);
        if (all)
            for (const NamedDeck &d : all->front().decks)
                out.push_back(d.name + (d.deck ? "" : " " + why(d.deck)));
        return out;
    };
    const DeckTypes only{.stage = false, .path = false, .crosstalk = true};
    EXPECT_EQ(names({.stage = true, .path = false, .crosstalk = true}), (std::vector<std::string>{"p1_s1", "p1_s2", "p1_s3", "p1_x2"}));
    // One that never switches when it does.
    f.sdc({"set_case_analysis 0 r3/Q"});
    EXPECT_EQ(names(only), std::vector<std::string>());
    ASSERT_TRUE(*f.session.write().undo());
    EXPECT_EQ(names(only), std::vector<std::string>{"p1_x2"});
    // Without crosstalk: none, or an error where it was asked for.
    f.option("crosstalk", "0");
    EXPECT_EQ(names(only), std::vector<std::string>());
    const auto refused = f.decks(f.path("r1/CK", "r2/D"), {.stage = false, .path = false, .crosstalk = true, .needs_crosstalk = true});
    ASSERT_FALSE(refused);
    EXPECT_EQ(refused.error().id, "STA-SPC-018");
    EXPECT_TRUE(refused.error().text.contains("scenario default has no crosstalk")) << refused.error().text;
}

// Neighbours that an RC estimate doesn't know are one more, as fast as the net itself.
TEST(SpiceCrosstalk, UnknownNeighbours)
{
    Coupled f;
    f.couple("v", "u1/Z", "u2/A", f.neighbour, 3, 4);
    const auto deck = f.crosstalk_deck();
    ASSERT_TRUE(deck) << why(deck);
    EXPECT_NEAR(farads(deck->text, "neighbour_unknown_neighbours"), 4 * ff, 1e-20);
    EXPECT_NEAR(farads(deck->text, "neighbour_g"), 6 * ff, 1e-20);
}

// Small ones are one source, which only as much of their coupling as counts goes to.
TEST(SpiceCrosstalk, SmallNeighbours)
{
    Coupled f;
    f.option("crosstalk_min_share", "0.9");
    f.option("crosstalk_small_chance", "0.01");
    const auto deck = f.crosstalk_deck();
    ASSERT_TRUE(deck) << why(deck);
    EXPECT_NEAR(farads(deck->text, "neighbour_small_neighbours"), (0.01 + 3 * std::sqrt(0.01 * 0.99)) * 6 * ff, 1e-20);
    EXPECT_FALSE(deck->text.contains("neighbour_g"));
}

// The net of an input port has no driver to simulate.
TEST(SpiceCrosstalk, AnInputPortsNet)
{
    Correlated f("fed", "module fed (clk, a, b);\n  input clk, a, b;\n  DFF_X1 r1 (.D(a), .CK(clk), .Q());\n  DFF_X1 r2 (.D(b), .CK(clk), .Q());\nendmodule\n");
    f.sdc({"create_clock -name clk -period 2 [get_ports clk]", "set_input_transition 0.05 [all_inputs]", "set_input_delay 0.1 -clock clk [get_ports {a b}]"});
    std::shared_ptr<const FlatNetlist> netlist;
    {
        le::ext::ReadView view = f.session.read();
        netlist = *f.engine->netlist(view);
    }
    le::NetParasiticsId other;
    for (const char *net : {"b", "a"})
    {
        le::ext::WriteView view = f.session.write("extract");
        le::ext::ParasiticsBuilder rc;
        const std::uint32_t x = rc.add_node(), y = rc.add_node();
        rc.add_port(x, {netlist->pins()[netlist->find_pin(net)].port, {}});
        rc.add_pin(y, netlist->pin_occurrence(netlist->find_pin(*net == 'a' ? "r1/D" : "r2/D")));
        rc.add_resistor(x, y, 500);
        rc.add_capacitor(y, 2 * ff);
        if (*net == 'a')
            rc.add_coupling(y, other, 1, 4 * ff);
        const auto made = rc.create(view, f.rc_corner, netlist->net_occurrence(netlist->find_net(net)), "ours");
        ASSERT_TRUE(made);
        other = *made;
    }
    {
        le::ext::WriteView view = f.session.write("option");
        ASSERT_TRUE(sta::model::set_option(view, "crosstalk", "1"));
    }
    const auto all = f.decks(f.path("a", "r1/D"), {.crosstalk = true});
    ASSERT_TRUE(all) << all.error().text;
    const NamedDeck &last = all->front().decks.back();
    EXPECT_EQ(last.name, "p1_x1");
    EXPECT_TRUE(why(last.deck).starts_with("STA-SPC-010 a: an input port has no driver")) << why(last.deck);
}

// Each thing that the decks depend on beyond a stage's: the neighbours and their timing.
TEST(SpiceCrosstalk, FollowEdits)
{
    Coupled f;
    // A second cell that u1 can be: the decks are only written.
    const std::string file = (f.dir / "cells.sp").string();
    std::ofstream(file) << file_text(data_dir / "spice/cells.sp") << ".subckt NOR2_X1 A B Z VDD VSS\n.ends\n";
    ASSERT_TRUE(f.session.write("edit").update_sta_spice_setup(f.setup, {.cell_netlists = std::vector{file}}));
    const auto texts = [&]
    {
        const auto deck = f.crosstalk_deck(), glitch = f.glitch_deck(le::StaGlitchType::LOW_UP);
        EXPECT_TRUE(deck) << why(deck);
        EXPECT_TRUE(glitch) << why(glitch);
        return std::pair(deck ? deck->text : "", glitch ? glitch->text : "");
    };
    const auto first = texts();
    int edits = 0;
    const auto follows = [&](const char *what, auto change)
    {
        SCOPED_TRACE(what);
        change();
        ++edits;
        const auto now = texts();
        EXPECT_NE(now.first, first.first) << what;
        EXPECT_NE(now.second, first.second) << what;
        ASSERT_TRUE(*f.session.write().undo()) << what;
        EXPECT_EQ(texts(), first) << what << " undone";
    };
    follows("the coupling", [&] { f.couple("v", "u1/Z", "u2/A", f.neighbour, 5); });
    follows("the coupling's scale", [&] { ASSERT_TRUE(f.session.write("edit").update_rc_corner(f.rc_corner, {.coupling_scale = 1.5})); });
    follows("the neighbour's driver", [&] { f.swap("w1", "INV_X2"); });
    follows("the net's driver", [&] { f.swap("u1", "NOR2_X1"); });
    follows("the supply", [&] { ASSERT_TRUE(f.session.write("edit").create_sta_supply_voltage({.corner = f.corner, .name = "VDD", .voltage = 0.85})); });
    EXPECT_EQ(edits, 5);
}

// The driver holds its net, and the neighbour switches once that has settled.
TEST(SpiceGlitches, DeckOfAGlitch)
{
    Coupled f;
    using Type = le::StaGlitchType;
    for (const Type type : {Type::LOW_UP, Type::HIGH_DOWN, Type::HIGH_UP, Type::LOW_DOWN})
    {
        SCOPED_TRACE(le::to_string(type));
        const auto deck = f.glitch_deck(type);
        ASSERT_TRUE(deck) << why(deck);
        const bool high = type == Type::HIGH_DOWN || type == Type::HIGH_UP, up = type == Type::LOW_UP || type == Type::HIGH_UP;
        const std::string &text = deck->text;
        EXPECT_EQ(count(text, "\nXu1"), 1u);
        EXPECT_NEAR(farads(text, "neighbour_g"), 6 * ff, 1e-20);
        ASSERT_EQ(deck->quantities.size(), 2u);
        const Quantity &height = deck->quantities[0], &width = deck->quantities[1];
        EXPECT_EQ(height.kind, Quantity::Kind::height);
        EXPECT_EQ(height.name, "v_1");
        EXPECT_EQ(height.from, "u1/Z");
        EXPECT_EQ(height.to, "u2/A");
        EXPECT_EQ(height.to_rise, up);
        EXPECT_EQ(width.name, "w_1");
        EXPECT_GT(height.value, 0);
        EXPECT_GT(width.value, 0);
        EXPECT_TRUE(text.contains(std::format("\n.param sta_half_height={}\n", number(height.value / 2)))) << text;
        const auto wave = wave_of(text, "neighbour_g");
        ASSERT_EQ(wave.size(), 3u);
        EXPECT_EQ(wave[2].second > wave[1].second, up);
        // The net gets to its level by the last change of its driver's input, long before.
        const auto a = wave_of(text, text.contains("\nV_u1_A ") ? "u1_A" : "u1_B");
        EXPECT_EQ(a.back().second < 0.1, high) << "a NAND";
        EXPECT_GT(wave[1].first, a.back().first + 50 * ps);
        // From the rail that it is held at, in the direction it is pushed.
        const std::string node = up ? (high ? " VDD 1\n" : " VSS 1\n") : (high ? " glitch 0 VDD " : " glitch 0 VSS ");
        EXPECT_TRUE(text.contains(node)) << node << text;
    }
    const auto unknown = f.glitch_deck(Type::LOW_UP, "w9/A");
    ASSERT_FALSE(unknown);
    EXPECT_EQ(unknown.error().id, "STA-SPC-018");
    EXPECT_TRUE(unknown.error().text.contains("w9/A has no LOW_UP glitch in scenario default")) << unknown.error().text;
}

// The neighbours' couplings are whole ones even when crosstalk is off and they count otherwise.
TEST(SpiceGlitches, WithoutCrosstalk)
{
    Coupled f(false);
    f.option("coupling_cap_factor", "0");
    const auto deck = f.glitch_deck(le::StaGlitchType::LOW_UP);
    ASSERT_TRUE(deck) << why(deck);
    EXPECT_NEAR(farads(deck->text, "neighbour_g"), 6 * ff, 1e-20);
}

// What holds a net without a cell that switches it isn't known.
TEST(SpiceGlitches, DriversThatCanNotBeSimulated)
{
    Coupled f;
    const std::string file = (f.dir / "cells.sp").string();
    std::ofstream(file) << ".subckt INV_X1 A Z VDD VSS\n.ends\n";
    ASSERT_TRUE(f.session.write("edit").update_sta_spice_setup(f.setup, {.cell_netlists = std::vector{file}}));
    const auto deck = f.glitch_deck(le::StaGlitchType::LOW_UP);
    ASSERT_FALSE(deck);
    EXPECT_EQ(deck.error().id, "STA-SPC-012");
}

// Stored glitches and paths to decks, a simulator, objects and the report.
TEST(SpiceGlitches, WriteRunAndReport)
{
    Coupled f;
    f.pretend();
    const auto paths = f.store({"-count", "100", "-per_endpoint", "100"});
    std::vector<le::StaGlitchId> glitches;
    {
        le::ext::ReadView view = f.session.read();
        view.root().for_each_sta_glitch_id([&](le::StaGlitchId id) { glitches.push_back(id); });
    }
    ASSERT_GE(glitches.size(), 4u);
    ASSERT_TRUE(f.write(paths, {"-glitches", f.glitch_tokens(glitches), "-type", "crosstalk"})) << f.last_message();
    const std::string said = f.last_message();
    EXPECT_TRUE(said.contains(std::format("of {} path(s) and {} glitch(es) in", paths.size(), glitches.size()))) << said;
    const auto run = f.simulate_all();
    ASSERT_TRUE(run) << text_of(run);
    const auto results = f.results(*run);
    std::map<le::StaCorrelationQuantity, int> kinds;
    {
        le::ext::ReadView view = f.session.read();
        for (const auto &x : results)
        {
            ++kinds[x.quantity];
            EXPECT_EQ(x.message, "") << x.deck << " " << x.measure;
            const bool glitch = x.deck.starts_with("g");
            EXPECT_EQ(view.root().get_sta_path(x.path) != nullptr, !glitch) << x.deck;
            ASSERT_EQ(view.root().get_sta_glitch(x.glitch) != nullptr, glitch) << x.deck;
            EXPECT_EQ(x.scenario_name, "default");
            if (glitch)
            {
                EXPECT_EQ(x.glitch, glitches[std::atoi(x.deck.c_str() + 1) - 1]) << x.deck;
                EXPECT_EQ(view.root().get_sta_glitch(x.glitch)->receiver, x.to_name);
            }
            if (x.quantity == le::StaCorrelationQuantity::GLITCH_HEIGHT)
            {
                EXPECT_FALSE(x.sta_value || x.spice_value || x.error);
                ASSERT_TRUE(x.sta_voltage && x.spice_voltage && x.voltage_error);
                EXPECT_NEAR(*x.sta_voltage, view.root().get_sta_glitch(x.glitch)->height, 1e-8);
                EXPECT_NEAR(*x.spice_voltage, 1.25 * *x.sta_voltage, 1e-6);
                EXPECT_NEAR(*x.voltage_error, *x.sta_voltage - *x.spice_voltage, 1e-12);
            }
            else
            {
                EXPECT_FALSE(x.sta_voltage || x.spice_voltage || x.voltage_error);
                ASSERT_TRUE(x.sta_value && x.spice_value);
                EXPECT_NEAR(*x.spice_value, 1.25 * *x.sta_value, 1e-5 * std::abs(*x.sta_value));
            }
            if (x.relative_error)
                EXPECT_NEAR(std::abs(*x.relative_error), 0.2, 1e-5);
        }
    }
    EXPECT_EQ(kinds[le::StaCorrelationQuantity::GLITCH_HEIGHT], static_cast<int>(glitches.size()));
    EXPECT_EQ(kinds[le::StaCorrelationQuantity::GLITCH_WIDTH], static_cast<int>(glitches.size()));
    EXPECT_GT(kinds[le::StaCorrelationQuantity::CROSSTALK], 0);
    // The width's own simulation measures at half the height of the first.
    const std::string half = file_text(f.dir / "decks" / "g1_half.sp");
    const std::string parameter = "\n.param sta_half_height=";
    ASSERT_TRUE(half.contains(parameter)) << half;
    EXPECT_NEAR(std::strtod(half.c_str() + half.find(parameter) + parameter.size(), nullptr), 1.25 * f.session.read().root().get_sta_glitch(glitches[0])->height / 2, 1e-6);

    const auto text = f.show({"-count", "100", "-csv", (f.dir / "all.csv").string()});
    ASSERT_TRUE(text) << text_of(text);
    std::cout << *text;
    for (const char *part : {"delay that neighbours add\n", "glitch height, V\n", "glitch width\n", ", or 0.01", " u2/A up"})
        EXPECT_TRUE(text->contains(part)) << part;
    EXPECT_TRUE(file_text(f.dir / "all.csv").contains(",height,u1/Z,rise,u2/A,rise,"));

    // From the files alone, with the newest snapshot's glitches.
    f.store({"-count", "1"});
    const auto again = f.read_again();
    ASSERT_TRUE(again) << text_of(again);
    const auto second = f.results(*again);
    ASSERT_EQ(second.size(), results.size());
    for (std::size_t i = 0; i < second.size(); ++i)
    {
        EXPECT_EQ(second[i].quantity, results[i].quantity);
        EXPECT_EQ(second[i].spice_voltage.has_value(), results[i].spice_voltage.has_value());
        if (second[i].deck.starts_with("g"))
        {
            EXPECT_TRUE(f.session.read().root().get_sta_glitch(second[i].glitch));
            EXPECT_NE(second[i].glitch, results[i].glitch);
        }
    }
}

// A glitch whose first or second simulation fails says why.
TEST(SpiceGlitches, Failures)
{
    Coupled f;
    const auto glitches = f.glitches();
    ASSERT_GE(glitches.size(), 2u);
    ASSERT_TRUE(f.write_all({"-glitches", f.glitch_tokens(glitches)})) << f.last_message();
    const auto of = [&](const Args &settings)
    {
        f.pretend(settings);
        const auto run = f.simulate_all();
        EXPECT_TRUE(run) << text_of(run);
        auto out = f.results(*run);
        std::erase_if(out, [](const auto &x) { return x.deck != "g1.sp"; });
        EXPECT_EQ(out.size(), 2u);
        return out;
    };
    auto x = of({"FAIL=g1.sp"});
    EXPECT_TRUE(!x[0].spice_voltage && !x[1].spice_value);
    EXPECT_TRUE(x[0].message.contains("STA-SPC-016") && x[1].message == x[0].message) << x[0].message << "\n" << x[1].message;
    x = of({"SKIP=^v_1$"});
    EXPECT_TRUE(!x[0].spice_voltage && !x[1].spice_value && x[1].message.contains("STA-SPC-007")) << x[1].message;
    x = of({"SKIP=^w_1$"});
    EXPECT_TRUE(x[0].spice_voltage && !x[1].spice_value && x[1].message.contains("STA-SPC-007")) << x[1].message;
    // A net that doesn't move, or moves the other way.
    x = of({"FACTOR=0"});
    EXPECT_EQ(x[0].spice_voltage, 0.0);
    EXPECT_FALSE(x[0].relative_error);
    EXPECT_TRUE(!x[1].spice_value && x[1].message.contains("didn't move")) << x[1].message;
    // A deck without the parameter.
    std::filesystem::path file = f.dir / "decks" / "g1.sp";
    std::string text = file_text(file);
    text.erase(text.find(".param sta_half_height"), 5);
    std::ofstream(file) << text;
    x = of({});
    EXPECT_TRUE(x[0].spice_voltage && !x[1].spice_value && x[1].message.contains("STA-SPC-017")) << x[1].message;
}

TEST(SpiceGlitches, Refusals)
{
    Coupled f;
    const auto glitches = f.glitches();
    ASSERT_FALSE(glitches.empty());
    const std::string own = f.glitch_tokens(glitches);
    EXPECT_TRUE(is(f.write_all({}), "STA-SPC-018", "-paths or -glitches has to say"));
    EXPECT_TRUE(is(f.write_all({"-glitches", ""}), "STA-SPC-018", "-glitches is empty"));
    EXPECT_TRUE(is(f.write_all({"-glitches", "", "-paths", ""}), "STA-SPC-018", "-paths and -glitches are empty"));
    EXPECT_TRUE(is(f.write_all({"-glitches", "u2/A"}), "STA-SPC-018", "isn't a glitch of a snapshot"));
    EXPECT_TRUE(is(f.write_all({"-paths", own}), "STA-SPC-018", "isn't a path of a snapshot"));
    EXPECT_TRUE(is(f.write_all({"-glitches", own, "-type", "crosstalk"}), "STA-RPT-001", "-type is for the decks of -paths"));
    EXPECT_FALSE(std::filesystem::exists(f.dir / "decks")) << "nothing was written";
    ASSERT_TRUE(f.write_all({"-glitches", own}));
    // The neighbour's coupling changed: they aren't what timing has now.
    f.couple("v", "u1/Z", "u2/A", f.neighbour, 4);
    EXPECT_TRUE(is(f.write_all({"-glitches", own}), "STA-SPC-018", "run sta_run and take its glitches"));
}

TEST(SpiceGlitches, ManifestsThatAreWrong)
{
    Coupled f;
    ASSERT_TRUE(f.write_all({"-glitches", f.glitch_tokens(f.glitches())}));
    const std::string good = file_text(f.dir / "decks" / "manifest.tcl");
    const auto decks = parse_manifest(good);
    ASSERT_TRUE(decks) << decks.error().text;
    ASSERT_TRUE(decks->front().glitch);
    EXPECT_EQ(decks->front().glitch->net, "v");
    EXPECT_EQ(decks->front().glitch->receiver, "u2/A");
    const auto with = [&](const std::string &from, const std::string &to)
    {
        std::string text = good;
        EXPECT_TRUE(text.contains(from)) << from;
        text.replace(text.find(from), from.size(), to);
        const auto parsed = parse_manifest(text);
        return parsed ? std::string("fine") : parsed.error().text;
    };
    EXPECT_TRUE(with("-glitch LOW_UP", "-glitch UP").contains("no type of glitch is UP") || with("-glitch HIGH_DOWN", "-glitch UP").contains("no type of glitch is UP"));
    EXPECT_TRUE(with("-type glitch", "-type stage").contains("a glitch's deck, and no other"));
    EXPECT_TRUE(with("{v_1 height ", "{v_1 slew ").contains("a glitch's deck, and no other"));
    EXPECT_TRUE(with("{v_1 height ", "{v_1 depth ").contains("no kind of value is depth"));
    EXPECT_TRUE(with("-net v ", "").contains("no -net"));
}

namespace
{
    std::map<std::string, std::string> golden_crosstalk_decks()
    {
        Coupled f;
        std::map<std::string, std::string> out;
        const auto add = [&](const char *file, const sta::Result<Deck> &deck)
        {
            EXPECT_TRUE(deck) << file << ": " << why(deck);
            out[file] = deck ? portable(deck->text) : "";
        };
        add("crosstalk_setup.sp", f.crosstalk_deck());
        add("crosstalk_hold.sp", f.crosstalk_deck("p1_x2", false));
        add("glitch_low_up.sp", f.glitch_deck(le::StaGlitchType::LOW_UP));
        add("glitch_high_down.sp", f.glitch_deck(le::StaGlitchType::HIGH_DOWN));
        return out;
    }
}

TEST(SpiceCrosstalk, Golden)
{
    for (const auto &[file, text] : golden_crosstalk_decks())
        EXPECT_EQ(text, file_text(data_dir / "spice/decks" / file)) << file;
}

TEST(SpiceCrosstalk, DISABLED_WriteGoldenCrosstalkDecks)
{
    for (const auto &[file, text] : golden_crosstalk_decks())
        std::ofstream(data_dir / "spice/decks" / file) << text;
}

// Our own transistors say nothing about the library's numbers, but neighbours against a net
// make it later, those with it earlier, and a glitch goes the way it is pushed.
TEST(SpiceCrosstalk, MeasuredInNgspice)
{
    if (!has_ngspice())
        GTEST_SKIP() << "no ngspice on PATH";
    Coupled f;
    const auto glitches = f.glitches();
    ASSERT_GE(glitches.size(), 4u);
    std::string paths;
    {
        const auto ids = f.store();
        paths = f.tokens(ids);
    }
    std::vector<le::StaGlitchId> own;
    {
        le::ext::ReadView view = f.session.read();
        view.root().for_each_sta_glitch_id([&](le::StaGlitchId id) { own.push_back(id); });
    }
    ASSERT_TRUE(f.write_all({"-paths", paths, "-type", "crosstalk", "-glitches", f.glitch_tokens(own)})) << f.last_message();
    const auto run = f.simulate_all();
    ASSERT_TRUE(run) << text_of(run);
    const auto text = f.show({"-count", "40"});
    std::cout << (text ? *text : text_of(text));
    std::set<double> heights;
    int later = 0, earlier = 0;
    for (const auto &x : f.results(*run))
    {
        ASSERT_EQ(x.message, "") << x.deck << " " << x.measure;
        if (x.quantity == le::StaCorrelationQuantity::CROSSTALK)
        {
            // These cells are faster than the library's, so that a neighbour can come
            // after the net has switched, and do nothing.
            const double towards = *x.sta_value > 0 ? *x.spice_value : -*x.spice_value;
            EXPECT_GT(towards, -0.1 * ps) << x.deck;
            EXPECT_LT(towards, 100 * ps) << x.deck;
            if (towards > 1 * ps)
                (*x.sta_value > 0 ? later : earlier)++;
        }
        else if (x.quantity == le::StaCorrelationQuantity::GLITCH_HEIGHT)
        {
            EXPECT_GT(*x.spice_voltage, 0.005) << x.deck;
            EXPECT_LT(*x.spice_voltage, 0.9) << x.deck;
            heights.insert(*x.spice_voltage);
        }
        else
            EXPECT_GT(*x.spice_value, 0) << x.deck;
    }
    EXPECT_GE(heights.size(), 4u);
    EXPECT_GE(later, 2);
    EXPECT_GE(earlier, 2);
}
