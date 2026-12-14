#pragma once
// Liberty lexer and streaming parser (plan §5.1.1). No syntax tree: the
// parser calls a Visitor as it reads, so multi-GB libraries parse in the
// memory of their text. Every string_view handed to the visitor stays valid
// until parse_file()/parse_text() returns.

#include "util/error.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::liberty
{
    struct Location
    {
        std::string_view file;
        int line = 0;
    };

    /// @brief One attribute value or group argument, as written.
    struct Value
    {
        /// @brief The text, without quotes; backslash-newline continuations
        /// inside quoted strings are removed.
        std::string_view text;
        bool quoted = false;

        /// @brief The value as a number, if all of it is one.
        std::optional<double> number() const;
    };

    class Visitor
    {
    public:
        virtual ~Visitor() = default;
        /// @brief `name (args) {` - a group opens.
        virtual void begin_group(std::string_view name, std::span<const Value> args, const Location &loc) = 0;
        /// @brief `}` - the innermost open group closes.
        virtual void end_group(const Location &loc) = 0;
        /// @brief `name : value ;`
        virtual void simple(std::string_view name, const Value &value, const Location &loc) = 0;
        /// @brief `name (values) ;` - including define and define_group,
        /// which are also reported to define()/define_group().
        virtual void complex(std::string_view name, std::span<const Value> values, const Location &loc) = 0;
        /// @brief `define (attribute, group, type) ;` - a user-defined attribute.
        virtual void define(std::string_view /*attribute*/, std::string_view /*group*/, std::string_view /*type*/, const Location &) {}
        /// @brief `define_group (group, parent) ;` - a user-defined group.
        virtual void define_group(std::string_view /*group*/, std::string_view /*parent*/, const Location &) {}
    };

    /// @brief A visitor that does nothing (benchmarks, syntax checks).
    class NullVisitor : public Visitor
    {
    public:
        void begin_group(std::string_view, std::span<const Value>, const Location &) override {}
        void end_group(const Location &) override {}
        void simple(std::string_view, const Value &, const Location &) override {}
        void complex(std::string_view, std::span<const Value>, const Location &) override {}
    };

    struct ParseOptions
    {
        /// @brief Stop after this many errors.
        std::size_t max_errors = 100;
        /// @brief How deep include_file may nest.
        int max_include_depth = 16;
    };

    struct ParseResult
    {
        /// @brief Every error, with `file:line: ` at the start of its text;
        /// at most max_errors of them, plus STA-LIB-004 if parsing stopped.
        std::vector<Error> errors;
        /// @brief Bytes read, include files counted.
        std::size_t bytes = 0;
        /// @brief Files read: the top file, then include files in order.
        std::vector<std::string> files;
        bool ok() const { return errors.empty(); }
    };

    /// @brief Parses a Liberty file, `.gz` too when built with zlib, following
    /// include_file relative to the including file. Fails only when the top
    /// file can't be read; syntax errors are in the result.
    Result<ParseResult> parse_file(const std::string &path, Visitor &visitor, const ParseOptions &options = {});

    /// @brief Parses Liberty text; `file` names it in locations and errors,
    /// and include_file paths are relative to its directory.
    ParseResult parse_text(std::string_view text, std::string_view file, Visitor &visitor, const ParseOptions &options = {});

    /// @brief Parses a number list such as `"0.1, 0.2 0.3"` (commas and/or
    /// spaces) into `out`, replacing its contents. Returns false, leaving
    /// `out` with what parsed so far, at the first non-number.
    bool parse_numbers(std::string_view text, std::vector<float> &out);
    bool parse_numbers(std::string_view text, std::vector<double> &out);

    /// @brief Whether `parse_file` can read `.gz` files in this build.
    bool have_gzip();
}
