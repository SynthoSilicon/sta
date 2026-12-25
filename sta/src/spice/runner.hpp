#pragma once
// Runs simulator processes (plan §5.16.1): several at once, each with a time limit.

#include <functional>
#include <span>
#include <string>
#include <vector>

namespace sta::spice
{
    struct Job
    {
        /// @brief The program, looked up on PATH unless it has a /, and its arguments.
        /// No shell reads them.
        std::vector<std::string> command;
        /// @brief Where it runs; empty for here.
        std::string directory;
        /// @brief The file its output and errors go to; empty drops them. This and the
        /// program, when relative, are from here, not from `directory`.
        std::string output;
        /// @brief Seconds of real time.
        double time_limit = 600;
    };

    struct Outcome
    {
        enum class Status
        {
            done,         ///< it ended with exit code 0
            failed,       ///< with another, `code`
            killed,       ///< by the signal `code`
            timed_out,    ///< STA stopped it at its time limit
            not_started,  ///< no such program or directory, or no process for it
        };
        Status status = Status::not_started;
        int code = 0;
        double seconds = 0;
        /// @brief Why, for a message; empty when done.
        std::string why;
    };

    /// @brief Runs every job, at most `at_once` (1 or more) together, and returns their
    /// outcomes in the same order when all have ended. A job that runs out of time is
    /// stopped with every process it started. `ended` is called from this thread as each
    /// one ends.
    std::vector<Outcome> run_jobs(std::span<const Job> jobs, std::size_t at_once, const std::function<void(std::size_t job, const Outcome &)> &ended = {});
}
