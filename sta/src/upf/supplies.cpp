#include "upf/supplies.hpp"

#include <upf/intent.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <variant>

namespace sta::power
{
    namespace
    {
        using Type = le::LibertyPgType;
        using le::liberty::CompiledCell;
        using le::liberty::CompiledPgPin;
        using netlist::FlatInstance;
        using netlist::FlatNetlist;
        using netlist::FlatPin;

        enum class Side : std::uint8_t
        {
            power,
            ground,
            well,
        };

        // Older libraries leave pg_type out: a pin at 0 V is a ground.
        Type type_of(const CompiledPgPin &pin)
        {
            if (pin.pg_type != Type::NONE)
                return pin.pg_type;
            return pin.voltage && *pin.voltage == 0 ? Type::PRIMARY_GROUND : Type::PRIMARY_POWER;
        }
        Side side_of(Type type)
        {
            switch (type)
            {
            case Type::PRIMARY_GROUND:
            case Type::BACKUP_GROUND:
            case Type::INTERNAL_GROUND: return Side::ground;
            case Type::PWELL:
            case Type::NWELL:
            case Type::DEEPPWELL:
            case Type::DEEPNWELL: return Side::well;
            default: return Side::power;
            }
        }
        bool is_backup(Type type) { return type == Type::BACKUP_POWER || type == Type::BACKUP_GROUND; }
        // As UPF spells them: a well's is the name of the supply set's function too.
        std::string_view type_name(Type type)
        {
            switch (type)
            {
            case Type::PRIMARY_POWER: return "primary_power";
            case Type::PRIMARY_GROUND: return "primary_ground";
            case Type::BACKUP_POWER: return "backup_power";
            case Type::BACKUP_GROUND: return "backup_ground";
            case Type::INTERNAL_POWER: return "internal_power";
            case Type::INTERNAL_GROUND: return "internal_ground";
            case Type::PWELL: return "pwell";
            case Type::NWELL: return "nwell";
            case Type::DEEPPWELL: return "deeppwell";
            case Type::DEEPNWELL: return "deepnwell";
            case Type::NONE: break;
            }
            return "";
        }

        // Moves signals between supplies: its own supplies are those at its two sides.
        bool is_crossing(const CompiledCell &cell) { return cell.is_level_shifter || cell.is_isolation_cell || cell.is_clock_isolation_cell; }

        // The pin such a cell's signal comes in by, as an index into its pins; -1 for none.
        int data_pin(const CompiledCell &cell)
        {
            int first = -1;
            for (std::size_t i = 0; i < cell.pins.size(); ++i)
            {
                const le::liberty::CompiledPin &pin = cell.pins[i];
                if (pin.direction != le::LibertyPinDirection::INPUT)
                    continue;
                if (pin.level_shifter_data_pin || pin.isolation_cell_data_pin)
                    return static_cast<int>(i);
                if (first < 0 && !pin.level_shifter_enable_pin && !pin.isolation_cell_enable_pin)
                    first = static_cast<int>(i);
            }
            return first;
        }
        int output_pin(const CompiledCell &cell)
        {
            for (std::size_t i = 0; i < cell.pins.size(); ++i)
                if (cell.pins[i].direction == le::LibertyPinDirection::OUTPUT)
                    return static_cast<int>(i);
            return -1;
        }

        // Things that apply to instances and all below them: which reach each
        // instance, the most specific last.
        class Reach
        {
        public:
            void add(Index hier, Index item) { hier_[hier].added.push_back(item); }
            void add_leaf(Index leaf, Index item) { leaves_[leaf].added.push_back(item); }
            void remove(Index hier, Index item) { hier_[hier].removed.push_back(item); }
            void remove_leaf(Index leaf, Index item) { leaves_[leaf].removed.push_back(item); }

            void finish(const FlatNetlist &netlist)
            {
                const auto &hier = netlist.hier_instances();
                lists_.resize(1);
                of_hier_.assign(hier.size(), none);
                std::vector<Index> up;
                for (Index first = 0; first < hier.size(); ++first)
                {
                    for (Index h = first; h != none && of_hier_[h] == none; h = hier[h].parent)
                        up.push_back(h);
                    for (; !up.empty(); up.pop_back())
                    {
                        const Index h = up.back();
                        of_hier_[h] = hier[h].parent == none ? 0 : of_hier_[hier[h].parent];
                        if (const auto at = hier_.find(h); at != hier_.end())
                            of_hier_[h] = changed(of_hier_[h], at->second);
                    }
                }
                for (const auto &[leaf, edit] : leaves_)
                    of_leaf_[leaf] = changed(of_hier_[netlist.instances()[leaf].hier_parent], edit);
            }

            const std::vector<Index> &hier(Index hier) const { return lists_[of_hier_[hier]]; }
            const std::vector<Index> &leaf(Index leaf, Index parent) const
            {
                const auto at = of_leaf_.empty() ? of_leaf_.end() : of_leaf_.find(leaf);
                return at == of_leaf_.end() ? hier(parent) : lists_[at->second];
            }

        private:
            struct Edit
            {
                std::vector<Index> added, removed;
            };
            Index changed(Index list, const Edit &edit)
            {
                std::vector<Index> out = lists_[list];
                const auto gone = [&](Index item) { return std::ranges::contains(edit.added, item) || std::ranges::contains(edit.removed, item); };
                std::erase_if(out, gone);
                for (const Index item : edit.added)
                    if (!std::ranges::contains(edit.removed, item) && !std::ranges::contains(out, item))
                        out.push_back(item);
                lists_.push_back(std::move(out));
                return static_cast<Index>(lists_.size() - 1);
            }
            std::map<Index, Edit> hier_, leaves_;
            std::vector<std::vector<Index>> lists_;
            std::vector<Index> of_hier_;
            std::unordered_map<Index, Index> of_leaf_;
        };

        // A few of many, for a message.
        class Examples
        {
        public:
            void add(auto make)
            {
                if (++count_ <= 3)
                    text_ += (text_.empty() ? "" : ", ") + std::string(make());
            }
            std::size_t count() const { return count_; }
            std::string text() const { return text_ + (count_ > 3 ? ", ..." : ""); }

        private:
            std::size_t count_ = 0;
            std::string text_;
        };
    }

    bool is_ground(const CompiledPgPin &pin) { return side_of(type_of(pin)) == Side::ground; }

    class Builder
    {
    public:
        Builder(const le::Root &root, util::MessageLog *messages, Supplies &out)
            : root_(root), messages_(messages), out_(out), netlist_(*out.netlist_), leaves_(out.cells_->leaves)
        {
        }

        void run()
        {
            if (const auto found = ::upf::find_intent(root_))
            {
                const le::UpfPowerIntentData &intent = *root_.get_upf_power_intent(*found);
                if (intent.design == netlist_.top())
                    intent_ = *found;
                else
                {
                    const le::DesignData *design = root_.get_design(intent.design);
                    warn("STA-UPF-001", std::format("the power intent is for {}, not {}: it isn't used", design ? "design " + design->name : "a design that is gone", netlist_.top_name()));
                }
            }
            if (!intent_ && netlist_.pg_connections().empty())
                return;
            if (intent_)
                join_supplies();
            const std::vector<std::pair<Index, Index>> wired = wire_nets();
            name_supplies();
            for (const auto &[net, node] : wired)
                net_supplies_[net] = supply(node);
            if (intent_)
            {
                find_switches();
                find_domains();
                find_connections();
                find_strategies();
                find_ports();
            }
            out_.first_pg_.reserve(netlist_.instances().size());
            for (const auto &leaf : leaves_)
            {
                out_.first_pg_.push_back(static_cast<Index>(out_.pg_.size()));
                out_.pg_.resize(out_.pg_.size() + (leaf.cell ? leaf.cell->pg_pins.size() : 0), none);
            }
            out_.origins_.assign(out_.pg_.size(), Origin::unknown);
            connect_pins();
            report();
        }

    private:
        using Kind = std::uint8_t;
        static constexpr Kind net_name = 0, switch_port = 1, function_name = 2, wire = 3;

        void warn(std::string_view id, const std::string &text)
        {
            if (messages_)
                messages_->report(id, util::Severity::warning, text);
        }

        // --- Supplies: names, joined into sets. A net and a port of one name are
        // one, as a port and the net inside it are.

        Index node(const std::string &name, Kind kind)
        {
            const auto [at, made] = nodes_.try_emplace(name, static_cast<Index>(names_.size()));
            if (made)
            {
                names_.push_back({name, kind});
                parent_.push_back(at->second);
            }
            return at->second;
        }
        Index top_of(Index n)
        {
            while (parent_[n] != n)
                n = parent_[n] = parent_[parent_[n]];
            return n;
        }
        void join(Index a, Index b) { parent_[top_of(a)] = top_of(b); }

        Kind kind_of(const le::UpfSupplyPortData &port) const { return root_.get_upf_power_switch(port.power_switch) ? switch_port : net_name; }
        Index node_of(le::UpfSupplyFunctionId id)
        {
            const Index first = node(root_.get_upf_supply_function(id)->name, function_name);
            const ::upf::Supply end = ::upf::resolve_function(root_, id);
            if (const auto *net = std::get_if<le::UpfSupplyNetId>(&end))
                join(first, node(root_.get_upf_supply_net(*net)->name, net_name));
            else if (const auto *function = std::get_if<le::UpfSupplyFunctionId>(&end))
                join(first, node(root_.get_upf_supply_function(*function)->name, function_name));
            return first;
        }
        // A connection's supply; none for one that is gone.
        Index node_of(const le::UpfSupplyConnectionData &connection)
        {
            if (const auto *net = root_.get_upf_supply_net(connection.net))
                return node(net->name, net_name);
            if (const auto *port = root_.get_upf_supply_port(connection.port))
                return node(port->name, kind_of(*port));
            return root_.get_upf_supply_function(connection.function) ? node_of(connection.function) : none;
        }
        // A supply set's function, under the name of each set that stands for another.
        // `given`: none for one that no command mentions; a domain's primary power and
        // ground are supplies all the same.
        Index node_of(le::UpfSupplySetId id, const std::string &function, bool given)
        {
            const auto own = ::upf::find_function(root_, id, function);
            if (given && !own)
                return none;
            Index out = own ? node_of(*own) : none;
            for (const le::UpfSupplySetData *set = root_.get_upf_supply_set(id); set; set = root_.get_upf_supply_set(set->same_as))
            {
                const Index here = node(set->name + "." + function, function_name);
                if (out != none)
                    join(here, out);
                out = here;
                if (own && root_.get_upf_supply_function(*own)->supply_set == id)
                    break;
                id = set->same_as;
            }
            return out;
        }

        void each_supply_set(auto fn)
        {
            for (const le::UpfPowerDomainId domain : root_.get_upf_power_intent_domains(*intent_))
                for (const le::UpfSupplySetId set : root_.get_upf_power_domain_supply_sets(domain))
                    fn(set);
            for (const le::UpfSupplySetId set : root_.get_upf_power_intent_supply_sets(*intent_))
                fn(set);
        }

        void join_supplies()
        {
            for (const le::UpfSupplyPortId id : root_.get_upf_power_intent_supply_ports(*intent_))
                node(root_.get_upf_supply_port(id)->name, kind_of(*root_.get_upf_supply_port(id)));
            for (const le::UpfSupplyNetId id : root_.get_upf_power_intent_supply_nets(*intent_))
                node(root_.get_upf_supply_net(id)->name, net_name);
            each_supply_set(
                [&](le::UpfSupplySetId set)
                {
                    const bool primary = root_.get_upf_supply_set(set)->handle == "primary";
                    for (const char *function : {"power", "ground"})
                        node_of(set, function, !primary);
                    for (const char *function : {"nwell", "pwell", "deepnwell", "deeppwell"})
                        node_of(set, function, true);
                    for (const le::UpfSupplyFunctionId function : root_.get_upf_supply_set_functions(set))
                        node_of(function);
                });
            for (const le::UpfSupplyConnectionId id : root_.get_upf_power_intent_connections(*intent_))
            {
                const le::UpfSupplyConnectionData &connection = *root_.get_upf_supply_connection(id);
                const Index from = node_of(connection);
                for (const le::UpfSupplyPortId to : connection.to_ports)
                    if (const auto *port = root_.get_upf_supply_port(to); port && from != none)
                        join(from, node(port->name, kind_of(*port)));
            }
        }

        // The supplies of the netlist's own nets, as (net, node): those that a
        // connected design port is on, then those with a supply's name that power
        // pins are on. Another such net is a supply by itself.
        std::vector<std::pair<Index, Index>> wire_nets()
        {
            std::vector<std::pair<Index, Index>> out;
            std::map<Index, Index> known;
            if (intent_)
                for (const le::UpfSupplyConnectionId id : root_.get_upf_power_intent_connections(*intent_))
                {
                    const le::UpfSupplyConnectionData &connection = *root_.get_upf_supply_connection(id);
                    const Index from = node_of(connection);
                    if (from == none)
                        continue;
                    const auto wired = [&](le::PortId id, const le::Occurrence &inside)
                    {
                        const le::PortData *port = root_.get_port(id);
                        const Index net = port ? netlist_.net({port->net, inside}) : none;
                        if (net == none)
                            return;
                        const auto [at, made] = known.try_emplace(net, from);
                        if (!made && top_of(at->second) != top_of(from))
                            conflicts_.add([&] { return std::format("net {} ({} and {})", netlist_.nets()[net].name, names_[at->second].name, names_[from].name); });
                    };
                    for (const auto &port : connection.design_ports)
                        wired(port.id, port.occurrence);
                    for (std::size_t i = 0; i < connection.pin_cells.size() && i < connection.pin_names.size(); ++i)
                        if (const Index hier = block(connection.pin_cells[i]); hier != none)
                            wired(root_.get_port_by_name(netlist_.hier_instances()[hier].schematic, connection.pin_names[i]), netlist_.path(hier));
                }
            for (const netlist::PgConnection &pg : netlist_.pg_connections())
            {
                if (pg.net == none || known.contains(pg.net))
                    continue;
                const netlist::FlatNet &net = netlist_.nets()[pg.net];
                Index found = none;
                const auto look = [&](const std::string &name)
                {
                    if (const auto at = nodes_.find(name); found == none && at != nodes_.end())
                        found = at->second;
                };
                look(net.name);
                std::ranges::for_each(net.aliases, look);
                if (found == none)
                {
                    found = node(net.name, wire);
                    if (intent_)
                        strangers_.add([&] { return net.name; });
                }
                known.emplace(pg.net, found);
            }
            out.assign(known.begin(), known.end());
            return out;
        }

        void name_supplies()
        {
            // Nearest the top, then the shortest name, then the first made.
            const auto rank = [&](Index n) { return std::tuple(names_[n].kind, std::ranges::count(names_[n].name, '/'), n); };
            std::vector<Index> best(names_.size(), none);
            for (Index n = 0; n < names_.size(); ++n)
                if (Index &b = best[top_of(n)]; b == none || rank(n) < rank(b))
                    b = n;
            supply_of_.assign(names_.size(), none);
            for (Index n = 0; n < names_.size(); ++n)
            {
                const Index top = top_of(n);
                if (supply_of_[top] == none)
                {
                    supply_of_[top] = static_cast<Index>(out_.supplies_.size());
                    out_.supplies_.push_back({.name = names_[best[top]].name, .names = {}, .switches = {}});
                }
                out_.supplies_[supply_of_[top]].names.push_back(names_[n].name);
                out_.by_name_.emplace(names_[n].name, supply_of_[top]);
            }
            for (Supply &s : out_.supplies_)
                std::ranges::sort(s.names);
        }
        // Once they are named, only nodes that are there can be asked for.
        Index supply(Index n) { return n == none ? none : supply_of_[top_of(n)]; }

        // A supply set's function, by its own name or that of a set it stands for.
        Index function_of(const le::UpfSupplySetData *set, std::string_view function) const
        {
            Index out = none;
            for (; set && out == none; set = root_.get_upf_supply_set(set->same_as))
                out = out_.find(std::format("{}.{}", set->name, function));
            return out;
        }
        Rails rails_of(le::UpfSupplySetId id) const
        {
            const le::UpfSupplySetData *set = root_.get_upf_supply_set(id);
            return {function_of(set, "power"), function_of(set, "ground")};
        }
        // Those of a supply set or of a domain, by full name.
        Rails rails_of(const std::string &name) const
        {
            if (name.empty())
                return {};
            if (const auto domain = root_.get_upf_power_domain_by_name(name); domain.valid())
                return rails_of(root_.get_upf_supply_set_by_name(name + ".primary"));
            return rails_of(root_.get_upf_supply_set_by_name(name));
        }
        Rails rails_of(const std::string &set, const std::string &power_net, const std::string &ground_net) const
        {
            Rails out = rails_of(set);
            if (!power_net.empty())
                out.power = out_.find(power_net);
            if (!ground_net.empty())
                out.ground = out_.find(ground_net);
            return out;
        }

        // --- Design objects

        // The leaf, or else the block, that an instance is; none for one that is gone.
        Index leaf(const le::OccurrenceOf<le::InstanceId> &cell) const { return netlist_.instance(cell); }
        Index block(const le::OccurrenceOf<le::InstanceId> &cell) const
        {
            le::Occurrence path = cell.occurrence;
            path.path.push_back(cell.id);
            return netlist_.hier_instance(path);
        }
        const CompiledCell *cell(Index instance) const { return leaves_[instance].cell; }

        void find_switches()
        {
            for (const le::UpfPowerSwitchId id : root_.get_upf_power_intent_power_switches(*intent_))
            {
                const le::UpfPowerSwitchData &data = *root_.get_upf_power_switch(id);
                const auto of = [&](le::UpfSupplyPortId port) { return root_.get_upf_supply_port(port) ? out_.find(root_.get_upf_supply_port(port)->name) : none; };
                Switch one{.id = id, .inputs = {}, .output = of(data.output_port)};
                for (const le::UpfSupplyPortId input : data.input_ports)
                    one.inputs.push_back(of(input));
                const Index index = static_cast<Index>(out_.switches_.size());
                if (one.output != none)
                    out_.supplies_[one.output].switches.push_back(index);
                for (const auto &instance : data.instances)
                    if (const Index at = leaf(instance); at != none)
                        switch_cells_[at] = index;
                domain_switches_[data.domain].push_back(index);
                out_.switches_.push_back(std::move(one));
            }
        }

        // Adds instances to a Reach, or takes them out.
        void reach(Reach &to, const std::vector<le::OccurrenceOf<le::InstanceId>> &cells, Index item, bool out = false)
        {
            for (const auto &one : cells)
                if (const Index at = leaf(one); at != none)
                    out ? to.remove_leaf(at, item) : to.add_leaf(at, item);
                else if (const Index hier = block(one); hier != none)
                    out ? to.remove(hier, item) : to.add(hier, item);
        }

        void find_domains()
        {
            Reach reached;
            std::map<std::pair<bool, Index>, Index> taken;
            Examples twice;
            for (const le::UpfPowerDomainId id : root_.get_upf_power_intent_domains(*intent_))
            {
                const le::UpfPowerDomainData &data = *root_.get_upf_power_domain(id);
                const Index index = static_cast<Index>(out_.domains_.size());
                domain_index_[id] = index;
                out_.domains_.push_back({.id = id, .name = data.name, .primary = rails_of(root_.get_upf_supply_set_by_name(data.name + ".primary"))});
                if (data.includes_top)
                    reached.add(0, index);
                reach(reached, data.cells, index);
                reach(reached, data.excluded_cells, index, true);
                const auto take = [&](bool is_leaf, Index at, const std::string &name)
                {
                    if (const auto [other, made] = taken.try_emplace({is_leaf, at}, index); !made && other->second != index)
                        twice.add([&] { return std::format("{} ({} and {})", name, out_.domains_[other->second].name, data.name); });
                };
                if (data.includes_top)
                    take(false, 0, "the top design");
                for (const auto &one : data.cells)
                    if (const Index at = leaf(one); at != none)
                        take(true, at, netlist_.instances()[at].name);
                    else if (const Index hier = block(one); hier != none)
                        take(false, hier, netlist_.hier_instances()[hier].name);
            }
            if (twice.count())
                warn("STA-UPF-002", std::format("{} in two power domains; the later one is used: {}", some(twice.count(), "instance is", "instances are"), twice.text()));
            reached.finish(netlist_);
            const auto last = [](const std::vector<Index> &list) { return list.empty() ? none : list.back(); };
            for (Index h = 0; h < netlist_.hier_instances().size(); ++h)
                out_.hier_domains_.push_back(last(reached.hier(h)));
            out_.instance_domains_.reserve(netlist_.instances().size());
            Examples homeless;
            for (Index i = 0; i < netlist_.instances().size(); ++i)
            {
                const bool deleted = netlist_.instances()[i].deleted();
                out_.instance_domains_.push_back(deleted ? none : last(reached.leaf(i, netlist_.instances()[i].hier_parent)));
                if (out_.instance_domains_.back() == none && !deleted)
                    homeless.add([&] { return netlist_.instances()[i].name; });
            }
            if (homeless.count() && !out_.domains_.empty())
                warn("STA-UPF-003", std::format("{} in no power domain: {}", some(homeless.count(), "cell is", "cells are"), homeless.text()));
        }

        static std::string some(std::size_t n, const char *one, const char *many) { return std::format("{} {}", n, n == 1 ? one : many); }

        Rails domain_rails(Index domain) const { return domain == none ? Rails{} : out_.domains_[domain].primary; }

        void find_connections()
        {
            Examples missing;
            for (const le::UpfSupplyConnectionId id : root_.get_upf_power_intent_connections(*intent_))
            {
                const le::UpfSupplyConnectionData &data = *root_.get_upf_supply_connection(id);
                const Index from = supply(node_of(data));
                if (from == none)
                    continue;
                for (std::size_t i = 0; i < data.pin_cells.size() && i < data.pin_names.size(); ++i)
                {
                    const Index at = leaf(data.pin_cells[i]);
                    if (at == none || !cell(at))
                        continue;
                    const auto pg = std::ranges::find(cell(at)->pg_pins, data.pin_names[i], &CompiledPgPin::name);
                    if (pg == cell(at)->pg_pins.end())
                    {
                        missing.add([&] { return std::format("{}/{} ({})", netlist_.instances()[at].name, data.pin_names[i], cell(at)->name); });
                        continue;
                    }
                    const auto [known, made] = pins_.try_emplace({at, static_cast<Index>(pg - cell(at)->pg_pins.begin())}, from);
                    if (!made && known->second != from)
                        conflicts_.add([&] { return std::format("{}/{} ({} and {})", netlist_.instances()[at].name, pg->name, out_.name(known->second), out_.name(from)); });
                    known->second = from;
                }
                if (data.pg_types.empty())
                    continue;
                const Index index = static_cast<Index>(typed_.size());
                const auto domain = domain_index_.find(data.domain);
                typed_.push_back({.supply = from, .domain = domain == domain_index_.end() ? none : domain->second, .types = data.pg_types});
                reach(typed_reach_, data.cells, index);
                reach(typed_reach_, data.excluded_cells, index, true);
                if (data.whole_scope)
                {
                    const Index scope = data.scope.empty() ? 0 : netlist_.find_hier_instance(data.scope);
                    if (scope != none)
                        typed_reach_.add(scope, index);
                }
                else if (data.cells.empty() && typed_.back().domain != none)
                    typed_reach_.add(0, index); // only that domain's
            }
            typed_reach_.finish(netlist_);
            if (missing.count())
                warn("STA-UPF-004", std::format("connect_supply_net names {} that the library cell doesn't have: {}", some(missing.count(), "power pin", "power pins"), missing.text()));
        }

        // --- Strategies

        struct Strategy
        {
            enum class Kind : std::uint8_t
            {
                isolation,
                level_shifter,
                retention,
            } kind;
            Index domain = none;
            bool whole = false;
            std::optional<le::UpfBoundary> applies_to;
            le::UpfIsolationId isolation;
            // Isolation and retention: their supply. Level shifters: the output side's.
            Rails supply;
            Rails input, internal;
            // Only paths from and to these supplies; none for any.
            Index source = none, sink = none;
            // The nets, and for retention the cells, that it names.
            std::set<Index> nets, excluded_nets;
        };

        void pin_nets(const le::OccurrenceOf<le::InstanceId> &cell, std::set<Index> &nets) const
        {
            if (!root_.get_instance(cell.id))
                return;
            for (const le::PinId pin : root_.get_instance_pins(cell.id))
                if (const Index net = netlist_.net({root_.get_pin(pin)->net, cell.occurrence}); net != none)
                    nets.insert(net);
        }
        std::set<Index> element_nets(const std::vector<le::OccurrenceOf<le::InstanceId>> &cells, const std::vector<le::OccurrenceOf<le::PinId>> &pins,
                                     const std::vector<le::OccurrenceOf<le::PortId>> &ports) const
        {
            std::set<Index> out;
            for (const auto &one : cells)
                pin_nets(one, out);
            for (const auto &one : pins)
                if (const le::PinData *pin = root_.get_pin(one.id))
                    out.insert(netlist_.net({pin->net, one.occurrence}));
            for (const auto &one : ports)
                if (const le::PortData *port = root_.get_port(one.id))
                    out.insert(netlist_.net({port->net, one.occurrence}));
            out.erase(none);
            return out;
        }

        template <class Data>
        Strategy strategy(typename Strategy::Kind kind, Index domain, const Data &data) const
        {
            Strategy out{.kind = kind};
            out.domain = domain;
            out.whole = data.whole_domain;
            out.nets = element_nets(data.cells, data.pins, data.ports);
            out.excluded_nets = element_nets(data.excluded_cells, data.excluded_pins, data.excluded_ports);
            return out;
        }

        // Cells the power intent says implement a strategy.
        void implement(const std::vector<le::OccurrenceOf<le::InstanceId>> &instances, std::map<Index, Index> &by_leaf)
        {
            for (const auto &one : instances)
                if (const Index at = leaf(one); at != none)
                    by_leaf[at] = static_cast<Index>(strategies_.size() - 1);
        }

        void find_strategies()
        {
            for (Index d = 0; d < out_.domains_.size(); ++d)
            {
                const le::UpfPowerDomainId id = out_.domains_[d].id;
                const std::string &name = out_.domains_[d].name;
                for (const le::UpfIsolationId i : root_.get_upf_power_domain_isolations(id))
                {
                    const le::UpfIsolationData &data = *root_.get_upf_isolation(i);
                    if (data.no_isolation)
                        continue;
                    Strategy one = strategy(Strategy::Kind::isolation, d, data);
                    one.isolation = i;
                    one.applies_to = data.applies_to;
                    one.supply = rails_of(data.isolation_supplies.empty() ? "" : data.isolation_supplies.front(), data.power_net, data.ground_net);
                    fill(one.supply, rails_of(name + ".default_isolation"));
                    one.source = rails_of(data.source_supply).power;
                    one.sink = rails_of(data.sink_supply).power;
                    strategies_.push_back(std::move(one));
                    implement(data.instances, isolation_cells_);
                }
                for (const le::UpfLevelShifterId i : root_.get_upf_power_domain_level_shifters(id))
                {
                    const le::UpfLevelShifterData &data = *root_.get_upf_level_shifter(i);
                    if (data.no_shift)
                        continue;
                    Strategy one = strategy(Strategy::Kind::level_shifter, d, data);
                    one.applies_to = data.applies_to;
                    one.supply = rails_of(data.output_supply);
                    one.input = rails_of(data.input_supply);
                    one.internal = rails_of(data.internal_supply);
                    one.source = rails_of(data.source_supply).power;
                    one.sink = rails_of(data.sink_supply).power;
                    strategies_.push_back(std::move(one));
                    implement(data.instances, shifter_cells_);
                }
                for (const le::UpfRetentionId i : root_.get_upf_power_domain_retentions(id))
                {
                    const le::UpfRetentionData &data = *root_.get_upf_retention(i);
                    if (data.no_retention)
                        continue;
                    Strategy one{.kind = Strategy::Kind::retention};
                    one.domain = d;
                    one.supply = rails_of(data.retention_supply, data.power_net, data.ground_net);
                    fill(one.supply, rails_of(name + ".default_retention"));
                    const Index index = static_cast<Index>(strategies_.size());
                    if (data.whole_domain)
                        retained_.add(0, index); // only that domain's
                    reach(retained_, data.cells, index);
                    reach(retained_, data.excluded_cells, index, true);
                    strategies_.push_back(std::move(one));
                    implement(data.instances, retention_cells_);
                }
            }
            retained_.finish(netlist_);
        }

        static void fill(Rails &rails, const Rails &from)
        {
            if (rails.power == none)
                rails.power = from.power;
            if (rails.ground == none)
                rails.ground = from.ground;
        }

        // --- Ports: the supply of what is outside.

        void find_ports()
        {
            const Rails top = domain_rails(out_.hier_domain(0));
            // By how closely an attribute names the port: 1 for the whole design, 2 for the port.
            struct Given
            {
                Rails rails[2]; // driver, receiver
                int rank[2] = {0, 0};
                Rails related;
            };
            std::map<Index, Given> given;
            for (const le::UpfPortAttributeId id : root_.get_upf_power_intent_port_attributes(*intent_))
            {
                const le::UpfPortAttributeData &data = *root_.get_upf_port_attribute(id);
                const Rails rails[2] = {rails_of(data.driver_supply), rails_of(data.receiver_supply)};
                const auto port_named = [&](const std::string &name) { return name.empty() ? none : out_.find(data.scope.empty() ? name : data.scope + "/" + name); };
                const Rails related{port_named(data.related_power_port), port_named(data.related_ground_port)};
                const auto give = [&](Index port, int rank)
                {
                    const FlatPin &pin = netlist_.pins()[port];
                    if (data.applies_to == le::UpfBoundary::INPUTS && pin.direction != netlist::PinDirection::input)
                        return;
                    if (data.applies_to == le::UpfBoundary::OUTPUTS && pin.direction != netlist::PinDirection::output)
                        return;
                    if (std::ranges::any_of(data.excluded_ports, [&](const auto &out) { return out.occurrence.empty() && out.id == pin.port; }))
                        return;
                    Given &to = given[port];
                    for (int i = 0; i < 2; ++i)
                        if (rails[i] != Rails{} && rank >= to.rank[i])
                        {
                            to.rails[i] = rails[i];
                            to.rank[i] = rank;
                        }
                    Rails own = related;
                    fill(own, to.related);
                    to.related = own;
                };
                if (std::ranges::contains(data.elements, std::string()))
                    for (const Index port : netlist_.ports())
                        give(port, 1);
                for (const auto &port : data.ports)
                    if (const Index at = port.occurrence.empty() ? netlist_.port(port.id) : none; at != none)
                        give(at, 2);
            }
            for (const Index port : netlist_.ports())
            {
                const bool input = netlist_.pins()[port].direction != netlist::PinDirection::output;
                Rails out = given[port].rails[input ? 0 : 1];
                if (netlist_.pins()[port].direction == netlist::PinDirection::inout)
                    fill(out, given[port].rails[1]);
                fill(out, given[port].related);
                fill(out, top);
                out_.ports_.emplace(port, out);
            }
        }

        // --- Power pins

        void set(Index instance, std::size_t pg, Index supply, Origin origin)
        {
            out_.pg_[out_.first_pg_[instance] + pg] = supply;
            out_.origins_[out_.first_pg_[instance] + pg] = supply == none ? Origin::unknown : origin;
        }

        void connect_pins()
        {
            std::vector<netlist::PgConnection> connections = netlist_.pg_connections();
            std::ranges::stable_sort(connections, {}, &netlist::PgConnection::instance);
            auto wired = connections.begin();
            std::vector<Index> crossings;
            std::vector<Index> own; // the leaf's power pins' supplies in the netlist
            for (Index i = 0; i < leaves_.size(); ++i)
            {
                const CompiledCell *c = cell(i);
                own.assign(c ? c->pg_pins.size() : 0, none);
                for (; wired != connections.end() && wired->instance == i; ++wired)
                    if (c && wired->net != none)
                        own[static_cast<std::size_t>(wired->pg_pin)] = net_supplies_.at(wired->net);
                if (!c)
                    continue;
                for (std::size_t pg = 0; pg < own.size(); ++pg)
                    connect(i, *c, pg, own[pg]);
                if (is_crossing(*c))
                    crossings.push_back(i);
                else if (intent_)
                    finish_cell(i, *c);
            }
            // Theirs depend on the cells at both their sides.
            if (intent_)
                for (const Index i : crossings)
                    finish_crossing(i, *cell(i));
        }

        // What the power intent or the netlist says of the pin itself.
        void connect(Index i, const CompiledCell &c, std::size_t pg, Index wired)
        {
            const std::string_view type = type_name(type_of(c.pg_pins[pg]));
            Index said = none;
            Origin origin = Origin::pin;
            if (const auto at = pins_.find({i, static_cast<Index>(pg)}); at != pins_.end())
                said = at->second;
            if (said == none && !typed_.empty())
            {
                const std::vector<Index> &reaching = typed_reach_.leaf(i, netlist_.instances()[i].hier_parent);
                for (auto at = reaching.rbegin(); said == none && at != reaching.rend(); ++at)
                    if (const Typed &t = typed_[*at]; (t.domain == none || t.domain == out_.domain(i)) && std::ranges::contains(t.types, type))
                        said = t.supply;
                origin = Origin::pg_type;
            }
            if (said == none)
                return set(i, pg, wired, Origin::netlist);
            set(i, pg, said, origin);
            if (wired != none && wired != said)
                disagree(i, c, pg, said, wired);
        }
        void disagree(Index i, const CompiledCell &c, std::size_t pg, Index said, Index wired)
        {
            if (is_stranger(wired))
                return;
            out_.disagreements_.push_back({.instance = i, .pg_pin = pg, .said = said, .wired = wired});
            conflicts_.add([&] { return std::format("{}/{} ({} in the power intent, {} in the netlist)", netlist_.instances()[i].name, c.pg_pins[pg].name, out_.name(said), out_.name(wired)); });
        }
        // A net that the power intent doesn't know can be any supply.
        bool is_stranger(Index supply) const
        {
            const Supply &one = out_.supplies_[supply];
            return one.names.size() == 1 && names_[nodes_.at(one.name)].kind == wire;
        }

        bool unknown(Index i, std::size_t pg) const { return out_.pg_[out_.first_pg_[i] + pg] == none; }

        // What a pin has unless a strategy says otherwise.
        Index primary(Index domain, Type type) const
        {
            if (domain == none)
                return none;
            if (side_of(type) == Side::well)
                return function_of(root_.get_upf_supply_set(root_.get_upf_supply_set_by_name(out_.domains_[domain].name + ".primary")), type_name(type));
            const Rails &rails = out_.domains_[domain].primary;
            return side_of(type) == Side::power ? rails.power : rails.ground;
        }

        // The one other supply that a domain's cells can have: the available ones, the other
        // supply sets of its own, and its strategies'. Its primary one when there is no
        // other and nothing switches it off; none when that doesn't say.
        const Rails &standby(Index domain)
        {
            const auto [at, made] = standby_.try_emplace(domain);
            if (!made)
                return at->second;
            const Rails &main = out_.domains_[domain].primary;
            std::set<Index> power, ground;
            const auto add = [&](const Rails &rails)
            {
                power.insert(rails.power);
                ground.insert(rails.ground);
            };
            const le::UpfPowerDomainData &data = *root_.get_upf_power_domain(out_.domains_[domain].id);
            for (const std::string &name : data.available_supplies)
                add(rails_of(name));
            for (const le::UpfSupplySetId set : root_.get_upf_power_domain_supply_sets(out_.domains_[domain].id))
                add(rails_of(set));
            for (const Strategy &s : strategies_)
                if (s.domain == domain && s.kind != Strategy::Kind::level_shifter)
                    add(s.supply);
            const auto one = [&](std::set<Index> &from, Index usual)
            {
                from.erase(none);
                from.erase(usual);
                if (from.size() == 1)
                    return *from.begin();
                return from.empty() && usual != none && out_.supplies_[usual].switches.empty() ? usual : none;
            };
            at->second = {one(power, main.power), one(ground, main.ground)};
            return at->second;
        }

        void finish_cell(Index i, const CompiledCell &c)
        {
            const Index domain = out_.domain(i);
            const Switch *power_switch = nullptr;
            if (const auto at = switch_cells_.find(i); at != switch_cells_.end())
                power_switch = &out_.switches_[at->second];
            else if (c.switch_cell_type == le::LibertySwitchCellType::COARSE_GRAIN && domain != none)
                if (const auto own = domain_switches_.find(out_.domains_[domain].id); own != domain_switches_.end() && own->second.size() == 1)
                    power_switch = &out_.switches_[own->second.front()];
            // A header switches the power, a footer the ground.
            const bool footer = std::ranges::any_of(c.pg_pins, [](const CompiledPgPin &p) { return type_of(p) == Type::INTERNAL_GROUND; });
            const bool elsewhere = power_switch || c.switch_cell_type == le::LibertySwitchCellType::COARSE_GRAIN ||
                                   (c.always_on && std::ranges::none_of(c.pg_pins, [](const CompiledPgPin &p) { return is_backup(type_of(p)); }));
            const Type in = footer ? Type::PRIMARY_GROUND : Type::PRIMARY_POWER, out = footer ? Type::INTERNAL_GROUND : Type::INTERNAL_POWER;

            const Strategy *retention = nullptr;
            if (const auto at = retention_cells_.find(i); at != retention_cells_.end())
                retention = &strategies_[at->second];
            else if (c.is_retention_cell)
            {
                const std::vector<Index> &reaching = retained_.leaf(i, netlist_.instances()[i].hier_parent);
                for (auto at = reaching.rbegin(); !retention && at != reaching.rend(); ++at)
                    if (strategies_[*at].domain == domain)
                        retention = &strategies_[*at];
            }
            for (std::size_t pg = 0; pg < c.pg_pins.size(); ++pg)
            {
                const Type type = type_of(c.pg_pins[pg]);
                if (!unknown(i, pg))
                {
                    const Index wired = out_.pg_supply(i, pg), usual = primary(domain, type);
                    if (!elsewhere && (type == Type::PRIMARY_POWER || type == Type::PRIMARY_GROUND) && out_.pg_origin(i, pg) == Origin::netlist && usual != none && usual != wired && !is_stranger(wired))
                        out_.disagreements_.push_back({.instance = i, .pg_pin = pg, .said = usual, .wired = wired, .by_domain = true});
                    continue;
                }
                const bool is_switched = type == Type::INTERNAL_POWER || type == Type::INTERNAL_GROUND;
                if (power_switch && type == out)
                    set(i, pg, power_switch->output, Origin::strategy);
                else if (power_switch && type == in)
                    set(i, pg, power_switch->inputs.size() == 1 ? power_switch->inputs.front() : none, Origin::strategy);
                else if (is_backup(type) && domain != none)
                {
                    const Rails rails = retention ? retention->supply : standby(domain);
                    set(i, pg, side_of(type) == Side::power ? rails.power : rails.ground, Origin::strategy);
                }
                else if (c.switch_cell_type == le::LibertySwitchCellType::COARSE_GRAIN && (is_switched || type == in))
                    set(i, pg, none, Origin::unknown); // which of the domain's switches it is can't be told
                else // a macro's own switch gives its internal supply the primary one's voltage
                    set(i, pg, primary(domain, type), Origin::domain);
            }
        }

        // One end of the path through level shifters and isolation cells.
        struct End
        {
            Index pin = none;
            std::set<Index> nets; // on the way
        };
        // From a net to what drives it, or to what it drives.
        End end_of(Index net, bool driver) const
        {
            End out;
            for (int most = 0; net != none && most < 8; ++most)
            {
                out.nets.insert(net);
                Index next = none;
                for (const Index p : netlist_.nets()[net].pins)
                {
                    const FlatPin &pin = netlist_.pins()[p];
                    if (!(driver ? pin.drives() : pin.loads()))
                        continue;
                    const Index leaf = pin.instance;
                    // Of several, the choice doesn't depend on how the netlist orders them.
                    if (leaf == none || !cell(leaf) || !is_crossing(*cell(leaf)))
                    {
                        const auto rank = [&](Index at) { return std::pair(domain_at(at), out_.rails(at).power); };
                        if (out.pin == none || rank(p) < rank(out.pin))
                            out.pin = p;
                    }
                    else if ((driver || pin.lib_pin == data_pin(*cell(leaf))) && (next == none || netlist_.instances()[leaf].name < netlist_.instances()[next].name))
                        next = leaf;
                }
                if (out.pin != none)
                    return out;
                net = next == none ? none : net_at(next, driver ? data_pin(*cell(next)) : output_pin(*cell(next)));
            }
            return out;
        }
        Index net_at(Index leaf, int lib_pin) const
        {
            const FlatInstance &instance = netlist_.instances()[leaf];
            for (Index p = instance.first_pin; lib_pin >= 0 && p < instance.first_pin + instance.pin_count; ++p)
                if (netlist_.pins()[p].lib_pin == lib_pin)
                    return netlist_.pins()[p].net;
            return none;
        }
        Index domain_at(Index at) const
        {
            if (at == none)
                return none;
            const FlatPin &pin = netlist_.pins()[at];
            return pin.is_port() ? out_.hier_domain(0) : out_.domain(pin.instance);
        }

        // The strategy that a level shifter or isolation cell between two ends
        // implements: one that names the signal before one for a whole domain.
        const Strategy *strategy_for(Index i, Strategy::Kind kind, const End &from, const End &to) const
        {
            const auto &named = kind == Strategy::Kind::isolation ? isolation_cells_ : shifter_cells_;
            if (const auto at = named.find(i); at != named.end())
                return &strategies_[at->second];
            const Index before = domain_at(from.pin), after = domain_at(to.pin);
            const auto on_the_way = [&](const std::set<Index> &nets)
            { return std::ranges::any_of(nets, [&](Index net) { return from.nets.contains(net) || to.nets.contains(net); }); };
            const auto fits = [&](Index asked, const End &end) { return asked == none || end.pin == none || out_.rails(end.pin).power == asked; };
            const Strategy *best = nullptr;
            int best_rank = -1;
            for (const Strategy &s : strategies_)
            {
                if (s.kind != kind || (before == after && !on_the_way(s.nets)) || on_the_way(s.excluded_nets) || !fits(s.source, from) || !fits(s.sink, to))
                    continue;
                const bool out = s.domain == before && s.applies_to != le::UpfBoundary::INPUTS, in = s.domain == after && s.applies_to != le::UpfBoundary::OUTPUTS;
                if (!(out || in) || !(s.whole || on_the_way(s.nets)))
                    continue;
                // Without -applies_to it is for outputs first, as in UPF 1.0.
                const int rank = 2 * !s.whole + out;
                if (rank > best_rank)
                {
                    best = &s;
                    best_rank = rank;
                }
            }
            return best;
        }

        void finish_crossing(Index i, const CompiledCell &c)
        {
            const int in = data_pin(c), out = output_pin(c);
            const End from = end_of(net_at(i, in), true), to = end_of(net_at(i, out), false);
            const Strategy *isolation = c.is_level_shifter && !c.is_isolation_cell && !isolation_cells_.contains(i) ? nullptr : strategy_for(i, Strategy::Kind::isolation, from, to);
            if (isolation)
                out_.isolations_.push_back({.instance = i, .strategy = isolation->isolation, .source = from.pin});
            const Strategy *shifter = c.is_level_shifter ? strategy_for(i, Strategy::Kind::level_shifter, from, to) : nullptr;
            const bool backed = std::ranges::any_of(c.pg_pins, [](const CompiledPgPin &p) { return is_backup(type_of(p)); });

            const Index domain = out_.domain(i);
            for (std::size_t pg = 0; pg < c.pg_pins.size(); ++pg)
            {
                if (!unknown(i, pg))
                    continue;
                const Type type = type_of(c.pg_pins[pg]);
                const Side side = side_of(type);
                const auto part = [&](const Rails &rails) { return side == Side::power ? rails.power : rails.ground; };
                const auto pin = [&](int lib_pin)
                {
                    if (lib_pin < 0)
                        return -1;
                    const le::liberty::CompiledPin &p = c.pins[static_cast<std::size_t>(lib_pin)];
                    return side == Side::power ? p.power_pin : p.ground_pin;
                };
                Index said = none;
                if (side != Side::well)
                {
                    const bool at_input = pin(in) == static_cast<int>(pg), at_output = pin(out) == static_cast<int>(pg);
                    // The isolation supply holds the output while the rest is off.
                    if (isolation && (backed ? is_backup(type) : !c.is_level_shifter || at_output))
                        said = part(isolation->supply);
                    if (said == none && c.is_level_shifter && at_input != at_output)
                    {
                        const End &end = at_input ? from : to;
                        said = shifter ? part(at_input ? shifter->input : shifter->supply) : none;
                        if (said == none && end.pin != none)
                            said = part(out_.rails(end.pin));
                    }
                    else if (said == none && shifter)
                        said = part(at_output ? shifter->supply : shifter->internal);
                    if (said == none && is_backup(type) && domain != none)
                        said = part(standby(domain));
                }
                if (said != none)
                    set(i, pg, said, Origin::strategy);
                else if (!is_backup(type))
                    set(i, pg, primary(domain, type), Origin::domain);
            }
        }

        void report()
        {
            if (!intent_)
                return;
            if (strangers_.count())
                warn("STA-UPF-005", std::format("the netlist connects power pins to {} the power intent doesn't have: {}", some(strangers_.count(), "net", "nets"), strangers_.text()));
            if (conflicts_.count())
                warn("STA-UPF-006", std::format("{} connected to two supplies: {}", some(conflicts_.count(), "power pin or net is", "power pins or nets are"), conflicts_.text()));
            Examples open;
            for (Index i = 0; i < leaves_.size(); ++i)
                if (const CompiledCell *c = cell(i); c && out_.domain(i) != none)
                    for (std::size_t pg = 0; pg < c->pg_pins.size(); ++pg)
                        if (unknown(i, pg) && side_of(type_of(c->pg_pins[pg])) != Side::well)
                            open.add([&] { return std::format("{}/{} ({})", netlist_.instances()[i].name, c->pg_pins[pg].name, c->name); });
            if (open.count())
                warn("STA-UPF-007", std::format("nothing says which supply {} to: {}", some(open.count(), "power pin connects", "power pins connect"), open.text()));
        }

        struct Name
        {
            std::string name;
            Kind kind;
        };
        struct Typed
        {
            Index supply = none, domain = none;
            std::vector<std::string> types;
        };

        const le::Root &root_;
        util::MessageLog *messages_;
        Supplies &out_;
        const FlatNetlist &netlist_;
        const std::vector<netlist::LeafCells::Leaf> &leaves_;
        std::optional<le::UpfPowerIntentId> intent_;

        std::vector<Name> names_;
        std::vector<Index> parent_, supply_of_;
        std::unordered_map<std::string, Index> nodes_;
        std::unordered_map<Index, Index> net_supplies_;

        std::map<le::UpfPowerDomainId, Index> domain_index_;
        std::map<le::UpfPowerDomainId, std::vector<Index>> domain_switches_;
        std::map<Index, Index> switch_cells_, isolation_cells_, shifter_cells_, retention_cells_;
        // (leaf, power pin) -> supply, and connections by type.
        std::map<std::pair<Index, Index>, Index> pins_;
        std::vector<Typed> typed_;
        Reach typed_reach_, retained_;
        std::vector<Strategy> strategies_;
        std::map<Index, Rails> standby_;
        Examples conflicts_, strangers_;
    };

    std::shared_ptr<const Supplies> Supplies::build(const le::Root &root, std::shared_ptr<const netlist::FlatNetlist> netlist,
                                                    std::shared_ptr<const netlist::LeafCells> cells, util::MessageLog *messages)
    {
        auto out = std::make_shared<Supplies>();
        out->netlist_ = std::move(netlist);
        out->cells_ = std::move(cells);
        Builder(root, messages, *out).run();
        return out;
    }

    Index Supplies::find(const std::string &full_name) const
    {
        const auto at = by_name_.find(full_name);
        return at == by_name_.end() ? none : at->second;
    }

    Rails Supplies::rails(Index pin) const
    {
        const FlatPin &p = netlist_->pins()[pin];
        if (p.is_port())
        {
            const auto at = ports_.find(pin);
            return at == ports_.end() ? Rails{} : at->second;
        }
        const CompiledCell *cell = cells_->leaves[p.instance].cell;
        const Index at = domain(p.instance);
        const Rails usual = at == none ? Rails{} : domains_[at].primary;
        if (!cell || p.lib_pin < 0)
            return usual;
        const le::liberty::CompiledPin &pin_of = cell->pins[static_cast<std::size_t>(p.lib_pin)];
        // A cell with no such power pins has its domain's supply.
        const auto of = [&](int pg, Side side, Index otherwise)
        {
            if (pg >= 0)
                return pg_supply(p.instance, static_cast<std::size_t>(pg));
            return std::ranges::any_of(cell->pg_pins, [&](const CompiledPgPin &one) { return side_of(type_of(one)) == side; }) ? none : otherwise;
        };
        return {of(pin_of.power_pin, Side::power, usual.power), of(pin_of.ground_pin, Side::ground, usual.ground)};
    }
}
