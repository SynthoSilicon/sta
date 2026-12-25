// The simulator runner, with shell scripts as simulators, and ngspice itself
// when it is installed (STA-080, plan §5.16.1).

#include "spice/results.hpp"
#include "spice/runner.hpp"
#include "spice/setup.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

using sta::spice::Job;
using sta::spice::Outcome;
using sta::spice::run_jobs;
using Status = sta::spice::Outcome::Status;

namespace
{
    struct Runner : ::testing::Test
    {
        std::filesystem::path directory = std::filesystem::temp_directory_path() /
                                          std::format("sta_spice_runner_{}_{}", getpid(), ::testing::UnitTest::GetInstance()->current_test_info()->name());
        Runner() { std::filesystem::create_directories(directory); }
        ~Runner() override { std::filesystem::remove_all(directory); }

        std::string path(const std::string &name) const { return (directory / name).string(); }

        // A simulator made of shell commands.
        std::string script(const std::string &name, const std::string &body) const
        {
            std::ofstream(directory / name) << "#!/bin/sh\n" << body << "\n";
            std::filesystem::permissions(directory / name, std::filesystem::perms::owner_all);
            return path(name);
        }

        std::string read(const std::string &name) const
        {
            std::ifstream in(directory / name);
            return {std::istreambuf_iterator<char>(in), {}};
        }

        Job job(std::vector<std::string> command, double time_limit = 60) const
        {
            return {.command = std::move(command), .directory = directory.string(), .output = "", .time_limit = time_limit};
        }

        Outcome run(const Job &job) const { return run_jobs(std::span(&job, 1), 1).at(0); }
    };

    bool alive(pid_t pid) { return ::kill(pid, 0) == 0; }

    // A process that isn't our child goes away a moment after it is killed.
    bool gone(pid_t pid)
    {
        for (int i = 0; i < 500 && alive(pid); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        return !alive(pid);
    }
}

using SpiceRunner = Runner;

TEST_F(SpiceRunner, ExitCodes)
{
    const std::string simulator = script("sim", "exit $1");
    const std::vector<Job> jobs{job({simulator, "0"}), job({simulator, "3"}), job({simulator, "127"})};
    const auto out = run_jobs(jobs, 2);
    ASSERT_EQ(out.size(), 3u);
    EXPECT_EQ(out[0].status, Status::done);
    EXPECT_EQ(out[0].why, "");
    EXPECT_GT(out[0].seconds, 0);
    EXPECT_EQ(out[1].status, Status::failed);
    EXPECT_EQ(out[1].code, 3);
    EXPECT_EQ(out[1].why, "it ended with exit code 3");
    EXPECT_EQ(out[2].status, Status::failed) << "the simulator's own 127 isn't a missing program";
    EXPECT_EQ(out[2].code, 127);
}

TEST_F(SpiceRunner, ASignalThatEndsIt)
{
    const Outcome out = run(job({script("sim", "kill -SEGV $$")}));
    EXPECT_EQ(out.status, Status::killed);
    EXPECT_EQ(out.code, SIGSEGV);
}

TEST_F(SpiceRunner, WhatCantStart)
{
    EXPECT_EQ(run(job({"no_such_simulator_here", "x"})).why, "there is no program no_such_simulator_here");
    EXPECT_EQ(run(job({path("nothing")})).status, Status::not_started);
    EXPECT_EQ(run(job({directory.string()})).status, Status::not_started) << "a directory";
    EXPECT_EQ(run(job({""})).status, Status::not_started);
    EXPECT_EQ(run(job({})).status, Status::not_started);
    std::ofstream(path("plain")) << "text";
    EXPECT_EQ(run(job({path("plain")})).status, Status::not_started) << "not executable";

    Job nowhere = job({"sh", "-c", "true"});
    nowhere.directory = path("gone");
    EXPECT_EQ(run(nowhere).why, "there is no directory " + path("gone"));
    Job no_log = job({"sh", "-c", "true"});
    no_log.output = path("gone/log");
    EXPECT_EQ(run(no_log).status, Status::not_started);
    EXPECT_NE(run(no_log).why.find("gone/log"), std::string::npos) << run(no_log).why;

    // The others still run.
    const std::vector<Job> jobs{job({"no_such_simulator_here"}), job({"sh", "-c", "true"})};
    const auto out = run_jobs(jobs, 1);
    EXPECT_EQ(out[0].status, Status::not_started);
    EXPECT_EQ(out[1].status, Status::done);
    EXPECT_TRUE(run_jobs({}, 4).empty());
}

TEST_F(SpiceRunner, ArgumentsDirectoryAndOutput)
{
    const std::string simulator = script("sim", "for a; do echo \"[$a]\"; done; pwd -P; echo oops >&2; read x || echo no input");
    Job j = job({simulator, "a b", "$HOME", "*", "", "it's; exit 9", "-x"});
    j.output = path("log");
    ASSERT_EQ(run(j).status, Status::done);
    EXPECT_EQ(read("log"), std::format("[a b]\n[$HOME]\n[*]\n[]\n[it's; exit 9]\n[-x]\n{}\noops\nno input\n", std::filesystem::canonical(directory).string()));
}

// As a shell would: the user gives the command where they are.
TEST_F(SpiceRunner, ARelativeProgramIsFromHere)
{
    std::filesystem::create_directories(directory / "-odd dir");
    Job j = job({std::filesystem::relative(script("sim", "echo here > made")).string()});
    ASSERT_TRUE(std::filesystem::path(j.command[0]).is_relative());
    j.directory = path("-odd dir");
    EXPECT_EQ(run(j).status, Status::done);
    EXPECT_EQ(read("-odd dir/made"), "here\n");
}

TEST_F(SpiceRunner, TheTimeLimitStopsItAndWhatItStarted)
{
    // It ignores the request to stop, and so does its child.
    const std::string simulator = script("sim", "trap '' TERM\n(trap '' TERM; echo $$ > parent; sh -c 'echo $PPID' > child; while :; do sleep 0.1; done) &\nwhile :; do sleep 0.1; done");
    const auto start = std::chrono::steady_clock::now();
    const std::vector<Job> jobs{job({simulator}, 1), job({"sh", "-c", "sleep 1.5"})};
    const auto out = run_jobs(jobs, 2);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    EXPECT_EQ(out[0].status, Status::timed_out);
    EXPECT_EQ(out[0].why, "it was stopped after its time limit of 1 s");
    EXPECT_EQ(out[1].status, Status::done) << "the other job goes on";
    EXPECT_LT(seconds, 30);
    const pid_t child = std::stoi(read("child"));
    EXPECT_GT(child, 1);
    EXPECT_TRUE(gone(child));
}

TEST_F(SpiceRunner, OneThatStopsWhenAskedIsStillOutOfTime)
{
    // It ends well at once, but its results aren't whole; its child stays.
    const std::string simulator = script("sim", "trap 'exit 0' TERM\n(trap '' TERM; sh -c 'echo $PPID' > child; while :; do sleep 0.1; done) &\nwhile :; do sleep 0.1; done");
    const Outcome out = run(job({simulator}, 1));
    EXPECT_EQ(out.status, Status::timed_out);
    EXPECT_LT(out.seconds, 2.9) << "no wait for one that has ended";
    EXPECT_TRUE(gone(std::stoi(read("child"))));
}

TEST_F(SpiceRunner, AtMostSoManyTogether)
{
    // Each notes how many are running while it does.
    const std::string simulator = script("sim", "mkdir run.$1; ls -d run.* | wc -l >> counts; sleep 0.2; rmdir run.$1");
    std::vector<Job> jobs;
    for (int i = 0; i < 9; ++i)
        jobs.push_back(job({simulator, std::to_string(i)}));
    std::vector<std::size_t> ended;
    const auto out = run_jobs(jobs, 3, [&](std::size_t i, const Outcome &o) { ended.push_back(i); EXPECT_EQ(o.status, Status::done); });
    EXPECT_TRUE(std::ranges::all_of(out, [](const Outcome &o) { return o.status == Status::done; }));
    std::ranges::sort(ended);
    EXPECT_EQ(ended, (std::vector<std::size_t>{0, 1, 2, 3, 4, 5, 6, 7, 8})) << "each is told once";
    std::ifstream counts(path("counts"));
    int most = 0, lines = 0;
    for (int n; counts >> n; ++lines)
        most = std::max(most, n);
    EXPECT_EQ(lines, 9);
    EXPECT_EQ(most, 3);
}

// A session has children of its own (an extension's, Tcl's exec).
TEST_F(SpiceRunner, LeavesOtherChildrenAlone)
{
    const pid_t other = ::fork();
    if (other == 0)
        ::_exit(7);
    EXPECT_EQ(run(job({"sh", "-c", "sleep 0.1"})).status, Status::done);
    int status = 0;
    ASSERT_EQ(::waitpid(other, &status, 0), other);
    EXPECT_EQ(WEXITSTATUS(status), 7);
}

TEST_F(SpiceRunner, StartsWithTheUsualSignals)
{
    // Tcl and le_shell ignore some; a simulator that inherits that can't be stopped.
    const auto before = std::signal(SIGTERM, SIG_IGN);
    const auto start = std::chrono::steady_clock::now();
    const Outcome out = run(job({"sleep", "30"}, 0.2));
    std::signal(SIGTERM, before);
    EXPECT_EQ(out.status, Status::timed_out);
    EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), 1.9) << "SIGTERM was enough";
}

// A deck through a setup's default command, ngspice and the reader. CI has ngspice.
TEST_F(SpiceRunner, NgspiceFromDeckToMeasurements)
{
    std::ofstream(path("rc.sp")) << R"(* an RC, whose 50 % delay is RC ln 2
v1 a 0 pwl(0 0 1n 0 1.001n 1)
r1 a b 1k
c1 b 0 0.1p
.tran 0.1p 3n
.meas tran delay trig v(a) val=0.5 rise=1 targ v(b) val=0.5 rise=1
.meas tran never trig v(a) val=0.5 rise=1 targ v(b) val=1.5 rise=1
.end
)";
    const auto simulator = le::StaSpiceSimulator::NGSPICE;
    const auto command = sta::spice::command_for(sta::spice::default_command(simulator), path("rc.sp"), path("rc.log"), directory.string());
    const Outcome out = run(job(command));
    if (out.status == Status::not_started)
        GTEST_SKIP() << out.why;
    ASSERT_EQ(out.status, Status::done) << out.why;
    const auto results = sta::spice::read_results(simulator, sta::spice::results_file(simulator, path("rc.sp"), path("rc.log")));
    ASSERT_TRUE(results) << results.error().text;
    ASSERT_EQ(results->size(), 1u);
    ASSERT_EQ(results->front().size(), 2u);
    const auto find = [&](std::string_view name) { return *std::ranges::find(results->front(), name, &sta::spice::Measurement::name); };
    ASSERT_TRUE(find("delay").value);
    EXPECT_NEAR(*find("delay").value, 69.3e-12, 0.5e-12);
    EXPECT_FALSE(find("never").value);
}
