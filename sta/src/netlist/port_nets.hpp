#pragma once
// Which Net a Port is on: its own, else the one of its name, as Layout Engine's
// connectivity (le::FlatConnectivity) and Verilog have it.

#include <le/extension.hpp>

#include <vector>

namespace sta::netlist
{
    /// @brief The Net `port` is on; invalid for none.
    inline le::NetId port_net(const le::Root &root, le::PortId port)
    {
        const le::PortData *data = root.get_port(port);
        if (!data)
            return {};
        return root.get_net(data->net) ? data->net : root.get_net_by_name(data->schematic, data->name);
    }

    /// @brief The Ports on `net`.
    inline std::vector<le::PortId> net_ports(const le::Root &root, le::NetId net)
    {
        const auto &own = root.get_net_ports(net);
        std::vector<le::PortId> out(own.begin(), own.end());
        if (const le::NetData *data = root.get_net(net))
            if (const le::PortId named = root.get_port_by_name(data->schematic, data->name); named.valid() && !root.get_net(root.get_port(named)->net))
                out.push_back(named);
        return out;
    }
}
