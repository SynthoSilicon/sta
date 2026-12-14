#include "util/units.hpp"

#include <cctype>
#include <charconv>
#include <cmath>
#include <format>

namespace sta::util
{
    namespace
    {
        struct Prefix
        {
            char letter;
            double scale;
        };
        // Case matters: m is milli, M mega.
        constexpr Prefix prefixes[] = {{'a', 1e-18}, {'f', 1e-15}, {'p', 1e-12}, {'n', 1e-9}, {'u', 1e-6},
                                       {'m', 1e-3},  {'k', 1e3},   {'K', 1e3},   {'M', 1e6},  {'G', 1e9}};

        bool iequals(std::string_view a, std::string_view b)
        {
            if (a.size() != b.size())
                return false;
            for (std::size_t i = 0; i < a.size(); ++i)
                if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
                    return false;
            return true;
        }

        bool matches_symbol(std::string_view symbol, Quantity quantity)
        {
            if (quantity == Quantity::resistance)
                return iequals(symbol, "ohm") || symbol == "Ω";
            return iequals(symbol, si_symbol(quantity));
        }

        bool close(double a, double b) { return std::fabs(a - b) <= 1e-9 * std::fabs(b); }
    }

    std::string_view si_symbol(Quantity quantity)
    {
        switch (quantity)
        {
        case Quantity::time: return "s";
        case Quantity::capacitance: return "F";
        case Quantity::resistance: return "ohm";
        case Quantity::voltage: return "V";
        case Quantity::current: return "A";
        case Quantity::power: return "W";
        }
        return "";
    }

    Result<double> parse_unit(std::string_view text, Quantity quantity)
    {
        const auto bad = [&] { return fail("STA-API-001", std::format("'{}' is not a {} unit", text, si_symbol(quantity))); };
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
            text.remove_prefix(1);
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
            text.remove_suffix(1);

        double number = 1.0;
        const char *begin = text.data();
        const char *end = text.data() + text.size();
        if (begin != end && (std::isdigit(static_cast<unsigned char>(*begin)) || *begin == '.'))
        {
            const auto [next, ec] = std::from_chars(begin, end, number);
            if (ec != std::errc() || number <= 0)
                return bad();
            begin = next;
        }
        std::string_view unit(begin, static_cast<std::size_t>(end - begin));
        while (!unit.empty() && unit.front() == ' ')
            unit.remove_prefix(1);
        if (matches_symbol(unit, quantity))
            return number;
        for (const Prefix &prefix : prefixes)
            if (!unit.empty() && unit.front() == prefix.letter && matches_symbol(unit.substr(1), quantity))
                return number * prefix.scale;
        return bad();
    }

    std::string format_unit(double scale, Quantity quantity)
    {
        const std::string_view symbol = quantity == Quantity::capacitance ? "F" : si_symbol(quantity);
        if (close(scale, 1.0))
            return std::string(symbol);
        for (const Prefix &prefix : prefixes)
        {
            if (prefix.letter == 'K')
                continue;
            if (close(scale, prefix.scale))
                return std::format("{}{}", prefix.letter, symbol);
        }
        // A multiple of a prefix (10ps, 100fF).
        for (const Prefix &prefix : prefixes)
        {
            if (prefix.letter == 'K')
                continue;
            const double count = scale / prefix.scale;
            if (count >= 1 && count < 1000 && close(count, std::round(count)))
                return std::format("{}{}{}", std::llround(count), prefix.letter, symbol);
        }
        return std::format("{:g}{}", scale, symbol);
    }

    UserUnits::UserUnits() : scales_{1e-9, 1e-12, 1e3, 1.0, 1e-3, 1e-3} {}
}
