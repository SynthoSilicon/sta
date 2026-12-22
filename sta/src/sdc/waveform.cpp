#include "sdc/waveform.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace sta::sdc
{
    namespace
    {
        // A master edge's time: edge 1 is the first rising edge, 2 the first
        // falling, 3 the next rising...
        double edge_time(double period, const std::vector<double> &waveform, int edge)
        {
            const int index = edge - 1;
            const int per_period = static_cast<int>(waveform.size());
            return (index / per_period) * period + waveform[static_cast<std::size_t>(index % per_period)];
        }

        // The complement: the first falling edge becomes the first rising one.
        std::vector<double> inverted(const std::vector<double> &waveform, double period)
        {
            std::vector<double> out(waveform.begin() + 1, waveform.end());
            out.push_back(waveform.front() + period);
            return out;
        }
    }

    bool derive_waveform(le::StaClockData &clock, double master_period, std::vector<double> master_waveform)
    {
        const double p = master_period;
        if (!(p > 0))
            return false;
        std::vector<double> w = master_waveform.size() >= 2 ? std::move(master_waveform) : std::vector<double>{0.0, p / 2};
        if (clock.preinvert)
            w = inverted(w, p);
        if (clock.divide_by > 0)
        {
            clock.period = p * clock.divide_by;
            clock.waveform = clock.divide_by == 1 ? w : std::vector<double>{w[0], w[0] + p * clock.divide_by / 2};
        }
        else if (clock.multiply_by > 0)
        {
            clock.period = p / clock.multiply_by;
            const double rise = w[0] / clock.multiply_by;
            const double duty = clock.duty_cycle > 0 ? clock.duty_cycle / 100 : (w[1] - w[0]) / p;
            clock.waveform = {rise, rise + clock.period * duty};
        }
        else if (!clock.edges.empty())
        {
            std::vector<double> edges;
            for (std::size_t i = 0; i < clock.edges.size(); ++i)
                edges.push_back(edge_time(p, w, clock.edges[i]) + (i < clock.edge_shift.size() ? clock.edge_shift[i] : 0.0));
            clock.period = edges.back() - edges.front();
            clock.waveform.assign(edges.begin(), edges.end() - 1);
        }
        else
            return false;
        if (clock.invert && clock.waveform.size() >= 2)
            clock.waveform = inverted(clock.waveform, clock.period);
        return true;
    }

    bool valid_waveform(double period, const std::vector<double> &waveform)
    {
        return period > 0 && waveform.size() >= 2 && waveform.size() % 2 == 0 &&
               std::ranges::adjacent_find(waveform, [](double a, double b) { return !(a < b); }) == waveform.end() &&
               waveform.back() - waveform.front() < period;
    }
}
