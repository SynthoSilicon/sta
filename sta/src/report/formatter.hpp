#pragma once
// What every text report is made of (plan §5.13.1, STA-070): a header block, and
// tables whose columns are as wide as they need to be. Plain text in, plain
// text out: no database.

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace sta::report
{
    /// @brief `value` with `digits` decimals; never "-0.000".
    std::string number(double value, int digits);

    /// @brief The block a report starts with: its name with the options that
    /// affect it, then a line per field, then sta's version and the date.
    struct Header
    {
        std::string report;
        std::string options;
        std::vector<std::pair<std::string, std::string>> fields;
        std::string date;

        std::string text() const;
    };

    struct Column
    {
        std::string title;
        /// @brief Names line up on the left, numbers on the right.
        bool left = false;
        std::size_t min_width = 0;
    };

    class Table
    {
    public:
        /// @brief Left columns get no wider than `max_name`: a longer name has a
        /// line of its own and its row goes on below, unless `nosplit`.
        explicit Table(std::vector<Column> columns, bool nosplit = false, std::size_t max_name = 40);

        /// @brief One line; missing cells at the end are empty.
        void row(std::vector<std::string> cells);
        /// @brief A line of dashes, as wide as the table.
        void rule();
        void blank();

        /// @brief The titles, a rule, and every row.
        std::string text() const;

    private:
        struct Line
        {
            enum class Kind
            {
                row,
                rule,
                blank,
            } kind;
            std::vector<std::string> cells;
        };
        std::vector<Column> columns_;
        bool nosplit_;
        std::size_t max_name_;
        std::vector<Line> lines_;
    };
}
