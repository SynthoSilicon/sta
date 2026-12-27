#include "spice/library_check.hpp"

#include "delaycalc/nldm.hpp"
#include "spice/sensitize.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <optional>
#include <string>

namespace sta::spice
{
    namespace
    {
        using delaycalc::fall;
        using delaycalc::rise;
        using Kind = le::LibertyTableKind;
        using Variable = le::LibertyTableVariable;

        // An index of a table by what it is of; `none` alone where it has no such index.
        std::vector<double> axis(const liberty::CompiledTable &table, Variable of, double none)
        {
            for (std::size_t i = 0; i < table.dimensions(); ++i)
                if (table.variable(i) == of && !table.axis(i).empty())
                    return {table.axis(i).begin(), table.axis(i).end()};
            return {none};
        }

        // A deck's name is a file's.
        std::string file_name(const std::string &cell)
        {
            std::string out = cell;
            for (char &c : out)
                if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
                    c = '_';
            return out;
        }

        // The smallest load that some arc of the cell has a delay for.
        double least_load(const liberty::CompiledCell &cell)
        {
            std::optional<double> least;
            for (const liberty::CompiledArc &arc : cell.arcs)
                for (const Kind kind : {Kind::CELL_RISE, Kind::CELL_FALL})
                    if (const auto *table = arc.table(kind))
                        for (const double load : axis(*table, Variable::TOTAL_OUTPUT_NET_CAPACITANCE, 0))
                            if (load > 0 && (!least || load < *least))
                                least = load;
            return least.value_or(0);
        }

        class CellDecks
        {
        public:
            CellDecks(const le::Root &root, const Setup &setup, const CellNetlists &netlists, const liberty::CompiledLibrary &library, const liberty::CompiledCell &cell,
                      TablePoints points, int &next)
                : root_(root), setup_(setup), netlists_(netlists), library_(library), cell_(cell), thresholds_(delaycalc::Thresholds::of(&library)), points_(points), next_(next)
            {
                out.spice_setup = setup.data.name;
                out.simulator = setup.data.simulator;
            }

            PathDecks out;

            void arc(const liberty::CompiledArc &arc)
            {
                const delaycalc::Transitions has = delaycalc::transitions(arc);
                for (const int to : {rise, fall})
                {
                    const liberty::CompiledTable *table = arc.table(to == rise ? Kind::CELL_RISE : Kind::CELL_FALL);
                    const auto deck = [&](int in, double slew, double load)
                    { return arc_deck(root_, setup_, netlists_, {}, {library_, cell_, arc, in == rise, to == rise, thresholds_.to_canonical(slew, in), load}); };
                    if (!has.has[rise][to] && !has.has[fall][to])
                        continue;
                    const std::vector<double> slews = axis(*table, Variable::INPUT_NET_TRANSITION, 0), loads = axis(*table, Variable::TOTAL_OUTPUT_NET_CAPACITANCE, 0);
                    // A library may say that either transition of the input makes the output's
                    // where only one does: an enable that lets the output rise.
                    std::array<bool, 2> can{};
                    for (const int in : {rise, fall})
                        can[in] = has.has[in][to] && deck(in, slews.front(), loads.front());
                    for (const int in : {rise, fall})
                        if (has.has[in][to] && (can[in] || !can[1 - in]))
                            each_point(slews, loads, [&](double slew, double load) { return add("arc", at(arc, slew, std::nullopt, load), deck(in, slew, load)); });
                }
            }

            void check(const liberty::CompiledArc &arc, const CheckType &type)
            {
                const double load = least_load(cell_);
                const int related_rf = type.related_rises ? rise : fall;
                for (const int rf : {rise, fall})
                    if (const auto *table = arc.table(rf == rise ? Kind::RISE_CONSTRAINT : Kind::FALL_CONSTRAINT))
                        each_point(axis(*table, Variable::CONSTRAINED_PIN_TRANSITION, 0), axis(*table, Variable::RELATED_PIN_TRANSITION, 0),
                                   [&](double slew, double related)
                                   {
                                       return add("constraint", at(arc, slew, related, load),
                                                  limit(arc, type, rf,
                                                        constraint_deck(root_, setup_, netlists_, {},
                                                                        {library_, cell_, arc, type.related_rises, rf == rise, thresholds_.to_canonical(related, related_rf),
                                                                         thresholds_.to_canonical(slew, rf), load})));
                                   });
            }

            // The whole cell has none.
            void none(Error why) { add("arc", LibraryPoint{.library = library_.name(), .cell = cell_.name, .when = {}, .slew = 0, .related_slew = {}, .load = 0}, std::unexpected(std::move(why))); }

        private:
            const le::Root &root_;
            const Setup &setup_;
            const CellNetlists &netlists_;
            const liberty::CompiledLibrary &library_;
            const liberty::CompiledCell &cell_;
            const delaycalc::Thresholds thresholds_;
            const TablePoints points_;
            int &next_;

            LibraryPoint at(const liberty::CompiledArc &arc, double slew, std::optional<double> related, double load) const
            {
                return {.library = library_.name(), .cell = cell_.name, .when = arc.when, .slew = slew, .related_slew = related, .load = load};
            }

            // Until one can't be made: the arc's others can't be either.
            template <typename Fn>
            void each_point(const std::vector<double> &rows, const std::vector<double> &columns, Fn fn) const
            {
                for (const auto &[row, column] : table_points(rows.size(), columns.size(), points_))
                    if (!fn(rows[row], columns[column]))
                        return;
            }

            bool add(const char *what, LibraryPoint point, Result<Deck> deck)
            {
                const bool made = deck.has_value();
                out.decks.push_back({std::format("{}_{}_{}", file_name(cell_.name), next_++, what), std::move(deck), std::move(point)});
                return made;
            }

            Result<Deck> limit(const liberty::CompiledArc &arc, const CheckType &type, int rf, Result<ConstraintDeck> deck) const
            {
                if (!deck)
                    return std::unexpected(std::move(deck.error()));
                // From the edge that should come first.
                Quantity margin{.kind = Quantity::Kind::margin,
                                .name = "t_pair",
                                .from = cell_.pins[arc.to_pin].name,
                                .to = cell_.pins[arc.from_pin].name,
                                .from_rise = rf == rise,
                                .to_rise = type.related_rises,
                                .value = deck->value};
                if (!type.constrained_first)
                {
                    std::swap(margin.from, margin.to);
                    std::swap(margin.from_rise, margin.to_rise);
                }
                std::string text = deck->text;
                return Deck{DeckType::constraint, std::move(text), {std::move(margin)}, std::move(*deck)};
            }
        };
    }

    std::vector<std::pair<std::size_t, std::size_t>> table_points(std::size_t rows, std::size_t columns, TablePoints which)
    {
        std::vector<std::pair<std::size_t, std::size_t>> out;
        const std::size_t last_row = rows - 1, last_column = columns - 1;
        if (which == TablePoints::all)
            for (std::size_t r = 0; r < rows; ++r)
                for (std::size_t c = 0; c < columns; ++c)
                    out.emplace_back(r, c);
        else
            out = {{0, 0}, {0, last_column}, {last_row, 0}, {last_row, last_column}};
        if (const std::size_t steps = std::max(last_row, last_column); which == TablePoints::diagonal)
            for (std::size_t i = 1; i < steps; ++i)
                out.emplace_back((i * last_row + steps / 2) / steps, (i * last_column + steps / 2) / steps);
        std::ranges::sort(out);
        const auto rest = std::ranges::unique(out);
        out.erase(rest.begin(), rest.end());
        return out;
    }

    std::vector<PathDecks> library_decks(const le::Root &root, const Setup &setup, const CellNetlists &netlists, const liberty::CompiledLibrary &library,
                                         const LibraryDecks &wanted, int &first)
    {
        std::vector<PathDecks> out;
        for (const liberty::CompiledCell &cell : library.cells())
        {
            if (std::ranges::none_of(wanted.cells, [&](const util::Pattern &p) { return p.matches(cell.name); }))
                continue;
            CellDecks decks(root, setup, netlists, library, cell, wanted.points, first);
            for (const liberty::CompiledArc &arc : cell.arcs)
            {
                if (arc.from_pin < 0 || arc.to_pin < 0)
                    continue;
                const auto check = check_type(arc.timing_type);
                const bool is_arc = wanted.arcs && makes_output_switch(arc.timing_type);
                if (!is_arc && !(wanted.checks && check))
                    continue;
                if (!netlists.find(cell.name))
                {
                    decks.none({"STA-SPC-012", std::format("cell {} has no .subckt in the setup's cell_netlists", cell.name)});
                    break;
                }
                if (is_arc)
                    decks.arc(arc);
                else
                    decks.check(arc, *check);
            }
            if (!decks.out.decks.empty())
                out.push_back(std::move(decks.out));
        }
        return out;
    }
}
