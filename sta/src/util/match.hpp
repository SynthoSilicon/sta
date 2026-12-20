#pragma once
// Name patterns as SDC and STA commands take them: Tcl `string match` globs,
// or with -regexp a regular expression that must match the whole name.

#include "util/error.hpp"

#include <memory>
#include <regex>
#include <string>
#include <string_view>

namespace sta::util
{
    /// @brief Tcl `string match`: `*`, `?`, `[a-z]` sets and `\x` escapes.
    bool glob_match(std::string_view pattern, std::string_view text, bool nocase = false);
    /// @brief Whether `pattern` has glob characters (a plain name otherwise).
    bool has_glob(std::string_view pattern);

    class Pattern
    {
    public:
        enum class Kind
        {
            exact,
            glob,
            regexp,
        };

        /// @brief A glob (an exact name if it has no glob characters), or a
        /// regular expression (ECMAScript syntax, anchored at both ends, as
        /// SDC's -regexp is).
        static Result<Pattern> make(std::string_view text, bool regexp = false, bool nocase = false);

        bool matches(std::string_view name) const;
        Kind kind() const { return kind_; }
        bool nocase() const { return nocase_; }
        const std::string &text() const { return text_; }

    private:
        Kind kind_ = Kind::exact;
        bool nocase_ = false;
        std::string text_;
        std::shared_ptr<const std::regex> regex_;
    };
}
