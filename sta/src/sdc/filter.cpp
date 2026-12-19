#include "sdc/filter.hpp"

#include "util/match.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <format>

namespace sta::sdc
{
    std::string format_attr(const AttrValue &value)
    {
        if (const bool *b = std::get_if<bool>(&value))
            return *b ? "true" : "false";
        if (const double *d = std::get_if<double>(&value))
            return std::format("{}", *d);
        return std::get<std::string>(value);
    }

    enum class Op
    {
        eq,
        ne,
        lt,
        le,
        gt,
        ge,
        match,
        no_match,
    };

    struct Filter::Node
    {
        enum class Kind
        {
            and_,
            or_,
            not_,
            compare,
        } kind = Kind::compare;
        std::vector<std::shared_ptr<const Node>> children;
        std::string attr;
        Op op = Op::eq;
        std::string value;
        std::optional<util::Pattern> pattern;
    };

    namespace
    {
        struct Token
        {
            enum class Kind
            {
                word,
                lparen,
                rparen,
                not_,
                and_,
                or_,
                op,
                end,
            } kind = Kind::end;
            std::string text;
            Op op = Op::eq;
        };

        bool word_char(char c) { return !std::isspace(static_cast<unsigned char>(c)) && std::string_view("()!&|=<>~\"").find(c) == std::string_view::npos; }

        Result<std::vector<Token>> lex(std::string_view text)
        {
            std::vector<Token> out;
            std::size_t i = 0;
            auto error = [&](std::string what) { return fail("STA-SDC-022", std::format("-filter {{{}}}: {}", text, what)); };
            while (i < text.size())
            {
                const char c = text[i];
                const char next = i + 1 < text.size() ? text[i + 1] : '\0';
                if (std::isspace(static_cast<unsigned char>(c)))
                {
                    ++i;
                    continue;
                }
                Token t;
                if (c == '(' || c == ')')
                {
                    t.kind = c == '(' ? Token::Kind::lparen : Token::Kind::rparen;
                    ++i;
                }
                else if (c == '&' && next == '&')
                {
                    t.kind = Token::Kind::and_;
                    i += 2;
                }
                else if (c == '|' && next == '|')
                {
                    t.kind = Token::Kind::or_;
                    i += 2;
                }
                else if (c == '!' && next != '=' && next != '~')
                {
                    t.kind = Token::Kind::not_;
                    ++i;
                }
                else if (std::string_view("=!<>").find(c) != std::string_view::npos)
                {
                    t.kind = Token::Kind::op;
                    if (c == '=' && next == '=')
                        t.op = Op::eq;
                    else if (c == '=' && next == '~')
                        t.op = Op::match;
                    else if (c == '!' && next == '=')
                        t.op = Op::ne;
                    else if (c == '!' && next == '~')
                        t.op = Op::no_match;
                    else if (c == '<')
                        t.op = next == '=' ? Op::le : Op::lt;
                    else if (c == '>')
                        t.op = next == '=' ? Op::ge : Op::gt;
                    else
                        return error(std::format("unexpected '{}'", c));
                    const bool two = next == '=' || (next == '~' && (c == '=' || c == '!'));
                    i += two ? 2 : 1;
                }
                else if (c == '"')
                {
                    const std::size_t close = text.find('"', i + 1);
                    if (close == std::string_view::npos)
                        return error("unterminated quote");
                    t.kind = Token::Kind::word;
                    t.text = std::string(text.substr(i + 1, close - i - 1));
                    i = close + 1;
                }
                else if (word_char(c))
                {
                    const std::size_t start = i;
                    while (i < text.size() && word_char(text[i]))
                        ++i;
                    t.kind = Token::Kind::word;
                    t.text = std::string(text.substr(start, i - start));
                }
                else
                    return error(std::format("unexpected '{}'", c));
                out.push_back(std::move(t));
            }
            out.push_back(Token{});
            return out;
        }

        class Parser
        {
        public:
            Parser(std::string_view text, std::vector<Token> tokens) : text_(text), tokens_(std::move(tokens)) {}

            Result<std::shared_ptr<const Filter::Node>> parse()
            {
                auto expr = parse_or();
                if (!expr)
                    return expr;
                if (peek().kind != Token::Kind::end)
                    return error("unexpected text after the expression");
                return expr;
            }

        private:
            using NodePtr = std::shared_ptr<const Filter::Node>;

            const Token &peek() const { return tokens_[pos_]; }
            const Token &take() { return tokens_[pos_++]; }
            std::unexpected<Error> error(std::string what) const
            {
                return std::unexpected(Error{"STA-SDC-022", std::format("-filter {{{}}}: {}", text_, what)});
            }

            Result<NodePtr> parse_or()
            {
                return parse_binary(Token::Kind::or_, Filter::Node::Kind::or_, [this] { return parse_and(); });
            }
            Result<NodePtr> parse_and()
            {
                return parse_binary(Token::Kind::and_, Filter::Node::Kind::and_, [this] { return parse_term(); });
            }

            template <typename Next>
            Result<NodePtr> parse_binary(Token::Kind token, Filter::Node::Kind kind, Next next)
            {
                auto first = next();
                if (!first)
                    return first;
                if (peek().kind != token)
                    return first;
                auto node = std::make_shared<Filter::Node>();
                node->kind = kind;
                node->children.push_back(*first);
                while (peek().kind == token)
                {
                    take();
                    auto more = next();
                    if (!more)
                        return more;
                    node->children.push_back(*more);
                }
                return NodePtr(node);
            }

            Result<NodePtr> parse_term()
            {
                const Token &t = take();
                if (t.kind == Token::Kind::not_)
                {
                    auto inner = parse_term();
                    if (!inner)
                        return inner;
                    auto node = std::make_shared<Filter::Node>();
                    node->kind = Filter::Node::Kind::not_;
                    node->children.push_back(*inner);
                    return NodePtr(node);
                }
                if (t.kind == Token::Kind::lparen)
                {
                    auto inner = parse_or();
                    if (!inner)
                        return inner;
                    if (take().kind != Token::Kind::rparen)
                        return error("missing ')'");
                    return inner;
                }
                if (t.kind != Token::Kind::word)
                    return error("expected an attribute");
                std::string attr = t.text;
                if (attr.starts_with('@') || attr.starts_with('.'))
                    attr.erase(0, 1);
                if (attr.empty())
                    return error("expected an attribute");
                const Token &op = take();
                if (op.kind != Token::Kind::op)
                    return error(std::format("expected an operator after {}", attr));
                const Token &value = take();
                if (value.kind != Token::Kind::word)
                    return error(std::format("expected a value after {}", attr));
                auto node = std::make_shared<Filter::Node>();
                node->attr = std::move(attr);
                node->op = op.op;
                node->value = value.text;
                if (op.op == Op::match || op.op == Op::no_match)
                {
                    auto pattern = util::Pattern::make(value.text);
                    if (!pattern)
                        return error(pattern.error().text);
                    node->pattern = std::move(*pattern);
                }
                return NodePtr(node);
            }

            std::string_view text_;
            std::vector<Token> tokens_;
            std::size_t pos_ = 0;
        };

        std::optional<double> to_number(std::string_view text)
        {
            double value = 0;
            auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (ec != std::errc() || end != text.data() + text.size())
                return std::nullopt;
            return value;
        }

        std::optional<bool> to_bool(std::string_view text)
        {
            std::string lower(text);
            std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (lower == "true" || lower == "1")
                return true;
            if (lower == "false" || lower == "0")
                return false;
            return std::nullopt;
        }

        Result<bool> compare(const Filter::Node &node, const std::optional<AttrValue> &value)
        {
            if (!value)
                return node.op == Op::ne || node.op == Op::no_match;
            if (node.pattern)
                return node.pattern->matches(format_attr(*value)) == (node.op == Op::match);
            auto bad = [&](std::string_view what) {
                return fail("STA-SDC-022", std::format("-filter: {} {}", node.attr, what));
            };
            if (const bool *b = std::get_if<bool>(&*value))
            {
                const auto rhs = to_bool(node.value);
                if (!rhs)
                    return bad(std::format("is true or false, not '{}'", node.value));
                if (node.op == Op::eq)
                    return *b == *rhs;
                if (node.op == Op::ne)
                    return *b != *rhs;
                return bad("can only be compared with == or !=");
            }
            if (const double *d = std::get_if<double>(&*value))
            {
                const auto rhs = to_number(node.value);
                if (!rhs)
                    return bad(std::format("is a number, not '{}'", node.value));
                switch (node.op)
                {
                case Op::eq:
                    return *d == *rhs;
                case Op::ne:
                    return *d != *rhs;
                case Op::lt:
                    return *d < *rhs;
                case Op::le:
                    return *d <= *rhs;
                case Op::gt:
                    return *d > *rhs;
                case Op::ge:
                    return *d >= *rhs;
                default:
                    return false;
                }
            }
            const std::string &s = std::get<std::string>(*value);
            switch (node.op)
            {
            case Op::eq:
                return s == node.value;
            case Op::ne:
                return s != node.value;
            case Op::lt:
                return s < node.value;
            case Op::le:
                return s <= node.value;
            case Op::gt:
                return s > node.value;
            case Op::ge:
                return s >= node.value;
            default:
                return false;
            }
        }

        Result<bool> evaluate(const Filter::Node &node, const AttrReader &read)
        {
            switch (node.kind)
            {
            case Filter::Node::Kind::and_:
                for (const auto &child : node.children)
                {
                    auto r = evaluate(*child, read);
                    if (!r || !*r)
                        return r;
                }
                return true;
            case Filter::Node::Kind::or_:
                for (const auto &child : node.children)
                {
                    auto r = evaluate(*child, read);
                    if (!r || *r)
                        return r;
                }
                return false;
            case Filter::Node::Kind::not_:
            {
                auto r = evaluate(*node.children.front(), read);
                if (!r)
                    return r;
                return !*r;
            }
            case Filter::Node::Kind::compare:
                break;
            }
            auto value = read(node.attr);
            if (!value)
                return std::unexpected(value.error());
            return compare(node, *value);
        }
    }

    Result<Filter> Filter::parse(std::string_view text)
    {
        auto tokens = lex(text);
        if (!tokens)
            return std::unexpected(tokens.error());
        Parser parser(text, std::move(*tokens));
        auto root = parser.parse();
        if (!root)
            return std::unexpected(root.error());
        Filter filter;
        filter.root_ = std::move(*root);
        return filter;
    }

    Result<bool> Filter::matches(const AttrReader &read) const { return evaluate(*root_, read); }
}
