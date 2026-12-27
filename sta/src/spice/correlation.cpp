#include "spice/correlation.hpp"

#include "spice/circuit.hpp"
#include "spice/results.hpp"
#include "spice/runner.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <system_error>
#include <utility>

namespace sta::spice
{
    namespace
    {
        const char *edge(bool rise) { return rise ? "rise" : "fall"; }

        std::optional<double> number_of(std::string_view word)
        {
            double value = 0;
            const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
            if (error != std::errc() || end != word.data() + word.size() || !std::isfinite(value))
                return std::nullopt;
            return value;
        }

        // The options of each `command` in a file that has no other command. A command goes
        // on over lines until its braces are closed.
        using Options = std::map<std::string, std::string>;
        Result<std::vector<Options>> commands(std::string_view text, std::string_view command)
        {
            std::vector<Options> out;
            std::string pending;
            std::size_t line = 0, from = 0;
            const auto bad = [&](const std::string &why) { return fail("STA-SPC-017", std::format("line {}: {}", from, why)); };
            for (std::size_t at = 0; at < text.size();)
            {
                const std::size_t end = std::min(text.find('\n', at), text.size());
                const std::string_view own = text.substr(at, end - at);
                at = end + 1;
                ++line;
                if (pending.empty())
                {
                    if (own.empty() || own.front() == '#')
                        continue;
                    from = line;
                }
                pending += (pending.empty() ? "" : "\n") + std::string(own);
                const auto words = util::split_tcl_list(pending);
                if (!words)
                    continue;
                pending.clear();
                if (words->empty())
                    continue;
                if (words->front() != command)
                    return bad(std::format("expected {}, not {}", command, words->front()));
                if (words->size() % 2 != 1)
                    return bad("an option has no value");
                Options &options = out.emplace_back();
                for (std::size_t i = 1; i < words->size(); i += 2)
                    if (!options.emplace((*words)[i], (*words)[i + 1]).second)
                        return bad(std::format("{} twice", (*words)[i]));
            }
            if (!pending.empty())
                return bad("the command doesn't end");
            return out;
        }

        // Takes values out of a command's options, and keeps the first thing wrong.
        class Taker
        {
        public:
            Taker(Options options, std::string where) : options_(std::move(options)), where_(std::move(where)) {}

            std::optional<std::string> maybe(const char *name)
            {
                auto found = options_.extract(name);
                return found ? std::optional(std::move(found.mapped())) : std::nullopt;
            }
            std::string text(const char *name)
            {
                auto out = maybe(name);
                if (!out)
                    wrong(std::format("no {}", name));
                return out.value_or("");
            }
            double number(const char *name, const std::string &word)
            {
                const auto out = number_of(word);
                if (!out)
                    wrong(std::format("{}: {} isn't a number", name, word));
                return out.value_or(0);
            }
            double number(const char *name) { return number(name, text(name)); }
            bool one_of(const char *name, const std::string &word, std::string_view yes, std::string_view no)
            {
                if (word != yes && word != no)
                    wrong(std::format("{}: {} is neither {} nor {}", name, word, yes, no));
                return word == yes;
            }
            bool one_of(const char *name, std::string_view yes, std::string_view no) { return one_of(name, text(name), yes, no); }
            Quantity::Kind kind(const char *name, const std::string &word)
            {
                for (const auto k : quantity_kinds)
                    if (word == to_string(k))
                        return k;
                wrong(std::format("{}: no kind of value is {}", name, word));
                return Quantity::Kind::delay;
            }
            std::vector<std::string> list(const char *name, const std::string &text, std::size_t size = 0)
            {
                auto out = util::split_tcl_list(text);
                if (!out || (size && out->size() != size))
                {
                    wrong(std::format("{}: {} isn't a list{}", name, text, size ? std::format(" of {}", size) : ""));
                    return std::vector<std::string>(size);
                }
                return std::move(*out);
            }
            void wrong(std::string why)
            {
                if (why_.empty())
                    why_ = std::move(why);
            }
            // When everything was taken: what is wrong, if anything is.
            std::optional<Error> done()
            {
                if (!options_.empty())
                    wrong(std::format("unknown option {}", options_.begin()->first));
                if (why_.empty())
                    return std::nullopt;
                return Error{"STA-SPC-017", std::format("{}: {}", where_, why_)};
            }

        private:
            Options options_;
            std::string where_, why_;
        };

        ConstraintDeck search_of(Taker &take, const std::string &text)
        {
            const std::vector<std::string> words = take.list("-search", text);
            Options options;
            for (std::size_t i = 0; i + 1 < words.size(); i += 2)
                options.emplace(words[i], words[i + 1]);
            Taker own(std::move(options), "-search");
            ConstraintDeck out;
            for (const auto &[name, into] : {std::pair("ample", &out.ample), {"none", &out.none}, {"value", &out.value}, {"resolution", &out.resolution}, {"pushout", &out.pushout},
                                             {"glitch_threshold", &out.glitch_threshold}, {"low", &out.low}, {"high", &out.high}})
                *into = own.number(name);
            // (A library cell's has none.)
            if (const auto none = own.maybe("slack_at_none"))
                out.slack_at_none = own.number("slack_at_none", *none);
            if (const auto most = own.maybe("most_slack"))
                out.most_slack = own.number("most_slack", *most);
            out.switches = own.one_of("switches", "1", "0");
            out.ends_high = own.one_of("ends_high", "1", "0");
            if (const auto wrong = own.done())
                take.wrong(wrong->text);
            return out;
        }

        Result<std::string> file_text(const std::filesystem::path &file, const char *made_by)
        {
            std::ifstream in(file, std::ios::binary);
            if (!in)
                return fail("STA-SPC-017", std::format("can't read {}: {} makes it", file.string(), made_by));
            return std::string(std::istreambuf_iterator<char>(in), {});
        }
        template <typename T>
        Result<T> in_file(const std::filesystem::path &file, Result<T> parsed)
        {
            return parsed ? std::move(parsed) : fail(parsed.error().id, std::format("{}: {}", file.string(), parsed.error().text));
        }
    }

    Result<std::vector<ListedDeck>> parse_manifest(std::string_view text)
    {
        auto all = commands(text, "sta_spice_deck");
        if (!all)
            return std::unexpected(all.error());
        std::vector<ListedDeck> out;
        std::set<std::string> files;
        for (Options &options : *all)
        {
            const auto name = options.find("-deck");
            Taker take(std::move(options), std::format("deck {}", name == options.end() ? std::to_string(out.size() + 1) : name->second));
            ListedDeck &d = out.emplace_back();
            d.file = take.text("-deck");
            // It names files to read and write: only ones beside it.
            if (std::filesystem::path(d.file).filename() != d.file || d.file.empty() || d.file == "." || d.file == "..")
                take.wrong("-deck isn't the name of a file in the directory");
            if (!files.insert(d.file).second)
                take.wrong("there twice");
            d.setup = take.text("-setup");
            d.simulator = take.text("-simulator");
            if (auto library = take.maybe("-library"))
            {
                LibraryPoint &p = d.point.emplace();
                p.library = std::move(*library);
                p.cell = take.text("-cell");
                p.when = take.text("-when");
                p.slew = take.number("-slew");
                if (const auto related = take.maybe("-related_slew"))
                    p.related_slew = take.number("-related_slew", *related);
                p.load = take.number("-load");
                if (auto above = take.maybe("-library_above"))
                {
                    p.library_above = std::move(*above);
                    p.volts = take.number("-voltage");
                }
            }
            else if (auto receiver = take.maybe("-receiver"))
            {
                d.scenario = take.text("-scenario");
                const std::string type = take.text("-glitch");
                const auto known = le::sta_glitch_type_from_string(type);
                if (!known)
                    take.wrong(std::format("-glitch: no type of glitch is {}", type));
                d.glitch = GlitchPoint{take.text("-net"), std::move(*receiver), known.value_or(le::StaGlitchType{})};
            }
            else
            {
                d.scenario = take.text("-scenario");
                d.late = take.one_of("-check", "setup", "hold");
                d.startpoint = take.text("-startpoint");
                d.start_rise = take.one_of("-start_edge", "rise", "fall");
                d.endpoint = take.text("-endpoint");
                d.end_rise = take.one_of("-end_edge", "rise", "fall");
                d.slack = take.number("-slack");
            }
            if (auto error = take.maybe("-error"))
                d.error = std::move(*error);
            else
            {
                d.type = take.text("-type");
                for (const std::string &measure : take.list("-measures", take.text("-measures")))
                {
                    const auto w = take.list("-measures", measure, 7);
                    d.quantities.push_back({.kind = take.kind("-measures", w[1]),
                                            .name = w[0],
                                            .from = w[2],
                                            .to = w[4],
                                            .from_rise = take.one_of("-measures", w[3], "rise", "fall"),
                                            .to_rise = take.one_of("-measures", w[5], "rise", "fall"),
                                            .value = take.number("-measures", w[6])});
                }
                if (const auto search = take.maybe("-search"))
                    d.search = search_of(take, *search);
                if ((d.type == to_string(DeckType::constraint)) != d.search.has_value() || (d.search && d.quantities.size() != 1))
                    take.wrong("a constraint deck, and no other, has one measure and a -search");
                if (d.search && std::isnan(d.search->slack_at_none) != d.point.has_value())
                    take.wrong("-search: a path's deck, and no other, has a slack_at_none");
                const auto count = [&](Quantity::Kind kind) { return std::ranges::count(d.quantities, kind, &Quantity::kind); };
                if ((d.type == to_string(DeckType::glitch)) != d.glitch.has_value() || count(Quantity::Kind::height) != d.glitch.has_value() ||
                    count(Quantity::Kind::width) != d.glitch.has_value())
                    take.wrong("a glitch's deck, and no other, measures one height and one width");
            }
            if (const auto wrong = take.done())
                return std::unexpected(*wrong);
        }
        return out;
    }

    Result<std::vector<SpiceResult>> parse_spice_results(std::string_view text)
    {
        auto all = commands(text, "sta_spice_result");
        if (!all)
            return std::unexpected(all.error());
        std::vector<SpiceResult> out;
        for (Options &options : *all)
        {
            Taker take(std::move(options), std::format("result {}", out.size() + 1));
            SpiceResult &r = out.emplace_back();
            r.deck = take.text("-deck");
            r.quantity.name = take.text("-measure");
            r.quantity.kind = take.kind("-quantity", take.text("-quantity"));
            r.quantity.from = take.text("-from");
            r.quantity.from_rise = take.one_of("-from_edge", "rise", "fall");
            r.quantity.to = take.text("-to");
            r.quantity.to_rise = take.one_of("-to_edge", "rise", "fall");
            r.quantity.value = take.number("-sta");
            if (const auto spice = take.maybe("-spice"))
                r.value = take.number("-spice", *spice);
            if (const auto slack = take.maybe("-slack"))
                r.slack = take.number("-slack", *slack);
            if (auto message = take.maybe("-message"))
                r.message = std::move(*message);
            if (const auto wrong = take.done())
                return std::unexpected(*wrong);
        }
        return out;
    }

    std::string spice_results(std::span<const SpiceResult> results)
    {
        std::string out = "# What the simulator measured in STA's SPICE decks, beside STA's values, in seconds; heights in volts.\n";
        for (const SpiceResult &r : results)
        {
            const Quantity &q = r.quantity;
            std::vector<std::string> words{"sta_spice_result", "-deck",      r.deck, "-measure",       q.name,      "-quantity", std::string(to_string(q.kind)), "-from", q.from,
                                           "-from_edge",       edge(q.from_rise), "-to",  q.to,         "-to_edge", edge(q.to_rise), "-sta", number(q.value)};
            const auto add = [&](const char *name, std::string value)
            {
                words.emplace_back(name);
                words.push_back(std::move(value));
            };
            if (r.value)
                add("-spice", number(*r.value));
            if (r.slack)
                add("-slack", number(*r.slack));
            if (!r.message.empty())
                add("-message", r.message);
            out += util::join_tcl_list(words) + "\n";
        }
        return out;
    }

    Result<std::vector<ListedDeck>> read_manifest(const std::string &directory)
    {
        const std::filesystem::path file = std::filesystem::path(directory) / "manifest.tcl";
        const auto text = file_text(file, "sta_write_spice_decks");
        return text ? in_file(file, parse_manifest(*text)) : std::unexpected(text.error());
    }

    Result<std::vector<SpiceResult>> read_spice_results(const std::string &directory)
    {
        const std::filesystem::path file = std::filesystem::path(directory) / "results.tcl";
        const auto text = file_text(file, "sta_run_spice_correlation");
        return text ? in_file(file, parse_spice_results(*text)) : std::unexpected(text.error());
    }

    Result<void> check_results(std::span<const ListedDeck> decks, std::span<const SpiceResult> results)
    {
        std::map<std::pair<std::string_view, std::string_view>, const Quantity *> known;
        for (const ListedDeck &d : decks)
            for (const Quantity &q : d.quantities)
                known.emplace(std::pair<std::string_view, std::string_view>(d.file, q.name), &q);
        for (const SpiceResult &r : results)
            if (const auto at = known.find({r.deck, r.quantity.name}); at == known.end() || *at->second != r.quantity)
                return fail("STA-SPC-017", std::format("results.tcl has {} of {}, which manifest.tcl doesn't: run sta_run_spice_correlation again", r.quantity.name, r.deck));
        return {};
    }

    Result<Simulator> simulator_of(const le::Root &root, le::StaSpiceSetupId setup)
    {
        const le::StaSpiceSetupData &data = *root.get_sta_spice_setup(setup);
        auto command = command_of(data);
        if (!command)
            return std::unexpected(command.error());
        return Simulator{data.simulator, std::move(*command), data.time_limit};
    }

    Result<void> write_spice_results(const std::string &directory, std::span<const SpiceResult> results)
    {
        const std::filesystem::path file = std::filesystem::path(directory) / "results.tcl";
        std::ofstream out(file, std::ios::binary);
        out << spice_results(results);
        out.close();
        if (!out)
            return fail("STA-SPC-014", std::format("can't write {}", file.string()));
        return {};
    }

    std::vector<SpiceResult> simulate_decks(const std::string &given, std::span<const ListedDeck> decks, const Simulator &simulator, std::size_t at_once)
    {
        // The simulator runs in the directory, so a name has to mean the same there.
        std::error_code ignored;
        const std::filesystem::path absolute = std::filesystem::absolute(given, ignored), directory = absolute.empty() ? std::filesystem::path(given) : absolute;
        std::vector<std::vector<SpiceResult>> results(decks.size());
        for (std::size_t d = 0; d < decks.size(); ++d)
            for (const Quantity &q : decks[d].quantities)
                results[d].push_back({.deck = decks[d].file, .quantity = q, .value = {}, .slack = {}, .message = {}});
        const auto failed = [&](std::size_t d, const std::string &why)
        {
            for (SpiceResult &r : results[d])
                r.message = why;
        };

        std::vector<Job> jobs;
        std::vector<std::size_t> of;
        std::vector<std::string> outputs;
        const auto add_job = [&](std::size_t d, const std::filesystem::path &file)
        {
            const std::string log = (directory / file.stem()).string() + ".log";
            outputs.push_back(results_file(simulator.kind, file.string(), log));
            // Results left by an earlier run aren't this one's.
            std::filesystem::remove(outputs.back(), ignored);
            jobs.push_back({.command = command_for(simulator.command, file.string(), log, directory.string()),
                            .directory = directory.string(),
                            .output = "",
                            .time_limit = simulator.time_limit});
            of.push_back(d);
        };
        const auto text_of = [](const std::filesystem::path &file)
        {
            std::ifstream in(file, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        std::vector<ConstraintDeck> searches;
        std::vector<std::string> names;
        std::vector<std::size_t> searched;
        for (std::size_t d = 0; d < decks.size(); ++d)
        {
            const std::filesystem::path file = directory / decks[d].file;
            if (!decks[d].error.empty())
                continue;
            if (decks[d].search)
            {
                ConstraintDeck deck = *decks[d].search;
                deck.text = text_of(file);
                if (!deck.adjustable())
                {
                    failed(d, std::format("[STA-SPC-017] can't read {}, or it has no sta_margin", file.string()));
                    continue;
                }
                searches.push_back(std::move(deck));
                names.push_back(file.stem().string());
                searched.push_back(d);
                continue;
            }
            add_job(d, file);
        }

        // Runs the jobs, and takes those of their decks' values that `wanted` says.
        const auto run = [&](auto wanted)
        {
            const std::vector<Outcome> outcomes = run_jobs(jobs, at_once);
            for (std::size_t j = 0; j < jobs.size(); ++j)
            {
                // A simulator may end badly after it measured everything, or well after nothing.
                const auto measured = read_results(simulator.kind, outputs[j]);
                std::string why = "[STA-SPC-007] the simulator didn't measure it";
                const bool useless = outcomes[j].status == Outcome::Status::timed_out || outcomes[j].status == Outcome::Status::not_started || !measured;
                if (useless)
                    why = outcomes[j].status == Outcome::Status::done ? std::format("[{}] {}", measured.error().id, measured.error().text)
                                                                      : std::format("[STA-SPC-016] the simulation didn't work: {}", outcomes[j].why);
                for (SpiceResult &r : results[of[j]])
                {
                    if (!wanted(r))
                        continue;
                    r.value.reset();
                    if (!useless)
                        if (const auto found = std::ranges::find(measured->front(), r.quantity.name, &Measurement::name); found != measured->front().end())
                            r.value = found->value;
                    r.message = r.value ? "" : why;
                }
            }
            jobs.clear();
            of.clear();
            outputs.clear();
        };
        run([](const SpiceResult &) { return true; });

        // Widths again, at half of the heights that these simulations have.
        for (std::size_t d = 0; d < decks.size(); ++d)
        {
            if (!decks[d].glitch || !decks[d].error.empty())
                continue;
            SpiceResult &height = *std::ranges::find(results[d], Quantity::Kind::height, [](const SpiceResult &r) { return r.quantity.kind; });
            SpiceResult &width = *std::ranges::find(results[d], Quantity::Kind::width, [](const SpiceResult &r) { return r.quantity.kind; });
            width.value.reset();
            width.message = height.message;
            if (!height.value)
                continue;
            const std::filesystem::path file = directory / decks[d].file, again = directory / (file.stem().string() + "_half.sp");
            const auto text = with_parameter(text_of(file), half_height, *height.value / 2);
            if (!(*height.value > 0))
                width.message = "[STA-SPC-007] the net didn't move";
            else if (!text)
                width.message = std::format("[STA-SPC-017] can't read {}, or it has no {}", file.string(), half_height);
            else if (std::ofstream out(again, std::ios::binary); !(out << *text) || !out.flush())
                width.message = std::format("[STA-SPC-014] can't write {}", again.string());
            else
                add_job(d, again);
        }
        run([](const SpiceResult &r) { return r.quantity.kind == Quantity::Kind::width; });

        Setup setup;
        setup.data.simulator = simulator.kind;
        setup.data.time_limit = simulator.time_limit;
        setup.command = simulator.command;
        const auto found = measure_constraints(searches, names, setup, directory.string(), at_once);
        for (std::size_t s = 0; s < found.size(); ++s)
        {
            const std::size_t d = searched[s];
            if (!found[s])
            {
                failed(d, std::format("[{}] {}", found[s].error().id, found[s].error().text));
                continue;
            }
            SpiceResult &r = results[d].front();
            r.value = found[s]->margin;
            if (!std::isnan(searches[s].slack_at_none))
                r.slack = searches[s].slack(found[s]->margin);
        }
        std::vector<SpiceResult> out;
        for (auto &own : results)
            std::ranges::move(own, std::back_inserter(out));
        return out;
    }
}
