#include "spice/sensitize.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <utility>

namespace sta::spice
{
    namespace
    {
        using Timing = le::LibertyTimingType;

        // More would take too long, and no standard cell has as many.
        constexpr std::size_t max_inputs = 20;
        constexpr std::size_t max_nodes = 1 << 21;
        // How many of the equally short ways are compared; a cell with more has too many
        // inputs for a series stack to be what makes it slow.
        constexpr int max_compared = 4096;

        enum class Kind
        {
            delay,
            enable,     // from floating
            disable,    // to floating
            data_first, // the constrained pin moves before the related one
            data_last,
            other,
        };

        struct Type
        {
            Kind kind = Kind::other;
            Bit from, to; // the only transition it has
        };

        Type type_of(Timing timing)
        {
            switch (timing)
            {
            case Timing::COMBINATIONAL:
            case Timing::PRESET:
            case Timing::CLEAR:
                return {Kind::delay, {}, {}};
            case Timing::COMBINATIONAL_RISE:
                return {Kind::delay, {}, true};
            case Timing::COMBINATIONAL_FALL:
                return {Kind::delay, {}, false};
            case Timing::RISING_EDGE:
                return {Kind::delay, true, {}};
            case Timing::FALLING_EDGE:
                return {Kind::delay, false, {}};
            case Timing::THREE_STATE_ENABLE:
                return {Kind::enable, {}, {}};
            case Timing::THREE_STATE_ENABLE_RISE:
                return {Kind::enable, {}, true};
            case Timing::THREE_STATE_ENABLE_FALL:
                return {Kind::enable, {}, false};
            case Timing::THREE_STATE_DISABLE:
                return {Kind::disable, {}, {}};
            case Timing::THREE_STATE_DISABLE_RISE:
                return {Kind::disable, {}, true};
            case Timing::THREE_STATE_DISABLE_FALL:
                return {Kind::disable, {}, false};
            case Timing::SETUP_RISING:
            case Timing::RECOVERY_RISING:
            case Timing::NON_SEQ_SETUP_RISING:
                return {Kind::data_first, true, {}};
            case Timing::SETUP_FALLING:
            case Timing::RECOVERY_FALLING:
            case Timing::NON_SEQ_SETUP_FALLING:
                return {Kind::data_first, false, {}};
            case Timing::HOLD_RISING:
            case Timing::REMOVAL_RISING:
            case Timing::NON_SEQ_HOLD_RISING:
                return {Kind::data_last, true, {}};
            case Timing::HOLD_FALLING:
            case Timing::REMOVAL_FALLING:
            case Timing::NON_SEQ_HOLD_FALLING:
                return {Kind::data_last, false, {}};
            default:
                return {};
            }
        }

        bool known(Level level) { return level != Level::unknown; }
        Level level_of(bool high) { return high ? Level::high : Level::low; }

        // An inout pin can be driven only while the cell doesn't.
        bool clash(const CellLogic &logic, const std::vector<Bit> &inputs, const CellLogic::State &state)
        {
            for (std::size_t i = 0; i < inputs.size(); ++i)
                if (const int pin = static_cast<int>(i); inputs[i] && logic.is_input(pin) && logic.is_output(pin) && logic.level(pin, inputs, state) != Level::floating)
                    return true;
            return false;
        }

        // Every state the cell can be brought to, with a shortest way there: what the
        // inputs that matter are, and what is stored.
        class Reach
        {
        public:
            struct Node
            {
                std::uint32_t inputs; // by free_'s order
                int state;            // in states_
                int parent;           // -1 for a start
                int pin;              // what changed since the parent, in free_'s order
            };

            Reach(const CellLogic &logic, std::vector<Bit> fixed, std::vector<int> free) : logic_(logic), fixed_(std::move(fixed)), free_(std::move(free)) {}

            // False when there are too many to go through.
            bool run()
            {
                const std::uint32_t starts = std::uint32_t(1) << free_.size();
                for (std::uint32_t i = 0; i < starts; ++i)
                    add(i, logic_.settle(inputs(i)), -1, -1);
                for (std::size_t n = 0; n < nodes_.size(); ++n)
                {
                    // Only what is stored makes a way there matter: without it every
                    // node is a start.
                    if (states_.front().empty())
                        break;
                    if (nodes_.size() > max_nodes)
                        return false;
                    const Node node = nodes_[n];
                    const CellLogic::State state = states_[node.state];
                    const std::vector<Bit> before = inputs(node.inputs);
                    for (std::size_t pin = 0; pin < free_.size(); ++pin)
                    {
                        const std::uint32_t changed = node.inputs ^ (std::uint32_t(1) << pin);
                        add(changed, logic_.next(state, before, inputs(changed)), static_cast<int>(n), static_cast<int>(pin));
                    }
                }
                return true;
            }

            const std::vector<Node> &nodes() const { return nodes_; }
            const CellLogic::State &state(const Node &node) const { return states_[node.state]; }

            std::vector<Bit> inputs(std::uint32_t bits) const
            {
                std::vector<Bit> out = fixed_;
                for (std::size_t i = 0; i < free_.size(); ++i)
                    out[free_[i]] = ((bits >> i) & 1) != 0;
                return out;
            }

            // The nodes on the way to one, first to last.
            std::vector<Node> way(std::size_t node) const
            {
                std::vector<Node> out{nodes_[node]};
                while (out.back().parent >= 0)
                    out.push_back(nodes_[out.back().parent]);
                std::ranges::reverse(out);
                return out;
            }
            int pin(const Node &node) const { return free_[node.pin]; }

        private:
            const CellLogic &logic_;
            std::vector<Bit> fixed_; // every pin's value; the free ones' change
            std::vector<int> free_;
            std::vector<Node> nodes_;
            std::vector<CellLogic::State> states_;
            std::map<CellLogic::State, int> state_index_;
            std::vector<std::vector<int>> seen_; // by inputs: the states there

            void add(std::uint32_t inputs, CellLogic::State state, int parent, int pin)
            {
                if (clash(logic_, this->inputs(inputs), state))
                    return;
                const auto [found, added] = state_index_.try_emplace(std::move(state), static_cast<int>(states_.size()));
                if (added)
                    states_.push_back(found->first);
                if (seen_.empty())
                    seen_.resize(std::size_t(1) << free_.size());
                if (std::ranges::find(seen_[inputs], found->second) != seen_[inputs].end())
                    return;
                seen_[inputs].push_back(found->second);
                nodes_.push_back({inputs, found->second, parent, pin});
            }
        };

        struct Search
        {
            const CellLogic &logic;
            const le::liberty::CompiledCell &cell;
            const le::liberty::CompiledArc &arc;
            Type type;
            bool from_rise, to_rise;
            std::optional<le::liberty::Function> when;
            std::vector<le::liberty::Function> others; // the whens of the same pins' other arcs

            bool is_check() const { return type.kind == Kind::data_first || type.kind == Kind::data_last; }

            // What happens from a node on, or nothing when the arc doesn't switch there.
            struct Found
            {
                int output;
                std::vector<Change> changes; // the measured ones
                std::vector<Level> levels;   // before and after each
                Level violated = Level::unknown;
            };

            // `quiet`: a check's output is as the measurement wants it. A late setup
            // delays the output, so it should switch; a short hold lets a glitch
            // through, which shows best on an output that shouldn't.
            std::optional<Found> at(const std::vector<Bit> &inputs, const CellLogic::State &state, bool plain, bool wanted) const
            {
                if (inputs[arc.from_pin] != Bit(!from_rise) || (is_check() && inputs[arc.to_pin] != Bit(!to_rise)))
                    return std::nullopt;
                // The pins that move don't decide a condition: Liberty's when is about the
                // others.
                std::vector<Bit> still = inputs;
                still[arc.from_pin].reset();
                if (is_check())
                    still[arc.to_pin].reset();
                if (when && !logic.holds(*when, still, state).value_or(true))
                    return std::nullopt;
                if (plain)
                    for (const auto &other : others)
                        if (logic.holds(other, still, state).value_or(true))
                            return std::nullopt;
                const Change from{arc.from_pin, from_rise};
                if (!is_check())
                {
                    const std::vector<Bit> after = changed(inputs, from);
                    const CellLogic::State next = logic.next(state, inputs, after);
                    if (clash(logic, after, next))
                        return std::nullopt;
                    const Level first = logic.level(arc.to_pin, inputs, state), last = logic.level(arc.to_pin, after, next);
                    const Level wanted_first = type.kind == Kind::enable ? Level::floating : level_of(!to_rise);
                    const Level wanted_last = type.kind == Kind::disable ? Level::floating : level_of(to_rise);
                    if (first != wanted_first || last != wanted_last)
                        return std::nullopt;
                    return Found{arc.to_pin, {from}, {first, last}};
                }
                const Change data{arc.to_pin, to_rise};
                const bool data_first = type.kind == Kind::data_first;
                const std::array<Change, 2> right = data_first ? std::array{data, from} : std::array{from, data}, wrong{right[1], right[0]};
                const auto run = [&](const std::array<Change, 2> &changes)
                {
                    std::array<std::pair<std::vector<Bit>, CellLogic::State>, 2> out;
                    out[0].first = changed(inputs, changes[0]);
                    out[0].second = logic.next(state, inputs, out[0].first);
                    out[1].first = changed(out[0].first, changes[1]);
                    out[1].second = logic.next(out[0].second, out[0].first, out[1].first);
                    return out;
                };
                const auto good = run(right), bad = run(wrong);
                for (const auto *both : {&good, &bad})
                    for (const auto &[after, next] : *both)
                        if (clash(logic, after, next))
                            return std::nullopt;
                for (std::size_t i = 0; i < cell.pins.size(); ++i)
                {
                    const int pin = static_cast<int>(i);
                    if (!logic.is_output(pin) || cell.pins[i].direction == le::LibertyPinDirection::INTERNAL)
                        continue;
                    const Level first = logic.level(pin, inputs, state), middle = logic.level(pin, good[0].first, good[0].second),
                                last = logic.level(pin, good[1].first, good[1].second), violated = logic.level(pin, bad[1].first, bad[1].second);
                    if (!known(first) || !known(middle) || !known(last) || !known(violated) || last == violated)
                        continue;
                    if (wanted && data_first != (first != last))
                        continue;
                    return Found{pin, {right[0], right[1]}, {first, middle, last}, violated};
                }
                return std::nullopt;
            }

            // How many of the other inputs hold the output up by themselves after the
            // measured change: with the most, the fewest transistors in parallel help it.
            int critical(const std::vector<Bit> &inputs, const CellLogic::State &state) const
            {
                std::vector<Bit> after = changed(inputs, {arc.from_pin, from_rise});
                const CellLogic::State next = logic.next(state, inputs, after);
                const Level level = logic.level(arc.to_pin, after, next);
                int out = 0;
                for (std::size_t i = 0; i < after.size(); ++i)
                    if (static_cast<int>(i) != arc.from_pin && after[i])
                    {
                        after[i] = !*after[i];
                        out += logic.level(arc.to_pin, after, next) != level;
                        after[i] = !*after[i];
                    }
                return out;
            }

            static std::vector<Bit> changed(std::vector<Bit> inputs, const Change &change)
            {
                inputs[change.pin] = change.rise;
                return inputs;
            }

            bool moves(int pin) const { return pin == arc.from_pin || (is_check() && pin == arc.to_pin); }

            // The inputs that matter, by the cell's pin index.
            std::vector<bool> needs() const
            {
                std::vector<bool> needed(cell.pins.size());
                needed[arc.from_pin] = true;
                if (is_check())
                    needed[arc.to_pin] = true;
                for (std::size_t i = 0; i < cell.pins.size(); ++i)
                    if (is_check() ? logic.is_output(static_cast<int>(i)) : static_cast<int>(i) == arc.to_pin)
                        logic.needs(static_cast<int>(i), needed);
                if (when)
                    logic.needs(*when, needed);
                for (const auto &other : others)
                    logic.needs(other, needed);
                // What turns off the cell's own drive of an inout pin that is driven.
                for (std::size_t i = 0; i < cell.pins.size(); ++i)
                    if (needed[i] && logic.is_output(static_cast<int>(i)))
                        logic.needs(static_cast<int>(i), needed);
                for (std::size_t i = 0; i < cell.pins.size(); ++i)
                    needed[i] = needed[i] && logic.is_input(static_cast<int>(i));
                return needed;
            }

            // Empty when no input values do it; an error when it can't be said.
            Result<std::optional<Sensitization>> run(std::span<const Bit> constants) const
            {
                const std::vector<bool> needed = needs();
                std::vector<int> free_pins;
                std::vector<Bit> fixed(cell.pins.size());
                for (std::size_t i = 0; i < fixed.size(); ++i)
                {
                    const int pin = static_cast<int>(i);
                    // An inout pin that doesn't matter isn't driven.
                    if (!logic.is_input(pin) || (logic.is_output(pin) && !needed[i]))
                        continue;
                    const Bit constant = constants.empty() ? Bit{} : constants[i], normal = logic.normal(pin);
                    // A retention pin stays as in normal use, unless it is the arc's.
                    if (constant || !needed[i] || (normal && !moves(pin)))
                        fixed[i] = constant ? *constant : normal.value_or(false);
                    else
                        free_pins.push_back(pin);
                }
                if (free_pins.size() > max_inputs)
                    return fail("STA-SPC-009", std::format("cell {}: {} inputs matter to an arc, and STA goes through at most {}", cell.name, free_pins.size(), max_inputs));
                Reach reach(logic, std::move(fixed), std::move(free_pins));
                if (!reach.run())
                    return fail("STA-SPC-009", std::format("cell {} has too many states to go through", cell.name));

                for (const bool wanted : {true, false})
                    for (const bool plain : {true, false})
                    {
                        if ((!wanted && !is_check()) || (plain && others.empty()))
                            continue;
                        std::optional<Found> best;
                        std::size_t best_node = 0, best_length = 0;
                        int best_count = 0, compared = 0;
                        for (std::size_t n = 0; n < reach.nodes().size() && compared < max_compared; ++n)
                        {
                            const Reach::Node &node = reach.nodes()[n];
                            const std::vector<Bit> inputs = reach.inputs(node.inputs);
                            auto found = at(inputs, reach.state(node), plain, wanted);
                            if (!found)
                                continue;
                            if (is_check())
                                return std::optional(result(reach, n, std::move(*found)));
                            // Nodes come shortest way first.
                            const std::size_t length = reach.way(n).size();
                            if (best && length > best_length)
                                break;
                            ++compared;
                            if (const int count = critical(inputs, reach.state(node)); !best || count > best_count)
                            {
                                best = std::move(found);
                                best_node = n;
                                best_length = length;
                                best_count = count;
                            }
                        }
                        if (best)
                            return std::optional(result(reach, best_node, std::move(*best)));
                    }
                return std::optional<Sensitization>{};
            }

            Sensitization result(const Reach &reach, std::size_t node, Found found) const
            {
                Sensitization out;
                out.output = found.output;
                out.violated = found.violated;
                const auto way = reach.way(node);
                out.start = reach.inputs(way.front().inputs);
                for (std::size_t i = 0; i < way.size(); ++i)
                {
                    const std::vector<Bit> inputs = reach.inputs(way[i].inputs);
                    if (i > 0)
                        out.changes.push_back({reach.pin(way[i]), *inputs[reach.pin(way[i])]});
                    if (i + 1 < way.size())
                        out.levels.push_back(logic.level(found.output, inputs, reach.state(way[i])));
                }
                out.changes.insert(out.changes.end(), found.changes.begin(), found.changes.end());
                out.levels.insert(out.levels.end(), found.levels.begin(), found.levels.end());
                return out;
            }
        };

        const char *edge(bool rise) { return rise ? "rising" : "falling"; }
    }

    bool makes_output_switch(le::LibertyTimingType type)
    {
        const Kind kind = type_of(type).kind;
        return kind == Kind::delay || kind == Kind::enable;
    }

    std::optional<CheckType> check_type(le::LibertyTimingType type)
    {
        const Type t = type_of(type);
        if (t.kind != Kind::data_first && t.kind != Kind::data_last)
            return std::nullopt;
        return CheckType{.related_rises = *t.from, .constrained_first = t.kind == Kind::data_first};
    }

    Result<Sensitization> sensitize(const CellLogic &logic, const le::liberty::CompiledCell &cell, const le::liberty::CompiledArc &arc, bool from_rise, bool to_rise,
                                    std::span<const Bit> constants)
    {
        if (arc.from_pin < 0 || arc.to_pin < 0 || arc.from_pin == arc.to_pin)
            return fail("STA-SPC-010", std::format("cell {}: an arc that isn't between two pins can't be simulated", cell.name));
        const std::string name = std::format("cell {}: {} {} to {} {}{}", cell.name, cell.pins[arc.from_pin].name, edge(from_rise), cell.pins[arc.to_pin].name,
                                             edge(to_rise), arc.when.empty() ? "" : " when " + arc.when);
        const auto no = [&](const std::string &why) { return fail("STA-SPC-010", name + ": " + why); };

        Search search{logic, cell, arc, type_of(arc.timing_type), from_rise, to_rise, {}, {}};
        if (search.type.kind == Kind::other)
            return no("only delays and setup, hold, recovery, removal and non-sequential checks can be simulated");
        if ((search.type.from && *search.type.from != from_rise) || (search.type.to && *search.type.to != to_rise))
            return no("the arc has no such transition");
        if (!logic.is_input(arc.from_pin))
            return no(cell.pins[arc.from_pin].name + " isn't an input");
        if (search.is_check() ? !logic.is_input(arc.to_pin) : !logic.is_output(arc.to_pin))
            return no(std::format("{} {}", cell.pins[arc.to_pin].name, search.is_check() ? "isn't an input" : "has no function"));
        if (!constants.empty())
            for (const int pin : {arc.from_pin, arc.to_pin})
                if (logic.is_input(pin) && constants[pin] && (pin == arc.from_pin || search.is_check()))
                    return no(cell.pins[pin].name + " has a constant");

        const auto parse = [&](const std::string &text) -> Result<le::liberty::Function>
        {
            auto out = le::liberty::Function::parse(text);
            if (!out)
                return fail("STA-SPC-009", std::format("cell {}: \"{}\" isn't a condition: {}", cell.name, text, out.error().text));
            return std::move(*out);
        };
        if (!arc.when.empty())
        {
            auto when = parse(arc.when);
            if (!when)
                return std::unexpected(when.error());
            search.when = std::move(*when);
        }
        else
            for (const auto &other : cell.arcs)
                if (other.from_pin == arc.from_pin && other.to_pin == arc.to_pin && other.timing_type == arc.timing_type && !other.when.empty())
                {
                    auto when = parse(other.when);
                    if (!when)
                        return std::unexpected(when.error());
                    search.others.push_back(std::move(*when));
                }

        auto found = search.run(constants);
        if (!found)
            return std::unexpected(found.error());
        if (*found)
            return std::move(**found);
        // Say what is in the way.
        if (std::ranges::any_of(constants, [](const Bit &b) { return b.has_value(); }))
            if (const auto without = search.run({}); without && *without)
                return no("the scenario's constants on its other pins keep it from switching");
        if (search.when)
        {
            search.when.reset();
            if (const auto without = search.run(constants); without && *without)
                return no("the cell's function doesn't let it switch under that condition");
        }
        return no(search.is_check() ? "whichever edge comes first, the cell ends the same" : "no values of the other pins let it switch");
    }
}
