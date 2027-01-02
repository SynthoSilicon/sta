#include "spice/cell_netlists.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <utility>

namespace sta::spice
{
    namespace
    {
        std::string lower(std::string_view text)
        {
            std::string out(text);
            std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }
        bool is_space(char c) { return c == ' ' || c == '\t' || c == '\r'; }

        // A line without the comment at its end: from a ; or from a $ after a
        // space (names may have one).
        std::string_view without_comment(std::string_view line)
        {
            char quote = 0;
            for (std::size_t i = 0; i < line.size(); ++i)
            {
                const char c = line[i];
                if (quote)
                    quote = c == quote ? 0 : quote;
                else if (c == '\'' || c == '"')
                    quote = c;
                else if (c == ';' || (c == '$' && (i == 0 || is_space(line[i - 1]))))
                    return line.substr(0, i);
            }
            return line;
        }

        std::vector<std::string> words(std::string_view line)
        {
            std::vector<std::string> out;
            for (std::size_t i = 0; i < line.size();)
            {
                if (is_space(line[i]))
                {
                    ++i;
                    continue;
                }
                if (const char quote = line[i]; quote == '\'' || quote == '"')
                {
                    const std::size_t end = std::min(line.find(quote, i + 1), line.size());
                    out.emplace_back(line.substr(i + 1, end - i - 1));
                    i = end + 1;
                    continue;
                }
                std::size_t end = i;
                while (end < line.size() && !is_space(line[end]))
                    ++end;
                out.emplace_back(line.substr(i, end - i));
                i = end;
            }
            return out;
        }

        // A .subckt line's ports: the words after its name, up to its parameters
        // (`w=1`, `w = 1`, `params:`).
        std::vector<std::string> ports_of(const std::vector<std::string> &line)
        {
            std::vector<std::string> out;
            for (std::size_t i = 2; i < line.size(); ++i)
            {
                if (line[i].starts_with('='))
                {
                    if (!out.empty())
                        out.pop_back();
                    break;
                }
                if (line[i].contains('=') || lower(line[i]) == "params:")
                    break;
                out.push_back(line[i]);
            }
            return out;
        }

        bool same_ports(const std::vector<std::string> &a, const std::vector<std::string> &b)
        {
            return std::ranges::equal(a, b, [](const std::string &x, const std::string &y) { return lower(x) == lower(y); });
        }
    }

    class NetlistReader
    {
    public:
        CellNetlists out;

        Result<void> file(const std::string &path)
        {
            std::error_code error;
            std::string real = std::filesystem::weakly_canonical(path, error).string();
            if (error)
                real = path;
            if (std::ranges::find(open_, real) != open_.end())
                return fail("STA-SPC-004", std::format("{} includes itself", path));
            std::ifstream in(path, std::ios::binary);
            if (!in || std::filesystem::is_directory(path, error))
                return fail("STA-SPC-004", std::format("can't read the netlist {}{}", path, where_.empty() ? "" : ", included at " + where_));
            const std::string text{std::istreambuf_iterator<char>(in), {}};
            open_.push_back(real);
            auto done = parse(text, path);
            open_.pop_back();
            return done;
        }

        Result<void> parse(std::string_view text, const std::string &path)
        {
            // The .subckts that are open here, outermost first.
            std::vector<Subckt> open;
            std::string line; // with its continuations
            int number = 0, start = 0;
            const auto statement = [&]() -> Result<void>
            {
                std::vector<std::string> w = words(line);
                line.clear();
                if (w.empty())
                    return {};
                const std::string first = lower(w[0]);
                if (first == ".subckt" || first == ".macro")
                {
                    if (w.size() < 2)
                        return fail("STA-SPC-005", std::format("{}:{}: {} without a name", path, start, w[0]));
                    open.push_back({w[1], ports_of(w), path, start});
                }
                else if (first == ".ends" || first == ".eom")
                {
                    if (open.empty())
                        return fail("STA-SPC-005", std::format("{}:{}: {} without a .subckt", path, start, w[0]));
                    Subckt done = std::move(open.back());
                    open.pop_back();
                    if (open.empty())
                        return add(std::move(done));
                }
                else if ((first == ".include" || first == ".inc") && open.empty())
                {
                    if (w.size() < 2)
                        return fail("STA-SPC-005", std::format("{}:{}: {} without a file", path, start, w[0]));
                    const std::string before = std::exchange(where_, std::format("{}:{}", path, start));
                    auto read = file((std::filesystem::path(path).parent_path() / w[1]).string());
                    where_ = before;
                    return read;
                }
                return {};
            };
            while (!text.empty())
            {
                const std::size_t end = text.find('\n');
                std::string_view raw = text.substr(0, end);
                text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
                ++number;
                while (!raw.empty() && is_space(raw.front()))
                    raw.remove_prefix(1);
                // Comments and empty lines may stand between a line and its
                // continuation.
                if (raw.empty() || raw.front() == '*')
                    continue;
                raw = without_comment(raw);
                if (raw.empty())
                    continue;
                if (raw.front() == '+')
                {
                    line += ' ';
                    line += raw.substr(1);
                    continue;
                }
                if (auto done = statement(); !done)
                    return done;
                // Only these matter: a cell's transistors aren't kept.
                if (raw.front() == '.')
                    line = raw;
                start = number;
            }
            if (auto done = statement(); !done)
                return done;
            if (!open.empty())
                return fail("STA-SPC-005", std::format("{}:{}: .subckt {} has no .ends", path, open.back().line, open.back().name));
            return {};
        }

    private:
        std::vector<std::string> open_; // files being read
        std::string where_;             // the .include being followed

        Result<void> add(Subckt subckt)
        {
            const auto [found, added] = out.by_name_.try_emplace(lower(subckt.name), out.subckts_.size());
            if (added)
            {
                out.subckts_.push_back(std::move(subckt));
                return {};
            }
            const Subckt &first = out.subckts_[found->second];
            if (!same_ports(first.ports, subckt.ports))
                return fail("STA-SPC-005", std::format("{}:{}: .subckt {} has other ports than at {}:{}", subckt.file, subckt.line, subckt.name, first.file, first.line));
            return {};
        }
    };

    Result<CellNetlists> CellNetlists::read(std::span<const std::string> files)
    {
        NetlistReader reader;
        for (const std::string &file : files)
            if (auto done = reader.file(file); !done)
                return std::unexpected(done.error());
        return std::move(reader.out);
    }

    Result<CellNetlists> CellNetlists::parse(std::string_view text, const std::string &file)
    {
        NetlistReader reader;
        if (auto done = reader.parse(text, file); !done)
            return std::unexpected(done.error());
        return std::move(reader.out);
    }

    const Subckt *CellNetlists::find(std::string_view name) const
    {
        const auto found = by_name_.find(lower(name));
        return found == by_name_.end() ? nullptr : &subckts_[found->second];
    }

    Result<std::vector<CellPort>> match_ports(const le::liberty::CompiledCell &cell, const Subckt &subckt, const Setup &setup)
    {
        const auto bad = [&](const std::string &text)
        { return fail("STA-SPC-006", std::format("cell {} and its .subckt at {}:{} don't match: {}", cell.name, subckt.file, subckt.line, text)); };

        // The cell's pins by their port's name, in lower case.
        std::unordered_map<std::string, CellPort> by_port;
        const auto map = setup.pin_maps.find(cell.name);
        std::map<std::string, bool> mapped; // by pin: used
        if (map != setup.pin_maps.end())
            for (const auto &[pin, port] : map->second)
                mapped[pin] = false;
        std::string clash;
        const auto add = [&](const std::string &pin, CellPort port)
        {
            std::string name = pin;
            if (const auto found = mapped.find(pin); found != mapped.end())
            {
                found->second = true;
                name = map->second.at(pin);
            }
            if (!by_port.try_emplace(lower(name), std::move(port)).second && clash.empty())
                clash = name;
        };
        for (std::size_t i = 0; i < cell.pins.size(); ++i)
            if (cell.pins[i].direction != le::LibertyPinDirection::INTERNAL)
                add(cell.pins[i].name, {CellPort::Kind::pin, static_cast<int>(i), {}});
        for (std::size_t i = 0; i < cell.pg_pins.size(); ++i)
            add(cell.pg_pins[i].name, {CellPort::Kind::pg_pin, static_cast<int>(i), {}});
        if (!clash.empty())
            return bad(std::format("two of its pins are port {}", clash));
        for (const auto &[pin, used] : mapped)
            if (!used)
                return bad(std::format("the setup maps pin {}, which the cell doesn't have", pin));

        std::vector<CellPort> out;
        for (const std::string &port : subckt.ports)
        {
            if (const auto found = by_port.find(lower(port)); found != by_port.end())
            {
                out.push_back(std::move(found->second));
                by_port.erase(found);
                continue;
            }
            const auto supply = std::ranges::find_if(setup.supply_nodes, [&](const auto &s) { return lower(s.second) == lower(port); });
            if (supply == setup.supply_nodes.end())
                return bad(std::format("port {} is no pin of the cell or is there twice (map it with create_sta_spice_pin_map, or create_sta_spice_supply for a supply)", port));
            const auto other = std::ranges::find_if(std::next(supply), setup.supply_nodes.end(), [&](const auto &s) { return lower(s.second) == lower(port); });
            if (other != setup.supply_nodes.end())
                return bad(std::format("port {} is the node of both supply {} and {}", port, supply->first, other->first));
            out.push_back({CellPort::Kind::supply, -1, supply->first});
        }
        // In the cell's order, so that the message is the same each time.
        for (const auto &pin : cell.pins)
            for (const auto &[port, left] : by_port)
                if (left.kind == CellPort::Kind::pin && cell.pins[static_cast<std::size_t>(left.index)].name == pin.name)
                    return bad(std::format("no port is pin {}", pin.name));
        return out;
    }
}
