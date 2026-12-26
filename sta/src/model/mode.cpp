#include "model/mode.hpp"

#include "model/analysis.hpp"

#include <format>

namespace sta::model
{
    le::StaModeData default_mode(std::string name)
    {
        le::StaModeData mode{};
        mode.name = std::move(name);
        mode.sdc_version = "2.2";
        mode.time_unit = 1e-9;
        mode.capacitance_unit = 1e-12;
        mode.resistance_unit = 1e3;
        mode.voltage_unit = 1.0;
        mode.current_unit = 1e-3;
        mode.power_unit = 1e-3;
        mode.hierarchy_separator = "/";
        mode.last_sequence = 0;
        return mode;
    }

    std::optional<le::StaModeId> find_mode(const le::Root &root, std::string_view name)
    {
        const le::StaModeId id = root.get_sta_mode_by_name(std::string(name));
        if (!root.get_sta_mode(id))
            return std::nullopt;
        return id;
    }

    Result<le::StaModeId> ensure_mode(le::ext::WriteView &view, std::string_view name)
    {
        if (auto id = find_mode(view.root(), name))
            return *id;
        auto made = view.create_sta_mode(default_mode(std::string(name)));
        if (!made)
            return fail("STA-SDC-018", std::format("mode {} can't be made: {}", name, made.error()));
        return *made;
    }

    util::UserUnits mode_units(const le::StaModeData &mode)
    {
        util::UserUnits units;
        units.set_scale(util::Quantity::time, mode.time_unit);
        units.set_scale(util::Quantity::capacitance, mode.capacitance_unit);
        units.set_scale(util::Quantity::resistance, mode.resistance_unit);
        units.set_scale(util::Quantity::voltage, mode.voltage_unit);
        units.set_scale(util::Quantity::current, mode.current_unit);
        units.set_scale(util::Quantity::power, mode.power_unit);
        return units;
    }

    double shown_unit(util::Quantity quantity, const le::StaModeData &mode, const le::UserUnits &session)
    {
        const double set = mode_units(mode).scale(quantity);
        if (set != util::UserUnits().scale(quantity))
            return set;
        using Unit = le::PropertyValue::Unit;
        switch (quantity)
        {
        case util::Quantity::time:
            return session.time;
        case util::Quantity::capacitance:
            return session.capacitance;
        case util::Quantity::resistance:
            return *session.scale(Unit::RESISTANCE);
        case util::Quantity::voltage:
            return *session.scale(Unit::VOLTAGE);
        case util::Quantity::current:
            return *session.scale(Unit::CURRENT);
        case util::Quantity::power:
            return *session.scale(Unit::POWER);
        }
        return set;
    }

    std::optional<Error> check_mode(const le::StaModeData &mode)
    {
        if (mode.name.empty())
            return Error{"STA-SDC-018", "a mode needs a name"};
        for (double unit : {mode.time_unit, mode.capacitance_unit, mode.resistance_unit, mode.voltage_unit, mode.current_unit, mode.power_unit})
            if (!(unit > 0))
                return Error{"STA-SDC-012", std::format("mode {}: units must be positive", mode.name)};
        if (mode.hierarchy_separator.size() != 1 || hierarchy_separators.find(mode.hierarchy_separator[0]) == std::string_view::npos)
            return Error{"STA-SDC-013", std::format("mode {}: the hierarchy separator must be one of {}, not '{}'", mode.name,
                                                    hierarchy_separators, mode.hierarchy_separator)};
        return std::nullopt;
    }

    namespace
    {
        le::StaModeData apply(le::StaModeData mode, const le::StaModeChanges &changes)
        {
            auto set = [](auto &field, const auto &change)
            {
                if (change)
                    field = *change;
            };
            set(mode.name, changes.name);
            set(mode.time_unit, changes.time_unit);
            set(mode.capacitance_unit, changes.capacitance_unit);
            set(mode.resistance_unit, changes.resistance_unit);
            set(mode.voltage_unit, changes.voltage_unit);
            set(mode.current_unit, changes.current_unit);
            set(mode.power_unit, changes.power_unit);
            set(mode.hierarchy_separator, changes.hierarchy_separator);
            return mode;
        }

        std::optional<std::string> check_create(const le::Root &, const le::StaModeData &data)
        {
            if (auto error = check_mode(data))
                return describe(*error);
            return std::nullopt;
        }

        std::optional<std::string> check_update(const le::Root &, const le::StaModeData &before, const le::StaModeChanges &changes)
        {
            if (auto error = check_mode(apply(before, changes)))
                return describe(*error);
            return std::nullopt;
        }
    }

    void register_mode_checks(le::ext::Registry &registry)
    {
        registry.add_create_check<le::StaModeData>(&check_create);
        registry.add_update_check<le::StaModeData, le::StaModeChanges>(&check_update);
    }
}
