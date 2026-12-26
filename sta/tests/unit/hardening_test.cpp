// Input files with mistakes in them (STA-141): Liberty, SDC and SPEF with parts
// changed at random never crash or hang, whatever is refused says why, and
// what is still read can be timed and reported. And every report is the same for any
// number of threads. STA_SEEDS=n makes n times as many files.

#include "current_library.hpp"
#include "report_fixture.hpp"

#include "liberty/builder.hpp"
#include "liberty/store.hpp"
#include "report/audit.hpp"
#include "report/clocks.hpp"
#include "report/constraints.hpp"
#include "report/crosstalk.hpp"
#include "report/failures.hpp"
#include "report/glitches.hpp"
#include "report/limits.hpp"
#include "report/net.hpp"
#include "report/paths.hpp"
#include "report/pulses.hpp"
#include "report/summary.hpp"
#include "sdc/writer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>

namespace
{
    using namespace sta::test;

    std::string text_of(const std::filesystem::path &path)
    {
        std::ifstream in(path);
        EXPECT_TRUE(in) << path;
        return {std::istreambuf_iterator<char>(in), {}};
    }

    unsigned times(unsigned n)
    {
        const char *more = std::getenv("STA_SEEDS");
        return n * (more ? static_cast<unsigned>(std::max(1, std::atoi(more))) : 1u);
    }

    // Changes texts at random, the same way for the same seed.
    class Mistakes
    {
    public:
        explicit Mistakes(unsigned seed) : random_(seed) {}

        std::size_t below(std::size_t n) { return n == 0 ? 0 : random_() % n; }
        bool one_in(std::size_t n) { return below(n) == 0; }

        // What no sound file has where it ends up.
        std::string odd()
        {
            static const std::vector<std::string> fixed{"", "0", "-1", "-0.0", "1e308", "-1e308", "1e-308", "1e999", "nan", "inf", "-inf", "0x10", "1.2.3", "1,2", "2147483648", "-9223372036854775809",
                                                        "99999999999999999999999", "{", "}", "(", ")", "[", "]", "\"", ";", ":", ",", "*", "/", "\\", "\\\n", "\n", "/*", "*/", "//", "#", "$", "!", "&", "|", "^", "'",
                                                        "é", "*1", "*999999", "::", "..", "true", "scalar", "a b", "{a b} c", "{", "clk", "u1/A"};
            const std::size_t i = below(fixed.size() + 4);
            switch (i < fixed.size() ? 0 : i - fixed.size() + 1)
            {
            case 1:
                return std::string(1, '\0');
            case 2:
                return std::string(5000, 'a');
            case 3: // as deep as nothing should go down by calling itself
                return std::string(200000, one_in(2) ? '(' : one_in(2) ? '{' : '!');
            case 4:
                return std::string(1, static_cast<char>(below(256)));
            default:
                return fixed[i];
            }
        }

        std::string change(const std::string &text)
        {
            std::vector<std::string> words = split(text);
            for (std::size_t n = 1 + below(4); n > 0 && !words.empty(); --n)
            {
                const std::size_t at = below(words.size()), from = below(words.size());
                const auto some = [&](std::size_t begin) { return static_cast<std::ptrdiff_t>(std::min(words.size(), begin + 1 + below(one_in(4) ? 200 : 8))); };
                switch (below(9))
                {
                case 0:
                    words.erase(words.begin() + static_cast<std::ptrdiff_t>(at));
                    break;
                case 1:
                    words.erase(words.begin() + static_cast<std::ptrdiff_t>(at), words.begin() + some(at));
                    break;
                case 2:
                    words[at] = words[from];
                    break;
                case 3:
                {
                    const std::vector<std::string> again(words.begin() + static_cast<std::ptrdiff_t>(from), words.begin() + some(from));
                    words.insert(words.begin() + static_cast<std::ptrdiff_t>(at), again.begin(), again.end());
                    break;
                }
                case 4:
                    std::swap(words[at], words[from]);
                    break;
                case 5:
                    words.insert(words.begin() + static_cast<std::ptrdiff_t>(at), odd());
                    break;
                case 6:
                    if (one_in(4))
                        words.resize(at);
                    break;
                default: // a number, or another word
                    for (std::size_t i = at; i < words.size(); ++i)
                        if (!words[i].empty() && (std::isdigit(static_cast<unsigned char>(words[i][0])) || one_in(20)))
                        {
                            words[i] = odd();
                            break;
                        }
                }
            }
            std::string out;
            for (const std::string &word : words)
                out += word;
            return out;
        }

    private:
        std::mt19937 random_;

        // Words, and what is between them one by one.
        static std::vector<std::string> split(std::string_view text)
        {
            std::vector<std::string> out;
            bool in_word = false;
            for (const char c : text)
            {
                const bool word = std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == '-' || c == '+';
                if (word && in_word)
                    out.back() += c;
                else
                    out.emplace_back(1, c);
                in_word = word;
            }
            return out;
        }
    };

    using Report = sta::Result<std::string> (*)(sta::Engine &, const le::ext::ReadView &, std::span<const std::string>, const std::string &);
    struct Named
    {
        const char *name;
        Report report;
        std::vector<std::string> args;
    };
    const std::vector<Named> &reports()
    {
        using namespace sta::report;
        static const std::vector<Named> all{{"paths", report_paths, {"-count", "50", "-per_endpoint", "3", "-with_clocks", "-columns", "slew load derate crosstalk sigma"}},
                                            {"path list", report_paths, {"-list", "-count", "500"}},
                                            {"summary", summary, {}},
                                            {"failures", failures, {}},
                                            {"limits", limits, {}},
                                            {"pulses", pulses, {}},
                                            {"clocks", clocks, {}},
                                            {"clock skew", clock_skew, {}},
                                            {"exceptions", exceptions, {}},
                                            {"constants", constants, {}},
                                            {"cut arcs", cut_arcs, {}},
                                            {"units", units, {}},
                                            {"crosstalk nets", crosstalk_nets, {}},
                                            {"glitches", glitches, {}},
                                            {"audit", audit, {}},
                                            {"net", net, {"b5"}},
                                            {"shared clock", shared_clock, {"-from", "s0", "-to", "e8"}}};
        return all;
    }

    struct Hardened : TextReports
    {
        using TextReports::TextReports;

        // Every report, or why there is none where one is refused.
        std::vector<std::string> all()
        {
            std::vector<std::string> out;
            for (const Named &r : reports())
            {
                const le::ext::ReadView view = session.read();
                const auto made = r.report(*engine, view, r.args, date);
                if (!made)
                {
                    EXPECT_FALSE(made.error().id.empty() || made.error().text.empty()) << r.name;
                }
                out.push_back(made ? *made : made.error().id + " " + made.error().text);
            }
            return out;
        }
    };

    std::string start_of(const std::string &text) { return text.substr(0, 300); }
}

class LibraryMistakes : public testing::TestWithParam<const char *>
{
};

TEST_P(LibraryMistakes, AreRefusedOrTimed)
{
    const std::string sound = text_of(liberty_data_dir / GetParam());
    Hardened f("reg2reg");
    f.sdc({"create_clock -name clk -period 1 [get_ports clk]", "set_propagated_clock clk", "set_input_transition 0.05 [all_inputs]"});
    unsigned loaded = 0;
    for (unsigned seed = 1; seed <= times(60); ++seed)
    {
        SCOPED_TRACE(std::format("{} seed {}", GetParam(), seed));
        Mistakes mistakes(seed);
        const std::string text = mistakes.change(sound);
        liberty::BuildResult built = liberty::build_text(text, "mistakes.lib");
        EXPECT_LE(built.errors.size(), 1000u);
        for (const auto &error : built.errors)
            EXPECT_TRUE(error.id.starts_with("LIB-") && error.text.starts_with("mistakes.lib:")) << error.id << " " << start_of(error.text);
        if (!built.ok())
            continue;
        {
            le::ext::WriteView view = f.session.write("load");
            const auto there = view.root().get_liberty_library_ids();
            for (const auto id : std::vector(there.begin(), there.end()))
                ASSERT_TRUE(view.delete_liberty_library(id));
            std::vector<liberty::Result<liberty::BuildResult>> builds;
            builds.push_back(std::move(built));
            const auto made = liberty::load_libraries(view, std::move(builds), {"mistakes.lib"});
            if (!made)
            {
                EXPECT_FALSE(made.error().empty());
                view.fail();
                continue;
            }
        }
        ++loaded;
        f.all();
    }
    EXPECT_GT(loaded, 0u);
}

INSTANTIATE_TEST_SUITE_P(Hardening, LibraryMistakes,
                         testing::Values("sta_tt_0p9v_nldm.lib", "sta_tt_0p9v_ccs.lib", "sta_tt_0p9v_noise.lib", "sta_tt_0p9v_ocv.lib", "sta_tt_0p9v_mv.lib"),
                         [](const auto &info)
                         {
                             const std::string name = info.param;
                             return name.substr(12, name.size() - 16);
                         });

// Commands with random options and values, some of them odd.
TEST(Hardening, ConstraintMistakesAreRefusedOrTimed)
{
    using sta::sdc::ArgType;
    const auto &table = sta::sdc::sdc_commands();
    const std::vector<std::string> names = table.names();
    unsigned done = 0, refused = 0;
    for (unsigned seed = 1; seed <= times(60); ++seed)
    {
        SCOPED_TRACE(std::format("seed {}", seed));
        Mistakes mistakes(seed);
        Hardened f(seed % 3 == 0 ? "latchy" : seed % 3 == 1 ? "multiclock" : "reg2reg");
        std::vector<std::string> objects;
        const auto find = [&](const char *query)
        {
            if (const auto found = f.run(query); found && !found->empty())
            {
                objects.push_back(*found);
                const auto words = sta::util::split_tcl_list(*found);
                ASSERT_TRUE(words);
                for (std::size_t i = 0; i < std::min<std::size_t>(words->size(), 6); ++i)
                    objects.push_back((*words)[mistakes.below(words->size())]);
            }
        };
        for (const char *query : {"get_ports *", "get_pins *", "get_cells *", "get_nets *", "get_lib_cells *", "get_lib_pins *", "all_registers"})
            find(query);
        const auto clocks = [&]
        {
            if (mistakes.one_in(4))
                find("get_clocks *");
        };
        const auto value = [&](ArgType type) -> std::string
        {
            if (mistakes.one_in(12))
                return mistakes.odd();
            static const std::vector<std::string> numbers{"0", "0.1", "0.5", "1", "2", "3.5", "10", "-0.2", "1000"}, integers{"0", "1", "2", "3", "4", "10", "-1"},
                strings{"clk", "clk_a", "INV_X1", "sta_tt_0p9v", "ns", "*", "r*", "Z", "A", "a_name", "2.2", "name", "balanced_tree", "top"},
                lists{"0 0.5", "0.2 0.8", "1 2 3", "1 3 5", "0 0.5 1 1.5", "0", "", "a b c"};
            switch (type)
            {
            case ArgType::real:
                return numbers[mistakes.below(numbers.size())];
            case ArgType::integer:
                return integers[mistakes.below(integers.size())];
            case ArgType::list:
                return lists[mistakes.below(lists.size())];
            case ArgType::objects:
                return objects.empty() ? "" : objects[mistakes.below(objects.size())];
            default:
                return mistakes.one_in(2) && !objects.empty() ? objects[mistakes.below(objects.size())] : strings[mistakes.below(strings.size())];
            }
        };
        const auto run = [&](const std::vector<std::string> &words)
        {
            le::ext::WriteView view = f.session.write("random");
            sta::sdc::SdcContext context(view, f.mode, f.netlist, &f.log, "random.sdc:1");
            context.set_libraries(f.libraries);
            const auto result = sta::sdc::exec(table, context, words);
            ++(result ? done : refused);
            if (!result)
            {
                EXPECT_TRUE(result.error().id.starts_with("STA-") && !result.error().text.empty()) << words.front();
                view.fail();
            }
        };
        run({"create_clock", "-name", "clk", "-period", "1", objects[1]});
        for (int step = 0; step < 60; ++step)
        {
            clocks();
            const auto *command = table.find(names[mistakes.below(names.size())]);
            ASSERT_TRUE(command);
            std::vector<std::string> words{command->name};
            // (Mostly few options: with many some exclude others.)
            const std::size_t rare = 2 + mistakes.below(8);
            for (const auto &flag : command->spec.flags)
                if (flag.required ? !mistakes.one_in(20) : mistakes.one_in(rare))
                {
                    words.push_back(flag.name);
                    if (flag.type != ArgType::flag)
                        words.push_back(value(flag.type));
                }
            for (const auto &positional : command->spec.positionals)
                if (!mistakes.one_in(positional.required ? 20 : 3))
                    words.push_back(value(positional.type));
            if (mistakes.one_in(30))
                words.push_back(mistakes.odd());
            run(words);
            if (step % 10 == 9)
                f.all();
        }
        // Written and read back.
        std::string text;
        {
            const le::ext::ReadView view = f.session.read();
            text = sta::sdc::write_sdc(view.root(), f.mode, sta::sdc::tokens_of(view));
        }
        EXPECT_FALSE(text.empty());
        // The text of a command itself: quotes and braces.
        for (int i = 0; i < 20; ++i)
        {
            const std::string line = mistakes.change("set_multicycle_path 2 -setup -from {" + objects[mistakes.below(objects.size())] + "} -to \"" + objects[mistakes.below(objects.size())] + "\"");
            le::ext::WriteView view = f.session.write("line");
            sta::sdc::SdcContext context(view, f.mode, f.netlist, &f.log, "random.sdc:2");
            context.set_libraries(f.libraries);
            if (!sta::sdc::exec(table, context, std::string_view(line)))
                view.fail();
        }
        f.all();
    }
    EXPECT_GT(done, times(60) * 10);
    EXPECT_GT(refused, 0u);
}

TEST(Hardening, SpefMistakesAreRefusedOrTimed)
{
    const std::string sound = text_of(data_dir / "spef" / "chain.spef");
    const auto path = std::filesystem::temp_directory_path() / std::format("sta_spef_mistakes_{}.spef", getpid());
    Hardened f("chain");
    f.sdc({"create_clock -name clk -period 1", "set_input_delay 0 -clock clk [get_ports in]", "set_output_delay 0.1 -clock clk [get_ports out]"});
    unsigned read = 0;
    for (unsigned seed = 1; seed <= times(300); ++seed)
    {
        SCOPED_TRACE(std::format("seed {}", seed));
        Mistakes mistakes(seed);
        std::ofstream(path) << mistakes.change(sound);
        {
            le::ext::WriteView view = f.session.write("read");
            const auto report = view.read_spef(path.string(), {.corner = "typ"});
            if (!report)
            {
                EXPECT_FALSE(report.error().empty());
                view.fail();
                continue;
            }
        }
        ++read;
        f.all();
        if (seed % 10 == 0)
            f.option("crosstalk", seed % 20 == 0 ? "false" : "true");
    }
    std::filesystem::remove(path);
    EXPECT_GT(read, 0u);
}

// Rows of registers with logic between, wide enough that every step runs on
// several threads, and each row's wires coupled to the next one's.
class ThreadCounts : public testing::TestWithParam<const char *>
{
};

TEST_P(ThreadCounts, GiveTheSameReports)
{
    const std::string_view kind = GetParam();
    constexpr int rows = 200;
    std::string body, spef = "*SPEF \"IEEE 1481-1998\"\n*DESIGN \"wide\"\n*DIVIDER /\n*DELIMITER :\n*BUS_DELIMITER [ ]\n*T_UNIT 1 NS\n*C_UNIT 1 FF\n*R_UNIT 1 OHM\n*L_UNIT 1 HENRY\n";
    for (int i = 0; i < rows; ++i)
    {
        body += std::format("  wire a{0}, b{0}, c{0};\n  DFF_X1 s{0} (.D(d), .CK(k{1}), .Q(a{0}));\n  INV_X{2} u{0} (.A(a{0}), .Z(b{0}));\n"
                            "  NAND2_X1 x{0} (.A(b{0}), .B(a{3}), .Z(c{0}));\n  DFF_X1 e{0} (.D(c{0}), .CK(k{1}), .Q(q[{0}]));\n",
                            i, i % 8, i % 3 ? 1 : 2, (i + 7) % rows);
        spef += std::format("*D_NET b{0} 9\n*CONN\n*I u{0}:Z O\n*I x{0}:A I\n*CAP\n1 b{0}:1 {2}\n2 x{0}:A 2\n3 b{0}:1 b{1}:1 {3}\n*RES\n1 u{0}:Z b{0}:1 120\n2 b{0}:1 x{0}:A 90\n*END\n",
                            i, (i + 1) % rows, 3 + i % 5, 2 + i % 7);
    }
    std::string tree;
    for (int i = 0; i < 8; ++i)
        tree += std::format("  wire k{0};\n  CKBUF_X1 t{0} (.A(clk), .Z(k{0}));\n", i);
    const std::string text = std::format("module wide (clk, d, q);\n  input clk, d;\n  output [{}:0] q;\n{}{}endmodule\n", rows - 1, tree, body);
    std::vector<std::vector<std::string>> first;
    for (const int threads : {1, 2, 8})
    {
        SCOPED_TRACE(std::format("{} threads", threads));
        Hardened f("wide", text, kind == "Currents" ? std::vector{with_currents(standard_library(), {.curved = true, .receivers = true})} : std::vector<std::string>{});
        f.sdc({"create_clock -name clk -period 0.5 [get_ports clk]", "set_propagated_clock clk", "set_input_delay 0.1 -clock clk [get_ports d]", "set_output_delay 0.1 -clock clk [get_ports q*]",
               "set_max_transition 0.05 [current_design]", "set_min_pulse_width 0.24", "set_multicycle_path 2 -from [get_cells s1*]"});
        {
            const auto path = std::filesystem::temp_directory_path() / std::format("sta_threads_{}_{}.spef", getpid(), kind);
            std::ofstream(path) << spef;
            const auto read = f.session.write("read").read_spef(path.string(), {.corner = "typ"});
            ASSERT_TRUE(read) << read.error();
            std::filesystem::remove(path);
        }
        f.session.write().set_max_concurrency(threads);
        f.option("crosstalk", "true");
        if (kind == "Statistical")
            f.vary_all();
        const auto seen = [&]
        {
            std::vector<std::string> out = f.all();
            for (const auto &e : f.slacks().endpoints())
                out.push_back(std::format("{} {:a}", e.endpoint, e.slack));
            return out;
        };
        std::vector<std::vector<std::string>> now{seen()};
        // And what is worked out in place after an edit.
        f.swap("u5", "INV_X2");
        now.push_back(seen());
        f.sdc({"set_load 0.02 [get_ports q*]"});
        now.push_back(seen());
        f.undo(2);
        now.push_back(seen());
        EXPECT_EQ(now.front(), now.back());
        EXPECT_NE(now[0], now[1]);
        if (first.empty())
            first = now;
        for (std::size_t step = 0; step < now.size(); ++step)
        {
            ASSERT_EQ(now[step].size(), first[step].size());
            for (std::size_t i = 0; i < now[step].size(); ++i)
                EXPECT_EQ(now[step][i], first[step][i]) << "step " << step << ", " << (i < reports().size() ? reports()[i].name : "slack");
        }
    }
    for (std::size_t i = 0; i < reports().size(); ++i)
        EXPECT_FALSE(first.front()[i].starts_with("STA-")) << reports()[i].name << ": " << first.front()[i];
}

INSTANTIATE_TEST_SUITE_P(Hardening, ThreadCounts, testing::Values("Tables", "Currents", "Statistical"), [](const auto &info) { return std::string(info.param); });
