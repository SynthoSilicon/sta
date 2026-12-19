// The SDC framework (STA-030, plan §5.4.1–5.4.2): argument parsing, the
// command table run without Tcl, the general commands and StaMode.

#include "design_fixture.hpp"
#include "engine/engine.hpp"
#include "model/mode.hpp"
#include "sdc/command_table.hpp"

#include <gtest/gtest.h>

namespace
{
    using sta::sdc::ArgSpec;
    using sta::sdc::ArgType;
    using sta::test::DesignFixture;

    const ArgSpec clock_like{
        .flags = {{.name = "-period", .type = ArgType::real, .unit = sta::util::Quantity::time, .required = true},
                  {.name = "-name", .type = ArgType::string},
                  {.name = "-waveform", .type = ArgType::list},
                  {.name = "-add", .type = ArgType::flag},
                  {.name = "-add_delay", .type = ArgType::flag},
                  {.name = "-through", .type = ArgType::objects, .repeatable = true},
                  {.name = "-count", .type = ArgType::integer},
                  {.name = "-rise", .type = ArgType::flag},
                  {.name = "-fall", .type = ArgType::flag},
                  {.name = "-jitter", .type = ArgType::flag, .since = "2.2"}},
        .positionals = {{.name = "objects", .type = ArgType::objects, .rest = true}},
        .exclusive = {{"-rise", "-fall"}},
    };

    sta::Result<sta::sdc::ParsedArgs> parse(std::vector<std::string> words, std::string_view version = "2.2")
    {
        words.insert(words.begin(), "cmd");
        return sta::sdc::parse(clock_like, words, sta::util::UserUnits{}, version);
    }

    std::string error_id(const sta::Result<sta::sdc::ParsedArgs> &result) { return result ? "" : result.error().id; }
}

TEST(SdcArgs, FlagsPrefixesAndUnits)
{
    auto parsed = parse({"-per", "2.5", "-n", "clk", "-wave", "0 1.25", "-th", "a", "-th", "b c", "-co", "3", "p1", "p2"});
    ASSERT_TRUE(parsed) << parsed.error().text;
    EXPECT_DOUBLE_EQ(parsed->number("-period"), 2.5e-9);  // ns by default
    EXPECT_EQ(parsed->text("-name"), "clk");
    EXPECT_EQ(parsed->list("-waveform"), (std::vector<std::string>{"0", "1.25"}));
    ASSERT_EQ(parsed->all("-through").size(), 2u);
    EXPECT_EQ(parsed->all("-through")[1]->list, (std::vector<std::string>{"b", "c"}));
    EXPECT_EQ(parsed->integer("-count"), 3);
    EXPECT_EQ(parsed->list("objects"), (std::vector<std::string>{"p1", "p2"}));
    EXPECT_FALSE(parsed->has("-add"));
    // An exact name wins over being a prefix of a longer one.
    auto add = parse({"-period", "1", "-add"});
    ASSERT_TRUE(add);
    EXPECT_TRUE(add->has("-add"));
    EXPECT_FALSE(add->has("-add_delay"));
    // In the mode's units: ps.
    sta::util::UserUnits ps;
    ps.set_scale(sta::util::Quantity::time, 1e-12);
    std::vector<std::string> words{"cmd", "-period", "500"};
    EXPECT_DOUBLE_EQ(sta::sdc::parse(clock_like, words, ps)->number("-period"), 500e-12);
    // A negative number is a value, not an option.
    auto negative = parse({"-period", "1", "-5"});
    ASSERT_TRUE(negative);
    EXPECT_EQ(negative->list("objects"), std::vector<std::string>{"-5"});
}

TEST(SdcArgs, Errors)
{
    EXPECT_EQ(error_id(parse({"-period", "1", "-nope", "x"})), "STA-SDC-002");
    EXPECT_EQ(error_id(parse({"-period", "1", "-ad"})), "STA-SDC-003");  // -add or -add_delay
    EXPECT_EQ(error_id(parse({"-period"})), "STA-SDC-004");
    EXPECT_EQ(error_id(parse({"-period", "fast"})), "STA-SDC-005");
    EXPECT_EQ(error_id(parse({"-period", "1", "-count", "1.5"})), "STA-SDC-005");
    EXPECT_EQ(error_id(parse({"-period", "1", "-waveform", "{0 1"})), "STA-SDC-005");
    EXPECT_EQ(error_id(parse({"-name", "c"})), "STA-SDC-006");
    EXPECT_EQ(error_id(parse({"-period", "1", "-rise", "-fall"})), "STA-SDC-007");
    EXPECT_EQ(error_id(parse({"-period", "1", "-name", "a", "-name", "b"})), "STA-SDC-009");
    const ArgSpec one{.positionals = {{.name = "x", .required = true}}};
    std::vector<std::string> words{"cmd", "a", "b"};
    EXPECT_EQ(sta::sdc::parse(one, words, {}).error().id, "STA-SDC-008");
    // An option newer than the declared sdc_version warns.
    auto old = parse({"-period", "1", "-jitter"}, "2.1");
    ASSERT_TRUE(old);
    ASSERT_EQ(old->warnings().size(), 1u);
    EXPECT_EQ(old->warnings()[0].id, "STA-SDC-010");
    EXPECT_TRUE(parse({"-period", "1", "-jitter"}, "2.2")->warnings().empty());
    EXPECT_LT(sta::sdc::compare_versions("1.9", "2.10"), 0);
    EXPECT_EQ(sta::sdc::compare_versions("2.2", "2.2"), 0);
}

namespace
{
    // An SDC context on the hier design, mode `default`.
    struct SdcFixture : DesignFixture
    {
        std::shared_ptr<const sta::netlist::FlatNetlist> netlist;
        le::StaModeId mode;
        sta::util::MessageLog log;

        SdcFixture() : DesignFixture("hier")
        {
            netlist = *link();
            le::ext::WriteView view = session.write("mode");
            mode = *sta::model::ensure_mode(view, "default");
        }

        sta::Result<std::string> run(std::string_view cmdline)
        {
            le::ext::WriteView view = session.write(std::string(cmdline));
            sta::sdc::SdcContext context(view, mode, netlist, &log, "t.sdc:1");
            auto result = sta::sdc::exec(sta::sdc::sdc_commands(), context, cmdline);
            if (!result)
                view.fail();
            return result;
        }

        le::StaModeData data() { return *session.read().root().get_sta_mode(mode); }
    };
}

TEST(SdcCommands, SetUnitsAndSeparator)
{
    SdcFixture f;
    EXPECT_DOUBLE_EQ(f.data().time_unit, 1e-9);
    ASSERT_TRUE(f.run("set_units -time ps -cap fF -resistance ohm -voltage mV"));
    EXPECT_DOUBLE_EQ(f.data().time_unit, 1e-12);
    EXPECT_DOUBLE_EQ(f.data().capacitance_unit, 1e-15);
    EXPECT_DOUBLE_EQ(f.data().resistance_unit, 1.0);
    EXPECT_DOUBLE_EQ(f.data().voltage_unit, 1e-3);
    EXPECT_DOUBLE_EQ(f.data().current_unit, 1e-3);  // unchanged
    EXPECT_EQ(f.run("set_units -time parsec").error().id, "STA-SDC-012");
    EXPECT_DOUBLE_EQ(f.data().time_unit, 1e-12);  // a failed command changes nothing

    ASSERT_TRUE(f.run("set_hierarchy_separator ."));
    EXPECT_EQ(f.data().hierarchy_separator, ".");
    EXPECT_EQ(f.run("set_hierarchy_separator :").error().id, "STA-SDC-013");
    EXPECT_EQ(f.run("set_hierarchy_separator").error().id, "STA-SDC-006");
}

TEST(SdcCommands, CurrentDesignAndInstance)
{
    SdcFixture f;
    EXPECT_EQ(*f.run("current_design"), "hier");
    EXPECT_EQ(*f.run("current_design hier"), "hier");
    EXPECT_EQ(f.data().current_design, f.top);
    EXPECT_EQ(f.run("current_design mid").error().id, "STA-SDC-014");  // not the linked one
    EXPECT_EQ(f.run("current_design nope").error().id, "STA-SDC-014");

    EXPECT_EQ(*f.run("current_instance u_mid1"), "u_mid1");
    EXPECT_EQ(*f.run("current_instance u_leaf"), "u_mid1/u_leaf");  // relative
    EXPECT_EQ(*f.run("current_instance .."), "u_mid1");
    EXPECT_EQ(*f.run("current_instance /u_mid2/u_leaf"), "u_mid2/u_leaf");
    EXPECT_EQ(f.run("current_instance u_ff").error().id, "STA-SDC-015");  // a leaf
    EXPECT_EQ(f.data().current_instance, "u_mid2/u_leaf");
    EXPECT_EQ(*f.run("current_instance"), "");
    EXPECT_EQ(f.run("current_instance ..").error().id, "STA-SDC-015");
    // The mode's separator.
    ASSERT_TRUE(f.run("set_hierarchy_separator @"));
    EXPECT_EQ(*f.run("current_instance u_mid1@u_leaf"), "u_mid1/u_leaf");
}

TEST(SdcCommands, UnknownIgnoredAndSequence)
{
    SdcFixture f;
    EXPECT_EQ(f.run("create_widget -size 3").error().id, "STA-SDC-001");
    ASSERT_TRUE(f.run("old_set_dont_touch [get_cells u1] true"));
    ASSERT_EQ(f.log.counts().size(), 1u);
    EXPECT_EQ(f.log.counts()[0].id, "STA-SDC-020");
    EXPECT_EQ(f.log.counts()[0].first_source, "t.sdc:1");
    // Every constraint takes the mode's next sequence number.
    le::ext::WriteView view = f.session.write("seq");
    sta::sdc::SdcContext context(view, f.mode, f.netlist);
    EXPECT_EQ(*context.next_sequence(), 1);
    EXPECT_EQ(*context.next_sequence(), 2);
    EXPECT_EQ(context.mode_data().last_sequence, 2);
    const auto names = sta::sdc::sdc_commands().names();
    EXPECT_TRUE(std::ranges::is_sorted(names));
    EXPECT_NE(std::ranges::find(names, "set_units"), names.end());
}

TEST(SdcModes, DefaultsAndChecks)
{
    le::ext::register_all();
    le::Session session;
    le::ext::WriteView view = session.write("modes");
    auto made = sta::model::ensure_mode(view, "func");
    ASSERT_TRUE(made);
    EXPECT_EQ(*sta::model::ensure_mode(view, "func"), *made);  // found, not made twice
    const auto units = sta::model::mode_units(*view.root().get_sta_mode(*made));
    EXPECT_DOUBLE_EQ(units.scale(sta::util::Quantity::time), 1e-9);
    EXPECT_DOUBLE_EQ(units.scale(sta::util::Quantity::resistance), 1e3);
    le::StaModeChanges bad;
    bad.hierarchy_separator = "::";
    EXPECT_FALSE(view.update_sta_mode(*made, bad));
    bad.hierarchy_separator.reset();
    bad.time_unit = 0;
    EXPECT_FALSE(view.update_sta_mode(*made, bad));
    auto data = sta::model::default_mode("");
    EXPECT_FALSE(view.create_sta_mode(data));
}
