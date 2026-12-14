#pragma once
// Tcl lists without Tcl (plan §5.4.1: the core can't link Tcl). split()
// parses a list as Tcl 8.6 does; join() quotes elements the way Tcl's
// `list` does, so a joined list is the canonical string real Tcl would give.

#include "util/error.hpp"

#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::util
{
    /// @brief The elements of a Tcl list, with braces, quotes and backslash
    /// substitutions resolved. Fails on an unmatched brace or quote, or text
    /// after a closing brace or quote.
    Result<std::vector<std::string>> split_tcl_list(std::string_view list);

    /// @brief One element quoted for a list; `first` says whether it starts
    /// the list (a leading `#` is quoted only there).
    std::string quote_tcl_element(std::string_view element, bool first = true);

    /// @brief The canonical Tcl list of `elements`.
    std::string join_tcl_list(std::span<const std::string> elements);
    std::string join_tcl_list(std::span<const std::string_view> elements);
}
