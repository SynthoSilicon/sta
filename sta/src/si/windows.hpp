#pragma once
// When a scenario's nets switch, and when an aggressor may switch with a victim
// (plan §5.10.1, STA-120): from the arrivals at their drivers, over every
// pair of cycles of the clocks that launch them.

#include "search/arrivals.hpp"
#include "si/delta.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace sta::si
{
    /// @brief When the ramp of a net's driver may start, after one edge of a
    /// clock and again every period of it.
    struct SwitchingRange
    {
        int clock = -1;
        int edge = 0; ///< the clock's own (rise 0, fall 1)
        double first = 0;
        double last = 0;
    };

    /// @brief When a net makes one transition.
    struct Switching
    {
        /// @brief At times that aren't known: nothing launches it that has a
        /// clock with a waveform, or the clock's network is ideal.
        bool any_time = false;
        std::vector<SwitchingRange> ranges;

        /// @brief It is constant, or doesn't make this transition.
        bool never() const { return !any_time && ranges.empty(); }
    };

    struct WindowOptions
    {
        /// @brief si_infinite_windows: nets that can switch together do so at any
        /// distance.
        bool infinite = false;
        /// @brief clock_lcm_limit.
        int edge_limit = 1000;
        bool operator==(const WindowOptions &) const = default;
    };

    /// @brief One scenario's switching times. Reads the arrivals when asked, so it
    /// keeps them; safe to share between threads.
    class Windows
    {
    public:
        /// @brief `root` is read while it runs (the clock groups).
        Windows(const le::Root &root, std::shared_ptr<const search::Arrivals> arrivals, const WindowOptions &options);

        /// @brief When a net makes a transition, by any of its drivers.
        Switching switching(netlist::Index net, int rf) const;

        /// @brief When the aggressor's ramp may start, after the victim's starts;
        /// overlapping windows are merged. Empty when they never switch
        /// together: one of them never switches, or their clocks are physically
        /// exclusive (set_clock_groups). Logically exclusive clocks both run, so
        /// their nets do disturb each other. Clocks that are asynchronous, or whose
        /// periods have no common multiple within the limit, may be at any distance.
        std::vector<SwitchingWindow> between(const Switching &victim, const Switching &aggressor) const;

        const search::Arrivals &arrivals() const { return *arrivals_; }

        /// @brief How the clocks' edges are to one another. It depends on the
        /// clocks, their groups and the options, not on arrivals.
        struct Pairs
        {
            enum class Relation : std::uint8_t
            {
                timed,    ///< their edges stay at fixed distances
                any_time, ///< at any distance
                apart,    ///< never both there
            };
            std::vector<Relation> relations; // by [clock][clock]
            std::vector<double> steps;       // common_step() of the pair, where timed
            bool operator==(const Pairs &) const = default;
        };
        const Pairs &pairs() const { return pairs_; }

    private:
        Switching driver_switching(graph::VertexId driver, int rf) const;

        std::size_t index(int from, int to) const { return static_cast<std::size_t>(from) * clocks_ + static_cast<std::size_t>(to); }

        std::shared_ptr<const search::Arrivals> arrivals_;
        WindowOptions options_;
        std::size_t clocks_ = 0;
        Pairs pairs_;
    };
}
