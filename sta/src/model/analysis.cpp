#include "model/analysis.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <type_traits>

namespace sta::model
{
    namespace
    {
        std::string lower(std::string_view text)
        {
            std::string result(text);
            std::ranges::transform(result, result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return result;
        }

        // An enum's values as sta_set_option writes them.
        template <class Values>
        std::vector<std::string> choices_of(const Values &values)
        {
            std::vector<std::string> result;
            for (const auto value : values)
                result.push_back(lower(le::to_string(value)));
            return result;
        }

        // The accessors of one field, from its members in Data and Changes.
        template <auto DataMember, auto ChangesMember>
        Option field(std::string_view name, OptionKind kind, std::string_view schema_default)
        {
            using T = std::remove_cvref_t<decltype(std::declval<le::StaAnalysisData &>().*DataMember)>;
            Option option{.name = name, .kind = kind, .schema_default = schema_default};
            option.get = [](const le::StaAnalysisData &data)
            {
                if constexpr (std::is_enum_v<T>)
                    return static_cast<double>(static_cast<int>(data.*DataMember));
                else
                    return static_cast<double>(data.*DataMember);
            };
            option.set = [](le::StaAnalysisData &data, double v)
            {
                if constexpr (std::is_enum_v<T>)
                    data.*DataMember = static_cast<T>(static_cast<int>(v));
                else if constexpr (std::is_same_v<T, bool>)
                    data.*DataMember = v != 0.0;
                else
                    data.*DataMember = static_cast<T>(v);
            };
            option.change = [](le::StaAnalysisChanges &changes, double v)
            {
                if constexpr (std::is_enum_v<T>)
                    changes.*ChangesMember = static_cast<T>(static_cast<int>(v));
                else if constexpr (std::is_same_v<T, bool>)
                    changes.*ChangesMember = v != 0.0;
                else
                    changes.*ChangesMember = static_cast<T>(v);
            };
            option.apply = [](le::StaAnalysisData &data, const le::StaAnalysisChanges &changes)
            {
                if (changes.*ChangesMember)
                    data.*DataMember = *(changes.*ChangesMember);
            };
            return option;
        }

#define STA_FIELD(name) &le::StaAnalysisData::name, &le::StaAnalysisChanges::name

        Option boolean(Option option) { return option; }

        Option range(Option option, double min, double max = std::numeric_limits<double>::infinity(), bool min_exclusive = false)
        {
            option.min = min;
            option.max = max;
            option.min_exclusive = min_exclusive;
            return option;
        }

        template <class Values>
        Option choice(Option option, const Values &values)
        {
            option.choices = choices_of(values);
            return option;
        }

        std::vector<Option> make_table()
        {
            using K = OptionKind;
            constexpr double unbounded = std::numeric_limits<double>::infinity();
            return {
                // Linking (§5.2)
                boolean(field<STA_FIELD(link_allow_black_boxes)>("link_allow_black_boxes", K::boolean, "False")),
                // Delay calculation (§5.7)
                choice(field<STA_FIELD(delay_calc_model)>("delay_calc_model", K::choice, "\"AUTO\""), le::all_sta_delay_calc_model_values),
                choice(field<STA_FIELD(wire_delay_model)>("wire_delay_model", K::choice, "\"TWO_POLE\""), le::all_sta_wire_delay_model_values),
                range(field<STA_FIELD(table_extrapolation_warn)>("table_extrapolation_warn", K::number, "0.25"), 0),
                range(field<STA_FIELD(coupling_cap_factor)>("coupling_cap_factor", K::number, "1.0"), 0),
                boolean(field<STA_FIELD(ignore_tristate_enables)>("ignore_tristate_enables", K::boolean, "False")),
                boolean(field<STA_FIELD(async_pin_to_output_paths)>("async_pin_to_output_paths", K::boolean, "False")),
                range(field<STA_FIELD(transition_lower_pct)>("transition_lower_pct", K::number, "10.0"), 0, 100, true),
                range(field<STA_FIELD(transition_upper_pct)>("transition_upper_pct", K::number, "90.0"), 0, 100),
                boolean(field<STA_FIELD(liberty_k_factor_scaling)>("liberty_k_factor_scaling", K::boolean, "False")),
                // Clocks and checks (§5.8)
                range(field<STA_FIELD(clock_lcm_limit)>("clock_lcm_limit", K::integer, "1000"), 1),
                range(field<STA_FIELD(latch_max_iterations)>("latch_max_iterations", K::integer, "10"), 1),
                boolean(field<STA_FIELD(time_unconstrained_data)>("time_unconstrained_data", K::boolean, "False")),
                // CRPR (§5.8.8)
                boolean(field<STA_FIELD(shared_clock_credit)>("shared_clock_credit", K::boolean, "True")),
                choice(field<STA_FIELD(shared_clock_credit_edges)>("shared_clock_credit_edges", K::choice, "\"SAME\""), le::all_sta_shared_clock_edges_values),
                field<STA_FIELD(shared_clock_credit_below)>("shared_clock_credit_below", K::time, "0.0"),
                // Variation (§5.9)
                boolean(field<STA_FIELD(aocv_enabled)>("aocv_enabled", K::boolean, "False")),
                range(field<STA_FIELD(aocv_default_distance)>("aocv_default_distance", K::number, "0.0"), 0),
                choice(field<STA_FIELD(statistical_timing)>("statistical_timing", K::choice, "\"AUTO\""), le::all_sta_statistical_timing_values),
                range(field<STA_FIELD(statistical_sigmas)>("statistical_sigmas", K::number, "3.0"), 0, unbounded, true),
                boolean(field<STA_FIELD(statistical_transitions)>("statistical_transitions", K::boolean, "True")),
                boolean(field<STA_FIELD(lvf_moments)>("lvf_moments", K::boolean, "True")),
                choice(field<STA_FIELD(path_recalc)>("path_recalc", K::choice, "\"OFF\""), le::all_sta_path_recalc_values),
                range(field<STA_FIELD(path_recalc_limit)>("path_recalc_limit", K::integer, "10000"), 1),
                // Signal integrity (§5.10)
                boolean(field<STA_FIELD(crosstalk)>("crosstalk", K::boolean, "False")),
                range(field<STA_FIELD(crosstalk_passes)>("crosstalk_passes", K::integer, "2"), 1),
                range(field<STA_FIELD(crosstalk_min_share)>("crosstalk_min_share", K::number, "0.03"), 0, 1),
                range(field<STA_FIELD(crosstalk_max_neighbours)>("crosstalk_max_neighbours", K::integer, "10"), 1),
                boolean(field<STA_FIELD(crosstalk_any_time)>("crosstalk_any_time", K::boolean, "False")),
                boolean(field<STA_FIELD(glitches)>("glitches", K::boolean, "False")),
                range(field<STA_FIELD(glitch_min_height)>("glitch_min_height", K::number, "0.3"), 0, 1, true),
                boolean(field<STA_FIELD(follow_glitches)>("follow_glitches", K::boolean, "True")),
                // Multi-voltage (§5.11.4)
                choice(field<STA_FIELD(voltage_scaling)>("voltage_scaling", K::choice, "\"EXACT\""), le::all_sta_voltage_scaling_values),
                // Incremental (§5.12)
                range(field<STA_FIELD(inc_full_threshold)>("inc_full_threshold", K::number, "0.3"), 0, 1),
                // Reports (§5.13)
                range(field<STA_FIELD(report_digits)>("report_digits", K::integer, "3"), 0, 15),
                // Results (§5.8.10)
                range(field<STA_FIELD(result_retention)>("result_retention", K::integer, "1"), 0),
                range(field<STA_FIELD(keep_paths_per_group)>("keep_paths_per_group", K::integer, "10"), 1),
                range(field<STA_FIELD(keep_paths_per_endpoint)>("keep_paths_per_endpoint", K::integer, "1"), 1),
                choice(field<STA_FIELD(keep_checks)>("keep_checks", K::choice, "\"BOTH\""), le::all_sta_kept_checks_values),
                range(field<STA_FIELD(max_violations)>("max_violations", K::integer, "10000"), 0),
            };
        }

#undef STA_FIELD

        // The table is constant data built once, not session state.
        const std::vector<Option> &table()
        {
            static const std::vector<Option> options = make_table();
            return options;
        }

        // A schema_default as the double Option::get returns.
        double default_value(const Option &option)
        {
            std::string_view text = option.schema_default;
            if (option.kind == OptionKind::choice)
            {
                const std::string name = lower(text.substr(1, text.size() - 2));
                return static_cast<double>(std::ranges::find(option.choices, name) - option.choices.begin());
            }
            if (option.kind == OptionKind::boolean)
                return text == "True" ? 1.0 : 0.0;
            double value = 0;
            std::from_chars(text.data(), text.data() + text.size(), value);
            return value;
        }

        std::string format_number(double value)
        {
            if (value == std::floor(value) && std::abs(value) < 1e15)
                return std::format("{}", static_cast<long long>(value));
            return std::format("{}", value);
        }

        std::string describe_range(const Option &option)
        {
            const bool has_max = option.max != std::numeric_limits<double>::infinity();
            if (has_max)
                return std::format("{} {} and at most {}", option.min_exclusive ? "above" : "at least", format_number(option.min),
                                   format_number(option.max));
            return std::format("{} {}", option.min_exclusive ? "above" : "at least", format_number(option.min));
        }

        std::optional<std::string> check_create(const le::Root &, const le::StaAnalysisData &data)
        {
            if (data.name != analysis_name)
                return describe(Error{std::string(bad_option_value_id), "there is one StaAnalysis, named sta"});
            if (auto error = check_options(data))
                return describe(*error);
            return std::nullopt;
        }

        std::optional<std::string> check_update(const le::Root &, const le::StaAnalysisData &before, const le::StaAnalysisChanges &changes)
        {
            if (changes.name && *changes.name != analysis_name)
                return describe(Error{std::string(bad_option_value_id), "StaAnalysis is always named sta"});
            if (auto error = check_options(apply(before, changes)))
                return describe(*error);
            return std::nullopt;
        }
    }

    std::span<const Option> options_table() { return table(); }

    const Option *find_option(std::string_view name)
    {
        const auto &options = table();
        const auto it = std::ranges::find(options, name, &Option::name);
        return it == options.end() ? nullptr : &*it;
    }

    le::StaAnalysisData default_options()
    {
        le::StaAnalysisData data{};
        data.name = std::string(analysis_name);
        for (const Option &option : table())
            option.set(data, default_value(option));
        return data;
    }

    std::optional<le::StaAnalysisId> analysis_id(const le::Root &root)
    {
        const le::StaAnalysisId id = root.get_sta_analysis_by_name(std::string(analysis_name));
        if (!id.valid() || root.get_sta_analysis(id) == nullptr)
            return std::nullopt;
        return id;
    }

    le::StaAnalysisData options(const le::Root &root)
    {
        if (const auto id = analysis_id(root))
            return *root.get_sta_analysis(*id);
        return default_options();
    }

    le::StaAnalysisData apply(le::StaAnalysisData data, const le::StaAnalysisChanges &changes)
    {
        if (changes.name)
            data.name = *changes.name;
        if (changes.top)
            data.top = *changes.top;
        for (const Option &option : table())
            option.apply(data, changes);
        return data;
    }

    std::optional<Error> check_options(const le::StaAnalysisData &data)
    {
        for (const Option &option : table())
        {
            if (option.kind == OptionKind::boolean || option.kind == OptionKind::choice)
                continue;
            const double value = option.get(data);
            const bool below = option.min_exclusive ? value <= option.min : value < option.min;
            if (std::isnan(value) || below || value > option.max)
                return Error{std::string(bad_option_value_id),
                             std::format("{} must be {}, not {}", option.name, describe_range(option), format_number(value))};
        }
        if (data.transition_lower_pct >= data.transition_upper_pct)
            return Error{std::string(bad_option_value_id),
                         std::format("transition_lower_pct ({}) must be below transition_upper_pct ({})", format_number(data.transition_lower_pct),
                                     format_number(data.transition_upper_pct))};
        // An RC net's transition only approaches 100 %.
        if (data.transition_upper_pct >= 100)
            return Error{std::string(bad_option_value_id), "transition_upper_pct must be below 100"};
        return std::nullopt;
    }

    Result<double> parse_option_value(const Option &option, std::string_view text, double time_scale)
    {
        const std::string id(bad_option_value_id);
        const auto as_switch = [](const std::string &word) -> std::optional<bool>
        {
            if (word == "true" || word == "1" || word == "yes" || word == "on")
                return true;
            if (word == "false" || word == "0" || word == "no" || word == "off")
                return false;
            return std::nullopt;
        };
        switch (option.kind)
        {
        case OptionKind::boolean:
        {
            if (const auto on = as_switch(lower(text)))
                return *on ? 1.0 : 0.0;
            return fail(id, std::format("{} is true or false, not \"{}\"", option.name, text));
        }
        case OptionKind::choice:
        {
            auto it = std::ranges::find(option.choices, lower(text));
            // A choice between on, off and more is a switch too.
            if (const auto on = as_switch(lower(text)); on && it == option.choices.end())
                it = std::ranges::find(option.choices, *on ? "on" : "off");
            if (it != option.choices.end())
                return static_cast<double>(it - option.choices.begin());
            std::string list;
            for (const std::string &choice : option.choices)
                list += (list.empty() ? "" : ", ") + choice;
            return fail(id, std::format("{} is one of {}, not \"{}\"", option.name, list, text));
        }
        case OptionKind::integer:
        {
            long long value = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (error != std::errc{} || end != text.data() + text.size() || text.empty())
                return fail(id, std::format("{} is an integer, not \"{}\"", option.name, text));
            return static_cast<double>(value);
        }
        case OptionKind::number:
        case OptionKind::time:
        {
            double value = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
            if (error != std::errc{} || end != text.data() + text.size() || text.empty() || !std::isfinite(value))
                return fail(id, std::format("{} is a number, not \"{}\"", option.name, text));
            return option.kind == OptionKind::time ? value * time_scale : value;
        }
        }
        return fail(id, std::format("{}: unknown kind of option", option.name));
    }

    std::string format_option_value(const Option &option, const le::StaAnalysisData &data, double time_scale)
    {
        const double value = option.get(data);
        switch (option.kind)
        {
        case OptionKind::boolean:
            return value != 0.0 ? "true" : "false";
        case OptionKind::choice:
            return option.choices.at(static_cast<std::size_t>(value));
        case OptionKind::time:
            return format_number(value / time_scale);
        default:
            return format_number(value);
        }
    }

    Result<void> set_option(le::ext::WriteView &view, std::string_view name, std::string_view text)
    {
        const Option *option = find_option(name);
        if (option == nullptr)
            return fail(std::string(unknown_option_id), std::format("there is no option \"{}\"", name));
        const auto value = parse_option_value(*option, text, view.user_units().time);
        if (!value)
            return std::unexpected(value.error());

        if (const auto id = analysis_id(view.root()))
        {
            le::StaAnalysisChanges changes;
            option->change(changes, *value);
            if (auto error = check_options(apply(*view.root().get_sta_analysis(*id), changes)))
                return std::unexpected(*error);
            if (auto updated = view.update_sta_analysis(*id, changes); !updated)
                return fail(std::string(bad_option_value_id), updated.error());
            return {};
        }
        le::StaAnalysisData data = default_options();
        option->set(data, *value);
        if (auto error = check_options(data))
            return std::unexpected(*error);
        if (auto created = view.create_sta_analysis(std::move(data)); !created)
            return fail(std::string(bad_option_value_id), created.error());
        return {};
    }

    Result<void> set_link(le::ext::WriteView &view, le::DesignId top, bool allow_black_boxes)
    {
        const le::Root &root = view.root();
        if (const auto id = analysis_id(root))
        {
            const le::StaAnalysisData *data = root.get_sta_analysis(*id);
            le::StaAnalysisChanges changes;
            if (data->top != top)
                changes.top = top;
            if (data->link_allow_black_boxes != allow_black_boxes)
                changes.link_allow_black_boxes = allow_black_boxes;
            if (!changes.top && !changes.link_allow_black_boxes)
                return {};
            if (auto updated = view.update_sta_analysis(*id, changes); !updated)
                return fail(std::string(bad_option_value_id), updated.error());
            return {};
        }
        // Nothing to keep: make no object (plan §4.4).
        if (!top.valid() && !allow_black_boxes)
            return {};
        le::StaAnalysisData data = default_options();
        data.top = top;
        data.link_allow_black_boxes = allow_black_boxes;
        if (auto created = view.create_sta_analysis(std::move(data)); !created)
            return fail(std::string(bad_option_value_id), created.error());
        return {};
    }

    void register_checks(le::ext::Registry &registry)
    {
        registry.add_create_check<le::StaAnalysisData>(&check_create);
        registry.add_update_check<le::StaAnalysisData, le::StaAnalysisChanges>(&check_update);
    }

    std::string describe(const Error &error) { return "[" + error.id + "] " + error.text; }
}
