#pragma once
// The SDC command table (plan §5.4.1): each command's argument spec and its
// handler, run in a mode's SdcContext with no Tcl, so tests can run any SDC
// command on a session. The Tcl layer aliases every name in a mode's
// interpreter to ::sta::_sdc_dispatch, which calls exec().

#include "netlist/flat_netlist.hpp"
#include "sdc/args.hpp"
#include "util/error.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace sta::graph
{
    class TimingGraph;
}

namespace sta::sdc
{
    /// @brief Where an SDC command runs: its mode, its write view (joining the
    /// command's undo step), the linked netlist and where to report.
    class SdcContext
    {
    public:
        SdcContext(le::ext::WriteView &view, le::StaModeId mode, std::shared_ptr<const netlist::FlatNetlist> netlist,
                   util::MessageLog *messages = nullptr, std::string source = {})
            : view_(view), mode_(mode), netlist_(std::move(netlist)), messages_(messages), source_(std::move(source))
        {
        }

        le::ext::WriteView &view() { return view_; }
        const le::ext::WriteView &view() const { return view_; }
        const le::Root &root() const { return view_.root(); }
        le::StaModeId mode() const { return mode_; }
        const le::StaModeData &mode_data() const { return *view_.root().get_sta_mode(mode_); }
        /// @brief The mode's units (set_units), read afresh each call.
        util::UserUnits units() const;
        /// @brief The linked netlist; null when no design was linked.
        const netlist::FlatNetlist *netlist() const { return netlist_.get(); }
        /// @brief The loaded libraries: those set, else the netlist's; may be null.
        const le::liberty::CompiledLibraries *libraries() const
        {
            return libraries_ ? libraries_.get() : netlist_ ? &netlist_->libraries() : nullptr;
        }
        void set_libraries(std::shared_ptr<const le::liberty::CompiledLibraries> libraries) { libraries_ = std::move(libraries); }
        /// @brief The cells the linked netlist's leaves have: those set, else those
        /// it was linked with. Only with a netlist.
        const netlist::LeafCells &leaf_cells() const { return leaf_cells_ ? *leaf_cells_ : *netlist_->linked_cells(); }
        void set_leaf_cells(std::shared_ptr<const netlist::LeafCells> cells) { leaf_cells_ = std::move(cells); }
        /// @brief The linked netlist's timing graph, for the queries that follow
        /// clocks: from the engine when it was given, else built here. Null
        /// with no netlist.
        std::shared_ptr<const graph::TimingGraph> graph() const;
        void set_graph(std::function<std::shared_ptr<const graph::TimingGraph>()> graph) { graph_ = std::move(graph); }
        /// @brief file:line of the command, or empty (interactive).
        const std::string &source() const { return source_; }
        /// @brief The sdc_version the file declares (set_sdc_version), else the mode's.
        std::string sdc_version() const { return sdc_version_.empty() ? mode_data().sdc_version : sdc_version_; }
        void set_sdc_version(std::string version) { sdc_version_ = std::move(version); }
        /// @brief The next sequence number of the mode's constraints: every
        /// constraint a command makes takes one, in order (plan §5.4.4).
        Result<std::int64_t> next_sequence();
        void report(std::string_view id, util::Severity severity, std::string text);

    private:
        le::ext::WriteView &view_;
        le::StaModeId mode_;
        std::shared_ptr<const netlist::FlatNetlist> netlist_;
        util::MessageLog *messages_;
        std::string source_;
        std::string sdc_version_;
        std::shared_ptr<const le::liberty::CompiledLibraries> libraries_;
        std::shared_ptr<const netlist::LeafCells> leaf_cells_;
        std::function<std::shared_ptr<const graph::TimingGraph>()> graph_;
    };

    using Handler = std::function<Result<std::string>(const ParsedArgs &, SdcContext &)>;

    struct Command
    {
        std::string name;
        ArgSpec spec;
        Handler handler;
    };

    class CommandTable
    {
    public:
        void add(Command command);
        const Command *find(std::string_view name) const;
        /// @brief Every command name, sorted.
        std::vector<std::string> names() const;

    private:
        std::map<std::string, Command, std::less<>> commands_;
    };

    /// @brief Runs one command: `words` are its name and already-substituted
    /// arguments. Unknown names are STA-SDC-001. The result is the command's
    /// Tcl result (empty for most).
    Result<std::string> exec(const CommandTable &table, SdcContext &context, std::span<const std::string> words);
    /// @brief exec() of a command line, split as a Tcl list.
    Result<std::string> exec(const CommandTable &table, SdcContext &context, std::string_view cmdline);

    /// @brief SDC's commands: built once, every group registered. SDC's and no
    /// others, with SDC's options and no others (tests/unit/sdc_only_test.cpp).
    const CommandTable &sdc_commands();
    /// @brief The general commands (STA-030).
    void register_general(CommandTable &table);
    /// @brief The object queries (STA-031).
    void register_objects(CommandTable &table);
    /// @brief The clock commands (STA-032).
    void register_clocks(CommandTable &table);
    /// @brief The I/O delay and environment commands (STA-033).
    void register_io(CommandTable &table);
    /// @brief Timing exceptions and group_path (STA-034).
    void register_exceptions(CommandTable &table);
    /// @brief Operating conditions, wire load, multi-voltage, power and area (STA-035).
    void register_conditions(CommandTable &table);
}
