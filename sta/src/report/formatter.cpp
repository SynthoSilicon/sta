#include "report/formatter.hpp"

#include "report/version.hpp"

#include <algorithm>
#include <format>

namespace sta::report
{
    std::string number(double value, int digits)
    {
        std::string out = std::format("{:.{}f}", value, digits);
        if (out.starts_with('-') && out.find_first_not_of("-0.") == std::string::npos)
            out.erase(0, 1);
        return out;
    }

    std::string Header::text() const
    {
        const std::string line(40, '*');
        std::vector<std::pair<std::string, std::string>> all{{"Report", report}};
        if (!options.empty())
            all.emplace_back("Options", options);
        all.insert(all.end(), fields.begin(), fields.end());
        all.emplace_back("Version", std::format("sta {}", version));
        all.emplace_back("Date", date);
        std::size_t width = 0;
        for (const auto &[name, value] : all)
            width = std::max(width, name.size());
        std::string out = line + "\n";
        for (const auto &[name, value] : all)
            out += std::format("{:<{}} : {}\n", name, width, value);
        return out + line + "\n";
    }

    Table::Table(std::vector<Column> columns, bool nosplit, std::size_t max_name) : columns_(std::move(columns)), nosplit_(nosplit), max_name_(max_name) {}

    void Table::row(std::vector<std::string> cells) { lines_.push_back({Line::Kind::row, std::move(cells)}); }
    void Table::rule() { lines_.push_back({Line::Kind::rule, {}}); }
    void Table::blank() { lines_.push_back({Line::Kind::blank, {}}); }

    std::string Table::text() const
    {
        std::vector<std::size_t> widths;
        for (std::size_t c = 0; c < columns_.size(); ++c)
        {
            std::size_t width = std::max(columns_[c].min_width, columns_[c].title.size());
            for (const Line &line : lines_)
                if (c < line.cells.size())
                    if (const std::size_t n = line.cells[c].size(); !columns_[c].left || nosplit_ || n <= max_name_)
                        width = std::max(width, n);
            widths.push_back(width);
        }
        std::size_t total = 0;
        for (std::size_t c = 0; c < widths.size(); ++c)
            total += widths[c] + (c ? 2 : 0);

        auto print = [&](const std::vector<std::string> &cells)
        {
            std::string out, line;
            std::size_t start = 0;
            for (std::size_t c = 0; c < cells.size() && c < columns_.size(); ++c)
            {
                if (!cells[c].empty())
                {
                    const std::string &cell = cells[c];
                    line.resize(start, ' ');
                    if (!columns_[c].left)
                        line.append(widths[c] - cell.size(), ' ');
                    line += cell;
                    // Too long: the rest of the row, if any, goes on the next line.
                    if (cell.size() > widths[c] && std::any_of(cells.begin() + static_cast<std::ptrdiff_t>(c) + 1, cells.end(), [](const auto &x) { return !x.empty(); }))
                    {
                        out += line + "\n";
                        line.clear();
                    }
                }
                start += widths[c] + 2;
            }
            line.erase(line.find_last_not_of(' ') + 1);
            return out + line + "\n";
        };
        std::vector<std::string> titles;
        for (const Column &c : columns_)
            titles.push_back(c.title);
        const std::string rule = std::string(total, '-') + "\n";
        std::string out = print(titles) + rule;
        for (const Line &line : lines_)
            out += line.kind == Line::Kind::row ? print(line.cells) : line.kind == Line::Kind::rule ? rule : "\n";
        return out;
    }
}
