#include "spice/circuit.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace sta::spice
{
    namespace
    {
        // Some simulators cut or refuse long lines.
        constexpr std::size_t line_length = 100;

        // A statement, continued with + where it is long.
        std::string statement(std::span<const std::string> words)
        {
            std::string out;
            std::size_t length = 0;
            for (const std::string &word : words)
            {
                if (length > 0 && length + 1 + word.size() > line_length)
                {
                    out += "\n+";
                    length = 1;
                }
                out += (length > 0 ? " " : "") + word;
                length += word.size() + 1;
            }
            return out + "\n";
        }

        std::string lower(std::string_view text)
        {
            std::string out(text);
            for (char &c : out)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return out;
        }
    }

    std::string number(double value) { return std::format("{:.9g}", value); }

    std::optional<std::string> with_parameter(std::string_view text, std::string_view name, double value)
    {
        const std::string line = std::format(".param {}=", name);
        const std::size_t at = text.find(line);
        if (at == std::string_view::npos)
            return std::nullopt;
        const std::size_t end = std::min(text.find('\n', at), text.size());
        return std::format("{}{}{}{}", text.substr(0, at), line, number(value), text.substr(end));
    }

    std::string Circuit::name(std::string_view wanted)
    {
        std::string base(wanted);
        for (char &c : base)
            if (!std::isalnum(static_cast<unsigned char>(c)))
                c = '_';
        if (base.empty())
            base = "_";
        std::string out = base;
        for (int i = 2; !taken_.insert(lower(out)).second; ++i)
            out = std::format("{}_{}", base, i);
        return out;
    }

    std::string Circuit::supply(std::string_view net, double volts)
    {
        const auto [at, added] = supplies_.try_emplace({std::string(net), volts});
        if (added)
        {
            at->second = name(net);
            supply_text_ += std::format(".param v_{0}={1}\nV_{0} {0} 0 'v_{0}'\n", at->second, number(volts));
        }
        return at->second;
    }

    void Circuit::comment(std::string_view text)
    {
        body_ += "* ";
        for (const char c : text)
            body_ += c == '\n' || c == '\r' ? ' ' : c;
        body_ += '\n';
    }

    void Circuit::resistor(const std::string &a, const std::string &b, double ohms)
    {
        body_ += std::format("R{} {} {} {}\n", ++elements_, a, b, number(ohms));
    }

    void Circuit::capacitor(const std::string &node, double farads)
    {
        if (farads > 0)
            body_ += std::format("C{} {} 0 {}\n", ++elements_, node, number(farads));
    }

    void Circuit::coupling(const std::string &a, const std::string &b, double farads)
    {
        if (farads > 0)
            body_ += std::format("C{} {} {} {}\n", ++elements_, a, b, number(farads));
    }

    void Circuit::difference(const std::string &node, const std::string &plus, const std::string &minus)
    {
        body_ += std::format("E{} {} 0 {} {} 1\n", ++elements_, node, plus, minus);
    }

    void Circuit::cell(std::string_view name, const Subckt &subckt, std::span<const std::string> nodes)
    {
        std::vector<std::string> words{"X" + this->name(name)};
        words.insert(words.end(), nodes.begin(), nodes.end());
        words.push_back(subckt.name);
        body_ += statement(words);
    }

    void Circuit::source(const std::string &node, std::span<const std::pair<double, double>> points) { source(node, points, {}, {}, 1); }

    void Circuit::source(const std::string &node, std::span<const std::pair<double, double>> points, std::span<const std::pair<double, double>> moving, const std::string &parameter,
                         int sign)
    {
        std::vector<std::string> words{"V_" + node, node, "0", "PWL("};
        for (const auto &[time, volts] : points)
            words.push_back(number(time) + " " + number(volts));
        for (const auto &[time, volts] : moving)
            words.push_back(std::format("'{}{}{}' {}", number(time), sign < 0 ? '-' : '+', parameter, number(volts)));
        words.push_back(")");
        body_ += statement(words);
    }

    void Circuit::parameter(const std::string &name, double value) { supply_text_ += std::format(".param {}={}\n", name, number(value)); }

    void Circuit::measure(const std::string &name, const Crossing &from, const Crossing &to, double start)
    {
        saved_.insert(from.node);
        saved_.insert(to.node);
        const auto at = [&](const Crossing &c)
        {
            return std::format("v({}) VAL={} TD={} {}={}", c.node, c.parameter.empty() ? number(c.volts) : "'" + c.parameter + "'", number(start), c.rise ? "RISE" : "FALL",
                               c.last ? "LAST" : "1");
        };
        measures_ += std::format(".meas tran {} TRIG {}\n+ TARG {}\n", name, at(from), at(to));
    }

    void Circuit::voltage(const std::string &name, const std::string &node, double time)
    {
        saved_.insert(node);
        measures_ += std::format(".meas tran {} FIND v({}) AT={}\n", name, node, number(time));
    }

    void Circuit::extreme(const std::string &name, const std::string &node, bool most, double from, double to)
    {
        saved_.insert(node);
        measures_ += std::format(".meas tran {} {} v({}) FROM={} TO={}\n", name, most ? "MAX" : "MIN", node, number(from), number(to));
    }

    std::string Circuit::text(std::span<const std::string> title, double stop) const
    {
        std::string out;
        if (setup_.data.simulator == le::StaSpiceSimulator::SPECTRE)
            out += "simulator lang=spice\n";
        for (const std::string &line : title)
            out += "* " + line + "\n";
        for (const ModelFile &model : setup_.models)
            out += model.section ? std::format(".lib '{}' {}\n", model.file, *model.section) : std::format(".include '{}'\n", model.file);
        for (const std::string &file : setup_.cell_netlists)
            out += std::format(".include '{}'\n", file);
        // Xyce skips a .temp line with a warning, and simulates at 27 degrees.
        out += std::format("{}{}\n", setup_.data.simulator == le::StaSpiceSimulator::XYCE ? ".options device temp=" : ".temp ", number(setup_.temperature));
        for (const std::string &option : setup_.data.options)
            out += option + "\n";
        out += "\n" + supply_text_ + "\n" + body_ + "\n";
        out += std::format(".tran {} {}\n", number(setup_.data.step), number(stop));
        // Else ngspice keeps every node inside the cells at every step.
        if (setup_.data.simulator == le::StaSpiceSimulator::NGSPICE && !saved_.empty())
        {
            std::vector<std::string> words{".save"};
            for (const std::string &node : saved_)
                words.push_back("v(" + node + ")");
            out += statement(words);
        }
        return out + measures_ + ".end\n";
    }
}
