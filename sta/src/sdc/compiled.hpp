#pragma once
// A mode's constraints compiled for propagation (plan §5.4.4, STA-036): each
// constraint object's occurrence references resolved to flat netlist indices,
// and the clock table. Built from the objects, patched from the listener's
// change entries, rebuilt when the netlist is another.

#include "netlist/flat_netlist.hpp"

#include <le/extension.hpp>

#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace sta::sdc
{
    /// @brief One set of objects, resolved.
    struct CompiledTargets
    {
        std::vector<netlist::Index> pins;       ///< flat pins (leaf pins and top ports)
        std::vector<netlist::Index> instances;  ///< flat leaf instances
        std::vector<netlist::Index> nets;       ///< flat nets
        std::vector<std::string> clocks;
        /// @brief Of a derate, the hierarchical cells it names (indices into
        /// hier_instances()).
        std::vector<netlist::Index> blocks_named;
        /// @brief An exception's -from or -to names hierarchical cells:
        /// `instances` has the leaf cells in them.
        bool blocks = false;
        /// @brief Design-wide (`[current_design]`).
        bool design = false;
        /// @brief Some reference didn't resolve (deleted, or no netlist).
        bool unresolved = false;

        friend auto operator<=>(const CompiledTargets &, const CompiledTargets &) = default;
    };

    /// @brief One constraint object: its class and id, order, and objects.
    struct CompiledConstraint
    {
        le::ChangeKlass klass{};
        std::uint32_t index = 0;
        std::uint32_t generation = 0;
        int sequence = 0;
        CompiledTargets targets;
        /// @brief Exceptions: from, throughs in order, to; data checks: from, to.
        std::vector<CompiledTargets> points;
    };

    struct CompiledClock
    {
        std::string name;
        le::StaClockId id;
        double period = 0;
        std::vector<double> waveform;
        std::vector<netlist::Index> sources;
        bool generated = false;
        std::string master;
        bool is_virtual() const { return sources.empty(); }

        friend bool operator==(const CompiledClock &a, const CompiledClock &b)
        {
            return a.name == b.name && a.period == b.period && a.waveform == b.waveform && a.sources == b.sources && a.generated == b.generated &&
                   a.master == b.master;
        }
    };

    class CompiledSdc
    {
    public:
        /// @brief Compiles every constraint of `mode`; `netlist` may be null.
        /// `unchanged`: the constraints compiled before, when no object of theirs has
        /// changed since (same_objects()).
        static CompiledSdc compile(const le::Root &root, le::StaModeId mode, std::shared_ptr<const netlist::FlatNetlist> netlist,
                                   const CompiledSdc *unchanged = nullptr);

        /// @brief Applies database changes: re-compiles the objects they
        /// name, drops deleted ones. A change to the mode itself recompiles all.
        void patch(const le::Root &root, std::span<const le::ChangeLogEntry> changes);

        le::StaModeId mode() const { return mode_; }
        const std::shared_ptr<const netlist::FlatNetlist> &netlist() const { return netlist_; }
        /// @brief Constraints by (class, object index).
        const std::map<std::pair<le::ChangeKlass, std::uint32_t>, CompiledConstraint> &constraints() const { return constraints_; }
        /// @brief Constraints of one class, in sequence order.
        std::vector<const CompiledConstraint *> of(le::ChangeKlass klass) const;
        /// @brief Clocks in sequence order.
        const std::vector<CompiledClock> &clocks() const { return clocks_; }
        const CompiledClock *clock(std::string_view name) const;

        /// @brief Equal constraints and clocks, whatever the object ids.
        bool same_as(const CompiledSdc &other) const;
        /// @brief Whether they were compiled from the same objects with the same values.
        /// What those name in the netlist may differ. False says nothing.
        bool same_objects(const CompiledSdc &other) const { return objects_ == other.objects_; }

    private:
        // Shared by what was compiled from the same objects.
        std::shared_ptr<const int> objects_ = std::make_shared<const int>(0);
        le::StaModeId mode_;
        std::shared_ptr<const netlist::FlatNetlist> netlist_;
        std::map<std::pair<le::ChangeKlass, std::uint32_t>, CompiledConstraint> constraints_;
        std::vector<CompiledClock> clocks_;

        void compile_object(const le::Root &root, le::ChangeKlass klass, std::uint32_t index, std::uint32_t generation);
        void compile_clocks(const le::Root &root);
    };
}
