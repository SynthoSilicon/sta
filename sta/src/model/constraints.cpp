#include "model/constraints.hpp"

#include "model/analysis.hpp"
#include "model/path_groups.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace sta::model
{
    namespace
    {
        template <typename T, typename C>
        void set(T &field, const C &change)
        {
            if (change)
                field = *change;
        }

        bool increasing(const auto &values)
        {
            return std::ranges::adjacent_find(values, [](auto a, auto b) { return !(a < b); }) == values.end();
        }

        // A clock is a path group too.
        std::optional<Error> check_group_name(const std::string &name, std::string_view what)
        {
            if (!is_auto_group(name))
                return std::nullopt;
            return Error{"STA-SDC-059", std::format("{} {}: STA keeps this name for a path group of its own", what, name)};
        }

        // An increment is added to a derate, so it may be negative.
        bool valid_derate(double value, bool increment) { return std::isfinite(value) && (increment || value > 0); }
    }

    namespace
    {
        std::optional<Error> check_waveform(const le::StaClockData &c)
        {
            if (!c.waveform.empty())
            {
                if (c.waveform.size() % 2 != 0)
                    return Error{"STA-SDC-030", std::format("clock {}: a waveform has an even number of edges", c.name)};
                if (!increasing(c.waveform))
                    return Error{"STA-SDC-030", std::format("clock {}: waveform edges must increase", c.name)};
                if (c.period > 0 && !(c.waveform.back() - c.waveform.front() < c.period))
                    return Error{"STA-SDC-030", std::format("clock {}: the waveform must fit in one period", c.name)};
            }
            return std::nullopt;
        }
    }

    std::optional<Error> check_clock(const le::StaClockData &c)
    {
        if (c.name.empty())
            return Error{"STA-SDC-033", "a clock needs a name"};
        if (auto taken = check_group_name(c.name, "clock"))
            return taken;
        if (!c.generated)
        {
            if (!(c.period > 0))
                return Error{"STA-SDC-030", std::format("clock {}: the period must be positive", c.name)};
        }
        else if (c.period < 0)
            return Error{"STA-SDC-030", std::format("clock {}: the period can't be negative", c.name)};
        if (!c.generated)
            return check_waveform(c);

        const int ways = (c.divide_by != 0) + (c.multiply_by != 0) + !c.edges.empty();
        if (ways != 1)
            return Error{"STA-SDC-031", std::format("generated clock {}: give one of -divide_by, -multiply_by and -edges", c.name)};
        if (c.divide_by < 0 || c.multiply_by < 0)
            return Error{"STA-SDC-031", std::format("generated clock {}: -divide_by and -multiply_by must be positive", c.name)};
        if (!c.edges.empty())
        {
            if (c.edges.size() < 3 || c.edges.size() % 2 == 0)
                return Error{"STA-SDC-031", std::format("generated clock {}: -edges takes an odd number (3 or more) of edges", c.name)};
            if (c.edges.front() < 1 || !increasing(c.edges))
                return Error{"STA-SDC-031", std::format("generated clock {}: -edges must increase from 1 or more", c.name)};
        }
        if (!c.edge_shift.empty() && c.edge_shift.size() != c.edges.size())
            return Error{"STA-SDC-031", std::format("generated clock {}: -edge_shift needs -edges and one shift per edge", c.name)};
        if (c.duty_cycle != 0)
        {
            if (c.multiply_by == 0)
                return Error{"STA-SDC-031", std::format("generated clock {}: -duty_cycle needs -multiply_by", c.name)};
            if (!(c.duty_cycle > 0 && c.duty_cycle < 100))
                return Error{"STA-SDC-031", std::format("generated clock {}: -duty_cycle is a percentage between 0 and 100", c.name)};
        }
        if (!c.master_pin.id.valid() && !c.master_port.valid() && c.master_object.empty())
            return Error{"STA-SDC-032", std::format("generated clock {}: -source (the master pin) is required", c.name)};
        return check_waveform(c);
    }

    std::optional<Error> check_clock_sense(const le::StaClockSenseData &sense)
    {
        if (sense.data && sense.sense != le::StaClockSenseKind::STOP_PROPAGATION)
            return Error{"STA-SDC-039", "set_sense -type data only takes -stop_propagation: a clock used as data keeps the sense its cells give it"};
        return std::nullopt;
    }

    namespace
    {
        le::StaClockData apply(le::StaClockData c, const le::StaClockChanges &x)
        {
            set(c.period, x.period);
            set(c.waveform, x.waveform);
            set(c.source_pins, x.source_pins);
            set(c.source_ports, x.source_ports);
            set(c.source_objects, x.source_objects);
            set(c.add, x.add);
            set(c.comment, x.comment);
            set(c.generated, x.generated);
            set(c.master_clock, x.master_clock);
            set(c.master_pin, x.master_pin);
            set(c.master_port, x.master_port);
            set(c.master_object, x.master_object);
            set(c.divide_by, x.divide_by);
            set(c.multiply_by, x.multiply_by);
            set(c.duty_cycle, x.duty_cycle);
            set(c.invert, x.invert);
            set(c.preinvert, x.preinvert);
            set(c.edges, x.edges);
            set(c.edge_shift, x.edge_shift);
            set(c.combinational, x.combinational);
            return c;
        }

        std::optional<std::string> message(const std::optional<Error> &error)
        {
            if (error)
                return describe(*error);
            return std::nullopt;
        }

        std::optional<Error> non_negative(double value, std::string_view what)
        {
            if (value < 0)
                return Error{"STA-SDC-038", std::format("{} can't be negative", what)};
            return std::nullopt;
        }

        std::optional<Error> check_groups(const std::vector<std::string> &groups)
        {
            if (groups.empty() || std::ranges::any_of(groups, [](const std::string &g) { return g.find_first_not_of(" \t") == std::string::npos; }))
                return Error{"STA-SDC-037", "set_clock_groups needs at least one non-empty -group"};
            return std::nullopt;
        }

        std::optional<Error> check_jitter(const le::StaClockJitterData &j)
        {
            if (!j.cycle && !j.duty_cycle)
                return Error{"STA-SDC-038", "set_clock_jitter needs -cycle or -duty_cycle"};
            if (j.cycle && *j.cycle < 0)
                return non_negative(*j.cycle, "clock jitter");
            if (j.duty_cycle && *j.duty_cycle < 0)
                return non_negative(*j.duty_cycle, "clock jitter");
            return std::nullopt;
        }
    }

    void register_constraint_checks(le::ext::Registry &registry)
    {
        registry.add_create_check<le::StaClockData>([](const le::Root &, const le::StaClockData &c) { return message(check_clock(c)); });
        registry.add_update_check<le::StaClockData, le::StaClockChanges>(
            [](const le::Root &, const le::StaClockData &c, const le::StaClockChanges &x) { return message(check_clock(apply(c, x))); });

        registry.add_create_check<le::StaClockSenseData>(
            [](const le::Root &, const le::StaClockSenseData &d) { return message(check_clock_sense(d)); });
        registry.add_update_check<le::StaClockSenseData, le::StaClockSenseChanges>(
            [](const le::Root &, const le::StaClockSenseData &d, const le::StaClockSenseChanges &x) {
                le::StaClockSenseData after = d;
                set(after.data, x.data);
                set(after.sense, x.sense);
                return message(check_clock_sense(after));
            });

        registry.add_create_check<le::StaClockTransitionData>(
            [](const le::Root &, const le::StaClockTransitionData &d) { return message(non_negative(d.value, "a clock transition")); });
        registry.add_update_check<le::StaClockTransitionData, le::StaClockTransitionChanges>(
            [](const le::Root &, const le::StaClockTransitionData &d, const le::StaClockTransitionChanges &x) {
                return message(non_negative(x.value.value_or(d.value), "a clock transition"));
            });
        registry.add_create_check<le::StaIdealTransitionData>(
            [](const le::Root &, const le::StaIdealTransitionData &d) { return message(non_negative(d.value, "an ideal transition")); });
        registry.add_update_check<le::StaIdealTransitionData, le::StaIdealTransitionChanges>(
            [](const le::Root &, const le::StaIdealTransitionData &d, const le::StaIdealTransitionChanges &x) {
                return message(non_negative(x.value.value_or(d.value), "an ideal transition"));
            });
        registry.add_create_check<le::StaMinPulseWidthData>(
            [](const le::Root &, const le::StaMinPulseWidthData &d) { return message(non_negative(d.value, "a minimum pulse width")); });
        registry.add_update_check<le::StaMinPulseWidthData, le::StaMinPulseWidthChanges>(
            [](const le::Root &, const le::StaMinPulseWidthData &d, const le::StaMinPulseWidthChanges &x) {
                return message(non_negative(x.value.value_or(d.value), "a minimum pulse width"));
            });
        registry.add_create_check<le::StaMaxTimeBorrowData>(
            [](const le::Root &, const le::StaMaxTimeBorrowData &d) { return message(non_negative(d.value, "a time borrowing limit")); });
        registry.add_update_check<le::StaMaxTimeBorrowData, le::StaMaxTimeBorrowChanges>(
            [](const le::Root &, const le::StaMaxTimeBorrowData &d, const le::StaMaxTimeBorrowChanges &x) {
                return message(non_negative(x.value.value_or(d.value), "a time borrowing limit"));
            });
        registry.add_create_check<le::StaClockGroupsData>(
            [](const le::Root &, const le::StaClockGroupsData &d) { return message(check_groups(d.groups)); });
        registry.add_update_check<le::StaClockGroupsData, le::StaClockGroupsChanges>(
            [](const le::Root &, const le::StaClockGroupsData &d, const le::StaClockGroupsChanges &x) {
                return message(check_groups(x.groups.value_or(d.groups)));
            });
#define STA_NON_NEGATIVE(Klass, what)                                                                                            \
    registry.add_create_check<le::Klass##Data>([](const le::Root &, const le::Klass##Data &d) { return message(non_negative(d.value, what)); }); \
    registry.add_update_check<le::Klass##Data, le::Klass##Changes>(                                                                           \
        [](const le::Root &, const le::Klass##Data &d, const le::Klass##Changes &x) { return message(non_negative(x.value.value_or(d.value), what)); })
        STA_NON_NEGATIVE(StaPortLoad, "a load");
        STA_NON_NEGATIVE(StaDrive, "a drive resistance");
        STA_NON_NEGATIVE(StaInputTransition, "an input transition");
        STA_NON_NEGATIVE(StaFanoutLoad, "a fanout load");
        STA_NON_NEGATIVE(StaPortFanoutNumber, "a fanout number");
        STA_NON_NEGATIVE(StaResistance, "a resistance");
        STA_NON_NEGATIVE(StaDrvLimit, "a design-rule limit");
        STA_NON_NEGATIVE(StaDesignLimit, "a power or area limit");
#undef STA_NON_NEGATIVE
        registry.add_create_check<le::StaExceptionData>([](const le::Root &, const le::StaExceptionData &d) { return message(check_group_name(d.group, "path group")); });
        registry.add_update_check<le::StaExceptionData, le::StaExceptionChanges>(
            [](const le::Root &, const le::StaExceptionData &d, const le::StaExceptionChanges &x) { return message(check_group_name(x.group.value_or(d.group), "path group")); });
        registry.add_create_check<le::StaPathGroupData>([](const le::Root &, const le::StaPathGroupData &d) {
            if (auto taken = check_group_name(d.name, "path group"))
                return message(taken);
            return d.weight >= 0 && d.critical_range >= 0 ? std::nullopt
                                                          : message(Error{"STA-SDC-038", "a path group's weight and critical range can't be negative"});
        });
        registry.add_update_check<le::StaPathGroupData, le::StaPathGroupChanges>(
            [](const le::Root &, const le::StaPathGroupData &d, const le::StaPathGroupChanges &x) {
                return x.weight.value_or(d.weight) >= 0 && x.critical_range.value_or(d.critical_range) >= 0
                           ? std::nullopt
                           : message(Error{"STA-SDC-038", "a path group's weight and critical range can't be negative"});
            });
        registry.add_create_check<le::StaDerateData>([](const le::Root &, const le::StaDerateData &d) {
            return valid_derate(d.value, d.increment) ? std::nullopt : message(Error{"STA-SDC-038", "a derate must be positive"});
        });
        registry.add_update_check<le::StaDerateData, le::StaDerateChanges>([](const le::Root &, const le::StaDerateData &d, const le::StaDerateChanges &x) {
            return valid_derate(x.value.value_or(d.value), x.increment.value_or(d.increment)) ? std::nullopt : message(Error{"STA-SDC-038", "a derate must be positive"});
        });
        registry.add_create_check<le::StaClockJitterData>([](const le::Root &, const le::StaClockJitterData &d) { return message(check_jitter(d)); });
        registry.add_update_check<le::StaClockJitterData, le::StaClockJitterChanges>(
            [](const le::Root &, const le::StaClockJitterData &d, const le::StaClockJitterChanges &x) {
                le::StaClockJitterData after = d;
                set(after.cycle, x.cycle);
                set(after.duty_cycle, x.duty_cycle);
                return message(check_jitter(after));
            });
    }
}
