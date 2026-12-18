#include "liberty/report.hpp"

#include "util/match.hpp"
#include "util/units.hpp"

#include <algorithm>
#include <format>
#include <vector>

namespace sta::liberty
{
    namespace
    {
        std::string number(double x) { return std::format("{:.6g}", x); }

        std::string join(const std::vector<std::string> &items)
        {
            std::string out;
            for (const std::string &item : items)
                out += (out.empty() ? "" : ", ") + item;
            return out.empty() ? "none" : out;
        }

        // What kind of cell it is, for its row.
        std::string kind(const le::StaLibCellData &cell)
        {
            std::vector<std::string> parts;
            if (cell.register_class != le::StaRegisterClass::NONE)
                parts.push_back(std::string(le::to_string(cell.register_class)));
            if (!cell.clock_gating.empty())
                parts.push_back("clock gate");
            if (cell.is_level_shifter)
                parts.push_back(cell.level_shifter_type == le::StaLevelShifterType::NONE
                                    ? "level shifter"
                                    : std::format("level shifter {}", le::to_string(cell.level_shifter_type)));
            if (cell.is_clock_isolation_cell)
                parts.push_back("clock isolation");
            else if (cell.is_isolation_cell)
                parts.push_back("isolation");
            if (cell.switch_cell_type != le::StaSwitchCellType::NONE)
                parts.push_back("switch");
            if (!cell.retention_cell.empty())
                parts.push_back("retention");
            if (cell.always_on)
                parts.push_back("always on");
            if (cell.dont_use)
                parts.push_back("dont_use");
            std::string out;
            for (const std::string &p : parts)
                out += (out.empty() ? "" : ", ") + p;
            return out;
        }
    }

    std::string report_library(const le::Root &root, le::StaLibraryId id, const LibraryReportOptions &options)
    {
        const le::StaLibraryData *lib = root.get_sta_library(id);
        if (!lib)
            return {};
        using util::Quantity;
        using util::format_unit;
        std::string out = std::format("Library {}\n", lib->name);
        auto row = [&](std::string_view label, const std::string &value) { out += std::format("  {:<14}{}\n", label, value); };
        row("file", lib->file);
        row("delay model", lib->delay_model.empty() ? "not given" : lib->delay_model);
        row("units", std::format("time {}, capacitance {}, voltage {}, current {}, resistance {}, power {}",
                                 format_unit(lib->time_unit, Quantity::time), format_unit(lib->capacitance_unit, Quantity::capacitance),
                                 format_unit(lib->voltage_unit, Quantity::voltage), format_unit(lib->current_unit, Quantity::current),
                                 format_unit(lib->resistance_unit, Quantity::resistance), format_unit(lib->power_unit, Quantity::power)));
        row("nominal", std::format("process {}, voltage {} V, temperature {} C", number(lib->nom_process), number(lib->nom_voltage),
                                   number(lib->nom_temperature)));
        row("thresholds", std::format("input {}/{} %, output {}/{} %, slew {}-{}/{}-{} % (rise/fall), slew derate {}",
                                      number(lib->input_threshold_pct_rise), number(lib->input_threshold_pct_fall),
                                      number(lib->output_threshold_pct_rise), number(lib->output_threshold_pct_fall),
                                      number(lib->slew_lower_threshold_pct_rise), number(lib->slew_upper_threshold_pct_rise),
                                      number(lib->slew_lower_threshold_pct_fall), number(lib->slew_upper_threshold_pct_fall),
                                      number(lib->slew_derate_from_library)));
        std::vector<std::string> supplies;
        for (le::StaLibVoltageId v : root.get_sta_library_voltages(id))
            if (const le::StaLibVoltageData *voltage = root.get_sta_lib_voltage(v))
                supplies.push_back(std::format("{} {} V", voltage->name, number(voltage->voltage)));
        row("supplies", join(supplies));

        // What it holds.
        std::size_t pins = 0, arcs = 0, tables = 0, ccs = 0, lvf = 0, noise_tables = 0, stages = 0;
        auto count_table = [&](le::StaLibTableId t)
        {
            const le::StaLibTableData *table = root.get_sta_lib_table(t);
            if (!table)
                return;
            ++tables;
            using K = le::StaTableKind;
            if (table->kind == K::OUTPUT_CURRENT_RISE || table->kind == K::OUTPUT_CURRENT_FALL ||
                (table->kind >= K::RECEIVER_CAPACITANCE1_RISE && table->kind <= K::RECEIVER_CAPACITANCE2_FALL))
                ++ccs;
            else if (table->statistic != le::StaTableStatistic::NOMINAL)
                ++lvf;
            else if (table->kind >= K::DC_CURRENT)
                ++noise_tables;
        };
        auto count_stages = [&](const auto &stage_ids)
        {
            for (le::StaLibCcsnStageId s : stage_ids)
            {
                ++stages;
                for (le::StaLibTableId t : root.get_sta_lib_ccsn_stage_tables(s))
                    count_table(t);
            }
        };
        std::size_t derates = root.get_sta_library_ocv_derates(id).size();
        const auto &cell_ids = root.get_sta_library_cells(id);
        for (le::StaLibCellId c : cell_ids)
        {
            derates += root.get_sta_lib_cell_ocv_derates(c).size();
            for (le::StaLibPinId p : root.get_sta_lib_cell_pins(c))
            {
                ++pins;
                for (le::StaLibTableId t : root.get_sta_lib_pin_tables(p))
                    count_table(t);
                count_stages(root.get_sta_lib_pin_ccsn_stages(p));
            }
            for (le::StaLibArcId a : root.get_sta_lib_cell_arcs(c))
            {
                ++arcs;
                for (le::StaLibTableId t : root.get_sta_lib_arc_tables(a))
                    count_table(t);
                count_stages(root.get_sta_lib_arc_ccsn_stages(a));
            }
        }
        row("cells", std::format("{} ({} pins, {} arcs, {} tables)", cell_ids.size(), pins, arcs, tables));
        std::vector<std::string> data;
        if (ccs || !root.get_sta_library_driver_waveforms(id).empty())
            data.push_back(std::format("CCS ({} tables, {} driver waveforms)", ccs, root.get_sta_library_driver_waveforms(id).size()));
        if (lvf)
            data.push_back(std::format("LVF ({} tables)", lvf));
        if (derates)
            data.push_back(std::format("AOCV ({} ocv_derate groups)", derates));
        if (stages || noise_tables)
            data.push_back(std::format("noise ({} CCS noise stages, {} tables)", stages, noise_tables));
        row("data", join(data));
        row("skipped", join(lib->skipped));
        std::size_t unsupported = 0;
        for (int n : lib->unsupported_counts)
            unsupported += static_cast<std::size_t>(n);
        row("unsupported", unsupported == 0 ? "none"
                                            : std::format("{} attributes of {} kinds{}", unsupported, lib->unsupported_attributes.size(),
                                                          options.unsupported ? "" : " (-unsupported lists them)"));

        if (!options.cells.empty())
        {
            std::vector<const le::StaLibCellData *> cells;
            std::vector<le::StaLibCellId> ids;
            for (le::StaLibCellId c : cell_ids)
                if (const le::StaLibCellData *cell = root.get_sta_lib_cell(c); cell && util::glob_match(options.cells, cell->name))
                    cells.push_back(cell), ids.push_back(c);
            out += std::format("\n{:<20} {:>10} {:>5} {:>5}  {}\n", "Cell", "Area", "Pins", "Arcs", "Kind");
            for (std::size_t i = 0; i < cells.size(); ++i)
                out += std::format("{:<20} {:>10} {:>5} {:>5}  {}\n", cells[i]->name, number(cells[i]->area),
                                   root.get_sta_lib_cell_pins(ids[i]).size(), root.get_sta_lib_cell_arcs(ids[i]).size(), kind(*cells[i]));
            if (cells.empty())
                out += std::format("(no cell matches {})\n", options.cells);
        }
        if (options.unsupported && !lib->unsupported_attributes.empty())
        {
            std::vector<std::pair<std::string, int>> rows;
            for (std::size_t i = 0; i < lib->unsupported_attributes.size(); ++i)
                rows.emplace_back(lib->unsupported_attributes[i], i < lib->unsupported_counts.size() ? lib->unsupported_counts[i] : 0);
            std::ranges::sort(rows);
            out += std::format("\n{:<48} {:>7}\n", "Unsupported attribute", "Count");
            for (const auto &[name, count] : rows)
                out += std::format("{:<48} {:>7}\n", name, count);
        }
        return out;
    }
}
