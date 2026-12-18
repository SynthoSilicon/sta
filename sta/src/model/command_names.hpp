#pragma once
// The naming rule for STA's own Tcl commands (plan §4.9): they never read
// like one Layout Engine generates for STA's classes (get_sta_<type>s,
// create_sta_<type>, update_sta_<type>, delete_sta_<type>,
// current_sta_<type>).

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::model
{
    /// @brief Whether two words are the same apart from a plural ending
    /// (clock/clocks, summary/summaries, analysis/analyses).
    bool same_word(std::string_view a, std::string_view b);

    /// @brief Why `command`, one of STA's own commands, breaks the naming
    /// rule against the generated commands `generated`, or nothing if it
    /// doesn't: it must start with `sta_`, must not start with `sta_get_` or
    /// `sta_create_`, and must not have the same words as a generated command
    /// in any order (a plural ending ignored).
    std::optional<std::string> check_command_name(std::string_view command, std::span<const std::string> generated);

    /// @brief check_command_name for each command, one line per problem.
    std::vector<std::string> check_command_names(std::span<const std::string> commands,
                                                 std::span<const std::string> generated);
}
