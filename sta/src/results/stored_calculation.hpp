#pragma once
// How the delays on timing paths were worked out, as the objects of a snapshot
// (StaDelayCalculation and its StaDelayNeighbours).

#include "delaycalc/delay_calc.hpp"
#include "search/paths.hpp"
#include "si/crosstalk.hpp"
#include "util/error.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <compare>
#include <functional>
#include <span>
#include <vector>

namespace sta::results
{
    struct CalculationObjects
    {
        /// @brief Its step isn't set yet.
        le::StaDelayCalculationData calculation;
        /// @brief Those with the most noise first. Their calculation isn't set yet.
        std::vector<le::StaDelayNeighbourData> neighbours;
    };

    /// @brief The calculations behind every delay on some paths, each once.
    class Calculations
    {
    public:
        /// @brief `crosstalk`: Engine::crosstalk_details() of the paths' scenario; null without any.
        static Result<Calculations> of(std::span<const search::TimingPath> paths, const delaycalc::DelayCalc &delays,
                                       const std::function<Result<si::CaseDetail>(graph::EdgeId edge, int mm, int rf)> &crosstalk, util::Executor &executor);

        /// @brief That of the delay to `points[i]` from the point before, or null where
        /// there is none (a way's first point, an ideal clock network).
        const CalculationObjects *find(std::span<const search::PathPoint> points, std::size_t i) const;

    private:
        struct Case
        {
            graph::EdgeId edge;
            int mm, in_rf, out_rf;
            // Of a path timed again on its own, where its slew isn't the pin's.
            search::PathPoint::Own own;
            auto operator<=>(const Case &) const = default;
        };
        static bool case_of(std::span<const search::PathPoint> points, std::size_t i, Case &out);

        std::vector<Case> cases_; // in order
        std::vector<CalculationObjects> objects_;
    };
}
