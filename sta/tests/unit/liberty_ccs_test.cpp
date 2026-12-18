// Liberty CCS timing data (STA-013, plan §5.1.4): output current vectors,
// receiver capacitance and normalized driver waveforms, built, created and
// compiled, and left out with skip_ccs.

#include "engine/engine.hpp"
#include "liberty/builder.hpp"
#include "liberty/compiled.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <set>
#include <string>
#include <vector>

namespace
{
    using sta::liberty::BuildOptions;
    using sta::liberty::BuildResult;
    using sta::liberty::CellBuild;
    using sta::liberty::CompiledTable;
    using K = le::StaTableKind;

    const std::filesystem::path liberty_dir = std::filesystem::path(STA_TEST_DATA_DIR) / "liberty";
    const std::string ccs_file = (liberty_dir / "sta_tt_0p9v_ccs.lib").string();

    // The generator's CCS grid and supply (tests/gen/gen_liberty.py).
    const std::vector<double> ccs_slews{0.01e-9, 0.1e-9, 0.5e-9};
    const std::vector<double> ccs_loads{0.001e-12, 0.01e-12, 0.1e-12};
    const std::vector<double> slews{0.01e-9, 0.05e-9, 0.1e-9, 0.2e-9, 0.5e-9};
    constexpr double vdd = 0.9;

    BuildResult build_ccs(const BuildOptions &options = {})
    {
        auto result = sta::liberty::build_file(ccs_file, options);
        EXPECT_TRUE(result);
        if (!result)
            return {};
        for (const sta::Error &error : result->errors)
            ADD_FAILURE() << error.id << " " << error.text;
        return std::move(*result);
    }

    std::string library(std::string_view body)
    {
        return std::format(R"x(library (t) {{
  time_unit : "1ns";
  current_unit : "1mA";
  capacitive_load_unit (1, pf);
  output_current_template (ccs) {{
    variable_1 : input_net_transition;
    variable_2 : total_output_net_capacitance;
    variable_3 : time;
  }}
  lu_table_template (nlv) {{
    variable_1 : input_net_transition;
    variable_2 : normalized_voltage;
    index_1 ("0.1, 0.2");
    index_2 ("0, 1");
  }}
  lu_table_template (no_time) {{
    variable_1 : input_net_transition;
    variable_2 : total_output_net_capacitance;
  }}
  {}
}}
)x",
                           body);
    }

    // A cell INV with an output_current_rise table holding `vectors`.
    std::string inv_with(std::string_view vectors, std::string_view pin_extra = "")
    {
        return std::format(R"x(cell (INV) {{
    pin (A) {{ direction : input; capacitance : 0.002; {} }}
    pin (Z) {{
      direction : output;
      function : "!A";
      timing () {{
        related_pin : "A";
        output_current_rise () {{
{}
        }}
      }}
    }}
  }})x",
                           pin_extra, vectors);
    }

    std::string vector(double slew, double load, std::string_view times = "1, 2, 3", std::string_view values = "0, 1, 0",
                       std::string_view reference = "reference_time : 0.5;", std::string_view templ = "ccs")
    {
        return std::format(R"x(          vector ({}) {{ {} index_1 ("{}"); index_2 ("{}"); index_3 ("{}"); values ("{}"); }})x", templ, reference,
                           slew, load, times, values);
    }

    const CellBuild &cell(const BuildResult &result, std::string_view name)
    {
        for (const CellBuild &c : result.libraries.at(0).cells)
            if (c.data.name == name)
                return c;
        throw std::runtime_error(std::string(name));
    }

    int pin_index(const CellBuild &c, std::string_view name)
    {
        for (std::size_t i = 0; i < c.pins.size(); ++i)
            if (c.pins[i].name == name)
                return static_cast<int>(i);
        return -1;
    }

    std::vector<double> values(const le::SharedArray<double> &array) { return {array.begin(), array.end()}; }

    // The charge of a vector: the trapezoid sum of current over time.
    double charge(const sta::liberty::CcsVector &v)
    {
        double q = 0;
        for (std::size_t k = 1; k < v.times.size(); ++k)
            q += 0.5 * (v.currents[k] + v.currents[k - 1]) * (v.times[k] - v.times[k - 1]);
        return q;
    }

    void expect_near_all(const std::vector<double> &actual, const std::vector<double> &expected, double tolerance)
    {
        ASSERT_EQ(actual.size(), expected.size());
        for (std::size_t i = 0; i < actual.size(); ++i)
            EXPECT_NEAR(actual[i], expected[i], tolerance) << i;
    }
}

// Every output current table of the synthetic library is the 3 x 3 grid,
// each vector at its own (slew, load), and its charge is C·V within 1 %.
TEST(LibertyCcs, VectorsIndexedAndChargeIsCV)
{
    BuildResult result = build_ccs();
    ASSERT_FALSE(result.libraries.empty());
    int tables = 0, vectors = 0;
    for (const CellBuild &c : result.libraries[0].cells)
        for (const auto &arc : c.arcs)
            for (const le::StaLibTableData &data : arc.tables)
            {
                if (data.kind != K::OUTPUT_CURRENT_RISE && data.kind != K::OUTPUT_CURRENT_FALL)
                    continue;
                ++tables;
                EXPECT_EQ(data.variable_1, le::StaTableVariable::INPUT_NET_TRANSITION);
                EXPECT_EQ(data.variable_2, le::StaTableVariable::TOTAL_OUTPUT_NET_CAPACITANCE);
                EXPECT_EQ(data.variable_3, le::StaTableVariable::TIME);
                expect_near_all(values(data.index_1), ccs_slews, 1e-21);
                expect_near_all(values(data.index_2), ccs_loads, 1e-24);
                ASSERT_EQ(data.vector_offsets.size(), 10u);
                const CompiledTable table(data);
                ASSERT_TRUE(table.is_ccs());
                const double sign = data.kind == K::OUTPUT_CURRENT_RISE ? 1.0 : -1.0;
                for (std::size_t i = 0; i < 3; ++i)
                    for (std::size_t j = 0; j < 3; ++j)
                    {
                        const auto v = table.vector(i, j);
                        ASSERT_EQ(v.times.size(), 8u);
                        EXPECT_NEAR(v.reference_time, 0.5 * ccs_slews[i], 1e-21);
                        const double cv = sign * ccs_loads[j] * vdd;
                        EXPECT_NEAR(charge(v), cv, 0.01 * std::abs(cv)) << c.data.name;
                        EXPECT_EQ(v.currents.front(), 0.0);
                        EXPECT_GT(sign * v.currents[3], 0.0); // the peak
                        ++vectors;
                    }
                EXPECT_TRUE(table.vector(3, 0).empty());
                EXPECT_TRUE(table.vector(0, 3).empty());
                EXPECT_EQ(table.lookup({}), 0.0);
            }
    EXPECT_GT(tables, 40);
    EXPECT_EQ(vectors, tables * 9);

    // INV_X1's first rising vector, from its cell_rise coefficients
    // (0.023, 0.21, 2.1): delay 0.0272 ns at 0.01 ns and 0.001 pF, so it
    // starts at 0.005 + 0.3 * 0.0272 ns and is 2 * 0.0272 ns wide.
    const CellBuild &inv = cell(result, "INV_X1");
    const le::StaLibTableData *rise = nullptr;
    for (const le::StaLibTableData &t : inv.arcs.at(0).tables)
        if (t.kind == K::OUTPUT_CURRENT_RISE)
            rise = &t;
    ASSERT_TRUE(rise);
    const auto v = CompiledTable(*rise).vector(0, 0);
    EXPECT_NEAR(v.times.front(), 0.01316e-9, 1e-21);
    EXPECT_NEAR(v.times.back(), 0.01316e-9 + 0.0544e-9, 1e-21);
    EXPECT_NEAR(v.currents[3], 2 * 0.001e-12 * vdd / 0.0544e-9, 1e-12); // A
}

// Receiver capacitance: four 1-D tables per input pin, from its
// receiver_capacitance group, and four 2-D tables per combinational arc.
TEST(LibertyCcs, ReceiverCapacitance)
{
    BuildResult result = build_ccs();
    ASSERT_FALSE(result.libraries.empty());
    const CellBuild &inv = cell(result, "INV_X1");
    const int a = pin_index(inv, "A");
    ASSERT_GE(a, 0);
    ASSERT_GT(inv.pin_tables.size(), static_cast<std::size_t>(a));
    const auto &tables = inv.pin_tables[a];
    ASSERT_EQ(tables.size(), 4u);
    EXPECT_EQ(tables[0].kind, K::RECEIVER_CAPACITANCE1_RISE);
    EXPECT_EQ(tables[1].kind, K::RECEIVER_CAPACITANCE1_FALL);
    EXPECT_EQ(tables[2].kind, K::RECEIVER_CAPACITANCE2_RISE);
    EXPECT_EQ(tables[3].kind, K::RECEIVER_CAPACITANCE2_FALL);
    EXPECT_EQ(tables[0].variable_1, le::StaTableVariable::INPUT_NET_TRANSITION);
    std::vector<double> expected;
    for (double s : slews)
        expected.push_back((0.95 * 0.002 + 0.001 * s * 1e9) * 1e-12);
    expect_near_all(values(tables[0].values), expected, 1e-24);
    // The output pin has none.
    const int z = pin_index(inv, "Z");
    EXPECT_TRUE(static_cast<std::size_t>(z) >= inv.pin_tables.size() || inv.pin_tables[z].empty());

    // Arc level: a * C_A + b * S + c * C_load, looked up.
    int arc_tables = 0;
    for (const le::StaLibTableData &t : inv.arcs.at(0).tables)
        if (t.kind == K::RECEIVER_CAPACITANCE2_FALL)
        {
            ++arc_tables;
            const CompiledTable table(t);
            EXPECT_EQ(table.dimensions(), 2u);
            sta::liberty::TableArgs args;
            args.input_transition = 0.1e-9;
            args.output_load = 0.01e-12;
            EXPECT_NEAR(table.lookup(args), (1.07 * 0.002 + 0.002 * 0.1 + 0.01 * 0.01) * 1e-12, 1e-24);
        }
    EXPECT_EQ(arc_tables, 1);
    // Constraint arcs have none.
    const CellBuild &dff = cell(result, "DFF_X1");
    for (const auto &arc : dff.arcs)
    {
        if (arc.data.timing_type != le::StaTimingType::SETUP_RISING)
            continue;
        for (const le::StaLibTableData &t : arc.tables)
        {
            EXPECT_NE(t.kind, K::RECEIVER_CAPACITANCE1_RISE);
        }
    }
}

TEST(LibertyCcs, DriverWaveforms)
{
    BuildResult result = build_ccs();
    ASSERT_FALSE(result.libraries.empty());
    const auto &waveforms = result.libraries[0].driver_waveforms;
    ASSERT_EQ(waveforms.size(), 2u);
    EXPECT_EQ(waveforms[0].name, "");
    EXPECT_EQ(waveforms[1].name, "ramp_sharp");
    EXPECT_EQ(waveforms[0].kind, K::NORMALIZED_DRIVER_WAVEFORM);
    EXPECT_EQ(waveforms[0].variable_2, le::StaTableVariable::NORMALIZED_VOLTAGE);
    sta::liberty::TableArgs args;
    args.input_transition = 0.1e-9;
    args.normalized_voltage = 0.5;
    // The file rounds to 1e-9 ns.
    EXPECT_NEAR(CompiledTable(waveforms[0]).lookup(args), 0.5 * 0.1e-9 / 0.6, 1e-18);
    EXPECT_NEAR(CompiledTable(waveforms[1]).lookup(args), 0.8 * 0.5 * 0.1e-9 / 0.6, 1e-18);
    const CellBuild &ckbuf = cell(result, "CKBUF_X1");
    const auto &a = ckbuf.pins[pin_index(ckbuf, "A")];
    EXPECT_EQ(a.driver_waveform_rise, "ramp_sharp");
    EXPECT_EQ(a.driver_waveform_fall, "ramp_sharp");
    EXPECT_EQ(a.driver_waveform, "");
}

// skip_ccs leaves every CCS group out, and only them.
TEST(LibertyCcs, SkipCcs)
{
    BuildResult full = build_ccs();
    BuildResult skipped = build_ccs(BuildOptions{.skip_ccs = true});
    ASSERT_FALSE(full.libraries.empty());
    ASSERT_FALSE(skipped.libraries.empty());
    const auto &lib = skipped.libraries[0];
    EXPECT_EQ(lib.data.skipped, std::vector<std::string>{"ccs"});
    EXPECT_TRUE(full.libraries[0].data.skipped.empty());
    EXPECT_TRUE(lib.driver_waveforms.empty());
    // Nothing CCS is counted as unsupported either way.
    for (const BuildResult *r : {&full, &skipped})
        for (const std::string &name : r->libraries[0].data.unsupported_attributes)
            EXPECT_EQ(name.find("current"), std::string::npos) << name;
    std::size_t full_nldm = 0, skipped_tables = 0;
    for (const CellBuild &c : full.libraries[0].cells)
        for (const auto &arc : c.arcs)
            for (const auto &t : arc.tables)
                full_nldm += t.kind <= K::RETAIN_FALL_SLEW;
    for (const CellBuild &c : lib.cells)
    {
        for (const auto &tables : c.pin_tables)
            EXPECT_TRUE(tables.empty());
        for (const auto &pin : c.pins)
            EXPECT_TRUE(pin.driver_waveform_rise.empty());
        for (const auto &arc : c.arcs)
            for (const auto &t : arc.tables)
            {
                EXPECT_LE(t.kind, K::RETAIN_FALL_SLEW);
                ++skipped_tables;
            }
    }
    EXPECT_EQ(skipped_tables, full_nldm);
}

// A grid point no vector gives is an empty vector; vectors may come in any order.
TEST(LibertyCcs, GridFromVectors)
{
    const std::string text = library(inv_with(vector(0.2, 0.02, "4, 5", "0, 2") + "\n" + vector(0.1, 0.01) + "\n" +
                                              vector(0.2, 0.01, "1, 2, 3, 4", "0, 1, 1, 0")));
    BuildResult result = sta::liberty::build_text(text, "t.lib");
    ASSERT_TRUE(result.ok()) << result.errors[0].text;
    const auto &t = result.libraries.at(0).cells.at(0).arcs.at(0).tables.at(0);
    expect_near_all(values(t.index_1), {0.1e-9, 0.2e-9}, 1e-21);
    expect_near_all(values(t.index_2), {0.01e-12, 0.02e-12}, 1e-24);
    const CompiledTable table(t);
    EXPECT_EQ(table.vector(0, 0).times.size(), 3u);
    EXPECT_TRUE(table.vector(0, 1).empty());
    EXPECT_EQ(table.vector(1, 0).times.size(), 4u);
    const auto last = table.vector(1, 1);
    ASSERT_EQ(last.times.size(), 2u);
    EXPECT_NEAR(last.times[1], 5e-9, 1e-20);
    EXPECT_NEAR(last.currents[1], 2e-3, 1e-15);
    EXPECT_NEAR(last.reference_time, 0.5e-9, 1e-20);
}

TEST(LibertyCcs, Errors)
{
    struct Case
    {
        std::string body;
        std::string id;
        std::string text;
    };
    const std::vector<Case> cases{
        {inv_with(vector(0.1, 0.01, "1, 2, 3", "0, 1, 0", "")), "STA-LIB-008", "no reference_time"},
        {inv_with(vector(0.1, 0.01, "1, 2, 3", "0, 1")), "STA-LIB-008", "has 2 values; its times need 3"},
        {inv_with(vector(0.1, 0.01, "1, 3, 2")), "STA-LIB-008", "isn't strictly increasing"},
        {inv_with(vector(0.1, 0.01) + "\n" + vector(0.1, 0.01)), "STA-LIB-008", "two vectors at the same grid point"},
        {inv_with(R"x(          vector (ccs) { reference_time : 0.5; index_1 ("0.1, 0.2"); index_2 ("0.01"); index_3 ("1, 2"); values ("0, 1"); })x"),
         "STA-LIB-008", "must hold one value, not 2"},
        {inv_with(vector(0.1, 0.01, "1, 2, 3", "0, 1, 0", "reference_time : 0.5;", "nope")), "STA-LIB-007", "nope isn't defined"},
        {inv_with(vector(0.1, 0.01, "1, 2, 3", "0, 1, 0", "reference_time : 0.5;", "no_time")), "STA-LIB-007", "needs a time variable"},
        {inv_with(""), "STA-LIB-008", "output_current_rise has no vectors"},
        {inv_with(vector(0.1, 0.01), "driver_waveform_rise : missing;"), "STA-LIB-015", "names driver waveform missing"},
        {R"x(normalized_driver_waveform (nlv) { values ("0, 1", "0, 2"); }
  normalized_driver_waveform (nlv) { values ("0, 1", "0, 2"); })x",
         "STA-LIB-008", "two default normalized_driver_waveforms"},
        {R"x(normalized_driver_waveform (nlv) { driver_waveform_name : r; values ("0, 1", "0, 2"); }
  normalized_driver_waveform (nlv) { driver_waveform_name : r; values ("0, 1", "0, 2"); })x",
         "STA-LIB-008", "two normalized_driver_waveforms named r"},
        {R"x(cell (X) {
    pin (A) {
      direction : input;
      receiver_capacitance () {
        when : "B";
        receiver_capacitance1_rise (scalar) { values ("0.001"); }
      }
    }
  })x",
         "STA-LIB-015", "B"},
    };
    for (const Case &c : cases)
    {
        BuildResult result = sta::liberty::build_text(library(c.body), "t.lib");
        ASSERT_FALSE(result.ok()) << c.text;
        EXPECT_EQ(result.errors[0].id, c.id) << c.text << ": " << result.errors[0].text;
        EXPECT_NE(result.errors[0].text.find(c.text), std::string::npos) << result.errors[0].text;
        EXPECT_TRUE(result.errors[0].text.starts_with("t.lib:")) << result.errors[0].text;
    }
}

// A pin's receiver_capacitance groups keep their when.
TEST(LibertyCcs, ReceiverCapacitanceWhen)
{
    BuildResult result = sta::liberty::build_text(library(R"x(cell (X) {
    pin (A) {
      direction : input;
      receiver_capacitance () {
        when : "B";
        receiver_capacitance1_rise (scalar) { values ("0.001"); }
      }
      receiver_capacitance () {
        when : "!B";
        receiver_capacitance1_rise (scalar) { values ("0.002"); }
      }
    }
    pin (B) { direction : input; }
  })x"),
                                                  "t.lib");
    ASSERT_TRUE(result.ok()) << result.errors[0].text;
    const auto &tables = result.libraries.at(0).cells.at(0).pin_tables.at(0);
    ASSERT_EQ(tables.size(), 2u);
    EXPECT_EQ(tables[0].when, "B");
    EXPECT_EQ(tables[1].when, "!B");
    EXPECT_NEAR(values(tables[1].values).at(0), 0.002e-12, 1e-24);
}

// Created in a session: pin and library tables have their parents, the
// compiled library reads them, and deleting the library deletes them.
TEST(LibertyCcs, CreatedAndCompiled)
{
    le::ext::register_all();
    le::Session session;
    le::ext::ExtensionContext ctx(session.handle(), "sta");
    auto engine = sta::engine(ctx);
    BuildResult result = build_ccs();
    ASSERT_FALSE(result.libraries.empty());
    le::StaLibraryId id;
    {
        le::ext::WriteView view = session.write("read");
        auto created = sta::liberty::create_library(view, std::move(result.libraries[0]));
        ASSERT_TRUE(created) << created.error().text;
        id = *created;
    }
    {
        le::ext::ReadView view = session.read();
        const le::Root &root = view.root();
        EXPECT_EQ(root.get_sta_library_driver_waveforms(id).size(), 2u);
        auto libraries = engine->libraries(root);
        const auto *lib = libraries->library("sta_tt_0p9v_ccs");
        ASSERT_TRUE(lib);
        ASSERT_EQ(lib->driver_waveforms().size(), 2u);
        ASSERT_TRUE(lib->driver_waveform(-1));
        EXPECT_EQ(lib->driver_waveform(-1)->name(), "");
        const auto *ckbuf = lib->cell("CKBUF_X1");
        ASSERT_TRUE(ckbuf);
        const auto &a = ckbuf->pins[ckbuf->pin("A")];
        ASSERT_TRUE(lib->driver_waveform(a.driver_waveform_rise));
        EXPECT_EQ(lib->driver_waveform(a.driver_waveform_rise)->name(), "ramp_sharp");
        EXPECT_EQ(a.receiver_tables.size(), 4u);
        const auto *inv = lib->cell("INV_X1");
        EXPECT_EQ(inv->pins[inv->pin("A")].driver_waveform_rise, -1);
        const auto *rise = inv->arcs.at(0).table(K::OUTPUT_CURRENT_RISE);
        ASSERT_TRUE(rise);
        EXPECT_NEAR(charge(rise->vector(2, 2)), 0.1e-12 * vdd, 0.001e-12);
        // Each pin table's parent is its pin.
        const auto &pin_tables = root.get_sta_lib_pin_tables(a.id);
        ASSERT_EQ(pin_tables.size(), 4u);
        EXPECT_EQ(root.get_sta_lib_table(pin_tables[0])->pin, a.id);
    }
    {
        le::ext::WriteView view = session.write("delete");
        ASSERT_TRUE(view.delete_sta_library(id));
    }
    le::ext::ReadView view = session.read();
    EXPECT_TRUE(view.root().get_sta_lib_table_ids().empty());
}

// Nangate45's CCS library: every output current table builds on its grid,
// and skip_ccs's saving is measured (STA_BENCH_DATA, not in CI).
TEST(LibertyCcs, BenchNangate45Ccs)
{
    const char *data = std::getenv("STA_BENCH_DATA");
    if (!data)
        GTEST_SKIP() << "STA_BENCH_DATA not set";
    const std::string path = std::string(data) + "/__Nangate/NangateOpenCellLibrary_typical_ccs.lib";
    if (!std::filesystem::exists(path))
        GTEST_SKIP() << path << " not found";
    struct Measured
    {
        double seconds = 0;
        std::size_t bytes = 0, vectors = 0, empty = 0, receiver = 0;
    };
    auto measure = [&](bool skip)
    {
        Measured m;
        const auto start = std::chrono::steady_clock::now();
        auto result = sta::liberty::build_file(path, BuildOptions{.skip_ccs = skip});
        m.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        EXPECT_TRUE(result && result->ok());
        if (!result || !result->ok())
            return m;
        // Distinct arrays only: equal ones are shared.
        std::set<const void *> seen;
        auto add = [&](const auto &array)
        {
            if (!array.empty() && seen.insert(&*array.begin()).second)
                m.bytes += array.size() * sizeof(*array.begin());
        };
        auto add_table = [&](const le::StaLibTableData &t)
        {
            add(t.index_1), add(t.index_2), add(t.index_3), add(t.values);
            add(t.reference_times), add(t.vector_offsets), add(t.times), add(t.currents);
            if (t.kind == K::OUTPUT_CURRENT_RISE || t.kind == K::OUTPUT_CURRENT_FALL)
            {
                const CompiledTable table(t);
                for (std::size_t i = 0; i < t.index_1.size(); ++i)
                    for (std::size_t j = 0; j < std::max<std::size_t>(t.index_2.size(), 1); ++j)
                        ++(table.vector(i, j).empty() ? m.empty : m.vectors);
            }
            m.receiver += t.kind >= K::RECEIVER_CAPACITANCE1_RISE && t.kind <= K::RECEIVER_CAPACITANCE2_FALL;
        };
        for (const CellBuild &c : result->libraries.at(0).cells)
        {
            for (const auto &arc : c.arcs)
                for (const auto &t : arc.tables)
                    add_table(t);
            for (const auto &tables : c.pin_tables)
                for (const auto &t : tables)
                    add_table(t);
        }
        return m;
    };
    const Measured full = measure(false), skipped = measure(true);
    EXPECT_GT(full.vectors, 100000u);
    EXPECT_GT(full.receiver, 3000u);
    EXPECT_EQ(skipped.vectors, 0u);
    EXPECT_EQ(skipped.receiver, 0u);
    EXPECT_LT(skipped.bytes * 10, full.bytes);
    std::printf("[bench] Nangate45 CCS: %zu vectors (%zu grid points empty), %zu receiver tables; tables %.1f MB, built in %.3f s; "
                "skip_ccs: %.2f MB, %.3f s\n",
                full.vectors, full.empty, full.receiver, full.bytes / 1e6, full.seconds, skipped.bytes / 1e6, skipped.seconds);
}
