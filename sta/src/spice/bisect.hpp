#pragma once
// Finds how small a check's margin can get before a simulation fails it (plan
// §5.16.5). It knows no simulator: the caller tries the margins it asks for, those of
// many searches together.

#include "util/error.hpp"

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace sta::spice
{
    /// @brief One search. A margin is how long the first edge comes before the second,
    /// negative when it comes after it, so for every kind of check more is safer.
    class MarginSearch
    {
    public:
        /// @brief From `ample`, which should pass, down to `none`, which should fail,
        /// until they are at most `resolution` apart.
        MarginSearch(double ample, double none, double resolution) : pass_(ample), fail_(none), resolution_(resolution) {}

        /// @brief The margin to try next; empty when the search has ended. The first is
        /// `ample`, to measure what the others are compared with.
        std::optional<double> next() const;
        /// @brief Whether the margin next() gave passed.
        void add(bool passed);
        /// @brief Ends it: a simulation didn't work.
        void stop(Error why);

        /// @brief The smallest margin that passed, when the search has ended.
        /// STA-SPC-015 when `ample` failed or `none` passed: there is no limit between.
        Result<double> limit() const;
        int tries() const { return tries_; }

    private:
        enum class Step
        {
            ample,
            none,
            between,
            ended,
        };
        double pass_, fail_, resolution_;
        Step step_ = Step::ample;
        int tries_ = 0;
        std::optional<Error> why_;
    };

    /// @brief One margin to simulate for a search.
    struct Try
    {
        std::size_t search = 0;
        double margin = 0;
    };

    /// @brief Runs the searches to their ends, one try of each at a time. `simulate` gives
    /// an answer for each try, in order; an error ends that search only.
    void run_searches(std::span<MarginSearch> searches, const std::function<std::vector<Result<bool>>(std::span<const Try>)> &simulate);
}
