#pragma once
// sta_report_lib (plan §5.1.8): a formatted summary of a loaded library.

#include <le/extension.hpp>

#include <string>

namespace sta::liberty
{
    struct LibraryReportOptions
    {
        /// @brief A glob of cell names to list, one row each; empty for none.
        std::string cells;
        /// @brief Also list the attributes STA doesn't model, with counts.
        bool unsupported = false;
    };

    /// @brief The summary: units, nominal conditions, thresholds, supplies,
    /// what it holds (cells, pins, arcs, tables, and its CCS, LVF, AOCV and
    /// noise data), what was skipped, and how many attributes STA doesn't
    /// model. Values are in SI units, named as they are printed.
    std::string report_library(const le::Root &root, le::StaLibraryId id, const LibraryReportOptions &options = {});
}
