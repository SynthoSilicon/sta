#include "spice/results.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <utility>

namespace sta::spice
{
    namespace
    {
        std::string lower(std::string_view text)
        {
            std::string out(text);
            std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return out;
        }

        // The next line, taken off the text.
        std::string_view next_line(std::string_view &text)
        {
            const std::size_t end = text.find('\n');
            std::string_view line = text.substr(0, end);
            text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
            if (!line.empty() && line.back() == '\r')
                line.remove_suffix(1);
            return line;
        }

        std::vector<std::string_view> words(std::string_view line)
        {
            std::vector<std::string_view> out;
            for (std::size_t i = 0; i < line.size();)
            {
                const std::size_t begin = line.find_first_not_of(" \t", i);
                if (begin == std::string_view::npos)
                    break;
                const std::size_t end = std::min(line.find_first_of(" \t", begin), line.size());
                out.push_back(line.substr(begin, end - begin));
                i = end;
            }
            return out;
        }

        // Whether a word is a number (or `failed`), and which.
        bool read_value(std::string_view word, std::optional<double> &value)
        {
            value.reset();
            if (lower(word) == "failed")
                return true;
            if (word.starts_with('+'))
                word.remove_prefix(1);
            double x = 0;
            const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), x);
            if (word.empty() || end != word.data() + word.size() || (error != std::errc{} && error != std::errc::result_out_of_range))
                return false;
            // Too small to hold is 0; too large is no measurement.
            if (error == std::errc::result_out_of_range && !word.contains("e-") && !word.contains("E-"))
                return true;
            if (std::isfinite(x))
                value = x;
            return true;
        }

        // `name = value ...`, with or without spaces around the =.
        bool read_assignment(std::string_view line, Measurement &out)
        {
            const std::size_t equals = line.find('=');
            if (equals == std::string_view::npos)
                return false;
            const auto name = words(line.substr(0, equals)), rest = words(line.substr(equals + 1));
            if (name.size() != 1 || rest.empty() || !read_value(rest[0], out.value))
                return false;
            // Xyce's log has `name = -1 FAILED ...`.
            if (rest.size() > 1 && lower(rest[1]) == "failed")
                out.value.reset();
            out.name = lower(name[0]);
            return true;
        }

        // ngspice's log: after a heading for each analysis, first a line that ends
        // in `failed!` for each .meas that failed, then the values.
        std::vector<Measurements> ngspice(std::string_view text)
        {
            std::vector<Measurements> out;
            bool in_results = false;
            while (!text.empty())
            {
                const std::string_view line = next_line(text);
                const auto w = words(line);
                if (w.empty())
                    continue;
                if (w[0] == "Measurements" && w.back() == "Analysis")
                {
                    out.emplace_back();
                    in_results = true;
                }
                else if (w[0] == "Total" || w[0] == "Doing" || w[0] == "Circuit:")
                    in_results = false; // its statistics have lines like a result's
                else if (!in_results)
                    continue;
                else if (const std::string first = lower(w[0]); (first == ".meas" || first == ".measure") && w.size() > 3 && w.back() == "failed!")
                    out.back().push_back({lower(w[2]), std::nullopt});
                else if (Measurement m; read_assignment(line, m))
                    out.back().push_back(std::move(m));
            }
            return out;
        }

        // Xyce's file: `NAME = value` and nothing else.
        std::vector<Measurements> xyce(std::string_view text)
        {
            Measurements out;
            while (!text.empty())
                if (Measurement m; read_assignment(next_line(text), m))
                    out.push_back(std::move(m));
            std::vector<Measurements> runs;
            runs.push_back(std::move(out));
            return runs;
        }

        // Spectre's file: after a few lines about the run, a `Measurement Name`
        // heading for each analysis and its values.
        std::vector<Measurements> spectre(std::string_view text)
        {
            std::vector<Measurements> out;
            while (!text.empty())
            {
                const std::string_view line = next_line(text);
                if (line.starts_with("Measurement Name"))
                    out.emplace_back();
                else if (Measurement m; !out.empty() && read_assignment(line, m))
                    out.back().push_back(std::move(m));
            }
            return out;
        }

        // HSPICE's file: the names, wrapped, ending in `alter#`, then as many values for
        // each run.
        Result<std::vector<Measurements>> hspice(std::string_view text)
        {
            std::vector<std::string> names;
            bool named = false, titled = false;
            std::vector<Measurements> out;
            Measurements row;
            while (!text.empty())
            {
                const std::string_view line = next_line(text);
                if (!titled)
                {
                    titled = line.starts_with(".TITLE");
                    continue;
                }
                for (const std::string_view word : words(line))
                {
                    if (!named)
                    {
                        names.push_back(lower(word));
                        named = names.back() == "alter#";
                        continue;
                    }
                    Measurement m{names[row.size()], {}};
                    if (!read_value(word, m.value))
                        return fail("STA-SPC-007", std::format("{} has the value {}, which isn't a number", m.name, word));
                    row.push_back(std::move(m));
                    if (row.size() == names.size())
                        out.push_back(std::exchange(row, {}));
                }
            }
            if (!row.empty())
                return fail("STA-SPC-007", std::format("the file ends after {} of a run's {} values", row.size(), names.size()));
            // The run's conditions aren't measurements.
            for (Measurements &run : out)
                std::erase_if(run, [](const Measurement &m) { return m.name == "alter#" || m.name == "temper"; });
            return out;
        }
    }

    std::string results_file(le::StaSpiceSimulator simulator, const std::string &deck, const std::string &log)
    {
        const auto beside = [&](const char *extension) { return std::filesystem::path(deck).replace_extension(extension).string(); };
        switch (simulator)
        {
        case le::StaSpiceSimulator::NGSPICE:
            break;
        case le::StaSpiceSimulator::XYCE:
            return deck + ".mt0";
        case le::StaSpiceSimulator::HSPICE:
            return beside(".mt0");
        case le::StaSpiceSimulator::SPECTRE:
            return beside(".measure");
        }
        return log;
    }

    Result<std::vector<Measurements>> parse_results(le::StaSpiceSimulator simulator, std::string_view text)
    {
        Result<std::vector<Measurements>> out;
        switch (simulator)
        {
        case le::StaSpiceSimulator::NGSPICE:
            out = ngspice(text);
            break;
        case le::StaSpiceSimulator::XYCE:
            out = xyce(text);
            break;
        case le::StaSpiceSimulator::HSPICE:
            out = hspice(text);
            break;
        case le::StaSpiceSimulator::SPECTRE:
            out = spectre(text);
            break;
        }
        if (out && std::ranges::all_of(*out, [](const Measurements &m) { return m.empty(); }))
            return fail("STA-SPC-007", "there are no measurements");
        return out;
    }

    Result<std::vector<Measurements>> read_results(le::StaSpiceSimulator simulator, const std::string &file)
    {
        std::ifstream in(file, std::ios::binary);
        std::error_code error;
        if (!in || std::filesystem::is_directory(file, error))
            return fail("STA-SPC-007", std::format("can't read the simulator's results in {}", file));
        const std::string text{std::istreambuf_iterator<char>(in), {}};
        auto out = parse_results(simulator, text);
        if (!out)
            return fail(out.error().id, std::format("{}: {}", file, out.error().text));
        return out;
    }
}
