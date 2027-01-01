#include "upf/library_choice.hpp"

#include "model/voltage_model.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace sta::power
{
    namespace
    {
        using le::liberty::CompiledCell;
        using le::liberty::CompiledLibrary;
        using le::liberty::CompiledPgPin;

        constexpr double same_volts = 1e-3;
        // Sums and differences of voltages that are the same.
        constexpr double rounding = 1e-9;

        bool same(double a, double b) { return same_voltage(a, b); }

        std::string shown(const CompiledCell &cell, const PinVolts &volts)
        {
            std::string out;
            for (std::size_t i = 0; i < volts.size(); ++i)
                if (volts[i])
                    out += std::format("{}{} at {:g} V", out.empty() ? "" : ", ", cell.pg_pins[i].name, *volts[i]);
            return out;
        }
    }

    bool same_voltage(double a, double b) { return std::abs(a - b) <= same_volts + rounding; }

    std::optional<double> characterized(const CompiledCell &cell, const std::string &pin)
    {
        const auto found = std::ranges::find(cell.pg_pins, pin, &CompiledPgPin::name);
        return found == cell.pg_pins.end() ? std::nullopt : found->voltage;
    }

    LibraryChooser::LibraryChooser(const le::Root &root, const le::liberty::CompiledLibraries &loaded, std::vector<const CompiledLibrary *> libraries, bool late, bool interpolate)
        : libraries_(std::move(libraries)), late_(late), interpolate_(interpolate)
    {
        if (!interpolate_)
            return;
        for (const le::StaVoltageModelId id : model::voltage_models(root))
        {
            Model one{.id = id, .data = *root.get_sta_voltage_model(id), .libraries = {}, .refused = {}};
            if (const auto usable = model::check_model_libraries(one.data, loaded); !usable)
                one.refused = usable.error().text;
            else
                for (const std::string &name : one.data.library_names)
                {
                    const auto found = std::ranges::find(libraries_, name, [](const CompiledLibrary *l) { return l->name(); });
                    if (found == libraries_.end())
                    {
                        one.refused = std::format("a voltage model needs library {}, which isn't one of the corner's", name);
                        one.libraries.clear();
                        break;
                    }
                    one.libraries.push_back(*found);
                }
            models_.push_back(std::move(one));
        }
    }

    const Result<LibraryChoice> &LibraryChooser::choose(const CompiledCell &cell, const PinVolts &volts, bool nearest)
    {
        const auto [at, added] = chosen_.try_emplace({cell.name, volts, nearest}, LibraryChoice{});
        if (added)
            at->second = work_out(cell, volts, nearest);
        return at->second;
    }

    Result<LibraryChoice> LibraryChooser::work_out(const CompiledCell &cell, const PinVolts &volts, bool nearest) const
    {
        std::string have;
        bool any = false;
        const CompiledLibrary *closest = nullptr;
        double least = 0, least_sum = 0;
        for (const CompiledLibrary *library : libraries_)
        {
            const CompiledCell *here = library->cell(cell.name);
            if (!here)
                continue;
            any = true;
            bool fits = true;
            std::string theirs;
            double most = 0, sum = 0;
            for (std::size_t i = 0; i < volts.size(); ++i)
                if (const auto v = characterized(*here, cell.pg_pins[i].name); v && volts[i])
                {
                    const double off = std::abs(*v - *volts[i]);
                    most = std::max(most, off);
                    sum += off;
                    fits = fits && same(*v, *volts[i]);
                    theirs += std::format("{}{:g}", theirs.empty() ? "" : "/", *v);
                }
            if (fits)
                return LibraryChoice{.library = library, .place = {}, .model = {}, .nearest = false};
            if (!closest || most < least - rounding || (most <= least + rounding && sum < least_sum - rounding))
            {
                closest = library;
                least = most;
                least_sum = sum;
            }
            have += std::format("{}{} ({} V)", have.empty() ? "" : ", ", library->name(), theirs);
        }
        if (!any)
            return LibraryChoice{};
        if (nearest)
            return LibraryChoice{.library = closest, .place = {}, .model = {}, .nearest = true};
        std::string why;
        for (const Model &model : models_)
            if (const auto found = between(model, cell, volts, why))
                return *found;
        std::string text = std::format("no library has cell {} with {}: there are {}", cell.name, shown(cell, volts), have);
        if (!interpolate_)
            text += "; read one for these voltages, or interpolate (sta_set_option voltage_scaling interpolate) with a voltage model of sta_analyze_voltage_scaling; or time it with the nearest library (create_sta_voltage_exception)";
        else if (why.empty())
            text += "; no voltage model is for these libraries and supplies: make one with sta_analyze_voltage_scaling";
        else
            text += "; " + why;
        return fail("STA-UPF-021", text);
    }

    std::optional<LibraryChoice> LibraryChooser::between(const Model &model, const CompiledCell &cell, const PinVolts &volts, std::string &why) const
    {
        if (!model.refused.empty())
        {
            why = model.refused;
            return std::nullopt;
        }
        // The supplies the model is for have to have one voltage here, and the others the libraries'.
        std::optional<double> wanted;
        std::vector<double> theirs(model.libraries.size());
        for (std::size_t i = 0; i < volts.size(); ++i)
        {
            const CompiledPgPin &pin = cell.pg_pins[i];
            const bool changes = std::ranges::find(model.data.rails, pin.voltage_name) != model.data.rails.end();
            if (changes && volts[i])
            {
                if (wanted && !same(*wanted, *volts[i]))
                {
                    why = std::format("the voltage model is for supplies {} at one voltage", pin.voltage_name);
                    return std::nullopt;
                }
                wanted = wanted ? wanted : volts[i];
            }
            for (std::size_t l = 0; l < model.libraries.size(); ++l)
            {
                const CompiledCell *here = model.libraries[l]->cell(cell.name);
                if (!here)
                    return std::nullopt;
                const auto v = characterized(*here, pin.name);
                if (changes)
                {
                    if (!v)
                        return std::nullopt;
                    theirs[l] = *v;
                }
                else if (v && volts[i] && !same(*v, *volts[i]))
                    return std::nullopt;
            }
        }
        if (!wanted)
            return std::nullopt;
        if (*wanted < model.data.voltage_min - rounding || *wanted > model.data.voltage_max + rounding)
        {
            why = std::format("{:g} V is outside what the voltage model was measured for, {:g} to {:g} V", *wanted, model.data.voltage_min, model.data.voltage_max);
            return std::nullopt;
        }
        for (std::size_t l = 1; l < theirs.size(); ++l)
        {
            if (*wanted < theirs[l - 1] || *wanted > theirs[l])
                continue;
            if (theirs[l] - theirs[l - 1] > model.data.max_gap + rounding)
            {
                why = std::format("libraries {} and {} are {:g} V apart, and the voltage model was measured for {:g} V at most", model.libraries[l - 1]->name(), model.libraries[l]->name(),
                                  theirs[l] - theirs[l - 1], model.data.max_gap);
                return std::nullopt;
            }
            return LibraryChoice{.library = model.libraries[l - 1],
                                 .place = delaycalc::VoltagePlace{.below = model.libraries[l - 1],
                                                                  .above = model.libraries[l],
                                                                  .volts = *wanted,
                                                                  .volts_below = theirs[l - 1],
                                                                  .volts_above = theirs[l],
                                                                  .method = model.data.method,
                                                                  .margin = late_ ? model.data.late_margin : -model.data.early_margin},
                                 .model = model.id,
                                 .nearest = false};
        }
        return std::nullopt;
    }
}
