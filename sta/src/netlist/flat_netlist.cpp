#include "netlist/flat_netlist.hpp"

#include <algorithm>
#include <format>
#include <numeric>
#include <tuple>
#include <unordered_set>

namespace sta::netlist
{
    bool FlatPin::drives() const
    {
        if (is_port())
            return direction == PinDirection::input || direction == PinDirection::inout;
        return direction == PinDirection::output || direction == PinDirection::inout;
    }

    bool FlatPin::loads() const
    {
        if (is_port())
            return direction == PinDirection::output || direction == PinDirection::inout;
        return direction == PinDirection::input || direction == PinDirection::inout;
    }

    bool alike(const liberty::CompiledCell &a, const liberty::CompiledCell &b)
    {
        if (&a == &b)
            return true;
        const auto same_function = [](const std::shared_ptr<const liberty::Function> &f, const std::shared_ptr<const liberty::Function> &g)
        {
            if (!f || !g)
                return !f && !g;
            return f->root() == g->root() && f->variables() == g->variables() &&
                   std::ranges::equal(f->nodes(), g->nodes(), [](const auto &m, const auto &n) { return m.op == n.op && m.a == n.a && m.b == n.b; });
        };
        const auto same_pin = [&](const liberty::CompiledPin &p, const liberty::CompiledPin &q)
        {
            return p.name == q.name && p.direction == q.direction && p.is_clock == q.is_clock && same_function(p.function, q.function) &&
                   same_function(p.three_state, q.three_state);
        };
        const auto same_arc = [](const liberty::CompiledArc &x, const liberty::CompiledArc &y)
        {
            // Which transitions an arc passes depends on the tables it has.
            const auto same_kind = [&](le::LibertyTableKind kind) { return !x.table(kind) == !y.table(kind); };
            return x.from_pin == y.from_pin && x.to_pin == y.to_pin && x.timing_type == y.timing_type && x.timing_sense == y.timing_sense && x.when == y.when &&
                   same_kind(le::LibertyTableKind::CELL_RISE) && same_kind(le::LibertyTableKind::CELL_FALL);
        };
        return a.register_class == b.register_class && a.is_clock_gate == b.is_clock_gate && std::ranges::equal(a.pins, b.pins, same_pin) &&
               std::ranges::equal(a.arcs, b.arcs, same_arc) &&
               std::ranges::equal(a.pg_pins, b.pg_pins, {}, &liberty::CompiledPgPin::name, &liberty::CompiledPgPin::name);
    }

    namespace
    {
        PinDirection from_liberty(le::LibertyPinDirection direction)
        {
            switch (direction)
            {
            case le::LibertyPinDirection::INPUT: return PinDirection::input;
            case le::LibertyPinDirection::OUTPUT: return PinDirection::output;
            case le::LibertyPinDirection::INOUT: return PinDirection::inout;
            case le::LibertyPinDirection::INTERNAL: return PinDirection::internal;
            }
            return PinDirection::unknown;
        }

        PinDirection from_signal(std::optional<le::SignalDirection> direction)
        {
            if (!direction)
                return PinDirection::unknown;
            switch (*direction)
            {
            case le::SignalDirection::INPUT: return PinDirection::input;
            case le::SignalDirection::OUTPUT: return PinDirection::output;
            case le::SignalDirection::INOUT: return PinDirection::inout;
            case le::SignalDirection::NONE: return PinDirection::unknown;
            default: return PinDirection::output;  // the tristate output kinds
            }
        }

        std::string join_name(std::string_view prefix, std::string_view name)
        {
            return prefix.empty() ? std::string(name) : std::format("{}/{}", prefix, name);
        }

        struct UnionFind
        {
            std::vector<Index> parent;
            Index add()
            {
                parent.push_back(static_cast<Index>(parent.size()));
                return parent.back();
            }
            Index find(Index x)
            {
                while (parent[x] != x)
                {
                    parent[x] = parent[parent[x]];
                    x = parent[x];
                }
                return x;
            }
            void unite(Index a, Index b)
            {
                a = find(a);
                b = find(b);
                if (a != b)
                    parent[std::max(a, b)] = std::min(a, b);  // the lowest slot is the root
            }
        };
    }

    // Name indexes: full name -> index, sorted for pattern scans.
    struct FlatNetlist::Names
    {
        struct Table
        {
            std::vector<std::pair<std::string, Index>> sorted;
            std::unordered_map<std::string_view, Index> exact;

            void finish()
            {
                std::ranges::sort(sorted);
                exact.reserve(sorted.size());
                for (const auto &[name, index] : sorted)
                    exact.emplace(name, index);  // the first of equal names wins
            }
        };
        Table instances, hier, pins, ports, hier_pins, nets;
        // (hierarchical occurrence, Pin index) -> leaf pin.
        std::unordered_map<FlatNetlist::Key, Index, FlatNetlist::KeyHash> pins_by_id;
    };

    // Builds a FlatNetlist (plan §5.2).
    class Linker
    {
    public:
        Linker(const le::Root &root, const LinkOptions &options, util::MessageLog *messages, FlatNetlist &out)
            : root_(root), options_(options), messages_(messages), out_(out)
        {
        }

        Result<void> run()
        {
            const le::DesignData *top = root_.get_design(options_.top);
            if (!top)
                return fail("STA-LNK-001", "no design to link: give -top, or make a Layout or Schematic current");
            out_.top_ = options_.top;
            out_.top_name_ = top->name;
            const le::SchematicId schematic = root_.get_design_schematic(options_.top);
            if (!schematic.valid())
                return fail("STA-LNK-001", std::format("design {} has no Schematic: read its Verilog netlist first", top->name));

            // Liberty cells by name, the first library loaded winning.
            const auto &libraries = out_.libraries_->libraries();
            for (const auto &library : libraries)
                for (const liberty::CompiledCell &cell : library->cells())
                    cells_.try_emplace(cell.name, library.get(), &cell);

            out_.hier_.push_back(HierInstance{.parent = none, .design = options_.top, .schematic = schematic});
            add_segments(0);
            ancestors_.push_back(options_.top);
            if (auto walked = walk(0); !walked)
                return walked;
            if (!placeholders_.empty())
            {
                std::string text = std::format("{} placeholder instance{} with no design (use -allow_black_boxes to time "
                                               "around them as black boxes):",
                                               placeholders_.size(), placeholders_.size() == 1 ? "" : "s");
                for (std::size_t i = 0; i < placeholders_.size() && i < 10; ++i)
                    text += " " + placeholders_[i];
                if (placeholders_.size() > 10)
                    text += " ...";
                return fail("STA-LNK-002", text);
            }
            add_ports(schematic);
            make_nets();
            place();
            out_.options_ = options_;
            leaf_cells_.libraries = out_.libraries_;
            out_.linked_cells_ = std::make_shared<const LeafCells>(std::move(leaf_cells_));
            check();
            // Reported only for a netlist that was made.
            if (messages_)
                for (auto &[id, severity, text] : pending_)
                    messages_->report(id, severity, std::move(text));
            return {};
        }

    private:
        // Each (hierarchical occurrence, Net) is a union-find slot.
        struct SchematicNets
        {
            std::vector<le::NetId> nets;
            std::unordered_map<std::uint32_t, std::uint32_t> local;
        };

        const SchematicNets &nets_of(le::SchematicId schematic)
        {
            auto [it, made] = schematic_nets_.try_emplace(schematic.index);
            if (made)
            {
                it->second.nets = root_.get_schematic_nets(schematic);
                for (std::size_t i = 0; i < it->second.nets.size(); ++i)
                    it->second.local.emplace(it->second.nets[i].index, static_cast<std::uint32_t>(i));
            }
            return it->second;
        }

        void add_segments(Index hier)
        {
            base_.push_back(static_cast<Index>(uf_.parent.size()));
            for (std::size_t i = 0; i < nets_of(out_.hier_[hier].schematic).nets.size(); ++i)
            {
                uf_.add();
                slot_hier_.push_back(hier);
            }
            // Nets the netlist joins, as Verilog's assign does.
            for (le::NetId net : nets_of(out_.hier_[hier].schematic).nets)
                if (const le::NetData *data = root_.get_net(net); data && root_.get_net(data->joined_to))
                    if (const Index other = slot(hier, data->joined_to); other != none)
                        uf_.unite(slot(hier, net), other);
        }

        // The slot of `net` in occurrence `hier`; none for an unset or foreign net.
        Index slot(Index hier, le::NetId net)
        {
            if (!net.valid())
                return none;
            const SchematicNets &nets = nets_of(out_.hier_[hier].schematic);
            auto it = nets.local.find(net.index);
            return it == nets.local.end() ? none : base_[hier] + it->second;
        }

        Result<void> walk(Index hier)
        {
            // Copied: out_.hier_ grows below.
            const le::SchematicId schematic = out_.hier_[hier].schematic;
            const std::string prefix = out_.hier_[hier].name;
            for (le::InstanceId id : root_.get_schematic_instances(schematic))
            {
                const le::InstanceData *instance = root_.get_instance(id);
                if (!instance)
                    continue;
                const std::string name = join_name(prefix, instance->name);
                const le::DesignData *design = root_.get_design(instance->reference_design);
                if (!design)
                {
                    if (!options_.allow_black_boxes)
                    {
                        placeholders_.push_back(name);
                        continue;
                    }
                    add_black_box(hier, id, *instance, name, instance->reference_name.value_or("(none)"));
                    continue;
                }
                if (auto cell = cells_.find(design->name); cell != cells_.end())
                {
                    add_leaf(hier, id, *instance, name, cell->second.first, cell->second.second);
                    continue;
                }
                const le::SchematicId child = root_.get_design_schematic(instance->reference_design);
                if (child.valid() && !root_.get_schematic_instances(child).empty())
                {
                    if (std::ranges::find(ancestors_, instance->reference_design) != ancestors_.end())
                        return fail("STA-LNK-009", std::format("{}: design {} is instantiated inside itself", name, design->name));
                    const Index h = static_cast<Index>(out_.hier_.size());
                    out_.hier_.push_back(HierInstance{.parent = hier,
                                                      .instance = id,
                                                      .design = instance->reference_design,
                                                      .schematic = child,
                                                      .name = name,
                                                      .depth = out_.hier_[hier].depth + 1});
                    out_.hier_children_.emplace(FlatNetlist::Key{hier, id.index}, h);
                    add_segments(h);
                    connect_hier_pins(hier, h, id, child);
                    ancestors_.push_back(instance->reference_design);
                    if (auto walked = walk(h); !walked)
                        return walked;
                    ancestors_.pop_back();
                    continue;
                }
                add_black_box(hier, id, *instance, name, design->name);
            }
            return {};
        }

        // Merges each Pin's net with the child Port's net of the same name.
        void connect_hier_pins(Index parent, Index child, le::InstanceId id, le::SchematicId child_schematic)
        {
            for (le::PinId p : root_.get_instance_pins(id))
            {
                const le::PinData *pin = root_.get_pin(p);
                if (!pin)
                    continue;
                const Index outer = slot(parent, pin->net);
                out_.hier_pins_.push_back(
                    HierPin{.hier_instance = child, .pin = p, .name = join_name(out_.hier_[child].name, pin->name), .net = outer});
                const le::PortId port = root_.get_port_by_name(child_schematic, pin->name);
                const le::PortData *port_data = root_.get_port(port);
                if (!port_data)
                {
                    warn("STA-LNK-008", std::format("{}: design {} has no port {}", out_.hier_pins_.back().name,
                                                    root_.get_design(out_.hier_[child].design)->name, pin->name));
                    continue;
                }
                const Index inner = slot(child, port_data->net);
                if (outer != none && inner != none)
                    uf_.unite(outer, inner);
            }
        }

        void add_leaf(Index hier, le::InstanceId id, const le::InstanceData &instance, const std::string &name,
                      const liberty::CompiledLibrary *library, const liberty::CompiledCell *cell)
        {
            const Index index = static_cast<Index>(out_.instances_.size());
            FlatInstance flat{.hier_parent = hier,
                              .instance = id,
                              .name = name,
                              .shape = cell,
                              .first_pin = static_cast<Index>(out_.pins_.size())};
            for (std::size_t i = 0; i < cell->pins.size(); ++i)
            {
                const liberty::CompiledPin &lib_pin = cell->pins[i];
                const PinDirection direction = from_liberty(lib_pin.direction);
                if (direction == PinDirection::internal)
                    continue;
                const le::PinId p = root_.get_pin_by_name(id, lib_pin.name);
                const le::PinData *pin = root_.get_pin(p);
                out_.pins_.push_back(FlatPin{.instance = index,
                                             .pin = pin ? p : le::PinId{},
                                             .lib_pin = static_cast<int>(i),
                                             .direction = direction,
                                             .three_state = lib_pin.three_state != nullptr,
                                             .name = lib_pin.name});
                pin_slots_.push_back(pin ? slot(hier, pin->net) : none);
            }
            flat.pin_count = static_cast<Index>(out_.pins_.size()) - flat.first_pin;
            // Database pins the cell has no signal pin for: supplies, or a mismatch.
            for (le::PinId p : root_.get_instance_pins(id))
            {
                const le::PinData *pin = root_.get_pin(p);
                if (!pin || cell->pin(pin->name) >= 0)
                    continue;
                const auto pg = std::ranges::find(cell->pg_pins, pin->name, &liberty::CompiledPgPin::name);
                if (pg != cell->pg_pins.end())
                {
                    out_.pg_.push_back(PgConnection{.instance = index, .pin = p, .pg_pin = static_cast<int>(pg - cell->pg_pins.begin())});
                    pg_slots_.push_back(slot(hier, pin->net));
                    continue;
                }
                warn("STA-LNK-007", std::format("{}: cell {} has no pin {}", name, cell->name, pin->name));
            }
            out_.leaves_.emplace(FlatNetlist::Key{hier, id.index}, index);
            out_.instance_occurrences_[id.index].push_back(index);
            out_.instances_.push_back(std::move(flat));
            leaf_cells_.leaves.push_back({.cell = cell, .library = library, .design = instance.reference_design});
        }

        void add_black_box(Index hier, le::InstanceId id, const le::InstanceData &instance, const std::string &name,
                           const std::string &design_name)
        {
            warn("STA-LNK-003", std::format("{}: {} is a black box (no Liberty cell and no netlist); its pins have no timing arcs",
                                            name, design_name));
            const Index index = static_cast<Index>(out_.instances_.size());
            FlatInstance flat{.hier_parent = hier,
                              .instance = id,
                              .name = name,
                              .first_pin = static_cast<Index>(out_.pins_.size())};
            const le::SchematicId schematic = root_.get_design_schematic(instance.reference_design);
            for (le::PinId p : root_.get_instance_pins(id))
            {
                const le::PinData *pin = root_.get_pin(p);
                if (!pin)
                    continue;
                PinDirection direction = from_signal(pin->direction);
                if (direction == PinDirection::unknown && schematic.valid())
                    if (const le::PortData *port = root_.get_port(root_.get_port_by_name(schematic, pin->name)))
                        direction = from_signal(port->direction);
                out_.pins_.push_back(FlatPin{.instance = index, .pin = p, .direction = direction, .name = pin->name});
                pin_slots_.push_back(slot(hier, pin->net));
            }
            flat.pin_count = static_cast<Index>(out_.pins_.size()) - flat.first_pin;
            out_.leaves_.emplace(FlatNetlist::Key{hier, id.index}, index);
            out_.instance_occurrences_[id.index].push_back(index);
            out_.instances_.push_back(std::move(flat));
            leaf_cells_.leaves.push_back({.design = instance.reference_design});
        }

        void add_ports(le::SchematicId schematic)
        {
            for (le::PortId id : root_.get_schematic_ports(schematic))
            {
                const le::PortData *port = root_.get_port(id);
                if (!port)
                    continue;
                const Index index = static_cast<Index>(out_.pins_.size());
                out_.pins_.push_back(FlatPin{.port = id, .direction = from_signal(port->direction), .name = port->name});
                pin_slots_.push_back(slot(0, port->net));
                out_.ports_.push_back(index);
                out_.port_pins_.emplace(id.index, index);
            }
        }

        void make_nets()
        {
            // One flat net per union-find root, in slot order.
            const Index slots = static_cast<Index>(uf_.parent.size());
            std::vector<Index> net_of_root(slots, none);
            std::vector<Index> net_of_slot(slots);
            for (Index s = 0; s < slots; ++s)
            {
                const Index root = uf_.find(s);
                if (net_of_root[root] == none)
                {
                    net_of_root[root] = static_cast<Index>(out_.nets_.size());
                    out_.nets_.emplace_back();
                }
                net_of_slot[s] = net_of_root[root];
                FlatNet &net = out_.nets_[net_of_slot[s]];
                const Index hier = slot_hier_[s];
                const le::NetId id = nets_of(out_.hier_[hier].schematic).nets[s - base_[hier]];
                net.segments.emplace_back(hier, id);
                out_.net_segments_.emplace(FlatNetlist::Key{hier, id.index}, net_of_slot[s]);
            }
            for (FlatNet &net : out_.nets_)
            {
                // The highest-level segment names it, a port's net before
                // another (then the first such in slot order).
                const auto rank = [&](const std::pair<Index, le::NetId> &segment)
                { return std::pair(out_.hier_[segment.first].depth, root_.get_net_ports(segment.second).empty()); };
                std::size_t named = 0;
                for (std::size_t i = 1; i < net.segments.size(); ++i)
                    if (rank(net.segments[i]) < rank(net.segments[named]))
                        named = i;
                net.hier = net.segments[named].first;
                net.net = net.segments[named].second;
                for (std::size_t i = 0; i < net.segments.size(); ++i)
                {
                    const le::NetData *data = root_.get_net(net.segments[i].second);
                    std::string full = join_name(out_.hier_[net.segments[i].first].name, data ? data->name : "");
                    if (i == named)
                        net.name = std::move(full);
                    else
                        net.aliases.push_back(std::move(full));
                }
            }
            for (Index p = 0; p < out_.pins_.size(); ++p)
                if (pin_slots_[p] != none)
                {
                    out_.pins_[p].net = net_of_slot[pin_slots_[p]];
                    out_.nets_[out_.pins_[p].net].pins.push_back(p);
                }
            for (HierPin &pin : out_.hier_pins_)
                if (pin.net != none)
                    pin.net = net_of_slot[pin.net];
            for (std::size_t i = 0; i < out_.pg_.size(); ++i)
                if (pg_slots_[i] != none)
                    out_.pg_[i].net = net_of_slot[pg_slots_[i]];
        }

        void place()
        {
            if (!root_.get_layout(options_.layout))
                return;
            for (le::PlacementId id : root_.get_layout_placements(options_.layout))
            {
                const le::PlacementData *placement = root_.get_placement(id);
                const Index leaf = placement ? out_.placed_leaf(*placement) : none;
                if (leaf == none)
                    continue;
                out_.instances_[leaf].placement = id;
                out_.placements_.emplace(id.index, leaf);
            }
        }

        // The connectivity checks, reported once per link.
        void check()
        {
            for (const FlatPin &pin : out_.pins_)
                if (!pin.is_port() && pin.net == none && pin.direction == PinDirection::input &&
                    !out_.instances_[pin.instance].black_box())
                    warn("STA-LNK-004", std::format("input pin {} is unconnected", out_.pin_name(&pin - out_.pins_.data())));
            for (const FlatNet &net : out_.nets_)
            {
                std::size_t drivers = 0, three_state = 0, loads = 0;
                for (Index p : net.pins)
                {
                    const FlatPin &pin = out_.pins_[p];
                    if (pin.drives() && pin.direction != PinDirection::inout)
                    {
                        ++drivers;
                        three_state += pin.three_state;
                    }
                    loads += pin.loads() || pin.direction == PinDirection::inout;
                }
                if (drivers > 1 && three_state < drivers)
                {
                    std::string names;
                    for (Index p : net.pins)
                        if (out_.pins_[p].drives() && out_.pins_[p].direction != PinDirection::inout)
                            names += " " + out_.pin_name(p);
                    report("STA-LNK-005", util::Severity::error,
                           std::format("net {} has {} drivers and they aren't all three-state:{}", net.name, drivers, names));
                }
                else if (drivers == 0 && loads > 0 &&
                         std::ranges::none_of(net.pins, [&](Index p) { return out_.pins_[p].direction == PinDirection::inout ||
                                                                              out_.pins_[p].direction == PinDirection::unknown; }))
                    warn("STA-LNK-006", std::format("net {} has loads and no driver", net.name));
            }
        }

        void warn(std::string_view id, std::string text) { report(id, util::Severity::warning, std::move(text)); }
        void report(std::string_view id, util::Severity severity, std::string text)
        {
            pending_.emplace_back(std::string(id), severity, std::move(text));
        }

        const le::Root &root_;
        const LinkOptions &options_;
        util::MessageLog *messages_;
        FlatNetlist &out_;
        std::unordered_map<std::string_view, std::pair<const liberty::CompiledLibrary *, const liberty::CompiledCell *>> cells_;
        LeafCells leaf_cells_;
        std::unordered_map<std::uint32_t, SchematicNets> schematic_nets_;
        std::vector<Index> base_;       // first slot of each hierarchical occurrence
        std::vector<Index> slot_hier_;  // the occurrence of each slot
        UnionFind uf_;
        std::vector<Index> pin_slots_;  // per pin, before nets are made
        std::vector<Index> pg_slots_;
        std::vector<le::DesignId> ancestors_;
        std::vector<std::string> placeholders_;
        std::vector<std::tuple<std::string, util::Severity, std::string>> pending_;
    };

    Result<std::shared_ptr<const FlatNetlist>> FlatNetlist::link(const le::Root &root,
                                                                  std::shared_ptr<const liberty::CompiledLibraries> libraries,
                                                                  const LinkOptions &options, util::MessageLog *messages)
    {
        auto netlist = std::make_shared<FlatNetlist>();
        netlist->libraries_ = std::move(libraries);
        Linker linker(root, options, messages, *netlist);
        if (auto linked = linker.run(); !linked)
            return std::unexpected(linked.error());
        return std::shared_ptr<const FlatNetlist>(std::move(netlist));
    }

    Index FlatNetlist::placed_leaf(const le::PlacementData &placement) const
    {
        if (placement.physical_only)
            return none;
        if (const Index leaf = find_instance(placement.name); leaf != none || !placement.instance.valid())
            return leaf;
        const auto it = leaves_.find(Key{0, placement.instance.index});
        return it == leaves_.end() ? none : it->second;
    }

    std::shared_ptr<const LeafCells> FlatNetlist::follow(const le::Root &root, std::span<const le::ChangeLogEntry> changes,
                                                         std::shared_ptr<const LeafCells> cells) const
    {
        std::shared_ptr<LeafCells> out;
        for (const le::ChangeLogEntry &change : changes)
        {
            // Nothing linked is of a design made since, unless its own change says so.
            if (change.klass == le::ChangeKlass::Design && change.op == le::ChangeOp::CREATE)
                continue;
            if (change.op != le::ChangeOp::UPDATE)
                return nullptr;
            if (change.klass == le::ChangeKlass::Placement)
            {
                const le::PlacementId id{change.index, change.generation};
                const le::PlacementData *placement = root.get_placement(id);
                if (!placement)
                    return nullptr;
                // Another Layout's places nothing here.
                const Index leaf = placement->layout == options_.layout ? placed_leaf(*placement) : none;
                // (One of two that place the same leaf isn't the one it has.)
                if (placement_instance(id) != leaf)
                    return nullptr;
                continue;
            }
            if (change.klass != le::ChangeKlass::Instance)
                return nullptr;
            const le::InstanceId id{change.index, change.generation};
            const le::InstanceData *instance = root.get_instance(id);
            const std::vector<Index> leaves = instances_of(id);
            // One that is no leaf may be a block, or of a design that isn't used.
            if (!instance || leaves.empty())
                return nullptr;
            const le::DesignData *design = root.get_design(instance->reference_design);
            LeafCells::Leaf now{.design = instance->reference_design};
            for (const auto &library : libraries_->libraries())
                if (design && (now.cell = library->cell(design->name)))
                {
                    now.library = library.get();
                    break;
                }
            for (const Index leaf : leaves)
            {
                const FlatInstance &flat = instances_[leaf];
                const HierInstance &hier = hier_[flat.hier_parent];
                if (instance->schematic != hier.schematic || flat.name != join_name(hier.name, instance->name))
                    return nullptr;
                const LeafCells::Leaf &old = (out ? *out : *cells).leaves[leaf];
                if (old.cell == now.cell && old.design == now.design)
                    continue;
                if (!flat.shape || !now.cell || !alike(*flat.shape, *now.cell))
                    return nullptr;
                if (!out)
                    out = std::make_shared<LeafCells>(*cells);
                out->leaves[leaf] = now;
            }
        }
        return out ? out : cells;
    }

    NetlistStats FlatNetlist::stats() const
    {
        NetlistStats stats{.hier_instances = hier_.size() - 1, .instances = instances_.size(), .ports = ports_.size(), .nets = nets_.size()};
        for (const FlatInstance &instance : instances_)
        {
            stats.black_boxes += instance.black_box();
            stats.placed += instance.placement.valid();
        }
        stats.pins = pins_.size() - ports_.size();
        return stats;
    }

    std::string FlatNetlist::pin_name(Index pin) const
    {
        const FlatPin &p = pins_[pin];
        return p.is_port() ? p.name : join_name(instances_[p.instance].name, p.name);
    }

    const FlatNetlist::Names &FlatNetlist::names() const
    {
        std::call_once(names_once_,
                       [this]
                       {
                           auto names = std::make_unique<Names>();
                           for (Index i = 0; i < instances_.size(); ++i)
                               names->instances.sorted.emplace_back(instances_[i].name, i);
                           for (Index i = 1; i < hier_.size(); ++i)
                               names->hier.sorted.emplace_back(hier_[i].name, i);
                           for (Index i = 0; i < pins_.size(); ++i)
                           {
                               (pins_[i].is_port() ? names->ports : names->pins).sorted.emplace_back(pin_name(i), i);
                               if (!pins_[i].is_port() && pins_[i].pin.valid())
                                   names->pins_by_id.emplace(Key{instances_[pins_[i].instance].hier_parent, pins_[i].pin.index}, i);
                           }
                           for (Index i = 0; i < hier_pins_.size(); ++i)
                               names->hier_pins.sorted.emplace_back(hier_pins_[i].name, i);
                           for (Index i = 0; i < nets_.size(); ++i)
                           {
                               names->nets.sorted.emplace_back(nets_[i].name, i);
                               for (const std::string &alias : nets_[i].aliases)
                                   names->nets.sorted.emplace_back(alias, i);
                           }
                           for (Names::Table *table : {&names->instances, &names->hier, &names->pins, &names->ports, &names->hier_pins, &names->nets})
                               table->finish();
                           names_ = std::move(names);
                       });
        return *names_;
    }

    namespace
    {
        Index exact(const FlatNetlist::Names::Table &table, std::string_view name)
        {
            auto it = table.exact.find(name);
            return it == table.exact.end() ? none : it->second;
        }

        // A glob's literal text before its first wildcard, unescaped, and
        // whether the whole glob is literal.
        std::pair<std::string, bool> literal_prefix(std::string_view glob)
        {
            std::string prefix;
            for (std::size_t i = 0; i < glob.size(); ++i)
            {
                const char c = glob[i];
                if (c == '\\' && i + 1 < glob.size())
                    prefix += glob[++i];
                else if (c == '*' || c == '?' || c == '[')
                    return {prefix, false};
                else
                    prefix += c;
            }
            return {prefix, true};
        }

        std::vector<Index> match(const FlatNetlist::Names::Table &table, const util::Pattern &pattern, bool dedupe = false)
        {
            std::vector<Index> out;
            auto begin = table.sorted.begin(), end = table.sorted.end();
            if (!pattern.nocase() && pattern.kind() != util::Pattern::Kind::regexp)
            {
                if (pattern.kind() == util::Pattern::Kind::exact)
                {
                    if (Index i = exact(table, pattern.text()); i != none)
                        out.push_back(i);
                    return out;
                }
                auto [prefix, literal] = literal_prefix(pattern.text());
                if (literal)
                {
                    if (Index i = exact(table, prefix); i != none)
                        out.push_back(i);
                    return out;
                }
                const std::size_t slash = prefix.rfind('/');
                prefix.resize(slash == std::string::npos ? 0 : slash + 1);
                begin = std::ranges::lower_bound(table.sorted, prefix, {}, &std::pair<std::string, Index>::first);
                end = std::find_if(begin, table.sorted.end(), [&](const auto &entry) { return !entry.first.starts_with(prefix); });
            }
            std::unordered_set<Index> seen;
            for (auto it = begin; it != end; ++it)
                if (pattern.matches(it->first) && (!dedupe || seen.insert(it->second).second))
                    out.push_back(it->second);
            return out;
        }
    }

    Index FlatNetlist::find_instance(std::string_view name) const { return exact(names().instances, name); }
    Index FlatNetlist::find_hier_instance(std::string_view name) const { return exact(names().hier, name); }
    Index FlatNetlist::find_pin(std::string_view name) const
    {
        return name.find('/') == std::string_view::npos ? find_port(name) : exact(names().pins, name);
    }
    Index FlatNetlist::find_port(std::string_view name) const { return exact(names().ports, name); }
    Index FlatNetlist::find_hier_pin(std::string_view name) const { return exact(names().hier_pins, name); }
    Index FlatNetlist::find_net(std::string_view name) const { return exact(names().nets, name); }

    std::vector<Index> FlatNetlist::match_instances(const util::Pattern &pattern) const { return match(names().instances, pattern); }
    std::vector<Index> FlatNetlist::match_hier_instances(const util::Pattern &pattern) const { return match(names().hier, pattern); }
    std::vector<Index> FlatNetlist::match_pins(const util::Pattern &pattern) const { return match(names().pins, pattern); }
    std::vector<Index> FlatNetlist::match_ports(const util::Pattern &pattern) const { return match(names().ports, pattern); }
    std::vector<Index> FlatNetlist::match_nets(const util::Pattern &pattern) const { return match(names().nets, pattern, true); }

    Index FlatNetlist::hier_instance(const le::Occurrence &path) const
    {
        Index hier = 0;
        for (le::InstanceId id : path.path)
        {
            auto it = hier_children_.find(Key{hier, id.index});
            if (it == hier_children_.end() || hier_[it->second].instance != id)
                return none;
            hier = it->second;
        }
        return hier;
    }

    Index FlatNetlist::instance(const le::OccurrenceOf<le::InstanceId> &occurrence) const
    {
        const Index hier = hier_instance(occurrence.occurrence);
        if (hier == none)
            return none;
        auto it = leaves_.find(Key{hier, occurrence.id.index});
        return it == leaves_.end() || instances_[it->second].instance != occurrence.id ? none : it->second;
    }

    Index FlatNetlist::pin(const le::OccurrenceOf<le::PinId> &occurrence) const
    {
        // The occurrence names the Pin's Schematic, not its instance: look
        // it up by (hierarchical occurrence, Pin).
        const Index hier = hier_instance(occurrence.occurrence);
        if (hier == none)
            return none;
        const Names &n = names();
        auto it = n.pins_by_id.find(Key{hier, occurrence.id.index});
        return it == n.pins_by_id.end() || pins_[it->second].pin != occurrence.id ? none : it->second;
    }

    Index FlatNetlist::net(const le::OccurrenceOf<le::NetId> &occurrence) const
    {
        const Index hier = hier_instance(occurrence.occurrence);
        if (hier == none)
            return none;
        auto it = net_segments_.find(Key{hier, occurrence.id.index});
        return it == net_segments_.end() ? none : it->second;
    }

    Index FlatNetlist::port(le::PortId port) const
    {
        auto it = port_pins_.find(port.index);
        return it == port_pins_.end() || pins_[it->second].port != port ? none : it->second;
    }

    le::Occurrence FlatNetlist::path(Index hier) const
    {
        le::Occurrence out;
        for (; hier != none && hier != 0; hier = hier_[hier].parent)
            out.path.push_back(hier_[hier].instance);
        std::ranges::reverse(out.path);
        return out;
    }

    le::OccurrenceOf<le::InstanceId> FlatNetlist::occurrence(Index instance) const
    {
        return {instances_[instance].instance, path(instances_[instance].hier_parent)};
    }

    le::OccurrenceOf<le::PinId> FlatNetlist::pin_occurrence(Index pin) const
    {
        const FlatPin &p = pins_[pin];
        if (p.is_port())
            return {p.pin, {}};
        return {p.pin, path(instances_[p.instance].hier_parent)};
    }

    le::OccurrenceOf<le::NetId> FlatNetlist::net_occurrence(Index net) const { return {nets_[net].net, path(nets_[net].hier)}; }

    std::vector<Index> FlatNetlist::instances_of(le::InstanceId instance) const
    {
        auto it = instance_occurrences_.find(instance.index);
        if (it == instance_occurrences_.end() || instances_[it->second.front()].instance != instance)
            return {};
        return it->second;
    }

    Index FlatNetlist::placement_instance(le::PlacementId placement) const
    {
        auto it = placements_.find(placement.index);
        return it == placements_.end() || instances_[it->second].placement != placement ? none : it->second;
    }

    le::DesignId default_top(const le::Root &root, le::LayoutId current_layout, le::SchematicId current_schematic)
    {
        if (const le::LayoutData *layout = root.get_layout(current_layout); layout && root.get_design(layout->design))
            return layout->design;
        if (const le::SchematicData *schematic = root.get_schematic(current_schematic); schematic && root.get_design(schematic->design))
            return schematic->design;
        return {};
    }
}
