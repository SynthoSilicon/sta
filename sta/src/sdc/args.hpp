#pragma once
// SDC argument parsing (plan §5.4.2): flags with typed values (abbreviated to
// any unique prefix), positional arguments, required ones, mutually exclusive
// groups and repeatable flags. Values with a unit are in the mode's units
// (set_units) and come back in SI.

#include "util/error.hpp"
#include "util/units.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::sdc
{
    enum class ArgType
    {
        flag,     // no value
        string,
        real,     // a number; with `unit`, in the mode's units
        integer,
        list,     // a Tcl list of words
        objects,  // a Tcl list of object names or tokens (resolved by STA-031)
    };

    struct FlagSpec
    {
        std::string name;  // with its dash: "-period"
        ArgType type = ArgType::flag;
        std::optional<util::Quantity> unit;
        bool required = false;
        bool repeatable = false;
        /// @brief The SDC version that added it ("2.2"); empty for any.
        std::string since;
        /// @brief Not in SDC: a tool extension real files use (COMMANDS.md marks it).
        bool extension = false;
    };

    struct PositionalSpec
    {
        std::string name;
        ArgType type = ArgType::string;
        std::optional<util::Quantity> unit;
        bool required = false;
        /// @brief Takes every remaining word (the last positional only).
        bool rest = false;
    };

    struct ArgSpec
    {
        std::vector<FlagSpec> flags;
        std::vector<PositionalSpec> positionals;
        /// @brief Groups of flags (and positional names) of which at most one may be given.
        std::vector<std::vector<std::string>> exclusive;
    };

    struct ArgValue
    {
        std::string text;
        double number = 0;
        std::int64_t integer = 0;
        std::vector<std::string> list;
    };

    class ParsedArgs
    {
    public:
        bool has(std::string_view name) const;
        /// @brief A flag's or positional's value (the last, for a repeatable flag); null if absent.
        const ArgValue *get(std::string_view name) const;
        /// @brief Every value of a repeatable flag, in order.
        std::vector<const ArgValue *> all(std::string_view name) const;
        /// @brief Every value of any of `names`, in the order given, with the flag's name.
        std::vector<std::pair<std::string_view, const ArgValue *>> all_of(std::initializer_list<std::string_view> names) const;
        std::string text(std::string_view name, std::string fallback = {}) const;
        double number(std::string_view name, double fallback = 0) const;
        std::int64_t integer(std::string_view name, std::int64_t fallback = 0) const;
        std::vector<std::string> list(std::string_view name) const;
        /// @brief Options newer than the file's sdc_version (STA-SDC-010).
        const std::vector<Error> &warnings() const { return warnings_; }

    private:
        friend Result<ParsedArgs> parse(const ArgSpec &, std::span<const std::string>, const util::UserUnits &, std::string_view);
        std::vector<std::pair<std::string, ArgValue>> values_;
        std::vector<Error> warnings_;
    };

    /// @brief Parses `words` (the command name first) against `spec`.
    /// Errors: STA-SDC-002 unknown option, 003 ambiguous prefix, 004 missing
    /// value, 005 bad value, 006 missing required argument, 007 exclusive
    /// options, 008 too many arguments, 009 option given twice.
    Result<ParsedArgs> parse(const ArgSpec &spec, std::span<const std::string> words, const util::UserUnits &units,
                             std::string_view sdc_version = "2.2");

    /// @brief "1.1" < "2.0" < "2.2" (each part compared as a number).
    int compare_versions(std::string_view a, std::string_view b);
}
