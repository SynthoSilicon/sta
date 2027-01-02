#include "model/voltage_model.hpp"

#include "model/analysis.hpp"
#include "sdc/args.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <set>
#include <string_view>
#include <utility>

namespace sta::model
{
    namespace
    {
        using Data = le::StaVoltageModelData;

        Error bad(const std::string &text) { return {"STA-UPF-023", "voltage model: " + text}; }

        // A quantity's four values in the object.
        struct Values
        {
            const char *name;
            std::array<std::optional<double>, 4> value; // median, p95, max, too_high
        };
        std::array<Values, 4> statistics(const Data &d)
        {
            return {{{"delay", {d.delay_median, d.delay_p95, d.delay_max, d.delay_too_high}},
                     {"slew", {d.slew_median, d.slew_p95, d.slew_max, d.slew_too_high}},
                     {"constraint", {d.constraint_median, d.constraint_p95, d.constraint_max, d.constraint_too_high}},
                     {"capacitance", {d.capacitance_median, d.capacitance_p95, d.capacitance_max, d.capacitance_too_high}}}};
        }

        bool is_hash(const std::string &text)
        {
            return text.size() == 64 && std::ranges::all_of(text, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
        }

        // (NaN isn't.)
        bool is_margin(double x) { return x >= 0 && x < 1; }

        std::optional<Error> check_margins(double early, double late, double delay_median, double slew_median)
        {
            if (!is_margin(early) || !is_margin(late))
                return bad(std::format("margins are fractions from 0 to less than 1, not {} and {}", early, late));
            // Margins of 95 % of the values, early and late, cover half of them whatever these
            // are; an error is a larger part of the real value than of the interpolated one.
            const double most = std::max(early, late), covers = most / (1 - most);
            for (const auto &[name, median] : {std::pair{"delays", delay_median}, {"transition times", slew_median}})
                if (median > covers * (1 + 1e-9) + 1e-12)
                    return bad(std::format("margins of {} and {} are too small for {} that are off by {} in the median", early, late, name, median));
            return std::nullopt;
        }

        std::string number(double x) { return std::format("{}", x); }

        std::optional<double> parse_number(const std::string &text)
        {
            double out = 0;
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out);
            return error == std::errc() && end == text.data() + text.size() && std::isfinite(out) ? std::optional(out) : std::nullopt;
        }
    }

    std::optional<Error> check_voltage_model(const Data &d)
    {
        const std::size_t n = d.library_names.size();
        if (n < 2)
            return bad("it needs two libraries or more");
        if (std::set<std::string>(d.library_names.begin(), d.library_names.end()).size() != n || std::ranges::contains(d.library_names, std::string()))
            return bad("its libraries need names of their own");
        if (d.library_hashes.size() != n)
            return bad(std::format("{} libraries have {} hashes", n, d.library_hashes.size()));
        if (d.library_files.size() != n)
            return bad(std::format("{} libraries have {} files", n, d.library_files.size()));
        for (const std::string &hash : d.library_hashes)
            if (!is_hash(hash))
                return bad(std::format("\"{}\" isn't a SHA-256, 64 digits 0 to 9 and a to f", hash));
        if (std::ranges::contains(d.rails, std::string()) || std::set<std::string>(d.rails.begin(), d.rails.end()).size() != d.rails.size())
            return bad("its supplies need names of their own");
        if (!(d.voltage_min > 0) || !(d.voltage_max > d.voltage_min) || !std::isfinite(d.voltage_max))
            return bad(std::format("{} to {} V isn't a range of voltages", d.voltage_min, d.voltage_max));
        // (As far as rounding goes: the gap may be a difference of the two.)
        if (!(d.max_gap > 0) || d.max_gap > (d.voltage_max - d.voltage_min) * (1 + 1e-9))
            return bad(std::format("a gap of {} V between two libraries isn't in the range {} to {} V", d.max_gap, d.voltage_min, d.voltage_max));
        if ((d.source == le::StaVoltageModelSource::SPICE) == d.run_directory.empty())
            return bad(d.run_directory.empty() ? "one from SPICE needs the directory of its run" : "only one from SPICE has the directory of a run");
        if (d.made_by.empty())
            return bad("it has to say what command made it");
        if (d.cells < 1 || d.points < 1)
            return bad("it has to be of a cell or more, and a value or more");
        for (const Values &q : statistics(d))
        {
            const auto &[median, p95, max, too_high] = q.value;
            if (!median && !p95 && !max && !too_high)
                continue;
            if (!median || !p95 || !max || !too_high)
                return bad(std::format("{} has only some of its values", q.name));
            if (!(*median >= 0) || !(*p95 >= *median) || !(*max >= *p95) || !std::isfinite(*max))
                return bad(std::format("the errors of {} aren't in order: {}, {} and {}", q.name, *median, *p95, *max));
            if (!(*too_high >= 0 && *too_high <= 1))
                return bad(std::format("{} of the values of {} can't be too high", *too_high, q.name));
        }
        return check_margins(d.early_margin, d.late_margin, d.delay_median, d.slew_median);
    }

    Result<void> check_model_libraries(const Data &d, const le::liberty::CompiledLibraries &libraries, bool needs_all)
    {
        const std::string again = d.source == le::StaVoltageModelSource::SPICE ? "sta_run_spice_library_check with -voltages" : "sta_analyze_voltage_scaling";
        for (std::size_t i = 0; i < d.library_names.size(); ++i)
        {
            const le::liberty::CompiledLibrary *library = libraries.library(d.library_names[i]);
            if (!library && needs_all)
                return fail("STA-UPF-022", std::format("the voltage model's library {} isn't loaded", d.library_names[i]));
            if (library && library->data().sha256 != d.library_hashes[i])
                return fail("STA-UPF-022", std::format("library {} isn't the one that the voltage model was measured on, whose SHA-256 is {}: measure it again, with {}", d.library_names[i],
                                                       d.library_hashes[i], again));
        }
        return {};
    }

    std::vector<le::StaVoltageModelId> voltage_models(const le::Root &root)
    {
        std::vector<le::StaVoltageModelId> out;
        root.for_each_sta_voltage_model_id([&](le::StaVoltageModelId id) { out.push_back(id); });
        return out;
    }

    Result<le::StaVoltageModelId> store_voltage_model(le::ext::WriteView &view, const Data &data)
    {
        if (auto wrong = check_voltage_model(data))
            return std::unexpected(std::move(*wrong));
        const auto same_set = [](std::vector<std::string> a, std::vector<std::string> b)
        {
            std::ranges::sort(a);
            std::ranges::sort(b);
            return a == b;
        };
        for (const le::StaVoltageModelId id : voltage_models(view.root()))
        {
            const Data &old = *view.root().get_sta_voltage_model(id);
            if (!same_set(old.library_names, data.library_names) || !same_set(old.rails, data.rails))
                continue;
            if (const auto gone = view.delete_sta_voltage_model(id); !gone)
                return fail("STA-UPF-023", "can't replace the earlier voltage model: " + gone.error());
        }
        const auto made = view.create_sta_voltage_model(data);
        if (!made)
            return fail("STA-UPF-023", "can't store the voltage model: " + made.error());
        return *made;
    }

    std::string voltage_model_command(const Data &d)
    {
        std::string out = "sta_set_voltage_model";
        const auto option = [&](const char *name, const std::string &value) { out += std::format(" \\\n    {} {}", name, util::quote_tcl_element(value, false)); };
        option("-libraries", util::join_tcl_list(d.library_names));
        option("-library_files", util::join_tcl_list(d.library_files));
        option("-library_hashes", util::join_tcl_list(d.library_hashes));
        option("-rails", util::join_tcl_list(d.rails));
        option("-range", number(d.voltage_min) + " " + number(d.voltage_max));
        option("-max_gap", number(d.max_gap));
        option("-method", d.method == le::StaVoltageMethod::LOG ? "log" : "linear");
        std::string values;
        for (const Values &q : statistics(d))
            if (q.value[0])
            {
                values += std::format("{}{} {{", values.empty() ? "" : " ", q.name);
                for (std::size_t i = 0; i < q.value.size(); ++i)
                    values += (i ? " " : "") + number(q.value[i].value_or(0));
                values += "}";
            }
        option("-statistics", values);
        option("-early_margin", number(d.early_margin));
        option("-late_margin", number(d.late_margin));
        option("-cells", std::to_string(d.cells));
        option("-points", std::to_string(d.points));
        option("-source", d.source == le::StaVoltageModelSource::SPICE ? "spice" : "leave_one_out");
        if (!d.run_directory.empty())
            option("-run_directory", d.run_directory);
        option("-made_by", d.made_by);
        return out + "\n";
    }

    Result<Data> parse_voltage_model(const std::vector<std::string> &given)
    {
        using T = sdc::ArgType;
        const auto flag = [](const char *name, T type, bool required = true) { return sdc::FlagSpec{.name = name, .type = type, .unit = {}, .required = required, .since = {}}; };
        static const sdc::ArgSpec spec{.flags = {flag("-libraries", T::list), flag("-library_files", T::list, false), flag("-library_hashes", T::list), flag("-rails", T::list),
                                                 flag("-range", T::list), flag("-max_gap", T::real), flag("-method", T::string), flag("-statistics", T::list),
                                                 flag("-early_margin", T::real), flag("-late_margin", T::real), flag("-cells", T::integer), flag("-points", T::integer),
                                                 flag("-source", T::string), flag("-run_directory", T::string, false), flag("-made_by", T::string)},
                                       .positionals = {},
                                       .exclusive = {}};
        std::vector<std::string> words{"sta_set_voltage_model"};
        words.insert(words.end(), given.begin(), given.end());
        const auto args = sdc::parse(spec, words, util::UserUnits());
        if (!args)
            return std::unexpected(args.error());

        Data d{};
        d.library_names = args->list("-libraries");
        d.library_files = args->has("-library_files") ? args->list("-library_files") : std::vector<std::string>(d.library_names.size());
        d.library_hashes = args->list("-library_hashes");
        d.rails = args->list("-rails");
        const std::vector<std::string> range = args->list("-range");
        const auto low = range.size() == 2 ? parse_number(range[0]) : std::nullopt, high = range.size() == 2 ? parse_number(range[1]) : std::nullopt;
        if (!low || !high)
            return std::unexpected(bad("-range needs two voltages"));
        d.voltage_min = *low;
        d.voltage_max = *high;
        d.max_gap = args->number("-max_gap");
        const std::string method = args->text("-method"), source = args->text("-source");
        if (method != "log" && method != "linear")
            return std::unexpected(bad(std::format("-method {}: expected log or linear", method)));
        d.method = method == "log" ? le::StaVoltageMethod::LOG : le::StaVoltageMethod::LINEAR;
        if (source != "spice" && source != "leave_one_out")
            return std::unexpected(bad(std::format("-source {}: expected leave_one_out or spice", source)));
        d.source = source == "spice" ? le::StaVoltageModelSource::SPICE : le::StaVoltageModelSource::LEAVE_ONE_OUT;
        d.run_directory = args->text("-run_directory");
        d.made_by = args->text("-made_by");
        d.early_margin = args->number("-early_margin");
        d.late_margin = args->number("-late_margin");
        for (const auto &[name, to] : {std::pair{"-cells", &d.cells}, {"-points", &d.points}})
        {
            if (!std::in_range<int>(args->integer(name)))
                return std::unexpected(bad(std::format("{} {} is too large", name, args->integer(name))));
            *to = static_cast<int>(args->integer(name));
        }

        const std::vector<std::string> all = args->list("-statistics");
        if (all.size() % 2 != 0)
            return std::unexpected(bad("-statistics needs pairs of a quantity and its four values"));
        std::set<std::string> seen;
        for (std::size_t i = 0; i < all.size(); i += 2)
        {
            const std::string &quantity = all[i];
            const auto values = util::split_tcl_list(all[i + 1]);
            std::array<double, 4> v{};
            bool right = values && values->size() == v.size();
            for (std::size_t k = 0; right && k < v.size(); ++k)
            {
                const auto x = parse_number((*values)[k]);
                right = x.has_value();
                v[k] = x.value_or(0);
            }
            if (!right)
                return std::unexpected(bad(std::format("-statistics {}: expected its median error, the one that 95 % stay below, the largest and the share that is too high", quantity)));
            if (!seen.insert(quantity).second)
                return std::unexpected(bad(std::format("-statistics has {} twice", quantity)));
            const auto put = [&](auto &median, auto &p95, auto &max, auto &too_high)
            {
                median = v[0];
                p95 = v[1];
                max = v[2];
                too_high = v[3];
            };
            if (quantity == "delay")
                put(d.delay_median, d.delay_p95, d.delay_max, d.delay_too_high);
            else if (quantity == "slew")
                put(d.slew_median, d.slew_p95, d.slew_max, d.slew_too_high);
            else if (quantity == "constraint")
                put(d.constraint_median, d.constraint_p95, d.constraint_max, d.constraint_too_high);
            else if (quantity == "capacitance")
                put(d.capacitance_median, d.capacitance_p95, d.capacitance_max, d.capacitance_too_high);
            else
                return std::unexpected(bad(std::format("-statistics {}: expected delay, slew, constraint or capacitance", quantity)));
        }
        if (!seen.contains("delay") || !seen.contains("slew"))
            return std::unexpected(bad("-statistics needs those of delay and slew"));
        if (auto wrong = check_voltage_model(d))
            return std::unexpected(std::move(*wrong));
        return d;
    }

    void register_voltage_model_checks(le::ext::Registry &registry)
    {
        registry.add_create_check<Data>(
            [](const le::Root &, const Data &d) -> std::optional<std::string>
            {
                const auto wrong = check_voltage_model(d);
                return wrong ? std::optional(describe(*wrong)) : std::nullopt;
            });
        registry.add_update_check<Data, le::StaVoltageModelChanges>(
            [](const le::Root &, const Data &d, const le::StaVoltageModelChanges &x) -> std::optional<std::string>
            {
                // What was measured. (Tcl has no options for these.)
                if (x.library_names || x.library_files || x.library_hashes || x.rails || x.voltage_min || x.voltage_max || x.max_gap || x.method || x.source || x.run_directory ||
                    x.made_by || x.delay_median || x.delay_p95 || x.delay_max || x.delay_too_high || x.slew_median || x.slew_p95 || x.slew_max || x.slew_too_high ||
                    x.constraint_median || x.clear_constraint_median || x.constraint_p95 || x.clear_constraint_p95 || x.constraint_max || x.clear_constraint_max ||
                    x.constraint_too_high || x.clear_constraint_too_high || x.capacitance_median || x.clear_capacitance_median || x.capacitance_p95 ||
                    x.clear_capacitance_p95 || x.capacitance_max || x.clear_capacitance_max || x.capacitance_too_high || x.clear_capacitance_too_high || x.cells || x.points)
                    return describe(bad("what was measured can't be changed, only the margins raised"));
                for (const auto &[name, before, after] : {std::tuple{"early_margin", d.early_margin, x.early_margin.value_or(d.early_margin)},
                                                          std::tuple{"late_margin", d.late_margin, x.late_margin.value_or(d.late_margin)}})
                {
                    if (!is_margin(after))
                        return describe(bad(std::format("{} is a fraction from 0 to less than 1, not {}", name, after)));
                    if (after < before)
                        return describe(bad(std::format("{} can be raised, not lowered from {} to {}: measure the libraries again", name, before, after)));
                }
                return std::nullopt;
            });
    }
}
