#pragma once
// Corners and scenarios (plan §5.5, STA-040): StaCorner, StaSupplyVoltage and
// StaScenario objects. With no scenario defined, the `default` mode, corner
// and scenario are made on first use.

#include <le/liberty.hpp>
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

    /// @brief A corner or scenario with schema_ext.py's defaults (the
    /// generated data structs' initializers).
    le::StaCornerData default_corner(std::string name);
    le::StaScenarioData default_scenario(std::string name, le::StaModeId mode, le::StaCornerId corner);
    std::optional<le::StaCornerId> find_corner(const le::Root &root, std::string_view name);
    std::optional<le::StaScenarioId> find_scenario(const le::Root &root, std::string_view name);
    /// @brief Every scenario, in creation order.
    std::vector<le::StaScenarioId> scenarios(const le::Root &root);
    /// @brief The active scenarios, in creation order.
    std::vector<le::StaScenarioId> active_scenarios(const le::Root &root);

    /// @brief The scenarios to time or report: the active ones, or those named
    /// (names or sta_scenario tokens), which must be active. STA-SCN-009 when
    /// none is, or one isn't; STA-SCN-005 for an unknown name.
    Result<std::vector<le::StaScenarioId>> timed_scenarios(const le::Root &root, const std::vector<std::string> &names);

    /// @brief The scenarios, making the `default` mode, corner and scenario
    /// when there is none (edits of `view`).
    Result<std::vector<le::StaScenarioId>> ensure_scenarios(le::ext::WriteView &view);
    /// @brief The same with views of its own, and an undo step named `label` if it makes them.
    Result<void> ensure_scenarios(le::ext::ExtensionContext &ctx, const std::string &label);

    /// @brief Makes exactly the named scenarios active (STA-SCN-005 for an unknown name).
    Result<void> use_scenarios(le::ext::WriteView &view, const std::vector<std::string> &names);

    /// @brief A corner's libraries for early or late analysis, in link order:
    /// its early/late names, else its library names, else every loaded
    /// library. STA-SCN-004 for a name that isn't loaded.
    Result<std::vector<const le::liberty::CompiledLibrary *>> corner_libraries(const le::StaCornerData &corner,
                                                                           const le::liberty::CompiledLibraries &libraries, bool late);

    /// @brief A corner's RC corner for early or late analysis: the one its
    /// rc_corner names, or its rc_corner_early (for late, rc_corner_late, else
    /// rc_corner_early), else the only RcCorner. Empty when there are none;
    /// STA-SCN-010 when it names none of several, STA-SCN-008 when it names one
    /// that doesn't exist.
    Result<std::optional<le::RcCornerId>> rc_corner(const le::Root &root, const le::StaCornerData &corner, bool late);

    /// @brief sta_show_scenarios's table.
    std::string show_scenarios(const le::Root &root);

    /// @brief Registers the corner, supply voltage and scenario checks, and
    /// the delete checks that keep a used mode or corner.
    void register_scenario_checks(le::ext::Registry &registry);
}
