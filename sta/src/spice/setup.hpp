#pragma once
// How SPICE correlation simulates (plan §5.16.1, STA-080): the StaSpiceSetup
// objects, their checks, and what one of them means at a corner.

#include "liberty/compiled.hpp"
#include "util/error.hpp"

#include <le/extension.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sta::spice
{
    /// @brief A device model file, whole (`.include`) or one section (`.lib`).
    struct ModelFile
    {
        std::string file;
        std::optional<std::string> section;
        bool operator==(const ModelFile &) const = default;
    };

    /// @brief A setup at one corner. Files have absolute paths: a simulator runs in
    /// another directory.
    struct Setup
    {
        le::StaSpiceSetupData data;
        /// @brief The command's words, %deck, %log and %dir still in them.
        std::vector<std::string> command;
        std::vector<std::string> cell_netlists;
        std::vector<ModelFile> models;
        double temperature = 25;
        /// @brief For a library cell on its own at another voltage than its library's: those
        /// supplies' voltages by name, and that of what has the library's nominal voltage.
        std::map<std::string, double, std::less<>> voltages;
        std::optional<double> voltage;
        /// @brief The netlists' node of each supply net that has one.
        std::map<std::string, std::string> supply_nodes;
        /// @brief By cell, then Liberty pin: the .subckt's port.
        std::map<std::string, std::map<std::string, std::string>> pin_maps;
    };

    std::optional<le::StaSpiceSetupId> find_setup(const le::Root &root, std::string_view name);

    /// @brief STA-SPC-003 when the setup has no command and its simulator has no
    /// default one, STA-SPC-008 when either doesn't exist.
    Result<Setup> setup_at(const le::Root &root, le::StaSpiceSetupId setup, le::StaCornerId corner);

    /// @brief The setup for a library's cells on their own, at its nominal temperature.
    /// `corner` says which section of the device models: that of its StaSpiceCorner. With no
    /// corner (an invalid id) it is the one all corners with the library have, or the models'
    /// own if none has any; STA-SPC-018 when they have different ones.
    Result<Setup> library_setup(const le::Root &root, le::StaSpiceSetupId setup, le::StaCornerId corner, const liberty::CompiledLibrary &library);

    /// @brief The command of a simulator that is free to use, so that its command
    /// line is known; empty for the others, which sites usually wrap in their own.
    std::vector<std::string> default_command(le::StaSpiceSimulator simulator);

    /// @brief A setup's own command, or its simulator's. STA-SPC-003 when there is neither.
    Result<std::vector<std::string>> command_of(const le::StaSpiceSetupData &data);

    /// @brief A command for one deck: `deck` and `log` are paths, `directory`
    /// theirs.
    std::vector<std::string> command_for(const std::vector<std::string> &command, const std::string &deck, const std::string &log, const std::string &directory);

    /// @brief Registers the create and update checks (STA-SPC-001), and the
    /// delete check that keeps a corner a setup names (STA-SPC-002).
    void register_checks(le::ext::Registry &registry);
}
