#include "delaycalc/interpolated_cell.hpp"

#include "delaycalc/voltage_scaling.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace sta::delaycalc
{
    namespace
    {
        using le::liberty::CompiledArc;
        using le::liberty::CompiledCell;
        using le::liberty::CompiledPin;
        using le::liberty::CompiledTable;
        using Kind = le::LibertyTableKind;
        using Method = le::StaVoltageMethod;
        using Variable = le::LibertyTableVariable;

        double *argument(le::liberty::TableArgs &args, Variable variable)
        {
            switch (variable)
            {
            case Variable::INPUT_NET_TRANSITION:
            case Variable::INPUT_TRANSITION_TIME:
                return &args.input_transition;
            case Variable::TOTAL_OUTPUT_NET_CAPACITANCE:
                return &args.output_load;
            case Variable::RELATED_PIN_TRANSITION:
                return &args.related_transition;
            case Variable::CONSTRAINED_PIN_TRANSITION:
                return &args.constrained_transition;
            case Variable::RELATED_OUT_TOTAL_OUTPUT_NET_CAPACITANCE:
                return &args.related_output_load;
            case Variable::INPUT_NOISE_WIDTH:
                return &args.input_noise_width;
            case Variable::INPUT_NOISE_HEIGHT:
                return &args.input_noise_height;
            default:
                return nullptr;
            }
        }

        bool delays(Kind kind) { return kind == Kind::CELL_RISE || kind == Kind::CELL_FALL || kind == Kind::RISE_TRANSITION || kind == Kind::FALL_TRANSITION; }
        bool constraints(Kind kind) { return kind == Kind::RISE_CONSTRAINT || kind == Kind::FALL_CONSTRAINT; }

        class Maker
        {
        public:
            explicit Maker(const VoltagePlace &place) : place_(place) {}

            double linear(double below, double above) const { return between(Method::LINEAR, place_.volts_below, below, place_.volts_above, above, place_.volts); }
            double time(double below, double above) const
            {
                const double x = between(place_.method, place_.volts_below, below, place_.volts_above, above, place_.volts);
                return x + place_.margin * std::abs(x);
            }

            // None: they have variables that timing doesn't.
            std::optional<CompiledTable> table(const CompiledTable &below, const CompiledTable &above) const
            {
                le::LibertyTableData data{};
                data.kind = below.kind();
                data.statistic = below.statistic();
                data.sigma_type = below.sigma_type();
                data.name = below.name();
                data.when = below.when();
                std::vector<Variable> variables;
                std::vector<std::vector<double>> axes;
                for (const CompiledTable *t : {&below, &above})
                    for (std::size_t i = 0; i < t->dimensions(); ++i)
                    {
                        const auto found = std::ranges::find(variables, t->variable(i));
                        const std::size_t at = static_cast<std::size_t>(found - variables.begin());
                        if (found == variables.end())
                        {
                            le::liberty::TableArgs any;
                            if (variables.size() == 3 || !argument(any, t->variable(i)))
                                return std::nullopt;
                            variables.push_back(t->variable(i));
                            axes.emplace_back();
                        }
                        axes[at] = both_axes(axes[at], t->axis(i));
                    }
                le::LibertyTableVariable *const names[] = {&data.variable_1, &data.variable_2, &data.variable_3};
                le::SharedArray<double> *const indexes[] = {&data.index_1, &data.index_2, &data.index_3};
                for (std::size_t i = 0; i < 3; ++i)
                {
                    *names[i] = i < variables.size() ? variables[i] : Variable::NONE;
                    if (i < variables.size())
                        *indexes[i] = axes[i];
                }
                const bool nominal = below.statistic() == le::LibertyTableStatistic::NOMINAL;
                std::vector<double> values;
                const auto fill = [&](const auto &self, std::size_t dimension, le::liberty::TableArgs args) -> void
                {
                    if (dimension == variables.size())
                    {
                        const double a = below.lookup(args), b = above.lookup(args);
                        values.push_back(nominal && delays(below.kind()) ? time(a, b) : linear(a, b));
                        return;
                    }
                    for (const double x : axes[dimension])
                    {
                        *argument(args, variables[dimension]) = x;
                        self(self, dimension + 1, args);
                    }
                };
                fill(fill, 0, {});
                data.values = values;
                return CompiledTable(data);
            }

            // False: they aren't of the same kinds, or one that every path needs can't be interpolated.
            bool tables(const std::vector<CompiledTable> &below, const std::vector<CompiledTable> &above, std::vector<CompiledTable> &out) const
            {
                out.clear();
                if (below.size() != above.size())
                    return false;
                std::vector<bool> used(above.size(), false);
                for (const CompiledTable &one : below)
                {
                    std::size_t i = 0;
                    while (i < above.size() && (used[i] || above[i].kind() != one.kind() || above[i].statistic() != one.statistic() ||
                                                above[i].sigma_type() != one.sigma_type() || above[i].when() != one.when()))
                        ++i;
                    if (i == above.size())
                        return false;
                    used[i] = true;
                    // (Output currents are apart, and what else has vectors isn't for timing.)
                    if (one.is_ccs())
                        continue;
                    if (auto made = table(one, above[i]))
                        out.push_back(std::move(*made));
                    else if (delays(one.kind()) || constraints(one.kind()))
                        return false;
                }
                return true;
            }

            std::array<std::optional<CurrentTable>, 2> currents(const CompiledArc &below, const CompiledArc &above) const
            {
                std::array<std::optional<CurrentTable>, 2> out;
                for (const int rf : {rise, fall})
                {
                    const Kind kind = rf == rise ? Kind::OUTPUT_CURRENT_RISE : Kind::OUTPUT_CURRENT_FALL;
                    const CompiledTable *a = below.table(kind), *b = above.table(kind);
                    if (!a || !b)
                        continue;
                    const auto from = CurrentTable::of(*a, rf), to = CurrentTable::of(*b, rf);
                    if (from && to)
                        out[rf] = CurrentTable::combined(*from, *to, [this](double x, double y) { return time(x, y); });
                }
                return out;
            }

        private:
            const VoltagePlace &place_;
        };

        // The least of two limits, of which either may not be there.
        std::optional<double> stricter(const std::optional<double> &a, const std::optional<double> &b) { return a && b ? std::min(*a, *b) : a ? a : b; }
    }

    Result<std::shared_ptr<const InterpolatedCell>> InterpolatedCell::make(const std::string &name, const VoltagePlace &place)
    {
        const auto refuse = [&](const std::string &how)
        { return fail("STA-UPF-021", std::format("cell {} can't be interpolated between libraries {} and {}: {}", name, place.below->name(), place.above->name(), how)); };
        const CompiledCell *below = place.below->cell(name), *above = place.above->cell(name);
        if (!below || !above)
            return refuse("only one of them has it");
        if (!alike(Thresholds::of(place.below), Thresholds::of(place.above)))
            return refuse("their delays or transition times are measured between other thresholds");
        const Maker make(place);
        auto out = std::make_shared<InterpolatedCell>();
        out->place_ = place;
        out->below_ = below;
        out->above_ = above;
        CompiledCell &cell = out->cell_ = *below;
        for (le::liberty::CompiledPgPin &pin : cell.pg_pins)
        {
            const auto other = std::ranges::find(above->pg_pins, pin.name, &le::liberty::CompiledPgPin::name);
            if (other != above->pg_pins.end() && pin.voltage && other->voltage)
                pin.voltage = make.linear(*pin.voltage, *other->voltage);
        }
        if (below->pins.size() != above->pins.size() || below->arcs.size() != above->arcs.size())
            return refuse("they give it other pins or timing arcs");
        for (CompiledPin &pin : cell.pins)
        {
            const int index = above->pin(pin.name);
            if (index < 0)
                return refuse(std::format("only the first gives it pin {}", pin.name));
            const CompiledPin &own = below->pins[static_cast<std::size_t>(&pin - cell.pins.data())], &other = above->pins[static_cast<std::size_t>(index)];
            pin.rise_capacitance = make.linear(own.rise_capacitance, other.rise_capacitance);
            pin.fall_capacitance = make.linear(own.fall_capacitance, other.fall_capacitance);
            pin.max_capacitance = stricter(own.max_capacitance, other.max_capacitance);
            pin.max_transition = stricter(own.max_transition, other.max_transition);
            pin.max_fanout = stricter(own.max_fanout, other.max_fanout);
            if (!make.tables(own.receiver_tables, other.receiver_tables, pin.receiver_tables))
                return refuse(std::format("they have other receiver capacitances for pin {}", pin.name));
            pin.ccsn_stages.clear();
            for (std::size_t region = 0; region < pin.hyperbolic_noise.size(); ++region)
            {
                const auto &a = own.hyperbolic_noise[region], &b = other.hyperbolic_noise[region];
                pin.hyperbolic_noise[region] = a && b ? std::optional(le::liberty::HyperbolicNoise{make.linear(a->height, b->height), make.linear(a->area, b->area), make.linear(a->width, b->width)})
                                                      : std::nullopt;
            }
        }
        const std::vector<const CompiledArc *> others = equal_arcs(*below, *above);
        out->currents_.resize(cell.arcs.size());
        for (std::size_t i = 0; i < cell.arcs.size(); ++i)
        {
            const CompiledArc &own = below->arcs[i];
            CompiledArc &arc = cell.arcs[i];
            const auto pin = [&](int at) { return at < 0 ? std::string("no pin") : cell.pins[static_cast<std::size_t>(at)].name; };
            if (!others[i])
                return refuse(std::format("only the first has its {} arc from {} to {}", le::to_string(own.timing_type), pin(own.from_pin), pin(own.to_pin)));
            if (!make.tables(own.tables, others[i]->tables, arc.tables))
                return refuse(std::format("they have other tables for its arc from {} to {}", pin(own.from_pin), pin(own.to_pin)));
            arc.ccsn_stages.clear();
            for (std::size_t region = 0; region < arc.steady_state_resistance.size(); ++region)
            {
                const auto &a = own.steady_state_resistance[region], &b = others[i]->steady_state_resistance[region];
                arc.steady_state_resistance[region] = a && b ? std::optional(make.linear(*a, *b)) : std::nullopt;
            }
            out->currents_[i] = make.currents(own, *others[i]);
        }
        return out;
    }

    const CurrentTable *InterpolatedCell::currents(const CompiledArc &arc, int out_rf) const
    {
        const auto at = std::ranges::find(cell_.arcs, &arc, [](const CompiledArc &own) { return &own; });
        if (at == cell_.arcs.end())
            return nullptr;
        const auto &found = currents_[static_cast<std::size_t>(at - cell_.arcs.begin())][out_rf];
        return found ? &*found : nullptr;
    }

    void InterpolatedCells::add(std::shared_ptr<const InterpolatedCell> cell)
    {
        const InterpolatedCell &one = *cell;
        if (!cells_.try_emplace(&one.cell(), std::move(cell)).second)
            return;
        for (std::size_t i = 0; i < one.currents_.size(); ++i)
            if (one.currents_[i][rise] || one.currents_[i][fall])
                arcs_.emplace(&one.cell_.arcs[i], &one.currents_[i]);
    }
}
