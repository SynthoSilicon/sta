// sta's C++ tests (TESTS in le_extension.cmake), run by `le test` as
// sta.<Suite>.<Test>. They link every extension in the build, and make
// their own sessions with le::Session: no Tcl or GUI.

#include "sta/sta.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <string>

namespace
{
    le::ext::ExtensionContext context(le::Session &session) { return le::ext::ExtensionContext(session.handle(), "sta"); }
}

TEST(StaExt, IsRegistered)
{
    le::ext::register_all();
    const auto &extensions = le::ext::registry().extensions();
    EXPECT_NE(std::ranges::find(extensions, std::string("sta"), &le::ext::ExtensionInfo::name), extensions.end());
}

TEST(StaExt, CountsTheCurrentLayoutsPlacements)
{
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    EXPECT_EQ(sta::placement_count(ctx), 0);
    {
        le::WriteView view = session.write();
        view.create_technology({.database_units_microns = 1000}).value();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        const le::DesignId cell = view.create_design({.library = library, .name = "cell"}).value();
        const le::DesignId top = view.create_design({.library = library, .name = "top"}).value();
        const le::LayoutId layout = view.create_layout({.design = top}).value();
        view.set_current_layout(layout).value();
        for (const char *name : {"u1", "u2", "u3"})
            view.create_placement({.layout = layout, .name = name, .reference_design = cell}).value();
    }
    EXPECT_EQ(sta::placement_count(ctx), 3);
}
