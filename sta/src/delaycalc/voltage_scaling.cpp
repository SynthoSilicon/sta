#include "delaycalc/voltage_scaling.hpp"

#include "delaycalc/nldm.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <tuple>
#include <utility>

namespace sta::delaycalc
{
    namespace
    {
        using Method = le::StaVoltageMethod;
        using Kind = le::LibertyTableKind;
        using Variable = le::LibertyTableVariable;

        // Voltages closer than this are the same.
        constexpr double same_volts = 1e-3;
        // Delays and transition times are compared relatively, but to no less than this: a delay
        // may be 0, since it is measured between the middles of two transitions.
        constexpr double least_time = 10e-12;
        // The same for what a margin is a fraction of. It is less, since a margin that is too
        // small isn't safe.
        constexpr double least_scaled = 1e-12;

        bool wanted(const std::string &cell, std::span<const util::Pattern> cells)
        {
            return std::ranges::any_of(cells, [&](const util::Pattern &p) { return p.matches(cell); });
        }

        std::vector<const liberty::CompiledCell *> cells_of(const liberty::CompiledLibrary &library, std::span<const util::Pattern> patterns)
        {
            std::vector<const liberty::CompiledCell *> out;
            for (const liberty::CompiledCell &cell : library.cells())
                if (wanted(cell.name, patterns))
                    out.push_back(&cell);
            return out;
        }

        // The voltage of each supply that the cells have a pg_pin for.
        std::map<std::string, double> supplies(std::span<const liberty::CompiledCell *const> cells)
        {
            std::map<std::string, double> out;
            for (const liberty::CompiledCell *cell : cells)
                for (const liberty::CompiledPgPin &pin : cell->pg_pins)
                    if (pin.voltage)
                        out.emplace(pin.voltage_name, *pin.voltage);
            return out;
        }

        bool same_thresholds(const Thresholds &a, const Thresholds &b)
        {
            const auto same = [](double x, double y) { return std::abs(x - y) < 1e-9; };
            for (const int rf : {rise, fall})
                if (!same(a.input[rf], b.input[rf]) || !same(a.output[rf], b.output[rf]) || !same(a.lower[rf], b.lower[rf]) || !same(a.upper[rf], b.upper[rf]))
                    return false;
            return same(a.derate, b.derate);
        }

        // Percentiles are values that are there: the one nearest to the share.
        double percentile(const std::vector<double> &sorted, double share)
        {
            const std::size_t at = static_cast<std::size_t>(share * static_cast<double>(sorted.size() - 1) + 0.5);
            return sorted[std::min(at, sorted.size() - 1)];
        }

        std::string pin_name(const liberty::CompiledCell &cell, int pin) { return pin < 0 ? std::string() : cell.pins[pin].name; }

        // An arc of a cell, to find it in another library.
        using ArcKey = std::tuple<std::string, std::string, le::LibertyTimingType, std::string, le::LibertyTimingSense, int>;

        std::vector<ArcKey> keys(const liberty::CompiledCell &cell)
        {
            std::map<ArcKey, int> seen;
            std::vector<ArcKey> out;
            for (const liberty::CompiledArc &arc : cell.arcs)
            {
                // The last word counts those that are alike.
                ArcKey key{pin_name(cell, arc.from_pin), pin_name(cell, arc.to_pin), arc.timing_type, arc.when, arc.timing_sense, 0};
                std::get<int>(key) = seen[key]++;
                out.push_back(std::move(key));
            }
            return out;
        }

        // Where a table's argument for a variable is; null for one that isn't of timing.
        double *argument(liberty::TableArgs &args, Variable variable)
        {
            switch (variable)
            {
            case Variable::INPUT_NET_TRANSITION:
                return &args.input_transition;
            case Variable::TOTAL_OUTPUT_NET_CAPACITANCE:
                return &args.output_load;
            case Variable::RELATED_PIN_TRANSITION:
                return &args.related_transition;
            case Variable::CONSTRAINED_PIN_TRANSITION:
                return &args.constrained_transition;
            case Variable::RELATED_OUT_TOTAL_OUTPUT_NET_CAPACITANCE:
                return &args.related_output_load;
            default:
                return nullptr;
            }
        }

        // Calls `fn` with the arguments of each of a table's points.
        template <typename Fn>
        void each_point(const liberty::CompiledTable &table, Fn fn, std::size_t dimension = 0, liberty::TableArgs args = {})
        {
            if (dimension == table.dimensions())
                return fn(args);
            if (double *at = argument(args, table.variable(dimension)))
                for (const double x : table.axis(dimension))
                {
                    *at = x;
                    each_point(table, fn, dimension + 1, args);
                }
        }
    }

    std::vector<const liberty::CompiledArc *> equal_arcs(const liberty::CompiledCell &cell, const liberty::CompiledCell &other)
    {
        std::map<ArcKey, const liberty::CompiledArc *> by_key;
        const std::vector<ArcKey> others = keys(other);
        for (std::size_t i = 0; i < others.size(); ++i)
            by_key.emplace(others[i], &other.arcs[i]);
        std::vector<const liberty::CompiledArc *> out;
        for (const ArcKey &key : keys(cell))
        {
            const auto found = by_key.find(key);
            out.push_back(found == by_key.end() ? nullptr : found->second);
        }
        return out;
    }

    double between(Method method, double volts1, double value1, double volts2, double value2, double volts)
    {
        const double part = (volts - volts1) / (volts2 - volts1);
        if (method == Method::LOG && value1 > 0 && value2 > 0)
            return value1 * std::pow(value2 / value1, part);
        return value1 + (value2 - value1) * part;
    }

    std::optional<std::size_t> VoltageLibraries::below(double at) const
    {
        if (volts.size() < 2 || !(at >= volts.front()) || !(at <= volts.back()))
            return std::nullopt;
        const auto above = std::ranges::upper_bound(volts, at);
        return std::min<std::size_t>(static_cast<std::size_t>(above - volts.begin()), volts.size() - 1) - 1;
    }

    std::optional<std::size_t> VoltageLibraries::at(double wanted) const
    {
        const auto found = std::ranges::find_if(volts, [&](double v) { return std::abs(v - wanted) <= same_volts; });
        return found == volts.end() ? std::nullopt : std::optional(static_cast<std::size_t>(found - volts.begin()));
    }

    Result<VoltageLibraries> voltage_libraries(std::span<const liberty::CompiledLibrary *const> libraries, std::span<const util::Pattern> patterns)
    {
        const auto refuse = [](const std::string &text) { return fail("STA-UPF-024", text); };
        if (libraries.size() < 2)
            return refuse("interpolation needs libraries of two voltages or more");
        const liberty::CompiledLibrary &first = *libraries.front();
        const auto differ = [&](const liberty::CompiledLibrary &other, const std::string &how)
        { return refuse(std::format("libraries {} and {} differ in more than voltage: {}", first.name(), other.name(), how)); };

        std::vector<std::map<std::string, double>> volts;
        const std::vector<const liberty::CompiledCell *> cells = cells_of(first, patterns);
        if (cells.empty())
            return refuse(std::format("library {} has none of the cells", first.name()));
        for (const liberty::CompiledLibrary *library : libraries)
        {
            const le::LibertyLibraryData &a = first.data(), &b = library->data();
            if (std::abs(a.nom_temperature - b.nom_temperature) > 1e-6)
                return differ(*library, std::format("they are for {} and {} degrees C", a.nom_temperature, b.nom_temperature));
            if (std::abs(a.nom_process - b.nom_process) > 1e-9)
                return differ(*library, std::format("their nom_process is {} and {}", a.nom_process, b.nom_process));
            if (!same_thresholds(Thresholds::of(&first), Thresholds::of(library)))
                return differ(*library, "their delays or transition times are measured between other thresholds");
            const std::vector<const liberty::CompiledCell *> own = cells_of(*library, patterns);
            for (const liberty::CompiledCell *cell : cells)
                if (!library->cell(cell->name))
                    return differ(*library, std::format("only the first has cell {}", cell->name));
            for (const liberty::CompiledCell *cell : own)
                if (!first.cell(cell->name))
                    return differ(*library, std::format("only the second has cell {}", cell->name));
            volts.push_back(supplies(own));
        }

        // The supplies that change, which have to change together.
        VoltageLibraries out;
        std::vector<double> by_library;
        for (const auto &[name, at_first] : volts.front())
        {
            std::vector<double> own;
            for (std::size_t i = 0; i < libraries.size(); ++i)
            {
                const auto found = volts[i].find(name);
                if (found == volts[i].end())
                    return differ(*libraries[i], std::format("only the first gives supply {} a voltage", name));
                own.push_back(found->second);
            }
            if (std::ranges::all_of(own, [&](double v) { return std::abs(v - at_first) <= same_volts; }))
                continue;
            if (out.rails.empty())
                by_library = own;
            else
                for (std::size_t i = 0; i < own.size(); ++i)
                    if (std::abs(own[i] - by_library[i]) > same_volts)
                        return refuse(std::format("supplies {} and {} change apart from each other: {} and {} V in library {}", out.rails.front(), name, by_library[i], own[i],
                                                  libraries[i]->name()));
            out.rails.push_back(name);
        }
        for (std::size_t i = 1; i < libraries.size(); ++i)
            for (const auto &[name, value] : volts[i])
                if (!volts.front().contains(name))
                    return differ(*libraries[i], std::format("only the second gives supply {} a voltage", name));
        if (volts.front().empty())
            for (const liberty::CompiledLibrary *library : libraries)
                by_library.push_back(library->data().nom_voltage);
        if (by_library.empty())
            return refuse(std::format("libraries {} and {} have the same voltages", first.name(), libraries[1]->name()));

        std::vector<std::size_t> order(libraries.size());
        for (std::size_t i = 0; i < order.size(); ++i)
            order[i] = i;
        std::ranges::stable_sort(order, {}, [&](std::size_t i) { return by_library[i]; });
        for (const std::size_t i : order)
        {
            if (!out.volts.empty() && by_library[i] - out.volts.back() <= same_volts)
                return refuse(std::format("libraries {} and {} have the same voltages", out.libraries.back()->name(), libraries[i]->name()));
            out.libraries.push_back(libraries[i]);
            out.volts.push_back(by_library[i]);
        }
        return out;
    }

    void VoltageErrors::add(Quantity quantity, std::size_t at, double real, double linear, double log)
    {
        if (std::isfinite(real) && std::isfinite(linear) && std::isfinite(log) && (quantity != capacitance || real != 0))
            points_[quantity][at].push_back({real, {linear, log}});
    }

    std::optional<VoltageErrors::Statistics> VoltageErrors::statistics(Quantity quantity, Method method, std::optional<std::size_t> at) const
    {
        std::vector<double> errors;
        std::size_t high = 0;
        for (std::size_t v = 0; v < volts_.size(); ++v)
            if (!at || *at == v)
                for (const Point &p : points_[quantity][v])
                {
                    const double off = p.interpolated[static_cast<std::size_t>(method)] - p.real;
                    const double of = quantity == constraint ? 1.0 : quantity == capacitance ? std::abs(p.real) : std::max(std::abs(p.real), least_time);
                    errors.push_back(std::abs(off) / of);
                    high += off > 0;
                }
        if (errors.empty())
            return std::nullopt;
        std::ranges::sort(errors);
        return Statistics{.median = percentile(errors, 0.5),
                          .p95 = percentile(errors, 0.95),
                          .max = errors.back(),
                          .too_high = static_cast<double>(high) / static_cast<double>(errors.size()),
                          .count = errors.size()};
    }

    Method VoltageErrors::method() const
    {
        const auto linear = statistics(delay, Method::LINEAR), log = statistics(delay, Method::LOG);
        return linear && log && linear->p95 < log->p95 ? Method::LINEAR : Method::LOG;
    }

    VoltageErrors::Margins VoltageErrors::margins(Method method) const
    {
        Margins out;
        for (const Quantity quantity : {delay, slew})
            for (const std::vector<Point> &points : points_[quantity])
            {
                std::vector<double> early, late;
                for (const Point &p : points)
                {
                    const double value = p.interpolated[static_cast<std::size_t>(method)];
                    const double off = (value - p.real) / std::max(std::abs(value), least_scaled);
                    early.push_back(std::max(off, 0.0));
                    late.push_back(std::max(-off, 0.0));
                }
                if (points.empty())
                    continue;
                std::ranges::sort(early);
                std::ranges::sort(late);
                out.early = std::max(out.early, percentile(early, 0.95));
                out.late = std::max(out.late, percentile(late, 0.95));
            }
        return out;
    }

    std::size_t VoltageErrors::count() const
    {
        std::size_t out = 0;
        for (const auto &quantity : points_)
            for (const auto &points : quantity)
                out += points.size();
        return out;
    }

    Measured leave_one_out(const VoltageLibraries &set, std::span<const util::Pattern> cells)
    {
        Measured out{.errors = VoltageErrors({set.volts.begin() + 1, set.volts.end() - 1}), .cells = 0, .unmatched = 0, .first_unmatched = {}, .max_gap = 0};
        const auto each = {std::pair{Kind::CELL_RISE, VoltageErrors::delay},          {Kind::CELL_FALL, VoltageErrors::delay},
                           {Kind::RISE_TRANSITION, VoltageErrors::slew},              {Kind::FALL_TRANSITION, VoltageErrors::slew},
                           {Kind::RISE_CONSTRAINT, VoltageErrors::constraint},        {Kind::FALL_CONSTRAINT, VoltageErrors::constraint}};
        out.cells = cells_of(*set.libraries.front(), cells).size();
        for (std::size_t i = 1; i + 1 < set.libraries.size(); ++i)
        {
            const double volts = set.volts[i], low = set.volts[i - 1], high = set.volts[i + 1];
            out.max_gap = std::max(out.max_gap, high - low);
            const auto add = [&](VoltageErrors::Quantity quantity, double real, double at_low, double at_high)
            {
                out.errors.add(quantity, i - 1, real, between(Method::LINEAR, low, at_low, high, at_high, volts),
                               // Only delays and transition times have a choice.
                               between(quantity <= VoltageErrors::slew ? Method::LOG : Method::LINEAR, low, at_low, high, at_high, volts));
            };
            for (const liberty::CompiledCell *cell : cells_of(*set.libraries[i], cells))
            {
                const liberty::CompiledCell &below = *set.libraries[i - 1]->cell(cell->name), &above = *set.libraries[i + 1]->cell(cell->name);
                const auto arcs_below = equal_arcs(*cell, below), arcs_above = equal_arcs(*cell, above);
                for (std::size_t a = 0; a < cell->arcs.size(); ++a)
                {
                    const liberty::CompiledArc &arc = cell->arcs[a];
                    for (const auto &[kind, quantity] : each)
                    {
                        const liberty::CompiledTable *table = arc.table(kind);
                        if (!table)
                            continue;
                        const liberty::CompiledTable *table_below = arcs_below[a] ? arcs_below[a]->table(kind) : nullptr;
                        const liberty::CompiledTable *table_above = arcs_above[a] ? arcs_above[a]->table(kind) : nullptr;
                        if (!table_below || !table_above)
                        {
                            if (++out.unmatched == 1)
                                out.first_unmatched = std::format("{} of cell {}, from {} to {}", le::to_string(kind), cell->name, pin_name(*cell, arc.from_pin), pin_name(*cell, arc.to_pin));
                            continue;
                        }
                        each_point(*table, [&, quantity = quantity](const liberty::TableArgs &args) { add(quantity, table->lookup(args), table_below->lookup(args), table_above->lookup(args)); });
                    }
                }
                for (const liberty::CompiledPin &pin : cell->pins)
                {
                    const int b = below.pin(pin.name), c = above.pin(pin.name);
                    if (b < 0 || c < 0)
                        continue;
                    add(VoltageErrors::capacitance, pin.rise_capacitance, below.pins[b].rise_capacitance, above.pins[c].rise_capacitance);
                    add(VoltageErrors::capacitance, pin.fall_capacitance, below.pins[b].fall_capacitance, above.pins[c].fall_capacitance);
                }
            }
        }
        return out;
    }
}
