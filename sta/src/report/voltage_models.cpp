#include "report/voltage_models.hpp"

#include "model/voltage_model.hpp"
#include "report/common.hpp"
#include "report/table.hpp"

#include <array>
#include <format>
#include <optional>
#include <utility>
#include <vector>

namespace sta::report
{
    namespace
    {
        using Errors = delaycalc::VoltageErrors;
        using Method = le::StaVoltageMethod;

        std::string percent(double fraction) { return number(100 * fraction, 2); }
        std::string volts(double v) { return std::format("{:.6g}", v); }
        const char *name(Method method) { return method == Method::LOG ? "logarithmic" : "linear"; }

        struct Named
        {
            Errors::Quantity quantity;
            const char *name;
        };
        constexpr std::array<Named, Errors::quantities> all{{{Errors::delay, "Delays"},
                                                             {Errors::slew, "Transition times"},
                                                             {Errors::constraint, "Setup, hold and other constraint times"},
                                                             {Errors::capacitance, "Pin capacitances"}}};

        std::string margins(const le::StaVoltageModelData &model)
        {
            return std::format("{} % earlier for early analysis, {} % later for late analysis", percent(model.early_margin), percent(model.late_margin));
        }
    }

    std::string voltage_errors(const delaycalc::VoltageLibraries &libraries, const delaycalc::Measured &measured, const le::StaVoltageModelData &model, const util::UserUnits &units, int digits)
    {
        const Errors &errors = measured.errors;
        Table table({{"Voltage"}, {"Between"}, {"Values", true}, {"Linear: median", true}, {"95 %", true}, {"Largest", true}, {"Logarithmic: median", true}, {"95 %", true}, {"Largest", true},
                     {"Too high, %", true}});
        for (const auto &[quantity, title] : all)
        {
            if (!errors.statistics(quantity, Method::LINEAR))
                continue;
            const bool time = quantity == Errors::constraint, choice = quantity == Errors::delay || quantity == Errors::slew;
            const auto shown = [&](double x) { return time ? number(units.to_user(util::Quantity::time, x), digits) : percent(x); };
            table.section(std::format("{}: errors in {}", title, time ? units.name(util::Quantity::time) : "% of the real value"));
            const auto row = [&](const std::string &at, const std::string &between, std::optional<std::size_t> voltage)
            {
                const auto linear = errors.statistics(quantity, Method::LINEAR, voltage), log = errors.statistics(quantity, Method::LOG, voltage);
                if (!linear || !log)
                    return;
                const Errors::Statistics &chosen = choice && model.method == Method::LOG ? *log : *linear;
                std::vector<std::string> cells{at, between, std::to_string(linear->count), shown(linear->median), shown(linear->p95), shown(linear->max)};
                for (const double x : {log->median, log->p95, log->max})
                    cells.push_back(choice ? shown(x) : "");
                cells.push_back(percent(chosen.too_high));
                table.row(std::move(cells));
            };
            for (std::size_t i = 0; i < errors.volts().size(); ++i)
            {
                const double at = errors.volts()[i];
                // A library that was left out is itself at the voltage: between those next to it.
                const auto own = libraries.at(at);
                const std::size_t low = own ? *own - 1 : *libraries.below(at), high = own ? *own + 1 : low + 1;
                row(volts(at) + " V", std::format("{} and {} V", volts(libraries.volts[low]), volts(libraries.volts[high])), i);
            }
            if (errors.volts().size() > 1)
                row("all", "", std::nullopt);
        }
        return table.text() + std::format("Interpolation is {}. Margins: {}.\n", name(model.method), margins(model));
    }

    std::string voltage_model(const std::string &token, const le::StaVoltageModelData &model, const le::liberty::CompiledLibraries &libraries, const util::UserUnits &units, int digits)
    {
        std::string out = token + "\n";
        const auto line = [&](const char *what, const std::string &text) { out += std::format("  {:<14}{}\n", what, text); };
        line("Libraries", joined(model.library_names));
        line("Supplies", model.rails.empty() ? "the libraries' nominal voltage" : joined(model.rails));
        line("Range", std::format("{} to {} V, between libraries at most {} V apart", volts(model.voltage_min), volts(model.voltage_max), volts(model.max_gap)));
        line("Interpolation", name(model.method));
        line("Margins", margins(model));
        line("Measured", std::format("{} values of {} cell{}, against {}", model.points, model.cells, model.cells == 1 ? "" : "s",
                                     model.source == le::StaVoltageModelSource::SPICE ? "SPICE in " + model.run_directory : "each library left out in turn"));
        line("Made by", model.made_by);
        const auto usable = model::check_model_libraries(model, libraries);
        line("Usable", usable ? "yes" : std::format("no: [{}] {}", usable.error().id, usable.error().text));
        out += "\n";

        Table table({{"Errors of"}, {"Median", true}, {"95 %", true}, {"Largest", true}, {"Too high, %", true}});
        table.section("Errors in % of the real value, or in " + units.name(util::Quantity::time));
        const auto row = [&](const char *what, bool time, std::optional<double> median, std::optional<double> p95, std::optional<double> max, std::optional<double> too_high)
        {
            const auto shown = [&](double x) { return time ? number(units.to_user(util::Quantity::time, x), digits) : percent(x); };
            if (median && p95 && max && too_high)
                table.row({std::format("{}, {}", what, time ? units.name(util::Quantity::time) : "%"), shown(*median), shown(*p95), shown(*max), percent(*too_high)});
        };
        row("Delays", false, model.delay_median, model.delay_p95, model.delay_max, model.delay_too_high);
        row("Transition times", false, model.slew_median, model.slew_p95, model.slew_max, model.slew_too_high);
        row("Constraint times", true, model.constraint_median, model.constraint_p95, model.constraint_max, model.constraint_too_high);
        row("Pin capacitances", false, model.capacitance_median, model.capacitance_p95, model.capacitance_max, model.capacitance_too_high);
        return out + table.text();
    }
}
