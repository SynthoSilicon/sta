#pragma once
// Corners and scenarios (plan §5.5, STA-040): StaCorner, StaSupplyVoltage and
// StaScenario objects. With no scenario defined, the `default` mode, corner
// and scenario are made on first use.

#include "liberty/compiled.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sta::model
{
    inline constexpr std::string_view default_corner_name = "default";
    inline constexpr std::string_view default_scenario_name = "default";

    /// @brief A corner's PVT. Fields left unset mean the default:
    /// process 1, temperature 25 C, voltage the libraries' own (nullopt).
    struct Pvt
    {
        double process = 1.0;
        double temperature = 25.0;
        std::optional<double> voltage;
    };
    Pvt pvt(const le::StaCornerData &corner);

    /// @brief A scenario's analyses.
    struct Analyses
    {
        bool setup = true, hold = true, drv = true, si = false, noise = false;
    };
    Analyses analyses(const le::StaScenarioData &scenario);
    /// @brief Whether a scenario is timed (unset: yes).
    inline bool is_active(const le::StaScenarioData &scenario) { return scenario.active.value_or(le::StaSwitch::ON) == le::StaSwitch::ON; }

    /// @brief A corner with every optional field unset.
    le::StaCornerData default_corner(std::string name);
    le::StaScenarioData default_scenario(std::string name, le::StaModeId mode, le::StaCornerId corner);
    std::optional<le::StaCornerId> find_corner(const le::Root &root, std::string_view name);
    std::optional<le::StaScenarioId> find_scenario(const le::Root &root, std::string_view name);
    /// @brief Every scenario, in creation order.
    std::vector<le::StaScenarioId> scenarios(const le::Root &root);
    /// @brief The active scenarios, in creation order.
    std::vector<le::StaScenarioId> active_scenarios(const le::Root &root);

    /// @brief The scenarios, making the `default` mode, corner and scenario
    /// when there is none (edits of `view`).
    Result<std::vector<le::StaScenarioId>> ensure_scenarios(le::ext::WriteView &view);

    /// @brief Makes exactly the named scenarios active (STA-SCN-005 for an unknown name).
    Result<void> set_active_scenarios(le::ext::WriteView &view, const std::vector<std::string> &names);

    /// @brief A corner's libraries for early or late analysis, in link order:
    /// its early/late names, else its library names, else every loaded
    /// library. STA-SCN-004 for a name that isn't loaded.
    Result<std::vector<const liberty::CompiledLibrary *>> corner_libraries(const le::StaCornerData &corner,
                                                                           const liberty::CompiledLibraries &libraries, bool late);

    /// @brief sta_report_scenarios's table.
    std::string report_scenarios(const le::Root &root);

    /// @brief Registers the corner, supply voltage and scenario checks, and
    /// the delete checks that keep a used mode or corner.
    void register_scenario_checks(le::ext::Registry &registry);
}
