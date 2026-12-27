#pragma once
// An edge's timing as DelayCalc keeps it. A million cells have some 13 million
// edges, so this is most of what timing takes in memory.

#include <cstdint>
#include <limits>
#include <memory>

namespace sta::delaycalc
{
    inline constexpr double no_value = std::numeric_limits<double>::quiet_NaN();

    /// @brief One edge's timing: NaN where the edge has no such transition
    /// (or is disabled in the scenario, or its mode doesn't pass it).
    struct EdgeTiming
    {
        double delay[2][2][2]; // [min_max][in_rf][out_rf]
        double slew[2][2][2];
        /// @brief How far its table lookups extrapolated, as a fraction of the
        /// axis span (0: inside every table).
        double beyond = 0;
        /// @brief An effective capacitance didn't settle (its last value is used).
        bool unsettled = false;

        bool has(int mm, int in_rf, int out_rf) const { return delay[mm][in_rf][out_rf] == delay[mm][in_rf][out_rf]; }
    };

    /// @brief EdgeTiming in less than two thirds of the memory. Nearly every arc makes each output
    /// transition from only one input transition: a wire and a buffer from the same one, an
    /// inverter from the other, a flop from its clock's edge. The others, such as an XOR's
    /// without conditions, keep it whole, apart.
    class PackedTiming
    {
    public:
        PackedTiming() = default; // no transition at all
        PackedTiming(const EdgeTiming &t);
        PackedTiming(const PackedTiming &o)
            : cases_(o.cases_), whole_(o.whole_ ? std::make_unique<EdgeTiming>(*o.whole_) : nullptr), beyond_(o.beyond_), from_(o.from_), unsettled_(o.unsettled_)
        {
        }
        PackedTiming(PackedTiming &&) noexcept = default;
        PackedTiming &operator=(const PackedTiming &o) { return *this = PackedTiming(o); }
        PackedTiming &operator=(PackedTiming &&) noexcept = default;

        double delay(int mm, int in_rf, int out_rf) const { return whole_ ? whole_->delay[mm][in_rf][out_rf] : from(mm, out_rf) == in_rf ? cases_.delay[mm][out_rf] : no_value; }
        double slew(int mm, int in_rf, int out_rf) const { return whole_ ? whole_->slew[mm][in_rf][out_rf] : from(mm, out_rf) == in_rf ? cases_.slew[mm][out_rf] : no_value; }
        float beyond() const { return beyond_; }
        bool unsettled() const { return unsettled_; }
        /// @brief All of it; `beyond` to a float's precision.
        EdgeTiming unpacked() const;
        /// @brief Bit for bit.
        bool same(const PackedTiming &o) const;

    private:
        struct Cases // [min_max][out_rf]
        {
            double delay[2][2] = {{no_value, no_value}, {no_value, no_value}};
            double slew[2][2] = {{no_value, no_value}, {no_value, no_value}};
        };
        Cases cases_;
        std::unique_ptr<EdgeTiming> whole_; // null: cases_ has them
        float beyond_ = 0;
        std::uint8_t from_ = 0; // bit `2 * mm + out_rf`: the input transition that makes it
        bool unsettled_ = false;

        int from(int mm, int out_rf) const { return from_ >> (2 * mm + out_rf) & 1; }
    };
}
