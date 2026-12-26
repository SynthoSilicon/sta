#pragma once
// What a report calls a timing path's pins, cells, nets and clocks: as the design
// and its libraries have them, or as a snapshot stored them.

#include "search/paths.hpp"
#include "search/pulses.hpp"
#include "search/slacks.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <string>

namespace sta::report
{
    inline const char *edge_name(int rf) { return rf == delaycalc::rise ? "rise" : "fall"; }
    inline const char *check_side(int mm) { return mm == delaycalc::late ? "setup" : "hold"; }

    /// @brief The kinds of check, in a report's order: a path's CheckClass by its side,
    /// then the clocks' own checks by PulseKind. Each has its own list, so that none
    /// is hidden behind another's worse slack.
    inline constexpr std::size_t path_kinds = 2 * search::check_classes;
    inline constexpr std::array<const char *, path_kinds + search::pulse_kinds> kind_names{
        "setup", "recovery", "clock gating setup", "data setup", "no-change setup", "hold", "removal", "clock gating hold", "data hold", "no-change hold",
        "high pulse width", "low pulse width", "minimum period", "largest skew"};
    inline std::size_t kind_of(const search::PulseCheck &c) { return path_kinds + static_cast<std::size_t>(c.kind); }

    /// @brief Of the vertices, clocks and groups in a search::TimingPath.
    class PathNames
    {
    public:
        virtual ~PathNames() = default;
        /// @brief A pin's or port's full name.
        virtual std::string name(graph::VertexId v) const = 0;
        /// @brief A pin's name on its cell; a port's name.
        virtual std::string pin(graph::VertexId v) const = 0;
        /// @brief The cell a pin is on; nothing for a port.
        virtual std::string reference(graph::VertexId v) const = 0;
        /// @brief The net a pin is on; nothing for none.
        virtual std::string net(graph::VertexId v) const = 0;
        /// @brief Whether the pin drives a net: only then a point has a fanout and a load.
        virtual bool drives(graph::VertexId v) const = 0;
        /// @brief Whether a point's delay is a cell's.
        virtual bool through_cell(const search::PathPoint &p) const = 0;
        virtual std::string clock(int c) const = 0;
        virtual double period(int c) const = 0;
        virtual std::string group(int g) const = 0;
        virtual search::CheckClass check_class(const search::Check &check) const = 0;
        /// @brief Whether the user gave a library check's time, or adds to it.
        virtual bool overridden(const search::Check &check) const = 0;

        /// @brief The arc between two pins of a cell: "u1/A -> Z".
        std::string arc(graph::VertexId from, graph::VertexId to) const { return name(from) + " -> " + pin(to); }
        /// @brief "clk rise".
        std::string clock_edge(int c, int edge) const { return c < 0 ? "none" : clock(c) + " " + edge_name(edge); }
        /// @brief A path's check, in kind_names.
        std::size_t kind(const search::Check &c) const { return (c.mm == delaycalc::late ? 0 : search::check_classes) + static_cast<std::size_t>(check_class(c)); }
        std::string check_name(const search::Check &c) const { return kind_names[kind(c)]; }
    };

    /// @brief Those of a scenario's timing, to use only while it is there.
    class LiveNames final : public PathNames
    {
    public:
        explicit LiveNames(const search::Slacks &slacks);
        std::string name(graph::VertexId v) const override;
        std::string pin(graph::VertexId v) const override;
        std::string reference(graph::VertexId v) const override;
        std::string net(graph::VertexId v) const override;
        bool drives(graph::VertexId v) const override;
        bool through_cell(const search::PathPoint &p) const override;
        std::string clock(int c) const override;
        double period(int c) const override;
        std::string group(int g) const override { return slacks_.group_name(g); }
        search::CheckClass check_class(const search::Check &check) const override { return search::check_class(graph_, check); }
        bool overridden(const search::Check &check) const override;

        /// @brief Its place in netlist().pins().
        netlist::Index pin_index(graph::VertexId v) const { return graph_.vertices()[v].pin; }
        const netlist::FlatPin &flat(graph::VertexId v) const;
        const netlist::FlatNetlist &netlist() const;

    private:
        const search::Slacks &slacks_;
        const netlist::LeafCells &leaves_;
        const search::ClockNetwork &network_;
        const graph::TimingGraph &graph_;
    };

    /// @brief A clock's check with what a report says of it.
    struct NamedPulse
    {
        std::shared_ptr<const PathNames> names;
        search::PulseCheck check;
        /// @brief Its pins, and the cell its limit was set on.
        std::string start, end, limit_cell;
        search::PulseWays ways;
    };
    /// @brief One of the scenario's timing. `ways`: with the clock's ways.
    NamedPulse named(const search::Slacks &slacks, std::shared_ptr<const LiveNames> names, const search::PulseCheck &check, bool ways);
}
