#include "upf/voltage_exceptions.hpp"

#include "upf/library_choice.hpp"
#include "util/match.hpp"

#include <algorithm>
#include <format>
#include <unordered_map>
#include <utility>

namespace sta::power
{
    namespace
    {
        // The leaf that an instance is, or else the block; none and none where it isn't in the design.
        std::pair<Index, Index> place(const netlist::FlatNetlist &netlist, const le::OccurrenceOf<le::InstanceId> &instance)
        {
            if (!instance.id.valid())
                return {none, none};
            if (const Index leaf = netlist.instance(instance); leaf != none)
                return {leaf, none};
            le::Occurrence inside = instance.occurrence;
            inside.path.push_back(instance.id);
            return {none, netlist.hier_instance(inside)};
        }
    }

    VoltageExceptions::VoltageExceptions(const le::Root &root, le::StaCornerId corner, const netlist::FlatNetlist &netlist, const netlist::LeafCells &cells, util::MessageLog *messages)
    {
        const auto ids = root.get_sta_corner_voltage_exceptions(corner);
        if (ids.empty())
            return;
        const std::string &name = root.get_sta_corner(corner)->name;
        const auto unused = [&](const std::string &what)
        {
            unused_.push_back(what);
            if (messages)
                messages->report("STA-UPF-028", util::Severity::warning, std::format("corner {}: a voltage exception's {}", name, what));
        };
        const auto &leaves = netlist.instances();
        std::vector<std::string> patterns;
        std::vector<bool> named; // leaves, by -instances; empty: none
        std::vector<bool> blocks(netlist.hier_instances().size());
        bool any_block = false;
        for (const le::StaVoltageExceptionId id : ids)
        {
            const le::StaVoltageExceptionData &d = *root.get_sta_voltage_exception(id);
            patterns.insert(patterns.end(), d.cells.begin(), d.cells.end());
            for (const auto &instance : d.instances)
            {
                const auto [leaf, block] = place(netlist, instance);
                if (leaf == none && block == none)
                {
                    const le::InstanceData *data = instance.id.valid() ? root.get_instance(instance.id) : nullptr;
                    unused(data ? std::format("instance {} isn't in the linked design", data->name) : std::string("instance is gone from the design"));
                    continue;
                }
                if (named.empty())
                    named.resize(leaves.size());
                if (leaf != none)
                    named[leaf] = true;
                else
                    any_block = blocks[block] = true;
            }
        }
        // A block comes after the one it is in.
        for (Index i = 1; any_block && i < blocks.size(); ++i)
            blocks[i] = blocks[i] || blocks[netlist.hier_instances()[i].parent];

        std::vector<bool> used(patterns.size());
        std::unordered_map<const le::liberty::CompiledCell *, bool> known;
        covered_.resize(leaves.size());
        for (Index i = 0; i < leaves.size(); ++i)
        {
            if (any_block && blocks[leaves[i].hier_parent])
                named[i] = true;
            bool match = false;
            if (const le::liberty::CompiledCell *cell = cells.leaves[i].cell; cell && !patterns.empty())
            {
                const auto [at, added] = known.try_emplace(cell, false);
                for (std::size_t p = 0; added && p < patterns.size(); ++p)
                    if (util::glob_match(patterns[p], cell->name))
                        at->second = used[p] = true;
                match = at->second;
            }
            covered_[i] = match || (!named.empty() && named[i]);
            any_ = any_ || covered_[i];
        }
        for (std::size_t p = 0; p < patterns.size(); ++p)
            if (!used[p])
                unused(std::format("-cells {} matches no library cell in the design", patterns[p]));
    }

    bool VoltageExceptions::cover(const le::Root &root, le::StaCornerId corner, const netlist::FlatNetlist &netlist, Index leaf, std::string_view cell)
    {
        for (const le::StaVoltageExceptionId id : root.get_sta_corner_voltage_exceptions(corner))
        {
            const le::StaVoltageExceptionData &d = *root.get_sta_voltage_exception(id);
            if (std::ranges::any_of(d.cells, [&](const std::string &pattern) { return util::glob_match(pattern, cell); }))
                return true;
            for (const auto &instance : d.instances)
            {
                const auto [one, block] = place(netlist, instance);
                if (one == leaf)
                    return true;
                for (Index above = netlist.instances()[leaf].hier_parent; block != none && above != none; above = netlist.hier_instances()[above].parent)
                    if (above == block)
                        return true;
            }
        }
        return false;
    }

    std::vector<OtherVoltage> other_voltages(const Supplies &supplies, std::span<const SupplyVoltage> volts, const graph::CornerBinding &binding, bool late)
    {
        std::vector<OtherVoltage> out;
        if (!binding.other_voltage)
            return out;
        for (const Index leaf : *binding.other_voltage)
        {
            const le::liberty::CompiledCell &own = *supplies.cells()->leaves[leaf].cell;
            for (std::size_t pg = 0; pg < own.pg_pins.size(); ++pg)
            {
                const Index supply = supplies.pg_supply(leaf, pg);
                const auto have = supply == none ? std::nullopt : volts[supply].volts[late];
                const auto theirs = characterized(*binding.cells[leaf], own.pg_pins[pg].name);
                if (have && theirs && !same_voltage(*have, *theirs))
                    out.push_back({.leaf = leaf, .library = binding.libraries[leaf], .pin = own.pg_pins[pg].name, .supply = supply, .volts = *have, .library_volts = *theirs});
            }
        }
        return out;
    }
}
