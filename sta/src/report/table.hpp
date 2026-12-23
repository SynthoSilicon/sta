#pragma once
// What text reports are made of (plan §5.13.1): tables with their names last,
// so that however long those are the numbers stay in place. Plain text in,
// plain text out: no database.

#include <cstddef>
#include <string>
#include <vector>

namespace sta::report
{
    /// @brief `value` with `digits` decimals; never "-0.000".
    std::string number(double value, int digits);

    struct Column
    {
        std::string title;
        /// @brief Lined up on the right, under a title on the left.
        bool number = false;
        std::size_t min_width = 0;
    };

    /// @brief Sections under one another, each with a title and the same columns,
    /// which are as wide as the widest cell of any section.
    class Table
    {
    public:
        explicit Table(std::vector<Column> columns);

        void section(std::string title);
        /// @brief A line of the last section; missing cells at the end are empty.
        void row(std::vector<std::string> cells);

        /// @brief The line around titles and sections, as wide as the titles.
        std::string rule() const;
        /// @brief Every section, with an empty line after each.
        std::string text() const;

    private:
        struct Section
        {
            std::string title;
            std::vector<std::vector<std::string>> rows;
        };
        // How far each column's numbers go to the right, and the whole column's width.
        struct Width
        {
            std::size_t numbers = 0;
            std::size_t all = 0;
        };
        std::vector<Width> widths() const;
        std::string line(const std::vector<Width> &widths, const std::vector<std::string> &cells, bool titles) const;

        std::vector<Column> columns_;
        std::vector<Section> sections_;
    };
}
