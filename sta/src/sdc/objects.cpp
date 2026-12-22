#include "sdc/objects.hpp"

#include "liberty/compiled.hpp"
#include "sdc/compiled.hpp"
#include "search/clock_network.hpp"
#include "util/match.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <map>
#include <set>

namespace sta::sdc
{
    std::shared_ptr<const search::ClockNetwork> clock_network(const SdcContext &context)
    {
        auto graph = context.graph();
        if (!graph)
            return nullptr;
        auto compiled = std::make_shared<const CompiledSdc>(CompiledSdc::compile(context.root(), context.mode(), graph->netlist_ptr()));
        auto arcs = search::ModeArcs::build(context.root(), compiled.get(), *graph);
        return search::ClockNetwork::build(context.root(), std::move(compiled), search::mode_graph(std::move(graph), std::move(arcs)));
    }

    using netlist::FlatNetlist;
    using netlist::Index;
    using netlist::none;

    std::string_view class_name(ObjectKind kind)
    {
        switch (kind)
        {
        case ObjectKind::cell:
        case ObjectKind::hier_cell:
            return "cell";
        case ObjectKind::pin:
        case ObjectKind::hier_pin:
            return "pin";
        case ObjectKind::port:
            return "port";
        case ObjectKind::net:
            return "net";
        case ObjectKind::lib:
            return "lib";
        case ObjectKind::lib_cell:
            return "lib_cell";
        case ObjectKind::lib_pin:
            return "lib_pin";
        case ObjectKind::clock:
            return "clock";
        }
        return "object";
    }

    KindSet::KindSet(std::initializer_list<ObjectKind> kinds)
    {
        for (ObjectKind kind : kinds)
        {
            bits |= 1u << static_cast<unsigned>(kind);
            if (kind == ObjectKind::cell)
                bits |= 1u << static_cast<unsigned>(ObjectKind::hier_cell);
            if (kind == ObjectKind::pin)
                bits |= 1u << static_cast<unsigned>(ObjectKind::hier_pin);
        }
    }

    namespace
    {
        const FlatNetlist &netlist_of(const SdcContext &context) { return *context.netlist(); }

        le::StaClockId clock_id(const SdcContext &context, std::uint32_t index)
        {
            const auto clocks = context.root().get_sta_mode_clocks(context.mode());
            return clocks[index];
        }

        const le::StaClockData &clock_data(const SdcContext &context, std::uint32_t index)
        {
            return *context.root().get_sta_clock(clock_id(context, index));
        }

        Result<const FlatNetlist *> need_netlist(const SdcContext &context, std::string_view command)
        {
            if (!context.netlist())
                return fail("STA-SDC-021", std::format("{}: no design is linked (read a netlist, then sta_link)", command));
            return context.netlist();
        }

        Result<const liberty::CompiledLibraries *> need_libraries(const SdcContext &context, std::string_view command)
        {
            if (!context.libraries())
                return fail("STA-SDC-021", std::format("{}: no library is loaded (liberty_read)", command));
            return context.libraries();
        }

        char separator(const SdcContext &context)
        {
            const std::string &s = context.mode_data().hierarchy_separator;
            return s.empty() ? '/' : s[0];
        }

        // `name` with the netlist's '/' shown as `sep`.
        std::string show(std::string name, char sep)
        {
            if (sep != '/')
                std::ranges::replace(name, '/', sep);
            return name;
        }

        // The name of a net segment: its hierarchical occurrence's name and its Net's.
        std::string segment_name(const SdcContext &context, Index net, std::size_t segment)
        {
            const FlatNetlist &n = netlist_of(context);
            const auto &[hier, id] = n.nets()[net].segments[segment];
            const le::NetData *data = context.root().get_net(id);
            const std::string local = data ? data->name : n.nets()[net].name;
            const std::string &prefix = n.hier_instances()[hier].name;
            return prefix.empty() ? local : prefix + "/" + local;
        }

        // The net segment at hierarchical occurrence `hier`, else the first.
        std::uint32_t segment_at(const FlatNetlist &n, Index net, Index hier)
        {
            const auto &segments = n.nets()[net].segments;
            for (std::size_t i = 0; i < segments.size(); ++i)
                if (segments[i].first == hier)
                    return static_cast<std::uint32_t>(i);
            return 0;
        }

        // Raw full name, with '/'.
        std::string raw_name(const SdcContext &context, const ObjectRef &ref)
        {
            switch (ref.kind)
            {
            case ObjectKind::cell:
                return netlist_of(context).instances()[ref.a].name;
            case ObjectKind::hier_cell:
                return netlist_of(context).hier_instances()[ref.a].name;
            case ObjectKind::pin:
            case ObjectKind::port:
                return netlist_of(context).pin_name(ref.a);
            case ObjectKind::hier_pin:
                return netlist_of(context).hier_pins()[ref.a].name;
            case ObjectKind::net:
                return segment_name(context, ref.a, ref.b);
            case ObjectKind::lib:
                return context.libraries()->libraries()[ref.a]->name();
            case ObjectKind::lib_cell:
            {
                const auto &lib = *context.libraries()->libraries()[ref.a];
                return lib.name() + "/" + lib.cells()[ref.b].name;
            }
            case ObjectKind::lib_pin:
            {
                const auto &lib = *context.libraries()->libraries()[ref.a];
                return lib.name() + "/" + lib.cells()[ref.b].name + "/" + lib.cells()[ref.b].pins[ref.c].name;
            }
            case ObjectKind::clock:
                return clock_data(context, ref.a).name;
            }
            return {};
        }

        bool is_netlist(ObjectKind kind)
        {
            return kind != ObjectKind::lib && kind != ObjectKind::lib_cell && kind != ObjectKind::lib_pin && kind != ObjectKind::clock;
        }

        std::string last_part(const std::string &name)
        {
            const std::size_t slash = name.rfind('/');
            return slash == std::string::npos ? name : name.substr(slash + 1);
        }

        std::string direction_name(netlist::PinDirection direction)
        {
            switch (direction)
            {
            case netlist::PinDirection::input:
                return "in";
            case netlist::PinDirection::output:
                return "out";
            case netlist::PinDirection::inout:
                return "inout";
            case netlist::PinDirection::internal:
                return "internal";
            case netlist::PinDirection::unknown:
                break;
            }
            return "unknown";
        }

        std::string direction_name(le::LibertyPinDirection direction)
        {
            switch (direction)
            {
            case le::LibertyPinDirection::INPUT:
                return "in";
            case le::LibertyPinDirection::OUTPUT:
                return "out";
            case le::LibertyPinDirection::INOUT:
                return "inout";
            case le::LibertyPinDirection::INTERNAL:
                return "internal";
            }
            return "unknown";
        }

        const liberty::CompiledCell *leaf_cell(const SdcContext &context, Index instance)
        {
            return netlist_of(context).instances()[instance].cell;
        }

        const liberty::CompiledPin *leaf_lib_pin(const SdcContext &context, Index pin)
        {
            const auto &p = netlist_of(context).pins()[pin];
            if (p.is_port() || p.lib_pin < 0)
                return nullptr;
            const liberty::CompiledCell *cell = leaf_cell(context, p.instance);
            return cell ? &cell->pins[static_cast<std::size_t>(p.lib_pin)] : nullptr;
        }

        bool is_register(const liberty::CompiledCell &cell) { return cell.register_class != le::LibertyRegisterClass::NONE && !cell.is_clock_gate; }
        bool is_latch(const liberty::CompiledCell &cell)
        {
            return cell.register_class == le::LibertyRegisterClass::LATCH || cell.register_class == le::LibertyRegisterClass::LATCH_BANK;
        }

        // A sequential cell's pins by role, from its arcs (and is_clock).
        struct PinRoles
        {
            std::vector<bool> clock, data, async, output;
        };

        PinRoles pin_roles(const liberty::CompiledCell &cell)
        {
            using T = le::LibertyTimingType;
            PinRoles roles;
            const std::size_t n = cell.pins.size();
            roles.clock.assign(n, false);
            roles.data.assign(n, false);
            roles.async.assign(n, false);
            roles.output.assign(n, false);
            auto mark = [n](std::vector<bool> &set, int pin) {
                if (pin >= 0 && static_cast<std::size_t>(pin) < n)
                    set[static_cast<std::size_t>(pin)] = true;
            };
            for (std::size_t i = 0; i < n; ++i)
                if (cell.pins[i].is_clock)
                    roles.clock[i] = true;
            for (const liberty::CompiledArc &arc : cell.arcs)
                switch (arc.timing_type)
                {
                case T::RISING_EDGE:
                case T::FALLING_EDGE:
                    mark(roles.clock, arc.from_pin);
                    mark(roles.output, arc.to_pin);
                    break;
                case T::PRESET:
                case T::CLEAR:
                    mark(roles.async, arc.from_pin);
                    mark(roles.output, arc.to_pin);
                    break;
                case T::SETUP_RISING:
                case T::SETUP_FALLING:
                case T::HOLD_RISING:
                case T::HOLD_FALLING:
                    mark(roles.clock, arc.from_pin);
                    mark(roles.data, arc.to_pin);
                    break;
                case T::RECOVERY_RISING:
                case T::RECOVERY_FALLING:
                case T::REMOVAL_RISING:
                case T::REMOVAL_FALLING:
                    mark(roles.clock, arc.from_pin);
                    mark(roles.async, arc.to_pin);
                    break;
                default:
                    break;
                }
            // A latch's D->Q arc is combinational; its D is constrained by setup.
            return roles;
        }

        // Cell attributes shared by leaf instances and library cells.
        std::optional<AttrValue> cell_attribute(const liberty::CompiledCell &cell, std::string_view name, bool &known)
        {
            known = true;
            if (name == "area")
                return cell.area;
            if (name == "dont_use")
                return cell.dont_use;
            if (name == "is_sequential")
                return cell.register_class != le::LibertyRegisterClass::NONE;
            if (name == "is_register")
                return is_register(cell);
            if (name == "is_latch")
                return is_latch(cell);
            if (name == "is_clock_gating")
                return cell.is_clock_gate;
            if (name == "is_level_shifter")
                return cell.is_level_shifter;
            if (name == "is_isolation_cell")
                return cell.is_isolation_cell;
            if (name == "is_retention_cell")
                return cell.is_retention_cell;
            if (name == "is_always_on")
                return cell.always_on;
            known = false;
            return std::nullopt;
        }

        constexpr std::string_view cell_flag_names[] = {"dont_use",          "is_sequential",     "is_register",       "is_latch",
                                                        "is_clock_gating",   "is_level_shifter",  "is_isolation_cell", "is_retention_cell",
                                                        "is_always_on"};

        Result<std::optional<AttrValue>> unknown_attribute(ObjectKind kind, std::string_view name)
        {
            return fail("STA-SDC-026", std::format("a {} has no attribute {}", class_name(kind), name));
        }
    }

    std::vector<std::string> attribute_names(ObjectKind kind)
    {
        std::vector<std::string> out{"full_name", "name", "object_class"};
        auto add = [&](std::initializer_list<std::string_view> names) {
            for (std::string_view n : names)
                out.emplace_back(n);
        };
        switch (kind)
        {
        case ObjectKind::cell:
        case ObjectKind::hier_cell:
            add({"ref_name", "lib_cell", "library", "is_hierarchical", "is_black_box", "area"});
            for (std::string_view n : cell_flag_names)
                out.emplace_back(n);
            break;
        case ObjectKind::pin:
        case ObjectKind::hier_pin:
            add({"direction", "pin_direction", "is_port", "is_hierarchical", "is_clock", "lib_pin_name", "cell_name", "net_name"});
            break;
        case ObjectKind::port:
            add({"direction", "pin_direction", "is_port", "is_hierarchical", "net_name"});
            break;
        case ObjectKind::net:
        case ObjectKind::lib:
            break;
        case ObjectKind::lib_cell:
            add({"area", "library"});
            for (std::string_view n : cell_flag_names)
                out.emplace_back(n);
            break;
        case ObjectKind::lib_pin:
            add({"direction", "pin_direction", "is_clock", "library", "lib_cell"});
            break;
        case ObjectKind::clock:
            add({"period", "is_generated", "is_virtual"});
            break;
        }
        std::ranges::sort(out);
        return out;
    }

    std::string token(const SdcContext &context, const ObjectRef &ref)
    {
        const le::ext::WriteView &view = context.view();
        switch (ref.kind)
        {
        case ObjectKind::cell:
        {
            const auto occ = netlist_of(context).occurrence(ref.a);
            return view.format_token(occ.id, occ.occurrence);
        }
        case ObjectKind::hier_cell:
        {
            const auto &h = netlist_of(context).hier_instances()[ref.a];
            return view.format_token(h.instance, netlist_of(context).path(h.parent));
        }
        case ObjectKind::port:
        {
            const auto &p = netlist_of(context).pins()[ref.a];
            return view.format_token(p.port);
        }
        case ObjectKind::pin:
        {
            const auto occ = netlist_of(context).pin_occurrence(ref.a);
            if (!occ.id.valid())
                return "pin:" + netlist_of(context).pin_name(ref.a);
            return view.format_token(occ.id, occ.occurrence);
        }
        case ObjectKind::hier_pin:
        {
            const auto &hp = netlist_of(context).hier_pins()[ref.a];
            return view.format_token(hp.pin, netlist_of(context).path(netlist_of(context).hier_instances()[hp.hier_instance].parent));
        }
        case ObjectKind::net:
        {
            const auto &[hier, id] = netlist_of(context).nets()[ref.a].segments[ref.b];
            return view.format_token(id, netlist_of(context).path(hier));
        }
        case ObjectKind::lib:
            return view.format_token(context.libraries()->libraries()[ref.a]->id());
        case ObjectKind::lib_cell:
            return view.format_token(context.libraries()->libraries()[ref.a]->cells()[ref.b].id);
        case ObjectKind::lib_pin:
            return view.format_token(context.libraries()->libraries()[ref.a]->cells()[ref.b].pins[ref.c].id);
        case ObjectKind::clock:
            return view.format_token(clock_id(context, ref.a));
        }
        return {};
    }

    std::string full_name(const SdcContext &context, const ObjectRef &ref)
    {
        std::string name = raw_name(context, ref);
        return is_netlist(ref.kind) ? show(std::move(name), separator(context)) : name;
    }

    std::string token_list(const SdcContext &context, const std::vector<ObjectRef> &refs)
    {
        std::vector<std::string> tokens;
        tokens.reserve(refs.size());
        for (const ObjectRef &ref : refs)
            tokens.push_back(token(context, ref));
        return util::join_tcl_list(tokens);
    }

    Result<ObjectRef> resolve(const SdcContext &context, std::string_view text)
    {
        auto resolved = context.view().resolve_occurrence_token(text);
        if (!resolved)
            return fail("STA-SDC-023", resolved.error());
        const le::ObjectId &id = resolved->id;
        const le::Occurrence &occ = resolved->occurrence;
        auto not_found = [&](std::string_view what) { return fail("STA-SDC-023", std::format("{} isn't {}", text, what)); };

        if (const auto *clock = std::get_if<le::StaClockId>(&id))
        {
            const auto clocks = context.root().get_sta_mode_clocks(context.mode());
            for (std::size_t i = 0; i < clocks.size(); ++i)
                if (clocks[i] == *clock)
                    return ObjectRef{ObjectKind::clock, static_cast<std::uint32_t>(i)};
            return not_found(std::format("a clock of mode {}", context.mode_data().name));
        }
        // Library objects need no design.
        if (const auto *lib_id = std::get_if<le::LibertyLibraryId>(&id); lib_id && context.libraries())
        {
            const auto &libs = context.libraries()->libraries();
            for (std::size_t i = 0; i < libs.size(); ++i)
                if (libs[i]->id() == *lib_id)
                    return ObjectRef{ObjectKind::lib, static_cast<std::uint32_t>(i)};
            return not_found("a loaded library");
        }
        if (const auto *cell_id = std::get_if<le::LibertyCellId>(&id); cell_id && context.libraries())
        {
            const auto &libs = context.libraries()->libraries();
            for (std::size_t i = 0; i < libs.size(); ++i)
                for (std::size_t j = 0; j < libs[i]->cells().size(); ++j)
                    if (libs[i]->cells()[j].id == *cell_id)
                        return ObjectRef{ObjectKind::lib_cell, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j)};
            return not_found("a loaded library cell");
        }
        if (const auto *pin_id = std::get_if<le::LibertyPinId>(&id); pin_id && context.libraries())
        {
            const auto &libs = context.libraries()->libraries();
            for (std::size_t i = 0; i < libs.size(); ++i)
                for (std::size_t j = 0; j < libs[i]->cells().size(); ++j)
                {
                    const auto &pins = libs[i]->cells()[j].pins;
                    for (std::size_t k = 0; k < pins.size(); ++k)
                        if (pins[k].id == *pin_id)
                            return ObjectRef{ObjectKind::lib_pin, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j),
                                             static_cast<std::uint32_t>(k)};
                }
            return not_found("a loaded library pin");
        }

        auto netlist = need_netlist(context, text);
        if (!netlist)
            return std::unexpected(netlist.error());
        const FlatNetlist &n = **netlist;
        if (const auto *inst = std::get_if<le::InstanceId>(&id))
        {
            if (Index leaf = n.instance({*inst, occ}); leaf != none)
                return ObjectRef{ObjectKind::cell, leaf};
            le::Occurrence path = occ;
            path.path.push_back(*inst);
            if (Index hier = n.hier_instance(path); hier != none && hier != 0)
                return ObjectRef{ObjectKind::hier_cell, hier};
            return not_found("an instance of the linked design");
        }
        if (const auto *pin = std::get_if<le::PinId>(&id))
        {
            if (Index leaf = n.pin({*pin, occ}); leaf != none)
                return ObjectRef{n.pins()[leaf].is_port() ? ObjectKind::port : ObjectKind::pin, leaf};
            for (std::size_t i = 0; i < n.hier_pins().size(); ++i)
            {
                const auto &hp = n.hier_pins()[i];
                if (hp.pin == *pin && n.path(n.hier_instances()[hp.hier_instance].parent) == occ)
                    return ObjectRef{ObjectKind::hier_pin, static_cast<std::uint32_t>(i)};
            }
            return not_found("a pin of the linked design");
        }
        if (const auto *port = std::get_if<le::PortId>(&id))
        {
            if (Index p = n.port(*port); p != none)
                return ObjectRef{ObjectKind::port, p};
            return not_found("a port of the linked design");
        }
        if (const auto *net = std::get_if<le::NetId>(&id))
        {
            if (Index flat = n.net({*net, occ}); flat != none)
            {
                const auto &segments = n.nets()[flat].segments;
                for (std::size_t i = 0; i < segments.size(); ++i)
                    if (segments[i].second == *net && n.path(segments[i].first) == occ)
                        return ObjectRef{ObjectKind::net, flat, static_cast<std::uint32_t>(i)};
                return ObjectRef{ObjectKind::net, flat, 0};
            }
            return not_found("a net of the linked design");
        }
        return fail("STA-SDC-023", std::format("{} isn't a cell, pin, port, net or library object", text));
    }

    namespace
    {
        bool looks_like_token(std::string_view word)
        {
            const std::size_t colon = word.find(':');
            if (colon == std::string_view::npos || colon == 0)
                return false;
            return std::ranges::all_of(word.substr(0, colon), [](char c) { return std::islower(static_cast<unsigned char>(c)) || c == '_'; });
        }

        // The full netlist name ('/') of `name` relative to current_instance,
        // written with the mode's separator.
        std::string from_current(const SdcContext &context, std::string_view name, char sep)
        {
            std::string local(name);
            if (sep != '/')
                std::ranges::replace(local, sep, '/');
            if (local.starts_with('/'))
                return local.substr(1);
            const std::string &current = context.mode_data().current_instance;
            return current.empty() ? local : current + "/" + local;
        }

        // Exact lookups of one name, in implicit-object order.
        std::vector<ObjectRef> lookup(const SdcContext &context, std::string_view name, KindSet allowed)
        {
            std::vector<ObjectRef> found;
            if (allowed.has(ObjectKind::clock))
            {
                const auto clocks = context.root().get_sta_mode_clocks(context.mode());
                for (std::size_t i = 0; i < clocks.size(); ++i)
                    if (context.root().get_sta_clock(clocks[i])->name == name)
                        found.push_back({ObjectKind::clock, static_cast<std::uint32_t>(i)});
            }
            if (const FlatNetlist *n = context.netlist())
            {
                const std::string full = from_current(context, name, separator(context));
                if (allowed.has(ObjectKind::port) && context.mode_data().current_instance.empty())
                    if (Index p = n->find_port(name); p != none)
                        found.push_back({ObjectKind::port, p});
                if (allowed.has(ObjectKind::pin) && full.find('/') != std::string::npos)
                {
                    if (Index p = n->find_pin(full); p != none && !n->pins()[p].is_port())
                        found.push_back({ObjectKind::pin, p});
                    else if (Index h = n->find_hier_pin(full); h != none)
                        found.push_back({ObjectKind::hier_pin, h});
                }
                if (allowed.has(ObjectKind::cell))
                {
                    if (Index i = n->find_instance(full); i != none)
                        found.push_back({ObjectKind::cell, i});
                    else if (Index h = n->find_hier_instance(full); h != none && h != 0)
                        found.push_back({ObjectKind::hier_cell, h});
                }
                if (allowed.has(ObjectKind::net))
                    if (Index net = n->find_net(full); net != none)
                    {
                        std::uint32_t segment = 0;
                        for (std::size_t s = 0; s < n->nets()[net].segments.size(); ++s)
                            if (segment_name(context, net, s) == full)
                                segment = static_cast<std::uint32_t>(s);
                        found.push_back({ObjectKind::net, net, segment});
                    }
            }
            if (const liberty::CompiledLibraries *libs = context.libraries())
            {
                // lib, lib/cell, lib/cell/pin; a cell without its library is searched in load order.
                const auto &list = libs->libraries();
                const std::string text(name);
                const std::size_t first = text.find('/');
                for (std::size_t i = 0; i < list.size(); ++i)
                {
                    const auto &lib = *list[i];
                    if (allowed.has(ObjectKind::lib) && lib.name() == text)
                        found.push_back({ObjectKind::lib, static_cast<std::uint32_t>(i)});
                    std::string rest = text;
                    if (first != std::string::npos && text.substr(0, first) == lib.name())
                        rest = text.substr(first + 1);
                    const std::size_t slash = rest.find('/');
                    const std::string cell_name = rest.substr(0, slash);
                    const liberty::CompiledCell *cell = lib.cell(cell_name);
                    if (!cell)
                        continue;
                    const auto j = static_cast<std::uint32_t>(cell - lib.cells().data());
                    if (slash == std::string::npos && allowed.has(ObjectKind::lib_cell))
                        found.push_back({ObjectKind::lib_cell, static_cast<std::uint32_t>(i), j});
                    if (slash != std::string::npos && allowed.has(ObjectKind::lib_pin))
                        if (int k = cell->pin(rest.substr(slash + 1)); k >= 0)
                            found.push_back({ObjectKind::lib_pin, static_cast<std::uint32_t>(i), j, static_cast<std::uint32_t>(k)});
                }
            }
            return found;
        }

        std::string kinds_text(KindSet allowed)
        {
            std::vector<std::string_view> names;
            for (ObjectKind kind : {ObjectKind::clock, ObjectKind::cell, ObjectKind::pin, ObjectKind::port, ObjectKind::net, ObjectKind::lib,
                                    ObjectKind::lib_cell, ObjectKind::lib_pin})
                if (allowed.has(kind))
                    names.push_back(class_name(kind));
            std::string out;
            for (std::size_t i = 0; i < names.size(); ++i)
                out += std::string(i == 0 ? "" : i + 1 == names.size() ? " or " : ", ") + std::string(names[i]);
            return out;
        }
    }

    Result<std::vector<ObjectRef>> objects(SdcContext &context, const std::vector<std::string> &words, KindSet allowed, bool quiet)
    {
        std::vector<ObjectRef> out;
        for (const std::string &word : words)
        {
            // A nested list ([list [get_ports a] [get_ports b]] makes one): its elements.
            if (word.find_first_of(" \t\n{") != std::string::npos)
                if (auto inner = util::split_tcl_list(word); inner && (inner->size() != 1 || inner->front() != word))
                {
                    auto nested = objects(context, *inner, allowed, quiet);
                    if (!nested)
                        return nested;
                    out.insert(out.end(), nested->begin(), nested->end());
                    continue;
                }
            if (looks_like_token(word))
            {
                auto ref = resolve(context, word);
                if (!ref)
                    return std::unexpected(ref.error());
                if (!allowed.has(ref->kind))
                    return fail("STA-SDC-027", std::format("{} is a {}; expected a {}", word, class_name(ref->kind), kinds_text(allowed)));
                out.push_back(*ref);
                continue;
            }
            std::vector<ObjectRef> found = lookup(context, word, allowed);
            if (found.empty())
            {
                if (quiet)
                {
                    context.report("STA-SDC-025", util::Severity::warning, std::format("no {} named {}", kinds_text(allowed), word));
                    continue;
                }
                return fail("STA-SDC-025", std::format("no {} named {}", kinds_text(allowed), word));
            }
            if (found.size() > 1 && class_name(found[0].kind) != class_name(found[1].kind))
                context.report("STA-SDC-024", util::Severity::warning,
                               std::format("{} names a {} and a {}; using the {}", word, class_name(found[0].kind), class_name(found[1].kind),
                                           class_name(found[0].kind)));
            out.push_back(found[0]);
        }
        return out;
    }

    Result<std::optional<AttrValue>> attribute(const SdcContext &context, const ObjectRef &ref, std::string_view name)
    {
        using Value = std::optional<AttrValue>;
        if (name == "full_name")
            return Value(full_name(context, ref));
        if (name == "name")
        {
            const std::string raw = raw_name(context, ref);
            return Value(last_part(raw));
        }
        if (name == "object_class")
            return Value(std::string(class_name(ref.kind)));

        bool known = false;
        switch (ref.kind)
        {
        case ObjectKind::cell:
        {
            const auto &inst = netlist_of(context).instances()[ref.a];
            if (name == "is_hierarchical")
                return Value(false);
            if (name == "is_black_box")
                return Value(inst.black_box());
            if (name == "ref_name")
            {
                if (inst.cell)
                    return Value(inst.cell->name);
                const le::DesignData *design = context.root().get_design(inst.design);
                return design ? Value(design->name) : Value();
            }
            if (name == "lib_cell")
                return inst.cell ? Value(inst.cell->name) : Value();
            if (name == "library")
                return inst.cell ? Value(netlist_of(context).libraries().libraries()[static_cast<std::size_t>(inst.library)]->name()) : Value();
            if (inst.cell)
            {
                auto value = cell_attribute(*inst.cell, name, known);
                if (known)
                    return value;
            }
            else
            {
                if (name == "area")
                    return Value();
                for (std::string_view flag : cell_flag_names)
                    if (flag == name)
                        return Value(false);
            }
            break;
        }
        case ObjectKind::hier_cell:
        {
            const auto &h = netlist_of(context).hier_instances()[ref.a];
            if (name == "is_hierarchical")
                return Value(true);
            if (name == "is_black_box")
                return Value(false);
            if (name == "ref_name")
            {
                const le::DesignData *design = context.root().get_design(h.design);
                return design ? Value(design->name) : Value();
            }
            if (name == "lib_cell" || name == "library" || name == "area")
                return Value();
            for (std::string_view flag : cell_flag_names)
                if (flag == name)
                    return Value(false);
            break;
        }
        case ObjectKind::pin:
        case ObjectKind::port:
        {
            const FlatNetlist &n = netlist_of(context);
            const auto &p = n.pins()[ref.a];
            if (name == "direction" || name == "pin_direction")
                return Value(direction_name(p.direction));
            if (name == "is_port")
                return Value(p.is_port());
            if (name == "is_hierarchical")
                return Value(false);
            if (name == "net_name")
                return p.net == none ? Value() : Value(show(segment_name(context, p.net, segment_at(n, p.net, p.is_port() ? 0 : n.instances()[p.instance].hier_parent)), separator(context)));
            if (ref.kind == ObjectKind::pin)
            {
                const liberty::CompiledPin *lib_pin = leaf_lib_pin(context, ref.a);
                if (name == "is_clock")
                    return Value(lib_pin && lib_pin->is_clock);
                if (name == "lib_pin_name")
                    return lib_pin ? Value(lib_pin->name) : Value();
                if (name == "cell_name")
                    return Value(show(n.instances()[p.instance].name, separator(context)));
            }
            break;
        }
        case ObjectKind::hier_pin:
        {
            const FlatNetlist &n = netlist_of(context);
            const auto &hp = n.hier_pins()[ref.a];
            if (name == "direction" || name == "pin_direction" || name == "lib_pin_name")
                return Value();
            if (name == "is_port" || name == "is_clock")
                return Value(false);
            if (name == "is_hierarchical")
                return Value(true);
            if (name == "cell_name")
                return Value(show(n.hier_instances()[hp.hier_instance].name, separator(context)));
            if (name == "net_name")
                return hp.net == none ? Value()
                                      : Value(show(segment_name(context, hp.net, segment_at(n, hp.net, n.hier_instances()[hp.hier_instance].parent)), separator(context)));
            break;
        }
        case ObjectKind::net:
        case ObjectKind::lib:
            break;
        case ObjectKind::lib_cell:
        {
            const auto &lib = *context.libraries()->libraries()[ref.a];
            if (name == "library")
                return Value(lib.name());
            auto value = cell_attribute(lib.cells()[ref.b], name, known);
            if (known)
                return value;
            break;
        }
        case ObjectKind::clock:
        {
            const le::StaClockData &clock = clock_data(context, ref.a);
            if (name == "period")
                return Value(clock.period / context.mode_data().time_unit);
            if (name == "is_generated")
                return Value(clock.generated);
            if (name == "is_virtual")
                return Value(clock.source_pins.empty() && clock.source_ports.empty() && clock.source_objects.empty());
            break;
        }
        case ObjectKind::lib_pin:
        {
            const auto &lib = *context.libraries()->libraries()[ref.a];
            const auto &cell = lib.cells()[ref.b];
            const auto &pin = cell.pins[ref.c];
            if (name == "direction" || name == "pin_direction")
                return Value(direction_name(pin.direction));
            if (name == "is_clock")
                return Value(pin.is_clock);
            if (name == "library")
                return Value(lib.name());
            if (name == "lib_cell")
                return Value(cell.name);
            break;
        }
        }
        return unknown_attribute(ref.kind, name);
    }

    Result<std::vector<ObjectRef>> apply_filter(const SdcContext &context, std::vector<ObjectRef> refs, const Filter &filter)
    {
        std::vector<ObjectRef> out;
        for (const ObjectRef &ref : refs)
        {
            auto pass = filter.matches([&](std::string_view name) { return attribute(context, ref, name); });
            if (!pass)
                return std::unexpected(pass.error());
            if (*pass)
                out.push_back(ref);
        }
        return out;
    }

    std::optional<le::StaClockId> find_clock(const SdcContext &context, std::string_view name)
    {
        for (le::StaClockId id : context.root().get_sta_mode_clocks(context.mode()))
            if (context.root().get_sta_clock(id)->name == name)
                return id;
        return std::nullopt;
    }

    Targets targets(const SdcContext &context, const std::vector<ObjectRef> &refs)
    {
        Targets out;
        for (const ObjectRef &ref : refs)
        {
            out.objects.push_back(full_name(context, ref));
            switch (ref.kind)
            {
            case ObjectKind::clock:
                out.clocks.push_back(clock_data(context, ref.a).name);
                break;
            case ObjectKind::cell:
                out.cells.push_back(netlist_of(context).occurrence(ref.a));
                break;
            case ObjectKind::hier_cell:
            {
                const auto &h = netlist_of(context).hier_instances()[ref.a];
                out.cells.push_back({h.instance, netlist_of(context).path(h.parent)});
                break;
            }
            case ObjectKind::pin:
                out.pins.push_back(netlist_of(context).pin_occurrence(ref.a));
                break;
            case ObjectKind::hier_pin:
            {
                const auto &n = netlist_of(context);
                const auto &hp = n.hier_pins()[ref.a];
                out.pins.push_back({hp.pin, n.path(n.hier_instances()[hp.hier_instance].parent)});
                break;
            }
            case ObjectKind::port:
                out.ports.push_back(netlist_of(context).pins()[ref.a].port);
                break;
            case ObjectKind::net:
                out.nets.push_back({netlist_of(context).nets()[ref.a].segments[ref.b].second,
                                    netlist_of(context).path(netlist_of(context).nets()[ref.a].segments[ref.b].first)});
                break;
            case ObjectKind::lib_cell:
                out.lib_cells.push_back(full_name(context, ref));
                break;
            case ObjectKind::lib_pin:
                out.lib_pins.push_back(full_name(context, ref));
                break;
            case ObjectKind::lib:
                break;
            }
        }
        return out;
    }

    // ---------------------------------------------------------------------
    // The commands.

    namespace
    {
        struct Query
        {
            std::string command;
            bool hierarchical = false;
            bool regexp = false;
            bool nocase = false;
            bool exact = false;
            bool quiet = false;
            char sep = '/';
        };

        Query query_options(const ParsedArgs &args, const SdcContext &context, std::string command)
        {
            Query q;
            q.command = std::move(command);
            q.hierarchical = args.has("-hierarchical");
            q.regexp = args.has("-regexp");
            q.nocase = args.has("-nocase");
            q.exact = args.has("-exact");
            q.quiet = args.has("-quiet");
            q.sep = separator(context);
            if (args.has("-hsc") && !args.text("-hsc").empty())
                q.sep = args.text("-hsc")[0];
            return q;
        }

        bool has_glob(std::string_view text) { return text.find_first_of("*?[") != std::string_view::npos; }

        std::string lower(std::string_view text)
        {
            std::string out(text);
            std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }

        // A compiled pattern: tests a name relative to the search root.
        class Matcher
        {
        public:
            static Result<Matcher> make(const Query &q, std::string text)
            {
                Matcher m;
                m.q_ = q;
                if (!q.regexp && q.sep != '/')
                    std::ranges::replace(text, q.sep, '/');
                m.text_ = text;
                m.slashes_ = std::ranges::count(text, '/');
                if (!q.exact)
                {
                    auto pattern = util::Pattern::make(text, q.regexp, q.nocase);
                    if (!pattern)
                        return fail("STA-SDC-005", std::format("{}: {}", q.command, pattern.error().text));
                    m.pattern_ = std::move(*pattern);
                }
                return m;
            }

            const std::string &text() const { return text_; }
            /// @brief A plain name, looked up by hash: no glob, no regexp, no -hierarchical.
            bool literal() const { return !q_.regexp && !q_.hierarchical && !q_.nocase && (q_.exact || !has_glob(text_)); }

            bool matches(std::string_view relative) const
            {
                if (!q_.hierarchical)
                    return matches_one(relative);
                // Relative to every hierarchy level: the name and each suffix after a '/'.
                for (std::size_t start = 0;;)
                {
                    if (matches_one(relative.substr(start)))
                        return true;
                    const std::size_t slash = relative.find('/', start);
                    if (slash == std::string_view::npos)
                        return false;
                    start = slash + 1;
                }
            }

        private:
            bool matches_one(std::string_view name) const
            {
                if (q_.exact)
                    return q_.nocase ? lower(name) == lower(text_) : name == text_;
                if (name == text_)
                    return true; // a bus bit `d[3]` is a name, not a character class
                if (!q_.regexp && std::ranges::count(name, '/') != slashes_)
                    return false; // a glob stays within its hierarchy level
                return pattern_->matches(name);
            }

            Query q_;
            std::string text_;
            std::ptrdiff_t slashes_ = 0;
            std::optional<util::Pattern> pattern_;
        };

        // Candidates of one class: (full name with '/', object).
        using Candidates = std::vector<std::pair<std::string, ObjectRef>>;

        Candidates cell_candidates(const SdcContext &context)
        {
            const FlatNetlist &n = netlist_of(context);
            Candidates out;
            for (std::size_t i = 1; i < n.hier_instances().size(); ++i)
                out.emplace_back(n.hier_instances()[i].name, ObjectRef{ObjectKind::hier_cell, static_cast<std::uint32_t>(i)});
            for (std::size_t i = 0; i < n.instances().size(); ++i)
                out.emplace_back(n.instances()[i].name, ObjectRef{ObjectKind::cell, static_cast<std::uint32_t>(i)});
            return out;
        }

        Candidates pin_candidates(const SdcContext &context, bool leaf_only)
        {
            const FlatNetlist &n = netlist_of(context);
            Candidates out;
            if (!leaf_only)
                for (std::size_t i = 0; i < n.hier_pins().size(); ++i)
                    out.emplace_back(n.hier_pins()[i].name, ObjectRef{ObjectKind::hier_pin, static_cast<std::uint32_t>(i)});
            for (std::size_t i = 0; i < n.pins().size(); ++i)
                if (!n.pins()[i].is_port())
                    out.emplace_back(n.pin_name(static_cast<Index>(i)), ObjectRef{ObjectKind::pin, static_cast<std::uint32_t>(i)});
            return out;
        }

        Candidates port_candidates(const SdcContext &context)
        {
            const FlatNetlist &n = netlist_of(context);
            Candidates out;
            for (Index p : n.ports())
                out.emplace_back(n.pins()[p].name, ObjectRef{ObjectKind::port, p});
            return out;
        }

        Candidates net_candidates(const SdcContext &context)
        {
            const FlatNetlist &n = netlist_of(context);
            Candidates out;
            for (std::size_t i = 0; i < n.nets().size(); ++i)
                for (std::size_t s = 0; s < n.nets()[i].segments.size(); ++s)
                    out.emplace_back(segment_name(context, static_cast<Index>(i), s),
                                     ObjectRef{ObjectKind::net, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(s)});
            return out;
        }

        void add_unique(std::vector<ObjectRef> &out, std::set<ObjectRef> &seen, const ObjectRef &ref)
        {
            if (seen.insert(ref).second)
                out.push_back(ref);
        }

        // Matches patterns against netlist candidates under current_instance
        // (ports: always the top's).
        Result<std::vector<ObjectRef>> match_netlist(SdcContext &context, const Query &q, const std::vector<std::string> &patterns,
                                                     ObjectKind kind, bool leaf_only)
        {
            const FlatNetlist &n = netlist_of(context);
            const std::string current = kind == ObjectKind::port ? std::string() : context.mode_data().current_instance;
            const std::string base_prefix = current.empty() ? std::string() : current + "/";
            std::optional<Candidates> candidates;
            std::vector<ObjectRef> out;
            std::set<ObjectRef> seen;
            for (const std::string &text : patterns)
            {
                // A leading separator is a path from the top.
                std::string pattern = text;
                std::string prefix = base_prefix;
                if (!q.regexp && !pattern.empty() && pattern[0] == q.sep)
                {
                    pattern.erase(0, 1);
                    prefix.clear();
                }
                auto matcher = Matcher::make(q, pattern);
                if (!matcher)
                    return std::unexpected(matcher.error());
                const std::size_t before = out.size();
                bool done = false;
                if (matcher->literal() || (!q.regexp && !q.hierarchical && !q.nocase))
                {
                    // Hashed lookup of the literal name (also a bus bit with brackets).
                    const std::string full = prefix + matcher->text();
                    switch (kind)
                    {
                    case ObjectKind::cell:
                        if (Index i = n.find_instance(full); i != none)
                            add_unique(out, seen, {ObjectKind::cell, i});
                        else if (Index h = n.find_hier_instance(full); h != none && h != 0)
                            add_unique(out, seen, {ObjectKind::hier_cell, h});
                        break;
                    case ObjectKind::pin:
                        if (full.find('/') != std::string::npos)
                        {
                            if (Index p = n.find_pin(full); p != none && !n.pins()[p].is_port())
                                add_unique(out, seen, {ObjectKind::pin, p});
                            else if (Index h = n.find_hier_pin(full); h != none && !leaf_only)
                                add_unique(out, seen, {ObjectKind::hier_pin, h});
                        }
                        break;
                    case ObjectKind::port:
                        if (Index p = n.find_port(full); p != none)
                            add_unique(out, seen, {ObjectKind::port, p});
                        break;
                    case ObjectKind::net:
                        if (Index net = n.find_net(full); net != none)
                            for (std::size_t s = 0; s < n.nets()[net].segments.size(); ++s)
                                if (segment_name(context, net, s) == full)
                                    add_unique(out, seen, {ObjectKind::net, net, static_cast<std::uint32_t>(s)});
                        break;
                    default:
                        break;
                    }
                    done = matcher->literal() || out.size() > before || !has_glob(matcher->text());
                }
                if (!done)
                {
                    if (!candidates)
                    {
                        switch (kind)
                        {
                        case ObjectKind::cell:
                            candidates = cell_candidates(context);
                            break;
                        case ObjectKind::pin:
                            candidates = pin_candidates(context, leaf_only);
                            break;
                        case ObjectKind::port:
                            candidates = port_candidates(context);
                            break;
                        default:
                            candidates = net_candidates(context);
                            break;
                        }
                    }
                    for (const auto &[name, ref] : *candidates)
                    {
                        if (!prefix.empty() && !name.starts_with(prefix))
                            continue;
                        if (matcher->matches(std::string_view(name).substr(prefix.size())))
                            add_unique(out, seen, ref);
                    }
                }
                if (out.size() == before && !q.quiet)
                    context.report("STA-SDC-028", util::Severity::warning, std::format("{}: nothing matches {}", q.command, text));
            }
            return out;
        }

        Result<std::vector<ObjectRef>> match_library(SdcContext &context, const Query &q, const std::vector<std::string> &patterns, ObjectKind kind)
        {
            const auto &libs = context.libraries()->libraries();
            std::vector<ObjectRef> out;
            std::set<ObjectRef> seen;
            Query local = q;
            local.hierarchical = false;
            local.sep = '/';
            for (const std::string &text : patterns)
            {
                const std::size_t before = out.size();
                // lib, lib/cell or cell, lib/cell/pin or cell/pin.
                const auto parts = std::ranges::count(text, '/');
                const std::size_t wanted = kind == ObjectKind::lib ? 0 : kind == ObjectKind::lib_cell ? 1 : 2;
                std::string full = text;
                if (static_cast<std::size_t>(parts) + 1 == wanted)
                    full = "*/" + text;
                auto matcher = Matcher::make(local, full);
                if (!matcher)
                    return std::unexpected(matcher.error());
                for (std::size_t i = 0; i < libs.size(); ++i)
                {
                    const auto &lib = *libs[i];
                    if (kind == ObjectKind::lib)
                    {
                        if (matcher->matches(lib.name()))
                            add_unique(out, seen, {ObjectKind::lib, static_cast<std::uint32_t>(i)});
                        continue;
                    }
                    for (std::size_t j = 0; j < lib.cells().size(); ++j)
                    {
                        const auto &cell = lib.cells()[j];
                        const std::string cell_name = lib.name() + "/" + cell.name;
                        if (kind == ObjectKind::lib_cell)
                        {
                            if (matcher->matches(cell_name))
                                add_unique(out, seen, {ObjectKind::lib_cell, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j)});
                            continue;
                        }
                        for (std::size_t k = 0; k < cell.pins.size(); ++k)
                            if (matcher->matches(cell_name + "/" + cell.pins[k].name))
                                add_unique(out, seen,
                                           {ObjectKind::lib_pin, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j), static_cast<std::uint32_t>(k)});
                    }
                }
                if (out.size() == before && !q.quiet)
                    context.report("STA-SDC-028", util::Severity::warning, std::format("{}: nothing matches {}", q.command, text));
            }
            return out;
        }

        // -of_objects: what each given object leads to, of class `kind`.
        Result<std::vector<ObjectRef>> of_objects(SdcContext &context, const Query &q, const std::vector<std::string> &words, ObjectKind kind,
                                                  bool leaf_only)
        {
            KindSet allowed;
            switch (kind)
            {
            case ObjectKind::cell:
                allowed = {ObjectKind::pin, ObjectKind::net};
                break;
            case ObjectKind::pin:
                allowed = {ObjectKind::cell, ObjectKind::net};
                break;
            case ObjectKind::port:
                allowed = {ObjectKind::net};
                break;
            case ObjectKind::net:
                allowed = {ObjectKind::cell, ObjectKind::pin, ObjectKind::port};
                break;
            case ObjectKind::lib:
                allowed = {ObjectKind::lib_cell};
                break;
            case ObjectKind::lib_cell:
                allowed = {ObjectKind::cell, ObjectKind::lib_pin};
                break;
            case ObjectKind::lib_pin:
                allowed = {ObjectKind::pin, ObjectKind::lib_cell};
                break;
            default:
                break;
            }
            auto given = objects(context, words, allowed, q.quiet);
            if (!given)
                return std::unexpected(given.error());
            std::vector<ObjectRef> out;
            std::set<ObjectRef> seen;
            const FlatNetlist *n = context.netlist();
            auto net_pins = [&](Index net) {
                for (Index p : n->nets()[net].pins)
                {
                    const bool port = n->pins()[p].is_port();
                    if (kind == ObjectKind::pin && !port)
                        add_unique(out, seen, {ObjectKind::pin, p});
                    else if (kind == ObjectKind::port && port)
                        add_unique(out, seen, {ObjectKind::port, p});
                    else if (kind == ObjectKind::cell && !port)
                        add_unique(out, seen, {ObjectKind::cell, n->pins()[p].instance});
                }
                if (kind == ObjectKind::pin && !leaf_only)
                    for (std::size_t h = 0; h < n->hier_pins().size(); ++h)
                        if (n->hier_pins()[h].net == net)
                            add_unique(out, seen, {ObjectKind::hier_pin, static_cast<std::uint32_t>(h)});
            };
            for (const ObjectRef &ref : *given)
            {
                switch (ref.kind)
                {
                case ObjectKind::cell:
                {
                    const auto &inst = n->instances()[ref.a];
                    if (kind == ObjectKind::lib_cell)
                    {
                        if (inst.cell)
                            add_unique(out, seen,
                                       {ObjectKind::lib_cell, static_cast<std::uint32_t>(inst.library),
                                        static_cast<std::uint32_t>(inst.cell - n->libraries().libraries()[static_cast<std::size_t>(inst.library)]->cells().data())});
                        break;
                    }
                    for (Index p = inst.first_pin; p < inst.first_pin + inst.pin_count; ++p)
                        if (kind == ObjectKind::pin)
                            add_unique(out, seen, {ObjectKind::pin, p});
                        else if (kind == ObjectKind::net && n->pins()[p].net != none)
                            add_unique(out, seen, {ObjectKind::net, n->pins()[p].net, segment_at(*n, n->pins()[p].net, inst.hier_parent)});
                    break;
                }
                case ObjectKind::hier_cell:
                    for (std::size_t h = 0; h < n->hier_pins().size(); ++h)
                    {
                        const auto &hp = n->hier_pins()[h];
                        if (hp.hier_instance != ref.a)
                            continue;
                        if (kind == ObjectKind::pin && !leaf_only)
                            add_unique(out, seen, {ObjectKind::hier_pin, static_cast<std::uint32_t>(h)});
                        else if (kind == ObjectKind::net && hp.net != none)
                            add_unique(out, seen, {ObjectKind::net, hp.net, segment_at(*n, hp.net, n->hier_instances()[ref.a].parent)});
                    }
                    break;
                case ObjectKind::pin:
                case ObjectKind::port:
                {
                    const auto &p = n->pins()[ref.a];
                    if (kind == ObjectKind::cell && !p.is_port())
                        add_unique(out, seen, {ObjectKind::cell, p.instance});
                    else if (kind == ObjectKind::net && p.net != none)
                        add_unique(out, seen, {ObjectKind::net, p.net, segment_at(*n, p.net, p.is_port() ? 0 : n->instances()[p.instance].hier_parent)});
                    else if (kind == ObjectKind::lib_pin && !p.is_port() && p.lib_pin >= 0 && n->instances()[p.instance].cell)
                    {
                        const auto &inst = n->instances()[p.instance];
                        const auto &lib = *n->libraries().libraries()[static_cast<std::size_t>(inst.library)];
                        add_unique(out, seen,
                                   {ObjectKind::lib_pin, static_cast<std::uint32_t>(inst.library), static_cast<std::uint32_t>(inst.cell - lib.cells().data()),
                                    static_cast<std::uint32_t>(p.lib_pin)});
                    }
                    break;
                }
                case ObjectKind::hier_pin:
                {
                    const auto &hp = n->hier_pins()[ref.a];
                    if (kind == ObjectKind::cell)
                        add_unique(out, seen, {ObjectKind::hier_cell, hp.hier_instance});
                    else if (kind == ObjectKind::net && hp.net != none)
                        add_unique(out, seen, {ObjectKind::net, hp.net, segment_at(*n, hp.net, n->hier_instances()[hp.hier_instance].parent)});
                    break;
                }
                case ObjectKind::net:
                    net_pins(ref.a);
                    break;
                case ObjectKind::lib_cell:
                    if (kind == ObjectKind::lib)
                        add_unique(out, seen, {ObjectKind::lib, ref.a});
                    else
                        for (std::size_t k = 0; k < context.libraries()->libraries()[ref.a]->cells()[ref.b].pins.size(); ++k)
                            add_unique(out, seen, {ObjectKind::lib_pin, ref.a, ref.b, static_cast<std::uint32_t>(k)});
                    break;
                case ObjectKind::lib_pin:
                    add_unique(out, seen, {ObjectKind::lib_cell, ref.a, ref.b});
                    break;
                case ObjectKind::lib:
                    break;
                }
            }
            return out;
        }

        std::vector<FlagSpec> query_flags(bool hierarchy)
        {
            std::vector<FlagSpec> flags{{.name = "-regexp"},
                                        {.name = "-nocase"},
                                        {.name = "-exact", .extension = true},
                                        {.name = "-quiet", .extension = true},
                                        {.name = "-filter", .type = ArgType::string, .extension = true},
                                        {.name = "-of_objects", .type = ArgType::objects}};
            if (hierarchy)
            {
                flags.push_back({.name = "-hierarchical"});
                flags.push_back({.name = "-hsc", .type = ArgType::string});
            }
            return flags;
        }

        ArgSpec query_spec(bool hierarchy, std::vector<FlagSpec> extra = {})
        {
            ArgSpec spec;
            spec.flags = query_flags(hierarchy);
            spec.flags.insert(spec.flags.end(), extra.begin(), extra.end());
            spec.positionals = {{.name = "patterns", .type = ArgType::list, .rest = true}};
            spec.exclusive = {{"-of_objects", "patterns"}, {"-regexp", "-exact"}};
            return spec;
        }

        Result<std::string> finish(SdcContext &context, const ParsedArgs &args, std::vector<ObjectRef> refs)
        {
            if (args.has("-filter"))
            {
                auto filter = Filter::parse(args.text("-filter"));
                if (!filter)
                    return std::unexpected(filter.error());
                auto kept = apply_filter(context, std::move(refs), *filter);
                if (!kept)
                    return std::unexpected(kept.error());
                refs = std::move(*kept);
            }
            return token_list(context, refs);
        }

        Handler query_handler(std::string command, ObjectKind kind)
        {
            return [command, kind](const ParsedArgs &args, SdcContext &context) -> Result<std::string> {
                const bool library = kind == ObjectKind::lib || kind == ObjectKind::lib_cell || kind == ObjectKind::lib_pin;
                if (library)
                {
                    if (auto libs = need_libraries(context, command); !libs)
                        return std::unexpected(libs.error());
                }
                else if (auto n = need_netlist(context, command); !n)
                    return std::unexpected(n.error());
                const Query q = query_options(args, context, command);
                const bool leaf_only = args.has("-leaf");
                Result<std::vector<ObjectRef>> refs;
                if (args.has("-of_objects"))
                    refs = of_objects(context, q, args.list("-of_objects"), kind, leaf_only);
                else
                {
                    std::vector<std::string> patterns = args.list("patterns");
                    if (patterns.empty())
                        patterns = {"*"};
                    refs = library ? match_library(context, q, patterns, kind) : match_netlist(context, q, patterns, kind, leaf_only);
                }
                if (!refs)
                    return std::unexpected(refs.error());
                return finish(context, args, std::move(*refs));
            };
        }

        Result<std::string> all_ports(const ParsedArgs &args, SdcContext &context, bool inputs, std::string_view command)
        {
            auto n = need_netlist(context, command);
            if (!n)
                return std::unexpected(n.error());
            // -no_clocks: leave out ports a clock is defined on.
            std::set<le::PortId> clock_ports;
            if (args.has("-no_clocks"))
                for (le::StaClockId id : context.root().get_sta_mode_clocks(context.mode()))
                    for (le::PortId port : context.root().get_sta_clock(id)->source_ports)
                        clock_ports.insert(port);
            std::vector<ObjectRef> refs;
            for (Index p : (*n)->ports())
            {
                const auto direction = (*n)->pins()[p].direction;
                const bool wanted = direction == netlist::PinDirection::inout ||
                                    direction == (inputs ? netlist::PinDirection::input : netlist::PinDirection::output);
                if (wanted && !clock_ports.contains((*n)->pins()[p].port))
                    refs.push_back({ObjectKind::port, p});
            }
            return finish(context, args, std::move(refs));
        }

        // get_clocks -of_objects: the clocks that reach the pins and ports, any
        // pin of the nets, or a clock pin of the cells.
        Result<std::string> clocks_of_objects(const ParsedArgs &args, SdcContext &context)
        {
            auto netlist = need_netlist(context, "get_clocks -of_objects");
            if (!netlist)
                return std::unexpected(netlist.error());
            auto given = objects(context, args.list("-of_objects"), {ObjectKind::pin, ObjectKind::port, ObjectKind::net, ObjectKind::cell},
                                 args.has("-quiet"));
            if (!given)
                return std::unexpected(given.error());
            const FlatNetlist &n = **netlist;
            const auto network = clock_network(context);
            const graph::TimingGraph &graph = network->graph();
            std::set<le::StaClockId> found;
            auto add = [&](Index pin, bool sinks_only) {
                for (const graph::VertexId v : {graph.vertex(pin, false), graph.vertex(pin, true)})
                    for (const search::ClockNetwork::At &at : network->at(v))
                        if (!sinks_only || network->points(at.clock)[static_cast<std::size_t>(at.point)].sink)
                            found.insert(network->clocks()[static_cast<std::size_t>(at.clock)].id);
            };
            auto add_net = [&](Index net) {
                if (net != none)
                    for (Index p : n.nets()[net].pins)
                        add(p, false);
            };
            for (const ObjectRef &ref : *given)
                switch (ref.kind)
                {
                case ObjectKind::pin:
                case ObjectKind::port:
                    add(ref.a, false);
                    break;
                case ObjectKind::net:
                    add_net(ref.a);
                    break;
                case ObjectKind::hier_pin:
                    add_net(n.hier_pins()[ref.a].net);
                    break;
                case ObjectKind::cell:
                    for (Index p = n.instances()[ref.a].first_pin; p < n.instances()[ref.a].first_pin + n.instances()[ref.a].pin_count; ++p)
                        add(p, true);
                    break;
                default: // a hierarchical cell has no clock pin of its own
                    break;
                }
            std::vector<ObjectRef> refs;
            const auto clocks = context.root().get_sta_mode_clocks(context.mode());
            for (std::size_t i = 0; i < clocks.size(); ++i)
                if (found.contains(clocks[i]))
                    refs.push_back({ObjectKind::clock, static_cast<std::uint32_t>(i)});
            return finish(context, args, std::move(refs));
        }

        // all_registers -clock, -rise_clock, -fall_clock: the instances one of
        // the clocks triggers, on either or the given edge of the clock (so
        // through an inverter, a rising-edge flop is a -fall_clock one).
        Result<std::vector<bool>> clocked_instances(const ParsedArgs &args, SdcContext &context, const FlatNetlist &n)
        {
            using T = le::LibertyTimingType;
            const std::string_view flag = args.has("-clock") ? "-clock" : args.has("-rise_clock") ? "-rise_clock" : "-fall_clock";
            auto given = objects(context, args.list(flag), {ObjectKind::clock});
            if (!given)
                return std::unexpected(given.error());
            const auto network = clock_network(context);
            const graph::TimingGraph &graph = network->graph();
            std::vector<bool> out(n.instances().size(), false);
            for (const ObjectRef &ref : *given)
            {
                const int clock = network->clock(clock_data(context, ref.a).name);
                if (clock < 0)
                    continue;
                for (const search::ClockPoint &p : network->points(clock))
                {
                    if (!p.sink)
                        continue;
                    const auto &pin = n.pins()[graph.vertices()[p.vertex].pin];
                    if (flag == "-clock")
                        out[pin.instance] = true;
                    else
                        for (const liberty::CompiledArc &arc : n.instances()[pin.instance].cell->arcs)
                            if (arc.from_pin == pin.lib_pin && (arc.timing_type == T::RISING_EDGE || arc.timing_type == T::FALLING_EDGE) &&
                                p.reaches(flag == "-rise_clock" ? delaycalc::rise : delaycalc::fall,
                                          arc.timing_type == T::RISING_EDGE ? delaycalc::rise : delaycalc::fall))
                                out[pin.instance] = true;
                }
            }
            return out;
        }

        Result<std::string> get_clocks(const ParsedArgs &args, SdcContext &context)
        {
            if (args.has("-of_objects"))
                return clocks_of_objects(args, context);
            const auto clocks = context.root().get_sta_mode_clocks(context.mode());
            std::vector<ObjectRef> refs;
            std::set<ObjectRef> seen;
            Query q = query_options(args, context, "get_clocks");
            q.hierarchical = false;
            q.sep = '/';
            std::vector<std::string> patterns = args.list("patterns");
            if (patterns.empty())
                patterns = {"*"};
            for (const std::string &text : patterns)
            {
                auto matcher = Matcher::make(q, text);
                if (!matcher)
                    return std::unexpected(matcher.error());
                const std::size_t before = refs.size();
                for (std::size_t i = 0; i < clocks.size(); ++i)
                    if (matcher->matches(context.root().get_sta_clock(clocks[i])->name))
                        add_unique(refs, seen, {ObjectKind::clock, static_cast<std::uint32_t>(i)});
                if (refs.size() == before && !q.quiet)
                    context.report("STA-SDC-028", util::Severity::warning, std::format("get_clocks: nothing matches {}", text));
            }
            return finish(context, args, std::move(refs));
        }

        Result<std::string> all_clocks(const ParsedArgs &args, SdcContext &context)
        {
            std::vector<ObjectRef> refs;
            const auto clocks = context.root().get_sta_mode_clocks(context.mode());
            for (std::size_t i = 0; i < clocks.size(); ++i)
                refs.push_back({ObjectKind::clock, static_cast<std::uint32_t>(i)});
            return finish(context, args, std::move(refs));
        }

        Result<std::string> all_registers(const ParsedArgs &args, SdcContext &context)
        {
            auto netlist = need_netlist(context, "all_registers");
            if (!netlist)
                return std::unexpected(netlist.error());
            const FlatNetlist &n = **netlist;
            const bool data = args.has("-data_pins"), clock = args.has("-clock_pins"), async = args.has("-async_pins"),
                       output = args.has("-output_pins");
            const bool pins = data || clock || async || output;
            std::vector<ObjectRef> refs;
            const bool by_clock = args.has("-clock") || args.has("-rise_clock") || args.has("-fall_clock");
            std::vector<bool> clocked;
            if (by_clock)
            {
                auto found = clocked_instances(args, context, n);
                if (!found)
                    return std::unexpected(found.error());
                clocked = std::move(*found);
            }
            std::map<const liberty::CompiledCell *, PinRoles> roles;
            for (std::size_t i = 0; i < n.instances().size(); ++i)
            {
                const liberty::CompiledCell *cell = n.instances()[i].cell;
                if (!cell || !is_register(*cell) || (by_clock && !clocked[i]))
                    continue;
                if (args.has("-level_sensitive") && !is_latch(*cell))
                    continue;
                if (args.has("-edge_triggered") && is_latch(*cell))
                    continue;
                if (args.has("-master_slave") && cell->register_class != le::LibertyRegisterClass::MASTER_SLAVE)
                    continue;
                if (!pins)
                {
                    refs.push_back({ObjectKind::cell, static_cast<std::uint32_t>(i)});
                    continue;
                }
                auto it = roles.find(cell);
                if (it == roles.end())
                    it = roles.emplace(cell, pin_roles(*cell)).first;
                const auto &inst = n.instances()[i];
                for (Index p = inst.first_pin; p < inst.first_pin + inst.pin_count; ++p)
                {
                    const int lib_pin = n.pins()[p].lib_pin;
                    if (lib_pin < 0)
                        continue;
                    const auto k = static_cast<std::size_t>(lib_pin);
                    if ((data && it->second.data[k]) || (clock && it->second.clock[k]) || (async && it->second.async[k]) ||
                        (output && it->second.output[k]))
                        refs.push_back({ObjectKind::pin, p});
                }
            }
            return finish(context, args, std::move(refs));
        }

        Result<std::string> get_object_name(const ParsedArgs &args, SdcContext &context)
        {
            KindSet all{ObjectKind::clock, ObjectKind::cell, ObjectKind::pin, ObjectKind::port, ObjectKind::net, ObjectKind::lib, ObjectKind::lib_cell, ObjectKind::lib_pin};
            auto refs = objects(context, args.list("objects"), all);
            if (!refs)
                return std::unexpected(refs.error());
            std::vector<std::string> names;
            for (const ObjectRef &ref : *refs)
                names.push_back(full_name(context, ref));
            return util::join_tcl_list(names);
        }

        Result<std::string> get_attribute(const ParsedArgs &args, SdcContext &context)
        {
            KindSet all{ObjectKind::clock, ObjectKind::cell, ObjectKind::pin, ObjectKind::port, ObjectKind::net, ObjectKind::lib, ObjectKind::lib_cell, ObjectKind::lib_pin};
            auto refs = objects(context, args.list("objects"), all);
            if (!refs)
                return std::unexpected(refs.error());
            std::vector<std::string> values;
            const std::string name = args.text("attribute");
            for (const ObjectRef &ref : *refs)
            {
                auto value = attribute(context, ref, name);
                if (!value)
                {
                    if (args.has("-quiet"))
                    {
                        values.emplace_back();
                        continue;
                    }
                    return std::unexpected(value.error());
                }
                values.push_back(*value ? format_attr(**value) : std::string());
            }
            if (values.size() == 1)
                return values.front();
            return util::join_tcl_list(values);
        }

        Result<std::string> filter_collection(const ParsedArgs &args, SdcContext &context)
        {
            KindSet all{ObjectKind::clock, ObjectKind::cell, ObjectKind::pin, ObjectKind::port, ObjectKind::net, ObjectKind::lib, ObjectKind::lib_cell, ObjectKind::lib_pin};
            auto refs = objects(context, args.list("objects"), all);
            if (!refs)
                return std::unexpected(refs.error());
            auto filter = Filter::parse(args.text("expression"));
            if (!filter)
                return std::unexpected(filter.error());
            auto kept = apply_filter(context, std::move(*refs), *filter);
            if (!kept)
                return std::unexpected(kept.error());
            return token_list(context, *kept);
        }
    }

    void register_objects(CommandTable &table)
    {
        table.add({.name = "get_cells", .spec = query_spec(true), .handler = query_handler("get_cells", ObjectKind::cell)});
        table.add({.name = "get_pins",
                   .spec = query_spec(true, {{.name = "-leaf", .extension = true}}),
                   .handler = query_handler("get_pins", ObjectKind::pin)});
        table.add({.name = "get_nets", .spec = query_spec(true), .handler = query_handler("get_nets", ObjectKind::net)});
        table.add({.name = "get_ports", .spec = query_spec(false), .handler = query_handler("get_ports", ObjectKind::port)});
        table.add({.name = "get_libs", .spec = query_spec(false), .handler = query_handler("get_libs", ObjectKind::lib)});
        table.add({.name = "get_lib_cells", .spec = query_spec(false), .handler = query_handler("get_lib_cells", ObjectKind::lib_cell)});
        table.add({.name = "get_lib_pins", .spec = query_spec(false), .handler = query_handler("get_lib_pins", ObjectKind::lib_pin)});

        table.add({.name = "get_clocks", .spec = query_spec(false), .handler = get_clocks});
        table.add({.name = "all_clocks", .spec = {.flags = {{.name = "-filter", .type = ArgType::string, .extension = true}}}, .handler = all_clocks});
        const ArgSpec port_spec{.flags = {{.name = "-filter", .type = ArgType::string, .extension = true}}};
        table.add({.name = "all_inputs",
                   .spec = {.flags = {{.name = "-no_clocks"}, {.name = "-filter", .type = ArgType::string, .extension = true}}},
                   .handler = [](const ParsedArgs &args, SdcContext &context) { return all_ports(args, context, true, "all_inputs"); }});
        table.add({.name = "all_outputs",
                   .spec = port_spec,
                   .handler = [](const ParsedArgs &args, SdcContext &context) { return all_ports(args, context, false, "all_outputs"); }});
        table.add({.name = "all_registers",
                   .spec = {.flags = {{.name = "-cells"},
                                      {.name = "-data_pins"},
                                      {.name = "-clock_pins"},
                                      {.name = "-async_pins"},
                                      {.name = "-output_pins"},
                                      {.name = "-level_sensitive"},
                                      {.name = "-edge_triggered"},
                                      {.name = "-master_slave", .extension = true},
                                      {.name = "-clock", .type = ArgType::objects},
                                      {.name = "-rise_clock", .type = ArgType::objects},
                                      {.name = "-fall_clock", .type = ArgType::objects},
                                      {.name = "-filter", .type = ArgType::string, .extension = true}},
                            .exclusive = {{"-clock", "-rise_clock", "-fall_clock"}, {"-level_sensitive", "-edge_triggered"}, {"-cells", "-data_pins"}, {"-cells", "-clock_pins"},
                                          {"-cells", "-async_pins"}, {"-cells", "-output_pins"}}},
                   .handler = all_registers});

        table.add({.name = "get_object_name",
                   .spec = {.positionals = {{.name = "objects", .type = ArgType::objects, .required = true}}},
                   .handler = get_object_name});
        table.add({.name = "query_objects",
                   .spec = {.flags = {{.name = "-verbose"}}, .positionals = {{.name = "objects", .type = ArgType::objects, .required = true}}},
                   .handler = get_object_name});
        table.add({.name = "get_attribute",
                   .spec = {.flags = {{.name = "-quiet"}, {.name = "-class", .type = ArgType::string}},
                            .positionals = {{.name = "objects", .type = ArgType::objects, .required = true},
                                            {.name = "attribute", .required = true}}},
                   .handler = get_attribute});
        table.add({.name = "filter_collection",
                   .spec = {.flags = {{.name = "-regexp"}, {.name = "-nocase"}},
                            .positionals = {{.name = "objects", .type = ArgType::objects, .required = true},
                                            {.name = "expression", .required = true}}},
                   .handler = filter_collection});
    }
}
