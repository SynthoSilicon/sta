#include "results/report_tables.hpp"

#include "model/analysis.hpp"
#include "report/common.hpp"
#include "report/table.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <optional>
#include <string_view>
#include <utility>

namespace sta::results
{
    namespace
    {
        const sdc::ArgSpec &spec()
        {
            static const sdc::ArgSpec out = []
            {
                sdc::ArgSpec s;
                s.positionals.push_back({.name = "snapshot"});
                return s;
            }();
            return out;
        }

        // CLOCK_GATING_SETUP as "clock gating setup".
        std::string words(std::string_view name)
        {
            std::string out(name);
            std::ranges::transform(out, out.begin(), [](unsigned char c) { return c == '_' ? ' ' : static_cast<char>(std::tolower(c)); });
            return out;
        }

        le::StaSnapshotId newest(const le::Root &root)
        {
            le::StaSnapshotId out;
            root.for_each_sta_snapshot_id(
                [&](le::StaSnapshotId id)
                {
                    if (!out.valid() || root.get_sta_snapshot(id)->number > root.get_sta_snapshot(out)->number)
                        out = id;
                });
            return out;
        }

        class Tables
        {
        public:
            Tables(const le::Root &root, const le::UserUnits &units, int digits) : root_(root), digits_(digits), scale_(*units.scale(le::PropertyValue::Unit::TIME))
            {
                unit_ = le::format_user_unit(*le::find_user_unit_quantity("time"), scale_);
            }

            le::ReportTableData summary(le::StaSnapshotId id) const
            {
                le::ReportTableData out = table("sta_summary", "Each path group's slack", id,
                                                {text("scenario"), text("group"), text("check"), time("worst slack"), time("total negative slack"), count("failing"), count("endpoints")});
                for (const le::StaSummaryId s : root_.get_sta_snapshot_summaries(id))
                {
                    const le::StaSummaryData &d = *root_.get_sta_summary(s);
                    out.rows.push_back({.status = d.failing_endpoints ? "fail" : "pass",
                                        .cells = {scenario(d.scenario), d.group, words(le::to_string(d.check)), shown(d.worst_slack), shown(d.total_negative_slack),
                                                  std::to_string(d.failing_endpoints), std::to_string(d.endpoints)}});
                }
                return out;
            }
            le::ReportTableData failures(le::StaSnapshotId id) const
            {
                le::ReportTableData out = table("sta_failures", std::format("What fails, at most {} of each check and scenario", root_.get_sta_snapshot(id)->max_violations), id,
                                                {text("scenario"), text("check"), real("slack"), real("actual"), real("limit"), text("unit"), text("where"), text("net")});
                for (const le::StaViolationId v : root_.get_sta_snapshot_violations(id))
                {
                    const le::StaViolationData &d = *root_.get_sta_violation(v);
                    const auto number = [&](std::optional<double> x) { return x ? report::number(*x, digits_) : std::string(); };
                    out.rows.push_back({.status = "fail",
                                        .cells = {scenario(d.scenario), words(le::to_string(d.kind)), number(d.slack), number(d.actual), number(d.limit), d.unit, d.name, d.net_name}});
                }
                return out;
            }
            le::ReportTableData paths(le::StaSnapshotId id) const
            {
                le::ReportTableData out = table("sta_paths", "The worst paths", id,
                                                {text("scenario"), text("group"), text("check"), time("slack"), text("start clock"), text("end clock"), text("start"), text("end")});
                for (const le::StaPathId p : root_.get_sta_snapshot_paths(id))
                {
                    const le::StaPathData &d = *root_.get_sta_path(p);
                    out.rows.push_back({.status = d.slack < 0 ? "fail" : "pass",
                                        .cells = {scenario(d.scenario), d.group, words(le::to_string(d.check_kind)), shown(d.slack), d.start_clock, d.end_clock, d.start, d.end}});
                }
                return out;
            }

        private:
            const le::Root &root_;
            int digits_;
            double scale_;
            std::string unit_;

            static le::ReportColumn text(const char *name) { return {.name = name, .type = le::ReportColumnType::STRING, .units = {}}; }
            static le::ReportColumn count(const char *name) { return {.name = name, .type = le::ReportColumnType::INTEGER, .units = {}}; }
            static le::ReportColumn real(const char *name) { return {.name = name, .type = le::ReportColumnType::REAL, .units = {}}; }
            le::ReportColumn time(const char *name) const { return {.name = name, .type = le::ReportColumnType::REAL, .units = unit_}; }

            std::string shown(double seconds) const { return report::number(seconds / scale_, digits_); }
            // Of a stored result, whose scenario may be gone since.
            std::string scenario(le::StaScenarioId id) const
            {
                const le::StaScenarioData *data = root_.get_sta_scenario(id);
                return data ? data->name : "";
            }
            le::ReportTableData table(const char *name, const std::string &what, le::StaSnapshotId id, std::vector<le::ReportColumn> columns) const
            {
                const le::StaSnapshotData &s = *root_.get_sta_snapshot(id);
                return {.name = name, .description = std::format("{}: {}, by {}", what, s.name, s.command), .source = report_source, .columns = std::move(columns), .rows = {}};
            }
        };
    }

    Result<std::vector<le::ReportTableId>> write_report_tables(le::ext::ExtensionContext &ctx, std::span<const std::string> args)
    {
        const auto parsed = report::parse(spec(), "sta_write_report_tables", args);
        if (!parsed)
            return std::unexpected(parsed.error());
        le::ext::WriteView view = ctx.write("sta_write_report_tables");
        const auto refused = [&](const char *id, std::string text)
        {
            view.fail();
            return fail(id, std::move(text));
        };
        const le::Root &root = view.root();
        le::StaSnapshotId snapshot;
        if (parsed->has("snapshot"))
        {
            const auto named = view.resolve_token(parsed->text("snapshot"));
            const le::StaSnapshotId *id = named ? std::get_if<le::StaSnapshotId>(&*named) : nullptr;
            if (!id)
                return refused("STA-RPT-003", std::format("sta_write_report_tables: {} is no snapshot", parsed->text("snapshot")));
            snapshot = *id;
        }
        else if (snapshot = newest(root); !snapshot.valid())
            return refused("STA-RPT-008", "sta_write_report_tables: there is no snapshot to write; sta_run makes one");

        const Tables tables(root, view.user_units(), model::options(root).report_significant_digits + 3);
        std::vector<le::ReportTableData> made{tables.summary(snapshot), tables.failures(snapshot), tables.paths(snapshot)};
        if (const auto gone = view.delete_report_tables(report_source); !gone)
            return refused("STA-RPT-009", "sta_write_report_tables: " + gone.error());
        std::vector<le::ReportTableId> out;
        for (le::ReportTableData &table : made)
        {
            const std::string name = table.name;
            const auto id = view.create_report_table(std::move(table));
            if (!id)
                return refused("STA-RPT-009", std::format("sta_write_report_tables: table {}: {}", name, id.error()));
            out.push_back(*id);
        }
        return out;
    }
}
