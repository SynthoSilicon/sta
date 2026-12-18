#include "liberty/compiled.hpp"

#include "util/interpolate.hpp"

#include <algorithm>
#include <span>

namespace sta::liberty
{
    CompiledTable::CompiledTable(const le::StaLibTableData &data)
        : kind_(data.kind), variables_{data.variable_1, data.variable_2, data.variable_3},
          index_{data.index_1, data.index_2, data.index_3}, values_(data.values), name_(data.name), when_(data.when),
          reference_times_(data.reference_times), offsets_(data.vector_offsets), times_(data.times), currents_(data.currents)
    {
        while (dims_ < 3 && variables_[dims_] != le::StaTableVariable::NONE)
            ++dims_;
    }

    CcsVector CompiledTable::vector(std::size_t i, std::size_t j) const
    {
        const std::size_t n1 = index_[0].size();
        const std::size_t n2 = std::max<std::size_t>(index_[1].size(), 1);
        if (!is_ccs() || i >= n1 || j >= n2)
            return {};
        const std::size_t point = i * n2 + j;
        if (point + 1 >= offsets_.size())
            return {};
        const std::size_t begin = offsets_[point], end = offsets_[point + 1];
        return CcsVector{reference_times_[point], std::span<const double>(times_.begin() + begin, times_.begin() + end),
                         std::span<const double>(currents_.begin() + begin, currents_.begin() + end)};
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

    const CompiledTable *CompiledArc::table(le::StaTableKind kind) const
    {
        for (const CompiledTable &t : tables)
            if (t.kind() == kind)
                return &t;
        return nullptr;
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
                CompiledArc compiled{arc_id, pin_of(arc->from_pin), pin_of(arc->to_pin), arc->timing_type, arc->timing_sense, {}};
                for (le::StaLibTableId table_id : root.get_sta_lib_arc_tables(arc_id))
                    if (const le::StaLibTableData *table = root.get_sta_lib_table(table_id))
                        compiled.tables.emplace_back(*table);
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
