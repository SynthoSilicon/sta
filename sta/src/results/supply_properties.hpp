#pragma once
// Which supply a pin, port or cell has (plan §5.11.2), as computed properties.

#include "engine/engine.hpp"

#include <le/extension.hpp>

namespace sta::results
{
    /// @brief The supply properties of pins, ports and instances. They need a linked
    /// design but no scenario. No value where the supply isn't known.
    void register_supply_properties(le::ext::Registry &registry);
}
