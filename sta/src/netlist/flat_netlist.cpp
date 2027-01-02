#include "netlist/flat_netlist.hpp"

#include "util/held_messages.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <set>
#include <span>
#include <unordered_set>

namespace sta::netlist
{
    bool FlatPin::drives() const
    {
        if (deleted)
            return false;
        if (is_port())
            return direction == PinDirection::input || direction == PinDirection::inout;
        return direction == PinDirection::output || direction == PinDirection::inout;
    }

    bool FlatPin::loads() const
    {
        if (deleted)
            return false;
        if (is_port())
            return direction == PinDirection::output || direction == PinDirection::inout;
        return direction == PinDirection::input || direction == PinDirection::inout;
    }

    bool alike(const le::liberty::CompiledCell &a, const le::liberty::CompiledCell &b)
    {
        if (&a == &b)
            return true;
        const auto same_function = [](const std::shared_ptr<const le::liberty::Function> &f, const std::shared_ptr<const le::liberty::Function> &g)
        {
            if (!f || !g)
                return !f && !g;
            return f->root() == g->root() && f->variables() == g->variables() &&
                   std::ranges::equal(f->nodes(), g->nodes(), [](const auto &m, const auto &n) { return m.op == n.op && m.a == n.a && m.b == n.b; });
        };
        const auto same_pin = [&](const le::liberty::CompiledPin &p, const le::liberty::CompiledPin &q)
        {
            return p.name == q.name && p.direction == q.direction && p.is_clock == q.is_clock && same_function(p.function, q.function) &&
                   same_function(p.three_state, q.three_state);
        };
        const auto same_arc = [](const le::liberty::CompiledArc &x, const le::liberty::CompiledArc &y)
        {
            // Which transitions an arc passes depends on the tables it has.
            const auto same_kind = [&](le::LibertyTableKind kind) { return !x.table(kind) == !y.table(kind); };
            return x.from_pin == y.from_pin && x.to_pin == y.to_pin && x.timing_type == y.timing_type && x.timing_sense == y.timing_sense && x.when == y.when &&
                   same_kind(le::LibertyTableKind::CELL_RISE) && same_kind(le::LibertyTableKind::CELL_FALL);
        };
        return a.register_class == b.register_class && a.is_clock_gate == b.is_clock_gate && std::ranges::equal(a.pins, b.pins, same_pin) &&
               std::ranges::equal(a.arcs, b.arcs, same_arc) &&
               std::ranges::equal(a.pg_pins, b.pg_pins, {}, &le::liberty::CompiledPgPin::name, &le::liberty::CompiledPgPin::name);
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
    }

    namespace
    {
        void check_pin(const FlatNetlist &n, Index p, util::HeldMessages &messages)
        {
            const FlatPin &pin = n.pins()[p];
            if (!pin.is_port() && pin.net == none && pin.direction == PinDirection::input && !n.instances()[pin.instance].black_box())
                messages.report("STA-LNK-004", util::Severity::warning, std::format("input pin {} is unconnected", n.pin_name(p)));
        }

        void check_net(const FlatNetlist &n, const FlatNet &net, util::HeldMessages &messages)
        {
            std::size_t drivers = 0, three_state = 0, loads = 0;
            for (Index p : net.pins)
            {
                const FlatPin &pin = n.pins()[p];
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
                    if (n.pins()[p].drives() && n.pins()[p].direction != PinDirection::inout)
                        names += " " + n.pin_name(p);
                messages.report("STA-LNK-005", util::Severity::error,
                                std::format("net {} has {} drivers and they aren't all three-state:{}", net.name, drivers, names));
            }
            else if (drivers == 0 && loads > 0 &&
                     std::ranges::none_of(net.pins, [&](Index p) { return n.pins()[p].direction == PinDirection::inout ||
                                                                          n.pins()[p].direction == PinDirection::unknown; }))
                messages.report("STA-LNK-006", util::Severity::warning, std::format("net {} has loads and no driver", net.name));
        }

        // A leaf's pins, connected to nothing yet, as `cell` has them. How many of
        // them have a database Pin.
        std::size_t each_signal_pin(const le::Root &root, le::InstanceId id, const le::liberty::CompiledCell &cell, Index leaf, auto fn)
        {
            // Going through a cell's few Pins is faster than looking each up by name.
            constexpr std::size_t few = 16;
            const auto &pins = root.get_instance_pins(id);
            std::array<const le::PinData *, few> data{};
            if (pins.size() <= few)
                std::ranges::transform(pins, data.begin(), [&](le::PinId p) { return root.get_pin(p); });
            const auto find = [&](const std::string &name) -> std::pair<le::PinId, const le::PinData *>
            {
                if (pins.size() > few)
                {
                    const le::PinId p = root.get_pin_by_name(id, name);
                    return {p, root.get_pin(p)};
                }
                for (std::size_t i = 0; i < pins.size(); ++i)
                    if (data[i] && data[i]->name == name)
                        return {pins[i], data[i]};
                return {};
            };
            std::size_t found = 0;
            for (std::size_t i = 0; i < cell.pins.size(); ++i)
            {
                const le::liberty::CompiledPin &lib_pin = cell.pins[i];
                const PinDirection direction = from_liberty(lib_pin.direction);
                if (direction == PinDirection::internal)
                    continue;
                const auto [p, pin] = find(lib_pin.name);
                found += pin != nullptr;
                fn(FlatPin{.instance = leaf,
                           .pin = pin ? p : le::PinId{},
                           .lib_pin = static_cast<int>(i),
                           .direction = direction,
                           .three_state = lib_pin.three_state != nullptr,
                           .name = lib_pin.name},
                   pin ? pin->net : le::NetId{});
            }
            return found;
        }
        // Its database Pins the cell has no signal pin for: its supplies, or a mismatch.
        void each_other_pin(const le::Root &root, le::InstanceId id, const std::string &name, const le::liberty::CompiledCell &cell, Index leaf,
                            util::HeldMessages &messages, auto fn)
        {
            for (le::PinId p : root.get_instance_pins(id))
            {
                const le::PinData *pin = root.get_pin(p);
                if (!pin || cell.pin(pin->name) >= 0)
                    continue;
                const auto pg = std::ranges::find(cell.pg_pins, pin->name, &le::liberty::CompiledPgPin::name);
                if (pg != cell.pg_pins.end())
                    fn(PgConnection{.instance = leaf, .pin = p, .pg_pin = static_cast<int>(pg - cell.pg_pins.begin())}, pin->net);
                else
                    messages.report("STA-LNK-007", util::Severity::warning, std::format("{}: cell {} has no pin {}", name, cell.name, pin->name));
            }
        }
    }

    // What was linked, in the order of full names and then of index: a look-up is a binary
    // search that reads the names where they are, since a million cells have hundreds of
    // megabytes of them. Each order is made when it is first asked for.
    struct FlatNetlist::Names
    {
        struct Order
        {
            std::once_flag once;
            std::vector<Index> indexes;
        };
        Order instances, hier, pins, ports, hier_pins;
        // The leaf pins of database Pins, by hierarchical occurrence and Pin index.
        Order pins_by_id;
        struct
        {
            std::once_flag once;
            // A net, and which of its names: 0 its own, else one of its aliases.
            std::vector<std::pair<Index, Index>> names;
        } nets;
    };

    // Builds a FlatNetlist (plan §5.2). Which nets are one is Layout Engine's
    // connectivity's to say; what is added here is the Liberty cells, the names
    // and an order that following an edit can keep.
    class Linker
    {
    public:
        Linker(const le::ReadView &view, const LinkOptions &options, util::MessageLog *messages, FlatNetlist &out)
            : view_(view), root_(view.root()), options_(options), messages_(messages), out_(out), linked_(*out.linked_)
        {
        }

        Result<void> run()
        {
            const le::DesignData *top = root_.get_design(options_.top);
            if (!top)
                return fail("STA-LNK-001", "no design to link: give -top, or make a Layout or Schematic current");
            linked_.options = options_;
            linked_.top_name = top->name;
            const le::SchematicId schematic = root_.get_design_schematic(options_.top);
            if (!schematic.valid())
                return fail("STA-LNK-001", std::format("design {} has no Schematic: read its Verilog netlist first", top->name));

            // Liberty cells by name, the first library loaded winning.
            const auto &libraries = linked_.libraries->libraries();
            for (const auto &library : libraries)
                for (const le::liberty::CompiledCell &cell : library->cells())
                    cells_.try_emplace(cell.name, library.get(), &cell);

            // (Held until the link is done, so before anything can write: it
            // would be copied then.)
            auto connectivity = view_.connectivity(options_.top, {.leaf_designs = bound_designs()});
            if (!connectivity)
                return fail("STA-LNK-009", connectivity.error());
            flat_ = std::move(*connectivity);
            for (Index hier = 1; hier < flat_->hiers().size(); ++hier)
                hiers_.emplace(FlatNetlist::Key{flat_->hiers()[hier].parent, flat_->hiers()[hier].instance.index}, hier);

            instances_.reserve(flat_->leaves().size());
            pins_.reserve(flat_->pins().size() + flat_->ports().size());
            linked_.leaves.reserve(flat_->leaves().size());
            linked_.instance_occurrences.reserve(flat_->leaves().size());
            linked_.net_segments.reserve(flat_->nets().size());
            linked_.hier.push_back(HierInstance{.parent = none, .design = options_.top, .schematic = schematic});
            flat_hier_.push_back(0);
            add_ports(schematic);
            walk(0);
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
            make_nets();
            out_.kept_ = {static_cast<Index>(instances_.size()), static_cast<Index>(pins_.size()), static_cast<Index>(nets_.size())};
            out_.top_instances_ = root_.get_schematic_instances(schematic).size();
            out_.top_nets_ = root_.get_schematic_nets(schematic).size();
            linked_.instances = util::Chunks(std::move(instances_));
            linked_.pins = util::Chunks(std::move(pins_));
            linked_.nets = util::Chunks(std::move(nets_));
            place();
            out_.instances_ = linked_.instances;
            out_.pins_ = linked_.pins;
            out_.nets_ = linked_.nets;
            leaf_cells_.libraries = linked_.libraries;
            out_.linked_cells_ = std::make_shared<const LeafCells>(std::move(leaf_cells_));
            // The connectivity checks, reported once per link.
            for (Index p = 0; p < out_.pins_.size(); ++p)
                check_pin(out_, p, pending_);
            for (const FlatNet &net : out_.nets_)
                check_net(out_, net, pending_);
            // Reported only for a netlist that was made.
            pending_.send(messages_);
            return {};
        }

    private:
        // Designs with a netlist of their own that a Liberty cell stands for.
        std::vector<le::DesignId> bound_designs() const
        {
            std::vector<le::DesignId> out;
            root_.for_each_schematic_id(
                [&](le::SchematicId id)
                {
                    const le::DesignId design = root_.get_schematic(id)->design;
                    if (const le::DesignData *data = root_.get_design(design); data && cells_.contains(data->name) && !root_.get_schematic_instances(id).empty())
                        out.push_back(design);
                });
            return out;
        }

        // The connectivity's net of `net` in occurrence `hier`, which make_nets()
        // replaces by the flat net; none for an unset or foreign one.
        Index connected(Index hier, le::NetId net) const { return flat_->net(flat_hier_[hier], net); }

        void walk(Index hier)
        {
            // Copied: linked_.hier grows below.
            const le::SchematicId schematic = linked_.hier[hier].schematic;
            const std::string prefix = linked_.hier[hier].name;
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
                if (const auto child = hiers_.find(FlatNetlist::Key{flat_hier_[hier], id.index}); child != hiers_.end())
                {
                    const Index h = static_cast<Index>(linked_.hier.size());
                    linked_.hier.push_back(HierInstance{.parent = hier,
                                                      .instance = id,
                                                      .design = instance->reference_design,
                                                      .schematic = flat_->hiers()[child->second].schematic,
                                                      .name = name,
                                                      .depth = linked_.hier[hier].depth + 1});
                    flat_hier_.push_back(child->second);
                    linked_.hier_children.emplace(FlatNetlist::Key{hier, id.index}, h);
                    add_hier_pins(hier, h, id);
                    walk(h);
                    continue;
                }
                add_black_box(hier, id, *instance, name, design->name);
            }
        }

        void add_hier_pins(Index parent, Index child, le::InstanceId id)
        {
            for (le::PinId p : root_.get_instance_pins(id))
            {
                const le::PinData *pin = root_.get_pin(p);
                if (!pin)
                    continue;
                linked_.hier_pins.push_back(HierPin{
                    .hier_instance = child, .pin = p, .name = join_name(linked_.hier[child].name, pin->name), .net = connected(parent, pin->net)});
                if (!root_.get_port(root_.get_port_by_name(linked_.hier[child].schematic, pin->name)))
                    warn("STA-LNK-008", std::format("{}: design {} has no port {}", linked_.hier_pins.back().name,
                                                    root_.get_design(linked_.hier[child].design)->name, pin->name));
            }
        }

        void add_leaf(Index hier, le::InstanceId id, const le::InstanceData &instance, const std::string &name,
                      const le::liberty::CompiledLibrary *library, const le::liberty::CompiledCell *cell)
        {
            const Index index = static_cast<Index>(instances_.size());
            FlatInstance flat{.hier_parent = hier,
                              .instance = id,
                              .name = name,
                              .shape = cell,
                              .first_pin = static_cast<Index>(pins_.size())};
            const std::size_t found = each_signal_pin(root_, id, *cell, index,
                                                      [&](FlatPin pin, le::NetId net)
                                                      {
                                                          pin.net = connected(hier, net);
                                                          pins_.push_back(std::move(pin));
                                                      });
            flat.pin_count = static_cast<Index>(pins_.size()) - flat.first_pin;
            if (found < root_.get_instance_pins(id).size())
                each_other_pin(root_, id, name, *cell, index, pending_,
                               [&](PgConnection pg, le::NetId net)
                               {
                                   pg.net = connected(hier, net);
                                   out_.pg_.push_back(pg);
                               });
            linked_.leaves.emplace(FlatNetlist::Key{hier, id.index}, index);
            linked_.instance_occurrences[id.index].push_back(index);
            instances_.push_back(std::move(flat));
            leaf_cells_.leaves.push_back({.cell = cell, .library = library, .design = instance.reference_design});
        }

        void add_black_box(Index hier, le::InstanceId id, const le::InstanceData &instance, const std::string &name,
                           const std::string &design_name)
        {
            warn("STA-LNK-003", std::format("{}: {} is a black box (no Liberty cell and no netlist); its pins have no timing arcs",
                                            name, design_name));
            const Index index = static_cast<Index>(instances_.size());
            FlatInstance flat{.hier_parent = hier,
                              .instance = id,
                              .name = name,
                              .first_pin = static_cast<Index>(pins_.size())};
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
                pins_.push_back(FlatPin{.instance = index, .pin = p, .net = connected(hier, pin->net), .direction = direction, .name = pin->name});
            }
            flat.pin_count = static_cast<Index>(pins_.size()) - flat.first_pin;
            linked_.leaves.emplace(FlatNetlist::Key{hier, id.index}, index);
            linked_.instance_occurrences[id.index].push_back(index);
            instances_.push_back(std::move(flat));
            leaf_cells_.leaves.push_back({.design = instance.reference_design});
        }

        void add_ports(le::SchematicId schematic)
        {
            for (le::PortId id : root_.get_schematic_ports(schematic))
            {
                const le::PortData *port = root_.get_port(id);
                if (!port)
                    continue;
                const Index index = static_cast<Index>(pins_.size());
                pins_.push_back(FlatPin{.port = id, .net = flat_->ports()[flat_->port(id)].net, .direction = from_signal(port->direction), .name = port->name});
                linked_.ports.push_back(index);
                linked_.port_pins.emplace(id.index, index);
            }
        }

        void make_nets()
        {
            // The top's own come last, in its Schematic's order, so that a net
            // added there is the last one.
            std::vector<Index> flat_net(flat_->nets().size(), none);
            Index count = 0;
            for (Index hier = static_cast<Index>(linked_.hier.size()); hier-- > 0;)
                for (const le::NetId id : root_.get_schematic_nets(linked_.hier[hier].schematic))
                    if (Index &net = flat_net[connected(hier, id)]; net == none)
                        net = count++;
            nets_.resize(count);
            for (Index hier = 0; hier < linked_.hier.size(); ++hier)
                for (const le::NetId id : root_.get_schematic_nets(linked_.hier[hier].schematic))
                {
                    const Index from = connected(hier, id);
                    FlatNet &net = nets_[flat_net[from]];
                    net.segments.emplace_back(hier, id);
                    linked_.net_segments.emplace(FlatNetlist::Key{hier, id.index}, flat_net[from]);
                    std::string full = join_name(linked_.hier[hier].name, root_.get_net(id)->name);
                    if (flat_->nets()[from].canonical != le::FlatConnectivity::Segment{.hier = flat_hier_[hier], .net = id})
                    {
                        net.aliases.push_back(std::move(full));
                        continue;
                    }
                    net.name = std::move(full);
                    net.hier = hier;
                    net.net = id;
                }
            const auto renumber = [&](auto &item)
            {
                if (item.net != none)
                    item.net = flat_net[item.net];
            };
            for (Index p = 0; p < pins_.size(); ++p)
            {
                renumber(pins_[p]);
                if (pins_[p].net != none)
                    nets_[pins_[p].net].pins.push_back(p);
            }
            std::ranges::for_each(linked_.hier_pins, renumber);
            std::ranges::for_each(out_.pg_, renumber);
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
                linked_.instances.edit(leaf).placement = id;
                linked_.placements.emplace(id.index, leaf);
            }
        }

        void warn(std::string_view id, std::string text) { pending_.report(id, util::Severity::warning, std::move(text)); }

        const le::ReadView &view_;
        const le::Root &root_;
        const LinkOptions &options_;
        util::MessageLog *messages_;
        FlatNetlist &out_;
        FlatNetlist::Linked &linked_;
        std::vector<FlatInstance> instances_;
        std::vector<FlatPin> pins_;
        std::vector<FlatNet> nets_;
        std::unordered_map<std::string_view, std::pair<const le::liberty::CompiledLibrary *, const le::liberty::CompiledCell *>> cells_;
        LeafCells leaf_cells_;
        std::shared_ptr<const le::FlatConnectivity> flat_;
        // Its hierarchical occurrences, by its parent and the Instance; and which
        // of them each of ours is.
        std::unordered_map<FlatNetlist::Key, Index, FlatNetlist::KeyHash> hiers_;
        std::vector<Index> flat_hier_;
        std::vector<std::string> placeholders_;
        util::HeldMessages pending_;
    };

    Result<std::shared_ptr<const FlatNetlist>> FlatNetlist::link(const le::ReadView &view,
                                                                  std::shared_ptr<const le::liberty::CompiledLibraries> libraries,
                                                                  const LinkOptions &options, util::MessageLog *messages)
    {
        auto netlist = std::make_shared<FlatNetlist>();
        netlist->linked_ = std::make_shared<Linked>();
        netlist->linked_->libraries = std::move(libraries);
        Linker linker(view, options, messages, *netlist);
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
        return leaf_of(0, placement.instance);
    }

    // Makes the next netlist from the last one (FlatNetlist::follow()). It reads
    // the database as it is now, for the objects that changed; what happened to
    // them in between doesn't matter.
    class Follower
    {
    public:
        Follower(const FlatNetlist::Followed &last, const le::Root &root, util::HeldMessages &messages)
            : last_(*last.netlist), cells_(last.cells), root_(root), messages_(messages)
        {
        }

        // False when it takes a new link.
        bool run(std::span<const le::ChangeLogEntry> changes)
        {
            using K = le::ChangeKlass;
            const auto parent_of = [&](const le::ChangeLogEntry &change, K klass)
            { return change.parent.klass == klass ? std::optional(ObjectKey{change.parent.index, change.parent.generation}) : std::nullopt; };
            for (const le::ChangeLogEntry &change : changes)
            {
                const ObjectKey key{change.index, change.generation};
                switch (change.klass)
                {
                case K::Design:
                    // Nothing linked is of a design made since, unless its own change says so.
                    if (change.op != le::ChangeOp::CREATE)
                        return false;
                    break;
                case K::Instance:
                    instances_.insert(key);
                    break;
                case K::Net:
                    if (const auto parent = parent_of(change, K::Schematic); parent != ObjectKey{top().index, top().generation})
                        return false;
                    nets_.insert(key);
                    break;
                case K::Pin:
                {
                    const le::PinData *pin = root_.get_pin(le::PinId{change.index, change.generation});
                    const auto parent = parent_of(change, K::Instance);
                    if (!pin && !parent)
                        return false;
                    if (parent)
                        pins_of_.insert(*parent);
                    if (pin)
                        pins_of_.insert(ObjectKey{pin->instance.index, pin->instance.generation});
                    break;
                }
                case K::Placement:
                    placements_.insert(key);
                    break;
                default:
                    return false;
                }
            }
            return read_instances() && read_nets() && read_pins() && (same_netlist() || patch()) && same_order() && place();
        }

        // Null when the netlist is the same.
        std::shared_ptr<const FlatNetlist> netlist()
        {
            if (next_)
                next_->linked_cells_ = cells_;
            return next_;
        }
        const std::shared_ptr<const LeafCells> &cells() const { return cells_; }

    private:
        using ObjectKey = std::pair<std::uint32_t, std::uint32_t>; // index, generation

        const FlatNetlist &last_;
        std::shared_ptr<const LeafCells> cells_;
        const le::Root &root_;
        util::HeldMessages &messages_;
        std::set<ObjectKey> instances_, nets_, pins_of_, placements_;
        std::set<ObjectKey> blocks_;
        // Leaves and nets deleted, by descending index, and whether those are the last
        // ones, which leave nothing behind; brought back, in order; and added, in order.
        std::vector<Index> gone_instances_, gone_nets_;
        bool last_instances_ = true, last_nets_ = true;
        std::vector<std::pair<Index, LeafCells::Leaf>> back_instances_;
        std::vector<Index> back_nets_;
        std::vector<std::pair<le::InstanceId, LeafCells::Leaf>> new_instances_;
        std::vector<le::NetId> new_nets_;
        // A leaf's pin on another net or of another Pin.
        struct Move
        {
            Index pin;
            Index hier;
            le::NetId net;
            le::PinId id;
        };
        std::vector<Move> moves_;
        std::shared_ptr<LeafCells> own_cells_;
        std::shared_ptr<FlatNetlist> next_;

        le::SchematicId top() const { return last_.linked_->hier.front().schematic; }

        LeafCells &own_cells()
        {
            if (!own_cells_)
                cells_ = own_cells_ = std::make_shared<LeafCells>(*cells_);
            return *own_cells_;
        }
        FlatNetlist &next()
        {
            if (!next_)
                next_ = std::make_shared<FlatNetlist>(last_);
            return *next_;
        }

        bool is_block(ObjectKey key)
        {
            if (blocks_.empty())
                for (const HierInstance &hier : last_.linked_->hier) // (the top's has no Instance)
                    blocks_.emplace(hier.instance.index, hier.instance.generation);
            return blocks_.contains(key);
        }

        // The cell an Instance's design is, as linking finds it.
        LeafCells::Leaf cell_of(const le::InstanceData &instance) const
        {
            LeafCells::Leaf out{.design = instance.reference_design};
            if (const le::DesignData *design = root_.get_design(instance.reference_design))
                for (const auto &library : last_.libraries().libraries())
                    if ((out.cell = library->cell(design->name)))
                    {
                        out.library = library.get();
                        break;
                    }
            return out;
        }

        // Whether `gone` are the last of `size`, which it sorts by descending index.
        static bool last_of(std::vector<Index> &gone, std::size_t size)
        {
            std::ranges::sort(gone, std::greater());
            for (std::size_t i = 0; i < gone.size(); ++i)
                if (gone[i] + 1 + i != size)
                    return false;
            return true;
        }
        // Whether a list of the top Schematic has what the netlist has of it, in the same order.
        template <typename Id>
        static bool in_order(const std::vector<Id> &list, const auto &all, auto id_of)
        {
            auto at = list.begin();
            for (const auto &one : all)
                if (const Id id = id_of(one); id.valid() && (at = std::find(at, list.end(), id)) == list.end())
                    return false;
            return true;
        }
        // Whether a list of the top Schematic is what it was but for `gone` fewer, `back`
        // more, and `added` at its end; gives those to `each`, in order.
        template <typename Id>
        static bool added_last(const std::vector<Id> &list, std::size_t before, std::size_t gone, std::size_t back, const std::set<ObjectKey> &added, auto each)
        {
            if (list.size() != before - gone + back + added.size())
                return false;
            for (std::size_t i = list.size() - added.size(); i < list.size(); ++i)
                if (!added.contains(ObjectKey{list[i].index, list[i].generation}) || !each(list[i]))
                    return false;
            return true;
        }

        bool read_instances()
        {
            std::set<ObjectKey> added;
            for (const ObjectKey &key : instances_)
            {
                const le::InstanceId id{key.first, key.second};
                const le::InstanceData *instance = root_.get_instance(id);
                const std::vector<Index> leaves = last_.instances_of(id);
                if (leaves.empty())
                {
                    // A block, or one of a Schematic that isn't used, or isn't yet.
                    if (is_block(key) || (instance && instance->schematic != top()))
                        return false;
                    if (!instance)
                        continue;
                    const Index before = last_.leaf_of(0, id, true);
                    if (before == none)
                    {
                        added.insert(key);
                        continue;
                    }
                    const LeafCells::Leaf now = cell_of(*instance);
                    if (const FlatInstance &flat = last_.instances()[before]; instance->name != flat.name || !now.cell || !alike(*flat.was, *now.cell))
                        return false;
                    back_instances_.emplace_back(before, now);
                    continue;
                }
                if (!instance)
                {
                    if (last_.instances()[leaves.front()].hier_parent != 0)
                        return false;
                    gone_instances_.push_back(leaves.front());
                    continue;
                }
                const LeafCells::Leaf now = cell_of(*instance);
                for (const Index leaf : leaves)
                {
                    const FlatInstance &flat = last_.instances()[leaf];
                    const HierInstance &hier = last_.hier_instances()[flat.hier_parent];
                    if (instance->schematic != hier.schematic || flat.name != join_name(hier.name, instance->name))
                        return false;
                    const LeafCells::Leaf &old = cells_->leaves[leaf];
                    if (old.cell == now.cell && old.design == now.design)
                        continue;
                    if (!flat.shape || !now.cell || !alike(*flat.shape, *now.cell))
                        return false;
                    own_cells().leaves[leaf] = now;
                }
            }
            last_instances_ = last_of(gone_instances_, last_.instances().size());
            return (last_instances_ || std::ranges::none_of(gone_instances_, [&](Index leaf) { return last_.instances()[leaf].black_box(); })) &&
                   added_last(root_.get_schematic_instances(top()), last_.top_instances_, gone_instances_.size(), back_instances_.size(), added,
                              [&](le::InstanceId id)
                              {
                                  new_instances_.emplace_back(id, cell_of(*root_.get_instance(id)));
                                  return new_instances_.back().second.cell != nullptr;
                              });
        }

        bool read_nets()
        {
            std::set<ObjectKey> added;
            for (const ObjectKey &key : nets_)
            {
                const le::NetId id{key.first, key.second};
                const le::NetData *net = root_.get_net(id);
                const Index linked = last_.net_of(0, id);
                if (net && net->joined_to.valid())
                    return false;
                if (linked == none)
                {
                    if (!net)
                        continue;
                    const Index before = last_.net_of(0, id, true);
                    if (before == none)
                    {
                        added.insert(key);
                        continue;
                    }
                    if (net->name != last_.nets()[before].name || net->schematic != top() || !le::net_ports(root_, id).empty())
                        return false;
                    back_nets_.push_back(before);
                    read_pins_on(id);
                    continue;
                }
                // One of several segments may have been joined to them by its own Net.
                const FlatNet &flat = last_.nets()[linked];
                if (flat.segments.size() != 1 || (net && (net->name != flat.name || net->schematic != top())))
                    return false;
                if (!net)
                {
                    // A port may have been on it by its name only.
                    if (std::ranges::any_of(flat.pins, [&](Index p) { return last_.pins()[p].is_port(); }))
                        return false;
                    gone_nets_.push_back(linked);
                    // Its Pins still name it, and no change is listed for them.
                    for (const Index p : flat.pins)
                        read_pins_of(last_.instances()[last_.pins()[p].instance].instance);
                }
            }
            last_nets_ = last_of(gone_nets_, last_.nets().size());
            if (!gone_nets_.empty())
            {
                // Blocks' pins, and supplies, which aren't among a net's pins.
                std::vector<bool> gone(last_.nets().size());
                for (const Index net : gone_nets_)
                    gone[net] = true;
                const auto on_one = [&](const auto &pin) { return pin.net != none && gone[pin.net]; };
                if (std::ranges::any_of(last_.hier_pins(), on_one) || std::ranges::any_of(last_.pg_connections(), on_one))
                    return false;
            }
            return added_last(root_.get_schematic_nets(top()), last_.top_nets_, gone_nets_.size(), back_nets_.size(), added,
                              [&](le::NetId id)
                              {
                                  new_nets_.push_back(id);
                                  read_pins_on(id); // (brought back, it has some)
                                  return le::net_ports(root_, id).empty();
                              });
        }

        bool read_pins()
        {
            for (const ObjectKey &key : pins_of_)
            {
                const le::InstanceId id{key.first, key.second};
                const std::vector<Index> leaves = last_.instances_of(id);
                if (leaves.empty() && is_block(key))
                    return false;
                if (!root_.get_instance(id))
                    continue; // gone, or never linked
                if (leaves.empty() && !instances_.contains(key))
                    return false; // of a Schematic that isn't used
                for (const Index leaf : leaves)
                {
                    const FlatInstance &flat = last_.instances()[leaf];
                    if (flat.black_box())
                        return false; // its pins are the database's
                    Index p = flat.first_pin;
                    each_signal_pin(root_, id, *flat.shape, leaf,
                                    [&](const FlatPin &pin, le::NetId net)
                                    {
                                        const FlatPin &old = last_.pins()[p];
                                        if (old.pin != pin.pin || !is_on(old.net, flat.hier_parent, net))
                                            moves_.push_back({p, flat.hier_parent, net, pin.pin});
                                        ++p;
                                    });
                    if (!same_supplies(leaf, flat, id))
                        return false;
                }
            }
            return true;
        }

        void read_pins_of(le::InstanceId id) { pins_of_.insert(ObjectKey{id.index, id.generation}); }
        void read_pins_on(le::NetId id)
        {
            for (const le::PinId pin : root_.get_net_pins(id))
                read_pins_of(root_.get_pin(pin)->instance);
        }

        // Whether flat net `flat` is, or none is, Net `net` of an occurrence.
        // (A deleted Net is none.)
        bool is_on(Index flat, Index hier, le::NetId net) const
        {
            if (flat == none || !root_.get_net(net))
                return flat == none && !root_.get_net(net);
            return std::ranges::find(last_.nets()[flat].segments, std::pair(hier, net)) != last_.nets()[flat].segments.end();
        }

        // Supplies that connect elsewhere are rare, and few read them.
        bool same_supplies(Index leaf, const FlatInstance &flat, le::InstanceId id) const
        {
            auto at = std::ranges::lower_bound(last_.pg_connections(), leaf, {}, &PgConnection::instance);
            bool same = true;
            util::HeldMessages known;
            each_other_pin(root_, id, flat.name, *flat.shape, leaf, known,
                           [&](const PgConnection &pg, le::NetId net)
                           {
                               same = same && at != last_.pg_connections().end() && at->instance == leaf && at->pin == pg.pin && at->pg_pin == pg.pg_pin &&
                                      is_on(at->net, flat.hier_parent, net);
                               if (same)
                                   ++at;
                           });
            return same && (at == last_.pg_connections().end() || at->instance != leaf);
        }

        bool same_netlist() const
        {
            return moves_.empty() && gone_instances_.empty() && gone_nets_.empty() && back_instances_.empty() && back_nets_.empty() && new_instances_.empty() &&
                   new_nets_.empty();
        }

        bool patch()
        {
            FlatNetlist &n = next();
            std::set<Index> touched; // nets, where they still exist
            const auto leave = [&](Index p)
            {
                if (n.pins_[p].net == none)
                    return;
                touched.insert(n.pins_[p].net);
                n.pins_.edit(p).net = none;
            };
            for (const Move &move : moves_)
                leave(move.pin);
            for (const Index leaf : gone_instances_)
            {
                if (!last_instances_)
                {
                    FlatInstance &flat = n.instances_.edit(leaf);
                    flat.was = std::exchange(flat.shape, nullptr);
                    flat.placement = {};
                    for (Index p = flat.first_pin; p < flat.first_pin + flat.pin_count; ++p)
                    {
                        leave(p);
                        FlatPin &pin = n.pins_.edit(p);
                        pin.pin = {};
                        pin.lib_pin = -1;
                        pin.three_state = false;
                        pin.deleted = true;
                    }
                    own_cells().leaves[leaf] = {};
                    ++n.deleted_.instances;
                    continue;
                }
                const FlatInstance flat = n.instances_[leaf];
                for (Index p = flat.first_pin + flat.pin_count; p-- > flat.first_pin;)
                {
                    leave(p);
                    n.pins_.pop_back();
                }
                while (!n.pg_.empty() && n.pg_.back().instance == leaf)
                    n.pg_.pop_back();
                n.instances_.pop_back();
                own_cells().leaves.pop_back();
            }
            // (Each net's at once: one may have most of the design's pins.)
            for (const Index net : touched)
                std::erase_if(n.nets_.edit(net).pins, [&](Index p) { return p >= n.pins_.size() || n.pins_[p].net != net; });
            for (const Index net : gone_nets_)
            {
                if (!n.nets_[net].pins.empty())
                    return false;
                if (last_nets_)
                    n.nets_.pop_back();
                else
                {
                    n.nets_.edit(net).deleted = true;
                    ++n.deleted_.nets;
                }
            }
            if (!last_instances_)
                std::erase_if(n.pg_, [&](const PgConnection &pg) { return n.instances_[pg.instance].deleted(); });
            n.kept_ = {std::min(n.kept_.instances, static_cast<Index>(n.instances_.size())), std::min(n.kept_.pins, static_cast<Index>(n.pins_.size())),
                       std::min(n.kept_.nets, static_cast<Index>(n.nets_.size()))};
            // Those added aren't in the indexes: too many would make them slow to find.
            constexpr std::size_t most_added = 2000;
            if (n.instances_.size() - n.kept_.instances + new_instances_.size() > most_added || n.nets_.size() - n.kept_.nets + new_nets_.size() > most_added)
                return false;
            // Empty places take memory and time; a new link leaves them out.
            const auto few = [](std::size_t deleted, std::size_t size) { return deleted <= std::max<std::size_t>(1000, size / 4); };
            if (!few(n.deleted_.instances - back_instances_.size(), n.instances_.size()) || !few(n.deleted_.nets - back_nets_.size(), n.nets_.size()))
                return false;
            n.top_instances_ += new_instances_.size() + back_instances_.size() - gone_instances_.size();
            n.top_nets_ += new_nets_.size() + back_nets_.size() - gone_nets_.size();
            std::erase_if(n.repinned_, [&](Index p) { return p >= n.kept_.pins || n.pins_[p].deleted; });
            std::erase_if(n.placed_, [&](const auto &placed) { return placed.second >= n.instances_.size() || n.instances_[placed.second].deleted(); });

            for (const Index net : back_nets_)
            {
                n.nets_.edit(net).deleted = false;
                --n.deleted_.nets;
            }
            for (const le::NetId id : new_nets_)
                n.nets_.push_back(FlatNet{.name = root_.get_net(id)->name, .net = id, .segments = {{0, id}}});
            bring_back(n);
            for (const auto &[id, leaf] : new_instances_)
            {
                const Index index = static_cast<Index>(n.instances_.size());
                FlatInstance flat{.instance = id, .name = root_.get_instance(id)->name, .shape = leaf.cell, .first_pin = static_cast<Index>(n.pins_.size())};
                each_signal_pin(root_, id, *leaf.cell, index,
                                [&](FlatPin pin, le::NetId net)
                                {
                                    moves_.push_back({static_cast<Index>(n.pins_.size()), 0, net, pin.pin});
                                    n.pins_.push_back(std::move(pin));
                                });
                flat.pin_count = static_cast<Index>(n.pins_.size()) - flat.first_pin;
                each_other_pin(root_, id, flat.name, *leaf.cell, index, messages_,
                               [&](PgConnection pg, le::NetId net)
                               {
                                   pg.net = n.net_of(0, net);
                                   n.pg_.push_back(pg);
                               });
                n.instances_.push_back(std::move(flat));
                own_cells().leaves.push_back(leaf);
            }
            std::vector<std::pair<Index, Index>> joined; // net, pin
            for (const Move &move : moves_)
            {
                FlatPin &pin = n.pins_.edit(move.pin);
                if (pin.pin != move.id)
                {
                    pin.pin = move.id;
                    if (move.pin < n.kept_.pins && std::ranges::find(n.repinned_, move.pin) == n.repinned_.end())
                        n.repinned_.push_back(move.pin);
                }
                pin.net = n.net_of(move.hier, move.net);
                if (pin.net != none)
                {
                    joined.emplace_back(pin.net, move.pin);
                    touched.insert(pin.net);
                }
                check_pin(n, move.pin, messages_);
            }
            std::ranges::sort(joined);
            for (auto at = joined.begin(); at != joined.end();)
            {
                const Index net = at->first;
                std::vector<Index> &pins = n.nets_.edit(net).pins;
                const auto before = static_cast<std::ptrdiff_t>(pins.size());
                for (; at != joined.end() && at->first == net; ++at)
                    pins.push_back(at->second);
                std::inplace_merge(pins.begin(), pins.begin() + before, pins.end());
            }
            for (const Index net : touched)
                if (net < n.nets_.size() && !n.nets_[net].deleted)
                    check_net(n, n.nets_[net], messages_);
            return true;
        }

        // The leaves deleted before that are there again. Their pins are connected with the moved ones.
        void bring_back(FlatNetlist &n)
        {
            const std::size_t supplies = n.pg_.size();
            for (const auto &[leaf, now] : back_instances_)
            {
                FlatInstance &flat = n.instances_.edit(leaf);
                flat.shape = std::exchange(flat.was, nullptr);
                const le::InstanceId id = flat.instance;
                Index p = flat.first_pin;
                each_signal_pin(root_, id, *flat.shape, leaf,
                                [&](FlatPin pin, le::NetId net)
                                {
                                    moves_.push_back({p, 0, net, pin.pin});
                                    if (p < n.kept_.pins && n.linked_->pins[p].pin != pin.pin)
                                        n.repinned_.push_back(p);
                                    n.pins_.edit(p++) = std::move(pin);
                                });
                each_other_pin(root_, id, flat.name, *flat.shape, leaf, messages_,
                               [&](PgConnection pg, le::NetId net)
                               {
                                   pg.net = n.net_of(0, net);
                                   n.pg_.push_back(pg);
                               });
                own_cells().leaves[leaf] = now;
                --n.deleted_.instances;
            }
            if (n.pg_.size() != supplies)
                std::ranges::stable_sort(n.pg_, {}, &PgConnection::instance);
        }

        // Undo puts what it brings back where it was; numbered otherwise than linking
        // does, results that depend on the order would be others.
        // (Nets that go into a block are numbered with the block's.)
        bool same_order() const
        {
            if (!next_ || (back_instances_.empty() && back_nets_.empty()))
                return true;
            return in_order(root_.get_schematic_instances(top()), next_->instances_,
                            [](const FlatInstance &leaf) { return leaf.hier_parent == 0 && !leaf.deleted() ? leaf.instance : le::InstanceId{}; }) &&
                   in_order(root_.get_schematic_nets(top()), next_->nets_, [](const FlatNet &net) { return net.segments.size() == 1 && net.hier == 0 && !net.deleted ? net.net : le::NetId{}; });
        }

        bool place()
        {
            // What places the leaves that came or went may have been there all along.
            for (const Index leaf : gone_instances_)
                placed_by(last_.instances()[leaf].placement);
            const auto came = [&](le::InstanceId id)
            {
                placed_by(root_.get_placement_by_name(last_.options().layout, root_.get_instance(id)->name));
                for (const le::PlacementId placement : root_.get_instance_placements(id))
                    placed_by(placement);
            };
            for (const auto &back : back_instances_)
                came(last_.instances()[back.first].instance);
            for (const auto &added : new_instances_)
                came(added.first);
            for (const ObjectKey &key : placements_)
            {
                const FlatNetlist &n = next_ ? *next_ : last_;
                const le::PlacementId id{key.first, key.second};
                const le::PlacementData *placement = root_.get_placement(id);
                // Another Layout's places nothing here.
                const Index now = placement && placement->layout == last_.options().layout ? n.placed_leaf(*placement) : none;
                const Index before = n.placement_instance(id);
                // (One of two that place the same leaf isn't the one it has.)
                if (now == before)
                    continue;
                if (before != none || n.instances()[now].placement.valid())
                    return false;
                next().instances_.edit(now).placement = id;
                if (next_->placement_instance(id) == none)
                    next_->placed_.emplace_back(id, now);
            }
            return true;
        }
        void placed_by(le::PlacementId id)
        {
            if (id.valid())
                placements_.insert(ObjectKey{id.index, id.generation});
        }
    };

    std::optional<FlatNetlist::Followed> FlatNetlist::follow(const Followed &last, const le::Root &root, std::span<const le::ChangeLogEntry> changes,
                                                             util::MessageLog *messages)
    {
        util::HeldMessages held;
        Follower follower(last, root, held);
        if (!follower.run(changes))
            return std::nullopt;
        held.send(messages);
        auto netlist = follower.netlist();
        return Followed{netlist ? std::move(netlist) : last.netlist, follower.cells()};
    }

    NetlistStats FlatNetlist::stats() const
    {
        NetlistStats stats{.hier_instances = hier_instances().size() - 1, .ports = ports().size(), .nets = nets_.size() - deleted_.nets};
        for (const FlatInstance &instance : instances_)
        {
            if (instance.deleted())
                continue;
            ++stats.instances;
            stats.pins += instance.pin_count;
            stats.black_boxes += instance.black_box();
            stats.placed += instance.placement.valid();
        }
        return stats;
    }

    std::string FlatNetlist::pin_name(Index pin) const
    {
        const FlatPin &p = pins_[pin];
        return p.is_port() ? p.name : join_name(instances_[p.instance].name, p.name);
    }

    namespace
    {
        // The first `count` ones that `is` true of, by name.
        std::vector<Index> in_order(std::size_t count, auto is, auto name_of)
        {
            std::vector<Index> out;
            for (Index i = 0; i < count; ++i)
                if (is(i))
                    out.push_back(i);
            std::ranges::sort(out, [&](Index a, Index b)
                              {
                                  const int order = name_of(a).compare(name_of(b));
                                  return order < 0 || (order == 0 && a < b);
                              });
            return out;
        }
        constexpr auto all = [](Index) { return true; };

        // Those of `order` that have the name, or that `prefix` starts the name of.
        std::span<const Index> named(const std::vector<Index> &order, std::string_view name, auto name_of, bool prefix = false)
        {
            const auto begin = std::ranges::lower_bound(order, name, {}, name_of);
            const auto end = std::partition_point(begin, order.end(), [&](Index i) { return prefix ? std::string_view(name_of(i)).starts_with(name) : name_of(i) == name; });
            return {begin, end};
        }
        // The first of them not deleted.
        Index first(std::span<const Index> found, auto deleted)
        {
            const auto it = std::ranges::find_if_not(found, deleted);
            return it == found.end() ? none : *it;
        }
        constexpr auto never = [](Index) { return false; };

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

        // The one name a pattern can match, if it is only one; else what every
        // name it matches starts with.
        struct Narrowed
        {
            bool one = false;
            std::string text;
        };
        Narrowed narrow(const util::Pattern &pattern)
        {
            if (pattern.nocase() || pattern.kind() == util::Pattern::Kind::regexp)
                return {};
            if (pattern.kind() == util::Pattern::Kind::exact)
                return {true, std::string(pattern.text())};
            auto [text, literal] = literal_prefix(pattern.text());
            if (!literal)
                text.resize(text.rfind('/') + 1); // npos + 1 is 0
            return {literal, std::move(text)};
        }

        // The one linked under a name, `found`, if it is among the `kept`
        // first ones, else of those up to `size` added since, named by `name_of`.
        Index exact(Index found, std::string_view name, Index kept, std::size_t size, auto deleted, auto name_of)
        {
            if (found < kept)
                return found;
            for (Index i = kept; i < size; ++i)
                if (!deleted(i) && name_of(i) == name)
                    return i;
            return none;
        }

        // Of `found`, linked ones that match in order of name, the `kept` first ones; with
        // those added since, and without those deleted.
        std::vector<Index> with_added(std::vector<Index> found, const util::Pattern &pattern, Index kept, std::size_t size, auto deleted, auto name_of)
        {
            std::erase_if(found, [&](Index i) { return i >= kept || deleted(i); });
            std::vector<std::pair<std::string, Index>> added;
            for (Index i = kept; i < size; ++i)
                if (deleted(i))
                    continue;
                else if (std::string name(name_of(i)); pattern.matches(name))
                    added.emplace_back(std::move(name), i);
            // Each before the first linked one with a later name.
            std::ranges::sort(added);
            std::size_t at = 0;
            for (auto &[name, i] : added)
            {
                while (at < found.size() && std::string_view(name_of(found[at])) <= name)
                    ++at;
                found.insert(found.begin() + static_cast<std::ptrdiff_t>(at++), i);
            }
            return found;
        }

        // `find`: the one with exactly some name.
        std::vector<Index> match(const std::vector<Index> &order, const util::Pattern &pattern, auto find, auto name_of)
        {
            std::vector<Index> out;
            const Narrowed names = narrow(pattern);
            if (names.one)
            {
                if (const Index i = find(names.text); i != none)
                    out.push_back(i);
                return out;
            }
            for (const Index i : named(order, names.text, name_of, true))
                if (pattern.matches(name_of(i)))
                    out.push_back(i);
            return out;
        }
    }

    // Each look-up in what was linked; `linked` is a Linked.
    struct FlatNetlist::LinkedNames
    {
        const Linked &l;
        Names &names;

        explicit LinkedNames(const Linked &linked) : l(linked), names(*linked.names) {}

        auto instance_name() const { return [this](Index i) -> const std::string & { return l.instances[i].name; }; }
        auto hier_name() const { return [this](Index i) -> const std::string & { return l.hier[i].name; }; }
        auto port_name() const { return [this](Index i) -> const std::string & { return l.pins[i].name; }; }
        auto hier_pin_name() const { return [this](Index i) -> const std::string & { return l.hier_pins[i].name; }; }
        auto pin_name() const { return [this](Index i) { return join_name(l.instances[l.pins[i].instance].name, l.pins[i].name); }; }
        const std::string &net_name(const std::pair<Index, Index> &name) const
        {
            const FlatNet &net = l.nets[name.first];
            return name.second == 0 ? net.name : net.aliases[name.second - 1];
        }

        const std::vector<Index> &order(Names::Order &order, auto make) const
        {
            std::call_once(order.once, [&] { order.indexes = make(); });
            return order.indexes;
        }
        const std::vector<Index> &instances() const
        {
            return order(names.instances, [&] { return in_order(l.instances.size(), all, instance_name()); });
        }
        const std::vector<Index> &hier() const
        {
            return order(names.hier, [&] { return in_order(l.hier.size(), [](Index i) { return i != 0; }, hier_name()); });
        }
        const std::vector<Index> &ports() const
        {
            return order(names.ports, [&] { return in_order(l.pins.size(), [&](Index i) { return l.pins[i].is_port(); }, port_name()); });
        }
        const std::vector<Index> &hier_pins() const
        {
            return order(names.hier_pins, [&] { return in_order(l.hier_pins.size(), all, hier_pin_name()); });
        }
        const std::vector<Index> &pins() const
        {
            return order(names.pins,
                         [&]
                         {
                             // An instance's pins are next to each other, as they all start with its name and a slash.
                             std::vector<Index> of = in_order(l.instances.size(), all, [&](Index i) { return l.instances[i].name + '/'; });
                             std::vector<Index> out;
                             out.reserve(l.pins.size());
                             for (const Index i : of)
                             {
                                 const FlatInstance &instance = l.instances[i];
                                 const auto first = out.insert(out.end(), instance.pin_count, 0);
                                 std::iota(first, out.end(), instance.first_pin);
                                 std::sort(first, out.end(), [&](Index a, Index b) { return std::pair<std::string_view, Index>(l.pins[a].name, a) < std::pair<std::string_view, Index>(l.pins[b].name, b); });
                             }
                             // (But for one `u1` with a pin named like those of another `u1/u2`.)
                             const auto before = [&](Index a, Index b) { return std::pair(pin_name()(a), a) < std::pair(pin_name()(b), b); };
                             if (!std::ranges::is_sorted(out, before))
                                 std::ranges::sort(out, before);
                             return out;
                         });
        }
        const std::vector<Index> &pins_by_id() const
        {
            return order(names.pins_by_id,
                         [&]
                         {
                             std::vector<Index> out;
                             for (Index i = 0; i < l.pins.size(); ++i)
                                 if (!l.pins[i].is_port() && l.pins[i].pin.valid())
                                     out.push_back(i);
                             std::ranges::sort(out, [&](Index a, Index b) { return std::pair(id_of(a), a) < std::pair(id_of(b), b); });
                             return out;
                         });
        }
        std::pair<Index, std::uint32_t> id_of(Index pin) const { return {l.instances[l.pins[pin].instance].hier_parent, l.pins[pin].pin.index}; }
        const std::vector<std::pair<Index, Index>> &nets() const
        {
            std::call_once(names.nets.once,
                           [&]
                           {
                               for (Index i = 0; i < l.nets.size(); ++i)
                                   for (Index k = 0; k <= l.nets[i].aliases.size(); ++k)
                                       names.nets.names.emplace_back(i, k);
                               std::ranges::sort(names.nets.names, [&](const auto &a, const auto &b)
                                                 {
                                                     const int order = net_name(a).compare(net_name(b));
                                                     return order < 0 || (order == 0 && a < b);
                                                 });
                           });
            return names.nets.names;
        }

        // The first of those with the same name that isn't `deleted`.
        Index instance(std::string_view name, auto deleted) const { return first(named(instances(), name, instance_name()), deleted); }
        Index hier(std::string_view name) const { return first(named(hier(), name, hier_name()), never); }
        Index port(std::string_view name) const { return first(named(ports(), name, port_name()), never); }
        Index hier_pin(std::string_view name) const { return first(named(hier_pins(), name, hier_pin_name()), never); }
        Index net(std::string_view name, auto deleted) const
        {
            const auto of = [&](const auto &n) -> const std::string & { return net_name(n); };
            for (auto it = std::ranges::lower_bound(nets(), name, {}, of); it != nets().end() && net_name(*it) == name; ++it)
                if (!deleted(it->first))
                    return it->first;
            return none;
        }
        // By its instance, wherever that name ends.
        Index pin(std::string_view name, auto deleted) const
        {
            Index out = none;
            for (std::size_t slash = name.find('/'); slash != std::string_view::npos; slash = name.find('/', slash + 1))
                for (const Index i : named(instances(), name.substr(0, slash), instance_name()))
                    for (Index p = l.instances[i].first_pin; p < l.instances[i].first_pin + l.instances[i].pin_count; ++p)
                        if (p < out && !deleted(p) && l.pins[p].name == name.substr(slash + 1))
                            out = p;
            return out;
        }
    };

    FlatNetlist::LinkedNames FlatNetlist::names() const
    {
        std::call_once(linked_->names_once, [&l = *linked_] { l.names = std::make_unique<Names>(); });
        return LinkedNames(*linked_);
    }

    Index FlatNetlist::find_instance(std::string_view name) const
    {
        return exact(names().instance(name, deleted_leaf()), name, kept_.instances, instances_.size(), deleted_leaf(), [&](Index i) -> const std::string & { return instances_[i].name; });
    }
    Index FlatNetlist::find_hier_instance(std::string_view name) const { return names().hier(name); }
    Index FlatNetlist::find_pin(std::string_view name) const
    {
        return name.find('/') == std::string_view::npos ? find_port(name)
                                                        : exact(names().pin(name, deleted_pin()), name, kept_.pins, pins_.size(), deleted_pin(), [&](Index i) { return pin_name(i); });
    }
    Index FlatNetlist::find_port(std::string_view name) const { return names().port(name); }
    Index FlatNetlist::find_hier_pin(std::string_view name) const { return names().hier_pin(name); }
    Index FlatNetlist::find_net(std::string_view name) const
    {
        return exact(names().net(name, deleted_net()), name, kept_.nets, nets_.size(), deleted_net(), [&](Index i) -> const std::string & { return nets_[i].name; });
    }

    std::vector<Index> FlatNetlist::match_instances(const util::Pattern &pattern) const
    {
        const LinkedNames n = names();
        return with_added(match(n.instances(), pattern, [&](std::string_view name) { return n.instance(name, deleted_leaf()); }, n.instance_name()), pattern, kept_.instances,
                          instances_.size(), deleted_leaf(), [&](Index i) -> const std::string & { return instances_[i].name; });
    }
    std::vector<Index> FlatNetlist::match_hier_instances(const util::Pattern &pattern) const
    {
        const LinkedNames n = names();
        return match(n.hier(), pattern, [&](std::string_view name) { return n.hier(name); }, n.hier_name());
    }
    std::vector<Index> FlatNetlist::match_pins(const util::Pattern &pattern) const
    {
        const LinkedNames n = names();
        return with_added(match(n.pins(), pattern, [&](std::string_view name) { return n.pin(name, deleted_pin()); }, n.pin_name()), pattern, kept_.pins, pins_.size(),
                          deleted_pin(), [&](Index i) { return pin_name(i); });
    }
    std::vector<Index> FlatNetlist::match_ports(const util::Pattern &pattern) const
    {
        const LinkedNames n = names();
        return match(n.ports(), pattern, [&](std::string_view name) { return n.port(name); }, n.port_name());
    }
    std::vector<Index> FlatNetlist::match_nets(const util::Pattern &pattern) const
    {
        const LinkedNames n = names();
        std::vector<Index> found;
        const Narrowed names = narrow(pattern);
        if (names.one)
        {
            if (const Index i = n.net(names.text, deleted_net()); i != none)
                found.push_back(i);
        }
        else
        {
            // Each once, by the first of its names that matches.
            std::unordered_set<Index> seen;
            const auto begin = std::ranges::lower_bound(n.nets(), names.text, {}, [&](const auto &name) -> const std::string & { return n.net_name(name); });
            for (auto it = begin; it != n.nets().end() && n.net_name(*it).starts_with(names.text); ++it)
                if (pattern.matches(n.net_name(*it)) && seen.insert(it->first).second)
                    found.push_back(it->first);
        }
        return with_added(std::move(found), pattern, kept_.nets, nets_.size(), deleted_net(), [&](Index i) -> const std::string & { return nets_[i].name; });
    }

    Index FlatNetlist::leaf_of(Index hier, le::InstanceId id, bool deleted) const
    {
        if (const auto it = linked_->leaves.find(Key{hier, id.index}); it != linked_->leaves.end() && it->second < kept_.instances)
            if (linked_->instances[it->second].instance == id)
                return deleted_leaf()(it->second) == deleted ? it->second : none;
        if (hier == 0)
            for (Index i = kept_.instances; i < instances_.size(); ++i)
                if (instances_[i].instance == id && instances_[i].deleted() == deleted)
                    return i;
        return none;
    }

    Index FlatNetlist::net_of(Index hier, le::NetId id, bool deleted) const
    {
        if (!id.valid())
            return none;
        if (const auto it = linked_->net_segments.find(Key{hier, id.index}); it != linked_->net_segments.end() && it->second < kept_.nets)
            if (const auto &segments = nets_[it->second].segments; std::ranges::find(segments, std::pair(hier, id)) != segments.end())
                return deleted_net()(it->second) == deleted ? it->second : none;
        if (hier == 0)
            for (Index i = kept_.nets; i < nets_.size(); ++i)
                if (nets_[i].net == id && nets_[i].deleted == deleted)
                    return i;
        return none;
    }

    Index FlatNetlist::hier_instance(const le::Occurrence &path) const
    {
        Index hier = 0;
        for (le::InstanceId id : path.path)
        {
            auto it = linked_->hier_children.find(Key{hier, id.index});
            if (it == linked_->hier_children.end() || linked_->hier[it->second].instance != id)
                return none;
            hier = it->second;
        }
        return hier;
    }

    Index FlatNetlist::instance(const le::OccurrenceOf<le::InstanceId> &occurrence) const
    {
        const Index hier = hier_instance(occurrence.occurrence);
        return hier == none ? none : leaf_of(hier, occurrence.id);
    }

    Index FlatNetlist::pin(const le::OccurrenceOf<le::PinId> &occurrence) const
    {
        // The occurrence names the Pin's Schematic, not its instance: look
        // it up by (hierarchical occurrence, Pin).
        const Index hier = hier_instance(occurrence.occurrence);
        if (hier == none)
            return none;
        const auto is = [&](Index p) { return pins_[p].pin == occurrence.id && instances_[pins_[p].instance].hier_parent == hier; };
        const LinkedNames n = names();
        const std::pair id{hier, occurrence.id.index};
        const auto it = std::ranges::lower_bound(n.pins_by_id(), id, {}, [&](Index p) { return n.id_of(p); });
        if (it != n.pins_by_id().end() && n.id_of(*it) == id && *it < kept_.pins && is(*it))
            return *it;
        for (const Index p : repinned_)
            if (is(p))
                return p;
        for (Index p = kept_.pins; p < pins_.size(); ++p)
            if (is(p))
                return p;
        return none;
    }

    Index FlatNetlist::net(const le::OccurrenceOf<le::NetId> &occurrence) const
    {
        const Index hier = hier_instance(occurrence.occurrence);
        return hier == none ? none : net_of(hier, occurrence.id);
    }

    Index FlatNetlist::port(le::PortId port) const
    {
        auto it = linked_->port_pins.find(port.index);
        return it == linked_->port_pins.end() || pins_[it->second].port != port ? none : it->second;
    }

    le::Occurrence FlatNetlist::path(Index hier) const
    {
        le::Occurrence out;
        for (; hier != none && hier != 0; hier = linked_->hier[hier].parent)
            out.path.push_back(linked_->hier[hier].instance);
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
        // (All of a block's leaves are linked ones, and kept.)
        if (const auto it = linked_->instance_occurrences.find(instance.index); it != linked_->instance_occurrences.end())
            if (it->second.back() < kept_.instances && linked_->instances[it->second.front()].instance == instance)
                return instances_[it->second.front()].deleted() ? std::vector<Index>() : it->second;
        const Index added = leaf_of(0, instance);
        return added == none ? std::vector<Index>() : std::vector{added};
    }

    Index FlatNetlist::placement_instance(le::PlacementId placement) const
    {
        if (const auto it = linked_->placements.find(placement.index); it != linked_->placements.end() && it->second < kept_.instances)
            if (instances_[it->second].placement == placement)
                return it->second;
        const auto it = std::ranges::find(placed_, placement, &std::pair<le::PlacementId, Index>::first);
        return it == placed_.end() ? none : it->second;
    }

    std::optional<NetlistChanges> difference(const FlatNetlist &a, const FlatNetlist &b)
    {
        if (!a.same_link(b))
            return std::nullopt;
        NetlistChanges out;
        // The first place two arrays have different things in.
        const auto common = [](const auto &x, const auto &y, auto same)
        {
            std::size_t first = std::min(x.size(), y.size());
            x.each_unshared(y,
                            [&](std::size_t begin, std::size_t end)
                            {
                                for (std::size_t i = begin; i < std::min(end, first); ++i)
                                    if (!same(x[i], y[i]))
                                        first = i;
                            });
            return static_cast<Index>(first);
        };
        out.instances = common(a.instances(), b.instances(),
                               [](const FlatInstance &x, const FlatInstance &y)
                               {
                                   return x.instance == y.instance && x.hier_parent == y.hier_parent && (x.deleted() ? x.was : x.shape) == (y.deleted() ? y.was : y.shape) &&
                                          x.first_pin == y.first_pin && x.pin_count == y.pin_count && x.name == y.name;
                               });
        out.nets = common(a.nets(), b.nets(), [](const FlatNet &x, const FlatNet &y) { return x.net == y.net && x.hier == y.hier && x.name == y.name; });
        a.instances().each_unshared(b.instances(),
                                    [&](std::size_t begin, std::size_t end)
                                    {
                                        for (std::size_t i = begin; i < std::min<std::size_t>(end, out.instances); ++i)
                                            if (a.instances()[i].deleted() != b.instances()[i].deleted())
                                                out.other_instances.push_back(static_cast<Index>(i));
                                    });
        a.nets().each_unshared(b.nets(),
                               [&](std::size_t begin, std::size_t end)
                               {
                                   for (std::size_t i = begin; i < std::min<std::size_t>(end, out.nets); ++i)
                                       if (a.nets()[i].deleted != b.nets()[i].deleted)
                                           out.other_nets.push_back(static_cast<Index>(i));
                               });
        // The ports come first, then each instance's.
        const auto pins_of = [&](const FlatNetlist &n) { return out.instances < n.instances().size() ? n.instances()[out.instances].first_pin : static_cast<Index>(n.pins().size()); };
        out.pins = std::min(pins_of(a), pins_of(b));
        const auto other = [&](Index net)
        {
            if (net < out.nets)
                out.other_nets.push_back(net);
        };
        a.pins().each_unshared(b.pins(),
                               [&](std::size_t begin, std::size_t end)
                               {
                                   for (std::size_t p = begin; p < std::min<std::size_t>(end, out.pins); ++p)
                                       if (const FlatPin &x = a.pins()[p], &y = b.pins()[p]; x.net != y.net || x.pin != y.pin || x.deleted != y.deleted)
                                       {
                                           out.moved_pins.push_back(static_cast<Index>(p));
                                           other(x.net);
                                           other(y.net);
                                       }
                               });
        for (const FlatNetlist *n : {&a, &b})
        {
            for (Index p = out.pins; p < n->pins().size(); ++p)
                other(n->pins()[p].net);
            // A net with the same number may be another one.
            for (Index net = out.nets; net < n->nets().size(); ++net)
                for (const Index p : n->nets()[net].pins)
                    if (p < out.pins)
                        out.moved_pins.push_back(p);
        }
        for (std::vector<Index> *list : {&out.moved_pins, &out.other_nets})
        {
            std::ranges::sort(*list);
            const auto again = std::ranges::unique(*list);
            list->erase(again.begin(), again.end());
        }
        return out;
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
