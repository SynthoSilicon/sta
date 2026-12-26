// The session's messages as objects (STA-072): one for each id, kept up to
// date, and written only when something changed.

#include "results/messages.hpp"

#include <gtest/gtest.h>

#include <map>
#include <string>

using sta::util::MessageLog;
using sta::util::Severity;

namespace
{
    struct Messages
    {
        le::Session session;
        le::ext::ExtensionContext ctx{session.handle(), "sta"};
        MessageLog log;

        // Whether storing them changed the database.
        bool store()
        {
            const auto before = session.read().root().mutation_version();
            sta::results::store_messages(ctx, log);
            return session.read().root().mutation_version() != before;
        }
        std::map<std::string, le::StaMessageData> all()
        {
            const le::ext::ReadView view = session.read();
            std::map<std::string, le::StaMessageData> out;
            view.root().for_each_sta_message_id(
                [&](le::StaMessageId id)
                {
                    const le::StaMessageData &m = *view.root().get_sta_message(id);
                    EXPECT_TRUE(out.emplace(m.name, m).second) << m.name << " twice";
                });
            return out;
        }
    };
}

TEST(MessageObjects, HoldWhatTheLogDoes)
{
    Messages f;
    EXPECT_FALSE(f.store());
    f.log.report("STA-SDC-012", Severity::warning, "no such clock", "top.sdc:7");
    f.log.report("STA-SDC-012", Severity::warning, "nor this", "top.sdc:8");
    f.log.report("STA-LNK-001", Severity::error, "bad table");
    f.log.report("STA-SRC-018", Severity::info, "2 clocks");
    EXPECT_TRUE(f.store());
    const auto all = f.all();
    ASSERT_EQ(all.size(), 3u);
    const le::StaMessageData &m = all.at("STA-SDC-012");
    EXPECT_EQ(m.severity, le::StaMessageSeverity::WARNING);
    EXPECT_EQ(m.count, 2);
    EXPECT_EQ(m.printed, 2);
    EXPECT_EQ(m.first_text, "no such clock");
    EXPECT_EQ(m.first_source, "top.sdc:7");
    EXPECT_FALSE(m.muted);
    EXPECT_EQ(m.limit, 100);
    EXPECT_EQ(all.at("STA-LNK-001").severity, le::StaMessageSeverity::ERROR);
    EXPECT_EQ(all.at("STA-SRC-018").severity, le::StaMessageSeverity::INFO);
    EXPECT_FALSE(f.store());
}

// Each thing an object shows: change only that, and read it again.
TEST(MessageObjects, FollowEachThingTheyShow)
{
    Messages f;
    const char *const id = "STA-SDC-012";
    f.log.report(id, Severity::warning, "a");
    f.store();
    f.log.set_limit(id, 1);
    EXPECT_TRUE(f.store());
    EXPECT_EQ(f.all().at(id).limit, 1);
    f.log.report(id, Severity::warning, "b"); // over the limit
    EXPECT_TRUE(f.store());
    EXPECT_EQ(f.all().at(id).count, 2);
    EXPECT_EQ(f.all().at(id).printed, 1);
    EXPECT_EQ(f.all().at(id).first_text, "a");
    f.log.suppress(id);
    EXPECT_TRUE(f.store());
    EXPECT_TRUE(f.all().at(id).muted);
    f.log.unsuppress(id);
    EXPECT_TRUE(f.store());
    EXPECT_FALSE(f.all().at(id).muted);
    // The limit of all, for one without its own.
    f.log.report("STA-LNK-001", Severity::error, "c");
    f.store();
    f.log.set_limit(7);
    EXPECT_TRUE(f.store());
    EXPECT_EQ(f.all().at("STA-LNK-001").limit, 7);
    EXPECT_EQ(f.all().at(id).limit, 1);
    // Another engine's log, after sta_reset.
    const MessageLog fresh;
    sta::results::store_messages(f.ctx, fresh);
    EXPECT_TRUE(f.all().empty());
}

// One the user deleted is there again after the next command.
TEST(MessageObjects, ComeBack)
{
    Messages f;
    f.log.report("STA-LNK-001", Severity::error, "a");
    f.store();
    {
        le::ext::WriteView view = f.session.write("delete");
        le::StaMessageId id;
        view.root().for_each_sta_message_id([&](le::StaMessageId m) { id = m; });
        ASSERT_TRUE(view.delete_sta_message(id));
    }
    EXPECT_TRUE(f.store());
    EXPECT_EQ(f.all().size(), 1u);
}

// They are no step of undo's, and leave its steps alone.
TEST(MessageObjects, UndoPassesThemBy)
{
    Messages f;
    ASSERT_TRUE(f.session.write("library").create_library({.name = "work"}));
    ASSERT_TRUE(f.session.write().undo());
    f.log.report("STA-LNK-001", Severity::error, "a");
    f.store();
    ASSERT_TRUE(f.session.write().redo());
    std::size_t libraries = 0;
    f.session.read().root().for_each_library_id([&](auto) { ++libraries; });
    EXPECT_EQ(libraries, 1u);
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_EQ(f.all().size(), 1u);
    EXPECT_FALSE(f.session.read().can_undo());
}
