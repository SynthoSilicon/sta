#pragma once
// Liberty Boolean expressions (plan §5.1.3): the `function`, `three_state`,
// `when`, ff/latch and `power_down_function` attributes. An expression parses
// into a DAG of nodes over named variables; equal subexpressions share a node.

#include "util/error.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::liberty
{
    /// @brief How a function's value moves with one variable.
    enum class Unateness
    {
        independent, ///< the variable never changes the value
        positive,    ///< f(x=1) >= f(x=0) for every assignment of the others
        negative,    ///< f(x=1) <= f(x=0) for every assignment of the others
        non_unate,   ///< both directions occur
    };

    class Function
    {
    public:
        enum class Op : std::uint8_t
        {
            zero,
            one,
            var, ///< `a` is the variable's index
            not_,
            and_,
            or_,
            xor_,
        };

        struct Node
        {
            Op op = Op::zero;
            int a = -1;
            int b = -1;
        };

        /// @brief The most variables `unateness` and `truth_table` enumerate.
        static constexpr std::size_t max_enumerated = 20;

        /// @brief Parses an expression (STA-LIB-014 on a syntax error).
        /// Precedence, highest first: inversion (`!x`, `x'`), XOR (`^`),
        /// AND (`&`, `*`, juxtaposition), OR (`|`, `+`); left to right.
        static Result<Function> parse(std::string_view text);

        /// @brief Variables in order of first appearance.
        const std::vector<std::string> &variables() const { return variables_; }
        /// @brief A variable's index, or -1.
        int variable(std::string_view name) const;

        const std::vector<Node> &nodes() const { return nodes_; }
        int root() const { return root_; }

        /// @brief The value with variable i set to bit i of `assignment`
        /// (at most 64 variables).
        bool evaluate(std::uint64_t assignment) const;
        /// @brief The value with some variables unknown (nullopt): known
        /// when the known ones decide it, e.g. A & B with A = 0.
        std::optional<bool> evaluate(std::span<const std::optional<bool>> values) const;
        /// @brief The value when only the variables named have values;
        /// nullopt when the others still matter.
        std::optional<bool> evaluate(const std::function<std::optional<bool>(const std::string &)> &value) const;

        /// @brief How the value depends on variable `index`. Functions of
        /// more than max_enumerated variables answer non_unate for any
        /// variable they use.
        Unateness unateness(int index) const;
        Unateness unateness(std::string_view name) const;
        /// @brief How the value depends on `name` where `condition` holds
        /// (an arc's `when`): only assignments for which the condition is
        /// true with the variable both 0 and 1 count.
        Unateness unateness(std::string_view name, const Function &condition) const;

        /// @brief The expression in canonical form: `!`, `^`, `&`, `|`,
        /// parenthesized only where precedence needs it.
        std::string to_string() const;

        /// @brief The same function with variables renamed (two may become one).
        Function rename(const std::function<std::string(const std::string &)> &name) const;

    private:
        int add(Node node);
        int add_variable(std::string name);

        std::vector<Node> nodes_;
        std::vector<std::string> variables_;
        int root_ = -1;
    };

    /// @brief A function's value for every assignment of its variables,
    /// bit `row` = the value with variable i set to bit i of `row`.
    struct TruthTable
    {
        std::vector<std::string> variables;
        std::vector<std::uint64_t> words;

        bool at(std::uint64_t row) const { return (words[row >> 6] >> (row & 63)) & 1; }
        std::uint64_t rows() const { return std::uint64_t(1) << variables.size(); }

        /// @brief The table, or nullopt over max_enumerated variables.
        static std::optional<TruthTable> of(const Function &function);
    };

    /// @brief Whether `name` is written in an expression without quotes.
    bool plain_name(std::string_view name);
}
