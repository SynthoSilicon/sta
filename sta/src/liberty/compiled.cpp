#include "liberty/compiled.hpp"

#include "util/interpolate.hpp"

#include <algorithm>
#include <span>

namespace sta::liberty
{
    CompiledTable::CompiledTable(const le::StaLibTableData &data)
        : kind_(data.kind), statistic_(data.statistic), sigma_type_(data.sigma_type), rf_type_(data.rf_type), derate_type_(data.derate_type),
          path_type_(data.path_type), variables_{data.variable_1, data.variable_2, data.variable_3},
          index_{data.index_1, data.index_2, data.index_3}, values_(data.values), name_(data.name), when_(data.when),
          reference_times_(data.reference_times), offsets_(data.vector_offsets), times_(data.times), currents_(data.currents),
          voltages_(data.voltages)
    {
        while (dims_ < 3 && variables_[dims_] != le::StaTableVariable::NONE)
            ++dims_;
    }

    CcsVector CompiledTable::vector(std::size_t i, std::size_t j, std::size_t k) const
    {
        const std::size_t n1 = index_[0].size();
        const std::size_t n2 = std::max<std::size_t>(index_[1].size(), 1);
        const std::size_t n3 = std::max<std::size_t>(index_[2].size(), 1);
        if (!is_ccs() || i >= n1 || j >= n2 || k >= n3)
            return {};
        const std::size_t point = (i * n2 + j) * n3 + k;
        if (point + 1 >= offsets_.size())
            return {};
        const std::size_t begin = offsets_[point], end = offsets_[point + 1];
        CcsVector v;
        v.reference_time = point < reference_times_.size() ? reference_times_[point] : 0.0;
        v.times = std::span<const double>(times_.begin() + begin, times_.begin() + end);
        if (!currents_.empty())
            v.currents = std::span<const double>(currents_.begin() + begin, currents_.begin() + end);
        else if (!voltages_.empty())
            v.voltages = std::span<const double>(voltages_.begin() + begin, voltages_.begin() + end);
        return v;
    }

    double CompiledTable::lookup(const TableArgs &args) const
    {
        auto arg = [&](le::StaTableVariable variable)
        {
            using V = le::StaTableVariable;
            switch (variable)
            {
            case V::INPUT_NET_TRANSITION:
            case V::INPUT_TRANSITION_TIME:
                return args.input_transition;
            case V::TOTAL_OUTPUT_NET_CAPACITANCE:
                return args.output_load;
            case V::RELATED_PIN_TRANSITION:
                return args.related_transition;
            case V::CONSTRAINED_PIN_TRANSITION:
                return args.constrained_transition;
            case V::RELATED_OUT_TOTAL_OUTPUT_NET_CAPACITANCE:
                return args.related_output_load;
            case V::NORMALIZED_VOLTAGE:
                return args.normalized_voltage;
            case V::PATH_DEPTH:
                return args.path_depth;
            case V::PATH_DISTANCE:
                return args.path_distance;
            case V::INPUT_VOLTAGE:
                return args.input_voltage;
            case V::OUTPUT_VOLTAGE:
            case V::IV_OUTPUT_VOLTAGE:
                return args.output_voltage;
            case V::INPUT_NOISE_WIDTH:
                return args.input_noise_width;
            case V::INPUT_NOISE_HEIGHT:
                return args.input_noise_height;
            default:
                return 0.0;
            }
        };
        if (is_ccs())
            return 0.0;
        const std::span<const double> values(values_.begin(), values_.end());
        auto axis = [&](std::size_t i) { return std::span<const double>(index_[i].begin(), index_[i].end()); };
        switch (dims_)
        {
        case 0:
            return values.empty() ? 0.0 : values[0];
        case 1:
            return util::interpolate(axis(0), values, arg(variables_[0]));
        case 2:
            return util::interpolate(axis(0), axis(1), values, arg(variables_[0]), arg(variables_[1]));
        default:
            return util::interpolate(axis(0), axis(1), axis(2), values, arg(variables_[0]), arg(variables_[1]),
                                     arg(variables_[2]));
        }
    }

    double CompiledTable::lookup_clamped(TableArgs args) const
    {
        auto clamp = [&](le::StaTableVariable variable, double &value)
        {
            for (std::size_t i = 0; i < dims_; ++i)
                if (variables_[i] == variable && !index_[i].empty())
                    value = std::clamp(value, index_[i][0], index_[i][index_[i].size() - 1]);
        };
        using V = le::StaTableVariable;
        clamp(V::PATH_DEPTH, args.path_depth);
        clamp(V::PATH_DISTANCE, args.path_distance);
        clamp(V::INPUT_NET_TRANSITION, args.input_transition);
        clamp(V::TOTAL_OUTPUT_NET_CAPACITANCE, args.output_load);
        return lookup(args);
    }

    const CompiledTable *CompiledArc::table(le::StaTableKind kind) const
    {
        for (const CompiledTable &t : tables)
            if (t.kind() == kind && t.statistic() == le::StaTableStatistic::NOMINAL)
                return &t;
        return nullptr;
    }

    const CompiledTable *CompiledArc::variation(le::StaTableKind kind, le::StaTableStatistic statistic, bool late) const
    {
        const le::StaSigmaType wanted = late ? le::StaSigmaType::LATE : le::StaSigmaType::EARLY;
        const CompiledTable *both = nullptr;
        for (const CompiledTable &t : tables)
            if (t.kind() == kind && t.statistic() == statistic)
            {
                if (t.sigma_type() == wanted)
                    return &t;
                if (t.sigma_type() == le::StaSigmaType::EARLY_AND_LATE)
                    both = &t;
            }
        return both;
    }

    std::optional<double> CompiledOcvDerate::factor(bool rise, bool late, bool clock, double depth, double distance) const
    {
        const CompiledTable *best = nullptr;
        int best_score = -1;
        for (const CompiledTable &t : tables)
        {
            if ((t.derate_type() == le::StaOcvDerateType::LATE) != late)
                continue;
            const bool rf_exact = t.rf_type() == (rise ? le::StaOcvRfType::RISE : le::StaOcvRfType::FALL);
            if (!rf_exact && t.rf_type() != le::StaOcvRfType::RISE_AND_FALL)
                continue;
            const bool path_exact = t.path_type() == (clock ? le::StaOcvPathType::CLOCK : le::StaOcvPathType::DATA);
            if (!path_exact && t.path_type() != le::StaOcvPathType::CLOCK_AND_DATA)
                continue;
            const int score = 2 * rf_exact + path_exact;
            if (score > best_score)
                best = &t, best_score = score;
        }
        if (!best)
            return std::nullopt;
        TableArgs args;
        args.path_depth = depth;
        args.path_distance = distance;
        return best->lookup_clamped(args);
    }

    const CompiledTable *CompiledCcsnStage::table(le::StaTableKind kind) const
    {
        for (const CompiledTable &t : tables)
            if (t.kind() == kind)
                return &t;
        return nullptr;
    }

    const CompiledCcsnStage *CompiledPin::ccb(std::string_view name) const
    {
        for (const CompiledCcsnStage &stage : ccsn_stages)
            if ((stage.kind == le::StaCcsnStageKind::INPUT_CCB || stage.kind == le::StaCcsnStageKind::OUTPUT_CCB) && stage.name == name)
                return &stage;
        return nullptr;
    }

    namespace
    {
        CompiledCcsnStage compile_stage(const le::Root &root, le::StaLibCcsnStageId id, const le::StaLibCcsnStageData &data)
        {
            CompiledCcsnStage stage{data.kind,
                                    data.name,
                                    data.is_needed,
                                    data.is_inverting,
                                    data.is_pass_gate,
                                    data.stage_type,
                                    data.miller_cap_rise,
                                    data.miller_cap_fall,
                                    data.when,
                                    {}};
            for (le::StaLibTableId table_id : root.get_sta_lib_ccsn_stage_tables(id))
                if (const le::StaLibTableData *table = root.get_sta_lib_table(table_id))
                    stage.tables.emplace_back(*table);
            return stage;
        }

        std::optional<HyperbolicNoise> hyperbolic(const std::vector<double> &coefficients)
        {
            if (coefficients.size() != 3)
                return std::nullopt;
            return HyperbolicNoise{coefficients[0], coefficients[1], coefficients[2]};
        }
    }

    std::optional<double> CompiledCell::rail_voltage(const CompiledPin &pin, bool power) const
    {
        const int index = power ? pin.power_pin : pin.ground_pin;
        if (index < 0 || static_cast<std::size_t>(index) >= pg_pins.size())
            return std::nullopt;
        return pg_pins[index].voltage;
    }

    std::optional<double> CompiledLibrary::voltage(std::string_view name) const
    {
        auto it = voltages_.find(std::string(name));
        return it == voltages_.end() ? std::nullopt : std::optional<double>(it->second);
    }

    int CompiledCell::pin(std::string_view name) const
    {
        auto it = pin_index_.find(std::string(name));
        return it == pin_index_.end() ? -1 : it->second;
    }

    std::shared_ptr<const CompiledLibrary> CompiledLibrary::compile(const le::Root &root, le::StaLibraryId id)
    {
        const le::StaLibraryData *data = root.get_sta_library(id);
        if (!data)
            return nullptr;
        auto library = std::make_shared<CompiledLibrary>();
        library->id_ = id;
        library->name_ = data->name;
        library->data_ = *data;
        for (le::StaLibVoltageId voltage_id : root.get_sta_library_voltages(id))
            if (const le::StaLibVoltageData *v = root.get_sta_lib_voltage(voltage_id))
                library->voltages_[v->name] = v->voltage;
        // ocv_derate groups: the library's first, then each cell's.
        std::unordered_map<std::string, int> library_derates;
        auto add_derate = [&](le::StaLibOcvDerateId derate_id)
        {
            const le::StaLibOcvDerateData *derate = root.get_sta_lib_ocv_derate(derate_id);
            if (!derate)
                return -1;
            CompiledOcvDerate compiled{derate->name, {}};
            for (le::StaLibTableId table_id : root.get_sta_lib_ocv_derate_tables(derate_id))
                if (const le::StaLibTableData *table = root.get_sta_lib_table(table_id))
                    compiled.tables.emplace_back(*table);
            library->ocv_derates_.push_back(std::move(compiled));
            return static_cast<int>(library->ocv_derates_.size()) - 1;
        };
        for (le::StaLibOcvDerateId derate_id : root.get_sta_library_ocv_derates(id))
            if (int index = add_derate(derate_id); index >= 0)
                library_derates[library->ocv_derates_[index].name] = index;
        std::unordered_map<std::string, int> waveform_index;
        for (le::StaLibTableId table_id : root.get_sta_library_driver_waveforms(id))
            if (const le::StaLibTableData *table = root.get_sta_lib_table(table_id))
            {
                waveform_index[table->name] = static_cast<int>(library->driver_waveforms_.size());
                library->driver_waveforms_.emplace_back(*table);
            }
        auto waveform = [&](const std::string &name)
        {
            auto it = waveform_index.find(name);
            return name.empty() || it == waveform_index.end() ? -1 : it->second;
        };
        const auto &cell_ids = root.get_sta_library_cells(id);
        library->cells_.reserve(cell_ids.size());
        for (le::StaLibCellId cell_id : cell_ids)
        {
            const le::StaLibCellData *cell_data = root.get_sta_lib_cell(cell_id);
            if (!cell_data)
                continue;
            CompiledCell cell;
            cell.id = cell_id;
            cell.name = cell_data->name;
            cell.area = cell_data->area;
            cell.dont_use = cell_data->dont_use;
            cell.register_class = cell_data->register_class;
            cell.is_clock_gate = !cell_data->clock_gating.empty();
            cell.is_level_shifter = cell_data->is_level_shifter;
            cell.level_shifter_type = cell_data->level_shifter_type;
            cell.is_isolation_cell = cell_data->is_isolation_cell;
            cell.is_clock_isolation_cell = cell_data->is_clock_isolation_cell;
            cell.always_on = cell_data->always_on;
            cell.switch_cell_type = cell_data->switch_cell_type;
            cell.is_retention_cell = !cell_data->retention_cell.empty();
            std::unordered_map<std::uint64_t, int> pg_by_id;
            auto pg_key = [](le::StaLibPgPinId pg) { return (std::uint64_t(pg.index) << 32) | pg.generation; };
            for (le::StaLibPgPinId pg_id : root.get_sta_lib_cell_pg_pins(cell_id))
                if (const le::StaLibPgPinData *pg = root.get_sta_lib_pg_pin(pg_id))
                {
                    pg_by_id[pg_key(pg_id)] = static_cast<int>(cell.pg_pins.size());
                    cell.pg_pins.push_back(CompiledPgPin{pg_id, pg->name, pg->pg_type, pg->voltage_name, pg->voltage});
                }
            auto pg_of = [&](le::StaLibPgPinId pg)
            {
                if (!pg.valid())
                    return -1;
                auto it = pg_by_id.find(pg_key(pg));
                return it == pg_by_id.end() ? -1 : it->second;
            };
            {
                // A cell's group names one of its own groups, else one of
                // the library's; no name means the library's default.
                std::unordered_map<std::string, int> own;
                for (le::StaLibOcvDerateId derate_id : root.get_sta_lib_cell_ocv_derates(cell_id))
                    if (int index = add_derate(derate_id); index >= 0)
                        own[library->ocv_derates_[index].name] = index;
                auto group = [&](const std::string &name, const std::string &fallback)
                {
                    const std::string &wanted = name.empty() ? fallback : name;
                    if (wanted.empty())
                        return -1;
                    if (!name.empty())
                        if (auto it = own.find(wanted); it != own.end())
                            return it->second;
                    auto it = library_derates.find(wanted);
                    return it == library_derates.end() ? -1 : it->second;
                };
                cell.ocv_derate = group(cell_data->ocv_derate_group, data->default_ocv_derate_group);
                cell.ocv_derate_distance = group(cell_data->ocv_derate_distance_group, data->default_ocv_derate_distance_group);
            }
            std::unordered_map<std::uint64_t, int> by_id;
            auto key = [](le::StaLibPinId pin) { return (std::uint64_t(pin.index) << 32) | pin.generation; };
            for (le::StaLibPinId pin_id : root.get_sta_lib_cell_pins(cell_id))
            {
                const le::StaLibPinData *pin = root.get_sta_lib_pin(pin_id);
                if (!pin)
                    continue;
                const int index = static_cast<int>(cell.pins.size());
                CompiledPin compiled{pin_id,
                                     pin->name,
                                     pin->direction,
                                     pin->rise_capacitance,
                                     pin->fall_capacitance,
                                     pin->max_capacitance,
                                     pin->max_transition,
                                     pin->max_fanout,
                                     pin->is_clock,
                                     {},
                                     {},
                                     {},
                                     {},
                                     waveform(pin->driver_waveform_rise.empty() ? pin->driver_waveform : pin->driver_waveform_rise),
                                     waveform(pin->driver_waveform_fall.empty() ? pin->driver_waveform : pin->driver_waveform_fall)};
                for (le::StaLibTableId table_id : root.get_sta_lib_pin_tables(pin_id))
                    if (const le::StaLibTableData *table = root.get_sta_lib_table(table_id))
                        compiled.receiver_tables.emplace_back(*table);
                compiled.power_pin = pg_of(pin->power_pin);
                compiled.ground_pin = pg_of(pin->ground_pin);
                compiled.input_signal_level = pin->input_signal_level;
                compiled.output_signal_level = pin->output_signal_level;
                compiled.level_shifter_data_pin = pin->level_shifter_data_pin;
                compiled.level_shifter_enable_pin = pin->level_shifter_enable_pin;
                compiled.isolation_cell_data_pin = pin->isolation_cell_data_pin;
                compiled.isolation_cell_enable_pin = pin->isolation_cell_enable_pin;
                compiled.switch_pin = pin->switch_pin;
                compiled.always_on = pin->always_on;
                for (le::StaLibCcsnStageId stage_id : root.get_sta_lib_pin_ccsn_stages(pin_id))
                    if (const le::StaLibCcsnStageData *stage = root.get_sta_lib_ccsn_stage(stage_id))
                        compiled.ccsn_stages.push_back(compile_stage(root, stage_id, *stage));
                compiled.hyperbolic_noise = {hyperbolic(pin->hyperbolic_noise_high), hyperbolic(pin->hyperbolic_noise_low),
                                             hyperbolic(pin->hyperbolic_noise_above_high), hyperbolic(pin->hyperbolic_noise_below_low)};
                // The builder checked every expression, so these parse.
                if (!pin->function.empty())
                    if (auto f = Function::parse(pin->function))
                    {
                        if (f->variables().size() <= truth_table_variables)
                            if (auto table = TruthTable::of(*f))
                                compiled.truth_table = std::make_shared<const TruthTable>(std::move(*table));
                        compiled.function = std::make_shared<const Function>(std::move(*f));
                    }
                if (!pin->three_state.empty())
                    if (auto f = Function::parse(pin->three_state))
                        compiled.three_state = std::make_shared<const Function>(std::move(*f));
                cell.pins.push_back(std::move(compiled));
                cell.pin_index_[pin->name] = index;
                by_id[key(pin_id)] = index;
            }
            auto pin_of = [&](le::StaLibPinId pin)
            {
                auto it = by_id.find(key(pin));
                return it == by_id.end() ? -1 : it->second;
            };
            for (le::StaLibArcId arc_id : root.get_sta_lib_cell_arcs(cell_id))
            {
                const le::StaLibArcData *arc = root.get_sta_lib_arc(arc_id);
                if (!arc)
                    continue;
                CompiledArc compiled{arc_id,
                                     pin_of(arc->from_pin),
                                     pin_of(arc->to_pin),
                                     arc->timing_type,
                                     arc->timing_sense,
                                     arc->ocv_arc_depth.value_or(cell_data->ocv_arc_depth.value_or(data->ocv_arc_depth)),
                                     {}};
                for (le::StaLibTableId table_id : root.get_sta_lib_arc_tables(arc_id))
                    if (const le::StaLibTableData *table = root.get_sta_lib_table(table_id))
                        compiled.tables.emplace_back(*table);
                for (le::StaLibCcsnStageId stage_id : root.get_sta_lib_arc_ccsn_stages(arc_id))
                    if (const le::StaLibCcsnStageData *stage = root.get_sta_lib_ccsn_stage(stage_id))
                        compiled.ccsn_stages.push_back(compile_stage(root, stage_id, *stage));
                compiled.steady_state_resistance = {arc->steady_state_resistance_high, arc->steady_state_resistance_low,
                                                    arc->steady_state_resistance_above_high, arc->steady_state_resistance_below_low};
                compiled.tied_off = arc->tied_off;
                compiled.active_input_ccbs = arc->active_input_ccbs;
                compiled.active_output_ccbs = arc->active_output_ccbs;
                compiled.propagating_ccbs = arc->propagating_ccbs;
                compiled.when = arc->when;
                cell.arcs.push_back(std::move(compiled));
            }
            library->cell_index_[cell.name] = static_cast<int>(library->cells_.size());
            library->cells_.push_back(std::move(cell));
        }
        return library;
    }

    const CompiledTable *CompiledLibrary::driver_waveform(int index) const
    {
        if (index >= 0)
            return static_cast<std::size_t>(index) < driver_waveforms_.size() ? &driver_waveforms_[index] : nullptr;
        for (const CompiledTable &table : driver_waveforms_)
            if (table.name().empty())
                return &table;
        return nullptr;
    }

    const CompiledCell *CompiledLibrary::cell(std::string_view name) const
    {
        auto it = cell_index_.find(std::string(name));
        return it == cell_index_.end() ? nullptr : &cells_[it->second];
    }

    std::shared_ptr<const CompiledLibraries> CompiledLibraries::compile(const le::Root &root, const CompiledLibraries *previous,
                                                                         bool everything)
    {
        auto compiled = std::make_shared<CompiledLibraries>();
        for (le::StaLibraryId id : root.get_sta_library_ids())
        {
            std::shared_ptr<const CompiledLibrary> library;
            if (previous && !everything)
                for (const auto &old : previous->libraries_)
                    if (old->id().index == id.index && old->id().generation == id.generation)
                        library = old;
            if (!library)
                library = CompiledLibrary::compile(root, id);
            if (library)
                compiled->libraries_.push_back(std::move(library));
        }
        return compiled;
    }

    const CompiledLibrary *CompiledLibraries::library(std::string_view name) const
    {
        for (const auto &library : libraries_)
            if (library->name() == name)
                return library.get();
        return nullptr;
    }
}
