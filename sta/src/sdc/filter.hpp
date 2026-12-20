#pragma once
// SDC's -filter expressions (plan §5.4.3):
//   expr := term ((&& | ||) term)*      (&& binds tighter than ||)
//   term := ! term | ( expr ) | attr op value
//   op   := == != < <= > >= =~ !~
// An attribute may be written bare, or after `@` or `.`; a value is a bare
// word or a "quoted string".

#include "util/error.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace sta::sdc
{
    /// @brief An attribute's value.
    using AttrValue = std::variant<bool, double, std::string>;

    /// @brief A value as get_attribute prints it: true/false, a number in
    /// shortest form, or the text.
    std::string format_attr(const AttrValue &value);

    /// @brief Reads an attribute of the object being tested: an error for an
    /// attribute the object's class doesn't have, nullopt for no value.
    using AttrReader = std::function<Result<std::optional<AttrValue>>(std::string_view name)>;

    class Filter
    {
    public:
        /// @brief Parses an expression; STA-SDC-022 if malformed.
        static Result<Filter> parse(std::string_view text);
        /// @brief Whether an object passes. Comparisons with no value are
        /// false, except `!=` and `!~`.
        Result<bool> matches(const AttrReader &read) const;

        struct Node;

    private:
        std::shared_ptr<const Node> root_;
    };
}
