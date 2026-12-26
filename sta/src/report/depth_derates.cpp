#include "report/depth_derates.hpp"

#include "report/common.hpp"
#include "report/table.hpp"
#include "search/derates.hpp"
#include "util/match.hpp"

#include <algorithm>
#include <format>
#include <vector>

namespace sta::report
{
    namespace
    {
        using namespace delaycalc;
        using netlist::Index;
        using search::DerateSource;
        using search::Derates;
        using search::PathUse;

        const sdc::ArgSpec &spec()
        {
            using T = sdc::ArgType;
            static const sdc::ArgSpec out = []
            {
                sdc::ArgSpec s;
                for (const char *flag : {"-cells", "-scenarios"})
                    s.flags.push_back({.name = flag, .type = T::list});
                for (const char *flag : {"-count", "-digits"})
                    s.flags.push_back({.name = flag, .type = T::integer});
                return s;
            }();
            return out;
        }

        // A cell as one part of paths.
        struct Row
        {
            Index cell;
            PathUse use;
            double spread; // the largest late factor less the smallest early one
        };

        std::string sources(const Derates &derates, const Row &row)
        {
            std::string out;
            for (const auto &[source, name] : {std::pair(DerateSource::corner, "corner"), {DerateSource::library, "library"}, {DerateSource::plain, "plain"}})
                for (int k = 0; k < 4; ++k)
                    if (derates.source(row.cell, k / 2, k % 2, row.use) == source)
                    {
                        out += (out.empty() ? "" : ", ") + std::string(name);
                        break;
                    }
            return out;
        }
    }

    Result<std::string> depth_derates(Engine &engine, const le::ext::ReadView &view, std::span<const std::string> args, const std::string &date)
    {
        const le::Root &root = view.root();
        const auto parsed = parse(spec(), "sta_depth_derates", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        const auto most = count(*parsed, "-count", 10);
        if (!most)
            return std::unexpected(most.error());
        const le::StaAnalysisData options = model::options(root);
        const auto decimals = digits(*parsed, options);
        if (!decimals)
            return std::unexpected(decimals.error());
        const std::vector<std::string> patterns = parsed->has("-cells") ? parsed->list("-cells") : std::vector<std::string>{};
        if (parsed->has("-cells") && patterns.empty())
            return fail("STA-RPT-001", "-cells is empty: expected names of cells");
        const auto ids = report::scenarios(root, *parsed);
        if (!ids)
            return std::unexpected(ids.error());
        if (!options.aocv_enabled)
            return fail("STA-RPT-010", "there are no depth derates: the option aocv_enabled is off");

        std::vector<std::string> names;
        std::string tables;
        for (const le::StaScenarioId id : *ids)
        {
            const std::string &name = root.get_sta_scenario(id)->name;
            const auto slacks = engine.slacks(view, id);
            if (!slacks)
                return fail(slacks.error().id, std::format("scenario {}: {}", name, slacks.error().text));
            names.push_back(name);
            const Derates &derates = (*slacks)->arrivals().clocks().derates();
            const netlist::FlatNetlist &n = (*slacks)->arrivals().graph().netlist();
            std::vector<Row> rows;
            for (Index i = 0; i < n.instances().size(); ++i)
            {
                if (!derates.used(i, PathUse::clock) && !derates.used(i, PathUse::data))
                    continue;
                if (!patterns.empty() && !std::ranges::any_of(patterns, [&](const std::string &p) { return util::glob_match(p, n.instances()[i].name); }))
                    continue;
                for (const PathUse use : {PathUse::clock, PathUse::data})
                    if (derates.used(i, use))
                        rows.push_back({i, use, std::max(derates.cell_factor(i, late, rise, use), derates.cell_factor(i, late, fall, use)) -
                                                    std::min(derates.cell_factor(i, early, rise, use), derates.cell_factor(i, early, fall, use))});
            }
            const std::size_t shown = std::min(rows.size(), *most);
            std::ranges::partial_sort(rows, rows.begin() + static_cast<std::ptrdiff_t>(shown),
                                      [](const Row &a, const Row &b) { return a.spread != b.spread ? a.spread > b.spread : std::pair(a.cell, a.use) < std::pair(b.cell, b.use); });
            Table table({{.title = "Depth", .number = true, .min_width = 6}, {.title = "Distance", .number = true}, {.title = "Early rise", .number = true}, {.title = "Early fall", .number = true},
                         {.title = "Late rise", .number = true}, {.title = "Late fall", .number = true}, {.title = "Part"}, {.title = "Derates from"}, {.title = "Cell"}});
            table.section(name + (rows.empty() ? ": no path goes through such a cell" : ""));
            for (const Row &row : std::span(rows).first(shown))
            {
                const search::Extent extent = derates.extent(row.cell, row.use);
                std::vector<std::string> cells{number(extent.depth, 1), number(extent.distance * 1e6, 1)};
                for (const int mm : {early, late})
                    for (const int rf : {rise, fall})
                        cells.push_back(number(derates.cell_factor(row.cell, mm, rf, row.use), *decimals));
                cells.push_back(row.use == PathUse::clock ? "clock" : "data");
                cells.push_back(sources(derates, row));
                cells.push_back(n.instances()[row.cell].name);
                table.row(std::move(cells));
            }
            tables += table.text();
            if (shown < rows.size())
                tables += std::format("{} more; -count shows more of them\n\n", rows.size() - shown);
        }
        return header("sta_depth_derates", args, engine.linked_netlist()->top_name(), names, "distances in um", date) + "\n" + tables;
    }
}
