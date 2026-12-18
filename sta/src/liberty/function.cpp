#include "liberty/function.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <map>
#include <tuple>

namespace sta::liberty
{
    namespace
    {
        constexpr std::string_view syntax_id = "STA-LIB-014";

        bool name_char(char c)
        {
            return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '[' || c == ']' || c == '.' || c == '/' ||
                   c == '$';
        }

        // A recursive-descent parser; nodes are hash-consed into the function.
        class Parser
        {
        public:
            Parser(std::string_view text, std::vector<Function::Node> &nodes, std::vector<std::string> &variables)
                : text_(text), nodes_(nodes), variables_(variables)
            {
            }

            Result<int> parse()
            {
                skip();
                if (pos_ == text_.size())
                    return error("is empty");
                auto root = parse_or();
                if (!root)
                    return root;
                skip();
                if (pos_ != text_.size())
                    return error(std::format("has '{}' where an operator or the end was expected", text_[pos_]));
                return root;
            }

        private:
            std::unexpected<Error> error(std::string what) const
            {
                return fail(std::string(syntax_id), std::format("Boolean expression \"{}\" {}", text_, what));
            }

            void skip()
            {
                while (pos_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[pos_])))
                    ++pos_;
            }

            bool at(char c)
            {
                skip();
                return pos_ < text_.size() && text_[pos_] == c;
            }

            // Whether a term starts here: juxtaposition means AND.
            bool term_starts()
            {
                skip();
                if (pos_ == text_.size())
                    return false;
                const char c = text_[pos_];
                return c == '(' || c == '!' || c == '"' || c == '\\' || name_char(c);
            }

            int node(Function::Op op, int a = -1, int b = -1)
            {
                // Commutative operators share a node whichever way round;
                // the first one keeps the order it was written in.
                const bool commutative = op == Function::Op::and_ || op == Function::Op::or_ || op == Function::Op::xor_;
                const auto key = commutative ? std::make_tuple(op, std::min(a, b), std::max(a, b)) : std::make_tuple(op, a, b);
                if (auto it = index_.find(key); it != index_.end())
                    return it->second;
                nodes_.push_back(Function::Node{op, a, b});
                const int i = static_cast<int>(nodes_.size()) - 1;
                index_[key] = i;
                return i;
            }

            Result<int> parse_or()
            {
                auto left = parse_and();
                if (!left)
                    return left;
                while (at('|') || at('+'))
                {
                    ++pos_;
                    auto right = parse_and();
                    if (!right)
                        return right;
                    left = node(Function::Op::or_, *left, *right);
                }
                return left;
            }

            Result<int> parse_and()
            {
                auto left = parse_xor();
                if (!left)
                    return left;
                for (;;)
                {
                    if (at('&') || at('*'))
                        ++pos_;
                    else if (!term_starts())
                        break;
                    auto right = parse_xor();
                    if (!right)
                        return right;
                    left = node(Function::Op::and_, *left, *right);
                }
                return left;
            }

            Result<int> parse_xor()
            {
                auto left = parse_unary();
                if (!left)
                    return left;
                while (at('^'))
                {
                    ++pos_;
                    auto right = parse_unary();
                    if (!right)
                        return right;
                    left = node(Function::Op::xor_, *left, *right);
                }
                return left;
            }

            Result<int> parse_unary()
            {
                if (at('!'))
                {
                    ++pos_;
                    auto operand = parse_unary();
                    if (!operand)
                        return operand;
                    return invert(*operand);
                }
                auto primary = parse_primary();
                if (!primary)
                    return primary;
                int value = *primary;
                while (at('\''))
                {
                    ++pos_;
                    value = invert(value);
                }
                return value;
            }

            int invert(int operand)
            {
                // !!x is x.
                if (nodes_[operand].op == Function::Op::not_)
                    return nodes_[operand].a;
                return node(Function::Op::not_, operand);
            }

            Result<int> parse_primary()
            {
                skip();
                if (pos_ == text_.size())
                    return error("ends where a name, constant or '(' was expected");
                const char c = text_[pos_];
                if (c == '(')
                {
                    ++pos_;
                    auto inner = parse_or();
                    if (!inner)
                        return inner;
                    if (!at(')'))
                        return error("has an unclosed '('");
                    ++pos_;
                    return inner;
                }
                if (c == '"' || c == '\\')
                {
                    // A quoted name, "1A" (the backslash of \"1A\" may survive).
                    if (c == '\\')
                        ++pos_;
                    if (pos_ == text_.size() || text_[pos_] != '"')
                        return error("has a stray '\\'");
                    const std::size_t start = ++pos_;
                    while (pos_ < text_.size() && text_[pos_] != '"')
                        ++pos_;
                    if (pos_ == text_.size())
                        return error("has an unclosed quoted name");
                    std::string name(text_.substr(start, pos_ - start));
                    ++pos_;
                    if (name.ends_with('\\'))
                        name.pop_back();
                    if (name.empty())
                        return error("has an empty quoted name");
                    return variable(std::move(name));
                }
                if (!name_char(c))
                    return error(std::format("has '{}' where a name, constant or '(' was expected", c));
                const std::size_t start = pos_;
                while (pos_ < text_.size() && name_char(text_[pos_]))
                    ++pos_;
                const std::string_view word = text_.substr(start, pos_ - start);
                if (word == "0")
                    return node(Function::Op::zero);
                if (word == "1")
                    return node(Function::Op::one);
                if (std::isdigit(static_cast<unsigned char>(word[0])))
                    return error(std::format("has '{}': a name starting with a digit must be quoted", word));
                return variable(std::string(word));
            }

            int variable(std::string name)
            {
                int index = -1;
                for (std::size_t i = 0; i < variables_.size(); ++i)
                    if (variables_[i] == name)
                        index = static_cast<int>(i);
                if (index < 0)
                {
                    variables_.push_back(std::move(name));
                    index = static_cast<int>(variables_.size()) - 1;
                }
                return node(Function::Op::var, index);
            }

            std::string_view text_;
            std::size_t pos_ = 0;
            std::vector<Function::Node> &nodes_;
            std::vector<std::string> &variables_;
            std::map<std::tuple<Function::Op, int, int>, int> index_;
        };

        int precedence(Function::Op op)
        {
            switch (op)
            {
            case Function::Op::or_: return 1;
            case Function::Op::and_: return 2;
            case Function::Op::xor_: return 3;
            case Function::Op::not_: return 4;
            default: return 5;
            }
        }
    }

    bool plain_name(std::string_view name)
    {
        if (name.empty() || std::isdigit(static_cast<unsigned char>(name[0])))
            return false;
        for (char c : name)
            if (!name_char(c))
                return false;
        return true;
    }

    Result<Function> Function::parse(std::string_view text)
    {
        Function f;
        Parser parser(text, f.nodes_, f.variables_);
        auto root = parser.parse();
        if (!root)
            return std::unexpected(root.error());
        f.root_ = *root;
        return f;
    }

    int Function::variable(std::string_view name) const
    {
        for (std::size_t i = 0; i < variables_.size(); ++i)
            if (variables_[i] == name)
                return static_cast<int>(i);
        return -1;
    }

    bool Function::evaluate(std::uint64_t assignment) const
    {
        // Children always come before their parents.
        std::vector<char> value(nodes_.size());
        for (std::size_t i = 0; i < nodes_.size(); ++i)
        {
            const Node &n = nodes_[i];
            switch (n.op)
            {
            case Op::zero: value[i] = 0; break;
            case Op::one: value[i] = 1; break;
            case Op::var: value[i] = (assignment >> n.a) & 1; break;
            case Op::not_: value[i] = !value[n.a]; break;
            case Op::and_: value[i] = value[n.a] && value[n.b]; break;
            case Op::or_: value[i] = value[n.a] || value[n.b]; break;
            case Op::xor_: value[i] = value[n.a] != value[n.b]; break;
            }
        }
        return value[root_];
    }

    std::optional<bool> Function::evaluate(std::span<const std::optional<bool>> values) const
    {
        std::vector<std::optional<bool>> value(nodes_.size());
        for (std::size_t i = 0; i < nodes_.size(); ++i)
        {
            const Node &n = nodes_[i];
            const auto &a = n.a >= 0 && n.op != Op::var ? value[n.a] : value[i];
            const auto &b = n.b >= 0 ? value[n.b] : value[i];
            switch (n.op)
            {
            case Op::zero: value[i] = false; break;
            case Op::one: value[i] = true; break;
            case Op::var:
                value[i] = static_cast<std::size_t>(n.a) < values.size() ? values[n.a] : std::nullopt;
                break;
            case Op::not_:
                if (a)
                    value[i] = !*a;
                break;
            case Op::and_:
                if ((a && !*a) || (b && !*b))
                    value[i] = false;
                else if (a && b)
                    value[i] = true;
                break;
            case Op::or_:
                if ((a && *a) || (b && *b))
                    value[i] = true;
                else if (a && b)
                    value[i] = false;
                break;
            case Op::xor_:
                if (a && b)
                    value[i] = *a != *b;
                break;
            }
        }
        return value[root_];
    }

    std::optional<bool> Function::evaluate(const std::function<std::optional<bool>(const std::string &)> &value) const
    {
        std::vector<std::optional<bool>> values;
        values.reserve(variables_.size());
        for (const std::string &name : variables_)
            values.push_back(value(name));
        return evaluate(values);
    }

    Unateness Function::unateness(int index) const
    {
        if (index < 0 || static_cast<std::size_t>(index) >= variables_.size())
            return Unateness::independent;
        if (variables_.size() > max_enumerated)
        {
            for (const Node &n : nodes_)
                if (n.op == Op::var && n.a == index)
                    return Unateness::non_unate;
            return Unateness::independent;
        }
        const std::uint64_t bit = std::uint64_t(1) << index;
        const std::uint64_t rows = std::uint64_t(1) << variables_.size();
        bool rises = false, falls = false;
        for (std::uint64_t row = 0; row < rows && !(rises && falls); ++row)
        {
            if (row & bit)
                continue;
            const bool low = evaluate(row);
            const bool high = evaluate(row | bit);
            rises |= !low && high;
            falls |= low && !high;
        }
        if (rises && falls)
            return Unateness::non_unate;
        if (rises)
            return Unateness::positive;
        if (falls)
            return Unateness::negative;
        return Unateness::independent;
    }

    Unateness Function::unateness(std::string_view name) const { return unateness(variable(name)); }

    Unateness Function::unateness(std::string_view name, const Function &condition) const
    {
        const int index = variable(name);
        if (index < 0)
            return Unateness::independent;
        // The condition's variables, numbered after this function's.
        std::vector<int> map(condition.variables_.size());
        std::size_t count = variables_.size();
        for (std::size_t i = 0; i < condition.variables_.size(); ++i)
        {
            const int own = variable(condition.variables_[i]);
            map[i] = own >= 0 ? own : static_cast<int>(count++);
        }
        if (count > max_enumerated)
            return unateness(index);
        auto condition_row = [&](std::uint64_t row)
        {
            std::uint64_t out = 0;
            for (std::size_t i = 0; i < map.size(); ++i)
                out |= ((row >> map[i]) & 1) << i;
            return out;
        };
        const std::uint64_t bit = std::uint64_t(1) << index;
        bool rises = false, falls = false;
        for (std::uint64_t row = 0; row < (std::uint64_t(1) << count) && !(rises && falls); ++row)
        {
            if ((row & bit) || !condition.evaluate(condition_row(row)) || !condition.evaluate(condition_row(row | bit)))
                continue;
            const bool low = evaluate(row);
            const bool high = evaluate(row | bit);
            rises |= !low && high;
            falls |= low && !high;
        }
        if (rises && falls)
            return Unateness::non_unate;
        return rises ? Unateness::positive : falls ? Unateness::negative : Unateness::independent;
    }

    std::string Function::to_string() const
    {
        const std::function<std::string(int, int)> text = [&](int i, int parent) -> std::string
        {
            const Node &n = nodes_[i];
            std::string out;
            switch (n.op)
            {
            case Op::zero: return "0";
            case Op::one: return "1";
            case Op::var:
            {
                const std::string &name = variables_[n.a];
                return plain_name(name) ? name : std::format("\"{}\"", name);
            }
            case Op::not_: out = "!" + text(n.a, precedence(Op::not_)); break;
            case Op::and_: out = text(n.a, 2) + " & " + text(n.b, 2); break;
            case Op::or_: out = text(n.a, 1) + " | " + text(n.b, 1); break;
            case Op::xor_: out = text(n.a, 3) + " ^ " + text(n.b, 3); break;
            }
            return precedence(n.op) < parent ? "(" + out + ")" : out;
        };
        return text(root_, 0);
    }

    Function Function::rename(const std::function<std::string(const std::string &)> &name) const
    {
        Function out;
        std::vector<int> map(nodes_.size());
        std::map<std::tuple<Op, int, int>, int> index;
        auto add = [&](Node n)
        {
            const bool commutative = n.op == Op::and_ || n.op == Op::or_ || n.op == Op::xor_;
            const auto key = commutative ? std::make_tuple(n.op, std::min(n.a, n.b), std::max(n.a, n.b)) : std::make_tuple(n.op, n.a, n.b);
            if (auto it = index.find(key); it != index.end())
                return it->second;
            out.nodes_.push_back(n);
            const int i = static_cast<int>(out.nodes_.size()) - 1;
            index[key] = i;
            return i;
        };
        for (std::size_t i = 0; i < nodes_.size(); ++i)
        {
            Node n = nodes_[i];
            if (n.op == Op::var)
            {
                const std::string renamed = name(variables_[n.a]);
                int v = out.variable(renamed);
                if (v < 0)
                {
                    out.variables_.push_back(renamed);
                    v = static_cast<int>(out.variables_.size()) - 1;
                }
                n.a = v;
            }
            else
            {
                if (n.a >= 0)
                    n.a = map[n.a];
                if (n.b >= 0)
                    n.b = map[n.b];
            }
            map[i] = add(n);
        }
        out.root_ = map[root_];
        return out;
    }

    std::optional<TruthTable> TruthTable::of(const Function &function)
    {
        if (function.variables().size() > Function::max_enumerated)
            return std::nullopt;
        TruthTable table;
        table.variables = function.variables();
        const std::uint64_t rows = table.rows();
        table.words.assign((rows + 63) / 64, 0);
        for (std::uint64_t row = 0; row < rows; ++row)
            if (function.evaluate(row))
                table.words[row >> 6] |= std::uint64_t(1) << (row & 63);
        return table;
    }
}
