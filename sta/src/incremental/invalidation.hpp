#pragma once
// What a change of each input class invalidates (plan §5.12.1, STA-036). The
// incremental update (STA-090) turns a scope into dirty seeds: the scope says
// which kind, the compiled object (sdc::CompiledSdc) which objects.

#include <le/extension.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

namespace sta::incremental
{
    enum class Scope : std::uint8_t
    {
        none,             ///< recorded only (power and area limits, MV records, SPICE setups)
        clock_network,    ///< the clock's network and every arrival tagged with it
        port_fanout,      ///< the port's fanout cone (I/O delay, load, drive, transition)
        edge_enables,     ///< edge enables and constants from the pins, then the fanout cone
        exception_cones,  ///< the cones of the -from/-through points and the endpoints
        checks,           ///< the checks (required times) at the objects: data checks, DRV limits
        delays,           ///< delays of the affected objects (derates, conditions, wire load)
        rebind,           ///< libraries: cells bound again, then everything they touch
        everything,       ///< options, modes: recompute all
        ignored,          ///< STA's own results
    };

    /// @brief The scope a change of `klass` invalidates, for every STA class;
    /// none (nullopt) for a class STA doesn't own.
    std::optional<Scope> invalidation(le::ChangeKlass klass);

    std::string_view scope_name(Scope scope);
}
