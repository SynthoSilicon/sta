#pragma once
// What a report calls a timing path's pins, cells, nets and clocks: as the design
// and its libraries have them, or as a snapshot stored them.

#include "search/paths.hpp"
#include "search/slacks.hpp"

#include <memory>
#include <string>

namespace sta::report
{
    inline const char *edge_name(int rf) { return rf == delaycalc::rise ? "rise" : "fall"; }
    inline const char *check_side(int mm) { return mm == delaycalc::late ? "setup" : "hold"; }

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
        /// @brief Whether a setup or hold check is a clock gate's.
        virtual bool gates_clock(const search::Check &check) const = 0;

        /// @brief The arc between two pins of a cell: "u1/A -> Z".
        std::string arc(graph::VertexId from, graph::VertexId to) const { return name(from) + " -> " + pin(to); }
        /// @brief "clk rise".
        std::string clock_edge(int c, int edge) const { return c < 0 ? "none" : clock(c) + " " + edge_name(edge); }
        std::string check_name(const search::Check &c) const;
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
        bool gates_clock(const search::Check &check) const override;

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
}
