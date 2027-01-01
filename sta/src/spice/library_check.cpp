#include "spice/library_check.hpp"

#include "delaycalc/nldm.hpp"
#include "delaycalc/voltage_scaling.hpp"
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
        std::vector<double> axis(const le::liberty::CompiledTable &table, Variable of, double none)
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
        double least_load(const le::liberty::CompiledCell &cell)
        {
            std::optional<double> least;
            for (const le::liberty::CompiledArc &arc : cell.arcs)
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
            CellDecks(const le::Root &root, const Setup &setup, const CellNetlists &netlists, const le::liberty::CompiledLibrary &library, const le::liberty::CompiledCell &cell,
                      TablePoints points, int &next, const Between *between)
                : root_(root), setup_(setup), netlists_(netlists), library_(library), cell_(cell), thresholds_(delaycalc::Thresholds::of(&library)), points_(points), next_(next),
                  between_(between), above_(between ? between->above.cell(cell.name) : nullptr)
            {
                if (above_)
                    arcs_above_ = delaycalc::equal_arcs(cell, *above_);
                out.spice_setup = setup.data.name;
                out.simulator = setup.data.simulator;
            }

            PathDecks out;

            void arc(const le::liberty::CompiledArc &arc)
            {
                const delaycalc::Transitions has = delaycalc::transitions(arc);
                for (const int to : {rise, fall})
                {
                    const le::liberty::CompiledTable *table = arc.table(to == rise ? Kind::CELL_RISE : Kind::CELL_FALL);
                    const auto deck = [&](int in, double slew, double load)
                    {
                        return both(arc,
                                    [&](const le::liberty::CompiledLibrary &library, const le::liberty::CompiledCell &cell, const le::liberty::CompiledArc &one)
                                    { return arc_deck(root_, setup_, netlists_, {}, {library, cell, one, in == rise, to == rise, thresholds_.to_canonical(slew, in), load}); });
                    };
                    if (!has.has[rise][to] && !has.has[fall][to])
                        continue;
                    const std::vector<double> slews = axis(*table, Variable::INPUT_NET_TRANSITION, 0), loads = axis(*table, Variable::TOTAL_OUTPUT_NET_CAPACITANCE, 0);
                    // A library may say that either transition of the input makes the output's
                    // where only one does: an enable that lets the output rise.
                    std::array<bool, 2> can{};
                    for (const int in : {rise, fall})
                        can[in] = has.has[in][to] && deck(in, slews.front(), loads.front()).deck;
                    for (const int in : {rise, fall})
                        if (has.has[in][to] && (can[in] || !can[1 - in]))
                            each_point(slews, loads, [&](double slew, double load) { return add("arc", at(arc, slew, std::nullopt, load), deck(in, slew, load)); });
                }
            }

            void check(const le::liberty::CompiledArc &arc, const CheckType &type)
            {
                const double load = least_load(cell_);
                const int related_rf = type.related_rises ? rise : fall;
                for (const int rf : {rise, fall})
                    if (const auto *table = arc.table(rf == rise ? Kind::RISE_CONSTRAINT : Kind::FALL_CONSTRAINT))
                        each_point(axis(*table, Variable::CONSTRAINED_PIN_TRANSITION, 0), axis(*table, Variable::RELATED_PIN_TRANSITION, 0),
                                   [&](double slew, double related)
                                   {
                                       return add("constraint", at(arc, slew, related, load),
                                                  both(arc,
                                                       [&](const le::liberty::CompiledLibrary &library, const le::liberty::CompiledCell &cell, const le::liberty::CompiledArc &one)
                                                       {
                                                           return limit(one, type, rf,
                                                                        constraint_deck(root_, setup_, netlists_, {},
                                                                                        {library, cell, one, type.related_rises, rf == rise, thresholds_.to_canonical(related, related_rf),
                                                                                         thresholds_.to_canonical(slew, rf), load}),
                                                                        cell);
                                                       }));
                                   });
            }

            // The whole cell has none.
            void none(Error why) { add("arc", LibraryPoint{.library = library_.name(), .cell = cell_.name, .when = {}, .slew = 0, .related_slew = {}, .load = 0, .library_above = {}, .volts = {}}, {std::unexpected(std::move(why)), {}}); }

        private:
            const le::Root &root_;
            const Setup &setup_;
            const CellNetlists &netlists_;
            const le::liberty::CompiledLibrary &library_;
            const le::liberty::CompiledCell &cell_;
            const delaycalc::Thresholds thresholds_;
            const TablePoints points_;
            int &next_;
            const Between *between_;
            const le::liberty::CompiledCell *above_;                  // the cell in the library above
            std::vector<const le::liberty::CompiledArc *> arcs_above_; // by the cell's arcs

            // A deck, and for one between two libraries linear interpolation's values.
            struct Made
            {
                Result<Deck> deck;
                std::vector<double> linear;
            };
            // The deck `make` gives for the library, its values interpolated where there are two.
            template <typename Make>
            Made both(const le::liberty::CompiledArc &arc, Make make) const
            {
                Made out{make(library_, cell_, arc), {}};
                if (!between_ || !out.deck)
                    return out;
                const le::liberty::CompiledArc *other = above_ ? arcs_above_[static_cast<std::size_t>(&arc - cell_.arcs.data())] : nullptr;
                if (!other)
                    return {fail("STA-SPC-010", std::format("cell {}: library {} doesn't have the arc", cell_.name, between_->above.name())), {}};
                // Only its values count: the circuit is the same.
                const Result<Deck> second = make(between_->above, *above_, *other);
                if (!second)
                    return {std::unexpected(second.error()), {}};
                for (std::size_t i = 0; i < out.deck->quantities.size(); ++i)
                {
                    double &value = out.deck->quantities[i].value;
                    const auto by = [&](le::StaVoltageMethod method)
                    { return delaycalc::between(method, between_->volts_below, value, between_->volts_above, second->quantities[i].value, between_->volts); };
                    out.linear.push_back(by(le::StaVoltageMethod::LINEAR));
                    value = out.deck->constraint ? out.linear.back() : by(le::StaVoltageMethod::LOG);
                }
                if (out.deck->constraint)
                    out.deck->constraint->value = out.deck->quantities.front().value;
                return out;
            }

            LibraryPoint at(const le::liberty::CompiledArc &arc, double slew, std::optional<double> related, double load) const
            {
                return {.library = library_.name(), .cell = cell_.name, .when = arc.when, .slew = slew, .related_slew = related, .load = load,
                        .library_above = between_ ? between_->above.name() : std::string(), .volts = between_ ? std::optional(between_->volts) : std::nullopt};
            }

            // Until one can't be made: the arc's others can't be either.
            template <typename Fn>
            void each_point(const std::vector<double> &rows, const std::vector<double> &columns, Fn fn) const
            {
                for (const auto &[row, column] : table_points(rows.size(), columns.size(), points_))
                    if (!fn(rows[row], columns[column]))
                        return;
            }

            bool add(const char *what, LibraryPoint point, Made made)
            {
                const bool done = made.deck.has_value();
                out.decks.push_back({std::format("{}_{}_{}", file_name(cell_.name), next_++, what), std::move(made.deck), std::move(point), std::nullopt, std::move(made.linear)});
                return done;
            }

            Result<Deck> limit(const le::liberty::CompiledArc &arc, const CheckType &type, int rf, Result<ConstraintDeck> deck, const le::liberty::CompiledCell &cell) const
            {
                if (!deck)
                    return std::unexpected(std::move(deck.error()));
                // From the edge that should come first.
                Quantity margin{.kind = Quantity::Kind::margin,
                                .name = "t_pair",
                                .from = cell.pins[arc.to_pin].name,
                                .to = cell.pins[arc.from_pin].name,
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

    std::vector<PathDecks> library_decks(const le::Root &root, const Setup &setup, const CellNetlists &netlists, const le::liberty::CompiledLibrary &library,
                                         const LibraryDecks &wanted, int &first, const Between *between)
    {
        std::vector<PathDecks> out;
        for (const le::liberty::CompiledCell &cell : library.cells())
        {
            if (std::ranges::none_of(wanted.cells, [&](const util::Pattern &p) { return p.matches(cell.name); }))
                continue;
            CellDecks decks(root, setup, netlists, library, cell, wanted.points, first, between);
            for (const le::liberty::CompiledArc &arc : cell.arcs)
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
