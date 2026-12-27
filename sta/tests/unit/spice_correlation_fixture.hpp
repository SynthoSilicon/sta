#pragma once
// The spiced design, a directory for its decks and the commands around them, simulated by
// tests/data/spice/pretend_simulator.sh.

#include "spice_fixture.hpp"

#include "report/spice_correlation.hpp"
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

    [[maybe_unused]] std::string text_of(const auto &result) { return result ? "" : result.error().id + " " + result.error().text; }
    [[maybe_unused]] bool is(const auto &result, std::string_view id, std::string_view part) { return !result && result.error().id == id && result.error().text.contains(part); }
}
