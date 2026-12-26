#include "spice/bisect.hpp"

#include <format>
#include <utility>

namespace sta::spice
{
    std::optional<double> MarginSearch::next() const
    {
        switch (step_)
        {
        case Step::ample:
            return pass_;
        case Step::none:
            return fail_;
        case Step::between:
            return (pass_ + fail_) / 2;
        case Step::ended:
            break;
        }
        return std::nullopt;
    }

    void MarginSearch::add(bool passed)
    {
        const std::optional<double> tried = next();
        if (!tried)
            return;
        ++tries_;
        if (step_ == Step::ample && !passed)
            return stop({"STA-SPC-015", std::format("it fails with a margin of {:.4g} s already", *tried)});
        if (step_ == Step::none && passed)
            return stop({"STA-SPC-015", std::format("it still passes with a margin of {:.4g} s", *tried)});
        if (step_ == Step::ample)
        {
            step_ = Step::none;
            return;
        }
        (passed ? pass_ : fail_) = *tried;
        // A middle that rounds to one of the ends would be tried for ever.
        const double middle = (pass_ + fail_) / 2;
        step_ = pass_ - fail_ <= resolution_ || middle == pass_ || middle == fail_ ? Step::ended : Step::between;
    }

    void MarginSearch::stop(Error why)
    {
        why_ = std::move(why);
        step_ = Step::ended;
    }

    Result<double> MarginSearch::limit() const
    {
        if (why_)
            return std::unexpected(*why_);
        return pass_;
    }

    void run_searches(std::span<MarginSearch> searches, const std::function<std::vector<Result<bool>>(std::span<const Try>)> &simulate)
    {
        while (true)
        {
            std::vector<Try> tries;
            for (std::size_t i = 0; i < searches.size(); ++i)
                if (const auto margin = searches[i].next())
                    tries.push_back({i, *margin});
            if (tries.empty())
                return;
            const auto answers = simulate(tries);
            for (std::size_t t = 0; t < tries.size(); ++t)
                if (answers[t])
                    searches[tries[t].search].add(*answers[t]);
                else
                    searches[tries[t].search].stop(answers[t].error());
        }
    }
}
