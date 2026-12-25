#pragma once
// What a library cell does, worked out from its Liberty functions, ff, latch and
// statetable groups (plan §5.16.4): its outputs for any inputs and stored state, with
// what isn't known kept unknown. It has no timing.

#include "liberty/compiled.hpp"
#include "liberty/function.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::spice
{
    /// @brief 0, 1 or unknown.
    using Bit = std::optional<bool>;

    /// @brief An output's level.
    enum class Level : std::uint8_t
    {
        low,
        high,
        floating, ///< its three_state holds
        unknown,
    };

    class CellLogic
    {
    public:
        /// @brief STA-SPC-009 when a function doesn't parse or names what the cell
        /// doesn't have (a bundle's name too), or for something not modelled here
        /// (enable_also).
        static Result<CellLogic> build(const le::Root &root, const liberty::CompiledCell &cell);

        /// @brief Whether a pin (by the cell's index) takes its value from outside.
        /// An inout pin does, and may have a level of its own too.
        bool is_input(int pin) const { return pins_[pin].input; }
        /// @brief Whether a pin has a level that the cell gives it.
        bool is_output(int pin) const { return pins_[pin].output; }

        /// @brief What a retention pin is held at in normal use (its retention_pin's
        /// value); empty for other pins. Functions don't say what such a pin does.
        Bit normal(int pin) const { return pins_[pin].normal; }

        /// @brief Values by the cell's pin index; only its inputs' are read.
        using Inputs = std::vector<Bit>;
        /// @brief The state variables' values.
        using State = std::vector<Bit>;

        /// @brief The state when the inputs have had these values for long and nothing
        /// is known of before: a clear or an open latch still decides it.
        State settle(const Inputs &inputs) const;
        /// @brief The state after the inputs change.
        State next(const State &state, const Inputs &before, const Inputs &after) const;
        Level level(int pin, const Inputs &inputs, const State &state) const;
        /// @brief A condition's value (an arc's when). Pins it names that the cell
        /// doesn't have are unknown.
        Bit holds(const liberty::Function &condition, const Inputs &inputs, const State &state) const;

        /// @brief Adds the inputs that can matter to a pin's level, or to a condition,
        /// also through stored state. By the cell's pin index.
        void needs(int pin, std::vector<bool> &inputs) const;
        void needs(const liberty::Function &condition, std::vector<bool> &inputs) const;

    private:
        // Where a variable's value comes from.
        struct Source
        {
            enum class Kind : std::uint8_t
            {
                unknown,
                constant, // index: 0 or 1
                input,    // a pin
                state,    // a state variable
                output,   // a pin's own level
            };
            Kind kind = Kind::unknown;
            int index = -1;
        };
        struct Expression
        {
            liberty::Function function;
            std::vector<Source> sources; // by the function's variable
        };
        struct Pin
        {
            bool input = false, output = false;
            Bit normal;
            std::optional<Expression> function, three_state;
        };
        // What happens to variable_1 or _2 when clear and preset both hold.
        enum class Both : std::uint8_t
        {
            unknown,
            low,
            high,
            keep,
            toggle,
        };
        struct Storage
        {
            le::LibertySequentialKind kind{};
            std::optional<Expression> clock, clock_also, data, clear, preset; // clock: an ff's or a latch's enable
            int var_1 = -1, var_2 = -1;
            int master = -1; // an ff with clocked_on_also: what clocked_on stored
            Both both_1 = Both::unknown, both_2 = Both::unknown;
        };
        struct Table
        {
            std::vector<Source> inputs;
            std::vector<int> states;
            struct Row
            {
                std::vector<std::string> inputs, current, next;
            };
            std::vector<Row> rows;
        };

        std::vector<Pin> pins_;
        std::vector<std::string> names_;       // the pins'
        std::vector<Source> pg_pins_;          // constants
        std::vector<std::string> pg_names_;
        std::vector<std::string> state_names_; // state variables, by index
        std::vector<Storage> storages_;
        std::vector<Table> tables_;

        // Empty when the cell has nothing of that name.
        std::optional<Source> source(std::string_view name) const;
        Result<std::optional<Expression>> expression(const std::string &text, const std::string &cell) const;
        Bit value(const Source &source, const Inputs &inputs, const State &state, int depth) const;
        Bit value(const Expression &expression, const Inputs &inputs, const State &state, int depth = 0) const;
        Level level(int pin, const Inputs &inputs, const State &state, int depth) const;
        void apply(const Storage &storage, const State &old, const Inputs &before, const State &now, const Inputs &after, State &out) const;
        void apply(const Table &table, const State &old, const Inputs &before, const State &now, const Inputs &after, State &out) const;
        void needs(const Source &source, std::vector<bool> &inputs, std::vector<bool> &pins, std::vector<bool> &states) const;
        void needs(const std::optional<Expression> &expression, std::vector<bool> &inputs, std::vector<bool> &pins, std::vector<bool> &states) const;
    };
}
