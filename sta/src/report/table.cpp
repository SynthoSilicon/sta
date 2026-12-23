#include "report/table.hpp"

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

    Table::Table(std::vector<Column> columns) : columns_(std::move(columns)) {}

    void Table::section(std::string title) { sections_.push_back({std::move(title), {}}); }
    void Table::row(std::vector<std::string> cells) { sections_.back().rows.push_back(std::move(cells)); }

    std::vector<Table::Width> Table::widths() const
    {
        std::vector<Width> out;
        for (std::size_t c = 0; c < columns_.size(); ++c)
        {
            Width w;
            for (const Section &section : sections_)
                for (const auto &cells : section.rows)
                    if (c < cells.size())
                        w.numbers = std::max(w.numbers, cells[c].size());
            w.all = std::max({w.numbers, columns_[c].title.size(), columns_[c].min_width});
            out.push_back(w);
        }
        return out;
    }

    std::string Table::line(const std::vector<Width> &widths, const std::vector<std::string> &cells, bool titles) const
    {
        std::string out;
        std::size_t start = 0;
        for (std::size_t c = 0; c < cells.size() && c < columns_.size(); ++c)
        {
            if (!cells[c].empty())
            {
                out.resize(start, ' ');
                if (columns_[c].number && !titles)
                    out.append(widths[c].numbers - cells[c].size(), ' ');
                out += cells[c];
            }
            start += widths[c].all + 2;
        }
        return out + "\n";
    }

    std::string Table::rule() const
    {
        std::size_t width = 0;
        const std::vector<Width> all = widths();
        for (std::size_t c = 0; c < columns_.size(); ++c)
            width += c + 1 < columns_.size() ? all[c].all + 2 : columns_[c].title.size();
        return std::string(width, '=') + "\n";
    }

    std::string Table::text() const
    {
        const std::vector<Width> all = widths();
        const std::string rule = this->rule();
        std::vector<std::string> titles;
        for (const Column &c : columns_)
            titles.push_back(c.title);
        std::string out;
        for (const Section &section : sections_)
        {
            out += section.title + "\n" + rule + line(all, titles, true) + rule;
            for (const auto &cells : section.rows)
                out += line(all, cells, false);
            out += rule + "\n";
        }
        return out;
    }
}
