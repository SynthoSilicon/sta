#include "model/scenario.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"

#include <algorithm>
#include <format>

namespace sta::model
{
    le::StaCornerData default_corner(std::string name)
    {
        le::StaCornerData d{};
        d.name = std::move(name);
        return d;
    }

    le::StaScenarioData default_scenario(std::string name, le::StaModeId mode, le::StaCornerId corner)
    {
        le::StaScenarioData d{};
        d.name = std::move(name);
        d.mode = mode;
        d.corner = corner;
        d.setup = d.hold = d.drv = d.active = le::StaSwitch::ON;
        d.si = d.noise = false;
        return d;
    }

    Pvt pvt(const le::StaCornerData &corner)
    {
        return {corner.process.value_or(1.0), corner.temperature.value_or(25.0), corner.voltage};
    }

    Analyses analyses(const le::StaScenarioData &s)
    {
        constexpr auto on = le::StaSwitch::ON;
        return {s.setup.value_or(on) == on, s.hold.value_or(on) == on, s.drv.value_or(on) == on, s.si, s.noise};
    }

    std::optional<le::StaCornerId> find_corner(const le::Root &root, std::string_view name)
    {
        const le::StaCornerId id = root.get_sta_corner_by_name(std::string(name));
        return root.get_sta_corner(id) ? std::optional(id) : std::nullopt;
    }

    std::optional<le::StaScenarioId> find_scenario(const le::Root &root, std::string_view name)
    {
        const le::StaScenarioId id = root.get_sta_scenario_by_name(std::string(name));
        return root.get_sta_scenario(id) ? std::optional(id) : std::nullopt;
    }

    std::vector<le::StaScenarioId> scenarios(const le::Root &root)
    {
        return root.search_sta_scenario([](const le::Root &, le::StaScenarioId, const le::StaScenarioData &) { return true; });
    }

    std::vector<le::StaScenarioId> active_scenarios(const le::Root &root)
    {
        return root.search_sta_scenario([](const le::Root &, le::StaScenarioId, const le::StaScenarioData &d) { return is_active(d); });
    }

    Result<std::vector<le::StaScenarioId>> ensure_scenarios(le::ext::WriteView &view)
    {
        if (auto existing = scenarios(view.root()); !existing.empty())
            return existing;
        auto mode = ensure_mode(view, default_mode_name);
        if (!mode)
            return std::unexpected(mode.error());
        le::StaCornerId corner;
        if (auto found = find_corner(view.root(), default_corner_name))
            corner = *found;
        else if (auto made = view.create_sta_corner(default_corner(std::string(default_corner_name))))
            corner = *made;
        else
            return fail("STA-SCN-006", made.error());
        auto scenario = view.create_sta_scenario(default_scenario(std::string(default_scenario_name), *mode, corner));
        if (!scenario)
            return fail("STA-SCN-006", scenario.error());
        return std::vector{*scenario};
    }

    Result<void> set_active_scenarios(le::ext::WriteView &view, const std::vector<std::string> &names)
    {
        for (const std::string &name : names)
            if (!find_scenario(view.root(), name))
                return fail("STA-SCN-005", std::format("there is no scenario {}", name));
        for (const le::StaScenarioId id : scenarios(view.root()))
        {
            const le::StaScenarioData &d = *view.root().get_sta_scenario(id);
            const bool active = std::ranges::find(names, d.name) != names.end();
            if (is_active(d) == active)
                continue;
            le::StaScenarioChanges changes;
            changes.active = active ? le::StaSwitch::ON : le::StaSwitch::OFF;
            if (auto updated = view.update_sta_scenario(id, changes); !updated)
                return fail("STA-SCN-006", updated.error());
        }
        return {};
    }

    Result<std::vector<const liberty::CompiledLibrary *>> corner_libraries(const le::StaCornerData &corner,
                                                                           const liberty::CompiledLibraries &libraries, bool late)
    {
        const std::vector<std::string> &chosen = late ? corner.late_library_names : corner.early_library_names;
        const std::vector<std::string> &names = chosen.empty() ? corner.library_names : chosen;
        std::vector<const liberty::CompiledLibrary *> out;
        if (names.empty())
        {
                for (const auto &lib : libraries.libraries())
                out.push_back(lib.get());
            return out;
        }
        for (const std::string &name : names)
        {
            const liberty::CompiledLibrary *found = libraries.library(name);
            if (!found)
                return fail("STA-SCN-004", std::format("corner {}: library {} isn't loaded (read it with sta_read_liberty)", corner.name, name));
            out.push_back(found);
        }
        return out;
    }

    std::string report_scenarios(const le::Root &root)
    {
        std::string out = std::format("{:<16} {:<12} {:<12} {:<6} {}\n", "Scenario", "Mode", "Corner", "Active", "Analyses");
        for (const le::StaScenarioId id : scenarios(root))
        {
            const le::StaScenarioData &d = *root.get_sta_scenario(id);
            const auto *mode = root.get_sta_mode(d.mode);
            const auto *corner = root.get_sta_corner(d.corner);
            const Analyses a = model::analyses(d);
            std::string list;
            for (const auto &[on, name] : {std::pair{a.setup, "setup"}, {a.hold, "hold"}, {a.drv, "drv"}, {a.si, "si"}, {a.noise, "noise"}})
                if (on)
                    list += (list.empty() ? "" : " ") + std::string(name);
            out += std::format("{:<16} {:<12} {:<12} {:<6} {}\n", d.name, mode ? mode->name : "?", corner ? corner->name : "?", is_active(d) ? "yes" : "no",
                               list);
        }
        for (const le::StaCornerId corner_id : root.search_sta_corner([](const le::Root &, le::StaCornerId, const le::StaCornerData &) { return true; }))
        {
            const le::StaCornerData &c = *root.get_sta_corner(corner_id);
            std::string libs;
            for (const std::string &name : c.library_names)
                libs += (libs.empty() ? "" : " ") + name;
            const Pvt p = pvt(c);
            out += std::format("corner {}: libraries {}; process {}, voltage {}, temperature {} C\n", c.name, libs.empty() ? "(all loaded)" : libs,
                               p.process, p.voltage ? std::format("{} V", *p.voltage) : std::string("the libraries'"), p.temperature);
        }
        return out;
    }

    namespace
    {
        std::optional<std::string> message(std::string_view id, const std::string &text) { return std::format("[{}] {}", id, text); }

        std::optional<std::string> check_scenario(const le::Root &root, const le::StaScenarioData &d)
        {
            if (!root.get_sta_mode(d.mode))
                return message("STA-SCN-001", std::format("scenario {} needs a mode that exists", d.name));
            if (!root.get_sta_corner(d.corner))
                return message("STA-SCN-001", std::format("scenario {} needs a corner that exists", d.name));
            return std::nullopt;
        }

        std::optional<std::string> check_corner(const le::StaCornerData &d)
        {
            if (d.process.value_or(0) < 0 || d.voltage.value_or(0) < 0)
                return message("STA-SCN-002", std::format("corner {}: process and voltage can't be negative", d.name));
            return std::nullopt;
        }

        template <typename T>
        void set(T &field, const std::optional<T> &change)
        {
            if (change)
                field = *change;
        }
    }

    void register_scenario_checks(le::ext::Registry &registry)
    {
        registry.add_create_check<le::StaScenarioData>(&check_scenario);
        registry.add_update_check<le::StaScenarioData, le::StaScenarioChanges>(
            [](const le::Root &root, const le::StaScenarioData &d, const le::StaScenarioChanges &x) {
                le::StaScenarioData n = d;
                set(n.mode, x.mode);
                set(n.corner, x.corner);
                return check_scenario(root, n);
            });
        registry.add_create_check<le::StaCornerData>([](const le::Root &, const le::StaCornerData &d) { return check_corner(d); });
        registry.add_update_check<le::StaCornerData, le::StaCornerChanges>([](const le::Root &, const le::StaCornerData &d, const le::StaCornerChanges &x) {
            le::StaCornerData n = d;
            if (x.process)
                n.process = x.process;
            if (x.voltage)
                n.voltage = x.voltage;
            return check_corner(n);
        });
        registry.add_create_check<le::StaSupplyVoltageData>([](const le::Root &, const le::StaSupplyVoltageData &d) -> std::optional<std::string> {
            if (d.voltage < 0)
                return message("STA-SCN-002", std::format("supply {}: the voltage can't be negative", d.name));
            return std::nullopt;
        });
        registry.add_update_check<le::StaSupplyVoltageData, le::StaSupplyVoltageChanges>(
            [](const le::Root &, const le::StaSupplyVoltageData &d, const le::StaSupplyVoltageChanges &x) -> std::optional<std::string> {
                if (x.voltage.value_or(d.voltage) < 0)
                    return message("STA-SCN-002", std::format("supply {}: the voltage can't be negative", d.name));
                return std::nullopt;
            });
        // A mode or corner a scenario uses stays.
        registry.add_delete_check<le::StaModeId>([](const le::Root &root, le::StaModeId id) -> std::optional<std::string> {
            std::optional<std::string> refusal;
            for (const le::StaScenarioId sid : scenarios(root))
            {
                const le::StaScenarioData &s = *root.get_sta_scenario(sid);
                if (!refusal && s.mode == id)
                    refusal = message("STA-SCN-003", std::format("scenario {} uses mode {}; delete or change it first", s.name, root.get_sta_mode(id)->name));
            }
            return refusal;
        });
        registry.add_delete_check<le::StaCornerId>([](const le::Root &root, le::StaCornerId id) -> std::optional<std::string> {
            std::optional<std::string> refusal;
            for (const le::StaScenarioId sid : scenarios(root))
            {
                const le::StaScenarioData &s = *root.get_sta_scenario(sid);
                if (!refusal && s.corner == id)
                    refusal = message("STA-SCN-003", std::format("scenario {} uses corner {}; delete or change it first", s.name, root.get_sta_corner(id)->name));
            }
            return refusal;
        });
    }
}
