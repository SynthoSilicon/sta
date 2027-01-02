#include "results/voltage_models.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "model/voltage_model.hpp"
#include "report/common.hpp"
#include "report/version.hpp"
#include "report/voltage_models.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <utility>

namespace sta::results
{
    namespace
    {
        using T = sdc::ArgType;
        using Errors = delaycalc::VoltageErrors;

        sdc::FlagSpec flag(const char *name, T type, bool required = false) { return {.name = name, .type = type, .unit = {}, .required = required, .since = {}}; }

        util::UserUnits session_units(const le::ext::ReadView &view)
        {
            util::UserUnits units;
            units.set_scale(util::Quantity::time, model::shown_unit(util::Quantity::time, le::StaModeData{}, view.user_units()));
            return units;
        }

        // The names of -libraries: by token where they are loaded, else as they are.
        std::vector<std::string> library_names(const le::ext::ReadView &view, const std::vector<std::string> &words)
        {
            std::vector<std::string> out;
            for (const std::string &word : words)
            {
                const auto token = view.resolve_token<le::LibertyLibraryId>(word);
                const le::LibertyLibraryData *library = token ? view.root().get_liberty_library(*token) : nullptr;
                out.push_back(library ? library->name : word);
            }
            return out;
        }

        // The models of -libraries, those that have all of them; or every one.
        Result<std::vector<le::StaVoltageModelId>> wanted_models(const le::ext::ReadView &view, const sdc::ParsedArgs &args)
        {
            std::vector<le::StaVoltageModelId> out = model::voltage_models(view.root());
            if (!args.has("-libraries"))
                return out;
            const std::vector<std::string> names = library_names(view, args.list("-libraries"));
            std::erase_if(out,
                          [&](le::StaVoltageModelId id)
                          {
                              const auto &own = view.root().get_sta_voltage_model(id)->library_names;
                              return !std::ranges::all_of(names, [&](const std::string &name) { return std::ranges::contains(own, name); });
                          });
            if (out.empty())
                return fail("STA-UPF-026", std::format("no voltage model has the libraries {}", report::joined(names)));
            return out;
        }
    }

    const le::liberty::CompiledLibrary *named_library(const le::ext::ReadView &view, const le::liberty::CompiledLibraries &libraries, const std::string &word)
    {
        const auto token = view.resolve_token<le::LibertyLibraryId>(word);
        for (const auto &library : libraries.libraries())
            if (token ? library->id() == *token : library->name() == word)
                return library.get();
        return nullptr;
    }

    Result<le::StaVoltageModelData> make_voltage_model(const delaycalc::VoltageLibraries &libraries, const delaycalc::Measured &measured, double low, double high,
                                                       le::StaVoltageModelSource source, const std::string &run_directory, const std::string &made_by)
    {
        const le::StaVoltageMethod method = measured.errors.method();
        const auto delay = measured.errors.statistics(Errors::delay, method), slew = measured.errors.statistics(Errors::slew, method);
        if (!delay || !slew)
            return fail("STA-UPF-024", std::format("nothing to measure interpolation with: no {} was compared", delay ? "transition time" : "delay"));
        const Errors::Margins margins = measured.errors.margins(method);
        if (margins.early >= 1 || margins.late >= 1)
            return fail("STA-UPF-024", std::format("interpolated values are off by as much as themselves (margins of {:.3g} early and {:.3g} late): the libraries are too far apart in voltage",
                                                   margins.early, margins.late));
        le::StaVoltageModelData out{};
        for (const le::liberty::CompiledLibrary *library : libraries.libraries)
        {
            out.library_names.push_back(library->name());
            out.library_files.push_back(library->data().file);
            out.library_hashes.push_back(library->data().sha256);
        }
        out.rails = libraries.rails;
        out.voltage_min = low;
        out.voltage_max = high;
        out.max_gap = measured.max_gap;
        out.method = method;
        out.source = source;
        out.run_directory = run_directory;
        out.made_by = made_by;
        const auto put = [](const Errors::Statistics &from, auto &median, auto &p95, auto &max, auto &too_high)
        {
            median = from.median;
            p95 = from.p95;
            max = from.max;
            too_high = from.too_high;
        };
        put(*delay, out.delay_median, out.delay_p95, out.delay_max, out.delay_too_high);
        put(*slew, out.slew_median, out.slew_p95, out.slew_max, out.slew_too_high);
        if (const auto constraint = measured.errors.statistics(Errors::constraint, method))
            put(*constraint, out.constraint_median, out.constraint_p95, out.constraint_max, out.constraint_too_high);
        if (const auto capacitance = measured.errors.statistics(Errors::capacitance, method))
            put(*capacitance, out.capacitance_median, out.capacitance_p95, out.capacitance_max, out.capacitance_too_high);
        out.early_margin = margins.early;
        out.late_margin = margins.late;
        out.cells = static_cast<int>(measured.cells);
        out.points = static_cast<int>(measured.errors.count());
        return out;
    }

    Result<AnalysedVoltages> analyze_voltage_scaling(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args)
    {
        const std::string command = "sta_analyze_voltage_scaling";
        static const sdc::ArgSpec spec{.flags = {flag("-libraries", T::list, true), flag("-cells", T::list)}, .positionals = {}, .exclusive = {}};
        const auto parsed = report::parse(spec, command, args);
        if (!parsed)
            return std::unexpected(parsed.error());
        const std::vector<std::string> cells = parsed->has("-cells") ? parsed->list("-cells") : std::vector<std::string>{"*"};
        std::vector<util::Pattern> patterns;
        for (const std::string &cell : cells)
        {
            auto pattern = util::Pattern::make(cell);
            if (!pattern)
                return std::unexpected(pattern.error());
            patterns.push_back(std::move(*pattern));
        }

        std::shared_ptr<const le::liberty::CompiledLibraries> libraries; // (keeps those below)
        std::vector<const le::liberty::CompiledLibrary *> chosen;
        util::UserUnits units;
        int digits = 3;
        {
            const le::ext::ReadView view = ctx.read();
            libraries = engine.libraries(view.root());
            units = session_units(view);
            digits = model::options(view.root()).report_digits;
            for (const std::string &word : parsed->list("-libraries"))
            {
                const le::liberty::CompiledLibrary *library = named_library(view, *libraries, word);
                if (!library)
                    return fail("STA-UPF-024", std::format("no Liberty library is named {}", word));
                if (!std::ranges::contains(chosen, library))
                    chosen.push_back(library);
            }
        }
        const auto set = delaycalc::voltage_libraries(chosen, patterns);
        if (!set)
            return std::unexpected(set.error());
        if (set->libraries.size() < 3)
            return fail("STA-UPF-024", "leaving a library out needs three or more. With two, measure at voltages between them: sta_run_spice_library_check -voltages");

        const delaycalc::Measured measured = delaycalc::leave_one_out(*set, patterns);
        std::vector<std::string> names;
        for (const le::liberty::CompiledLibrary *library : set->libraries)
            names.push_back(library->name());
        std::vector<std::string> made_by{command, "-libraries", util::join_tcl_list(names)};
        if (parsed->has("-cells"))
            made_by.insert(made_by.end(), {"-cells", util::join_tcl_list(cells)});
        const auto data = make_voltage_model(*set, measured, set->volts.front(), set->volts.back(), le::StaVoltageModelSource::LEAVE_ONE_OUT, "", util::join_tcl_list(made_by));
        if (!data)
            return std::unexpected(data.error());
        if (measured.unmatched)
            engine.messages().report("STA-UPF-025", util::Severity::warning,
                                     std::format("{} table(s) have no equal in a library next to theirs and weren't compared; the first is {}", measured.unmatched, measured.first_unmatched));

        AnalysedVoltages out;
        {
            le::ext::WriteView view = ctx.write(util::join_tcl_list(made_by));
            const auto id = model::store_voltage_model(view, *data);
            if (!id)
            {
                view.fail();
                return std::unexpected(id.error());
            }
            out.token = view.format_token(*id);
        }
        out.text = report::voltage_errors(*set, measured, *data, units, digits);
        return out;
    }

    Result<std::string> set_voltage_model(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args)
    {
        const auto data = model::parse_voltage_model({args.begin(), args.end()});
        if (!data)
            return std::unexpected(data.error());
        {
            const le::ext::ReadView view = ctx.read();
            // One that isn't loaded is checked when the model is used.
            if (const auto same = model::check_model_libraries(*data, *engine.libraries(view.root()), false); !same)
                return std::unexpected(same.error());
        }
        le::ext::WriteView view = ctx.write("sta_set_voltage_model");
        const auto id = model::store_voltage_model(view, *data);
        if (!id)
        {
            view.fail();
            return std::unexpected(id.error());
        }
        return view.format_token(*id);
    }

    Result<std::string> write_voltage_models(le::ext::ExtensionContext &ctx, std::span<const std::string> args, const std::string &date)
    {
        static const sdc::ArgSpec spec{.flags = {flag("-libraries", T::list)}, .positionals = {{.name = "file", .type = T::string, .unit = {}, .required = true}}, .exclusive = {}};
        const auto parsed = report::parse(spec, "sta_write_voltage_models", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        std::string text = std::format("# Voltage models, written by sta {} on {}; read them with source.\n# In volts and seconds.\n", report::version, date);
        {
            const le::ext::ReadView view = ctx.read();
            const auto models = wanted_models(view, *parsed);
            if (!models)
                return std::unexpected(models.error());
            if (models->empty())
                return fail("STA-UPF-026", "there is no voltage model to write");
            for (const le::StaVoltageModelId id : *models)
                text += model::voltage_model_command(*view.root().get_sta_voltage_model(id));
        }
        const std::string file = parsed->text("file");
        std::ofstream out(file, std::ios::binary);
        out << text;
        out.close();
        if (!out)
            return fail("STA-RPT-005", std::format("can't write {}", file));
        return file;
    }

    Result<std::string> show_voltage_models(le::ext::ExtensionContext &ctx, Engine &engine, std::span<const std::string> args)
    {
        static const sdc::ArgSpec spec{.flags = {flag("-libraries", T::list)}, .positionals = {}, .exclusive = {}};
        const auto parsed = report::parse(spec, "sta_show_voltage_models", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        const le::ext::ReadView view = ctx.read();
        const auto models = wanted_models(view, *parsed);
        if (!models)
            return std::unexpected(models.error());
        if (models->empty())
            return "No voltage models: sta_analyze_voltage_scaling makes them.\n";
        const auto libraries = engine.libraries(view.root());
        std::string out;
        for (const le::StaVoltageModelId id : *models)
            out += report::voltage_model(view.format_token(id), *view.root().get_sta_voltage_model(id), *libraries, session_units(view), model::options(view.root()).report_digits);
        return out;
    }
}
