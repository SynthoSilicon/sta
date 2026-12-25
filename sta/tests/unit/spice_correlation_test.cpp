// SPICE correlation (STA-084, plan §5.16.7): stored paths to decks and back, the files
// between, a pretend simulator that is off by a known part, and the report.

#include "spice_fixture.hpp"

#include "report/spice_correlation.hpp"
#include "results/live_path.hpp"
#include "results/snapshot.hpp"
#include "results/spice_correlation.hpp"
#include "spice/correlation.hpp"

namespace
{
    using Args = std::vector<std::string>;

    struct Correlated : Spiced
    {
        std::filesystem::path dir = std::filesystem::temp_directory_path() / std::format("sta_correlation_{}_{}", getpid(), ::testing::UnitTest::GetInstance()->current_test_info()->name());

        explicit Correlated(const std::string &design = "spiced", const std::string &text = gated) : Spiced(design, text) { std::filesystem::create_directories(dir); }
        ~Correlated() { std::filesystem::remove_all(dir); }

        std::vector<le::StaPathId> store(const Args &args = {"-count", "100", "-per_endpoint", "100"})
        {
            const auto made = sta::results::run(ctx, *engine, args);
            EXPECT_TRUE(made) << (made ? "" : made.error().text);
            return session.read().root().get_sta_snapshot_paths(*made);
        }
        std::string tokens(const std::vector<le::StaPathId> &ids)
        {
            le::ext::ReadView view = session.read();
            Args out;
            for (const le::StaPathId id : ids)
                out.push_back(view.format_token(id));
            return sta::util::join_tcl_list(out);
        }
        sta::Result<void> write(const std::vector<le::StaPathId> &ids, const Args &more = {})
        {
            Args args{"-setup", "sta_spice_setup:ours", "-paths", tokens(ids), "-dir", (dir / "decks").string()};
            args.insert(args.end(), more.begin(), more.end());
            return sta::results::write_spice_decks(ctx, *engine, args);
        }
        sta::Result<le::StaCorrelationRunId> simulate_all() { return sta::results::run_spice_correlation(ctx, *engine, Args{"-dir", (dir / "decks").string(), "-jobs", "4"}); }
        sta::Result<le::StaCorrelationRunId> read_again() { return sta::results::read_spice_correlation(ctx, *engine, Args{"-dir", (dir / "decks").string()}); }
        sta::Result<std::string> show(const Args &more = {})
        {
            Args args{"-dir", (dir / "decks").string()};
            args.insert(args.end(), more.begin(), more.end());
            return sta::report::show_spice_correlation(session.read(), args, "TODAY");
        }
        std::vector<le::StaCorrelationResultData> results(le::StaCorrelationRunId run)
        {
            le::ext::ReadView view = session.read();
            std::vector<le::StaCorrelationResultData> out;
            for (const auto id : view.root().get_sta_correlation_run_results(run))
                out.push_back(*view.root().get_sta_correlation_result(id));
            return out;
        }

        // The simulator of tests/data/spice/pretend_simulator.sh, with its settings.
        void pretend(const Args &settings = {})
        {
            Args words{"env"};
            words.insert(words.end(), settings.begin(), settings.end());
            words.insert(words.end(), {spice_dir + "/pretend_simulator.sh", "%deck", "%log"});
            command(words);
        }
        void command(const Args &words)
        {
            le::ext::WriteView view = session.write("command");
            const auto done = view.update_sta_spice_setup(setup, {.command = sta::util::join_tcl_list(words)});
            ASSERT_TRUE(done) << (done ? "" : done.error());
        }
        std::string last_message()
        {
            std::string out;
            for (const std::string &line : engine->messages().take_output())
                out += line + "\n";
            return out;
        }
        std::size_t runs()
        {
            std::size_t n = 0;
            session.read().root().for_each_sta_correlation_run_id([&](le::StaCorrelationRunId) { ++n; });
            return n;
        }
    };

    std::string text_of(const auto &result) { return result ? "" : result.error().id + " " + result.error().text; }
    bool is(const auto &result, std::string_view id, std::string_view part) { return !result && result.error().id == id && result.error().text.contains(part); }

    const Quantity q1{.kind = Quantity::Kind::delay, .name = "d_1", .from = "a b/{c", .to = "u1/Z", .from_rise = true, .to_rise = false, .value = 1.25e-10};
    const Quantity q2{.kind = Quantity::Kind::slew, .name = "s_1", .from = "u1/Z", .to = "u1/Z", .from_rise = false, .to_rise = false, .value = 3e-11};
    const Quantity margin{.kind = Quantity::Kind::margin, .name = "margin", .from = "r/CK", .to = "r/D", .from_rise = true, .to_rise = false, .value = -2e-11};

    SpiceResult result(Quantity q, std::optional<double> value, const std::string &deck = "p1_s1.sp", const std::string &message = {})
    {
        return {.deck = deck, .quantity = std::move(q), .value = value, .slack = {}, .message = message};
    }
    Quantity of(Quantity::Kind kind, const std::string &name, double value)
    {
        Quantity q = q1;
        q.kind = kind;
        q.name = name;
        q.value = value;
        return q;
    }
}

namespace
{
    // Every stored path put back on the graph gives the decks of the path it was stored from.
    // Gives the kinds of checks there were.
    std::set<int> same_decks(Correlated &f)
    {
        std::set<int> kinds;
        [&] {
            const std::vector<TimingPath> found = f.paths();
            const std::vector<le::StaPathId> ids = f.store({"-count", "100", "-per_endpoint", "100"});
            ASSERT_GE(ids.size(), 10u);
            std::vector<TimingPath> live, same;
            {
                le::ext::ReadView view = f.session.read();
                const auto delays = f.engine->delay_calc(view, f.scenario);
                const auto mode = f.engine->mode_graph(view, f.mode);
                ASSERT_TRUE(delays && mode);
                for (const le::StaPathId id : ids)
                {
                    auto path = sta::results::live_path(view.root(), id, **delays, *mode->arcs);
                    ASSERT_TRUE(path) << text_of(path);
                    const auto matches = [&](const TimingPath &p)
                    {
                        return p.check.mm == path->check.mm && p.check.kind == path->check.kind && p.check.check == path->check.check && std::abs(p.slack() - path->slack()) < 1e-18 &&
                               std::ranges::equal(p.points, path->points, [](const PathPoint &a, const PathPoint &b) { return a.vertex == b.vertex && a.rf == b.rf && a.edge == b.edge; });
                    };
                    const auto at = std::ranges::find_if(found, matches);
                    ASSERT_NE(at, found.end()) << view.format_token(id);
                    EXPECT_EQ(at->check.endpoint, path->check.endpoint);
                    EXPECT_EQ(at->check.clock_vertex, path->check.clock_vertex);
                    EXPECT_EQ(at->check.clock_rf, path->check.clock_rf);
                    kinds.insert(static_cast<int>(path->check.kind));
                    same.push_back(*at);
                    live.push_back(std::move(*path));
                }
            }
            for (const bool clocks : {false, true})
            {
                const DeckTypes types{.stage = true, .path = true, .clock = true, .constraint = true};
                const auto wanted = f.decks(same, types, {.clock_tree = clocks}), made = f.decks(live, types, {.clock_tree = clocks});
                ASSERT_TRUE(wanted && made) << text_of(wanted) << text_of(made);
                ASSERT_EQ(wanted->size(), made->size());
                for (std::size_t i = 0; i < made->size(); ++i)
                {
                    ASSERT_EQ((*made)[i].decks.size(), (*wanted)[i].decks.size());
                    for (std::size_t d = 0; d < (*made)[i].decks.size(); ++d)
                    {
                        const NamedDeck &a = (*made)[i].decks[d], &b = (*wanted)[i].decks[d];
                        EXPECT_EQ(why(a.deck), why(b.deck)) << a.name;
                        if (a.deck && b.deck)
                        {
                            EXPECT_EQ(a.deck->text, b.deck->text) << a.name;
                            EXPECT_EQ(a.deck->quantities, b.deck->quantities) << a.name;
                        }
                    }
                }
                EXPECT_EQ(manifest(*made), manifest(*wanted));
            }
        }();
        return kinds;
    }
}

TEST(SpiceCorrelation, StoredPathsGiveTheSameDecks)
{
    Correlated f;
    f.constrain();
    EXPECT_GE(same_decks(f).size(), 5u) << "setup, hold, recovery, removal and an output";
}

// Latches that borrow, up to a limit of their own, and a clock made from another.
TEST(SpiceCorrelation, StoredPathsOfLatchesAndGeneratedClocks)
{
    Correlated f("latched", R"(
module latched (clk, d, q);
  input clk, d;
  output q;
  wire a, c, k, n, x, y;
  DFF_X1 r (.D(d), .CK(clk), .Q(a));
  INV_X1 ck (.A(clk), .Z(n));
  LATCH_X1 l (.D(a), .G(n), .Q(c));
  INV_X1 u1 (.A(c), .Z(x));
  DFF_X1 s (.D(x), .CK(clk), .Q(q));
  BUF_X1 div (.A(clk), .Z(k));
  DFF_X1 g (.D(x), .CK(k), .Q(y));
endmodule
)");
    f.sdc({"create_clock -name clk -period 0.3 [get_ports clk]", "create_generated_clock -name slow -source [get_ports clk] -divide_by 2 [get_pins div/Z]", "set_input_transition 0.05 [all_inputs]",
           "set_propagated_clock [all_clocks]", "set_input_delay 0.1 -clock clk [get_ports d]", "set_output_delay 0.1 -clock clk [get_ports q]"});
    f.wire("a", {"r/Q", "l/D"}, 20000, 10 * ff);
    std::size_t borrows = 0;
    for (const TimingPath &p : f.paths())
        borrows += p.start == sta::search::Fanin::Kind::borrow;
    EXPECT_GT(borrows, 0u);
    same_decks(f);
    f.sdc({"set_max_time_borrow 0.01 [get_cells l]"});
    std::size_t limited = 0;
    for (const TimingPath &p : f.paths())
        limited += p.check.limited != 0;
    EXPECT_GT(limited, 0u);
    same_decks(f);
}

TEST(SpiceCorrelation, ManifestReadsBack)
{
    Correlated f;
    f.constrain();
    const auto decks = f.decks(f.paths(), {.clock = true, .constraint = true});
    ASSERT_TRUE(decks);
    const auto listed = parse_manifest(manifest(*decks));
    ASSERT_TRUE(listed) << text_of(listed);
    std::size_t at = 0, searches = 0, errors = 0;
    for (const PathDecks &p : *decks)
        for (const NamedDeck &d : p.decks)
        {
            ASSERT_LT(at, listed->size());
            const ListedDeck &l = (*listed)[at++];
            EXPECT_EQ(l.file, d.name + ".sp");
            EXPECT_EQ(l.setup, "ours");
            EXPECT_EQ(l.simulator, "NGSPICE");
            EXPECT_EQ(l.scenario, "default");
            EXPECT_EQ(l.late, p.setup);
            EXPECT_EQ(l.startpoint, p.startpoint);
            EXPECT_EQ(l.endpoint, p.endpoint);
            EXPECT_EQ(l.start_rise, p.start_rise);
            EXPECT_EQ(l.end_rise, p.end_rise);
            EXPECT_NEAR(l.slack, p.slack, 1e-17);
            if (!d.deck)
            {
                EXPECT_TRUE(l.error.contains(d.deck.error().text)) << l.error;
                ++errors;
                continue;
            }
            EXPECT_EQ(l.type, to_string(d.deck->type));
            ASSERT_EQ(l.quantities.size(), d.deck->quantities.size());
            for (std::size_t i = 0; i < l.quantities.size(); ++i)
            {
                Quantity wanted = d.deck->quantities[i];
                EXPECT_NEAR(l.quantities[i].value, wanted.value, 1e-17);
                wanted.value = l.quantities[i].value;
                EXPECT_EQ(l.quantities[i], wanted);
            }
            ASSERT_EQ(l.search.has_value(), d.deck->constraint.has_value());
            if (!l.search)
                continue;
            ++searches;
            const ConstraintDeck &a = *l.search, &b = *d.deck->constraint;
            for (const auto field : {&ConstraintDeck::ample, &ConstraintDeck::none, &ConstraintDeck::value, &ConstraintDeck::resolution, &ConstraintDeck::pushout,
                                     &ConstraintDeck::glitch_threshold, &ConstraintDeck::low, &ConstraintDeck::high, &ConstraintDeck::slack_at_none})
                EXPECT_NEAR(a.*field, b.*field, 1e-8 * std::abs(b.*field));
            EXPECT_EQ(std::isfinite(a.most_slack), std::isfinite(b.most_slack));
            EXPECT_EQ(a.switches, b.switches);
            EXPECT_EQ(a.ends_high, b.ends_high);
        }
    EXPECT_EQ(at, listed->size());
    EXPECT_GE(searches, 3u);
    std::cout << at << " decks, " << searches << " searches, " << errors << " not made\n";
}

TEST(SpiceCorrelation, ManifestMistakes)
{
    const std::string start = "sta_spice_deck -deck a.sp ", ends = "-setup s -simulator NGSPICE -scenario x -check setup -startpoint a -start_edge rise -endpoint b -end_edge fall -slack 1e-9 ",
                      type = "-type stage ", measures = "-measures {{d_0 delay a rise b fall 1e-10}}";
    ASSERT_TRUE(parse_manifest(start + ends + type + measures));
    ASSERT_TRUE(parse_manifest("# nothing\n\n")) << "a design without paths";
    EXPECT_TRUE(parse_manifest(start + ends + "-error {[X-1] no}"));
    const std::pair<std::string, const char *> cases[] = {
        {"exec touch /tmp/x", "line 1: expected sta_spice_deck, not exec"},
        {"\n" + start + "-setup", "line 2: an option has no value"},
        {start + "-setup {s", "the command doesn't end"},
        {start + "-setup s -setup s", "-setup twice"},
        {start + ends + type + measures + " -more 1", "deck a.sp: unknown option -more"},
        {start + ends + type, "no -measures"},
        {start + ends + measures, "no -type"},
        {"sta_spice_deck " + ends + type + measures, "deck 1: no -deck"},
        {"sta_spice_deck -deck ../a.sp " + ends + type + measures, "isn't the name of a file"},
        {"sta_spice_deck -deck /etc/a.sp " + ends + type + measures, "isn't the name of a file"},
        {"sta_spice_deck -deck .. " + ends + type + measures, "isn't the name of a file"},
        {start + ends + type + measures + "\n" + start + ends + type + measures, "there twice"},
        {start + ends + type + "-measures {{d_0 delay a rise b fall}}", "isn't a list of 7"},
        {start + ends + type + "-measures {{d_0 delay a rise b fall 1x}}", "1x isn't a number"},
        {start + ends + type + "-measures {{d_0 delay a rise b fall nan}}", "nan isn't a number"},
        {start + ends + type + "-measures {{d_0 power a rise b fall 1}}", "no kind of value is power"},
        {start + ends + type + "-measures {{d_0 delay a up b fall 1}}", "up is neither rise nor fall"},
        {start + ends + "-type constraint " + measures, "has one measure and a -search"},
        {start + ends + "-type constraint " + measures + " -search {ample 1}", "-search: no none"},
        {start + ends + type + measures + " -search {ample 1 none 0 value 0 resolution 1 pushout 0 glitch_threshold 0 low 0 high 1 slack_at_none 0 switches 1 ends_high 1}",
         "has one measure and a -search"},
    };
    for (const auto &[text, expected] : cases)
        EXPECT_TRUE(is(parse_manifest(text), "STA-SPC-017", expected)) << text << "\n" << text_of(parse_manifest(text));
}

TEST(SpiceCorrelation, ResultsReadBack)
{
    std::vector<SpiceResult> all{result(q1, 1.5e-10), result(q2, std::nullopt, "p1_s2.sp", "[STA-SPC-007] it says \"{no\"\nand more"), result(margin, -3e-11, "p1_constraint.sp")};
    all.back().slack = 4e-10;
    const std::string text = spice_results(all);
    const auto read = parse_spice_results(text);
    ASSERT_TRUE(read) << text_of(read) << text;
    EXPECT_EQ(*read, all) << text;
    EXPECT_TRUE(is(parse_spice_results("sta_spice_result -deck a.sp"), "STA-SPC-017", "result 1: no -measure"));
    EXPECT_TRUE(is(parse_spice_results(text + "puts x\n"), "STA-SPC-017", "expected sta_spice_result, not puts"));
    EXPECT_NEAR(*all[0].error(), -2.5e-11, 1e-20);
    EXPECT_NEAR(*all[0].relative_error(), -1.0 / 6, 1e-12);
    EXPECT_FALSE(all[1].error() || all[1].relative_error());
    EXPECT_NEAR(*all[2].error(), 1e-11, 1e-20);
    EXPECT_FALSE(all[2].relative_error()) << "a margin has no fraction";
}

// Canned results: the statistics, what is outside, and the failures.
TEST(SpiceCorrelation, Statistics)
{
    using enum Quantity::Kind;
    const std::vector<SpiceResult> results{
        result(of(delay, "d_1", 110e-12), 100e-12),                                    // 10 %, 10 ps: outside
        result(of(delay, "d_2", 11e-12), 10e-12),                                      // 10 %, 1 ps: within the time
        result(of(delay, "d_3", 1010e-12), 1000e-12),                                  // 1 %, 10 ps: within the fraction
        result(of(delay, "d_4", 80e-12), 100e-12, "p1_s2.sp"),                         // -20 %: the largest
        result(of(delay, "d_5", 80e-12), std::nullopt, "p1_s2.sp", "no such edge"),
        result(of(slew, "s_1", 50e-12), 50e-12),
        result(of(Quantity::Kind::margin, "margin", 30e-12), 24e-12, "p1_constraint.sp"), // 6 ps: outside
        result(of(Quantity::Kind::margin, "margin", 30e-12), 26e-12, "p2_constraint.sp"),
    };
    const sta::report::CorrelationLimits limits;
    const auto delays = sta::report::summarize(results, delay, limits);
    EXPECT_EQ(delays.measured, 4u);
    EXPECT_EQ(delays.failed, 1u);
    EXPECT_EQ(delays.outside, 2u);
    EXPECT_NEAR(delays.mean, 0.25e-12, 1e-18);
    EXPECT_NEAR(delays.spread, std::sqrt((100 + 1 + 100 + 400) / 4.0 - 0.0625) * 1e-12, 1e-18);
    EXPECT_NEAR(delays.largest, -20e-12, 1e-18);
    EXPECT_EQ(delays.fractions, 4u);
    EXPECT_NEAR(delays.mean_fraction, 0.0025, 1e-9);
    EXPECT_NEAR(delays.largest_fraction, -0.2, 1e-9);
    const auto margins = sta::report::summarize(results, Quantity::Kind::margin, limits);
    EXPECT_EQ(margins.measured, 2u);
    EXPECT_EQ(margins.outside, 1u);
    EXPECT_EQ(margins.fractions, 0u);
    EXPECT_EQ(sta::report::summarize(results, arrival, limits).measured, 0u);
    EXPECT_EQ(sta::report::summarize(results, delay, {.relative = 0, .time = 0}).outside, 4u);
    EXPECT_EQ(sta::report::summarize(results, delay, {.relative = 1, .time = 0}).outside, 0u);

    std::vector<ListedDeck> decks(1);
    decks[0].file = "p3_constraint.sp";
    decks[0].error = "[STA-SPC-010] no way";
    const std::string text = sta::report::spice_correlation(decks, results, {.count = 3});
    std::cout << text;
    EXPECT_TRUE(text.contains("more than 5.0 % of SPICE's value and more than 0.005000 ns"));
    const std::size_t first = text.find("Largest differences");
    ASSERT_NE(first, std::string::npos);
    EXPECT_LT(text.find("d_4", first), text.find("d_1", first)) << "the furthest off first";
    EXPECT_FALSE(text.contains("d_2 ")) << "-count";
    EXPECT_TRUE(text.contains("p3_constraint.sp")) << "a deck that wasn't made";
    EXPECT_TRUE(text.contains("no such edge"));
    EXPECT_TRUE(sta::report::spice_correlation(decks, results, {.count = 1}).contains("1 more; -count shows more of them"));

    EXPECT_EQ(sta::report::spice_correlation_csv(std::vector{result(q1, 1.5625e-10), result(q2, std::nullopt, "p1_s2.sp", "say \"no\", twice")}),
              "deck,measure,quantity,from,from_edge,to,to_edge,sta,spice,error,relative_error,slack,message\n"
              "p1_s1.sp,d_1,delay,a b/{c,rise,u1/Z,fall,1.25e-10,1.5625e-10,-3.125e-11,-0.2,,\n"
              "p1_s2.sp,s_1,slew,u1/Z,fall,u1/Z,fall,3e-11,,,,,\"say \"\"no\"\", twice\"\n");
}

// Stored paths to decks, a simulator, objects and the report.
TEST(SpiceCorrelation, WriteRunAndReport)
{
    Correlated f;
    f.constrain();
    f.pretend();
    const auto ids = f.store();
    ASSERT_TRUE(f.write(ids)) << f.last_message();
    EXPECT_TRUE(f.last_message().contains("STA-SPC-019"));
    const auto run = f.simulate_all();
    ASSERT_TRUE(run) << text_of(run);
    const auto results = f.results(*run);
    ASSERT_GT(results.size(), 50u);
    {
        le::ext::ReadView view = f.session.read();
        const le::StaCorrelationRunData &r = *view.root().get_sta_correlation_run(*run);
        EXPECT_EQ(r.name, "decks_1");
        EXPECT_EQ(r.directory, (f.dir / "decks").string());
        EXPECT_EQ(r.setup, "ours");
        EXPECT_GT(r.decks, 10);
        const std::set<le::StaPathId> given(ids.begin(), ids.end());
        std::size_t margins = 0;
        for (const le::StaCorrelationResultData &x : results)
        {
            ASSERT_TRUE(x.spice_value) << x.deck << " " << x.measure << ": " << x.message;
            EXPECT_TRUE(given.contains(x.path)) << x.deck;
            const int number = std::atoi(x.deck.c_str() + 1);
            EXPECT_EQ(view.root().get_sta_path(x.path)->end, view.root().get_sta_path(ids[number - 1])->end) << x.deck;
            EXPECT_EQ(x.scenario_name, "default");
            if (x.quantity == le::StaCorrelationQuantity::MARGIN)
            {
                ++margins;
                EXPECT_NEAR(*x.spice_value, 1.25 * x.sta_value, 1.1 * ps) << x.deck;
                EXPECT_FALSE(x.relative_error);
                ASSERT_TRUE(x.slack);
                // The path's own slack, less what the check got longer by.
                EXPECT_NEAR(*x.slack, view.root().get_sta_path(x.path)->slack - (*x.spice_value - x.sta_value), 0.01 * ps) << x.deck;
                continue;
            }
            EXPECT_NEAR(*x.spice_value, 1.25 * x.sta_value, 1e-5 * std::abs(x.sta_value)) << x.deck << " " << x.measure;
            EXPECT_NEAR(*x.error, x.sta_value - *x.spice_value, 1e-20);
            if (x.sta_value != 0)
                EXPECT_NEAR(*x.relative_error, -0.2, 1e-5);
        }
        EXPECT_GE(margins, 3u);
    }
    const auto text = f.show({"-count", "2", "-csv", (f.dir / "all.csv").string()});
    ASSERT_TRUE(text) << text_of(text);
    std::cout << *text;
    EXPECT_TRUE(text->contains("-20.0"));
    EXPECT_EQ(std::ranges::count(file_text(f.dir / "all.csv"), '\n'), static_cast<std::ptrdiff_t>(results.size()) + 1);
    EXPECT_TRUE(is(f.show({"-tolerance", "-1"}), "STA-RPT-001", "can't be negative"));
    EXPECT_TRUE(is(f.show({"-csv", (f.dir / "none" / "x").string()}), "STA-SPC-014", "can't write"));

    // The files alone make the same objects, in place of those there.
    const auto again = f.read_again();
    ASSERT_TRUE(again) << text_of(again);
    EXPECT_EQ(f.runs(), 1u);
    EXPECT_FALSE(f.session.read().root().get_sta_correlation_run(*run));
    const auto second = f.results(*again);
    ASSERT_EQ(second.size(), results.size());
    for (std::size_t i = 0; i < second.size(); ++i)
    {
        EXPECT_EQ(second[i].deck, results[i].deck);
        EXPECT_EQ(second[i].measure, results[i].measure);
        EXPECT_EQ(second[i].path, results[i].path);
        EXPECT_NEAR(*second[i].spice_value, *results[i].spice_value, 1e-17);
        EXPECT_NEAR(*second[i].error, *results[i].error, 1e-17);
        EXPECT_EQ(second[i].slack.has_value(), results[i].slack.has_value());
    }

    // Another snapshot of the same timing: its paths are the newest.
    const auto newer = f.store();
    const auto third = f.read_again();
    ASSERT_TRUE(third);
    const std::set<le::StaPathId> given(newer.begin(), newer.end());
    for (const auto &x : f.results(*third))
        EXPECT_TRUE(given.contains(x.path)) << x.deck;
}

// The files read without the paths: no links, the same values.
TEST(SpiceCorrelation, ReadsWithoutThePaths)
{
    Correlated f;
    f.constrain();
    f.pretend();
    ASSERT_TRUE(f.write(f.store({"-count", "1"}), {"-type", "stage"}));
    ASSERT_TRUE(f.simulate_all());
    std::vector<le::StaSnapshotId> all;
    f.session.read().root().for_each_sta_snapshot_id([&](le::StaSnapshotId id) { all.push_back(id); });
    for (const auto id : all)
        ASSERT_TRUE(f.session.write("delete").delete_sta_snapshot(id));
    const auto run = f.read_again();
    ASSERT_TRUE(run) << text_of(run);
    ASSERT_FALSE(f.results(*run).empty());
    for (const auto &x : f.results(*run))
    {
        EXPECT_FALSE(f.session.read().root().get_sta_path(x.path));
        EXPECT_TRUE(x.spice_value);
    }
}

// A deck or a value that fails says why, and the others go on.
TEST(SpiceCorrelation, FailuresDoNotStopTheRun)
{
    Correlated f;
    f.constrain();
    f.pretend({"FAIL=p1_s1.sp", "SKIP=^s_1$"});
    ASSERT_TRUE(f.write(f.store({"-count", "2"}), {"-type", "all"}));
    std::filesystem::remove(f.dir / "decks" / "p1_constraint.sp");
    (void)f.last_message();
    const auto run = f.simulate_all();
    ASSERT_TRUE(run) << text_of(run);
    const std::string said = f.last_message();
    EXPECT_TRUE(said.contains("STA-SPC-021") && said.contains("failed, the first")) << said;
    std::size_t measured = 0, skipped = 0, failed = 0, unread = 0;
    for (const auto &x : f.results(*run))
    {
        measured += x.spice_value.has_value();
        EXPECT_EQ(x.spice_value.has_value(), x.message.empty()) << x.deck << " " << x.measure;
        EXPECT_EQ(x.error.has_value(), x.spice_value.has_value());
        if (x.deck == "p1_s1.sp")
        {
            ++failed;
            EXPECT_TRUE(x.message.contains("STA-SPC-016")) << x.message;
        }
        else if (x.deck == "p1_constraint.sp")
        {
            ++unread;
            EXPECT_TRUE(x.message.contains("STA-SPC-017")) << x.message;
        }
        else if (x.measure == "s_1")
        {
            ++skipped;
            EXPECT_FALSE(x.message.empty());
        }
        else
            EXPECT_TRUE(x.spice_value) << x.deck << " " << x.measure << ": " << x.message;
    }
    EXPECT_GT(measured, 5u);
    EXPECT_GT(failed, 1u);
    EXPECT_EQ(unread, 1u);
    EXPECT_GT(skipped, 1u);
    const auto text = f.show();
    ASSERT_TRUE(text) << text_of(text);
    std::cout << *text;

    // Results that an earlier run left aren't taken for this one's.
    f.command({"false", "%deck", "%log"});
    const auto none = f.simulate_all();
    ASSERT_TRUE(none) << text_of(none);
    for (const auto &x : f.results(*none))
        EXPECT_FALSE(x.spice_value) << x.deck << " " << x.measure;
}

// Each thing the decks depend on: they are only made of paths as timing is now.
TEST(SpiceCorrelation, Refusals)
{
    Correlated f;
    f.constrain();
    f.pretend();
    const auto ids = f.store({"-count", "1"});
    const std::string dir = (f.dir / "decks").string();
    const auto write = [&](const Args &args) { return sta::results::write_spice_decks(f.ctx, *f.engine, args); };
    EXPECT_TRUE(is(write({"-setup", "other", "-paths", f.tokens(ids), "-dir", dir}), "STA-SPC-018", "no SPICE setup is named other"));
    EXPECT_TRUE(is(write({"-setup", "ours", "-paths", "", "-dir", dir}), "STA-SPC-018", "-paths is empty"));
    EXPECT_TRUE(is(write({"-setup", "ours", "-paths", "sta_path:none", "-dir", dir}), "STA-SPC-018", "isn't a path of a snapshot"));
    EXPECT_TRUE(is(write({"-setup", "ours", "-paths", "sta_scenario:default", "-dir", dir}), "STA-SPC-018", "isn't a path of a snapshot"));
    EXPECT_TRUE(is(f.write(ids, {"-side_loads", "none"}), "STA-RPT-001", "expected cells or capacitances"));
    EXPECT_FALSE(f.write(ids, {"-type", "wave"}));
    EXPECT_FALSE(write({"-setup", "ours", "-dir", dir}));
    EXPECT_FALSE(std::filesystem::exists(dir)) << "nothing was written";
    EXPECT_TRUE(is(f.simulate_all(), "STA-SPC-017", "sta_write_spice_decks makes it"));
    ASSERT_TRUE(f.write(ids));
    EXPECT_TRUE(is(f.read_again(), "STA-SPC-017", "sta_run_spice_correlation makes it"));
    EXPECT_TRUE(is(f.show(), "STA-SPC-017", "sta_run_spice_correlation makes it"));
    ASSERT_TRUE(f.simulate_all());

    // Decks that were written anew have no results yet, and others' aren't theirs.
    const std::string old = file_text(f.dir / "decks" / "results.tcl");
    ASSERT_TRUE(f.write(ids, {"-type", "path"}));
    EXPECT_FALSE(f.read_again());
    std::ofstream(f.dir / "decks" / "results.tcl") << old;
    EXPECT_TRUE(is(f.read_again(), "STA-SPC-017", "which manifest.tcl doesn't"));
    EXPECT_EQ(f.runs(), 1u) << "a refusal leaves the objects";

    // Timing changed.
    f.sdc({"set_input_transition 0.06 [all_inputs]"});
    EXPECT_TRUE(is(f.write(ids), "STA-SPC-018", "changed since"));
    // The setup changed, or is gone.
    ASSERT_TRUE(f.write(f.store({"-count", "1"})));
    ASSERT_TRUE(f.session.write("simulator").update_sta_spice_setup(f.setup, {.simulator = le::StaSpiceSimulator::XYCE}));
    EXPECT_TRUE(is(f.simulate_all(), "STA-SPC-018", "which is for XYCE now"));
    ASSERT_TRUE(f.session.write("delete").delete_sta_spice_setup(f.setup));
    EXPECT_TRUE(is(f.simulate_all(), "STA-SPC-018", "no SPICE setup is named ours"));
}

// The whole way in ngspice, where it is installed.
TEST(SpiceCorrelation, Ngspice)
{
    if (!has_ngspice())
        GTEST_SKIP() << "ngspice isn't installed";
    Correlated f;
    f.constrain();
    ASSERT_TRUE(f.write(f.store({"-count", "2"}), {"-type", "all"}));
    const auto run = f.simulate_all();
    ASSERT_TRUE(run) << text_of(run);
    for (const auto &x : f.results(*run))
        EXPECT_TRUE(x.spice_value) << x.deck << " " << x.measure << ": " << x.message;
    const auto text = f.show();
    ASSERT_TRUE(text) << text_of(text);
    std::cout << *text;
}
