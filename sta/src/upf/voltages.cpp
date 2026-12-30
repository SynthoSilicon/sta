#include "upf/voltages.hpp"

#include <upf/intent.hpp>

#include <algorithm>
#include <format>
#include <set>
#include <utility>

namespace sta::power
{
    using Status = SupplyState::Status;

    class StateReader
    {
    public:
        StateReader(const le::Root &root, const Supplies &supplies, le::UpfPowerIntentId intent, PowerState &out) : root_(root), supplies_(supplies), intent_(intent), out_(out) {}

        Result<void> run(const std::string &name)
        {
            // A full name, or else the one state with that name in its table or object.
            std::vector<le::UpfPstStateId> rows;
            std::vector<le::UpfPowerStateId> states;
            for (const bool full : {true, false})
            {
                for (const le::UpfPstId pst : root_.get_upf_power_intent_psts(intent_))
                    for (const le::UpfPstStateId row : root_.get_upf_pst_states(pst))
                        if (const auto &d = *root_.get_upf_pst_state(row); (full ? d.name : d.state) == name)
                            rows.push_back(row);
                for (const le::UpfPowerStateId id : root_.get_upf_power_intent_power_states(intent_))
                    if (const auto &d = *root_.get_upf_power_state(id); (full ? d.name : d.state) == name)
                        states.push_back(id);
                if (!rows.empty() || !states.empty())
                    break;
            }
            if (rows.empty() && states.empty())
                return fail("STA-UPF-010", std::format("the power intent has no power state {}", name));
            if (rows.size() + states.size() > 1)
            {
                const std::string first = rows.empty() ? root_.get_upf_power_state(states.front())->name : root_.get_upf_pst_state(rows.front())->name;
                return fail("STA-UPF-010", std::format("{} power states are called {}: give the full name, such as {}", rows.size() + states.size(), name, first));
            }
            out_.name_ = rows.empty() ? root_.get_upf_power_state(states.front())->name : root_.get_upf_pst_state(rows.front())->name;
            out_.source_ = rows.empty() ? root_.get_upf_power_state(states.front())->source : root_.get_upf_pst_state(rows.front())->source;
            out_.of_supply_set_ = rows.empty() && root_.get_upf_supply_set(root_.get_upf_power_state(states.front())->supply_set);
            const Result<void> done = rows.empty() ? read(states.front()) : read(rows.front());
            if (!done)
                return done;
            switches();
            out_.any_off_ = std::ranges::any_of(out_.states_, [](const SupplyState &s) { return s.status == Status::off; });
            return {};
        }

    private:
        const le::Root &root_;
        const Supplies &supplies_;
        const le::UpfPowerIntentId intent_;
        PowerState &out_;
        std::set<le::UpfPowerStateId> entered_;

        Result<void> say(const std::string &supply, const SupplyState &state, const std::string &source)
        {
            const Index at = supplies_.find(supply);
            if (at == none)
                return {};
            SupplyState &now = out_.states_[at];
            const bool same_volts = !now.voltage || !state.voltage || *now.voltage == *state.voltage;
            if (now.status != Status::unknown && (now.status != state.status || !same_volts))
                return fail("STA-UPF-011", std::format("power state {} gives supply {} two states: {} and {}", out_.name_, supplies_.name(at), shown(now), shown(state)));
            if (now.status == Status::unknown)
                out_.sources_[at] = source;
            now.status = state.status;
            if (state.voltage)
                now.voltage = state.voltage;
            if (state.min)
                now.min = state.min;
            if (state.max)
                now.max = state.max;
            return {};
        }
        static std::string shown(const SupplyState &s) { return s.status == Status::off ? "off" : s.voltage ? std::format("on at {:g} V", *s.voltage) : "on"; }

        Result<void> read(le::UpfPstStateId id)
        {
            const le::UpfPstStateData &row = *root_.get_upf_pst_state(id);
            const le::UpfPstData *pst = root_.get_upf_pst(row.pst);
            for (std::size_t i = 0; pst && i < pst->supplies.size() && i < row.supply_states.size(); ++i)
            {
                if (row.supply_states[i] == "*")
                    continue;
                const Index at = supplies_.find(pst->supplies[i]);
                const le::UpfSupplyStateData *found = nullptr;
                // The column's own state first; else one of a net or port connected to it.
                for (const le::UpfSupplyStateId state : root_.get_upf_power_intent_supply_states(intent_))
                    if (const auto &d = *root_.get_upf_supply_state(state); d.state == row.supply_states[i])
                    {
                        if (d.supply == pst->supplies[i])
                        {
                            found = &d;
                            break;
                        }
                        if (!found && at != none && supplies_.find(d.supply) == at)
                            found = &d;
                    }
                if (!found)
                    return fail("STA-UPF-010", std::format("power state {}: supply {} has no state {} (add_port_state)", row.name, pst->supplies[i], row.supply_states[i]));
                if (auto done = say(pst->supplies[i], {.status = found->is_off ? Status::off : Status::on, .voltage = found->voltage, .min = found->voltage_min, .max = found->voltage_max}, row.source); !done)
                    return done;
            }
            return {};
        }

        Result<void> read(le::UpfPowerStateId id)
        {
            if (!entered_.insert(id).second)
                return {};
            for (const le::UpfStateTermId term : root_.get_upf_power_state_terms(id))
            {
                const le::UpfStateTermData &d = *root_.get_upf_state_term(term);
                if (d.is_supply)
                {
                    const bool off = d.status == le::UpfSupplyStatus::OFF;
                    if (d.status == le::UpfSupplyStatus::UNDETERMINED || (d.negated && !off))
                        continue; // says nothing certain
                    SupplyState state{.status = off != d.negated ? Status::off : Status::on, .voltage = {}, .min = {}, .max = {}};
                    if (!d.negated && !off)
                        state = {.status = Status::on, .voltage = d.voltage, .min = d.voltage_min, .max = d.voltage_max};
                    if (auto done = say(d.object_name, state, root_.get_upf_power_state(id)->source); !done)
                        return done;
                    continue;
                }
                if (d.negated)
                    continue;
                const auto other = root_.get_upf_power_state_by_name(d.object_name + "." + d.state);
                if (!root_.get_upf_power_state(other))
                    return fail("STA-UPF-010", std::format("power state {}: {} has no state {}", root_.get_upf_power_state(id)->name, d.object_name, d.state));
                if (auto done = read(other); !done)
                    return done;
            }
            return {};
        }

        // Switches may feed each other: go on while something is learnt.
        void switches()
        {
            for (std::size_t most = supplies_.switches().size(); most > 0; --most)
            {
                bool learnt = false;
                for (const Switch &one : supplies_.switches())
                {
                    if (one.output == none || one.inputs.empty() || out_.states_[one.output].status != Status::unknown)
                        continue;
                    // Off when no switch that feeds it has an input that can be on.
                    const auto dead = [&](Index s) { return std::ranges::all_of(supplies_.switches()[s].inputs, [&](Index in) { return out_.off(in); }); };
                    if (std::ranges::all_of(supplies_.supplies()[one.output].switches, dead))
                    {
                        out_.states_[one.output].status = Status::off;
                        if (const auto from = std::ranges::find_if(one.inputs, [&](Index in) { return out_.off(in); }); from != one.inputs.end())
                            out_.sources_[one.output] = out_.sources_[*from];
                        learnt = true;
                    }
                }
                if (!learnt)
                    return;
            }
        }
    };

    Result<std::shared_ptr<const PowerState>> PowerState::build(const le::Root &root, std::shared_ptr<const Supplies> supplies, const std::string &name)
    {
        const auto intent = ::upf::find_intent(root);
        if (!intent || root.get_upf_power_intent(*intent)->design != supplies->netlist()->top())
            return fail("STA-UPF-010", std::format("there is no power state {}: design {} has no power intent (read_upf)", name, supplies->netlist()->top_name()));
        auto out = std::make_shared<PowerState>();
        out->supplies_ = std::move(supplies);
        out->states_.resize(out->supplies_->supplies().size());
        out->sources_.resize(out->states_.size());
        if (auto done = StateReader(root, *out->supplies_, *intent, *out).run(name); !done)
            return std::unexpected(done.error());
        return out;
    }

    std::vector<std::shared_ptr<const PowerState>> PowerState::all(const le::Root &root, const std::shared_ptr<const Supplies> &supplies)
    {
        const auto intent = ::upf::find_intent(root);
        if (!intent)
            return {};
        std::vector<std::string> names;
        for (const le::UpfPstId pst : root.get_upf_power_intent_psts(*intent))
            for (const le::UpfPstStateId row : root.get_upf_pst_states(pst))
                names.push_back(root.get_upf_pst_state(row)->name);
        for (const le::UpfPowerStateId id : root.get_upf_power_intent_power_states(*intent))
            names.push_back(root.get_upf_power_state(id)->name);
        std::vector<std::shared_ptr<const PowerState>> out;
        for (const std::string &name : names)
            if (auto state = build(root, supplies, name))
                out.push_back(std::move(*state));
        return out;
    }

    namespace
    {
        // Those that a power pin which isn't a ground is on, or that are a domain's.
        std::vector<bool> power_supplies(const Supplies &supplies)
        {
            std::vector<bool> out(supplies.supplies().size());
            const auto &leaves = supplies.cells()->leaves;
            for (Index i = 0; i < leaves.size(); ++i)
                for (std::size_t pg = 0; leaves[i].cell && pg < leaves[i].cell->pg_pins.size(); ++pg)
                    if (const Index s = supplies.pg_supply(i, pg); s != none && !is_ground(leaves[i].cell->pg_pins[pg]))
                        out[s] = true;
            for (const Domain &domain : supplies.domains())
                if (domain.primary.power != none)
                    out[domain.primary.power] = true;
            return out;
        }
    }

    std::vector<SupplyVoltage> voltages(const le::Root &root, const Supplies &supplies, const PowerState *state, le::StaModeId mode, le::StaCornerId corner, util::MessageLog *messages)
    {
        using Origin = SupplyVoltage::Origin;
        std::vector<SupplyVoltage> out(supplies.supplies().size());
        const auto unknown = [&](std::string_view what, const std::string &name)
        {
            if (messages)
                messages->report("STA-UPF-012", util::Severity::warning, std::format("{} gives {} a voltage, which isn't a supply of the design", what, name));
        };
        for (Index s = 0; state && s < out.size(); ++s)
            if (const SupplyState &of = state->of(s); of.voltage)
                out[s] = {.volts = {of.voltage, of.voltage}, .origin = Origin::power_state};
            else if (of.min && of.max) // cells are fastest at the highest
                out[s] = {.volts = {of.max, of.min}, .origin = Origin::power_state};
        std::vector<SupplyVoltage> all(out.size());
        std::vector<bool> named(out.size()); // by the corner or SDC
        if (root.get_sta_mode(mode))
            for (const le::StaVoltageId id : root.get_sta_mode_voltages(mode))
            {
                const le::StaVoltageData &d = *root.get_sta_voltage(id);
                if (d.supplies.empty()) // the design's: every power supply that isn't named
                {
                    const std::vector<bool> power = power_supplies(supplies);
                    for (Index s = 0; s < out.size(); ++s)
                        if (power[s])
                            all[s] = {.volts = {d.min_value ? *d.min_value : d.value, d.value}, .origin = Origin::sdc};
                }
                for (const std::string &name : d.supplies)
                    if (const Index s = supplies.find(name); s != none)
                    {
                        out[s] = {.volts = {d.min_value ? *d.min_value : d.value, d.value}, .origin = Origin::sdc};
                        named[s] = true;
                    }
                    else
                        unknown("set_voltage", name);
            }
        for (Index s = 0; s < out.size(); ++s)
            if (!named[s] && all[s].origin == Origin::sdc)
                out[s] = all[s];
        if (root.get_sta_corner(corner))
            for (const le::StaSupplyVoltageId id : root.get_sta_corner_supply_voltages(corner))
            {
                const le::StaSupplyVoltageData &d = *root.get_sta_supply_voltage(id);
                if (const Index s = supplies.find(d.name); s != none)
                {
                    out[s] = {.volts = {d.voltage, d.voltage}, .origin = Origin::corner};
                    named[s] = true;
                }
                else
                    unknown("corner " + root.get_sta_corner(corner)->name, d.name);
            }
        // A switched supply has its input's: one that the corner or SDC names goes before the
        // switched supply's own from less than that; any other fills in where there is none.
        for (const bool only_named : {true, false})
            for (std::size_t most = supplies.switches().size(); most > 0; --most)
            {
                bool changed = false;
                for (const Switch &one : supplies.switches())
                {
                    if (one.output == none || named[one.output] || (!only_named && out[one.output].volts[1]))
                        continue;
                    const auto from = std::ranges::find_if(one.inputs, [&](Index in) { return in != none && !(state && state->off(in)) && (only_named ? named[in] : out[in].volts[1].has_value()); });
                    if (from == one.inputs.end())
                        continue;
                    out[one.output] = out[*from];
                    out[one.output].from = *from;
                    named[one.output] = only_named;
                    changed = true;
                }
                if (!changed)
                    break;
            }
        for (Index s = 0; state && s < out.size(); ++s)
            if (state->off(s))
                out[s] = {};
        return out;
    }
}
