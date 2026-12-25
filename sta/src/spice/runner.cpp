#include "spice/runner.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <optional>
#include <string_view>
#include <thread>

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace sta::spice
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        // Between asking a process to stop and killing it.
        constexpr double grace = 2;

        // From here; as given when there is no here any more.
        std::string absolute(const std::string &path)
        {
            std::error_code error;
            const std::filesystem::path out = std::filesystem::absolute(path, error);
            return error ? path : out.string();
        }

        // The program's path: as execvp finds it. Empty when there is none.
        std::string find_program(const std::string &name)
        {
            const auto runs = [](const std::string &path)
            {
                std::error_code error;
                return ::access(path.c_str(), X_OK) == 0 && !std::filesystem::is_directory(path, error);
            };
            if (name.contains('/'))
                return runs(name) ? absolute(name) : "";
            const char *variable = std::getenv("PATH");
            std::string_view path = variable ? variable : "/usr/bin:/bin";
            while (true)
            {
                const std::size_t end = path.find(':');
                const std::string_view entry = path.substr(0, end);
                const std::string candidate = absolute((std::filesystem::path(entry.empty() ? "." : entry) / name).string());
                if (!name.empty() && runs(candidate))
                    return candidate;
                if (end == std::string_view::npos)
                    return "";
                path.remove_prefix(end + 1);
            }
        }

        struct Process
        {
            std::size_t job;
            pid_t pid;
            Clock::time_point start;
            std::optional<Clock::time_point> asked; // to stop
            bool killed = false;
        };

        double seconds_since(Clock::time_point t) { return std::chrono::duration<double>(Clock::now() - t).count(); }

        // Starts a job in a process group of its own, so that it can be stopped with
        // what it starts. Returns why it couldn't.
        std::string start(const Job &job, pid_t &pid)
        {
            std::error_code error;
            if (!job.directory.empty() && !std::filesystem::is_directory(job.directory, error))
                return std::format("there is no directory {}", job.directory);
            const std::string program = job.command.empty() ? "" : find_program(job.command[0]);
            if (program.empty())
                return std::format("there is no program {}", job.command.empty() ? "to run" : job.command[0]);

            // posix_spawn doesn't copy a large session's page tables as fork does, but
            // glibc 2.28 can't change directory in it: a shell does, and then becomes
            // the program. The arguments are its positional parameters, so it
            // doesn't interpret them.
            std::vector<std::string> words{"/bin/sh", "-c", "cd -- \"$0\" && exec \"$@\"", job.directory.empty() ? "." : absolute(job.directory), program};
            words.insert(words.end(), job.command.begin() + 1, job.command.end());
            std::vector<char *> argv;
            for (std::string &word : words)
                argv.push_back(word.data());
            argv.push_back(nullptr);

            posix_spawn_file_actions_t files;
            posix_spawnattr_t attributes;
            posix_spawn_file_actions_init(&files);
            posix_spawnattr_init(&attributes);
            posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
            const std::string output = job.output.empty() ? "/dev/null" : job.output;
            posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, output.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0666);
            posix_spawn_file_actions_adddup2(&files, STDOUT_FILENO, STDERR_FILENO);
            // The session may ignore or block signals; the simulator starts afresh.
            sigset_t none, normal;
            sigemptyset(&none);
            sigemptyset(&normal);
            for (const int signal : {SIGINT, SIGQUIT, SIGTERM, SIGPIPE, SIGHUP, SIGCHLD})
                sigaddset(&normal, signal);
            posix_spawnattr_setsigmask(&attributes, &none);
            posix_spawnattr_setsigdefault(&attributes, &normal);
            posix_spawnattr_setpgroup(&attributes, 0);
            posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
            const int result = ::posix_spawn(&pid, "/bin/sh", &files, &attributes, argv.data(), environ);
            posix_spawnattr_destroy(&attributes);
            posix_spawn_file_actions_destroy(&files);
            if (result != 0)
                return std::format("can't start {} with its output in {}: {}", job.command[0], output, std::strerror(result));
            return "";
        }

        // Whether a process has ended. Its id stays its own until it is reaped, so its
        // group can still be stopped.
        bool has_ended(pid_t pid, siginfo_t &info)
        {
            info.si_pid = 0;
            int result;
            do
                result = ::waitid(P_PID, static_cast<id_t>(pid), &info, WEXITED | WNOHANG | WNOWAIT);
            while (result != 0 && errno == EINTR);
            return result != 0 || info.si_pid == pid;
        }

        Outcome outcome(const Process &p, const Job &job, const siginfo_t &info)
        {
            Outcome out;
            out.seconds = seconds_since(p.start);
            out.code = info.si_status;
            if (p.asked)
            {
                out.status = Outcome::Status::timed_out;
                out.why = std::format("it was stopped after its time limit of {} s", job.time_limit);
            }
            else if (info.si_pid != p.pid)
            {
                out.status = Outcome::Status::failed;
                out.code = -1;
                out.why = "something else took its exit code";
            }
            else if (info.si_code != CLD_EXITED)
            {
                out.status = Outcome::Status::killed;
                out.why = std::format("signal {} ended it", info.si_status);
            }
            else if (info.si_status != 0)
            {
                out.status = Outcome::Status::failed;
                out.why = std::format("it ended with exit code {}", info.si_status);
            }
            else
                out.status = Outcome::Status::done;
            return out;
        }
    }

    std::vector<Outcome> run_jobs(std::span<const Job> jobs, std::size_t at_once, const std::function<void(std::size_t, const Outcome &)> &ended)
    {
        std::vector<Outcome> out(jobs.size());
        std::vector<Process> running;
        std::size_t next = 0;
        auto pause = std::chrono::microseconds(200);
        const auto finish = [&](std::size_t job, Outcome result)
        {
            out[job] = std::move(result);
            if (ended)
                ended(job, out[job]);
        };
        while (next < jobs.size() || !running.empty())
        {
            bool changed = false;
            while (next < jobs.size() && running.size() < std::max<std::size_t>(at_once, 1))
            {
                const std::size_t job = next++;
                pid_t pid = 0;
                changed = true;
                if (std::string why = start(jobs[job], pid); !why.empty())
                    finish(job, {.status = Outcome::Status::not_started, .code = 0, .seconds = 0, .why = std::move(why)});
                else
                    running.push_back({job, pid, Clock::now(), {}, false});
            }
            for (std::size_t i = 0; i < running.size();)
            {
                Process &p = running[i];
                siginfo_t info{};
                if (has_ended(p.pid, info))
                {
                    // Nothing of a job that was stopped goes on.
                    if (p.asked)
                        ::kill(-p.pid, SIGKILL);
                    while (::waitpid(p.pid, nullptr, 0) < 0 && errno == EINTR)
                    {
                    }
                    const std::size_t job = p.job;
                    Outcome result = outcome(p, jobs[job], info);
                    running.erase(running.begin() + static_cast<std::ptrdiff_t>(i));
                    finish(job, std::move(result));
                    changed = true;
                    continue;
                }
                if (!p.asked && seconds_since(p.start) >= jobs[p.job].time_limit)
                {
                    p.asked = Clock::now();
                    ::kill(-p.pid, SIGTERM);
                }
                else if (p.asked && !p.killed && seconds_since(*p.asked) >= grace)
                {
                    p.killed = true;
                    ::kill(-p.pid, SIGKILL);
                }
                ++i;
            }
            // Short simulations end within milliseconds; long ones needn't be watched
            // closely.
            if (changed)
                pause = std::chrono::microseconds(200);
            else if (!running.empty())
            {
                std::this_thread::sleep_for(pause);
                pause = std::min(pause * 2, std::chrono::microseconds(20000));
            }
        }
        return out;
    }
}
