#include "spice/setup.hpp"

#include "util/tcl_list.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <format>
#include <utility>

namespace sta::spice
{
    namespace
    {
        using Refusal = std::optional<std::string>;
        Refusal refuse(const std::string &text) { return "[STA-SPC-001] " + text; }

        std::string absolute(const std::string &file)
        {
            std::error_code error;
            const std::filesystem::path path = std::filesystem::absolute(file, error);
            return error ? file : path.lexically_normal().string();
        }

        template <typename T>
        void set(std::optional<T> &field, const std::optional<T> &change, bool clear)
        {
            if (clear)
                field.reset();
            else if (change)
                field = change;
        }
        template <typename T>
        void set(T &field, const std::optional<T> &change)
        {
            if (change)
                field = *change;
        }

        Refusal check(const le::StaSpiceSetupData &d)
        {
            const auto bad = [&](const std::string &text) { return refuse(std::format("SPICE setup {}: {}", d.name, text)); };
            for (const auto &[value, name] : {std::pair{d.step, "step"}, {d.time_limit, "time_limit"}, {d.pushout, "pushout"}, {d.resolution, "resolution"}})
                if (!(value > 0) || !std::isfinite(value))
                    return bad(std::format("{} must be more than 0", name));
            if (!(d.glitch_threshold > 0 && d.glitch_threshold < 1))
                return bad("glitch_threshold must be between 0 and 1");
            for (const std::string &file : d.cell_netlists)
                if (file.empty())
                    return bad("a file in cell_netlists has no name");
            if (!d.command)
                return std::nullopt;
            const auto words = util::split_tcl_list(*d.command);
            if (!words)
                return bad("command isn't a list: " + words.error().text);
            if (words->empty() || words->front().empty())
                return bad("command is empty");
            for (const std::string &word : *words)
                if (word.contains("%deck"))
                    return std::nullopt;
            return bad("command doesn't have %deck, so it wouldn't know what to simulate");
        }

        // A deck has these names on lines of their own, so white space would
        // split them.
        bool is_word(const std::string &name) { return !name.empty() && name.find_first_of(" \t\r\n") == std::string::npos; }

        Refusal check(const le::StaSpiceModelData &d)
        {
            if (d.file.empty())
                return refuse("a SPICE model needs a file");
            if (d.section && !is_word(*d.section))
                return refuse(std::format("SPICE model {}: a section is one word", d.file));
            return std::nullopt;
        }

        // Whether another child of the setup has the same key. An update leaves it
        // out when the key stays.
        template <typename Ids, typename Get, typename Same>
        bool taken(const Ids &ids, Get get, Same same)
        {
            for (const auto &id : ids)
                if (const auto *d = get(id); d && same(*d))
                    return true;
            return false;
        }

        Refusal check(const le::Root &root, const le::StaSpiceCornerData &d, bool new_key)
        {
            const le::StaCornerData *corner = root.get_sta_corner(d.corner);
            if (!corner)
                return refuse("a SPICE corner needs a corner that exists");
            if (d.section && !is_word(*d.section))
                return refuse(std::format("SPICE corner {}: a section is one word", corner->name));
            if (d.temperature && !(*d.temperature > -273.15 && std::isfinite(*d.temperature)))
                return refuse(std::format("SPICE corner {}: the temperature is below absolute zero", corner->name));
            if (new_key && taken(root.get_sta_spice_setup_corners(d.setup), [&](auto id) { return root.get_sta_spice_corner(id); }, [&](const auto &o) { return o.corner == d.corner; }))
                return refuse(std::format("the SPICE setup already has corner {}", corner->name));
            return std::nullopt;
        }

        Refusal check(const le::Root &root, const le::StaSpiceSupplyData &d, bool new_key)
        {
            if (!is_word(d.supply) || !is_word(d.node))
                return refuse("a SPICE supply needs a supply net and a node, one word each");
            if (new_key && taken(root.get_sta_spice_setup_supplies(d.setup), [&](auto id) { return root.get_sta_spice_supply(id); }, [&](const auto &o) { return o.supply == d.supply; }))
                return refuse(std::format("the SPICE setup already has a node for supply {}", d.supply));
            return std::nullopt;
        }

        Refusal check(const le::Root &root, const le::StaSpicePinMapData &d, bool new_key)
        {
            if (!is_word(d.cell) || !is_word(d.pin) || !is_word(d.spice_pin))
                return refuse("a SPICE pin map needs a cell, a pin and a spice_pin, one word each");
            if (new_key &&
                taken(root.get_sta_spice_setup_pin_maps(d.setup), [&](auto id) { return root.get_sta_spice_pin_map(id); }, [&](const auto &o) { return o.cell == d.cell && o.pin == d.pin; }))
                return refuse(std::format("the SPICE setup already maps pin {} of {}", d.pin, d.cell));
            return std::nullopt;
        }
    }

    std::optional<le::StaSpiceSetupId> find_setup(const le::Root &root, std::string_view name)
    {
        const le::StaSpiceSetupId id = root.get_sta_spice_setup_by_name(std::string(name));
        return root.get_sta_spice_setup(id) ? std::optional(id) : std::nullopt;
    }

    std::vector<std::string> default_command(le::StaSpiceSimulator simulator)
    {
        switch (simulator)
        {
        case le::StaSpiceSimulator::NGSPICE:
            return {"ngspice", "-b", "-o", "%log", "%deck"};
        case le::StaSpiceSimulator::XYCE:
            return {"Xyce", "-l", "%log", "%deck"};
        case le::StaSpiceSimulator::HSPICE:
        case le::StaSpiceSimulator::SPECTRE:
            break;
        }
        return {};
    }

    Result<std::vector<std::string>> command_of(const le::StaSpiceSetupData &data)
    {
        if (data.command)
            return util::split_tcl_list(*data.command);
        std::vector<std::string> out = default_command(data.simulator);
        if (out.empty())
            return fail("STA-SPC-003", std::format("SPICE setup {} needs a command: STA knows only ngspice's and Xyce's", data.name));
        return out;
    }

    namespace
    {
        const le::StaSpiceCornerData *spice_corner(const le::Root &root, le::StaSpiceSetupId setup, le::StaCornerId corner)
        {
            for (const auto &id : root.get_sta_spice_setup_corners(setup))
                if (const auto *d = root.get_sta_spice_corner(id); d && d->corner == corner)
                    return d;
            return nullptr;
        }

        Result<Setup> filled(const le::Root &root, le::StaSpiceSetupId setup, const std::optional<std::string> &section, double temperature)
        {
            const le::StaSpiceSetupData &data = *root.get_sta_spice_setup(setup);
            Setup out{.data = data, .command = {}, .cell_netlists = {}, .models = {}, .temperature = temperature, .voltages = {}, .voltage = {}, .supply_nodes = {}, .pin_maps = {}};
            auto command = command_of(data);
            if (!command)
                return std::unexpected(command.error());
            out.command = std::move(*command);
            for (const std::string &file : data.cell_netlists)
                out.cell_netlists.push_back(absolute(file));
            for (const auto &id : root.get_sta_spice_setup_models(setup))
                if (const auto *d = root.get_sta_spice_model(id))
                    out.models.push_back({absolute(d->file), d->section && section ? section : d->section});
            for (const auto &id : root.get_sta_spice_setup_supplies(setup))
                if (const auto *d = root.get_sta_spice_supply(id))
                    out.supply_nodes[d->supply] = d->node;
            for (const auto &id : root.get_sta_spice_setup_pin_maps(setup))
                if (const auto *d = root.get_sta_spice_pin_map(id))
                    out.pin_maps[d->cell][d->pin] = d->spice_pin;
            return out;
        }
    }

    Result<Setup> setup_at(const le::Root &root, le::StaSpiceSetupId setup, le::StaCornerId corner)
    {
        const le::StaCornerData *at = root.get_sta_corner(corner);
        if (!root.get_sta_spice_setup(setup) || !at)
            return fail("STA-SPC-008", at ? "the SPICE setup doesn't exist" : "the corner doesn't exist");
        const le::StaSpiceCornerData *own = spice_corner(root, setup, corner);
        return filled(root, setup, own ? own->section : std::nullopt, own ? own->temperature.value_or(at->temperature) : at->temperature);
    }

    Result<Setup> library_setup(const le::Root &root, le::StaSpiceSetupId setup, le::StaCornerId corner, const le::liberty::CompiledLibrary &library)
    {
        if (!root.get_sta_spice_setup(setup))
            return fail("STA-SPC-008", "the SPICE setup doesn't exist");
        const le::StaSpiceCornerData *chosen = spice_corner(root, setup, corner);
        if (!root.get_sta_corner(corner))
            for (const auto &id : root.get_sta_spice_setup_corners(setup))
            {
                const auto *d = root.get_sta_spice_corner(id);
                const le::StaCornerData *c = d ? root.get_sta_corner(d->corner) : nullptr;
                if (!c)
                    continue;
                const auto has = [&](const std::vector<std::string> &names) { return std::ranges::find(names, library.name()) != names.end(); };
                if (!has(c->library_names) && !has(c->early_library_names) && !has(c->late_library_names))
                    continue;
                if (chosen && chosen->section != d->section)
                    return fail("STA-SPC-018", std::format("library {} is in corners {} and {}, which have different sections of the device models: say which with -corner", library.name(),
                                                           root.get_sta_corner(chosen->corner)->name, c->name));
                chosen = d;
            }
        return filled(root, setup, chosen ? chosen->section : std::nullopt, library.data().nom_temperature);
    }

    std::vector<std::string> command_for(const std::vector<std::string> &command, const std::string &deck, const std::string &log, const std::string &directory)
    {
        const std::array<std::pair<std::string_view, const std::string *>, 3> names{{{"%deck", &deck}, {"%log", &log}, {"%dir", &directory}}};
        std::vector<std::string> out;
        for (const std::string &word : command)
        {
            // One pass, so a % in a path stays.
            std::string &made = out.emplace_back();
            for (std::size_t i = 0; i < word.size();)
            {
                bool replaced = false;
                for (const auto &[name, value] : names)
                    if (!replaced && word.compare(i, name.size(), name) == 0)
                    {
                        made += *value;
                        i += name.size();
                        replaced = true;
                    }
                if (!replaced)
                    made += word[i++];
            }
        }
        return out;
    }

    void register_checks(le::ext::Registry &registry)
    {
        registry.add_create_check<le::StaSpiceSetupData>([](const le::Root &, const le::StaSpiceSetupData &d) { return check(d); });
        registry.add_update_check<le::StaSpiceSetupData, le::StaSpiceSetupChanges>(
            [](const le::Root &, const le::StaSpiceSetupData &d, const le::StaSpiceSetupChanges &x)
            {
                le::StaSpiceSetupData n = d;
                set(n.command, x.command, x.clear_command);
                set(n.cell_netlists, x.cell_netlists);
                set(n.step, x.step);
                set(n.time_limit, x.time_limit);
                set(n.pushout, x.pushout);
                set(n.glitch_threshold, x.glitch_threshold);
                set(n.resolution, x.resolution);
                return check(n);
            });
        registry.add_create_check<le::StaSpiceModelData>([](const le::Root &, const le::StaSpiceModelData &d) { return check(d); });
        registry.add_update_check<le::StaSpiceModelData, le::StaSpiceModelChanges>(
            [](const le::Root &, const le::StaSpiceModelData &d, const le::StaSpiceModelChanges &x)
            {
                le::StaSpiceModelData n = d;
                set(n.file, x.file);
                set(n.section, x.section, x.clear_section);
                return check(n);
            });
        registry.add_create_check<le::StaSpiceCornerData>([](const le::Root &root, const le::StaSpiceCornerData &d) { return check(root, d, true); });
        registry.add_update_check<le::StaSpiceCornerData, le::StaSpiceCornerChanges>(
            [](const le::Root &root, const le::StaSpiceCornerData &d, const le::StaSpiceCornerChanges &x)
            {
                le::StaSpiceCornerData n = d;
                set(n.corner, x.corner);
                set(n.section, x.section, x.clear_section);
                set(n.temperature, x.temperature, x.clear_temperature);
                return check(root, n, n.corner != d.corner);
            });
        registry.add_create_check<le::StaSpiceSupplyData>([](const le::Root &root, const le::StaSpiceSupplyData &d) { return check(root, d, true); });
        registry.add_update_check<le::StaSpiceSupplyData, le::StaSpiceSupplyChanges>(
            [](const le::Root &root, const le::StaSpiceSupplyData &d, const le::StaSpiceSupplyChanges &x)
            {
                le::StaSpiceSupplyData n = d;
                set(n.supply, x.supply);
                set(n.node, x.node);
                return check(root, n, n.supply != d.supply);
            });
        registry.add_create_check<le::StaSpicePinMapData>([](const le::Root &root, const le::StaSpicePinMapData &d) { return check(root, d, true); });
        registry.add_update_check<le::StaSpicePinMapData, le::StaSpicePinMapChanges>(
            [](const le::Root &root, const le::StaSpicePinMapData &d, const le::StaSpicePinMapChanges &x)
            {
                le::StaSpicePinMapData n = d;
                set(n.cell, x.cell);
                set(n.pin, x.pin);
                set(n.spice_pin, x.spice_pin);
                return check(root, n, n.cell != d.cell || n.pin != d.pin);
            });
        registry.add_delete_check<le::StaCornerId>(
            [](const le::Root &root, le::StaCornerId id) -> std::optional<std::string>
            {
                std::optional<std::string> refusal;
                root.search_sta_spice_corner(
                    [&](const le::Root &, le::StaSpiceCornerId, const le::StaSpiceCornerData &d)
                    {
                        if (const auto *setup = root.get_sta_spice_setup(d.setup); setup && d.corner == id && !refusal)
                            refusal = std::format("[STA-SPC-002] SPICE setup {} has corner {}; delete its StaSpiceCorner first", setup->name, root.get_sta_corner(id)->name);
                        return false;
                    });
                return refusal;
            });
    }
}
