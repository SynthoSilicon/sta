// What a cell does, worked out from its Liberty groups, and the inputs that make its
// arcs switch (STA-081, plan §5.16.4).

#include "liberty/store.hpp"
#include "spice/cell_logic.hpp"
#include "spice/cell_netlists.hpp"
#include "spice/results.hpp"
#include "spice/runner.hpp"
#include "spice/sensitize.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <unistd.h>

using liberty::CompiledArc;
using liberty::CompiledCell;
using sta::spice::Bit;
using sta::spice::CellLogic;
using sta::spice::Change;
using sta::spice::Level;
using sta::spice::sensitize;
using sta::spice::Sensitization;

namespace
{
    // The libraries of some files or of one text, compiled.
    struct Libraries
    {
        le::Session session;
        std::shared_ptr<const liberty::CompiledLibraries> compiled;

        explicit Libraries(const std::vector<std::string> &files) { load(liberty::build_files(files), files); }
        explicit Libraries(const std::string &cells)
        {
            std::vector<decltype(liberty::build_files({}))::value_type> builds;
            builds.push_back(liberty::build_text("library (t) { time_unit : \"1ns\"; capacitive_load_unit (1, pf);\n" + cells + "\n}", "t.lib"));
            load(std::move(builds), {"t.lib"});
        }

        const CompiledCell &cell(std::string_view name) const
        {
            for (const auto &library : compiled->libraries())
                if (const CompiledCell *found = library->cell(name))
                    return *found;
            ADD_FAILURE() << "no cell " << name;
            static const CompiledCell none;
            return none;
        }
        sta::Result<CellLogic> logic(const CompiledCell &cell)
        {
            const le::ReadView view = session.read();
            return CellLogic::build(view.root(), cell);
        }

    private:
        template <typename Builds>
        void load(Builds builds, const std::vector<std::string> &files)
        {
            le::ext::register_all();
            le::ext::WriteView view = session.write("read");
            const auto loaded = liberty::load_libraries(view, std::move(builds), files);
            EXPECT_TRUE(loaded);
            compiled = liberty::CompiledLibraries::compile(view.root(), nullptr, true);
        }
    };

    std::string synthetic(const std::string &name) { return (std::filesystem::path(LIBERTY_TEST_DATA_DIR) / name).string(); }

    const CompiledArc &find_arc(const CompiledCell &cell, std::string_view from, std::string_view to, le::LibertyTimingType type, std::string_view when = "")
    {
        for (const CompiledArc &arc : cell.arcs)
            if (arc.from_pin == cell.pin(from) && arc.to_pin == cell.pin(to) && arc.timing_type == type && arc.when == when)
                return arc;
        ADD_FAILURE() << "no arc " << from << " to " << to;
        static const CompiledArc none;
        return none;
    }

    char letter(Level level) { return "01zx"[static_cast<int>(level)]; }

    // As text: "A=0 B=1 | CK+ D- | Z 0 1 1"; "!0" after it is a check's output when violated.
    std::string text(const CompiledCell &cell, const sta::Result<Sensitization> &s)
    {
        if (!s)
            return s.error().id + " " + s.error().text;
        std::string out;
        for (std::size_t i = 0; i < s->start.size(); ++i)
            if (s->start[i])
                out += std::format("{}={} ", cell.pins[i].name, *s->start[i] ? 1 : 0);
        out += "|";
        for (const Change &change : s->changes)
            out += std::format(" {}{}", cell.pins[change.pin].name, change.rise ? '+' : '-');
        out += std::format(" | {}", cell.pins[s->output].name);
        for (const Level level : s->levels)
            out += std::format(" {}", letter(level));
        if (s->violated != Level::unknown)
            out += std::format(" !{}", letter(s->violated));
        return out;
    }

    struct Way
    {
        Libraries &libraries;
        std::string operator()(std::string_view cell_name, std::string_view from, bool from_rise, std::string_view to, bool to_rise, le::LibertyTimingType type,
                               std::string_view when = "", const std::map<std::string, bool> &constants = {}) const
        {
            const CompiledCell &cell = libraries.cell(cell_name);
            const auto logic = libraries.logic(cell);
            if (!logic)
                return logic.error().id + " " + logic.error().text;
            std::vector<Bit> fixed(cell.pins.size());
            for (const auto &[pin, value] : constants)
                fixed.at(cell.pin(pin)) = value;
            return text(cell, sensitize(*logic, cell, find_arc(cell, from, to, type, when), from_rise, to_rise, fixed));
        }
    };

    using T = le::LibertyTimingType;

    // The synthetic cells written out by hand, so that a vector is checked against
    // something other than the code that made it. `q` is the stored value.
    struct Reference
    {
        std::map<std::string, char> pin; // '0' or '1'
        char q = 'x';
        std::string cell;

        bool is_flop() const { return cell.starts_with("DFF") || cell == "RDFF_MV_X1"; }
        char output() const
        {
            const auto on = [&](const char *name) { return pin.at(name) == '1'; };
            const auto bit = [](bool b) { return b ? '1' : '0'; };
            if (cell.starts_with("INV"))
                return bit(!on("A"));
            if (cell.starts_with("BUF") || cell.starts_with("CKBUF") || cell == "LSLH_X1" || cell == "LSLH_MV_X1" || cell == "LSHL_MV_X1" || cell.starts_with("AOBUF"))
                return bit(on("A"));
            if (cell == "LSLHEN_MV_X1")
                return bit(on("A") && on("EN"));
            if (cell == "NAND2_X1")
                return bit(!(on("A") && on("B")));
            if (cell == "NOR2_X1")
                return bit(!(on("A") || on("B")));
            if (cell == "AOI21_X1")
                return bit(!((on("A1") && on("A2")) || on("B")));
            if (cell == "MUX2_X1")
                return bit(on("S") ? on("I1") : on("I0"));
            if (cell == "XOR2_X1")
                return bit(on("A") != on("B"));
            if (cell == "TBUF_X1")
                return on("EN") ? bit(on("A")) : 'z';
            if (cell == "CKISO_MV_X1")
                return bit(on("CK") && on("EN"));
            if (cell == "ISO_X1" || cell == "ISO_MV_X1")
                return bit(on("A") && !on("ISO"));
            if (cell == "ICG_X1")
                return on("CK") ? q : '0';
            if (is_flop() || cell == "LATCH_X1")
                return q;
            ADD_FAILURE() << "write " << cell << " out here";
            return 'x';
        }
        void start()
        {
            q = 'x';
            follow();
        }
        void change(const std::string &name, char value)
        {
            const bool clock_rises = name == "CK" && value == '1' && pin["CK"] == '0';
            pin[name] = value;
            if (is_flop() && clock_rises)
                q = pin.at("D");
            follow();
        }
        void follow()
        {
            if (cell == "DFFR_X1" && pin.at("RN") == '0')
                q = '0';
            if (cell == "LATCH_X1" && pin.at("G") == '1')
                q = pin.at("D");
            if (cell == "ICG_X1" && pin.at("CK") == '0')
                q = pin.at("E");
        }
    };

    bool is_check(T type)
    {
        return std::set{T::SETUP_RISING, T::SETUP_FALLING, T::HOLD_RISING, T::HOLD_FALLING, T::RECOVERY_RISING, T::RECOVERY_FALLING, T::REMOVAL_RISING,
                        T::REMOVAL_FALLING, T::NON_SEQ_SETUP_RISING, T::NON_SEQ_SETUP_FALLING, T::NON_SEQ_HOLD_RISING, T::NON_SEQ_HOLD_FALLING}
            .contains(type);
    }
    bool is_simulated(T type)
    {
        return !std::set{T::MIN_PULSE_WIDTH, T::MINIMUM_PERIOD, T::SKEW_RISING, T::SKEW_FALLING}.contains(type);
    }

    // The transitions of the arc's `to` pin that the library has numbers for.
    std::vector<bool> transitions(const CompiledArc &arc)
    {
        using K = le::LibertyTableKind;
        std::vector<bool> out;
        for (const bool rise : {true, false})
            for (const K kind : {rise ? K::CELL_RISE : K::CELL_FALL, rise ? K::RISE_CONSTRAINT : K::FALL_CONSTRAINT})
                if (arc.table(kind))
                    out.push_back(rise);
        return out;
    }
}

// The issue's criterion. Each vector is replayed on the cells written out above.
TEST(SpiceSensitize, EveryArcOfEverySyntheticCell)
{
    int arcs = 0;
    for (const char *file : {"sta_tt_0p9v_nldm.lib", "sta_tt_0p9v_mv.lib", "sta_tt_0p9v_ccs.lib"})
    {
        Libraries libraries(std::vector{synthetic(file)});
        for (const CompiledCell &cell : libraries.compiled->libraries().front()->cells())
        {
            const auto logic = libraries.logic(cell);
            ASSERT_TRUE(logic) << logic.error().text;
            for (const CompiledArc &arc : cell.arcs)
            {
                if (!is_simulated(arc.timing_type) || arc.from_pin == arc.to_pin)
                    continue;
                for (const bool to_rise : transitions(arc))
                {
                    int ways = 0;
                    std::string why;
                    for (const bool from_rise : {true, false})
                    {
                        const auto way = sensitize(*logic, cell, arc, from_rise, to_rise);
                        if (!way)
                        {
                            why += way.error().text + "\n";
                            continue;
                        }
                        ++ways;
                        SCOPED_TRACE(std::format("{} {} {}: {}", file, cell.name, le::to_string(arc.timing_type), text(cell, way)));

                        const std::size_t measured = is_check(arc.timing_type) ? 2 : 1;
                        ASSERT_GE(way->changes.size(), measured);
                        ASSERT_EQ(way->levels.size(), way->changes.size() + 1);
                        Reference reference{{}, 'x', cell.name};
                        for (std::size_t i = 0; i < cell.pins.size(); ++i)
                            if (way->start[i])
                                reference.pin[cell.pins[i].name] = *way->start[i] ? '1' : '0';
                        reference.start();
                        const auto expect = [&](std::size_t i)
                        {
                            if (way->levels[i] != Level::unknown)
                                EXPECT_EQ(letter(way->levels[i]), reference.output()) << "after change " << i;
                            else
                                EXPECT_LT(i + measured, way->changes.size()) << "known by then";
                        };
                        expect(0);
                        Reference violated;
                        for (std::size_t i = 0; i < way->changes.size(); ++i)
                        {
                            if (i + 2 == way->changes.size())
                                violated = reference;
                            const Change &change = way->changes[i];
                            reference.change(cell.pins[change.pin].name, change.rise ? '1' : '0');
                            expect(i + 1);
                        }
                        const Change from{arc.from_pin, from_rise}, to{arc.to_pin, to_rise};
                        const Change last = way->changes.back();
                        if (!is_check(arc.timing_type))
                        {
                            EXPECT_EQ(last, from);
                            EXPECT_EQ(way->output, arc.to_pin);
                            EXPECT_NE(way->levels.back(), way->levels[way->levels.size() - 2]);
                            continue;
                        }
                        const Change second = way->changes[way->changes.size() - 2];
                        const bool hold = le::to_string(arc.timing_type).contains("HOLD") || le::to_string(arc.timing_type).contains("REMOVAL");
                        EXPECT_EQ(second, hold ? from : to);
                        EXPECT_EQ(last, hold ? to : from);
                        violated.change(cell.pins[last.pin].name, last.rise ? '1' : '0');
                        violated.change(cell.pins[second.pin].name, second.rise ? '1' : '0');
                        EXPECT_EQ(letter(way->violated), violated.output());
                        EXPECT_NE(way->violated, way->levels.back());
                    }
                    // A reset that starts clears the register before the clock's edge or after.
                    const bool either = cell.name == "DFFR_X1" && arc.to_pin == cell.pin("RN") && !to_rise;
                    EXPECT_EQ(ways == 0, either) << why;
                    ++arcs;
                }
            }
        }
    }
    EXPECT_GT(arcs, 100);
    std::cout << arcs << " arcs\n";
}

TEST(SpiceSensitize, CombinationalCells)
{
    Libraries libraries(std::vector{synthetic("sta_tt_0p9v_nldm.lib")});
    const Way way{libraries};
    EXPECT_EQ(way("NAND2_X1", "A", true, "Z", false, T::COMBINATIONAL), "A=0 B=1 | A+ | Z 1 0");
    EXPECT_EQ(way("AOI21_X1", "B", false, "Z", true, T::COMBINATIONAL), "A1=1 A2=0 B=1 | B- | Z 0 1");
    EXPECT_EQ(way("NAND2_X1", "A", true, "Z", true, T::COMBINATIONAL), "STA-SPC-010 cell NAND2_X1: A rising to Z rising: no values of the other pins let it switch");
    // Either way round, as the path has it.
    EXPECT_EQ(way("XOR2_X1", "A", true, "Z", true, T::COMBINATIONAL), "A=0 B=0 | A+ | Z 0 1");
    EXPECT_EQ(way("XOR2_X1", "A", true, "Z", false, T::COMBINATIONAL), "A=0 B=1 | A+ | Z 1 0");
}

TEST(SpiceSensitize, ConstantsHoldAndCanBeInTheWay)
{
    Libraries libraries(std::vector{synthetic("sta_tt_0p9v_nldm.lib")});
    const Way way{libraries};
    EXPECT_EQ(way("AOI21_X1", "B", false, "Z", true, T::COMBINATIONAL, "", {{"A1", true}}), "A1=1 A2=0 B=1 | B- | Z 0 1");
    EXPECT_EQ(way("AOI21_X1", "B", false, "Z", true, T::COMBINATIONAL, "", {{"A1", true}, {"A2", true}}),
              "STA-SPC-010 cell AOI21_X1: B falling to Z rising: the scenario's constants on its other pins keep it from switching");
    EXPECT_EQ(way("NAND2_X1", "A", true, "Z", false, T::COMBINATIONAL, "", {{"A", true}}), "STA-SPC-010 cell NAND2_X1: A rising to Z falling: A has a constant");
    // A constant holds while a register is brought to its state too.
    EXPECT_EQ(way("DFFR_X1", "CK", true, "Q", false, T::RISING_EDGE, "", {{"D", false}}),
              "STA-SPC-010 cell DFFR_X1: CK rising to Q falling: the scenario's constants on its other pins keep it from switching");
}

TEST(SpiceSensitize, Registers)
{
    Libraries libraries(std::vector{synthetic("sta_tt_0p9v_nldm.lib")});
    const Way way{libraries};
    // A first edge stores the other value.
    EXPECT_EQ(way("DFF_X1", "CK", true, "Q", true, T::RISING_EDGE), "D=0 CK=0 | CK+ D+ CK- CK+ | Q x 0 0 0 1");
    // A reset is a shorter way to it.
    EXPECT_EQ(way("DFFR_X1", "CK", true, "Q", true, T::RISING_EDGE), "D=1 CK=0 RN=0 | RN+ CK+ | Q 0 0 1");
    EXPECT_EQ(way("DFFR_X1", "RN", false, "Q", false, T::CLEAR), "D=1 CK=0 RN=1 | CK+ RN- | Q x 1 0");
    EXPECT_EQ(way("DFF_X1", "CK", false, "Q", true, T::RISING_EDGE), "STA-SPC-010 cell DFF_X1: CK falling to Q rising: the arc has no such transition");
    EXPECT_EQ(way("LATCH_X1", "G", true, "Q", true, T::RISING_EDGE), "D=0 G=1 | G- D+ G+ | Q 0 0 0 1");
    EXPECT_EQ(way("LATCH_X1", "D", true, "Q", true, T::COMBINATIONAL), "D=0 G=1 | D+ | Q 0 1");
}

TEST(SpiceSensitize, ChecksEndOtherwiseInTheWrongOrder)
{
    Libraries libraries(std::vector{synthetic("sta_tt_0p9v_nldm.lib")});
    const Way way{libraries};
    // Setup: the output switches, so that a late one shows as a longer delay.
    EXPECT_EQ(way("DFF_X1", "CK", true, "D", true, T::SETUP_RISING), "D=0 CK=0 | CK+ CK- D+ CK+ | Q x 0 0 0 1 !0");
    // Hold: it stays, so that a glitch shows.
    EXPECT_EQ(way("DFF_X1", "CK", true, "D", true, T::HOLD_RISING), "D=0 CK=0 | CK+ CK- CK+ D+ | Q x 0 0 0 0 !1");
    EXPECT_EQ(way("DFFR_X1", "CK", true, "RN", true, T::RECOVERY_RISING), "D=1 CK=0 RN=0 | RN+ CK+ | Q 0 0 1 !0");
    EXPECT_EQ(way("DFFR_X1", "CK", true, "RN", true, T::REMOVAL_RISING), "D=1 CK=0 RN=0 | CK+ RN+ | Q 0 0 0 !1");
    EXPECT_EQ(way("LATCH_X1", "G", false, "D", true, T::SETUP_FALLING), "D=0 G=1 | D+ G- | Q 0 1 1 !0");
    EXPECT_EQ(way("ICG_X1", "CK", true, "E", true, T::SETUP_RISING), "CK=0 E=0 | E+ CK+ | GCK 0 0 1 !0");
    // A gate that closes gives no pulse: its output can't switch.
    EXPECT_EQ(way("ICG_X1", "CK", true, "E", false, T::SETUP_RISING), "CK=0 E=1 | E- CK+ | GCK 0 0 0 !1");
}

TEST(SpiceSensitize, ThreeStateOutputs)
{
    Libraries libraries(std::vector{synthetic("sta_tt_0p9v_nldm.lib")});
    const Way way{libraries};
    EXPECT_EQ(way("TBUF_X1", "A", true, "Z", true, T::COMBINATIONAL), "A=0 EN=1 | A+ | Z 0 1");
    EXPECT_EQ(way("TBUF_X1", "EN", true, "Z", true, T::THREE_STATE_ENABLE), "A=1 EN=0 | EN+ | Z z 1");
    EXPECT_EQ(way("TBUF_X1", "EN", false, "Z", true, T::THREE_STATE_DISABLE), "A=0 EN=1 | EN- | Z 0 z") << "rise is from 0 to floating";
}

TEST(SpiceSensitize, WhenConditions)
{
    const std::string pins = "pin (A) { direction : input; } pin (B) { direction : input; } pin (C) { direction : input; }";
    const auto arc = [](const std::string &when)
    { return "timing () { related_pin : \"A\"; " + (when.empty() ? "" : "when : \"" + when + "\"; ") + "cell_rise (scalar) { values (\"1\"); } cell_fall (scalar) { values (\"1\"); } }"; };
    // A | (B & C): three ways for A to switch it.
    Libraries libraries("cell (OA) { " + pins + "pin (Z) { direction : output; function : \"A | (B & C)\"; " + arc("") + arc("!B & !C") + arc("B & !C") + "} }" +
                        "cell (ALL) { " + pins + "pin (Z) { direction : output; function : \"A | (B & C)\"; " + arc("") + arc("!B") + arc("B & !C") + arc("B & C") + arc("A & B") + "} }");
    const Way way{libraries};
    EXPECT_EQ(way("OA", "A", true, "Z", true, T::COMBINATIONAL, "B & !C"), "A=0 B=1 C=0 | A+ | Z 0 1");
    // Without a when, what the others leave.
    EXPECT_EQ(way("OA", "A", true, "Z", true, T::COMBINATIONAL), "A=0 B=0 C=1 | A+ | Z 0 1");
    // They leave nothing: any that switches it.
    EXPECT_EQ(way("ALL", "A", true, "Z", true, T::COMBINATIONAL), "A=0 B=0 C=0 | A+ | Z 0 1");
    EXPECT_EQ(way("ALL", "A", true, "Z", true, T::COMBINATIONAL, "B & C"),
              "STA-SPC-010 cell ALL: A rising to Z rising when B & C: the cell's function doesn't let it switch under that condition");
    // The pin that switches can't decide a condition.
    EXPECT_EQ(way("ALL", "A", false, "Z", false, T::COMBINATIONAL, "A & B"), "A=1 B=1 C=0 | A- | Z 1 0");
}

namespace
{
    std::string edge_arc(const std::string &from, const std::string &type)
    {
        return "timing () { related_pin : \"" + from + "\"; timing_type : " + type + "; cell_rise (scalar) { values (\"1\"); } cell_fall (scalar) { values (\"1\"); } }";
    }
    std::string inputs(const std::string &names)
    {
        std::string out;
        for (const char name : names)
            out += std::format("pin ({}) {{ direction : input; }} ", name);
        return out;
    }
}

TEST(SpiceSensitize, ClearAndPresetTogether)
{
    const auto cell = [](const std::string &name, const std::string &both)
    {
        return "cell (" + name + ") { " + inputs("CDRS") + "ff (IQ, IQN) { clocked_on : \"C\"; next_state : \"D\"; clear : \"!R\"; preset : \"!S\"; " + both +
               "} pin (Q) { direction : output; function : \"IQ\"; " + edge_arc("R", "clear") + edge_arc("S", "preset") + "}" +
               "pin (N) { direction : output; function : \"IQN\"; " + edge_arc("S", "clear") + edge_arc("R", "preset") + "} }";
    };
    Libraries libraries(cell("HIGH", "clear_preset_var1 : H; clear_preset_var2 : H; ") + cell("NONE", ""));
    const Way way{libraries};
    // Q is 1 with both, so ending the preset clears it, and starting it sets it.
    EXPECT_EQ(way("HIGH", "S", true, "Q", false, T::PRESET), "C=0 D=0 R=0 S=0 | S+ | Q 1 0");
    EXPECT_EQ(way("HIGH", "R", true, "N", false, T::PRESET), "C=0 D=0 R=0 S=0 | R+ | N 1 0");
    // Not given: unknown, so never relied on.
    EXPECT_EQ(way("NONE", "S", true, "Q", false, T::PRESET), "STA-SPC-010 cell NONE: S rising to Q falling: no values of the other pins let it switch");
    EXPECT_EQ(way("NONE", "S", false, "Q", true, T::PRESET), "C=0 D=0 R=0 S=1 | R+ S- | Q 0 0 1");
}

// An enable that keeps the value: next_state names the state.
TEST(SpiceSensitize, NextStateFromTheStateItself)
{
    Libraries libraries("cell (EDF) { " + inputs("CDE") + "ff (IQ, IQN) { clocked_on : \"C\"; next_state : \"(D & E) | (IQ & !E)\"; } pin (Q) { direction : output; function : \"IQ\"; " +
                        edge_arc("C", "rising_edge") + "} }" + "cell (DIV) { " + inputs("CR") +
                        "ff (IQ, IQN) { clocked_on : \"C\"; next_state : \"IQN\"; clear : \"R\"; } pin (Q) { direction : output; function : \"IQ\"; " + edge_arc("C", "rising_edge") + "} }");
    const Way way{libraries};
    EXPECT_EQ(way("EDF", "C", true, "Q", false, T::RISING_EDGE), "C=0 D=1 E=1 | C+ C- D- C+ | Q x 1 1 1 0");
    EXPECT_EQ(way("DIV", "C", true, "Q", false, T::RISING_EDGE), "C=0 R=1 | R- C+ C- C+ | Q 0 0 1 1 0");
}

TEST(SpiceSensitize, MasterAndSlaveClocks)
{
    Libraries libraries("cell (MS) { " + inputs("ABD") + "ff (IQ, IQN) { clocked_on : \"A\"; clocked_on_also : \"B\"; next_state : \"D\"; } pin (Q) { direction : output; function : \"IQ\"; " +
                        edge_arc("B", "rising_edge") + "} }");
    const Way way{libraries};
    // A stores D, B shows it: the old value goes through both first.
    EXPECT_EQ(way("MS", "B", true, "Q", true, T::RISING_EDGE), "A=0 B=0 D=0 | A+ A- B+ B- D+ A+ B+ | Q x x x 0 0 0 0 1");
}

TEST(SpiceSensitize, Statetables)
{
    const auto cell = [](const std::string &name, const std::string &table, const std::string &output, const std::string &type)
    {
        return "cell (" + name + ") { " + inputs("CD") + "statetable (\"C D\", \"S\") { table : \"" + table + "\"; } pin (Q) { direction : output; " + output + edge_arc("C", type) + "} }";
    };
    Libraries libraries(cell("GATE", "L L : - : L, L H : - : H, H - : - : N", "state_function : \"C & S\"; ", "combinational") +
                        cell("FLIP", "R L/H : - : L/H, ~R - : - : N", "internal_node : \"S\"; ", "rising_edge") +
                        cell("TOGGLE", "R L : - : N, R H : L/H : H/L, ~R - : - : N", "internal_node : \"S\"; ", "rising_edge"));
    const Way way{libraries};
    EXPECT_EQ(way("GATE", "C", true, "Q", true, T::COMBINATIONAL), "C=0 D=1 | C+ | Q 0 1");
    EXPECT_EQ(way("GATE", "C", false, "Q", false, T::COMBINATIONAL), "C=0 D=1 | C+ C- | Q 0 1 0");
    EXPECT_EQ(way("FLIP", "C", true, "Q", true, T::RISING_EDGE), "C=0 D=0 | C+ C- D+ C+ | Q x 0 0 0 1");
    // A toggle with nothing to clear it never has a known value.
    EXPECT_EQ(way("TOGGLE", "C", true, "Q", true, T::RISING_EDGE), "STA-SPC-010 cell TOGGLE: C rising to Q rising: no values of the other pins let it switch");
}

// Of the values that let an output switch, those that leave one transistor of a parallel
// group on: what a library gives without a when is the slowest.
TEST(SpiceSensitize, FewestInParallel)
{
    Libraries libraries("cell (OAI) { " + inputs("ABC") + "pin (Z) { direction : output; function : \"!((A|B)&C)\"; " + edge_arc("C", "combinational") + edge_arc("A", "combinational") + "} }" +
                        "cell (AOI) { " + inputs("ABC") + "pin (Z) { direction : output; function : \"!((A&B)|C)\"; " + edge_arc("C", "combinational") + "} }");
    const Way way{libraries};
    EXPECT_EQ(way("OAI", "C", true, "Z", false, T::COMBINATIONAL), "A=1 B=0 C=0 | C+ | Z 1 0");
    EXPECT_EQ(way("AOI", "C", false, "Z", true, T::COMBINATIONAL), "A=1 B=0 C=1 | C- | Z 0 1");
    // A constant is stronger.
    EXPECT_EQ(way("OAI", "C", true, "Z", false, T::COMBINATIONAL, "", {{"A", true}, {"B", true}}), "A=1 B=1 C=0 | C+ | Z 1 0");
    EXPECT_EQ(way("OAI", "A", true, "Z", false, T::COMBINATIONAL), "A=0 B=0 C=1 | A+ | Z 1 0");
}

// A retention register's pins aren't in its functions: they stay as in normal use.
TEST(SpiceSensitize, RetentionPinsStayOff)
{
    Libraries libraries("cell (RET) { " + inputs("CD") + "pin (N) { direction : input; retention_pin (restore, 1); } pin (S) { direction : input; retention_pin (save, 0); } " +
                        "retention_cell : \"r\"; ff (IQ, IQN) { clocked_on : \"C\"; next_state : \"D\"; } pin (Q) { direction : output; function : \"IQ\"; " + edge_arc("C", "rising_edge") + "} }");
    const Way way{libraries};
    EXPECT_EQ(way("RET", "C", true, "Q", true, T::RISING_EDGE), "C=0 D=0 N=1 S=0 | C+ C- D+ C+ | Q x 0 0 0 1");
    EXPECT_EQ(way("RET", "C", true, "Q", true, T::RISING_EDGE, "", {{"N", false}}), "C=0 D=0 N=0 S=0 | C+ C- D+ C+ | Q x 0 0 0 1") << "unless the scenario says otherwise";
}

// A pad's own driver is off while the pad is driven from outside.
TEST(SpiceSensitize, InoutPins)
{
    Libraries libraries("cell (PAD) { " + inputs("IE") + "pin (P) { direction : inout; function : \"I\"; three_state : \"!E\"; " + edge_arc("I", "combinational") +
                        "} pin (O) { direction : output; function : \"P\"; " + edge_arc("P", "combinational") + "} }");
    const Way way{libraries};
    EXPECT_EQ(way("PAD", "P", true, "O", true, T::COMBINATIONAL), "I=0 E=0 P=0 | P+ | O 0 1");
    EXPECT_EQ(way("PAD", "I", true, "P", true, T::COMBINATIONAL), "I=0 E=1 | I+ | P 0 1");
    EXPECT_EQ(way("PAD", "P", true, "O", true, T::COMBINATIONAL, "", {{"E", true}}),
              "STA-SPC-010 cell PAD: P rising to O rising: the scenario's constants on its other pins keep it from switching");

    // A constant on the pad is a value like any other.
    Libraries gate("cell (PAD) { " + inputs("IEB") + "pin (P) { direction : inout; function : \"I\"; three_state : \"!E\"; } pin (O) { direction : output; function : \"P&B\"; " +
                   edge_arc("B", "combinational") + "} }");
    const Way with{gate};
    EXPECT_EQ(with("PAD", "B", true, "O", true, T::COMBINATIONAL, "", {{"P", true}}), "I=0 E=0 B=0 P=1 | B+ | O 0 1");
    EXPECT_EQ(with("PAD", "B", true, "O", true, T::COMBINATIONAL, "", {{"P", false}}),
              "STA-SPC-010 cell PAD: B rising to O rising: the scenario's constants on its other pins keep it from switching");
}

// Nor on the way there, nor after the measured change.
TEST(SpiceSensitize, InoutPinsAreNeverDrivenTwice)
{
    Libraries libraries("cell (REG) { " + inputs("CE") + "ff (IQ, IQN) { clocked_on : \"C\"; next_state : \"P&E\"; } pin (P) { direction : inout; function : \"IQN\"; three_state : \"!E\"; " +
                        edge_arc("E", "three_state_enable") + "} pin (O) { direction : output; function : \"IQ\"; " + edge_arc("C", "rising_edge") + "} }");
    const Way way{libraries};
    // O is 1 only after an edge with E at 1, when the cell drives P itself.
    EXPECT_EQ(way("REG", "C", true, "O", false, T::RISING_EDGE), "STA-SPC-010 cell REG: C rising to O falling: no values of the other pins let it switch");
    EXPECT_EQ(way("REG", "E", true, "P", true, T::THREE_STATE_ENABLE), "STA-SPC-010 cell REG: E rising to P rising: no values of the other pins let it switch");
}

TEST(SpiceSensitize, CellsThatCantBeWorkedOut)
{
    Libraries libraries("cell (TWO) { " + inputs("ABD") + "latch (IQ, IQN) { enable : \"A\"; enable_also : \"B\"; data_in : \"D\"; } pin (Q) { direction : output; function : \"IQ\"; " +
                        edge_arc("A", "rising_edge") + "} }" + "cell (ODD) { " + inputs("A") + "pin (Z) { direction : output; function : \"A\"; " + edge_arc("A", "combinational") + "} }" +
                        "cell (BOX) { " + inputs("A") + "pin (Z) { direction : output; " + edge_arc("A", "combinational") + "} }" +
                        "cell (WIDE) { " + inputs("ABCDEFGHIJKLMNOPQRSTU") + "pin (Z) { direction : output; function : \"A&B&C&D&E&F&G&H&I&J&K&L&M&N&O&P&Q&R&S&T&U\"; " +
                        edge_arc("A", "combinational") + "} }");
    const Way way{libraries};
    EXPECT_EQ(way("TWO", "A", true, "Q", true, T::RISING_EDGE), "STA-SPC-009 cell TWO: a latch with enable_also isn't supported");
    // The reader refuses such a name, but an edit can bring it in.
    const CompiledCell &odd = libraries.cell("ODD");
    le::LibertyPinChanges edit;
    edit.function = "A&N";
    EXPECT_TRUE(libraries.session.write("function").update_liberty_pin(odd.pins[odd.pin("Z")].id, edit));
    EXPECT_EQ(way("ODD", "A", true, "Z", true, T::COMBINATIONAL), "STA-SPC-009 cell ODD: \"A&N\" names N, which isn't one of its pins or stored values");
    EXPECT_EQ(way("BOX", "A", true, "Z", true, T::COMBINATIONAL), "STA-SPC-010 cell BOX: A rising to Z rising: Z has no function");
    EXPECT_EQ(way("WIDE", "A", true, "Z", true, T::COMBINATIONAL), "STA-SPC-009 cell WIDE: 21 inputs matter to an arc, and STA goes through at most 20");
    EXPECT_TRUE(way("WIDE", "A", true, "Z", true, T::COMBINATIONAL, "", {{"U", true}}).ends_with("| A+ | Z 0 1")) << "a constant makes it one fewer";
}

namespace
{
    struct Pdk
    {
        std::string cells, library;
    };
    const std::vector<Pdk> pdks{{"sky130/sky130A/libs.ref/sky130_fd_sc_hd", "sky130_fd_sc_hd__tt_025C_1v80.lib"},
                                {"gf180mcu/gf180mcuD/libs.ref/gf180mcu_fd_sc_mcu7t5v0", "gf180mcu_fd_sc_mcu7t5v0__tt_025C_5v00.lib"},
                                {"ihp-sg13g2/ihp-sg13g2/libs.ref/sg13g2_stdcell", "sg13g2_stdcell_typ_1p20V_25C.lib"}};
}

// Every arc of the open PDKs that tools/fetch_pdk.sh has fetched.
TEST(SpiceSensitize, TheOpenPdksArcs)
{
    const char *directory = std::getenv("STA_PDK_DIR");
    if (!directory)
        GTEST_SKIP() << "STA_PDK_DIR isn't set";
    int found = 0;
    for (const Pdk &pdk : pdks)
    {
        const std::filesystem::path file = std::filesystem::path(directory) / pdk.cells / "lib" / pdk.library;
        if (!std::filesystem::exists(file))
            continue;
        ++found;
        Libraries libraries(std::vector{file.string()});
        int arcs = 0, switched = 0;
        std::map<std::string, int> why;
        for (const CompiledCell &cell : libraries.compiled->libraries().front()->cells())
        {
            const auto logic = libraries.logic(cell);
            ASSERT_TRUE(logic) << logic.error().text;
            for (const CompiledArc &arc : cell.arcs)
            {
                if (!is_simulated(arc.timing_type) || arc.from_pin == arc.to_pin)
                    continue;
                for (const bool to_rise : transitions(arc))
                {
                    ++arcs;
                    std::string reason;
                    bool any = false;
                    for (const bool from_rise : {true, false})
                    {
                        const auto way = sensitize(*logic, cell, arc, from_rise, to_rise);
                        any |= way.has_value();
                        if (!way)
                            reason = way.error().text;
                    }
                    switched += any;
                    if (!any)
                        ++why[std::format("{} {}", le::to_string(arc.timing_type), reason)];
                }
            }
        }
        std::cout << pdk.library << ": " << switched << " of " << arcs << "\n";
        for (const auto &[reason, count] : why)
            ADD_FAILURE() << count << " " << reason;
    }
    if (!found)
        GTEST_SKIP() << "no PDK in " << directory;
}

// The same vectors on the PDKs' transistors: ngspice gives each output the level that
// the logic model says, after every change. It takes 25 minutes, so only with STA_SPICE=1.
TEST(SpiceSensitize, TheOpenPdksArcsInNgspice)
{
    const char *directory = std::getenv("STA_PDK_DIR"), *wanted = std::getenv("STA_SPICE");
    if (!directory || !wanted || std::string_view(wanted) != "1")
        GTEST_SKIP() << "STA_SPICE=1 and STA_PDK_DIR aren't set";
    struct Models
    {
        const Pdk &pdk;
        std::string netlist, models, only;
        double supply;
    };
    const std::filesystem::path root = directory;
    const std::string sky = (root / "sky130/sky130A").string(), gf = (root / "gf180mcu/gf180mcuD").string();
    const std::vector<Models> all{
        {pdks[1], gf + "/libs.ref/gf180mcu_fd_sc_mcu7t5v0/spice/gf180mcu_fd_sc_mcu7t5v0.spice",
         ".include " + gf + "/libs.tech/ngspice/design.ngspice\n.lib " + gf + "/libs.tech/ngspice/sm141064.ngspice typical\n", "_1", 5},
        {pdks[0], sky + "/libs.ref/sky130_fd_sc_hd/spice/sky130_fd_sc_hd.spice", ".lib " + sky + "/libs.tech/ngspice/sky130.lib.spice tt\n", "_1", 1.8},
    };
    const std::filesystem::path scratch = std::filesystem::temp_directory_path() / std::format("sta_spice_sensitize_{}", getpid());
    std::filesystem::create_directories(scratch);
    constexpr double period = 10; // ns, between changes
    struct Expected
    {
        std::string what;
        Level level;
    };
    for (const Models &m : all)
    {
        if (!std::filesystem::exists(m.netlist))
            continue;
        SCOPED_TRACE(m.pdk.library);
        Libraries libraries(std::vector{(root / m.pdk.cells / "lib" / m.pdk.library).string()});
        const auto netlists = sta::spice::CellNetlists::read(std::vector{m.netlist});
        ASSERT_TRUE(netlists) << netlists.error().text;
        std::vector<std::string> decks;                    // each a part of the instances
        std::vector<std::map<std::string, Expected>> want; // by measurement
        int instances = 0;
        double end = 0;
        std::vector<double> ends;
        const auto instance = [&](const CompiledCell &cell, const Sensitization &way, bool swap)
        {
            if (instances++ % 25 == 0)
            {
                decks.emplace_back();
                want.emplace_back();
                ends.push_back(0);
                end = 0;
            }
            const std::string n = std::to_string(instances);
            std::string &deck = decks.back();
            std::vector<Change> changes = way.changes;
            if (swap)
                std::swap(changes[changes.size() - 1], changes[changes.size() - 2]);
            const auto node = [&](std::size_t pin) { return std::format("p{}_{}", n, pin); };
            for (std::size_t pin = 0; pin < cell.pins.size(); ++pin)
            {
                if (!way.start[pin])
                    continue;
                const auto volts = [&](bool high) { return high ? m.supply : 0.0; };
                double now = volts(*way.start[pin]);
                std::string wave = std::format("0 {}", now);
                for (std::size_t c = 0; c < changes.size(); ++c)
                    if (changes[c].pin == static_cast<int>(pin))
                    {
                        const double at = static_cast<double>(c + 1) * period;
                        wave += std::format(" {}n {} {}n {}", at, now, at + 0.1, volts(changes[c].rise));
                        now = volts(changes[c].rise);
                    }
                deck += std::format("v{} {} 0 pwl({})\n", node(pin), node(pin), wave);
            }
            // A floating output goes to the middle.
            deck += std::format("r{} {} mid 200k\n", n, node(way.output));
            const auto *subckt = netlists->find(cell.name);
            ASSERT_TRUE(subckt) << cell.name;
            sta::spice::Setup setup;
            const auto ports = sta::spice::match_ports(cell, *subckt, setup);
            ASSERT_TRUE(ports) << ports.error().text;
            deck += "x" + n;
            for (const auto &port : *ports)
            {
                using P = le::LibertyPgType;
                if (port.kind == sta::spice::CellPort::Kind::pin)
                    deck += " " + node(port.index);
                else
                {
                    const P type = cell.pg_pins[port.index].pg_type;
                    deck += type == P::PRIMARY_POWER || type == P::BACKUP_POWER || type == P::NWELL ? " vdd" : " 0";
                }
            }
            deck += " " + cell.name + "\n";
            for (std::size_t l = 0; l < way.levels.size(); ++l)
            {
                const bool last = l + 1 == way.levels.size(), changed = swap && l + 2 == way.levels.size();
                const Level level = swap && last ? way.violated : way.levels[l];
                if (level == Level::unknown || changed)
                    continue;
                const std::string name = std::format("m{}_{}", n, l);
                deck += std::format(".meas tran {} find v({}) at={}n\n", name, node(way.output), (static_cast<double>(l) + 0.95) * period);
                want.back()[name] = {std::format("{} {}{}", cell.name, text(cell, way), swap ? " in the wrong order" : ""), level};
            }
            end = std::max(end, static_cast<double>(way.levels.size()) * period);
            ends.back() = end;
        };
        int cells = 0;
        for (const CompiledCell &cell : libraries.compiled->libraries().front()->cells())
        {
            if (!cell.name.ends_with(m.only))
                continue;
            ++cells;
            const auto logic = libraries.logic(cell);
            ASSERT_TRUE(logic);
            // One vector for each way of an arc; other whens repeat it.
            std::set<std::string> done;
            for (const CompiledArc &arc : cell.arcs)
                for (const bool to_rise : transitions(arc))
                    for (const bool from_rise : {true, false})
                    {
                        if (!is_simulated(arc.timing_type) || arc.from_pin == arc.to_pin)
                            continue;
                        const auto way = sensitize(*logic, cell, arc, from_rise, to_rise);
                        if (!way || !done.insert(std::format("{} {} {} {} {}", arc.from_pin, arc.to_pin, le::to_string(arc.timing_type), from_rise, to_rise)).second)
                            continue;
                        instance(cell, *way, false);
                        if (is_check(arc.timing_type))
                            instance(cell, *way, true);
                    }
        }
        std::vector<sta::spice::Job> jobs;
        const auto simulator = le::StaSpiceSimulator::NGSPICE;
        for (std::size_t d = 0; d < decks.size(); ++d)
        {
            const std::string name = (scratch / std::format("{}_{}", cells, d)).string();
            std::ofstream(name + ".sp") << "* arcs\n" << m.models << ".include " << m.netlist << "\nvdd vdd 0 " << m.supply << "\nvmid mid 0 " << m.supply / 2 << "\n"
                                        << decks[d] << ".tran 0.05n " << ends[d] << "n\n.end\n";
            jobs.push_back({.command = sta::spice::command_for(sta::spice::default_command(simulator), name + ".sp", name + ".log", scratch.string()),
                            .directory = scratch.string(), .output = "", .time_limit = 3600});
        }
        const auto outcomes = sta::spice::run_jobs(jobs, 4);
        int right = 0, wrong = 0;
        for (std::size_t d = 0; d < jobs.size(); ++d)
        {
            if (outcomes[d].status == sta::spice::Outcome::Status::not_started)
                GTEST_SKIP() << outcomes[d].why;
            EXPECT_EQ(outcomes[d].status, sta::spice::Outcome::Status::done) << outcomes[d].why;
            const auto results = sta::spice::read_results(simulator, (scratch / std::format("{}_{}.log", cells, d)).string());
            ASSERT_TRUE(results) << results.error().text;
            std::map<std::string, double> measured;
            for (const auto &one : results->front())
                if (one.value)
                    measured[one.name] = *one.value / m.supply;
            for (const auto &[name, expected] : want[d])
            {
                ASSERT_TRUE(measured.contains(name)) << name;
                const double v = measured[name];
                const bool ok = expected.level == Level::low ? v < 0.1 : expected.level == Level::high ? v > 0.9 : v > 0.3 && v < 0.7;
                ++(ok ? right : wrong);
                EXPECT_TRUE(ok) << expected.what << ": " << name << " is " << v << " of the supply, not " << letter(expected.level);
            }
        }
        std::cout << m.pdk.library << ": " << cells << " cells, " << instances << " simulated, " << right << " levels right, " << wrong << " wrong\n";
    }
    std::filesystem::remove_all(scratch);
}
