#include "sdc/command_table.hpp"

#include "graph/timing_graph.hpp"
#include "model/mode.hpp"
#include "util/tcl_list.hpp"

#include <format>

namespace sta::sdc
{
    util::UserUnits SdcContext::units() const { return model::mode_units(mode_data()); }

    std::shared_ptr<const graph::TimingGraph> SdcContext::graph() const
    {
        if (!netlist_)
            return nullptr;
        if (graph_)
            if (auto shared = graph_(); shared && shared->netlist_ptr() == netlist_)
                return shared;
        auto built = graph::TimingGraph::build(netlist_);
        built->levelize();
        return built;
    }

    Result<std::int64_t> SdcContext::next_sequence()
    {
        const std::int64_t next = mode_data().last_sequence + 1;
        le::StaModeChanges changes;
        changes.last_sequence = static_cast<int>(next);
        if (auto updated = view_.update_sta_mode(mode_, changes); !updated)
            return fail("STA-SDC-018", updated.error());
        return next;
    }

    void SdcContext::report(std::string_view id, util::Severity severity, std::string text)
    {
        if (messages_)
            messages_->report(std::string(id), severity, std::move(text), source_);
    }

    void CommandTable::add(Command command)
    {
        const std::string name = command.name;
        commands_.insert_or_assign(name, std::move(command));
    }

    const Command *CommandTable::find(std::string_view name) const
    {
        auto it = commands_.find(name);
        return it == commands_.end() ? nullptr : &it->second;
    }

    std::vector<std::string> CommandTable::names() const
    {
        std::vector<std::string> out;
        for (const auto &[name, command] : commands_)
            out.push_back(name);
        return out;
    }

    Result<std::string> exec(const CommandTable &table, SdcContext &context, std::span<const std::string> words)
    {
        if (words.empty())
            return fail("STA-SDC-001", "empty command");
        const Command *command = table.find(words[0]);
        if (!command)
            return fail("STA-SDC-001", std::format("{} isn't an SDC command STA knows", words[0]));
        if (command->ignored)
        {
            context.report("STA-SDC-020", util::Severity::info, std::format("{} is a synthesis command; ignored", command->name));
            return std::string();
        }
        auto parsed = parse(command->spec, words, context.units(), context.sdc_version());
        if (!parsed)
            return std::unexpected(parsed.error());
        for (const Error &warning : parsed->warnings())
            context.report(warning.id, util::Severity::warning, warning.text);
        return command->handler(*parsed, context);
    }

    Result<std::string> exec(const CommandTable &table, SdcContext &context, std::string_view cmdline)
    {
        auto words = util::split_tcl_list(cmdline);
        if (!words)
            return fail("STA-SDC-005", std::format("malformed command: {}", cmdline));
        return exec(table, context, *words);
    }

    const CommandTable &sdc_commands()
    {
        static const CommandTable table = []
        {
            CommandTable t;
            register_general(t);
            register_objects(t);
            register_clocks(t);
            register_io(t);
            register_exceptions(t);
            register_conditions(t);
            register_removes(t);
            return t;
        }();
        return table;
    }
}
