// sta's register function: what Layout Engine calls at startup.

#include "engine/engine.hpp"
#include "model/analysis.hpp"
#include "model/overrides.hpp"
#include "model/constraints.hpp"
#include "model/mode.hpp"
#include "model/scenario.hpp"
#include "model/voltage_model.hpp"
#include "results/properties.hpp"
#include "results/snapshot.hpp"
#include "results/supply_properties.hpp"
#include "spice/setup.hpp"

// Fails the build if Layout Engine's extension API moves on: the changelog in
// docs/EXTENSION_SDK.md says what to change.
static_assert(LE_EXTENSION_API_VERSION == 1, "sta targets extension API v1");

namespace
{
    // Runs after the database changes, with no lock held, and always before a view
    // that an ExtensionContext opens can show the change. It only records what
    // changed: timing is brought up to date lazily (§3.3). Without an engine there
    // is nothing to keep up to date - one created later compiles everything.
    void on_mutation(le::ext::ExtensionContext &ctx, const le::ext::MutationEvent &event)
    {
        if (auto engine = sta::existing_engine(ctx))
        {
            engine->note_changes(event);
            sta::results::release_timing(ctx, *engine);
        }
    }
}

// Called once at startup, in dependency order.
void le_ext_sta_register(le::ext::Registry &registry)
{
    registry.add_mutation_listener(&on_mutation);
    // Every edit of STA's classes, from C++ or Tcl, is checked (§3.5.1).
    sta::model::register_checks(registry);
    sta::model::register_mode_checks(registry);
    sta::model::register_constraint_checks(registry);
    sta::model::register_scenario_checks(registry);
    sta::model::register_override_checks(registry);
    sta::model::register_voltage_model_checks(registry);
    sta::spice::register_checks(registry);
    sta::results::register_properties(registry);
    sta::results::register_timing_properties(registry);
    sta::results::register_supply_properties(registry);
}
