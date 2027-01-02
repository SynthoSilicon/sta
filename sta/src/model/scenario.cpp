#include "model/scenario.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"

#include <algorithm>
#include <cmath>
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
        return d;
    }

    std::optional<le::StaCornerId> find_corner(const le::Root &root, std::string_view name)
    {
        const le::StaCornerId id = root.get_sta_corner_by_name(std::string(name));
        return root.get_sta_corner(id) ? std::optional(id) : std::nullopt;
    }

    namespace
    {
        // Every RC corner's name, separated by spaces.
        std::string rc_corner_names(const le::Root &root)
        {
            std::string out;
            for (const le::RcCornerId id : root.get_rc_corner_ids())
                if (const le::RcCornerData *d = root.get_rc_corner(id))
                    out += (out.empty() ? "" : " ") + d->name;
            return out;
        }

        // The RC corner name a corner gives for early or late analysis: its
        // rc_corner, or else that side's own (an unset late one is the early one).
        const std::optional<std::string> &rc_corner_name(const le::StaCornerData &corner, bool late)
        {
            if (corner.rc_corner)
                return corner.rc_corner;
            return late && corner.rc_corner_late ? corner.rc_corner_late : corner.rc_corner_early;
        }
    }

    Result<std::optional<le::RcCornerId>> rc_corner(const le::Root &root, const le::StaCornerData &corner, bool late)
    {
        const std::optional<std::string> &name = rc_corner_name(corner, late);
        const auto &ids = root.get_rc_corner_ids();
        if (!name)
        {
            if (ids.empty())
                return std::optional<le::RcCornerId>{};
            if (ids.size() == 1)
                return std::optional(ids.front());
            // With only the late one named, the early one is what's missing.
            return fail("STA-SCN-010", std::format("corner {} doesn't set {}, and there are {} RC corners to choose from: {}", corner.name,
                                                   corner.rc_corner_late ? "rc_corner_early" : "rc_corner (or rc_corner_early and rc_corner_late)",
                                                   ids.size(), rc_corner_names(root)));
        }
        for (le::RcCornerId id : ids)
            if (const le::RcCornerData *d = root.get_rc_corner(id); d && d->name == *name)
                return std::optional(id);
        return fail("STA-SCN-008", std::format("corner {} names RC corner {}, which doesn't exist", corner.name, *name));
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
        return root.search_sta_scenario([](const le::Root &, le::StaScenarioId, const le::StaScenarioData &d) { return d.active; });
    }

    Result<std::vector<le::StaScenarioId>> timed_scenarios(const le::Root &root, const std::vector<std::string> &names)
    {
        std::vector<le::StaScenarioId> active = active_scenarios(root);
        if (names.empty())
        {
            if (active.empty())
                return fail("STA-SCN-009", "no scenario is active: use sta_use_scenarios");
            return active;
        }
        std::vector<le::StaScenarioId> out;
        for (const std::string &name : names)
        {
            constexpr std::string_view prefix = "sta_scenario:";
            const std::string_view plain = name.starts_with(prefix) ? std::string_view(name).substr(prefix.size()) : std::string_view(name);
            const auto id = find_scenario(root, plain);
            if (!id)
                return fail("STA-SCN-005", std::format("there is no scenario {}", plain));
            if (std::ranges::find(active, *id) == active.end())
                return fail("STA-SCN-009", std::format("scenario {} isn't active: use sta_use_scenarios", plain));
            if (std::ranges::find(out, *id) == out.end())
                out.push_back(*id);
        }
        return out;
    }

    Result<void> ensure_scenarios(le::ext::ExtensionContext &ctx, const std::string &label)
    {
        {
            const le::ext::ReadView view = ctx.read();
            if (!scenarios(view.root()).empty())
                return {};
        }
        le::ext::WriteView view = ctx.write(label);
        if (const auto made = ensure_scenarios(view); !made)
        {
            view.fail();
            return std::unexpected(made.error());
        }
        return {};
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

    Result<void> use_scenarios(le::ext::WriteView &view, const std::vector<std::string> &names)
    {
        for (const std::string &name : names)
            if (!find_scenario(view.root(), name))
                return fail("STA-SCN-005", std::format("there is no scenario {}", name));
        for (const le::StaScenarioId id : scenarios(view.root()))
        {
            const le::StaScenarioData &d = *view.root().get_sta_scenario(id);
            const bool active = std::ranges::find(names, d.name) != names.end();
            if (d.active == active)
                continue;
            le::StaScenarioChanges changes;
            changes.active = active;
            if (auto updated = view.update_sta_scenario(id, changes); !updated)
                return fail("STA-SCN-006", updated.error());
        }
        return {};
    }

    Result<std::vector<const le::liberty::CompiledLibrary *>> corner_libraries(const le::StaCornerData &corner,
                                                                           const le::liberty::CompiledLibraries &libraries, bool late)
    {
        const std::vector<std::string> &chosen = late ? corner.late_library_names : corner.early_library_names;
        const std::vector<std::string> &names = chosen.empty() ? corner.library_names : chosen;
        std::vector<const le::liberty::CompiledLibrary *> out;
        if (names.empty())
        {
            for (const auto &lib : libraries.libraries())
                out.push_back(lib.get());
            return out;
        }
        for (const std::string &name : names)
        {
            const le::liberty::CompiledLibrary *found = libraries.library(name);
            if (!found)
                return fail("STA-SCN-004", std::format("corner {}: library {} isn't loaded (read it with read_liberty)", corner.name, name));
            out.push_back(found);
        }
        return out;
    }

    namespace
    {
        // What rc_corner() gives, for the report.
        std::string describe_rc_corner(const le::Root &root, const le::StaCornerData &corner, bool late)
        {
            const std::optional<std::string> &name = rc_corner_name(corner, late);
            const auto found = rc_corner(root, corner, late);
            if (!found)
                return name ? *name + " (doesn't exist)" : std::format("ambiguous ({})", rc_corner_names(root));
            if (!*found)
                return "none";
            return name ? *name : root.get_rc_corner(**found)->name + " (the only one)";
        }
    }

    std::string show_scenarios(const le::Root &root)
    {
        std::string out = std::format("{:<16} {:<12} {:<12} {:<6} {}\n", "Scenario", "Mode", "Corner", "Active", "Analyses");
        for (const le::StaScenarioId id : scenarios(root))
        {
            const le::StaScenarioData &d = *root.get_sta_scenario(id);
            const auto *mode = root.get_sta_mode(d.mode);
            const auto *corner = root.get_sta_corner(d.corner);
            std::string list;
            for (const auto &[on, name] : {std::pair{d.setup, "setup"}, {d.hold, "hold"}, {d.drv, "drv"}, {d.crosstalk, "crosstalk"}, {d.noise, "noise"}})
                if (on)
                    list += (list.empty() ? "" : " ") + std::string(name);
            out += std::format("{:<16} {:<12} {:<12} {:<6} {}\n", d.name, mode ? mode->name : "?", corner ? corner->name : "?", d.active ? "yes" : "no",
                               list);
        }
        for (const le::StaCornerId corner_id : root.search_sta_corner([](const le::Root &, le::StaCornerId, const le::StaCornerData &) { return true; }))
        {
            const le::StaCornerData &c = *root.get_sta_corner(corner_id);
            std::string libs;
            for (const std::string &name : c.library_names)
                libs += (libs.empty() ? "" : " ") + name;
            out += std::format("corner {}: libraries {}; process {}, voltage {}, temperature {} C; RC corners early {}, late {}\n",
                               c.name, libs.empty() ? "(all loaded)" : libs, c.process, c.voltage ? std::format("{} V", *c.voltage) : std::string("the libraries'"), c.temperature,
                               describe_rc_corner(root, c, false), describe_rc_corner(root, c, true));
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
            if (d.process < 0 || d.voltage.value_or(0) < 0)
                return message("STA-SCN-002", std::format("corner {}: process and voltage can't be negative", d.name));
            if (d.rc_corner && (d.rc_corner_early || d.rc_corner_late))
                return message("STA-SCN-011", std::format("corner {}: rc_corner is for both early and late analysis, so it can't be set "
                                                          "with {}; unset one of them",
                                                          d.name, d.rc_corner_early ? "rc_corner_early" : "rc_corner_late"));
            return std::nullopt;
        }

        std::optional<std::string> check_variation(const le::StaCellVariationData &d)
        {
            if (!(d.ratio >= 0 && d.ratio <= 1))
                return message("STA-SCN-014", std::format("a cell variation's ratio is a fraction of the delay, from 0 to 1, not {:g}", d.ratio));
            for (const std::string &pattern : d.cells)
                if (pattern.empty())
                    return message("STA-SCN-014", "a cell variation's -cells has an empty name; leave -cells out for every cell");
            return std::nullopt;
        }

        std::optional<std::string> check_voltage_exception(const le::StaVoltageExceptionData &d)
        {
            if (d.cells.empty() && d.instances.empty())
                return message("STA-SCN-016", "a voltage exception needs the cells it is for: -cells, -instances or both");
            for (const std::string &pattern : d.cells)
                if (pattern.empty())
                    return message("STA-SCN-016", "a voltage exception's -cells has an empty name; for every cell, give *");
            return std::nullopt;
        }

        std::optional<std::string> check_depth_derate(const le::StaDepthDerateData &d)
        {
            const auto wrong = [](std::string why) { return message("STA-SCN-015", "a depth derate " + why); };
            if (d.early_late == le::StaEarlyLate::BOTH)
                return wrong("is for early or for late delays: give -early_late EARLY or LATE");
            for (const std::string &pattern : d.cells)
                if (pattern.empty())
                    return wrong("has an empty name in -cells; leave -cells out for every cell");
            if (d.kind == le::StaArcKind::NET && !d.cells.empty())
                return wrong("for nets can't name library cells");
            if (d.depths.empty() && d.distances.empty())
                return wrong("needs -depths, -distances or both");
            for (const auto &[axis, name] : {std::pair(&d.depths, "-depths"), std::pair(&d.distances, "-distances")})
                for (std::size_t i = 0; i < axis->size(); ++i)
                    if (!std::isfinite((*axis)[i]) || (*axis)[i] < 0 || (i && !((*axis)[i] > (*axis)[i - 1])))
                        return wrong(std::format("has {} that aren't from 0 up, each more than the one before", name));
            const std::size_t points = std::max<std::size_t>(d.depths.size(), 1) * std::max<std::size_t>(d.distances.size(), 1);
            if (d.values.size() != points)
                return wrong(std::format("needs {} values, for each depth one for each distance, not {}", points, d.values.size()));
            if (!std::ranges::all_of(d.values, [](double v) { return std::isfinite(v) && v > 0; }))
                return wrong("has a value that isn't more than 0");
            return std::nullopt;
        }

        std::optional<std::string> check_exclusion(const le::StaCrosstalkIgnoreData &d)
        {
            if (d.nets.empty() || d.neighbours.empty())
                return message("STA-SCN-012", "a crosstalk exclusion needs at least one net and one neighbour");
            return std::nullopt;
        }

        // An optional field after an update that may set or clear it.
        template <typename T>
        void set(std::optional<T> &field, const std::optional<T> &change, bool clear)
        {
            if (clear)
                field.reset();
            else if (change)
                field = change;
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
            set(n.process, x.process);
            set(n.voltage, x.voltage, x.clear_voltage);
            set(n.rc_corner, x.rc_corner, x.clear_rc_corner);
            set(n.rc_corner_early, x.rc_corner_early, x.clear_rc_corner_early);
            set(n.rc_corner_late, x.rc_corner_late, x.clear_rc_corner_late);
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
        registry.add_create_check<le::StaVoltageExceptionData>([](const le::Root &, const le::StaVoltageExceptionData &d) { return check_voltage_exception(d); });
        registry.add_update_check<le::StaVoltageExceptionData, le::StaVoltageExceptionChanges>(
            [](const le::Root &, const le::StaVoltageExceptionData &d, const le::StaVoltageExceptionChanges &x) {
                le::StaVoltageExceptionData n = d;
                set(n.cells, x.cells);
                set(n.instances, x.instances);
                return check_voltage_exception(n);
            });
        registry.add_create_check<le::StaCellVariationData>([](const le::Root &, const le::StaCellVariationData &d) { return check_variation(d); });
        registry.add_update_check<le::StaCellVariationData, le::StaCellVariationChanges>(
            [](const le::Root &, const le::StaCellVariationData &d, const le::StaCellVariationChanges &x) {
                le::StaCellVariationData n = d;
                set(n.cells, x.cells);
                set(n.ratio, x.ratio);
                return check_variation(n);
            });
        registry.add_create_check<le::StaDepthDerateData>([](const le::Root &, const le::StaDepthDerateData &d) { return check_depth_derate(d); });
        registry.add_update_check<le::StaDepthDerateData, le::StaDepthDerateChanges>(
            [](const le::Root &, const le::StaDepthDerateData &d, const le::StaDepthDerateChanges &x) {
                le::StaDepthDerateData n = d;
                set(n.cells, x.cells);
                set(n.kind, x.kind);
                set(n.early_late, x.early_late);
                set(n.depths, x.depths);
                set(n.distances, x.distances);
                set(n.values, x.values);
                return check_depth_derate(n);
            });
        registry.add_create_check<le::StaCrosstalkIgnoreData>([](const le::Root &, const le::StaCrosstalkIgnoreData &d) { return check_exclusion(d); });
        registry.add_update_check<le::StaCrosstalkIgnoreData, le::StaCrosstalkIgnoreChanges>(
            [](const le::Root &, const le::StaCrosstalkIgnoreData &d, const le::StaCrosstalkIgnoreChanges &x) {
                le::StaCrosstalkIgnoreData n = d;
                set(n.nets, x.nets);
                set(n.neighbours, x.neighbours);
                return check_exclusion(n);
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
