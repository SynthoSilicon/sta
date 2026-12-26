#pragma once
// Modes (plan §5.4, §5.5): StaMode objects, each holding one SDC setup.
// sta_read_sdc makes the `default` mode when it's needed.

#include "util/error.hpp"
#include "util/units.hpp"

#include <le/extension.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace sta::model
{
    inline constexpr std::string_view default_mode_name = "default";
    /// @brief The hierarchy separators SDC allows (set_hierarchy_separator).
    inline constexpr std::string_view hierarchy_separators = "/@^#.|";

    /// @brief A mode with every field at its default (schema_ext.py's).
    le::StaModeData default_mode(std::string name);
    std::optional<le::StaModeId> find_mode(const le::Root &root, std::string_view name);
    /// @brief The mode of that name, made with the defaults if missing (one edit of `view`).
    Result<le::StaModeId> ensure_mode(le::ext::WriteView &view, std::string_view name);
    /// @brief The units a mode's SDC values are in (set_units).
    util::UserUnits mode_units(const le::StaModeData &mode);
    /// @brief The SI value of the unit reports show times, capacitances, ... of
    /// a mode in: its set_units, where that gave another than the default (ns,
    /// pF, kohm, V, mA, mW); else the session's (Layout Engine's set_user_units).
    double shown_unit(util::Quantity quantity, const le::StaModeData &mode, const le::UserUnits &session);
    /// @brief Why a mode's fields are invalid, if they are (STA-SDC-012, -013).
    std::optional<Error> check_mode(const le::StaModeData &mode);
    /// @brief Registers StaMode's create and update checks.
    void register_mode_checks(le::ext::Registry &registry);
}
