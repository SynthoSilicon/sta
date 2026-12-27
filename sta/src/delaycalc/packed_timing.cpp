#include "delaycalc/packed_timing.hpp"

#include "util/same_bits.hpp"

namespace sta::delaycalc
{
    PackedTiming::PackedTiming(const EdgeTiming &t) : beyond_(static_cast<float>(t.beyond)), unsettled_(t.unsettled)
    {
        const auto known = [&](int mm, int in, int out) { return t.has(mm, in, out) || t.slew[mm][in][out] == t.slew[mm][in][out]; };
        for (int mm : {0, 1})
            for (int out : {0, 1})
            {
                const int in = known(mm, 1, out) ? 1 : 0;
                if (in == 1 && known(mm, 0, out))
                {
                    whole_ = std::make_unique<EdgeTiming>(t);
                    whole_->beyond = beyond_;
                    return;
                }
                from_ |= static_cast<std::uint8_t>(in << (2 * mm + out));
                cases_.delay[mm][out] = t.delay[mm][in][out];
                cases_.slew[mm][out] = t.slew[mm][in][out];
            }
    }

    EdgeTiming PackedTiming::unpacked() const
    {
        if (whole_)
            return *whole_;
        EdgeTiming t;
        for (int mm : {0, 1})
            for (int in : {0, 1})
                for (int out : {0, 1})
                {
                    t.delay[mm][in][out] = delay(mm, in, out);
                    t.slew[mm][in][out] = slew(mm, in, out);
                }
        t.beyond = beyond_;
        t.unsettled = unsettled_;
        return t;
    }

    bool PackedTiming::same(const PackedTiming &o) const
    {
        if (!whole_ != !o.whole_ || !util::same_bits(beyond_, o.beyond_) || unsettled_ != o.unsettled_)
            return false;
        if (whole_)
            return util::same_bits(whole_->delay, o.whole_->delay) && util::same_bits(whole_->slew, o.whole_->slew);
        return from_ == o.from_ && util::same_bits(cases_.delay, o.cases_.delay) && util::same_bits(cases_.slew, o.cases_.slew);
    }
}
