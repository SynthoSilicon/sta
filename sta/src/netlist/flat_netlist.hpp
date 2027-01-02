#pragma once
// The flat netlist (plan §5.2): one design flattened from its Schematic, with
// every leaf instance bound to a Liberty cell, nets merged across hierarchy,
// name indexes and the mapping back to Layout Engine's objects and
// occurrences. Built by link() under a view, then immutable: share it freely.
// An instance given another cell alike (alike()) leaves it as it is: which cell
// each leaf has now is kept beside it, in LeafCells. After a small edit, follow()
// makes the next netlist from the last one, sharing what didn't change.

#include <le/liberty.hpp>
#include "util/chunks.hpp"
#include "util/error.hpp"
#include "util/match.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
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
    /// (`shape` null) whose pins get no arcs.
    struct FlatInstance
    {
        Index hier_parent = 0;
        le::InstanceId instance;
        std::string name;
        /// @brief The cell it was linked with: for its pins, functions and which
        /// arcs it has, which are those of the cell it has now. For anything else
        /// (a name, a table, a capacitance) take that one, from LeafCells or a
        /// corner's binding. Null for a black box.
        const le::liberty::CompiledCell *shape = nullptr;
        /// @brief Its pins: pins()[first_pin, first_pin + pin_count).
        Index first_pin = 0;
        Index pin_count = 0;
        /// @brief Its Placement in the top design's Layout, if placed. Where that
        /// is now is for the Placement to say: a move doesn't link again.
        le::PlacementId placement;
        /// @brief The `shape` of a leaf deleted since it was linked, whose number and
        /// pins' numbers nothing else takes: a black box on no net. Null for the others.
        const le::liberty::CompiledCell *was = nullptr;

        bool black_box() const { return shape == nullptr; }
        bool deleted() const { return was != nullptr; }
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
        /// @brief A deleted leaf's: it neither drives nor loads.
        bool deleted = false;
        /// @brief Its name within its instance (or the port's name).
        std::string name;

        bool is_port() const { return instance == none; }
        /// @brief Drives its net: a cell output or inout, or a top input or inout port.
        bool drives() const;
        /// @brief Loads its net: a cell input or inout, or a top output or inout port.
        bool loads() const;
    };

    /// @brief A net of Layout Engine's connectivity: named after its canonical
    /// segment, with the other segments' names as aliases.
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
        /// @brief Deleted since it was linked: it has no pins, and nothing else takes its number.
        bool deleted = false;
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

    /// @brief The cell each leaf instance has. Immutable: share it freely.
    struct LeafCells
    {
        struct Leaf
        {
            /// @brief Null for a black box or a deleted leaf.
            const le::liberty::CompiledCell *cell = nullptr;
            /// @brief The library it is from; null where there is no cell.
            const le::liberty::CompiledLibrary *library = nullptr;
            le::DesignId design;
        };
        std::vector<Leaf> leaves;
        /// @brief What the cells are in, kept with them.
        std::shared_ptr<const le::liberty::CompiledLibraries> libraries;
    };

    /// @brief Whether one cell can take the other's place in a linked netlist and
    /// all that is worked out from its pins and arcs alone: the same pins, in the
    /// same order, with the same directions and functions, and the same arcs but
    /// for the values in their tables.
    bool alike(const le::liberty::CompiledCell &a, const le::liberty::CompiledCell &b);

    struct LinkOptions
    {
        /// @brief The design to flatten.
        le::DesignId top;
        /// @brief Let placeholder instances (no design) be black boxes
        /// instead of failing.
        bool allow_black_boxes = false;
        /// @brief The top design's Layout, for Placements; invalid for none.
        le::LayoutId layout;

        bool operator==(const LinkOptions &) const = default;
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
        // Numbering: the top's ports, then the leaves in the order the hierarchy
        // is walked, each with its pins in its cell's order; the blocks' nets,
        // then the top's own. So what is added to the top's Schematic has the
        // highest numbers. Following an edit numbers in the same order, but what is
        // deleted keeps its number until the next link: whatever goes over the instances or
        // nets has to leave deleted() ones out, where being on no net doesn't.

        /// @brief Flattens `options.top`, its nets as Layout Engine's connectivity
        /// (le::FlatConnectivity) merges them. Errors: no Schematic (STA-LNK-001), a
        /// placeholder instance without allow_black_boxes (STA-LNK-002), a
        /// design instantiated inside itself (STA-LNK-009). Warnings and the
        /// connectivity checks go to `messages`, when given.
        static Result<std::shared_ptr<const FlatNetlist>> link(const le::ReadView &view,
                                                                std::shared_ptr<const le::liberty::CompiledLibraries> libraries,
                                                                const LinkOptions &options, util::MessageLog *messages = nullptr);

        le::DesignId top() const { return linked_->options.top; }
        const std::string &top_name() const { return linked_->top_name; }
        const le::liberty::CompiledLibraries &libraries() const { return *linked_->libraries; }
        const LinkOptions &options() const { return linked_->options; }
        /// @brief The cells the leaves had when it was made.
        const std::shared_ptr<const LeafCells> &linked_cells() const { return linked_cells_; }
        /// @brief A netlist and its leaves' cells.
        struct Followed
        {
            std::shared_ptr<const FlatNetlist> netlist;
            std::shared_ptr<const LeafCells> cells;
        };
        /// @brief `last`, after `changes` of the database: what link() gives, but
        /// worked out from what changed. The same netlist when only cells did, for
        /// others alike; the same cells when none did. Nothing when they need a new
        /// link: it follows leaves' pins that connect to other nets, and the top's leaves
        /// and nets added last to its Schematic, deleted, or brought back by undo.
        /// Problems with what changed go to `messages`.
        static std::optional<Followed> follow(const Followed &last, const le::Root &root, std::span<const le::ChangeLogEntry> changes,
                                              util::MessageLog *messages = nullptr);
        /// @brief Whether both followed from one link, so that what has the same
        /// number in both is the same but for what follow() says it changes.
        bool same_link(const FlatNetlist &other) const { return linked_ == other.linked_; }
        const std::vector<HierInstance> &hier_instances() const { return linked_->hier; }
        const util::Chunks<FlatInstance> &instances() const { return instances_; }
        const util::Chunks<FlatPin> &pins() const { return pins_; }
        const util::Chunks<FlatNet> &nets() const { return nets_; }
        const std::vector<HierPin> &hier_pins() const { return linked_->hier_pins; }
        const std::vector<PgConnection> &pg_connections() const { return pg_; }
        /// @brief The top ports, as indices into pins().
        const std::vector<Index> &ports() const { return linked_->ports; }
        NetlistStats stats() const;
        /// @brief How many instances(), and nets(), aren't deleted.
        std::size_t live_instances() const { return instances_.size() - deleted_.instances; }
        std::size_t live_nets() const { return nets_.size() - deleted_.nets; }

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
        friend class Follower;
        struct Names;
        // What linking gave, shared by every netlist that followed from it.
        struct Linked
        {
            LinkOptions options;
            std::string top_name;
            std::shared_ptr<const le::liberty::CompiledLibraries> libraries;
            std::vector<HierInstance> hier;
            std::vector<HierPin> hier_pins;
            std::vector<Index> ports;
            // (hierarchical parent, Instance index) -> hierarchical child or leaf.
            std::unordered_map<Key, Index, KeyHash> hier_children;
            std::unordered_map<Key, Index, KeyHash> leaves;
            // (hierarchical occurrence, Net index) -> flat net.
            std::unordered_map<Key, Index, KeyHash> net_segments;
            std::unordered_map<std::uint32_t, Index> port_pins;
            std::unordered_map<std::uint32_t, std::vector<Index>> instance_occurrences;
            std::unordered_map<std::uint32_t, Index> placements;
            // The arrays as they were then, for the names.
            util::Chunks<FlatInstance> instances;
            util::Chunks<FlatPin> pins;
            util::Chunks<FlatNet> nets;
            mutable std::once_flag names_once;
            mutable std::unique_ptr<Names> names;
        };
        // The names as they were linked: they hold below the counts in kept_.
        struct LinkedNames;
        LinkedNames names() const;
        auto deleted_leaf() const { return [this](Index i) { return deleted_.instances != 0 && instances_[i].deleted(); }; }
        auto deleted_pin() const { return [this](Index i) { return deleted_.instances != 0 && pins_[i].deleted; }; }
        auto deleted_net() const { return [this](Index i) { return deleted_.nets != 0 && nets_[i].deleted; }; }
        // Leaf `id` of a hierarchical occurrence, and the flat net of a Net in it;
        // `deleted`: that had it.
        Index leaf_of(Index hier, le::InstanceId id, bool deleted = false) const;
        Index net_of(Index hier, le::NetId id, bool deleted = false) const;
        // The leaf a Placement places: by its name, else at the top by its Instance.
        Index placed_leaf(const le::PlacementData &placement) const;

        std::shared_ptr<Linked> linked_;
        util::Chunks<FlatInstance> instances_;
        util::Chunks<FlatPin> pins_;
        util::Chunks<FlatNet> nets_;
        std::vector<PgConnection> pg_;
        std::shared_ptr<const LeafCells> linked_cells_;
        // How many of the first ones are those linked. Later ones aren't in the
        // indexes of `linked_`: they are few, and searched.
        struct Counts
        {
            Index instances = 0, pins = 0, nets = 0;
        } kept_;
        // How many are deleted().
        Counts deleted_;
        // Pins linked that have another database Pin now, and leaves placed since.
        std::vector<Index> repinned_;
        std::vector<std::pair<le::PlacementId, Index>> placed_;
        // How many Instances and Nets the top Schematic has.
        std::size_t top_instances_ = 0, top_nets_ = 0;
    };

    /// @brief What differs between two netlists that followed from one link.
    struct NetlistChanges
    {
        /// @brief How many of the first ones are the same in both, though pins may
        /// connect elsewhere and nets have other pins. Those after are other ones,
        /// whatever their numbers.
        Index instances = 0, pins = 0, nets = 0;
        /// @brief Of those, the pins that connect elsewhere or are another database
        /// Pin's now, and the nets with such a pin or one of those after; each once, in order.
        /// With the pins of `other_instances`, and the nets only one of them has deleted().
        std::vector<Index> moved_pins, other_nets;
        /// @brief Of those, the leaves that only one of them has deleted(), in order.
        std::vector<Index> other_instances;
    };
    /// @brief That, or nothing when they aren't of one link.
    std::optional<NetlistChanges> difference(const FlatNetlist &a, const FlatNetlist &b);

    /// @brief The design `sta_bind` times when no -top is given: the current
    /// Layout's Design, else the current Schematic's; invalid for none.
    le::DesignId default_top(const le::Root &root, le::LayoutId current_layout, le::SchematicId current_schematic);
}
