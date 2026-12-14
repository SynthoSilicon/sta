// sta's core: the register function Layout Engine calls at startup,
// and the operations its Tcl commands share.

#include "sta/sta.hpp"

// Fails the build if Layout Engine's extension API moves on: the changelog in
// docs/EXTENSION_SDK.md says what to change.
static_assert(LE_EXTENSION_API_VERSION == 1, "sta targets extension API v1");

namespace sta
{
    int placement_count(le::ext::ExtensionContext &ctx)
    {
        // A ReadView holds the session's lock shared for as long as it
        // lives: keep it short, and open no other view on this thread
        // meanwhile.
        const le::ext::ReadView view = ctx.read();
        const le::LayoutId layout = view.current_layout();
        if (!view.root().get_layout(layout))
            return 0;
        return static_cast<int>(view.root().get_layout_placements(layout).size());
    }
}

// Called once at startup, in dependency order.
void le_ext_sta_register(le::ext::Registry &)
{
}
