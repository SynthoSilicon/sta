#pragma once
// sta_write_report_tables: a snapshot as Layout Engine's report tables, for
// its Reports panel and write_report_csv.

#include "util/error.hpp"

#include <le/extension.hpp>

#include <span>
#include <string>
#include <vector>

namespace sta::results
{
    /// @brief What the tables' `source` is.
    inline constexpr const char *report_source = "sta";

    /// @brief With sta_write_report_tables' arguments: a snapshot, or none for the newest.
    /// Replaces the tables made before, in one undo step, and gives the new ones.
    /// STA-RPT-008 when there is no snapshot, STA-RPT-009 when a table is
    /// refused: then nothing is changed. Takes its own view.
    Result<std::vector<le::ReportTableId>> write_report_tables(le::ext::ExtensionContext &ctx, std::span<const std::string> args);
}
