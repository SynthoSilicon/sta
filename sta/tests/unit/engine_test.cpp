// Engine, session state and the mutation listener (STA-001). Run by
// `le test sta` as sta.<Suite>.<Test>; each test makes its own le::Session.

#include "engine/engine.hpp"
#include "incremental/change_tracker.hpp"
#include "sta/sta.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <string>
#include <unistd.h>

namespace
{
    le::ext::ExtensionContext context(le::Session &session) { return le::ext::ExtensionContext(session.handle(), "sta"); }

    // A little design data, so there is something for write_db to save.
    void make_design(le::Session &session)
    {
        le::WriteView view = session.write("make design");
        view.create_technology({.database_units_microns = 1000}).value();
        const le::LibraryId library = view.create_library({.name = "lib"}).value();
        view.create_design({.library = library, .name = "top"}).value();
    }

    std::filesystem::path scratch(const std::string &name)
    {
        return std::filesystem::temp_directory_path() / ("sta_" + std::to_string(::getpid()) + "_" + name);
    }
}

TEST(StaExt, IsRegistered)
{
    le::ext::register_all();
    const auto &extensions = le::ext::registry().extensions();
    EXPECT_NE(std::ranges::find(extensions, std::string("sta"), &le::ext::ExtensionInfo::name), extensions.end());
}

TEST(Engine, IsCreatedOnFirstUseAndShared)
{
    le::ext::register_all(); // the engine reaches the liberty extension
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    EXPECT_EQ(sta::existing_engine(ctx), nullptr);
    const auto first = sta::engine(ctx);
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(sta::engine(ctx), first);
    EXPECT_EQ(sta::existing_engine(ctx), first);
}

TEST(Engine, IsPerSession)
{
    le::ext::register_all(); // the engine reaches the liberty extension
    le::Session a, b;
    le::ext::ExtensionContext ctx_a = context(a), ctx_b = context(b);
    EXPECT_NE(sta::engine(ctx_a), sta::engine(ctx_b));
}

TEST(Engine, ResetStartsAFreshEngine)
{
    le::ext::register_all(); // the engine reaches the liberty extension
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    const auto old = sta::engine(ctx);
    sta::reset(ctx);
    const auto fresh = sta::existing_engine(ctx);
    ASSERT_NE(fresh, nullptr);
    EXPECT_NE(fresh, old);
    // A caller still holding the old engine can finish with it.
    EXPECT_TRUE(old->changes().empty());
}

TEST(Engine, ListenerRecordsChangesOnceAnEngineExists)
{
    le::ext::register_all();
    le::Session session;
    le::ext::ExtensionContext ctx = context(session);
    make_design(session);   // no engine yet: nothing to record, nothing created
    EXPECT_EQ(sta::existing_engine(ctx), nullptr);

    const auto engine = sta::engine(ctx);
    {
        le::WriteView view = session.write("one more design");
        const le::LibraryId library = view.create_library({.name = "lib2"}).value();
        view.create_design({.library = library, .name = "other"}).value();
    }
    EXPECT_FALSE(engine->changes().empty());
    const sta::incremental::Changes taken = engine->changes().take();
    EXPECT_TRUE(taken.everything || taken.entries.size() >= 2);
    EXPECT_TRUE(engine->changes().empty());
}

TEST(ChangeTracker, EverythingAbsorbsEntries)
{
    sta::incremental::ChangeTracker tracker;
    EXPECT_TRUE(tracker.empty());
    const le::ChangeLogEntry entry{};
    tracker.note({.changes = std::span(&entry, 1)});
    EXPECT_EQ(tracker.size(), 1u);
    tracker.note({.everything = true});
    tracker.note({.changes = std::span(&entry, 1)});
    EXPECT_EQ(tracker.size(), 0u);
    EXPECT_FALSE(tracker.empty());
    const sta::incremental::Changes taken = tracker.take();
    EXPECT_TRUE(taken.everything);
    EXPECT_TRUE(taken.entries.empty());
    EXPECT_TRUE(tracker.empty());
}

TEST(ChangeTracker, ReplaysAreRecordedToo)
{
    sta::incremental::ChangeTracker tracker;
    const le::ChangeLogEntry entry{};
    tracker.note({.changes = std::span(&entry, 1), .replay = true});
    EXPECT_EQ(tracker.size(), 1u);
}

// Plan §4.4: timing data never persists, and STA makes no object until the
// user does. A session with an engine writes a .led that opens in a new
// session, which starts with no STA state.
TEST(Persistence, WriteDbAfterCreatingAnEngineHasNoStaData)
{
    le::ext::register_all();
    const std::filesystem::path path = scratch("engine.led");
    {
        le::Session session;
        le::ext::ExtensionContext ctx = context(session);
        make_design(session);
        sta::engine(ctx);
        le::WriteView view = session.write();
        ASSERT_TRUE(view.write_db(path.string()).has_value());
    }
    le::Session reopened;
    {
        le::WriteView view = reopened.write();
        const auto read = view.read_db(path.string());
        ASSERT_TRUE(read.has_value()) << read.error();
    }
    le::ext::ExtensionContext ctx = context(reopened);
    EXPECT_EQ(sta::existing_engine(ctx), nullptr);
    EXPECT_FALSE(reopened.read().database_is_empty());
    // No option was set, so no STA object exists to save (§4.4): the file
    // opens in a build without STA.
    EXPECT_TRUE(reopened.read().root().get_sta_analysis_ids().empty());
    std::filesystem::remove(path);
}
