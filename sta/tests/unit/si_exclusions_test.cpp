// Neighbours the user says don't disturb a net (StaSiExclusion, STA-120).

#include "si/exclusions.hpp"
#include "search_fixture.hpp"

#include <filesystem>
#include <format>
#include <gtest/gtest.h>
#include <unistd.h>

using namespace sta;
using namespace sta::test;
using namespace sta::si;

namespace
{
    struct Excluded : Clocks
    {
        Excluded() : Clocks("chain") {}

        Index net(std::string_view name) const { return netlist->find_net(name); }
        std::vector<le::OccurrenceOf<le::NetId>> nets(std::initializer_list<const char *> names) const
        {
            std::vector<le::OccurrenceOf<le::NetId>> out;
            for (const char *name : names)
                out.push_back(netlist->net_occurrence(net(name)));
            return out;
        }
        std::expected<le::StaSiExclusionId, std::string> exclude(std::initializer_list<const char *> victims, std::initializer_list<const char *> aggressors)
        {
            return session.write("exclusion").create_sta_si_exclusion({.scenario = scenario, .victims = nets(victims), .aggressors = nets(aggressors)});
        }
        Exclusions exclusions() { return Exclusions(session.read().root(), scenario, *netlist, &log); }
        bool excluded(const char *victim, const char *aggressor) { return exclusions().excluded(net(victim), net(aggressor)); }
    };
}

TEST(CrosstalkExclusions, OneWayRound)
{
    Excluded f;
    EXPECT_TRUE(f.exclusions().empty());
    ASSERT_TRUE(f.exclude({"n1", "n2"}, {"n3", "out"}));
    ASSERT_TRUE(f.exclude({"n1"}, {"in"}));
    for (const char *victim : {"n1", "n2"})
        for (const char *aggressor : {"n3", "out"})
        {
            EXPECT_TRUE(f.excluded(victim, aggressor));
            EXPECT_FALSE(f.excluded(aggressor, victim));
        }
    EXPECT_TRUE(f.excluded("n1", "in"));
    EXPECT_FALSE(f.excluded("n2", "in"));
    EXPECT_FALSE(f.excluded("n1", "n2"));
}

TEST(CrosstalkExclusions, OnlyTheirScenario)
{
    Excluded f;
    ASSERT_TRUE(f.exclude({"n1"}, {"n3"}));
    le::StaScenarioId other;
    {
        le::ext::WriteView view = f.session.write("scenario");
        le::StaScenarioData d = *view.root().get_sta_scenario(f.scenario);
        d.name = "other";
        d.si_exclusions.clear();
        other = *view.create_sta_scenario(d);
    }
    const auto view = f.session.read();
    EXPECT_TRUE(Exclusions(view.root(), other, *f.netlist).empty());
    EXPECT_FALSE(Exclusions(view.root(), f.scenario, *f.netlist).empty());
}

TEST(CrosstalkExclusions, UpdateUndoAndChecks)
{
    Excluded f;
    const auto id = f.exclude({"n1"}, {"n3"});
    ASSERT_TRUE(id);
    ASSERT_TRUE(f.session.write("update").update_sta_si_exclusion(*id, {.aggressors = f.nets({"n2"})}));
    EXPECT_TRUE(f.excluded("n1", "n2"));
    EXPECT_FALSE(f.excluded("n1", "n3"));
    ASSERT_TRUE(f.session.write().undo());
    EXPECT_FALSE(f.excluded("n1", "n2"));
    EXPECT_TRUE(f.excluded("n1", "n3"));

    const auto refused = [](const auto &result) { return !result && result.error().find("STA-SCN-012") != std::string::npos; };
    EXPECT_TRUE(refused(f.exclude({}, {"n3"})));
    EXPECT_TRUE(refused(f.exclude({"n1"}, {})));
    EXPECT_TRUE(refused(f.session.write("update").update_sta_si_exclusion(*id, {.victims = f.nets({})})));

    ASSERT_TRUE(f.session.write().undo());
    EXPECT_TRUE(f.exclusions().empty());
    ASSERT_TRUE(f.session.write().redo());
    EXPECT_TRUE(f.excluded("n1", "n3"));
}

TEST(CrosstalkExclusions, NetThatIsGone)
{
    Excluded f;
    ASSERT_TRUE(f.exclude({"n1"}, {"n3", "n2"}));
    EXPECT_FALSE(f.log.count("STA-SI-002"));
    ASSERT_TRUE(f.session.write("delete").delete_net(f.netlist->net_occurrence(f.net("n3")).id));
    f.netlist = *f.link();
    EXPECT_TRUE(f.excluded("n1", "n2"));
    ASSERT_TRUE(f.log.count("STA-SI-002"));
}

TEST(CrosstalkExclusions, SavedWithTheDesign)
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / std::format("sta_exclusions_{}.led", getpid());
    {
        Excluded f;
        ASSERT_TRUE(f.exclude({"n1"}, {"n3", "n2"}));
        ASSERT_TRUE(f.session.write().write_db(path.string()));
    }
    le::Session reopened;
    ASSERT_TRUE(reopened.write().read_db(path.string()));
    std::filesystem::remove(path);
    const auto view = reopened.read();
    const auto scenarios = sta::model::scenarios(view.root());
    ASSERT_EQ(scenarios.size(), 1u);
    const auto &ids = view.root().get_sta_scenario(scenarios[0])->si_exclusions;
    ASSERT_EQ(ids.size(), 1u);
    const le::StaSiExclusionData *d = view.root().get_sta_si_exclusion(ids[0]);
    ASSERT_TRUE(d);
    const auto names = [&](const auto &refs)
    {
        std::vector<std::string> out;
        for (const auto &ref : refs)
            out.push_back(view.root().get_net(ref.id)->name);
        return out;
    };
    EXPECT_EQ(names(d->victims), std::vector<std::string>{"n1"});
    EXPECT_EQ(names(d->aggressors), (std::vector<std::string>{"n3", "n2"}));
}
