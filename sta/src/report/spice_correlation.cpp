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
#include <set>

namespace sta::report
{
    using spice::ListedDeck;
    using spice::Quantity;
    using spice::SpiceResult;

    namespace
    {
        constexpr Quantity::Kind kinds[] = {Quantity::Kind::delay, Quantity::Kind::slew, Quantity::Kind::arrival, Quantity::Kind::margin};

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
            }
            return "";
        }

        const char *edge(bool rise) { return rise ? "rise" : "fall"; }
        std::string pins(const Quantity &q)
        {
            const std::string to = std::format("{} {}", q.to, edge(q.to_rise));
            return q.kind == Quantity::Kind::slew ? to : std::format("{} {} to {}", q.from, edge(q.from_rise), to);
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
        return r.relative_error() ? std::max(time, relative * std::abs(*r.value)) : time;
    }

    CorrelationSummary summarize(std::span<const SpiceResult> results, Quantity::Kind kind, const CorrelationLimits &limits)
    {
        CorrelationSummary out;
        std::vector<double> errors, fractions;
        for (const SpiceResult &r : results)
        {
            if (r.quantity.kind != kind)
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

    std::string spice_correlation(std::span<const ListedDeck> decks, std::span<const SpiceResult> results, const CorrelationView &view)
    {
        const auto time = [&](double seconds) { return number(seconds / view.time, view.digits); };
        const auto percent = [](double fraction) { return number(100 * fraction, 1); };
        std::string out = std::format("An error is STA's value less SPICE's. Outside: off by more than {} % of SPICE's value and more than {} {}.\n\n", percent(view.limits.relative),
                                      time(view.limits.time), view.unit);

        Table summary({{.title = "Measured", .number = true}, {.title = "Failed", .number = true}, {.title = "Outside", .number = true}, {.title = "Mean", .number = true},
                       {.title = "Spread", .number = true}, {.title = "Largest", .number = true}, {.title = "Mean %", .number = true}, {.title = "Spread %", .number = true},
                       {.title = "Largest %", .number = true}, {.title = "Error of"}});
        summary.section("Summary");
        for (const Quantity::Kind kind : kinds)
        {
            const CorrelationSummary s = summarize(results, kind, view.limits);
            if (!s.measured && !s.failed)
                continue;
            std::vector<std::string> cells{std::to_string(s.measured), std::to_string(s.failed), std::to_string(s.outside)};
            for (const double x : {s.mean, s.spread, s.largest})
                cells.push_back(s.measured ? time(x) : "-");
            for (const double x : {s.mean_fraction, s.spread_fraction, s.largest_fraction})
                cells.push_back(s.fractions ? percent(x) : "-");
            cells.push_back(title(kind));
            summary.row(std::move(cells));
        }
        out += summary.text();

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
            Table table(std::move(columns));
            table.section("Largest differences");
            for (const SpiceResult *r : order)
            {
                std::vector<std::string> cells{time(*r->error()), r->relative_error() ? percent(*r->relative_error()) : "-", time(r->quantity.value), time(*r->value)};
                if (slacks)
                    cells.push_back(r->slack ? time(*r->slack) : "");
                cells.insert(cells.end(), {beyond(*r) > 1 ? "outside" : "", r->quantity.name, r->deck, pins(r->quantity)});
                table.row(std::move(cells));
            }
            out += table.text();
            if (slacks)
                out += "Slack: the path's, with SPICE's setup or hold time in place of the library's.\n\n";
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

    std::string spice_correlation_csv(std::span<const SpiceResult> results)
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
        std::string out = "deck,measure,quantity,from,from_edge,to,to_edge,sta,spice,error,relative_error,slack,message\n";
        for (const SpiceResult &r : results)
        {
            const Quantity &q = r.quantity;
            out += std::format("{},{},{},{},{},{},{},{},{},{},{},{},{}\n", quoted(r.deck), quoted(q.name), spice::to_string(q.kind), quoted(q.from), edge(q.from_rise), quoted(q.to),
                               edge(q.to_rise), spice::number(q.value), some(r.value), some(r.error()), some(r.relative_error()), some(r.slack), quoted(r.message));
        }
        return out;
    }

    Result<std::string> show_spice_correlation(const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const auto parsed = parse(spec(), "sta_show_spice_correlation", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        util::UserUnits units;
        units.set_scale(util::Quantity::time, model::shown_unit(util::Quantity::time, le::StaModeData{}, view.user_units()));
        CorrelationView how;
        how.time = units.scale(util::Quantity::time);
        how.unit = units.name(util::Quantity::time);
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
            file << spice_correlation_csv(*results);
            file.close();
            if (!file)
                return fail("STA-SPC-014", std::format("can't write {}", parsed->text("-csv")));
        }
        std::vector<std::string> scenarios;
        for (const ListedDeck &d : *decks)
            if (std::ranges::find(scenarios, d.scenario) == scenarios.end())
                scenarios.push_back(d.scenario);
        return std::format("sta_show_spice_correlation {}\n{} deck{}, scenario{} {}, times in {}\nsta {}, {}\n\n", util::join_tcl_list({args.begin(), args.end()}), decks->size(),
                           decks->size() == 1 ? "" : "s", scenarios.size() == 1 ? "" : "s", joined(scenarios), how.unit, version, date) +
               spice_correlation(*decks, *results, how);
    }
}
