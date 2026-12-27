#include "report/spice_correlation.hpp"

#include "model/analysis.hpp"
#include "model/mode.hpp"
#include "report/common.hpp"
#include "report/table.hpp"
#include "report/version.hpp"
#include "spice/circuit.hpp"
#include "util/tcl_list.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <tuple>
#include <utility>

namespace sta::report
{
    using spice::ListedDeck;
    using spice::Quantity;
    using spice::SpiceResult;

    namespace
    {
        const char *title(Quantity::Kind kind)
        {
            switch (kind)
            {
            case Quantity::Kind::delay:
                return "delay from pin to pin";
            case Quantity::Kind::slew:
                return "transition time";
            case Quantity::Kind::arrival:
                return "arrival from the deck's first pin";
            case Quantity::Kind::margin:
                return "setup, hold, recovery or removal time";
            case Quantity::Kind::crosstalk:
                return "delay that neighbours add";
            case Quantity::Kind::height:
                return "glitch height";
            case Quantity::Kind::width:
                return "glitch width";
            }
            return "";
        }

        const char *edge(bool rise) { return rise ? "rise" : "fall"; }
        std::string pins(const Quantity &q)
        {
            const std::string to = std::format("{} {}", q.to, edge(q.to_rise));
            if (q.kind == Quantity::Kind::height || q.kind == Quantity::Kind::width)
                return std::format("{} {}", q.to, q.to_rise ? "up" : "down");
            return q.kind == Quantity::Kind::slew || q.kind == Quantity::Kind::crosstalk ? to : std::format("{} {} to {}", q.from, edge(q.from_rise), to);
        }

        // The point of each deck of a library cell, by its file.
        using Points = std::map<std::string_view, const spice::LibraryPoint *>;
        Points points_of(std::span<const ListedDeck> decks)
        {
            Points out;
            for (const ListedDeck &d : decks)
                if (d.point)
                    out.emplace(d.file, &*d.point);
            return out;
        }

        // Mean, standard deviation and the value furthest from 0.
        void sum_up(const std::vector<double> &values, double &mean, double &spread, double &largest)
        {
            if (values.empty())
                return;
            const double n = static_cast<double>(values.size());
            for (const double v : values)
            {
                mean += v / n;
                if (std::abs(v) > std::abs(largest))
                    largest = v;
            }
            double squares = 0;
            for (const double v : values)
                squares += (v - mean) * (v - mean);
            spread = std::sqrt(squares / n);
        }

        const sdc::ArgSpec &spec()
        {
            using T = sdc::ArgType;
            static const sdc::ArgSpec out{.flags = {{.name = "-dir", .type = T::string, .unit = {}, .required = true, .since = {}},
                                                    {.name = "-tolerance", .type = T::real, .unit = {}, .since = {}},
                                                    {.name = "-time_tolerance", .type = T::real, .unit = {}, .since = {}},
                                                    {.name = "-count", .type = T::integer, .unit = {}, .since = {}},
                                                    {.name = "-digits", .type = T::integer, .unit = {}, .since = {}},
                                                    {.name = "-csv", .type = T::string, .unit = {}, .since = {}}},
                                          .positionals = {},
                                          .exclusive = {}};
            return out;
        }
    }

    double CorrelationLimits::of(const SpiceResult &r) const
    {
        const double least = spice::in_volts(r.quantity.kind) ? volts : time;
        return r.relative_error() ? std::max(least, relative * std::abs(*r.value)) : least;
    }

    namespace
    {
    // Of the results that `counts` says.
    template <typename Counts>
    CorrelationSummary summary_of(std::span<const SpiceResult> results, const CorrelationLimits &limits, Counts counts)
    {
        CorrelationSummary out;
        std::vector<double> errors, fractions;
        for (const SpiceResult &r : results)
        {
            if (!counts(r))
                continue;
            if (!r.value)
            {
                ++out.failed;
                continue;
            }
            ++out.measured;
            errors.push_back(*r.error());
            out.outside += std::abs(errors.back()) > limits.of(r);
            if (const auto fraction = r.relative_error())
                fractions.push_back(*fraction);
        }
        out.fractions = fractions.size();
        sum_up(errors, out.mean, out.spread, out.largest);
        sum_up(fractions, out.mean_fraction, out.spread_fraction, out.largest_fraction);
        return out;
    }

    // The library cells, at each voltage between two libraries', the worst first.
    std::string cells_table(const Points &points, std::span<const SpiceResult> results, const CorrelationView &view)
    {
        // Each one's results are together.
        std::vector<std::pair<std::string, CorrelationSummary>> cells;
        using Cell = std::tuple<std::string_view, std::string_view, std::optional<double>>; // of a library, at a voltage
        const auto cell_of = [&](const SpiceResult &r) -> Cell
        {
            const auto at = points.find(r.deck);
            return at == points.end() ? Cell() : Cell(at->second->library, at->second->cell, at->second->volts);
        };
        std::set<std::pair<std::string_view, std::string_view>> names;
        const bool libraries = std::ranges::any_of(points, [&](const auto &p) { return p.second->library != points.begin()->second->library; });
        for (std::size_t i = 0; i < results.size();)
        {
            const Cell cell = cell_of(results[i]);
            const auto &[library, name, volts] = cell;
            std::size_t end = i;
            while (end < results.size() && cell_of(results[end]) == cell)
                ++end;
            if (!name.empty())
            {
                // (Libraries that are interpolated between count as one, of several voltages.)
                names.emplace(volts ? std::string_view() : library, name);
                cells.emplace_back((libraries && !volts ? std::format("{}/{}", library, name) : std::string(name)) + (volts ? std::format(" at {:.6g} V", *volts) : ""),
                                   summary_of(results.subspan(i, end - i), view.limits, [](const SpiceResult &) { return true; }));
            }
            i = end;
        }
        if (cells.empty() || !view.count)
            return "";
        std::ranges::stable_sort(cells, [](const auto &a, const auto &b)
                                 { return std::pair(a.second.outside, std::abs(a.second.largest_fraction)) > std::pair(b.second.outside, std::abs(b.second.largest_fraction)); });
        Table table({{.title = "Measured", .number = true}, {.title = "Failed", .number = true}, {.title = "Outside", .number = true}, {.title = "Mean %", .number = true},
                     {.title = "Largest %", .number = true}, {.title = "Cell"}});
        table.section(std::format("Cells: {}", names.size()));
        for (const auto &[name, c] : std::span(cells).first(std::min(cells.size(), view.count)))
            table.row({std::to_string(c.measured), std::to_string(c.failed), std::to_string(c.outside), c.fractions ? number(100 * c.mean_fraction, 1) : "-",
                       c.fractions ? number(100 * c.largest_fraction, 1) : "-", name});
        std::string out = table.text();
        if (cells.size() > view.count)
            out += std::format("{} more; -count shows more of them\n\n", cells.size() - view.count);
        return out;
    }
    }

    CorrelationSummary summarize(std::span<const SpiceResult> results, Quantity::Kind kind, const CorrelationLimits &limits)
    {
        return summary_of(results, limits, [kind](const SpiceResult &r) { return r.quantity.kind == kind; });
    }

    std::string spice_correlation(std::span<const ListedDeck> decks, std::span<const SpiceResult> results, const CorrelationView &view)
    {
        const auto time = [&](double seconds) { return number(seconds / view.time, view.digits); };
        const auto percent = [](double fraction) { return number(100 * fraction, 1); };
        const auto shown = [&](Quantity::Kind kind, double value) { return spice::in_volts(kind) ? number(value / view.voltage, view.digits) : time(value); };
        const bool heights = std::ranges::any_of(results, [](const SpiceResult &r) { return spice::in_volts(r.quantity.kind); });
        std::string out = std::format("An error is STA's value less SPICE's. Outside: off by more than {} % of SPICE's value and more than {} {}{}.\n\n", percent(view.limits.relative),
                                      time(view.limits.time), view.unit,
                                      heights ? std::format(", or {} {} for a height", shown(Quantity::Kind::height, view.limits.volts), view.voltage_unit) : "");

        Table summary({{.title = "Measured", .number = true}, {.title = "Failed", .number = true}, {.title = "Outside", .number = true}, {.title = "Mean", .number = true},
                       {.title = "Spread", .number = true}, {.title = "Largest", .number = true}, {.title = "Mean %", .number = true}, {.title = "Spread %", .number = true},
                       {.title = "Largest %", .number = true}, {.title = "Error of"}});
        summary.section("Summary");
        for (const Quantity::Kind kind : spice::quantity_kinds)
        {
            const CorrelationSummary s = summarize(results, kind, view.limits);
            if (!s.measured && !s.failed)
                continue;
            std::vector<std::string> cells{std::to_string(s.measured), std::to_string(s.failed), std::to_string(s.outside)};
            for (const double x : {s.mean, s.spread, s.largest})
                cells.push_back(s.measured ? shown(kind, x) : "-");
            for (const double x : {s.mean_fraction, s.spread_fraction, s.largest_fraction})
                cells.push_back(s.fractions ? percent(x) : "-");
            cells.push_back(spice::in_volts(kind) ? std::format("{}, {}", title(kind), view.voltage_unit) : title(kind));
            summary.row(std::move(cells));
        }
        out += summary.text();
        const Points points = points_of(decks);
        out += cells_table(points, results, view);

        // Those furthest beyond what they are held to first.
        std::vector<const SpiceResult *> order, failures;
        for (const SpiceResult &r : results)
            (r.value ? order : failures).push_back(&r);
        const auto beyond = [&](const SpiceResult &r) { return std::abs(*r.error()) / view.limits.of(r); };
        std::ranges::stable_sort(order, std::greater<>(), [&](const SpiceResult *r) { return beyond(*r); });
        order.resize(std::min(order.size(), view.count));
        if (!order.empty())
        {
            const bool slacks = std::ranges::any_of(order, [](const SpiceResult *r) { return r->slack.has_value(); });
            std::vector<Column> columns{{.title = "Error", .number = true}, {.title = "%", .number = true}, {.title = "STA", .number = true}, {.title = "SPICE", .number = true}};
            if (slacks)
                columns.push_back({.title = "Slack", .number = true});
            for (const char *name : {"", "Value", "Deck", "Pins"})
                columns.push_back({.title = name});
            if (!points.empty())
                columns.push_back({.title = "Where"});
            const auto where = [&](const std::string &deck) -> std::string
            {
                const auto at = points.find(deck);
                if (at == points.end())
                    return "";
                const spice::LibraryPoint &p = *at->second;
                return std::format("{} slew {}{}, load {}{}", p.cell, time(p.slew), p.related_slew ? std::format(" and {}", time(*p.related_slew)) : "",
                                   number(p.load / view.capacitance, view.digits), p.when.empty() ? "" : ", when " + p.when) +
                       (p.volts ? std::format(", at {:.6g} V", *p.volts) : "");
            };
            Table table(std::move(columns));
            table.section("Largest differences");
            for (const SpiceResult *r : order)
            {
                const Quantity::Kind kind = r->quantity.kind;
                std::vector<std::string> cells{shown(kind, *r->error()), r->relative_error() ? percent(*r->relative_error()) : "-", shown(kind, r->quantity.value), shown(kind, *r->value)};
                if (slacks)
                    cells.push_back(r->slack ? time(*r->slack) : "");
                cells.insert(cells.end(), {beyond(*r) > 1 ? "outside" : "", r->quantity.name, r->deck, pins(r->quantity)});
                if (!points.empty())
                    cells.push_back(where(r->deck));
                table.row(std::move(cells));
            }
            out += table.text();
            if (slacks)
                out += "Slack: the path's, with SPICE's setup or hold time in place of the library's.\n\n";
            if (!points.empty())
                out += std::format("Where: the input's transition time, for a setup or hold time the data's and the clock's; load in {}.\n\n", view.capacitance_unit);
        }

        // One line for each deck: its values mostly fail for one reason.
        struct Failure
        {
            std::string deck, why;
            std::size_t values = 0;
        };
        std::vector<Failure> failed;
        for (const ListedDeck &d : decks)
            if (!d.error.empty())
                failed.push_back({d.file, "not made: " + d.error});
        for (const SpiceResult *r : failures)
            if (!failed.empty() && failed.back().deck == r->deck && failed.back().why == r->message)
                ++failed.back().values;
            else
                failed.push_back({r->deck, r->message, 1});
        if (!failed.empty() && view.count)
        {
            Table table({{.title = "Values", .number = true}, {.title = "Deck"}, {.title = "Why"}});
            table.section(std::format("Failed: {}", failed.size()));
            for (const Failure &f : std::span(failed).first(std::min(failed.size(), view.count)))
                table.row({f.values ? std::to_string(f.values) : "-", f.deck, f.why});
            out += table.text();
            if (failed.size() > view.count)
                out += std::format("{} more; -count shows more of them\n\n", failed.size() - view.count);
        }
        return out;
    }

    std::string spice_correlation_csv(std::span<const ListedDeck> decks, std::span<const SpiceResult> results)
    {
        const auto quoted = [](const std::string &text)
        {
            if (text.find_first_of(",\"\n\r") == std::string::npos)
                return text;
            std::string out = "\"";
            for (const char c : text)
                out += c == '"' ? std::string("\"\"") : std::string(1, c);
            return out + "\"";
        };
        const auto some = [](std::optional<double> x) { return x ? spice::number(*x) : std::string(); };
        std::string out = "deck,measure,quantity,from,from_edge,to,to_edge,sta,spice,error,relative_error,slack,message,library,cell,condition,slew,related_slew,load,library_above,voltage\n";
        const Points points = points_of(decks);
        for (const SpiceResult &r : results)
        {
            const Quantity &q = r.quantity;
            out += std::format("{},{},{},{},{},{},{},{},{},{},{},{},{}", quoted(r.deck), quoted(q.name), spice::to_string(q.kind), quoted(q.from), edge(q.from_rise), quoted(q.to),
                               edge(q.to_rise), spice::number(q.value), some(r.value), some(r.error()), some(r.relative_error()), some(r.slack), quoted(r.message));
            if (const auto at = points.find(r.deck); at != points.end())
                out += std::format(",{},{},{},{},{},{},{},{}\n", quoted(at->second->library), quoted(at->second->cell), quoted(at->second->when), spice::number(at->second->slew),
                                   some(at->second->related_slew), spice::number(at->second->load), quoted(at->second->library_above), some(at->second->volts));
            else
                out += ",,,,,,,,\n";
        }
        return out;
    }

    Result<std::string> show_spice_correlation(const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const auto parsed = parse(spec(), "sta_show_spice_correlation", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        util::UserUnits units;
        for (const util::Quantity q : {util::Quantity::time, util::Quantity::capacitance, util::Quantity::voltage})
            units.set_scale(q, model::shown_unit(q, le::StaModeData{}, view.user_units()));
        CorrelationView how;
        how.time = units.scale(util::Quantity::time);
        how.unit = units.name(util::Quantity::time);
        how.capacitance = units.scale(util::Quantity::capacitance);
        how.capacitance_unit = units.name(util::Quantity::capacitance);
        how.voltage = units.scale(util::Quantity::voltage);
        how.voltage_unit = units.name(util::Quantity::voltage);
        how.limits.relative = parsed->number("-tolerance", how.limits.relative);
        how.limits.time = parsed->has("-time_tolerance") ? parsed->number("-time_tolerance") * how.time : how.limits.time;
        if (how.limits.relative < 0 || how.limits.time < 0)
            return fail("STA-RPT-001", "-tolerance and -time_tolerance can't be negative");
        const auto count = report::count(*parsed, "-count", 10, 0);
        if (!count)
            return std::unexpected(count.error());
        how.count = *count;
        const auto digits = report::digits(*parsed, model::options(view.root()));
        if (!digits)
            return std::unexpected(digits.error());
        // Differences are much smaller than the times that other reports show.
        how.digits = parsed->has("-digits") ? *digits : *digits + 3;

        const std::string directory = parsed->text("-dir");
        const auto decks = spice::read_manifest(directory);
        if (!decks)
            return std::unexpected(decks.error());
        const auto results = spice::read_spice_results(directory);
        if (!results)
            return std::unexpected(results.error());
        if (const auto same = spice::check_results(*decks, *results); !same)
            return std::unexpected(same.error());
        if (parsed->has("-csv"))
        {
            std::ofstream file(parsed->text("-csv"), std::ios::binary);
            file << spice_correlation_csv(*decks, *results);
            file.close();
            if (!file)
                return fail("STA-SPC-014", std::format("can't write {}", parsed->text("-csv")));
        }
        std::vector<std::string> scenarios, libraries;
        const auto once = [](std::vector<std::string> &list, const std::string &name)
        {
            if (std::ranges::find(list, name) == list.end())
                list.push_back(name);
        };
        for (const ListedDeck &d : *decks)
        {
            d.point ? once(libraries, d.point->library) : once(scenarios, d.scenario);
            if (d.point && d.point->volts)
                once(libraries, d.point->library_above);
        }
        std::string of;
        for (const auto &[one, many, names] : {std::tuple("scenario", "scenarios", &scenarios), std::tuple("library", "libraries", &libraries)})
            if (!names->empty())
                of += std::format(", {} {}", names->size() == 1 ? one : many, joined(*names));
        return std::format("sta_show_spice_correlation {}\n{} deck{}{}, times in {}\nsta {}, {}\n\n", util::join_tcl_list({args.begin(), args.end()}), decks->size(),
                           decks->size() == 1 ? "" : "s", of, how.unit, version, date) +
               spice_correlation(*decks, *results, how);
    }
}
