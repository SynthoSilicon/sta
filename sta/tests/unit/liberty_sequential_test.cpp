// Liberty functions, sequentials and unateness in the library model
// (STA-012, plan §5.1.3): what the builder derives from them, and the
// compiled pins' functions and truth tables.

#include "engine/engine.hpp"
#include "liberty/builder.hpp"
#include "liberty/compiled.hpp"
#include "liberty/function.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <string>

namespace
{
    using sta::liberty::BuildResult;
    using sta::liberty::CellBuild;
    using sta::liberty::Function;
    using sta::liberty::TruthTable;

    const std::filesystem::path liberty_dir = std::filesystem::path(STA_TEST_DATA_DIR) / "liberty";

    std::string library(std::string_view body)
    {
        return std::format(R"x(library (t) {{
  time_unit : "1ns";
  capacitive_load_unit (1, pf);
  type (bus4) {{ base_type : array; data_type : bit; bit_width : 4; bit_from : 0; bit_to : 3; }}
  {}
}}
)x",
                           body);
    }

    BuildResult build(std::string_view text)
    {
        BuildResult result = sta::liberty::build_text(text, "t.lib");
        for (const sta::Error &error : result.errors)
            ADD_FAILURE() << error.id << " " << error.text;
        return result;
    }

    std::vector<std::string> error_ids(const BuildResult &result)
    {
        std::vector<std::string> ids;
        for (const sta::Error &error : result.errors)
            ids.push_back(error.id);
        return ids;
    }

    const CellBuild &cell(const BuildResult &result, std::string_view name)
    {
        for (const CellBuild &c : result.libraries.at(0).cells)
            if (c.data.name == name)
                return c;
        ADD_FAILURE() << "no cell " << name;
        return result.libraries.at(0).cells.at(0);
    }

    const le::StaLibPinData &pin(const CellBuild &c, std::string_view name)
    {
        for (const le::StaLibPinData &p : c.pins)
            if (p.name == name)
                return p;
        ADD_FAILURE() << "no pin " << name << " on " << c.data.name;
        return c.pins.at(0);
    }

    Function parse(const std::string &text)
    {
        auto f = Function::parse(text);
        EXPECT_TRUE(f) << text;
        return f ? *f : *Function::parse("0");
    }

    using Values = std::map<std::string, bool>;

    void expect_truth_table(const std::string &text, const std::function<bool(const Values &)> &reference, const std::string &what)
    {
        auto table = TruthTable::of(parse(text));
        ASSERT_TRUE(table) << what;
        for (std::uint64_t row = 0; row < table->rows(); ++row)
        {
            Values values;
            for (std::size_t i = 0; i < table->variables.size(); ++i)
                values[table->variables[i]] = (row >> i) & 1;
            EXPECT_EQ(table->at(row), reference(values)) << what << " row " << row;
        }
    }
}

// The function (or state_function) of every output of the synthetic
// library, as a truth table, against what the cell is meant to do.
TEST(LibertySequential, TruthTablesOfEverySyntheticCell)
{
    auto result = sta::liberty::build_file((liberty_dir / "sta_tt_0p9v_nldm.lib").string());
    ASSERT_TRUE(result);
    ASSERT_TRUE(result->ok()) << result->errors[0].text;
    using F = std::function<bool(const Values &)>;
    auto v = [](const char *name) -> F { return [name](const Values &x) { return x.at(name); }; };
    const std::map<std::string, F> expected{
        {"INV_X1", [](const Values &x) { return !x.at("A"); }},
        {"INV_X2", [](const Values &x) { return !x.at("A"); }},
        {"BUF_X1", v("A")},
        {"BUF_X2", v("A")},
        {"CKBUF_X1", v("A")},
        {"NAND2_X1", [](const Values &x) { return !(x.at("A") && x.at("B")); }},
        {"NOR2_X1", [](const Values &x) { return !(x.at("A") || x.at("B")); }},
        {"AOI21_X1", [](const Values &x) { return !((x.at("A1") && x.at("A2")) || x.at("B")); }},
        {"MUX2_X1", [](const Values &x) { return x.at("S") ? x.at("I1") : x.at("I0"); }},
        {"XOR2_X1", [](const Values &x) { return x.at("A") != x.at("B"); }},
        {"TBUF_X1", v("A")},
        {"DFF_X1", v("IQ")},
        {"DFFR_X1", v("IQ")},
        {"LATCH_X1", v("IQ")},
        {"ICG_X1", [](const Values &x) { return x.at("CK") && x.at("IQ"); }},
        {"TIEHI_X1", [](const Values &) { return true; }},
        {"TIELO_X1", [](const Values &) { return false; }},
        {"LSLH_X1", v("A")},
        {"ISO_X1", [](const Values &x) { return x.at("A") && !x.at("ISO"); }},
        {"AOBUF_X1", v("A")},
    };
    const auto &cells = result->libraries.at(0).cells;
    EXPECT_EQ(cells.size(), expected.size());
    for (const CellBuild &c : cells)
    {
        auto it = expected.find(c.data.name);
        ASSERT_NE(it, expected.end()) << c.data.name;
        int outputs = 0;
        for (const le::StaLibPinData &p : c.pins)
        {
            const std::string &text = p.function.empty() ? p.state_function : p.function;
            if (p.direction != le::StaPinDirection::OUTPUT || text.empty())
                continue;
            ++outputs;
            expect_truth_table(text, it->second, c.data.name + "/" + p.name);
        }
        EXPECT_EQ(outputs, 1) << c.data.name;
    }
    // TBUF's output is driven while EN is high.
    expect_truth_table(pin(cell(*result, "TBUF_X1"), "Z").three_state, [](const Values &x) { return !x.at("EN"); }, "TBUF three_state");
}

TEST(LibertySequential, RegisterClassesOfTheSyntheticLibrary)
{
    auto result = sta::liberty::build_file((liberty_dir / "sta_tt_0p9v_nldm.lib").string());
    ASSERT_TRUE(result && result->ok());
    using R = le::StaRegisterClass;
    EXPECT_EQ(cell(*result, "INV_X1").data.register_class, R::NONE);
    EXPECT_EQ(cell(*result, "DFF_X1").data.register_class, R::FLIP_FLOP);
    EXPECT_EQ(cell(*result, "DFFR_X1").data.register_class, R::FLIP_FLOP);
    EXPECT_EQ(cell(*result, "LATCH_X1").data.register_class, R::LATCH);

    const CellBuild &dffr = cell(*result, "DFFR_X1");
    ASSERT_EQ(dffr.sequentials.size(), 1u);
    const le::StaLibSequentialData &ff = dffr.sequentials[0];
    EXPECT_EQ(ff.name, "IQ");
    EXPECT_EQ(ff.kind, le::StaSequentialKind::FF);
    EXPECT_EQ(ff.variable_2, "IQN");
    EXPECT_EQ(ff.clocked_on, "CK");
    EXPECT_EQ(ff.next_state, "D");
    EXPECT_EQ(ff.clear, "!RN");
    EXPECT_EQ(ff.bits, 1);
    EXPECT_EQ(ff.bit, -1);
    EXPECT_TRUE(pin(dffr, "CK").register_clock);
    EXPECT_TRUE(pin(dffr, "D").register_data);
    EXPECT_TRUE(pin(dffr, "RN").register_clear);
    EXPECT_FALSE(pin(dffr, "D").register_clock);
    EXPECT_EQ(pin(dffr, "Q").state_variable, "IQ");
    EXPECT_FALSE(pin(dffr, "Q").state_inverted);

    // The integrated clock gate: a latch on !CK, and its pins' roles.
    const CellBuild &icg = cell(*result, "ICG_X1");
    EXPECT_EQ(icg.data.register_class, R::LATCH);
    EXPECT_EQ(icg.data.clock_gating, "latch_posedge");
    EXPECT_EQ(pin(icg, "CK").clock_gate_role, le::StaClockGateRole::CLOCK);
    EXPECT_EQ(pin(icg, "E").clock_gate_role, le::StaClockGateRole::ENABLE);
    EXPECT_EQ(pin(icg, "GCK").clock_gate_role, le::StaClockGateRole::OUTPUT);
    EXPECT_TRUE(pin(icg, "CK").register_clock);
    EXPECT_TRUE(pin(icg, "E").register_data);
}

TEST(LibertySequential, MasterSlaveInvertedOutputAndPreset)
{
    BuildResult result = build(library(R"x(
  cell (MS) {
    ff (IQ, IQN) {
      clocked_on : "CK";
      clocked_on_also : "CK'";
      next_state : "D";
      clear : "!RN";
      preset : "!SN";
      clear_preset_var1 : l;
      clear_preset_var2 : H;
    }
    pin (CK) { direction : input; clock : true; }
    pin (D) { direction : input; }
    pin (RN) { direction : input; }
    pin (SN) { direction : input; }
    pin (QN) { direction : output; function : "IQN"; }
    pin (Q) { direction : output; function : "!IQN"; }
  })x"));
    const CellBuild &ms = cell(result, "MS");
    EXPECT_EQ(ms.data.register_class, le::StaRegisterClass::MASTER_SLAVE);
    const le::StaLibSequentialData &ff = ms.sequentials.at(0);
    EXPECT_EQ(ff.clocked_on_also, "CK'");
    EXPECT_EQ(ff.clear_preset_var1, "L");
    EXPECT_EQ(ff.clear_preset_var2, "H");
    EXPECT_TRUE(pin(ms, "SN").register_preset);
    EXPECT_EQ(pin(ms, "QN").state_variable, "IQN");
    EXPECT_FALSE(pin(ms, "QN").state_inverted);
    EXPECT_EQ(pin(ms, "Q").state_variable, "IQN");
    EXPECT_TRUE(pin(ms, "Q").state_inverted);
}

// A bank is one sequential per bit; the bus pins' functions and the bank's
// expressions name one bit each.
TEST(LibertySequential, BanksExpandPerBit)
{
    BuildResult result = build(library(R"x(
  cell (DFF4) {
    ff_bank (IQ, IQN, 4) {
      clocked_on : "CK";
      next_state : "D & !SE | SI & SE";
    }
    pin (CK) { direction : input; }
    pin (SE) { direction : input; }
    bus (D) { bus_type : bus4; direction : input; }
    bus (SI) { bus_type : bus4; direction : input; }
    bus (Q) { bus_type : bus4; direction : output; function : "IQ"; }
  }
  cell (LAT2) {
    latch_bank (IQ, IQN, 2) { enable : "G"; data_in : "D"; }
    pin (G) { direction : input; }
    bundle (D) { members (D0, D1); direction : input; }
    bundle (Q) { members (Q0, Q1); direction : output; function : "IQN'"; }
  })x"));
    const CellBuild &dff4 = cell(result, "DFF4");
    EXPECT_EQ(dff4.data.register_class, le::StaRegisterClass::FLIP_FLOP_BANK);
    ASSERT_EQ(dff4.sequentials.size(), 4u);
    for (int k = 0; k < 4; ++k)
    {
        const le::StaLibSequentialData &bit = dff4.sequentials[k];
        EXPECT_EQ(bit.kind, le::StaSequentialKind::FF_BANK);
        EXPECT_EQ(bit.name, std::format("IQ[{}]", k));
        EXPECT_EQ(bit.variable_2, std::format("IQN[{}]", k));
        EXPECT_EQ(bit.bank, "IQ");
        EXPECT_EQ(bit.bit, k);
        EXPECT_EQ(bit.bits, 4);
        EXPECT_EQ(bit.clocked_on, "CK");
        EXPECT_EQ(bit.next_state, std::format("D[{0}] & !SE | SI[{0}] & SE", k));
        const le::StaLibPinData &q = pin(dff4, std::format("Q[{}]", k));
        EXPECT_EQ(q.function, std::format("IQ[{}]", k));
        EXPECT_EQ(q.state_variable, std::format("IQ[{}]", k));
        EXPECT_TRUE(pin(dff4, std::format("D[{}]", k)).register_data);
    }
    EXPECT_TRUE(pin(dff4, "CK").register_clock);

    const CellBuild &lat2 = cell(result, "LAT2");
    EXPECT_EQ(lat2.data.register_class, le::StaRegisterClass::LATCH_BANK);
    ASSERT_EQ(lat2.sequentials.size(), 2u);
    EXPECT_EQ(lat2.sequentials[1].data_in, "D1");
    EXPECT_EQ(pin(lat2, "Q1").function, "!IQN[1]");
    EXPECT_TRUE(pin(lat2, "Q1").state_inverted);
}

TEST(LibertySequential, Statetable)
{
    BuildResult result = build(library(R"x(
  cell (ST) {
    statetable ("D CK", "IQ") {
      table : "H R : - : H, \
               L R : - : L, \
               - ~R : - : N";
    }
    pin (D) { direction : input; }
    pin (CK) { direction : input; }
    pin (Q) { direction : output; function : "IQ"; internal_node : IQ; }
  })x"));
    const CellBuild &st = cell(result, "ST");
    EXPECT_EQ(st.data.register_class, le::StaRegisterClass::STATETABLE);
    ASSERT_EQ(st.sequentials.size(), 1u);
    const le::StaLibSequentialData &table = st.sequentials[0];
    EXPECT_EQ(table.kind, le::StaSequentialKind::STATETABLE);
    EXPECT_EQ(table.name, "IQ");
    EXPECT_EQ(table.input_nodes, (std::vector<std::string>{"D", "CK"}));
    EXPECT_EQ(table.internal_nodes, (std::vector<std::string>{"IQ"}));
    EXPECT_EQ(table.table, (std::vector<std::string>{"H R : - : H", "L R : - : L", "- ~R : - : N"}));
    EXPECT_EQ(pin(st, "Q").state_variable, "IQ");
    EXPECT_EQ(pin(st, "Q").internal_node, "IQ");
}

TEST(LibertySequential, ModeDefinitions)
{
    BuildResult result = build(library(R"x(
  cell (M) {
    mode_definition (rw) {
      mode_value (read) { when : "R"; sdf_cond : "R == 1'b1"; }
      mode_value (write) { when : "!R"; }
    }
    pin (R) { direction : input; }
    pin (Z) { direction : output; function : "R"; timing () { related_pin : "R"; mode (rw, read); } }
  })x"));
    const CellBuild &m = cell(result, "M");
    ASSERT_EQ(m.modes.size(), 1u);
    EXPECT_EQ(m.modes[0].name, "rw");
    EXPECT_EQ(m.modes[0].values, (std::vector<std::string>{"read", "write"}));
    EXPECT_EQ(m.modes[0].whens, (std::vector<std::string>{"R", "!R"}));
    EXPECT_EQ(m.modes[0].sdf_conds, (std::vector<std::string>{"R == 1'b1", ""}));
    EXPECT_EQ(m.arcs.at(0).data.mode_name, "rw");
}

// timing_sense left out of a combinational arc comes from the function;
// a sense the library gives is kept.
TEST(LibertySequential, InferredUnateness)
{
    BuildResult result = build(library(R"x(
  cell (C) {
    pin (A) { direction : input; }
    pin (B) { direction : input; }
    pin (S) { direction : input; }
    pin (Z) { direction : output; function : "!(A & B)";
      timing () { related_pin : "A"; }
      timing () { related_pin : "B"; timing_sense : non_unate; }
    }
    pin (Y) { direction : output; function : "A & S | B & !S";
      timing () { related_pin : "A S"; }
    }
    pin (W) { direction : output; function : "A";
      timing () { related_pin : "B"; }
      timing () { related_pin : "A"; timing_type : combinational_rise; }
    }
  })x"));
    const CellBuild &c = cell(result, "C");
    auto arc = [&](std::string_view from, std::string_view to) -> const le::StaLibArcData &
    {
        for (const auto &a : c.arcs)
            if (c.pins[a.from_pin].name == from && c.pins[a.to_pin].name == to)
                return a.data;
        ADD_FAILURE() << from << " -> " << to;
        return c.arcs.at(0).data;
    };
    EXPECT_EQ(arc("A", "Z").timing_sense, le::StaTimingSense::NEGATIVE_UNATE);
    EXPECT_TRUE(arc("A", "Z").timing_sense_inferred);
    EXPECT_EQ(arc("B", "Z").timing_sense, le::StaTimingSense::NON_UNATE);
    EXPECT_FALSE(arc("B", "Z").timing_sense_inferred);
    EXPECT_EQ(arc("A", "Y").timing_sense, le::StaTimingSense::POSITIVE_UNATE);
    EXPECT_EQ(arc("S", "Y").timing_sense, le::StaTimingSense::NON_UNATE);
    // W doesn't depend on B: nothing to infer.
    EXPECT_EQ(arc("B", "W").timing_sense, le::StaTimingSense::NONE);
    EXPECT_FALSE(arc("B", "W").timing_sense_inferred);
    EXPECT_EQ(arc("A", "W").timing_sense, le::StaTimingSense::POSITIVE_UNATE);
}

// Under a when condition, and through a transparent latch.
TEST(LibertySequential, InferredUnatenessUnderWhenAndThroughLatches)
{
    BuildResult result = build(library(R"x(
  cell (X) {
    pin (A) { direction : input; }
    pin (B) { direction : input; }
    pin (Z) { direction : output; function : "A ^ B";
      timing () { related_pin : "A"; when : "!B"; }
      timing () { related_pin : "A"; when : "B"; }
      timing () { related_pin : "A"; }
    }
  }
  cell (L) {
    latch (IQ, IQN) { enable : "G"; data_in : "D"; }
    pin (G) { direction : input; }
    pin (D) { direction : input; }
    pin (Q) { direction : output; function : "IQ"; timing () { related_pin : "D"; } }
    pin (QN) { direction : output; function : "IQN"; timing () { related_pin : "D"; } }
  })x"));
    const CellBuild &x = cell(result, "X");
    ASSERT_EQ(x.arcs.size(), 3u);
    EXPECT_EQ(x.arcs[0].data.timing_sense, le::StaTimingSense::POSITIVE_UNATE);
    EXPECT_EQ(x.arcs[1].data.timing_sense, le::StaTimingSense::NEGATIVE_UNATE);
    EXPECT_EQ(x.arcs[2].data.timing_sense, le::StaTimingSense::NON_UNATE);
    const CellBuild &l = cell(result, "L");
    ASSERT_EQ(l.arcs.size(), 2u);
    EXPECT_EQ(l.arcs[0].data.timing_sense, le::StaTimingSense::POSITIVE_UNATE);
    EXPECT_EQ(l.arcs[1].data.timing_sense, le::StaTimingSense::NEGATIVE_UNATE);
    EXPECT_TRUE(l.arcs[1].data.timing_sense_inferred);
}

TEST(LibertySequential, Errors)
{
    struct Case
    {
        const char *body;
        const char *id;
        const char *line;
    };
    const Case cases[] = {
        {R"x(cell (X) { pin (A) { direction : input; }
  pin (Z) { direction : output; function : "A &"; } })x", "STA-LIB-014", "t.lib:6:"},
        {R"x(cell (X) { pin (A) { direction : input; }
  pin (Z) { direction : output; function : "A & NOPE"; } })x", "STA-LIB-015", "t.lib:6:"},
        {R"x(cell (X) { pin (A) { direction : input; }
  pin (Z) { direction : output; function : "A";
    timing () { related_pin : "A"; when : "B"; } } })x", "STA-LIB-015", "t.lib:7:"},
        {R"x(cell (X) { bus (D) { bus_type : bus4; direction : input; }
  pin (Z) { direction : output; function : "D"; } })x", "STA-LIB-015", "t.lib:6:"},
        {R"x(cell (X) { ff (IQ, IQN) { clocked_on : "CK"; }
  pin (CK) { direction : input; } })x", "STA-LIB-016", "t.lib:5:"},
        {R"x(cell (X) { ff (IQ, IQN) { clocked_on : "CK"; next_state : "CK";
  clear_preset_var1 : Q; }
  pin (CK) { direction : input; } })x", "STA-LIB-016", "t.lib:6:"},
        {R"x(cell (X) { ff_bank (IQ, IQN, two) { clocked_on : "CK"; next_state : "CK"; }
  pin (CK) { direction : input; } })x", "STA-LIB-016", "t.lib:5:"},
        {R"x(cell (X) { statetable ("A", "IQ") { table : "H : - : H, L - : - : L"; }
  pin (A) { direction : input; } })x", "STA-LIB-016", "t.lib:5:"},
        {R"x(cell (X) { pg_pin (VDD) { pg_type : primary_power; }
  pin (Z) { direction : output; power_down_function : "!VDD | VSS"; } })x", "STA-LIB-015", "t.lib:6:"},
    };
    for (const Case &c : cases)
    {
        BuildResult result = sta::liberty::build_text(library(c.body), "t.lib");
        ASSERT_FALSE(result.ok()) << c.body;
        EXPECT_EQ(result.errors[0].id, c.id) << c.body << "\n" << result.errors[0].text;
        EXPECT_TRUE(result.errors[0].text.starts_with(c.line)) << result.errors[0].text;
    }
    // power_down_function may name pg pins.
    build(library(R"x(cell (X) { pg_pin (VDD) { pg_type : primary_power; } pg_pin (VSS) { pg_type : primary_ground; }
  pin (Z) { direction : output; power_down_function : "!VDD | VSS"; } })x"));
    // A bad function on a bus is reported once, not once per bit.
    BuildResult bus = sta::liberty::build_text(library(R"x(cell (X) {
  bus (Q) { bus_type : bus4; direction : output; function : "NOPE"; } })x"), "t.lib");
    EXPECT_EQ(error_ids(bus), std::vector<std::string>{"STA-LIB-015"});
}

TEST(LibertySequential, CreatedAndCompiled)
{
    le::ext::register_all();
    le::Session session;
    le::ext::ExtensionContext ctx(session.handle(), "sta");
    auto engine = sta::engine(ctx);
    auto result = sta::liberty::build_file((liberty_dir / "sta_tt_0p9v_nldm.lib").string());
    ASSERT_TRUE(result && result->ok());
    {
        le::ext::WriteView view = session.write("read");
        ASSERT_TRUE(sta::liberty::create_library(view, std::move(result->libraries.at(0))));
    }
    le::ext::ReadView view = session.read();
    const le::Root &root = view.root();
    EXPECT_EQ(root.get_sta_lib_sequential_ids().size(), 4u); // DFF, DFFR, LATCH, ICG
    auto libraries = engine->libraries(root);
    const auto *lib = libraries->library("sta_tt_0p9v");
    ASSERT_TRUE(lib);
    const auto *nand = lib->cell("NAND2_X1");
    ASSERT_TRUE(nand);
    const auto &z = nand->pins[nand->pin("Z")];
    ASSERT_TRUE(z.function && z.truth_table);
    EXPECT_EQ(z.truth_table->words[0], 0b0111u);
    EXPECT_EQ(lib->cell("DFF_X1")->register_class, le::StaRegisterClass::FLIP_FLOP);
    EXPECT_TRUE(lib->cell("ICG_X1")->is_clock_gate);
    const auto *tbuf = lib->cell("TBUF_X1");
    EXPECT_TRUE(tbuf->pins[tbuf->pin("Z")].three_state);
}

// On Nangate45 every combinational arc's declared timing_sense equals the
// one its pin's function gives (STA_BENCH_DATA, not in CI).
TEST(LibertySequential, BenchNangate45Unateness)
{
    const char *data = std::getenv("STA_BENCH_DATA");
    if (!data)
        GTEST_SKIP() << "STA_BENCH_DATA not set";
    const std::string path = std::string(data) + "/__Nangate/NangateOpenCellLibrary_typical_ccs.lib";
    if (!std::filesystem::exists(path))
        GTEST_SKIP() << path << " not found";
    const auto start = std::chrono::steady_clock::now();
    auto result = sta::liberty::build_file(path);
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    ASSERT_TRUE(result);
    ASSERT_TRUE(result->ok()) << result->errors[0].text;
    int compared = 0, sequential = 0;
    for (const CellBuild &c : result->libraries.at(0).cells)
    {
        sequential += c.data.register_class != le::StaRegisterClass::NONE;
        for (const auto &arc : c.arcs)
        {
            using T = le::StaTimingType;
            const T type = arc.data.timing_type;
            if (arc.from_pin < 0 || arc.data.timing_sense_inferred || arc.data.timing_sense == le::StaTimingSense::NONE ||
                (type != T::COMBINATIONAL && type != T::COMBINATIONAL_RISE && type != T::COMBINATIONAL_FALL))
                continue;
            if (c.pins[arc.to_pin].function.empty())
                continue;
            const auto sense = sta::liberty::arc_timing_sense(c, arc);
            EXPECT_EQ(sense, arc.data.timing_sense) << c.data.name << " " << c.pins[arc.from_pin].name << " -> " << c.pins[arc.to_pin].name;
            ++compared;
        }
    }
    EXPECT_GT(compared, 500);
    EXPECT_GT(sequential, 10);
    std::printf("[bench] Nangate45 built in %.3f s; %d declared senses match their functions; %d sequential cells\n", seconds, compared,
                sequential);
}
