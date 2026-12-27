#include "model/overrides.hpp"

#include "graph/timing_graph.hpp"
#include "netlist/port_nets.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <expected>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace sta::model
{
    namespace
    {
        using Pin = le::OccurrenceOf<le::PinId>;
        using Segment = le::OccurrenceOf<le::NetId>;
        using Refusal = std::optional<std::string>;

        Refusal refuse(const std::string &text) { return std::format("[STA-SCN-013] {}", text); }

        std::string pin_name(const le::Root &root, const Pin &pin)
        {
            std::string out;
            for (const le::InstanceId id : pin.occurrence.path)
                if (const le::InstanceData *block = root.get_instance(id))
                    out += block->name + "/";
            const le::PinData &data = *root.get_pin(pin.id);
            return out + root.get_instance(data.instance)->name + "/" + data.name;
        }

        // The cells that the loaded libraries have for an Instance's design.
        std::vector<le::LibertyCellId> cells(const le::Root &root, const le::InstanceData &instance)
        {
            std::vector<le::LibertyCellId> out;
            if (const le::DesignData *design = root.get_design(instance.reference_design))
                for (const le::LibertyLibraryId library : root.get_liberty_library_ids())
                    if (const le::LibertyCellId cell = root.get_liberty_cell_by_name(library, design->name); cell.valid())
                        out.push_back(cell);
            return out;
        }

        // An end of an override: a leaf cell's pin, or a top port.
        struct End
        {
            Pin pin;
            le::PortId port;
            std::vector<le::LibertyCellId> cells; // of a pin; never empty
            std::string name;
            Segment net;
            bool drives = false, loads = false;
        };

        std::expected<End, std::string> end(const le::Root &root, std::string_view what, const Pin &pin, le::PortId port)
        {
            const auto refused = [](const std::string &text) { return std::unexpected(*refuse(text)); };
            const le::PinData *data = pin.id.valid() ? root.get_pin(pin.id) : nullptr;
            const le::PortData *top = port.valid() ? root.get_port(port) : nullptr;
            if (!data == !top)
                return refused(std::format("the override needs one {}: a pin or a port", what));
            End out{.pin = pin, .port = port};
            if (top)
            {
                out.name = top->name;
                out.net = {netlist::port_net(root, port), {}};
                out.drives = top->direction == le::SignalDirection::INPUT || top->direction == le::SignalDirection::INOUT;
                out.loads = top->direction == le::SignalDirection::OUTPUT || top->direction == le::SignalDirection::INOUT;
                return out;
            }
            out.name = pin_name(root, pin);
            out.net = {data->net, pin.occurrence};
            out.cells = cells(root, *root.get_instance(data->instance));
            if (out.cells.empty())
                return refused(std::format("{} isn't a pin of a library cell, or its library isn't loaded", out.name));
            for (const le::LibertyCellId cell : out.cells)
                if (const le::LibertyPinData *p = root.get_liberty_pin(root.get_liberty_pin_by_name(cell, data->name)))
                {
                    out.drives |= p->direction == le::LibertyPinDirection::OUTPUT || p->direction == le::LibertyPinDirection::INOUT;
                    out.loads |= p->direction == le::LibertyPinDirection::INPUT || p->direction == le::LibertyPinDirection::INOUT;
                }
            return out;
        }

        // Whether two nets, each in its place in the hierarchy, are one electrically.
        class Connection
        {
        public:
            explicit Connection(const le::Root &root) : root_(root) {}

            bool operator()(const Segment &a, const Segment &b) const
            {
                if (!a.id.valid() || !b.id.valid())
                    return false;
                // Nearly always they meet at the highest net each is part of.
                if (highest(a) == highest(b))
                    return true;
                // Else along Verilog's assigns, or through a block and out again.
                std::set<Segment> seen{a};
                std::vector<Segment> work{a};
                while (!work.empty())
                {
                    const Segment at = std::move(work.back());
                    work.pop_back();
                    if (at == b)
                        return true;
                    const auto visit = [&](Segment next)
                    {
                        if (next.id.valid() && seen.insert(next).second)
                            work.push_back(std::move(next));
                    };
                    visit({root_.get_net(at.id)->joined_to, at.occurrence});
                    for (const le::NetId joined : root_.get_net_joined_nets(at.id))
                        visit({joined, at.occurrence});
                    for (const le::PortId port : netlist::net_ports(root_, at.id))
                        visit(above(at, port));
                    for (const le::PinId pin : root_.get_net_pins(at.id))
                        visit(below(at, pin));
                }
                return false;
            }

        private:
            const le::Root &root_;

            Segment highest(Segment at) const
            {
                for (bool up = true; up;)
                {
                    up = false;
                    for (const le::PortId port : netlist::net_ports(root_, at.id))
                        if (Segment next = above(at, port); next.id.valid())
                        {
                            at = std::move(next);
                            up = true;
                            break;
                        }
                }
                return at;
            }
            // The net outside the block, on the pin a port of it is.
            Segment above(const Segment &at, le::PortId port) const
            {
                if (at.occurrence.empty())
                    return {};
                const le::PinData *pin = root_.get_pin(root_.get_pin_by_name(at.occurrence.path.back(), root_.get_port(port)->name));
                if (!pin)
                    return {};
                Segment out{pin->net, at.occurrence};
                out.occurrence.path.pop_back();
                return out;
            }
            // The net inside a block, on the port that a pin of the block is.
            Segment below(const Segment &at, le::PinId id) const
            {
                const le::PinData &pin = *root_.get_pin(id);
                const le::InstanceData &instance = *root_.get_instance(pin.instance);
                if (!root_.get_design(instance.reference_design))
                    return {};
                const le::SchematicId inside = root_.get_design_schematic(instance.reference_design);
                const le::PortId port = inside.valid() ? root_.get_port_by_name(inside, pin.name) : le::PortId{};
                if (!root_.get_port(port) || !cells(root_, instance).empty())
                    return {};
                Segment out{netlist::port_net(root_, port), at.occurrence};
                out.occurrence.path.push_back(pin.instance);
                return out;
            }
        };

        // Whether a library cell of both pins has an arc between them that `wanted` takes.
        template <typename Wanted>
        bool has_arc(const le::Root &root, const End &from, const End &to, Wanted wanted)
        {
            const le::PinData *a = root.get_pin(from.pin.id), *b = root.get_pin(to.pin.id);
            if (!a || !b || a->instance != b->instance || from.pin.occurrence != to.pin.occurrence)
                return false;
            for (const le::LibertyCellId cell : from.cells)
            {
                const le::LibertyPinId related = root.get_liberty_pin_by_name(cell, a->name), pin = root.get_liberty_pin_by_name(cell, b->name);
                if (!related.valid() || !pin.valid())
                    continue;
                for (const le::LibertyArcId id : root.get_liberty_cell_arcs(cell))
                    if (const le::LibertyArcData &arc = *root.get_liberty_arc(id); arc.from_pin == related && arc.to_pin == pin && wanted(arc.timing_type))
                        return true;
            }
            return false;
        }

        // A type's name begins with its check's.
        bool is_check_of(le::LibertyTimingType type, le::StaLibraryCheck check)
        {
            std::string name = le::to_string(type);
            if (name.starts_with("NON_SEQ_"))
                name.erase(0, 8);
            using C = le::StaLibraryCheck;
            const std::string_view start = check == C::NOCHANGE_SETUP || check == C::NOCHANGE_HOLD ? "NOCHANGE" : std::string_view();
            return name.starts_with(start.empty() ? le::to_string(check) + "_" : std::string(start) + "_");
        }

        Refusal check_value(double value) { return std::isfinite(value) ? std::nullopt : refuse("an override's value must be a number"); }
        Refusal check_transition_value(double value)
        {
            return value < 0 ? refuse("an overridden transition can't be negative") : check_value(value);
        }

        Refusal check_delay(const le::Root &root, const le::StaDelayOverrideData &d)
        {
            if (auto refusal = check_value(d.value))
                return refusal;
            const auto from = end(root, "start", d.from, d.from_port), to = end(root, "end", d.to, d.to_port);
            if (!from || !to)
                return from ? to.error() : from.error();
            if (d.kind == le::StaArcKind::CELL)
                return has_arc(root, *from, *to, [](le::LibertyTimingType type) { return graph::is_delay(type); })
                           ? std::nullopt
                           : refuse(std::format("no cell arc goes from {} to {}", from->name, to->name));
            return from->drives && to->loads && Connection(root)(from->net, to->net)
                       ? std::nullopt
                       : refuse(std::format("no net goes from {} to {}: name its driver, then a load", from->name, to->name));
        }

        Refusal check_transition(const le::Root &root, const le::StaTransitionOverrideData &d)
        {
            if (auto refusal = check_transition_value(d.value))
                return refusal;
            const auto at = end(root, "place", d.pin, d.port);
            return at ? std::nullopt : Refusal(at.error());
        }

        Refusal check_check(const le::Root &root, const le::StaCheckOverrideData &d)
        {
            if (auto refusal = check_value(d.value))
                return refusal;
            const auto from = end(root, "start", d.from, {}), to = end(root, "end", d.to, {});
            if (!from || !to)
                return from ? to.error() : from.error();
            if (has_arc(root, *from, *to, [&](le::LibertyTimingType type) { return is_check_of(type, d.check); }))
                return std::nullopt;
            std::string name = le::to_string(d.check);
            std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return refuse(std::format("the library has no {} check of {} against {}", name, to->name, from->name));
        }

        template <typename T>
        void set(T &field, const std::optional<T> &change)
        {
            if (change)
                field = *change;
        }
    }

    void register_override_checks(le::ext::Registry &registry)
    {
        // What an override is of is looked for only when that is given: its value can
        // change while the libraries aren't loaded.
        registry.add_create_check<le::StaDelayOverrideData>(&check_delay);
        registry.add_update_check<le::StaDelayOverrideData, le::StaDelayOverrideChanges>(
            [](const le::Root &root, const le::StaDelayOverrideData &d, const le::StaDelayOverrideChanges &x)
            {
                le::StaDelayOverrideData n = d;
                set(n.kind, x.kind);
                set(n.from, x.from);
                set(n.from_port, x.from_port);
                set(n.to, x.to);
                set(n.to_port, x.to_port);
                set(n.value, x.value);
                return x.kind || x.from || x.from_port || x.to || x.to_port ? check_delay(root, n) : check_value(n.value);
            });
        registry.add_create_check<le::StaTransitionOverrideData>(&check_transition);
        registry.add_update_check<le::StaTransitionOverrideData, le::StaTransitionOverrideChanges>(
            [](const le::Root &root, const le::StaTransitionOverrideData &d, const le::StaTransitionOverrideChanges &x)
            {
                le::StaTransitionOverrideData n = d;
                set(n.pin, x.pin);
                set(n.port, x.port);
                set(n.value, x.value);
                return x.pin || x.port ? check_transition(root, n) : check_transition_value(n.value);
            });
        registry.add_create_check<le::StaCheckOverrideData>(&check_check);
        registry.add_update_check<le::StaCheckOverrideData, le::StaCheckOverrideChanges>(
            [](const le::Root &root, const le::StaCheckOverrideData &d, const le::StaCheckOverrideChanges &x)
            {
                le::StaCheckOverrideData n = d;
                set(n.check, x.check);
                set(n.from, x.from);
                set(n.to, x.to);
                set(n.value, x.value);
                return x.check || x.from || x.to ? check_check(root, n) : check_value(n.value);
            });
    }
}
