#pragma once
// sta's analysis options (plan §5.15): the fields of the one StaAnalysis
// object, `sta_analysis:sta`. That object is made by the first
// sta_set_option, so a design nobody set an option in holds no STA object
// (plan §4.4); until then options() gives the defaults.

#include "util/error.hpp"

#include <le/extension.hpp>

#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::model
{
    /// @brief StaAnalysis's name, and so its token `sta_analysis:sta`.
    inline constexpr std::string_view analysis_name = "sta";

    /// @brief Message ids of option errors (docs/MESSAGES.md).
    inline constexpr std::string_view unknown_option_id = "STA-API-004";
    inline constexpr std::string_view bad_option_value_id = "STA-API-005";

    enum class OptionKind
    {
        boolean,  // true/false, 1/0, yes/no, on/off
        integer,
        number,
        time,     // seconds; Tcl values are in the session's user units
        choice,   // one of an enum's values, written in lower case
    };

    /// @brief One option: a StaAnalysis field sta_set_option can set.
    struct Option
    {
        std::string_view name;
        OptionKind kind;
        /// @brief Allowed range of an integer, number or time option.
        double min = -std::numeric_limits<double>::infinity();
        double max = std::numeric_limits<double>::infinity();
        bool min_exclusive = false;
        /// @brief A choice option's values, lower case, in enum order.
        std::vector<std::string> choices;
        /// @brief The default as written in schema_ext.py (a test compares them).
        std::string_view schema_default;

        // A value as a double: a bool as 0/1, an enum as its index, a time in
        // seconds.
        double (*get)(const le::StaAnalysisData &) = nullptr;
        void (*set)(le::StaAnalysisData &, double) = nullptr;
        void (*change)(le::StaAnalysisChanges &, double) = nullptr;
        // Copies the field from changes into data, when changes sets it.
        void (*apply)(le::StaAnalysisData &, const le::StaAnalysisChanges &) = nullptr;
    };

    /// @brief Every option, in the order of plan §5.15.
    std::span<const Option> options_table();
    /// @brief The option of that name, or null.
    const Option *find_option(std::string_view name);

    /// @brief Every field at its default, named `sta`.
    le::StaAnalysisData default_options();
    /// @brief The StaAnalysis object, if one was made.
    std::optional<le::StaAnalysisId> analysis_id(const le::Root &root);
    /// @brief The session's options: StaAnalysis's fields, or the defaults.
    le::StaAnalysisData options(const le::Root &root);

    /// @brief `data` with `changes` applied (every field changes may set).
    le::StaAnalysisData apply(le::StaAnalysisData data, const le::StaAnalysisChanges &changes);
    /// @brief The first option out of its range, as an STA-API-005 error.
    std::optional<Error> check_options(const le::StaAnalysisData &data);

    /// @brief Parses `text` as `option`'s value: an SI double as Option::get
    /// returns it. `time_scale` is the SI value of one user time unit.
    Result<double> parse_option_value(const Option &option, std::string_view text, double time_scale);
    /// @brief An option's value as Tcl shows it (choices in lower case,
    /// times in user units).
    std::string format_option_value(const Option &option, const le::StaAnalysisData &data, double time_scale);

    /// @brief Sets one option, making StaAnalysis first if there is none.
    /// One edit of `view`: the caller's write(label) makes it one undo step.
    Result<void> set_option(le::ext::WriteView &view, std::string_view name, std::string_view text);

    /// @brief Sets what sta_link links: StaAnalysis's `top` (invalid for the
    /// current design) and `link_allow_black_boxes`. Writes only what
    /// differs, and makes no StaAnalysis just to store the defaults.
    Result<void> set_link(le::ext::WriteView &view, le::DesignId top, bool allow_black_boxes);
    /// @brief Registers STA's create and update checks for its classes.
    void register_checks(le::ext::Registry &registry);

    /// @brief "[id] text", as checks and Tcl errors show an Error.
    std::string describe(const Error &error);
}
