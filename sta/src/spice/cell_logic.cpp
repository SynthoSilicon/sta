#include "spice/cell_logic.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <sstream>
#include <utility>

namespace sta::spice
{
    namespace
    {
        using Kind = le::LibertySequentialKind;

        // Pins whose functions name each other in a circle have no level.
        constexpr int max_depth = 16;

        Bit invert(Bit b) { return b ? Bit(!*b) : b; }

        std::vector<std::string> words(std::string_view text)
        {
            std::istringstream in{std::string(text)};
            std::vector<std::string> out;
            for (std::string word; in >> word;)
                out.push_back(word);
            return out;
        }

        // Whether a clock may have risen: yes, no, or unknown.
        Bit rose(Bit before, Bit after)
        {
            if ((before && *before) || (after && !*after))
                return false;
            return before && after ? Bit(true) : Bit{};
        }

        bool is_power(le::LibertyPgType type)
        {
            using T = le::LibertyPgType;
            return type == T::PRIMARY_POWER || type == T::BACKUP_POWER || type == T::INTERNAL_POWER || type == T::NWELL || type == T::DEEPNWELL;
        }

        // A statetable word with both levels, L/H or H/L, and which its first is.
        Bit first_of_both(const std::string &word)
        {
            if (word.size() == 3 && word[1] == '/' && (word == "L/H" || word == "H/L"))
                return word[0] == 'H';
            return std::nullopt;
        }

        // Whether a value, before and after a change, is what a statetable word asks.
        Bit matches(const std::string &word, Bit before, Bit after)
        {
            if (word == "-" || first_of_both(word))
                return true;
            if (word == "H")
                return after;
            if (word == "L")
                return invert(after);
            if (word == "R")
                return rose(before, after);
            if (word == "F")
                return rose(invert(before), invert(after));
            if (word == "~R")
                return invert(rose(before, after));
            if (word == "~F")
                return invert(rose(invert(before), invert(after)));
            return std::nullopt;
        }
    }

    std::optional<CellLogic::Source> CellLogic::source(std::string_view name) const
    {
        using K = Source::Kind;
        // A state variable first: an internal pin may have its name.
        if (const auto found = std::ranges::find(state_names_, name); found != state_names_.end())
            return Source{K::state, static_cast<int>(found - state_names_.begin())};
        if (const auto found = std::ranges::find(names_, name); found != names_.end())
        {
            const int pin = static_cast<int>(found - names_.begin());
            return Source{pins_[pin].input ? K::input : K::output, pin};
        }
        if (const auto found = std::ranges::find(pg_names_, name); found != pg_names_.end())
            return pg_pins_[found - pg_names_.begin()];
        return std::nullopt;
    }

    Result<std::optional<CellLogic::Expression>> CellLogic::expression(const std::string &text, const std::string &cell) const
    {
        if (text.empty())
            return std::optional<Expression>{};
        auto parsed = le::liberty::Function::parse(text);
        if (!parsed)
            return fail("STA-SPC-009", std::format("cell {}: \"{}\" isn't a function: {}", cell, text, parsed.error().text));
        Expression out{std::move(*parsed), {}};
        for (const std::string &name : out.function.variables())
        {
            const auto from = source(name);
            if (!from)
                return fail("STA-SPC-009", std::format("cell {}: \"{}\" names {}, which isn't one of its pins or stored values", cell, text, name));
            out.sources.push_back(*from);
        }
        return std::optional(std::move(out));
    }

    Result<CellLogic> CellLogic::build(const le::Root &root, const le::liberty::CompiledCell &cell)
    {
        CellLogic out;
        for (const auto &pg : cell.pg_pins)
        {
            out.pg_names_.push_back(pg.name);
            out.pg_pins_.push_back(pg.pg_type == le::LibertyPgType::NONE ? Source{} : Source{Source::Kind::constant, is_power(pg.pg_type)});
        }
        for (const auto &pin : cell.pins)
        {
            out.names_.push_back(pin.name);
            out.pins_.emplace_back().input = pin.direction == le::LibertyPinDirection::INPUT || pin.direction == le::LibertyPinDirection::INOUT;
        }
        // Every state variable's name is needed before the first function.
        const auto state = [&](const std::string &name)
        {
            out.state_names_.push_back(name);
            return static_cast<int>(out.state_names_.size()) - 1;
        };
        const auto &sequentials = root.get_liberty_cell_sequentials(cell.id);
        for (const auto &id : sequentials)
        {
            const auto *d = root.get_liberty_sequential(id);
            if (!d)
                continue;
            if (d->kind == Kind::STATETABLE)
            {
                Table &table = out.tables_.emplace_back();
                for (const std::string &name : d->internal_nodes)
                    table.states.push_back(state(name));
                continue;
            }
            if (!d->enable_also.empty())
                return fail("STA-SPC-009", std::format("cell {}: a latch with enable_also isn't supported", cell.name));
            Storage &storage = out.storages_.emplace_back();
            storage.kind = d->kind;
            storage.var_1 = state(d->variable_1);
            storage.var_2 = state(d->variable_2);
            if (!d->clocked_on_also.empty())
                storage.master = state(""); // no function can name it
        }

        std::optional<Error> error;
        const auto read = [&](std::optional<Expression> &field, const std::string &text)
        {
            auto made = out.expression(text, cell.name);
            if (made)
                field = std::move(*made);
            else if (!error)
                error = made.error();
        };
        const auto both = [](const std::string &text)
        {
            return text == "L" ? Both::low : text == "H" ? Both::high : text == "N" ? Both::keep : text == "T" ? Both::toggle : Both::unknown;
        };
        std::size_t storages = 0, tables = 0;
        for (const auto &id : sequentials)
        {
            const auto *d = root.get_liberty_sequential(id);
            if (!d)
                continue;
            if (d->kind == Kind::STATETABLE)
            {
                Table &table = out.tables_[tables++];
                for (const std::string &name : d->input_nodes)
                {
                    const auto from = out.source(name);
                    if (!from)
                        return fail("STA-SPC-009", std::format("cell {}: its statetable names {}, which isn't one of its pins", cell.name, name));
                    table.inputs.push_back(*from);
                }
                for (const std::string &text : d->table)
                {
                    const std::size_t first = text.find(':'), second = first == std::string::npos ? first : text.find(':', first + 1);
                    Table::Row row;
                    if (second != std::string::npos)
                        row = {words(std::string_view(text).substr(0, first)), words(std::string_view(text).substr(first + 1, second - first - 1)),
                               words(std::string_view(text).substr(second + 1))};
                    if (row.inputs.size() != table.inputs.size() || row.current.size() != table.states.size() || row.next.size() != table.states.size())
                        return fail("STA-SPC-009", std::format("cell {}: the statetable row \"{}\" doesn't fit its {} inputs and {} nodes", cell.name, text,
                                                               table.inputs.size(), table.states.size()));
                    table.rows.push_back(std::move(row));
                }
                continue;
            }
            Storage &storage = out.storages_[storages++];
            const bool latch = d->kind == Kind::LATCH || d->kind == Kind::LATCH_BANK;
            read(storage.clock, latch ? d->enable : d->clocked_on);
            read(storage.clock_also, d->clocked_on_also);
            read(storage.data, latch ? d->data_in : d->next_state);
            read(storage.clear, d->clear);
            read(storage.preset, d->preset);
            storage.both_1 = both(d->clear_preset_var1);
            storage.both_2 = both(d->clear_preset_var2);
        }
        for (std::size_t i = 0; i < cell.pins.size(); ++i)
        {
            const auto *d = root.get_liberty_pin(cell.pins[i].id);
            if (d && d->retention_disable_value)
                out.pins_[i].normal = *d->retention_disable_value != 0;
            if (!d || cell.pins[i].direction == le::LibertyPinDirection::INPUT)
                continue;
            read(out.pins_[i].function, !d->function.empty() ? d->function : !d->state_function.empty() ? d->state_function : d->internal_node);
            read(out.pins_[i].three_state, d->three_state);
            out.pins_[i].output = out.pins_[i].function.has_value();
        }
        if (error)
            return std::unexpected(*error);
        return out;
    }

    Bit CellLogic::value(const Source &source, const Inputs &inputs, const State &state, int depth) const
    {
        switch (source.kind)
        {
        case Source::Kind::unknown:
            break;
        case Source::Kind::constant:
            return source.index != 0;
        case Source::Kind::input:
            return inputs[source.index];
        case Source::Kind::state:
            return state[source.index];
        case Source::Kind::output:
            switch (level(source.index, inputs, state, depth + 1))
            {
            case Level::low:
                return false;
            case Level::high:
                return true;
            default:
                return std::nullopt;
            }
        }
        return std::nullopt;
    }

    Bit CellLogic::value(const Expression &expression, const Inputs &inputs, const State &state, int depth) const
    {
        std::array<Bit, 32> few;
        std::vector<Bit> many;
        std::span<Bit> values(few.data(), std::min(expression.sources.size(), few.size()));
        if (expression.sources.size() > few.size())
        {
            many.resize(expression.sources.size());
            values = many;
        }
        for (std::size_t i = 0; i < values.size(); ++i)
            values[i] = value(expression.sources[i], inputs, state, depth);
        return expression.function.evaluate(std::span<const Bit>(values));
    }

    Level CellLogic::level(int pin, const Inputs &inputs, const State &state, int depth) const
    {
        const Pin &p = pins_[pin];
        if (!p.function || depth > max_depth)
            return Level::unknown;
        if (p.three_state)
        {
            const Bit off = value(*p.three_state, inputs, state, depth);
            if (!off || *off)
                return off ? Level::floating : Level::unknown;
        }
        const Bit on = value(*p.function, inputs, state, depth);
        return !on ? Level::unknown : *on ? Level::high : Level::low;
    }

    Level CellLogic::level(int pin, const Inputs &inputs, const State &state) const { return level(pin, inputs, state, 0); }

    Bit CellLogic::holds(const le::liberty::Function &condition, const Inputs &inputs, const State &state) const
    {
        std::vector<Bit> values;
        for (const std::string &name : condition.variables())
            values.push_back(value(source(name).value_or(Source{}), inputs, state, 0));
        return condition.evaluate(std::span<const Bit>(values));
    }

    // `old` and `before` are from before the change; `now` is the state so far after it.
    void CellLogic::apply(const Storage &s, const State &old, const Inputs &before, const State &now, const Inputs &after, State &out) const
    {
        const auto at = [&](const std::optional<Expression> &e, const Inputs &inputs, const State &state, Bit missing) { return e ? value(*e, inputs, state) : missing; };
        // The value a clock's edge stores, or what was there.
        const auto capture = [&](Bit edge, Bit data, Bit kept) { return !edge ? (data == kept ? kept : Bit{}) : *edge ? data : kept; };
        const bool latch = s.kind == Kind::LATCH || s.kind == Kind::LATCH_BANK;
        const Bit clear = at(s.clear, after, now, false), preset = at(s.preset, after, now, false);

        const auto both = [](Both what, Bit kept)
        {
            switch (what)
            {
            case Both::low:
                return Bit(false);
            case Both::high:
                return Bit(true);
            case Both::keep:
                return kept;
            case Both::toggle:
                return invert(kept);
            case Both::unknown:
                break;
            }
            return Bit{};
        };
        const auto store = [&](int var_1, int var_2, Bit stored, bool changed)
        {
            const Bit kept_1 = old[var_1], kept_2 = var_2 < 0 ? invert(kept_1) : old[var_2];
            Bit value_1 = changed ? stored : kept_1, value_2 = changed ? invert(stored) : kept_2;
            if (!clear || !preset)
                value_1 = value_2 = std::nullopt;
            else if (*clear && *preset)
            {
                value_1 = both(s.both_1, kept_1);
                value_2 = both(s.both_2, kept_2);
            }
            else if (*clear || *preset)
            {
                value_1 = *preset;
                value_2 = *clear;
            }
            out[var_1] = value_1;
            if (var_2 >= 0)
                out[var_2] = value_2;
        };

        if (latch)
        {
            const Bit open = at(s.clock, after, now, {});
            store(s.var_1, s.var_2, capture(open, at(s.data, after, now, {}), old[s.var_1]), !open || *open);
            return;
        }
        // An edge stores what the data was before it.
        const Bit edge = rose(at(s.clock, before, old, {}), at(s.clock, after, now, {}));
        const Bit data = at(s.data, before, old, {});
        if (s.master < 0)
        {
            store(s.var_1, s.var_2, capture(edge, data, old[s.var_1]), !edge || *edge);
            return;
        }
        store(s.master, -1, capture(edge, data, old[s.master]), !edge || *edge);
        const Bit second = rose(at(s.clock_also, before, old, {}), at(s.clock_also, after, now, {}));
        store(s.var_1, s.var_2, capture(second, old[s.master], old[s.var_1]), !second || *second);
    }

    void CellLogic::apply(const Table &table, const State &old, const Inputs &before, const State &now, const Inputs &after, State &out) const
    {
        for (const int state : table.states)
            out[state] = std::nullopt;
        // The first row that fits decides.
        for (const Table::Row &row : table.rows)
        {
            Bit fits = true;
            int choices = 0;     // words with both levels
            Bit first;           // whether the last of them has its first level
            const auto take = [&](const std::string &word, Bit was, Bit is)
            {
                const Bit one = matches(word, was, is);
                if (one ? !*one : fits && *fits)
                    fits = one;
                if (const Bit high = first_of_both(word))
                {
                    ++choices;
                    first = is ? Bit(*is == *high) : Bit{};
                }
            };
            for (std::size_t i = 0; i < table.inputs.size(); ++i)
                take(row.inputs[i], value(table.inputs[i], before, old, 0), value(table.inputs[i], after, now, 0));
            for (std::size_t i = 0; i < table.states.size(); ++i)
                take(row.current[i], old[table.states[i]], old[table.states[i]]);
            if (fits && !*fits)
                continue;
            if (!fits)
                return;
            for (std::size_t i = 0; i < table.states.size(); ++i)
            {
                const std::string &word = row.next[i];
                Bit &value = out[table.states[i]];
                if (word == "L" || word == "H")
                    value = word == "H";
                else if (word == "N")
                    value = old[table.states[i]];
                else if (const Bit high = first_of_both(word); high && choices == 1 && first)
                    value = *first == *high;
            }
            return;
        }
    }

    CellLogic::State CellLogic::next(const State &state, const Inputs &before, const Inputs &after) const
    {
        State now = state;
        // One storage can feed another, so again until nothing moves.
        for (std::size_t i = 0; i <= state_names_.size() + 1; ++i)
        {
            State out = now;
            for (const Storage &s : storages_)
                apply(s, state, before, now, after, out);
            for (const Table &t : tables_)
                apply(t, state, before, now, after, out);
            if (out == now)
                return now;
            now = std::move(out);
        }
        // It never settles.
        return State(state.size());
    }

    CellLogic::State CellLogic::settle(const Inputs &inputs) const { return next(State(state_names_.size()), inputs, inputs); }

    void CellLogic::needs(const Source &source, std::vector<bool> &inputs, std::vector<bool> &pins, std::vector<bool> &states) const
    {
        if (source.kind == Source::Kind::input)
            inputs[source.index] = true;
        else if (source.kind == Source::Kind::output && !pins[source.index])
        {
            pins[source.index] = true;
            needs(pins_[source.index].function, inputs, pins, states);
            needs(pins_[source.index].three_state, inputs, pins, states);
        }
        else if (source.kind == Source::Kind::state && !states[source.index])
        {
            states[source.index] = true;
            for (const Storage &s : storages_)
                if (source.index == s.var_1 || source.index == s.var_2)
                    for (const auto *e : {&s.clock, &s.clock_also, &s.data, &s.clear, &s.preset})
                        needs(*e, inputs, pins, states);
            for (const Table &t : tables_)
                if (std::ranges::find(t.states, source.index) != t.states.end())
                {
                    for (const Source &input : t.inputs)
                        needs(input, inputs, pins, states);
                    // A row's present state can be any of its nodes'.
                    for (const int state : t.states)
                        states[state] = true;
                }
        }
    }

    void CellLogic::needs(const std::optional<Expression> &expression, std::vector<bool> &inputs, std::vector<bool> &pins, std::vector<bool> &states) const
    {
        if (expression)
            for (const Source &source : expression->sources)
                needs(source, inputs, pins, states);
    }

    void CellLogic::needs(int pin, std::vector<bool> &inputs) const
    {
        std::vector<bool> pins(pins_.size()), states(state_names_.size());
        pins[pin] = true;
        needs(pins_[pin].function, inputs, pins, states);
        needs(pins_[pin].three_state, inputs, pins, states);
    }

    void CellLogic::needs(const le::liberty::Function &condition, std::vector<bool> &inputs) const
    {
        std::vector<bool> pins(pins_.size()), states(state_names_.size());
        for (const std::string &name : condition.variables())
            needs(source(name).value_or(Source{}), inputs, pins, states);
    }
}
