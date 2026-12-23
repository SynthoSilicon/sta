#pragma once
// The flat netlist (plan §5.2): one design flattened from its Schematic, with
// every leaf instance bound to a Liberty cell, nets merged across hierarchy,
// name indexes and the mapping back to Layout Engine's objects and
// occurrences. Built by link() under a view, then immutable: share it freely.

#include "liberty/compiled.hpp"
#include "util/error.hpp"
#include "util/match.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sta::netlist
{
    /// @brief An index into one of the netlist's arrays.
    using Index = std::uint32_t;
    inline constexpr Index none = std::numeric_limits<Index>::max();

    enum class PinDirection : std::uint8_t
    {
        input,
        output,
        inout,
        internal,
        unknown,
    };

    /// @brief A hierarchical occurrence: the top (index 0) or an Instance
    /// whose design has a Schematic with instances and no Liberty cell.
    struct HierInstance
    {
        Index parent = none;
        le::InstanceId instance;
        le::DesignId design;
        le::SchematicId schematic;
        /// @brief Full name (`u_mid1/u_leaf`); empty for the top.
        std::string name;
        std::uint32_t depth = 0;
    };

    /// @brief A leaf occurrence: bound to a Liberty cell, or a black box
    /// (`cell` null) whose pins get no arcs.
    struct FlatInstance
    {
        Index hier_parent = 0;
        le::InstanceId instance;
        le::DesignId design;
        std::string name;
        /// @brief Index into the libraries the netlist was linked with, and
        /// the cell in it; -1 and null for a black box.
        int library = -1;
        const liberty::CompiledCell *cell = nullptr;
        /// @brief Its pins: pins()[first_pin, first_pin + pin_count).
        Index first_pin = 0;
        Index pin_count = 0;
        /// @brief Its Placement in the top design's Layout, if placed.
        le::PlacementId placement;
        std::optional<le::Point> location;

        bool black_box() const { return cell == nullptr; }
    };

    /// @brief A leaf pin or a top port. A bound leaf has one per Liberty
    /// signal pin, connected or not; a black box one per database Pin.
    struct FlatPin
    {
        /// @brief The leaf instance; none for a top port.
        Index instance = none;
        /// @brief Its database Pin, when there is one.
        le::PinId pin;
        /// @brief The top Port, for a port.
        le::PortId port;
        /// @brief Index into the cell's pins; -1 for ports and black boxes.
        int lib_pin = -1;
        /// @brief Its flat net; none when unconnected.
        Index net = none;
        PinDirection direction = PinDirection::unknown;
        /// @brief An output with a three_state condition.
        bool three_state = false;
        /// @brief Its name within its instance (or the port's name).
        std::string name;

        bool is_port() const { return instance == none; }
        /// @brief Drives its net: a cell output or inout, or a top input or inout port.
        bool drives() const;
        /// @brief Loads its net: a cell input or inout, or a top output or inout port.
        bool loads() const;
    };

    /// @brief Nets merged across hierarchy and by Verilog's assigns: named
    /// after the highest-level segment, a port's net first, with the other
    /// segments' names as aliases.
    struct FlatNet
    {
        std::string name;
        std::vector<std::string> aliases;
        /// @brief Its leaf pins and ports, in pin order.
        std::vector<Index> pins;
        /// @brief The named segment: its hierarchical occurrence and Net.
        Index hier = 0;
        le::NetId net;
        /// @brief Every segment: (hierarchical occurrence, Net).
        std::vector<std::pair<Index, le::NetId>> segments;
    };

    /// @brief A Pin of a hierarchical instance: on a net, not a graph node.
    struct HierPin
    {
        Index hier_instance = 0;
        le::PinId pin;
        std::string name;
        Index net = none;
    };

    /// @brief A database Pin named like one of its cell's pg_pins: kept out
    /// of the graph, recorded for power intent.
    struct PgConnection
    {
        Index instance = 0;
        le::PinId pin;
        /// @brief Index into the cell's pg_pins.
        int pg_pin = -1;
        Index net = none;
    };

    struct LinkOptions
    {
        /// @brief The design to flatten.
        le::DesignId top;
        /// @brief Let placeholder instances (no design) be black boxes
        /// instead of failing.
        bool allow_black_boxes = false;
        /// @brief The top design's Layout, for Placements; invalid for none.
        le::LayoutId layout;
    };

    /// @brief Counts for reports and tests.
    struct NetlistStats
    {
        std::size_t hier_instances = 0;
        std::size_t instances = 0;
        std::size_t black_boxes = 0;
        std::size_t pins = 0;
        std::size_t ports = 0;
        std::size_t nets = 0;
        std::size_t placed = 0;
    };

    class FlatNetlist
    {
    public:
        /// @brief Flattens `options.top`. Errors: no Schematic (STA-LNK-001), a
        /// placeholder instance without allow_black_boxes (STA-LNK-002), a
        /// design instantiated inside itself (STA-LNK-009). Warnings and the
        /// connectivity checks go to `messages`, when given.
        static Result<std::shared_ptr<const FlatNetlist>> link(const le::Root &root,
                                                                std::shared_ptr<const liberty::CompiledLibraries> libraries,
                                                                const LinkOptions &options, util::MessageLog *messages = nullptr);

        le::DesignId top() const { return top_; }
        const std::string &top_name() const { return top_name_; }
        const liberty::CompiledLibraries &libraries() const { return *libraries_; }
        const std::vector<HierInstance> &hier_instances() const { return hier_; }
        const std::vector<FlatInstance> &instances() const { return instances_; }
        const std::vector<FlatPin> &pins() const { return pins_; }
        const std::vector<FlatNet> &nets() const { return nets_; }
        const std::vector<HierPin> &hier_pins() const { return hier_pins_; }
        const std::vector<PgConnection> &pg_connections() const { return pg_; }
        /// @brief The top ports, as indices into pins().
        const std::vector<Index> &ports() const { return ports_; }
        NetlistStats stats() const;

        /// @brief A pin's full name: `u1/A`, or the port's name.
        std::string pin_name(Index pin) const;

        // Name lookups. Names are full hierarchical names, unescaped as LE
        // stores them. Built on first use; thread-safe.
        Index find_instance(std::string_view name) const;
        Index find_hier_instance(std::string_view name) const;
        /// @brief A leaf pin (`u1/A`) or, with no `/`, a top port.
        Index find_pin(std::string_view name) const;
        Index find_port(std::string_view name) const;
        Index find_hier_pin(std::string_view name) const;
        /// @brief A net by its name or any of its aliases.
        Index find_net(std::string_view name) const;
        // Pattern matches over full names, in name order. A glob's literal
        // prefix up to its last `/` narrows the scan.
        std::vector<Index> match_instances(const util::Pattern &pattern) const;
        std::vector<Index> match_hier_instances(const util::Pattern &pattern) const;
        std::vector<Index> match_pins(const util::Pattern &pattern) const;
        std::vector<Index> match_ports(const util::Pattern &pattern) const;
        std::vector<Index> match_nets(const util::Pattern &pattern) const;

        // Occurrences (LE-4): paths of Instances from the top Schematic.
        Index hier_instance(const le::Occurrence &path) const;
        Index instance(const le::OccurrenceOf<le::InstanceId> &occurrence) const;
        /// @brief A leaf pin; none for a hierarchical pin or an unknown one.
        Index pin(const le::OccurrenceOf<le::PinId> &occurrence) const;
        Index net(const le::OccurrenceOf<le::NetId> &occurrence) const;
        Index port(le::PortId port) const;
        le::Occurrence path(Index hier_instance) const;
        le::OccurrenceOf<le::InstanceId> occurrence(Index instance) const;
        /// @brief Invalid id for a pin with no database Pin; a port's is its Pin-less Port path.
        le::OccurrenceOf<le::PinId> pin_occurrence(Index pin) const;
        le::OccurrenceOf<le::NetId> net_occurrence(Index net) const;
        /// @brief Every leaf occurrence of an Instance (several when its
        /// Schematic is instantiated more than once).
        std::vector<Index> instances_of(le::InstanceId instance) const;
        /// @brief The leaf a Placement places, or none.
        Index placement_instance(le::PlacementId placement) const;

        struct Names;
        struct Key
        {
            Index parent;
            std::uint32_t id;
            bool operator==(const Key &) const = default;
        };
        struct KeyHash
        {
            std::size_t operator()(const Key &key) const { return (std::size_t{key.parent} << 32) ^ key.id; }
        };
    private:
        friend class Linker;
        const Names &names() const;

        le::DesignId top_;
        std::string top_name_;
        std::shared_ptr<const liberty::CompiledLibraries> libraries_;
        std::vector<HierInstance> hier_;
        std::vector<FlatInstance> instances_;
        std::vector<FlatPin> pins_;
        std::vector<FlatNet> nets_;
        std::vector<HierPin> hier_pins_;
        std::vector<PgConnection> pg_;
        std::vector<Index> ports_;
        // (hierarchical parent, Instance index) -> hierarchical child or leaf.
        std::unordered_map<Key, Index, KeyHash> hier_children_;
        std::unordered_map<Key, Index, KeyHash> leaves_;
        // (hierarchical occurrence, Net index) -> flat net.
        std::unordered_map<Key, Index, KeyHash> net_segments_;
        std::unordered_map<std::uint32_t, Index> port_pins_;
        std::unordered_map<std::uint32_t, std::vector<Index>> instance_occurrences_;
        std::unordered_map<std::uint32_t, Index> placements_;

        mutable std::once_flag names_once_;
        mutable std::unique_ptr<Names> names_;
    };

    /// @brief The design `sta_link` times when no -top is given: the current
    /// Layout's Design, else the current Schematic's; invalid for none.
    le::DesignId default_top(const le::Root &root, le::LayoutId current_layout, le::SchematicId current_schematic);
}
