#pragma once
// The checks of StaDelayOverride, StaTransitionOverride and StaCheckOverride
// (plan §5.7.8): each is of an arc, pin or library check that the design and the
// loaded libraries have. They work from the database alone, without linking, so
// that making many overrides stays fast.

#include <le/extension.hpp>

namespace sta::model
{
    void register_override_checks(le::ext::Registry &registry);
}
