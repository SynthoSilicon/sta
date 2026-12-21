#include "parasitics/spef.hpp"

#include <le/parasitics.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>

namespace sta::parasitics::spef
{
    namespace
    {
        struct Token
        {
            std::string_view text;
            std::size_t line = 0;
            bool quoted = false;
        };

        // Whitespace-separated tokens; `//` and `/* */` comments; `"..."`
        // strings. A backslash makes the next character part of the token.
        Result<std::vector<Token>> tokenize(std::string_view text, std::size_t line, std::string_view source)
        {
            std::vector<Token> out;
            std::size_t i = 0;
            const std::size_t n = text.size();
            while (i < n)
            {
                const char c = text[i];
                if (c == '\n')
                {
                    ++line;
                    ++i;
                }
                else if (std::isspace(static_cast<unsigned char>(c)))
                    ++i;
                else if (c == '/' && i + 1 < n && text[i + 1] == '/')
                {
                    while (i < n && text[i] != '\n')
                        ++i;
                }
                else if (c == '/' && i + 1 < n && text[i + 1] == '*')
                {
                    const std::size_t start = line;
                    i += 2;
                    while (i + 1 < n && !(text[i] == '*' && text[i + 1] == '/'))
                        line += text[i++] == '\n';
                    if (i + 1 >= n)
                        return fail("STA-PAR-004", std::format("{}:{}: a comment isn't closed", source, start));
                    i += 2;
                }
                else if (c == '"')
                {
                    const std::size_t start = ++i;
                    while (i < n && text[i] != '"' && text[i] != '\n')
                        ++i;
                    if (i >= n || text[i] != '"')
                        return fail("STA-PAR-004", std::format("{}:{}: a string isn't closed", source, line));
                    out.push_back({text.substr(start, i - start), line, true});
                    ++i;
                }
                else
                {
                    const std::size_t start = i;
                    while (i < n && !std::isspace(static_cast<unsigned char>(text[i])))
                        i += text[i] == '\\' && i + 1 < n ? 2 : 1;
                    out.push_back({text.substr(start, i - start), line, false});
                }
            }
            return out;
        }

        bool is_keyword(const Token &t) { return !t.quoted && t.text.size() > 1 && t.text[0] == '*' && std::isalpha(static_cast<unsigned char>(t.text[1])); }

        std::optional<double> number(std::string_view s)
        {
            double v = 0;
            auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), v);
            if (ec != std::errc() || end != s.data() + s.size() || !std::isfinite(v))
                return std::nullopt;
            return v;
        }

        // A value: a number, or a min:typ:max triplet (the typical is used).
        std::optional<double> value(std::string_view s)
        {
            const std::size_t a = s.find(':');
            if (a == std::string_view::npos)
                return number(s);
            const std::size_t b = s.find(':', a + 1);
            if (b == std::string_view::npos || s.find(':', b + 1) != std::string_view::npos)
                return std::nullopt;
            if (!number(s.substr(0, a)) || !number(s.substr(b + 1)))
                return std::nullopt;
            return number(s.substr(a + 1, b - a - 1));
        }

        std::string upper(std::string_view s)
        {
            std::string out(s);
            for (char &c : out)
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            return out;
        }

        class Reader
        {
        public:
            Reader(const std::vector<Token> &tokens, std::string_view source, std::size_t end_line)
                : tokens_(tokens), source_(source), end_line_(end_line)
            {
            }

            bool done() const { return at_ >= tokens_.size(); }
            const Token *peek(std::size_t ahead = 0) const { return at_ + ahead < tokens_.size() ? &tokens_[at_ + ahead] : nullptr; }
            std::size_t line() const { return done() ? end_line_ : tokens_[at_].line; }

            Result<Token> take(std::string_view what)
            {
                if (done())
                    return error(std::format("expected {} before the end of the file", what));
                return tokens_[at_++];
            }
            Result<double> take_value(std::string_view what)
            {
                auto t = take(what);
                if (!t)
                    return std::unexpected(t.error());
                auto v = value(t->text);
                if (!v)
                    return error_at(t->line, std::format("expected {}, found '{}'", what, t->text));
                return *v;
            }
            Result<double> take_number(std::string_view what)
            {
                auto t = take(what);
                if (!t)
                    return std::unexpected(t.error());
                auto v = number(t->text);
                if (!v)
                    return error_at(t->line, std::format("expected {}, found '{}'", what, t->text));
                return *v;
            }
            sta::Error error_value(std::size_t line, std::string text) const
            {
                return {"STA-PAR-004", std::format("{}:{}: {}", source_, line, text)};
            }
            std::unexpected<sta::Error> error(std::string text) const { return std::unexpected(error_value(line(), std::move(text))); }
            std::unexpected<sta::Error> error_at(std::size_t line, std::string text) const
            {
                return std::unexpected(error_value(line, std::move(text)));
            }

        private:
            const std::vector<Token> &tokens_;
            std::string_view source_;
            std::size_t end_line_;
            std::size_t at_ = 0;
        };

        using NameMap = std::unordered_map<std::string, std::string>;

        // `*12`, `*12:3`, `*12/u1`: a name-map index and what follows it.
        std::string expand(std::string_view name, const NameMap &map)
        {
            if (name.size() < 2 || name[0] != '*' || !std::isdigit(static_cast<unsigned char>(name[1])))
                return std::string(name);
            std::size_t end = 1;
            while (end < name.size() && std::isdigit(static_cast<unsigned char>(name[end])))
                ++end;
            auto it = map.find(std::string(name.substr(1, end - 1)));
            if (it == map.end())
                return std::string(name);
            return it->second + std::string(name.substr(end));
        }

        Result<double> unit(Reader &r, std::string_view keyword, std::initializer_list<std::pair<std::string_view, double>> units)
        {
            auto scale = r.take_number(std::format("a {} multiplier", keyword));
            if (!scale)
                return std::unexpected(scale.error());
            auto name = r.take(std::format("a {} unit", keyword));
            if (!name)
                return std::unexpected(name.error());
            const std::string u = upper(name->text);
            for (const auto &[n, si] : units)
                if (u == n)
                    return *scale * si;
            return std::unexpected(sta::Error{"STA-PAR-005", r.error_value(name->line, std::format("{} '{}' isn't a unit SPEF has", keyword, name->text)).text});
        }

        // Skips a section's entries up to the next keyword not in `inner`.
        void skip_section(Reader &r, std::initializer_list<std::string_view> inner = {})
        {
            while (const Token *t = r.peek())
            {
                if (is_keyword(*t) && std::ranges::find(inner, t->text) == inner.end())
                    return;
                (void)r.take("");
            }
        }

        Result<void> parse_header(Reader &r, File &file, NameMap &names)
        {
            while (!r.done())
            {
                auto t = r.take("a header keyword");
                const std::string_view k = t->text;
                if (!is_keyword(*t))
                    return r.error_at(t->line, std::format("expected a header keyword, found '{}'", k));
                auto one = [&](std::string_view what) -> Result<std::string_view>
                {
                    auto v = r.take(what);
                    if (!v)
                        return std::unexpected(v.error());
                    return v->text;
                };
                if (k == "*SPEF" || k == "*DATE" || k == "*VENDOR" || k == "*PROGRAM" || k == "*VERSION")
                {
                    if (auto v = one("a string"); !v)
                        return std::unexpected(v.error());
                }
                else if (k == "*DESIGN")
                {
                    auto v = one("the design name");
                    if (!v)
                        return std::unexpected(v.error());
                    file.design = std::string(*v);
                }
                else if (k == "*DESIGN_FLOW")
                    skip_section(r);
                else if (k == "*DIVIDER" || k == "*DELIMITER")
                {
                    auto v = one("a character");
                    if (!v)
                        return std::unexpected(v.error());
                    if (v->size() != 1)
                        return r.error_at(t->line, std::format("{} must be one character, not '{}'", k, *v));
                    (k == "*DIVIDER" ? file.divider : file.delimiter) = (*v)[0];
                }
                else if (k == "*BUS_DELIMITER")
                {
                    auto open = one("a bus delimiter");
                    if (!open)
                        return std::unexpected(open.error());
                    if (open->size() != 1)
                        return r.error_at(t->line, "*BUS_DELIMITER takes one or two characters");
                    file.bus_open = (*open)[0];
                    file.bus_close = file.bus_open;
                    if (const Token *close = r.peek(); close && !is_keyword(*close) && close->text.size() == 1)
                        file.bus_close = r.take("")->text[0];
                }
                else if (k == "*T_UNIT")
                {
                    auto v = unit(r, k, {{"S", 1.0}, {"MS", 1e-3}, {"US", 1e-6}, {"NS", 1e-9}, {"PS", 1e-12}, {"FS", 1e-15}});
                    if (!v)
                        return std::unexpected(v.error());
                    file.t_unit = *v;
                }
                else if (k == "*C_UNIT")
                {
                    auto v = unit(r, k, {{"F", 1.0}, {"MF", 1e-3}, {"UF", 1e-6}, {"NF", 1e-9}, {"PF", 1e-12}, {"FF", 1e-15}});
                    if (!v)
                        return std::unexpected(v.error());
                    file.c_unit = *v;
                }
                else if (k == "*R_UNIT")
                {
                    auto v = unit(r, k, {{"OHM", 1.0}, {"KOHM", 1e3}, {"MOHM", 1e6}});
                    if (!v)
                        return std::unexpected(v.error());
                    file.r_unit = *v;
                }
                else if (k == "*L_UNIT")
                {
                    auto v = unit(r, k, {{"HENRY", 1.0}, {"MH", 1e-3}, {"UH", 1e-6}, {"NH", 1e-9}});
                    if (!v)
                        return std::unexpected(v.error());
                    file.l_unit = *v;
                }
                else if (k == "*NAME_MAP")
                {
                    while (const Token *index = r.peek())
                    {
                        if (index->quoted || index->text.size() < 2 || index->text[0] != '*' || !std::isdigit(static_cast<unsigned char>(index->text[1])))
                            break;
                        (void)r.take("");
                        auto name = r.take("a mapped name");
                        if (!name)
                            return std::unexpected(name.error());
                        names[std::string(index->text.substr(1))] = std::string(name->text);
                    }
                }
                else if (k == "*POWER_NETS" || k == "*GROUND_NETS")
                    skip_section(r);
                else if (k == "*PORTS" || k == "*PHYSICAL_PORTS")
                    skip_section(r, {"*C", "*L", "*S", "*D"});
                else if (k == "*DEFINE" || k == "*PDEFINE")
                {
                    ++file.ignored_sections;
                    skip_section(r);
                }
                else
                    return r.error_at(t->line, std::format("'{}' isn't a SPEF header keyword", k));
            }
            return {};
        }

        // *P/*I entries' optional attributes.
        Result<void> conn_attributes(Reader &r, Conn &conn)
        {
            while (const Token *t = r.peek())
            {
                if (t->text == "*C")
                {
                    (void)r.take("");
                    auto x = r.take_number("an x coordinate");
                    if (!x)
                        return std::unexpected(x.error());
                    auto y = r.take_number("a y coordinate");
                    if (!y)
                        return std::unexpected(y.error());
                    conn.xy = std::pair{*x, *y};
                }
                else if (t->text == "*L")
                {
                    (void)r.take("");
                    if (auto v = r.take_value("a load"); !v)
                        return std::unexpected(v.error());
                }
                else if (t->text == "*S")
                {
                    (void)r.take("");
                    if (auto a = r.take_value("a slew"); !a)
                        return std::unexpected(a.error());
                    if (auto b = r.take_value("a slew"); !b)
                        return std::unexpected(b.error());
                }
                else if (t->text == "*D")
                {
                    (void)r.take("");
                    if (auto cell = r.take("a cell"); !cell)
                        return std::unexpected(cell.error());
                }
                else
                    return {};
            }
            return {};
        }

        Result<void> parse_conn(Reader &r, Net &net, const NameMap &names)
        {
            while (const Token *t = r.peek())
            {
                if (t->text == "*P" || t->text == "*I")
                {
                    const bool port = t->text == "*P";
                    (void)r.take("");
                    auto name = r.take("a connection name");
                    if (!name)
                        return std::unexpected(name.error());
                    auto dir = r.take("a direction (I, O or B)");
                    if (!dir)
                        return std::unexpected(dir.error());
                    if (dir->text != "I" && dir->text != "O" && dir->text != "B")
                        return r.error_at(dir->line, std::format("'{}' isn't a direction (I, O or B)", dir->text));
                    Conn conn{expand(name->text, names), port, dir->text[0], std::nullopt, name->line};
                    if (auto attrs = conn_attributes(r, conn); !attrs)
                        return attrs;
                    net.conns.push_back(std::move(conn));
                }
                else if (t->text == "*N")
                {
                    (void)r.take("");
                    auto name = r.take("an internal node name");
                    if (!name)
                        return std::unexpected(name.error());
                    auto c = r.take("*C");
                    if (!c)
                        return std::unexpected(c.error());
                    if (c->text != "*C")
                        return r.error_at(c->line, std::format("expected *C after *N {}", name->text));
                    auto x = r.take_number("an x coordinate");
                    if (!x)
                        return std::unexpected(x.error());
                    auto y = r.take_number("a y coordinate");
                    if (!y)
                        return std::unexpected(y.error());
                    net.node_xy.push_back({expand(name->text, names), {*x, *y}});
                }
                else
                    return {};
            }
            return {};
        }

        // Entries of *CAP, *RES or *INDUC: `id node [node] value`.
        Result<void> parse_elements(Reader &r, Net &net, const NameMap &names, char kind, const File &file)
        {
            while (const Token *t = r.peek())
            {
                if (is_keyword(*t))
                    return {};
                (void)r.take("");
                if (!number(t->text))
                    return r.error_at(t->line, std::format("expected an element number, found '{}'", t->text));
                auto a = r.take("a node name");
                if (!a)
                    return std::unexpected(a.error());
                auto second = r.take("a node name or value");
                if (!second)
                    return std::unexpected(second.error());
                Element e{expand(a->text, names), {}, 0, t->line};
                if (auto v = value(second->text); kind == 'C' && v)
                    e.value = *v;
                else
                {
                    e.b = expand(second->text, names);
                    auto v2 = r.take_value("a value");
                    if (!v2)
                        return std::unexpected(v2.error());
                    e.value = *v2;
                }
                if (e.value < 0)
                    return r.error_at(t->line, std::format("negative value {}", e.value));
                if (kind == 'C')
                {
                    e.value *= file.c_unit;
                    net.caps.push_back(std::move(e));
                }
                else if (kind == 'R')
                {
                    if (e.b.empty())
                        return r.error_at(t->line, "a resistor needs two nodes");
                    e.value *= file.r_unit;
                    net.res.push_back(std::move(e));
                }
                else
                    ++net.inductors;
            }
            return {};
        }

        Result<void> parse_rnet_body(Reader &r, Net &net, const NameMap &names, const File &file)
        {
            while (const Token *t = r.peek())
            {
                if (t->text == "*END")
                    return {};
                (void)r.take("");
                if (t->text == "*CONN")
                {
                    if (auto c = parse_conn(r, net, names); !c)
                        return c;
                }
                else if (t->text == "*DRIVER")
                {
                    auto d = r.take("a driver pin");
                    if (!d)
                        return std::unexpected(d.error());
                    net.driver = expand(d->text, names);
                }
                else if (t->text == "*CELL")
                {
                    if (auto c = r.take("a cell"); !c)
                        return std::unexpected(c.error());
                }
                else if (t->text == "*C2_R1_C1")
                {
                    std::array<double, 3> v{};
                    for (double &x : v)
                    {
                        auto got = r.take_value("a *C2_R1_C1 value");
                        if (!got)
                            return std::unexpected(got.error());
                        x = *got;
                    }
                    net.c2_r1_c1 = std::array<double, 3>{v[0] * file.c_unit, v[1] * file.r_unit, v[2] * file.c_unit};
                }
                else if (t->text == "*LOADS")
                {
                    // Load poles and residues aren't used: skip to its *END.
                    while (const Token *l = r.peek())
                    {
                        (void)r.take("");
                        if (l->text == "*END")
                            break;
                    }
                }
                else
                    return r.error_at(t->line, std::format("'{}' isn't allowed in *R_NET", t->text));
            }
            return {};
        }

        Result<Net> parse_net(std::string_view text, std::size_t line, std::string_view source, const NameMap &names, const File &file,
                              std::size_t &ignored)
        {
            auto tokens = tokenize(text, line, source);
            if (!tokens)
                return std::unexpected(tokens.error());
            std::size_t end_line = line + static_cast<std::size_t>(std::ranges::count(text, '\n'));
            Reader r(*tokens, source, end_line);
            Net net;
            auto head = r.take("*D_NET or *R_NET");
            if (head->text == "*D_PNET" || head->text == "*R_PNET")
            {
                ++ignored;
                return net;
            }
            net.reduced = head->text == "*R_NET";
            net.line = head->line;
            auto name = r.take("a net name");
            if (!name)
                return std::unexpected(name.error());
            net.name = expand(name->text, names);
            auto total = r.take_value("the net's total capacitance");
            if (!total)
                return std::unexpected(total.error());
            net.total = *total * file.c_unit;
            if (const Token *v = r.peek(); v && v->text == "*V")
            {
                (void)r.take("");
                if (auto conf = r.take_value("a routing confidence"); !conf)
                    return std::unexpected(conf.error());
            }
            if (net.reduced)
            {
                if (auto body = parse_rnet_body(r, net, names, file); !body)
                    return std::unexpected(body.error());
            }
            else
                while (const Token *t = r.peek())
                {
                    if (t->text == "*END")
                        break;
                    (void)r.take("");
                    Result<void> section;
                    if (t->text == "*CONN")
                        section = parse_conn(r, net, names);
                    else if (t->text == "*CAP")
                        section = parse_elements(r, net, names, 'C', file);
                    else if (t->text == "*RES")
                        section = parse_elements(r, net, names, 'R', file);
                    else if (t->text == "*INDUC")
                        section = parse_elements(r, net, names, 'L', file);
                    else
                        return r.error_at(t->line, std::format("'{}' isn't allowed in *D_NET", t->text));
                    if (!section)
                        return std::unexpected(section.error());
                }
            auto end = r.take("*END");
            if (!end)
                return std::unexpected(end.error());
            if (end->text != "*END")
                return r.error_at(end->line, std::format("expected *END, found '{}'", end->text));
            if (!r.done())
                return r.error(std::format("'{}' after the net's *END", r.peek()->text));
            return net;
        }

        // Offsets of the lines that start a net section.
        std::vector<std::size_t> net_starts(std::string_view text)
        {
            std::vector<std::size_t> out;
            std::size_t i = 0;
            while (i < text.size())
            {
                std::size_t j = i;
                while (j < text.size() && (text[j] == ' ' || text[j] == '\t'))
                    ++j;
                const std::string_view rest = text.substr(j);
                for (std::string_view k : {"*D_NET", "*R_NET", "*D_PNET", "*R_PNET"})
                    if (rest.starts_with(k) && rest.size() > k.size() && std::isspace(static_cast<unsigned char>(rest[k.size()])))
                    {
                        out.push_back(j);
                        break;
                    }
                const std::size_t nl = text.find('\n', i);
                if (nl == std::string_view::npos)
                    break;
                i = nl + 1;
            }
            return out;
        }

        bool special(char c) { return !(std::isalnum(static_cast<unsigned char>(c)) || c == '_'); }

        // Splits `inst:pin` at the last unescaped delimiter.
        std::optional<std::pair<std::string_view, std::string_view>> split_pin(std::string_view name, char delimiter)
        {
            std::optional<std::size_t> at;
            for (std::size_t i = 0; i < name.size(); ++i)
            {
                if (name[i] == '\\')
                    ++i;
                else if (name[i] == delimiter)
                    at = i;
            }
            if (!at)
                return std::nullopt;
            return std::pair{name.substr(0, *at), name.substr(*at + 1)};
        }
    }

    std::string to_le_name(std::string_view name, const File &file)
    {
        std::string out;
        out.reserve(name.size());
        for (std::size_t i = 0; i < name.size(); ++i)
        {
            char c = name[i];
            if (c == '\\' && i + 1 < name.size())
            {
                out += name[++i];
                continue;
            }
            if (c == file.divider)
                c = '/';
            else if (c == file.bus_open && file.bus_open != '[')
                c = '[';
            else if (c == file.bus_close && file.bus_close != ']')
                c = ']';
            out += c;
        }
        return out;
    }

    Result<File> parse(std::string_view text, std::string_view source, util::Executor *executor)
    {
        File file;
        const std::vector<std::size_t> starts = net_starts(text);
        const std::size_t header_end = starts.empty() ? text.size() : starts.front();
        // The file ends with the last net's section; text after it (*END of
        // a hierarchical block, comments) is checked with the header.
        auto header_tokens = tokenize(text.substr(0, header_end), 1, source);
        if (!header_tokens)
            return std::unexpected(header_tokens.error());
        NameMap names;
        Reader header(*header_tokens, source, 1);
        if (auto h = parse_header(header, file, names); !h)
            return std::unexpected(h.error());
        if (header_tokens->empty() || header_tokens->front().text != "*SPEF")
            return fail("STA-PAR-004", std::format("{}:1: a SPEF file starts with *SPEF", source));

        std::vector<std::size_t> lines(starts.size());
        {
            std::size_t line = 1, at = 0;
            for (std::size_t i = 0; i < starts.size(); ++i)
            {
                line += static_cast<std::size_t>(std::count(text.begin() + static_cast<std::ptrdiff_t>(at), text.begin() + static_cast<std::ptrdiff_t>(starts[i]), '\n'));
                at = starts[i];
                lines[i] = line;
            }
        }
        std::vector<Result<Net>> nets(starts.size(), Net{});
        std::vector<std::size_t> ignored(starts.size(), 0);
        auto parse_range = [&](std::size_t begin, std::size_t end)
        {
            for (std::size_t i = begin; i < end; ++i)
            {
                const std::size_t to = i + 1 < starts.size() ? starts[i + 1] : text.size();
                nets[i] = parse_net(text.substr(starts[i], to - starts[i]), lines[i], source, names, file, ignored[i]);
            }
        };
        if (executor)
            executor->parallel_for(starts.size(), 64, parse_range);
        else
            parse_range(0, starts.size());
        for (std::size_t i = 0; i < nets.size(); ++i)
        {
            if (!nets[i])
                return std::unexpected(nets[i].error());
            file.ignored_sections += ignored[i];
            if (ignored[i])
                continue;
            file.inductors += nets[i]->inductors;
            file.nets.push_back(std::move(*nets[i]));
        }
        return file;
    }

    Result<File> parse_file(const std::string &path, util::Executor *executor)
    {
        std::ifstream in(path, std::ios::binary);
        if (!in)
            return fail("STA-PAR-009", std::format("can't read {}", path));
        std::ostringstream text;
        text << in.rdbuf();
        return parse(text.str(), path, executor);
    }

    namespace
    {
        // A net's connections; an *R_NET without *CONN has its driver.
        std::vector<Conn> conns_of(const Net &net)
        {
            if (net.reduced && net.conns.empty() && !net.driver.empty())
                return {Conn{net.driver, false, 'O', std::nullopt, net.line}};
            return net.conns;
        }

        struct Built
        {
            netlist::Index net = netlist::none;
            le::NetParasiticsData data;
            // Own couplings: (node, other file net, other node, farads).
            std::vector<std::tuple<std::uint32_t, std::size_t, std::uint32_t, double>> couplings;
        };

        std::optional<le::RcCornerId> find_corner(const le::Root &root, std::string_view name)
        {
            for (le::RcCornerId id : root.get_rc_corner_ids())
                if (root.get_rc_corner(id)->name == name)
                    return id;
            return std::nullopt;
        }
    }

    Result<ImportStats> import(le::ext::WriteView &view, const netlist::FlatNetlist &netlist, const File &file, const ImportOptions &options,
                               util::MessageLog *messages)
    {
        ImportStats stats;
        const le::Root &root = view.root();
        const std::string prefix = options.path.empty() ? "" : options.path + "/";
        std::optional<double> dbu_per_um;
        if (auto units = view.units())
            dbu_per_um = static_cast<double>(units->to_dbu(1.0));

        // Each file net's flat net and local node names, first.
        struct Local
        {
            netlist::Index flat = netlist::none;
            std::unordered_map<std::string, std::uint32_t> index;
            std::vector<std::string> names;
        };
        std::vector<Local> locals(file.nets.size());
        std::unordered_map<std::string, std::pair<std::size_t, std::uint32_t>> owner;
        std::vector<std::string> unknown_nets;
        for (std::size_t i = 0; i < file.nets.size(); ++i)
        {
            const Net &net = file.nets[i];
            Local &local = locals[i];
            local.flat = netlist.find_net(prefix + to_le_name(net.name, file));
            if (local.flat == netlist::none)
            {
                unknown_nets.push_back(net.name);
                continue;
            }
            auto add = [&](const std::string &name)
            {
                auto [it, fresh] = local.index.try_emplace(name, static_cast<std::uint32_t>(local.names.size()));
                if (fresh)
                    local.names.push_back(name);
            };
            for (const Conn &c : conns_of(net))
                add(c.name);
            // Internal nodes: named in *RES, ground *CAP and *N, or prefixed by
            // the net's name; sorted by name so a write and read keep them.
            std::set<std::string> internal;
            auto consider = [&](const std::string &name)
            {
                if (!local.index.contains(name))
                    internal.insert(name);
            };
            const std::string own_prefix = net.name + file.delimiter;
            for (const Element &e : net.res)
            {
                consider(e.a);
                consider(e.b);
            }
            for (const Element &e : net.caps)
            {
                if (e.b.empty())
                    consider(e.a);
                else
                {
                    if (e.a.starts_with(own_prefix))
                        consider(e.a);
                    if (e.b.starts_with(own_prefix))
                        consider(e.b);
                }
            }
            for (const auto &[name, xy] : net.node_xy)
                consider(name);
            for (const std::string &name : internal)
                add(name);
            for (const auto &[name, node] : local.index)
                owner.try_emplace(name, i, node);
        }

        std::vector<Built> built(file.nets.size());
        for (std::size_t i = 0; i < file.nets.size(); ++i)
        {
            const Net &net = file.nets[i];
            Local &local = locals[i];
            if (local.flat == netlist::none)
                continue;
            Built &b = built[i];
            b.net = local.flat;
            le::NetParasiticsData &d = b.data;
            d.net = netlist.net_occurrence(local.flat);
            d.source = options.source;
            std::vector<std::uint32_t> pin_index, port_index;
            std::vector<std::optional<std::pair<double, double>>> xy(local.names.size());
            for (const Conn &c : conns_of(net))
            {
                const std::uint32_t node = local.index.at(c.name);
                xy[node] = c.xy;
                if (c.port)
                {
                    const netlist::Index port = options.path.empty() ? netlist.find_port(to_le_name(c.name, file)) : netlist::none;
                    if (port != netlist::none)
                    {
                        d.node_ports.push_back(le::OccurrenceOf<le::PortId>{netlist.pins()[port].port, {}});
                        port_index.push_back(node);
                    }
                    else if (options.path.empty())
                        ++stats.unknown_pins;
                    continue;
                }
                const auto parts = split_pin(c.name, file.delimiter);
                const netlist::Index pin = parts ? netlist.find_pin(prefix + to_le_name(parts->first, file) + "/" + to_le_name(parts->second, file))
                                                 : netlist::none;
                if (pin == netlist::none || netlist.pins()[pin].net != local.flat)
                {
                    ++stats.unknown_pins;
                    continue;
                }
                d.node_pins.push_back(netlist.pin_occurrence(pin));
                pin_index.push_back(node);
            }
            for (const auto &[name, at] : net.node_xy)
                xy[local.index.at(name)] = at;
            d.node_count = static_cast<int>(local.names.size());
            d.node_pin_index = le::SharedArray<unsigned int>(pin_index);
            d.node_port_index = le::SharedArray<unsigned int>(port_index);
            d.node_names = local.names;
            if (dbu_per_um && !xy.empty() && std::ranges::all_of(xy, [](const auto &p) { return p.has_value(); }))
            {
                std::vector<int64_t> xs, ys;
                for (const auto &p : xy)
                {
                    xs.push_back(std::llround(p->first * *dbu_per_um));
                    ys.push_back(std::llround(p->second * *dbu_per_um));
                }
                d.node_x = le::SharedArray<int64_t>(xs);
                d.node_y = le::SharedArray<int64_t>(ys);
            }
            std::vector<unsigned int> ra, rb, cn;
            std::vector<double> ro, cf;
            for (const Element &e : net.res)
            {
                ra.push_back(local.index.at(e.a));
                rb.push_back(local.index.at(e.b));
                ro.push_back(e.value * options.scale_res);
            }
            for (const Element &e : net.caps)
            {
                if (e.b.empty())
                {
                    cn.push_back(local.index.at(e.a));
                    cf.push_back(e.value * options.scale_cap);
                    continue;
                }
                // The local end: a node of this net (else the first).
                const bool a_local = local.index.contains(e.a);
                const std::string &mine = a_local || !local.index.contains(e.b) ? e.a : e.b;
                const std::string &theirs = &mine == &e.a ? e.b : e.a;
                if (!local.index.contains(mine))
                    return fail("STA-PAR-004", std::format("{}:{}: coupling capacitance between {} and {}, neither on net {}",
                                                           options.source, e.line, e.a, e.b, net.name));
                const std::uint32_t node = local.index.at(mine);
                auto other = owner.find(theirs);
                if (other == owner.end() || other->second.first == i)
                {
                    ++stats.grounded_couplings;
                    cn.push_back(node);
                    cf.push_back(e.value * options.scale_coupling);
                    continue;
                }
                b.couplings.emplace_back(node, other->second.first, other->second.second, e.value * options.scale_coupling);
            }
            d.res_a = le::SharedArray<unsigned int>(ra);
            d.res_b = le::SharedArray<unsigned int>(rb);
            d.res_ohms = le::SharedArray<double>(ro);
            d.cap_node = le::SharedArray<unsigned int>(cn);
            d.cap_farads = le::SharedArray<double>(cf);
            if (net.c2_r1_c1)
            {
                d.c2 = (*net.c2_r1_c1)[0] * options.scale_cap;
                d.r = (*net.c2_r1_c1)[1] * options.scale_res;
                d.c1 = (*net.c2_r1_c1)[2] * options.scale_cap;
            }
        }

        // The corner, and what its nets already have.
        std::optional<le::RcCornerId> corner = find_corner(root, options.corner);
        if (!corner)
        {
            auto made = view.create_rc_corner({.name = options.corner});
            if (!made)
                return fail("STA-PAR-004", std::format("can't make RC corner {}: {}", options.corner, made.error()));
            corner = *made;
        }
        stats.corner = *corner;
        std::unordered_map<netlist::Index, le::NetParasiticsId> existing;
        for (le::NetParasiticsId id : root.get_rc_corner_net_parasitics(*corner))
            if (netlist::Index net = netlist.net(root.get_net_parasitics(id)->net); net != netlist::none)
                existing[net] = id;

        std::vector<le::NetParasiticsId> ids(file.nets.size());
        std::vector<le::NetParasiticsData> fresh;
        std::vector<std::size_t> fresh_of;
        for (std::size_t i = 0; i < built.size(); ++i)
        {
            if (built[i].net == netlist::none)
                continue;
            le::NetParasiticsData &d = built[i].data;
            d.rc_corner = *corner;
            if (std::optional<std::string> error = le::edit::check_net_parasitics(view.root(), d))
                return fail("STA-PAR-001", std::format("{}:{}: net {}: {}", options.source, file.nets[i].line, file.nets[i].name, *error));
            if (auto it = existing.find(built[i].net); it != existing.end())
            {
                le::NetParasiticsChanges c;
                c.net = d.net;
                c.source = d.source;
                c.node_count = d.node_count;
                c.node_pins = d.node_pins;
                c.node_pin_index = d.node_pin_index;
                c.node_ports = d.node_ports;
                c.node_port_index = d.node_port_index;
                c.node_x = d.node_x;
                c.node_y = d.node_y;
                c.node_names = d.node_names;
                c.res_a = d.res_a;
                c.res_b = d.res_b;
                c.res_ohms = d.res_ohms;
                c.cap_node = d.cap_node;
                c.cap_farads = d.cap_farads;
                c.cc_node = le::SharedArray<unsigned int>{};
                c.cc_other = std::vector<le::NetParasiticsId>{};
                c.cc_other_node = le::SharedArray<unsigned int>{};
                c.cc_farads = le::SharedArray<double>{};
                if (d.c1)
                {
                    c.c1 = d.c1;
                    c.r = d.r;
                    c.c2 = d.c2;
                }
                else
                {
                    const le::NetParasiticsData *old = root.get_net_parasitics(it->second);
                    c.clear_c1 = old->c1.has_value();
                    c.clear_r = old->r.has_value();
                    c.clear_c2 = old->c2.has_value();
                }
                if (auto updated = view.update_net_parasitics(it->second, std::move(c)); !updated)
                    return fail("STA-PAR-001", std::format("net {}: {}", file.nets[i].name, updated.error()));
                ids[i] = it->second;
                ++stats.replaced;
            }
            else
            {
                fresh.push_back(std::move(d));
                fresh_of.push_back(i);
            }
        }
        if (!fresh.empty())
        {
            auto made = view.create_net_parasitics_batch(std::move(fresh));
            if (!made)
                return fail("STA-PAR-001", made.error());
            for (std::size_t k = 0; k < fresh_of.size(); ++k)
                ids[fresh_of[k]] = (*made)[k];
            stats.created = fresh_of.size();
        }
        // Couplings name other nets' objects, so they go in once all exist.
        for (std::size_t i = 0; i < built.size(); ++i)
        {
            if (built[i].couplings.empty())
                continue;
            std::vector<unsigned int> node, other_node;
            std::vector<le::NetParasiticsId> other;
            std::vector<double> farads;
            std::vector<unsigned int> grounded_node;
            std::vector<double> grounded;
            for (const auto &[n, j, on, f] : built[i].couplings)
            {
                if (!ids[j].valid())
                {
                    ++stats.grounded_couplings;
                    grounded_node.push_back(n);
                    grounded.push_back(f);
                    continue;
                }
                node.push_back(n);
                other.push_back(ids[j]);
                other_node.push_back(on);
                farads.push_back(f);
            }
            le::NetParasiticsChanges c;
            c.cc_node = le::SharedArray<unsigned int>(node);
            c.cc_other = std::move(other);
            c.cc_other_node = le::SharedArray<unsigned int>(other_node);
            c.cc_farads = le::SharedArray<double>(farads);
            if (!grounded.empty())
            {
                const le::NetParasiticsData &d = *root.get_net_parasitics(ids[i]);
                std::vector<unsigned int> cn(d.cap_node.begin(), d.cap_node.end());
                std::vector<double> cf(d.cap_farads.begin(), d.cap_farads.end());
                cn.insert(cn.end(), grounded_node.begin(), grounded_node.end());
                cf.insert(cf.end(), grounded.begin(), grounded.end());
                c.cap_node = le::SharedArray<unsigned int>(cn);
                c.cap_farads = le::SharedArray<double>(cf);
            }
            if (auto updated = view.update_net_parasitics(ids[i], std::move(c)); !updated)
                return fail("STA-PAR-001", std::format("net {}: {}", file.nets[i].name, updated.error()));
        }

        stats.unknown_nets = unknown_nets.size();
        if (messages)
        {
            if (!unknown_nets.empty())
                messages->report("STA-PAR-006", util::Severity::warning,
                                 std::format("{} nets aren't in the linked design and were skipped (the first: {})", unknown_nets.size(),
                                             unknown_nets.front()),
                                 options.source);
            if (stats.unknown_pins)
                messages->report("STA-PAR-007", util::Severity::warning,
                                 std::format("{} connections name pins or ports the design doesn't have on that net; they are plain nodes",
                                             stats.unknown_pins),
                                 options.source);
            if (file.inductors || file.ignored_sections)
                messages->report("STA-PAR-008", util::Severity::warning,
                                 std::format("ignored {} inductors and {} physical-net or hierarchical sections", file.inductors,
                                             file.ignored_sections),
                                 options.source);
            if (stats.grounded_couplings)
                messages->report("STA-PAR-010", util::Severity::warning,
                                 std::format("{} coupling capacitances reach nets not read; they are grounded", stats.grounded_couplings),
                                 options.source);
        }
        return stats;
    }

    namespace
    {
        std::string escape(std::string_view name, bool keep_divider)
        {
            std::string out;
            for (char c : name)
            {
                if (special(c) && !(keep_divider && c == '/') && c != '[' && c != ']')
                    out += '\\';
                out += c;
            }
            return out;
        }

        std::string number_text(double v) { return std::format("{}", v); }

        // The SPEF name of each node of an object.
        std::vector<std::string> node_names(const le::NetParasiticsData &d, const netlist::FlatNetlist &netlist, netlist::Index net,
                                            std::vector<std::vector<std::pair<std::string, char>>> &conns)
        {
            const std::uint32_t n = static_cast<std::uint32_t>(d.node_count);
            conns.assign(n, {});
            for (std::size_t i = 0; i < d.node_pins.size(); ++i)
            {
                const netlist::Index pin = netlist.pin(d.node_pins[i]);
                if (pin == netlist::none)
                    continue;
                const netlist::FlatPin &p = netlist.pins()[pin];
                const std::string full = netlist.pin_name(pin);
                const std::size_t slash = full.rfind('/');
                const std::string name = escape(full.substr(0, slash), true) + ":" + escape(full.substr(slash + 1), false);
                conns[d.node_pin_index[i]].push_back({name, p.drives() && p.loads() ? 'B' : p.drives() ? 'O' : 'I'});
            }
            for (std::size_t i = 0; i < d.node_ports.size(); ++i)
            {
                const netlist::Index pin = netlist.port(d.node_ports[i].id);
                if (pin == netlist::none)
                    continue;
                const netlist::FlatPin &p = netlist.pins()[pin];
                conns[d.node_port_index[i]].push_back({escape(p.name, false), p.drives() && p.loads() ? 'B' : p.drives() ? 'I' : 'O'});
            }
            std::vector<std::string> names(n);
            const std::string base = escape(netlist.nets()[net].name, true);
            for (std::uint32_t k = 0; k < n; ++k)
            {
                if (!conns[k].empty())
                    names[k] = conns[k].front().first;
                else if (k < d.node_names.size() && !d.node_names[k].empty())
                    names[k] = d.node_names[k];
                else
                    names[k] = std::format("{}:{}", base, k + 1);
            }
            return names;
        }
    }

    std::string write(const le::ReadView &view, const netlist::FlatNetlist &netlist, le::RcCornerId corner)
    {
        const le::Root &root = view.root();
        std::optional<double> um_per_dbu;
        if (auto units = view.units())
            um_per_dbu = units->to_um(1);
        std::string out;
        out += "*SPEF \"IEEE 1481-1998\"\n";
        out += std::format("*DESIGN \"{}\"\n", netlist.top_name());
        out += "*DATE \"\"\n*VENDOR \"\"\n*PROGRAM \"sta\"\n*VERSION \"0.1.0\"\n*DESIGN_FLOW \"PIN_CAP NONE\"\n";
        out += "*DIVIDER /\n*DELIMITER :\n*BUS_DELIMITER [ ]\n";
        out += "*T_UNIT 1 NS\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n*L_UNIT 1 HENRY\n";

        std::map<netlist::Index, le::NetParasiticsId> objects;
        for (le::NetParasiticsId id : root.get_rc_corner_net_parasitics(corner))
            if (netlist::Index net = netlist.net(root.get_net_parasitics(id)->net); net != netlist::none)
                objects[net] = id;
        // Every object's node names, for couplings that name other nets' nodes.
        std::unordered_map<std::uint32_t, std::vector<std::string>> names;
        std::unordered_map<std::uint32_t, std::vector<std::vector<std::pair<std::string, char>>>> conns;
        for (const auto &[net, id] : objects)
            names[id.index] = node_names(*root.get_net_parasitics(id), netlist, net, conns[id.index]);

        auto ff = [](double farads) { return number_text(farads * 1e15); };
        for (const auto &[net, id] : objects)
        {
            const le::NetParasiticsData &d = *root.get_net_parasitics(id);
            const auto &n = names[id.index];
            const auto &c = conns[id.index];
            const bool reduced = d.c1 && d.r && d.c2 && d.res_a.empty() && d.cap_node.empty() && d.cc_node.empty();
            double total = 0;
            for (double f : d.cap_farads)
                total += f;
            for (double f : d.cc_farads)
                total += f;
            if (reduced)
                total = *d.c1 + *d.c2;
            out += std::format("\n*{} {} {}\n", reduced ? "R_NET" : "D_NET", escape(netlist.nets()[net].name, true), ff(total));
            out += "*CONN\n";
            std::vector<std::pair<std::uint32_t, std::string>> extra;  // more pins on one node
            for (std::uint32_t k = 0; k < c.size(); ++k)
                for (std::size_t j = 0; j < c[k].size(); ++j)
                {
                    const auto &[name, dir] = c[k][j];
                    const bool port = name.find(':') == std::string::npos;
                    out += std::format("{} {} {}", port ? "*P" : "*I", name, dir);
                    if (um_per_dbu && !d.node_x.empty())
                        out += std::format(" *C {} {}", number_text(d.node_x[k] * *um_per_dbu), number_text(d.node_y[k] * *um_per_dbu));
                    out += "\n";
                    if (j > 0)
                        extra.push_back({k, name});
                }
            if (um_per_dbu && !d.node_x.empty())
                for (std::uint32_t k = 0; k < c.size(); ++k)
                    if (c[k].empty())
                        out += std::format("*N {} *C {} {}\n", n[k], number_text(d.node_x[k] * *um_per_dbu), number_text(d.node_y[k] * *um_per_dbu));
            if (reduced)
            {
                std::string driver;
                for (const auto &node : c)
                    for (const auto &[name, dir] : node)
                        if (driver.empty() && (dir == 'O' || (dir == 'I' && name.find(':') == std::string::npos)))
                            driver = name;
                if (driver.empty() && !n.empty())
                    driver = n.front();
                out += std::format("*DRIVER {}\n*C2_R1_C1 {} {} {}\n", driver, ff(*d.c2), number_text(*d.r), ff(*d.c1));
                out += "*END\n";
                continue;
            }
            std::size_t element = 0;
            if (!d.cap_node.empty() || !d.cc_node.empty())
            {
                out += "*CAP\n";
                for (std::size_t i = 0; i < d.cap_node.size(); ++i)
                    out += std::format("{} {} {}\n", ++element, n[d.cap_node[i]], ff(d.cap_farads[i]));
                for (std::size_t i = 0; i < d.cc_node.size(); ++i)
                {
                    auto other = names.find(d.cc_other[i].index);
                    const std::string other_name = other != names.end() && d.cc_other_node[i] < other->second.size()
                                                       ? other->second[d.cc_other_node[i]]
                                                       : std::format("*unknown:{}", d.cc_other_node[i]);
                    out += std::format("{} {} {} {}\n", ++element, n[d.cc_node[i]], other_name, ff(d.cc_farads[i]));
                }
            }
            if (!d.res_a.empty() || !extra.empty())
            {
                out += "*RES\n";
                element = 0;
                for (std::size_t i = 0; i < d.res_a.size(); ++i)
                    out += std::format("{} {} {} {}\n", ++element, n[d.res_a[i]], n[d.res_b[i]], number_text(d.res_ohms[i]));
                for (const auto &[k, name] : extra)
                    out += std::format("{} {} {} 0\n", ++element, n[k], name);
            }
            out += "*END\n";
        }
        return out;
    }
}
