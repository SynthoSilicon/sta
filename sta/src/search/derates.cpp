#include "search/derates.hpp"

#include <algorithm>
#include <format>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>

namespace sta::search
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::fall;
        using delaycalc::late;
        using delaycalc::rise;
        using netlist::Index;

        constexpr double unset = std::numeric_limits<double>::quiet_NaN();
        bool is_set(double v) { return v == v; }

        enum Kind
        {
            cell,
            net,
            check,
            crosstalk, // the nets' deltas
            // Statistical timing's own, which multiply the ones above.
            cell_guardband,
            check_guardband,
            cell_deviation,
            check_deviation,
            // Depth derates' own, on the plain settings and on the tables.
            cell_depth_guardband,
            net_depth_guardband,
            kinds,
        };

        // The settings that count for an object: each case's closest base, and
        // the sum of its increments.
        struct Layer
        {
            double base[kinds][2][2][2], increment[kinds][2][2][2]; // [Kind][early/late][transition][PathUse]
            Layer()
            {
                std::ranges::fill(std::span(&base[0][0][0][0], kinds * 8), unset);
                std::ranges::fill(std::span(&increment[0][0][0][0], kinds * 8), 0.0);
            }
            double of(Kind k, int mm, int rf, int use) const
            {
                const double b = base[k][mm][rf][use];
                return is_set(b) ? b : 1.0;
            }
            double total(Kind k, int mm, int rf, int use) const { return of(k, mm, rf, use) + increment[k][mm][rf][use]; }
        };

        // Whether some leaf has a table by distance for statistical timing.
        bool has_distance_tables(const graph::CornerBinding &binding)
        {
            return std::ranges::any_of(binding.cells, [](const le::liberty::CompiledCell *cell) { return cell && cell->ocv_derate_distance >= 0; });
        }

        bool any_kind(const le::StaDerateData &d) { return d.cell_delay || d.net_delay || d.cell_check; }

        bool statistical(const le::StaDerateData &d) { return d.pocvm_guardband || d.pocvm_coefficient_scale_factor; }

        // Puts a derate over what `layer` has, for early or late analysis only.
        void apply(const le::StaDerateData &d, int mm, Layer &layer)
        {
            if (d.early_late != le::StaEarlyLate::BOTH && (d.early_late == le::StaEarlyLate::LATE) != (mm == late))
                return;
            // Neither -static nor -dynamic: both.
            const bool still = d.static_delay || !d.dynamic_delay, moving = d.dynamic_delay || !d.static_delay, nets = d.net_delay || !any_kind(d);
            const bool cells = d.cell_delay || !any_kind(d), plain = !statistical(d) && !d.aocvm_guardband;
            const bool wanted[kinds] = {plain && still && cells, plain && still && nets, plain && still && d.cell_check, plain && moving && nets,
                                        d.pocvm_guardband && cells, d.pocvm_guardband && d.cell_check,
                                        d.pocvm_coefficient_scale_factor && cells, d.pocvm_coefficient_scale_factor && d.cell_check,
                                        d.aocvm_guardband && cells, d.aocvm_guardband && nets};
            for (int k = 0; k < kinds; ++k)
                for (int rf : {rise, fall})
                    for (int use : {0, 1})
                    {
                        if (!wanted[k] || (d.rf != le::StaRiseFall::BOTH && (d.rf == le::StaRiseFall::RISE) != (rf == rise)) ||
                            (d.clock != d.data && d.clock != (use == static_cast<int>(PathUse::clock))))
                            continue;
                        if (d.increment)
                            layer.increment[k][mm][rf][use] += d.value;
                        else
                            layer.base[k][mm][rf][use] = d.value;
                    }
        }
    }

    const Derates::Factors &Derates::factors(graph::EdgeId e) const
    {
        const graph::Edge &edge = graph_->edges()[e];
        const netlist::FlatPin &pin = graph_->netlist().pins()[graph_->vertices()[edge.to].pin];
        const std::uint32_t set = edge.kind == graph::EdgeKind::cell ? cells_[pin.instance] : nets_[pin.net];
        return sets_[set];
    }

    std::span<const double, 8> Derates::arcs(bool net, Index i) const
    {
        if (!net && !own_cells_.empty())
            return own_cells_[i];
        if (net && !own_nets_.empty())
            return own_nets_[i];
        return std::span<const double, 8>(&sets_[net ? nets_[i] : cells_[i]].arc[0][0][0], 8);
    }

    double Derates::arc_factor(graph::EdgeId e, int mm, int rf, PathUse use) const
    {
        const graph::Edge &edge = graph_->edges()[e];
        const netlist::FlatPin &pin = graph_->netlist().pins()[graph_->vertices()[edge.to].pin];
        const bool net = edge.kind == graph::EdgeKind::net;
        return arcs(net, net ? pin.net : pin.instance)[static_cast<std::size_t>(4 * mm + 2 * rf + static_cast<int>(use))];
    }

    double Derates::derated(double delay, double crosstalk, graph::EdgeId e, int mm, int rf, PathUse use, double still) const
    {
        const double moving = factors(e).crosstalk[mm][rf][static_cast<int>(use)];
        if (still != moving && crosstalk != 0)
            return (delay - crosstalk) * still + crosstalk * moving;
        return delay * still;
    }

    double Derates::derated(const delaycalc::DelayCalc &delays, double delay, graph::EdgeId e, int mm, int rf, PathUse use) const
    {
        const delaycalc::CrosstalkDelta *noise = graph_->edges()[e].kind == graph::EdgeKind::net ? delays.crosstalk(e) : nullptr;
        return derated(delay, noise ? noise->delay[mm][rf] : 0.0, e, mm, rf, use, arc_factor(e, mm, rf, use));
    }

    Spread Derates::varied(const delaycalc::Variation &v, graph::EdgeId e, int mm, int rf, PathUse use) const
    {
        double factor = plain_ ? 1.0 : factors(e).sigma[mm][rf][static_cast<int>(use)];
        if (const graph::Edge &edge = graph_->edges()[e]; by_distance_ && edge.kind == graph::EdgeKind::cell)
            factor *= distance_factor(graph_->netlist().pins()[graph_->vertices()[edge.to].pin].instance, mm, rf, use);
        const double sigma = v.sigma * factor;
        return spread_of({.sigma = sigma, .third = v.third * factor * factor * factor}, mm);
    }

    double Derates::factor_at(graph::EdgeId e, int mm, int rf, PathUse use, const DepthTables::Choice &choice, const Extent &extent) const
    {
        const graph::Edge &edge = graph_->edges()[e];
        const netlist::FlatPin &pin = graph_->netlist().pins()[graph_->vertices()[edge.to].pin];
        const Parts &parts = parts_[edge.kind == graph::EdgeKind::cell ? cells_[pin.instance] : nets_[pin.net]];
        const int u = static_cast<int>(use);
        return parts.factor(4 * mm + 2 * rf + u, choice.factor(mm, rf, u, extent));
    }

    bool Derates::same_parts(const Derates &other, const graph::GraphChanges &changes) const
    {
        std::pair<std::uint32_t, std::uint32_t> last{graph::none, graph::none};
        const auto same = [&](const std::vector<std::uint32_t> &a, const std::vector<std::uint32_t> &b, std::size_t kept, std::span<const Index> gone)
        {
            for (std::size_t i = 0; i < std::min({a.size(), b.size(), kept}); ++i)
                if (const std::pair sets{a[i], b[i]}; sets != last && !std::ranges::binary_search(gone, static_cast<Index>(i)))
                {
                    if (!(parts_[sets.first] == other.parts_[sets.second]))
                        return false;
                    last = sets;
                }
            return true;
        };
        if (!extents_ || !other.extents_)
            return extents_ == other.extents_;
        return extents_->unit == other.extents_->unit && extents_->default_distance == other.extents_->default_distance &&
               graph::GraphChanges::same(extents_->places, other.extents_->places, changes.instances, changes.gone_instances) &&
               (!by_depth_ || (tables_ == other.tables_ && same(cells_, other.cells_, changes.instances, changes.gone_instances) && same(nets_, other.nets_, changes.nets, {})));
    }

    bool Derates::same_as(const Derates &other, const graph::GraphChanges &changes) const
    {
        const auto edges = changed_edges(other, changes);
        if (!edges || !edges->empty())
            return false;
        // (A leaf without arcs can have another depth or distance too: for reports.)
        if (!extents_ || !other.extents_)
            return extents_ == other.extents_ && notes_ == other.notes_;
        for (int use : {0, 1})
            if (!graph::GraphChanges::same(extents_->cells[use], other.extents_->cells[use], changes.instances, changes.gone_instances))
                return false;
        // (What single paths' own factors come from can be other where these are the same, and so can what
        // rebound() goes by: a derate on a library cell that no cell is of yet.)
        return named_library_cells_ == other.named_library_cells_ && same_parts(other, changes) && notes_ == other.notes_ &&
               graph::GraphChanges::same(sources_, other.sources_, changes.instances, changes.gone_instances) &&
               graph::GraphChanges::same(extents_->used, other.extents_->used, changes.instances, changes.gone_instances);
    }

    std::optional<std::vector<graph::EdgeId>> Derates::changed_edges(const Derates &before, const graph::GraphChanges &changes) const
    {
        if (sigmas_ != before.sigmas_ || plain_ != before.plain_ || by_library_cell_ != before.by_library_cell_ || unsupported_ != before.unsupported_ ||
            by_depth_ != before.by_depth_ || no_tables_ != before.no_tables_ || by_distance_ != before.by_distance_)
            return std::nullopt;
        // All but the arcs' own factors. (The sets may be numbered otherwise.)
        const auto rest = [](Factors f)
        {
            std::ranges::fill(std::span(&f.arc[0][0][0], 8), 0.0);
            return f;
        };
        std::vector<graph::EdgeId> out;
        const auto into = [&](graph::VertexId v, graph::EdgeKind kind)
        {
            graph_->for_each_in(v,
                                [&](graph::EdgeId e)
                                {
                                    if (e < changes.edges && graph_->edges()[e].kind == kind)
                                        out.push_back(e);
                                });
        };
        const netlist::FlatNetlist &n = graph_->netlist();
        // (Comparing numbers instead of sets is most of the time saved here.)
        const bool same_sets = sets_ == before.sets_;
        for (const bool net : {false, true})
        {
            const std::vector<std::uint32_t> &now = net ? nets_ : cells_, &then = net ? before.nets_ : before.cells_;
            const std::size_t kept = net ? changes.nets : changes.instances, a = std::min(now.size(), kept), b = std::min(then.size(), kept);
            if (a != b)
                return std::nullopt;
            for (Index i = 0; i < a; ++i)
            {
                if (!net && std::ranges::binary_search(changes.gone_instances, i))
                    continue;
                if (!same_sets || now[i] != then[i])
                    if (const Factors &x = sets_[now[i]], &y = before.sets_[then[i]]; !(x == y) && !(rest(x) == rest(y)))
                        return std::nullopt;
                if (std::ranges::equal(arcs(net, i), before.arcs(net, i)) && (net || !by_distance_ || by_distance_factors_[i] == before.by_distance_factors_[i]))
                    continue;
                if (net)
                    for (const Index pin : n.nets()[i].pins)
                    {
                        if (n.pins()[pin].loads())
                            into(graph_->vertex(pin, false), graph::EdgeKind::net);
                    }
                else
                    for (Index pin = n.instances()[i].first_pin; pin < n.instances()[i].first_pin + n.instances()[i].pin_count; ++pin)
                        if (n.pins()[pin].drives())
                            into(graph_->vertex(pin, true), graph::EdgeKind::cell);
            }
        }
        return out;
    }

    double Derates::crosstalk(const delaycalc::DelayCalc &delays, graph::EdgeId e, int mm, int rf, PathUse use) const
    {
        const delaycalc::CrosstalkDelta *noise = graph_->edges()[e].kind == graph::EdgeKind::net ? delays.crosstalk(e) : nullptr;
        return !noise ? 0.0 : crosstalk(noise->delay[mm][rf], e, mm, rf, use);
    }

    double Derates::crosstalk(double delay, graph::EdgeId e, int mm, int rf, PathUse use) const
    {
        return delay * (plain_ ? 1.0 : factors(e).crosstalk[mm][rf][static_cast<int>(use)]);
    }

    class DerateBuilder
    {
    public:
        DerateBuilder(const le::Root &root, const std::shared_ptr<const graph::CornerBinding> (&binding)[2], util::MessageLog *messages, Derates &out)
            : root_(root), binding_(binding), messages_(messages), out_(out), n_(out.graph_->netlist())
        {
        }

        void run(const sdc::CompiledSdc &sdc)
        {
            for (const sdc::CompiledConstraint *c : sdc.of(le::ChangeKlass::StaDerate))
                if (const auto *d = root_.get_sta_derate(le::StaDerateId{c->index, c->generation}))
                    read(*c, *d);
            if (!out_.unsupported_.empty() || (!any_ && !out_.by_depth_ && !out_.by_distance_))
                return;
            out_.plain_ = false;
            hier_layers_.assign(n_.hier_instances().size(), graph::none);
            Layer top;
            put(top, design_);
            layers_.push_back(top);

            out_.cells_.resize(n_.instances().size());
            for (Index i = 0; i < n_.instances().size(); ++i)
            {
                if (n_.instances()[i].deleted())
                    continue; // nothing reads its factors
                const auto own = cells_.find(i);
                const Key key{layer_of(n_.instances()[i].hier_parent), library_list(i, early), library_list(i, late), own == cells_.end() ? nullptr : &own->second};
                out_.cells_[i] = set(key, cell, [&] { return n_.instances()[i].name; });
            }
            out_.nets_.resize(n_.nets().size());
            for (Index i = 0; i < n_.nets().size(); ++i)
            {
                const auto own = nets_.find(i);
                const Key key{layer_of(n_.nets()[i].hier), nullptr, nullptr, own == nets_.end() ? nullptr : &own->second};
                out_.nets_[i] = set(key, net, [&] { return n_.nets()[i].name; });
            }
            if (non_positive_)
                refuse(std::format("set_timing_derate -increment (the derates of {} object(s) add up to 0 or less, first {})", non_positive_, first_non_positive_));
        }

        // Depth derates, once run() has settled the plain ones.
        void run_depth(const le::Root &root, const DepthOptions &options, const ClockNetwork &network, util::Executor *executor)
        {
            if (!out_.unsupported_.empty())
                return;
            out_.tables_ = options.tables;
            DepthTables tables(out_.tables_);
            const DepthTables::Choice of_nets = tables.net();
            const bool nets = of_nets.any();
            out_.extents_ = std::make_shared<const PathExtents>(path_extents(root, {network, {binding_[early].get(), binding_[late].get()}, options.default_distance, nets}, executor));

            const std::size_t count = n_.instances().size();
            std::vector<const DepthTables::Choice *> choices(count);
            std::size_t without = 0;
            Index first = netlist::none;
            bool distance = nets && of_nets.distance;
            out_.sources_.assign(count, 0);
            for (Index i = 0; i < count; ++i)
            {
                const auto &[choice, sources] = tables.cell({binding_[early]->cells[i], binding_[early]->libraries[i]}, {binding_[late]->cells[i], binding_[late]->libraries[i]});
                choices[i] = &choice;
                out_.sources_[i] = sources;
                if (choices[i]->any())
                    distance |= choices[i]->distance;
                else if (!n_.instances()[i].deleted() && without++ == 0)
                    first = i;
            }
            const std::size_t cells = n_.live_instances();
            out_.no_tables_ = !nets && without == cells;
            const auto fill = [&](std::vector<Derates::Own> &own, const std::vector<std::uint32_t> &sets, const std::vector<Extent> (&extents)[2], const auto &choice)
            {
                own.resize(sets.size());
                const auto body = [&](std::size_t begin, std::size_t end)
                {
                    for (std::size_t i = begin; i < end; ++i)
                    {
                        const Derates::Parts &parts = out_.parts_[sets[i]];
                        for (int k = 0; k < 8; ++k)
                            own[i][static_cast<std::size_t>(k)] =
                                parts.factor(k, choice(i).factor(k / 4, k / 2 % 2, k % 2, extents[k % 2][i]));
                    }
                };
                if (executor)
                    executor->parallel_for(own.size(), 1024, body);
                else
                    body(0, own.size());
            };
            fill(out_.own_cells_, out_.cells_, out_.extents_->cells, [&](std::size_t i) -> const DepthTables::Choice & { return *choices[i]; });
            if (nets)
                fill(out_.own_nets_, out_.nets_, out_.extents_->nets, [&](std::size_t) -> const DepthTables::Choice & { return of_nets; });
            non_positive_ = 0;
            const auto check = [&](const std::vector<Derates::Own> &own, const auto &name)
            {
                for (Index i = 0; i < own.size(); ++i)
                    if (!std::ranges::all_of(own[i], [](double f) { return f > 0; }) && non_positive_++ == 0)
                        first_non_positive_ = name(i);
            };
            check(out_.own_cells_, [&](Index i) { return n_.instances()[i].name; });
            check(out_.own_nets_, [&](Index i) { return n_.nets()[i].name; });
            if (non_positive_)
                refuse(std::format("depth derates (those of {} object(s) come to 0 or less, first {})", non_positive_, first_non_positive_));

            if (without && !out_.no_tables_)
                out_.notes_.emplace_back("STA-VAR-009", std::format("{} of {} cells have no depth derate table (first {}): plain derates count for them", without, cells,
                                                                     n_.instances()[first].name));
            if (const auto unmatched = tables.unmatched(options.libraries); !unmatched.empty())
                out_.notes_.emplace_back("STA-VAR-010", std::format("{} name(s) in the corner's depth derates match no library cell (first {})", unmatched.size(), unmatched.front()));
            if (distance && out_.extents_->unplaced)
                out_.notes_.emplace_back("STA-VAR-011", std::format("{} cell(s) have no location (first {}): depth derates take the distance of the cells that have one, "
                                                                     "and where none has the option aocv_default_distance",
                                                                     out_.extents_->unplaced, n_.instances()[out_.extents_->first_unplaced].name));
        }

        bool any_by_distance() const
        {
            return has_distance_tables(*binding_[early]) || has_distance_tables(*binding_[late]);
        }

        // Those tables, once run() has settled the plain derates.
        void run_distance(const le::Root &root, const DepthOptions &options, const ClockNetwork &network, util::Executor *executor)
        {
            // (Clock arrivals are worked out all the same, as without them.)
            if (!out_.unsupported_.empty())
            {
                out_.by_distance_ = false;
                return;
            }
            out_.extents_ = std::make_shared<const PathExtents>(path_extents(root, {network, {binding_[early].get(), binding_[late].get()}, options.default_distance, false}, executor));
            const std::size_t count = n_.instances().size();
            DepthTables tables(out_.tables_);
            out_.by_distance_factors_.resize(count);
            out_.own_cells_.resize(count);
            for (Index i = 0; i < count; ++i)
            {
                const auto &choice = tables.cell({binding_[early]->cells[i], binding_[early]->libraries[i]}, {binding_[late]->cells[i], binding_[late]->libraries[i]}).first;
                std::tie(out_.by_distance_factors_[i], out_.own_cells_[i]) = out_.with_distance(choice, i);
                if (!std::ranges::all_of(out_.own_cells_[i], [](double f) { return f > 0; }) && non_positive_++ == 0)
                    first_non_positive_ = n_.instances()[i].name;
            }
            if (non_positive_)
                refuse(std::format("the libraries' derates by distance (those of {} object(s) come to 0 or less, first {})", non_positive_, first_non_positive_));
            if (out_.extents_->unplaced)
                out_.notes_.emplace_back("STA-VAR-011", std::format("{} cell(s) have no location (first {}): the libraries' derates by distance take the distance of the cells that have "
                                                                     "one, and where none has the option aocv_default_distance",
                                                                     out_.extents_->unplaced, n_.instances()[out_.extents_->first_unplaced].name));
        }

    private:
        // Derates in the order they were set.
        using List = std::vector<const le::StaDerateData *>;
        // What settles an object's factors: its block's layer, its library
        // cell's derates early and late, and its own.
        using Key = std::tuple<std::uint32_t, const List *, const List *, const List *>;

        const le::Root &root_;
        const std::shared_ptr<const graph::CornerBinding> (&binding_)[2];
        util::MessageLog *messages_;
        Derates &out_;
        const netlist::FlatNetlist &n_;

        bool any_ = false;
        List design_;
        std::unordered_map<Index, List> blocks_, cells_, nets_;
        // By LIB/CELL, and by CELL whichever library it was named in.
        std::unordered_map<std::string, List> lib_cells_, cell_names_;
        std::unordered_map<const le::liberty::CompiledCell *, const List *> library_lists_;
        std::vector<Layer> layers_;
        std::vector<std::uint32_t> hier_layers_;
        std::map<Key, std::uint32_t> known_[2]; // cells', nets'
        std::size_t non_positive_ = 0;
        std::string first_non_positive_;

        void refuse(const std::string &what) { out_.unsupported_ += (out_.unsupported_.empty() ? "" : ", ") + what; }

        void read(const sdc::CompiledConstraint &c, const le::StaDerateData &d)
        {
            const std::string at = d.source.empty() ? "" : std::format(" ({})", d.source);
            const std::string before = out_.unsupported_;
            for (const auto &[given, flag] : {std::pair{d.min_period, "-min_period"},
                                              {d.min_pulse_width, "-min_pulse_width"},
                                              {d.pocvm_subtract_sigma_factor_from_nominal, "-pocvm_subtract_sigma_factor_from_nominal"}})
                if (given)
                    refuse(std::format("set_timing_derate {}{}", flag, at));
            if (statistical(d))
            {
                const std::string_view flag = d.pocvm_guardband ? "-pocvm_guardband" : "-pocvm_coefficient_scale_factor";
                if (d.pocvm_guardband && d.pocvm_coefficient_scale_factor)
                    refuse(std::format("set_timing_derate -pocvm_guardband with -pocvm_coefficient_scale_factor{}: give them one at a time", at));
                else if (out_.sigmas_ == 0)
                    refuse(std::format("set_timing_derate {}{}: it is for statistical timing, and timing isn't statistical (sta_set_option statistical_timing)", flag, at));
                else if (d.net_delay || !d.nets.empty())
                    refuse(std::format("set_timing_derate {} for nets{}: only cells have variation", flag, at));
                else if (d.increment || d.static_delay || d.dynamic_delay)
                    refuse(std::format("set_timing_derate {} with {}{}", flag, d.increment ? "-increment" : d.static_delay ? "-static" : "-dynamic", at));
            }
            if (d.aocvm_guardband)
            {
                if (!out_.by_depth_)
                    refuse(std::format("set_timing_derate -aocvm_guardband{}: it is for depth derates, and aocv_enabled is off", at));
                else if (d.cell_check)
                    refuse(std::format("set_timing_derate -aocvm_guardband with -cell_check{}: checks have no depth", at));
                else if (d.increment || d.static_delay || d.dynamic_delay)
                    refuse(std::format("set_timing_derate -aocvm_guardband with {}{}", d.increment ? "-increment" : d.static_delay ? "-static" : "-dynamic", at));
            }
            if (d.cell_check && d.clock != d.data)
                refuse(std::format("set_timing_derate -cell_check with {}{}: a check is on neither path", d.clock ? "-clock" : "-data", at));
            if (!d.pins.empty())
                refuse(std::format("set_timing_derate on pins{}: name their cells or nets", at));
            if (d.net_delay && !d.cell_delay && (!c.targets.instances.empty() || !d.lib_cells.empty()))
                refuse(std::format("set_timing_derate -net_delay on cells{}: name the nets, or a hierarchical cell for those inside it", at));
            if (any_kind(d) && !d.net_delay && !d.nets.empty())
                refuse(std::format("set_timing_derate {} on nets{}", d.cell_delay ? "-cell_delay" : "-cell_check", at));
            if (out_.unsupported_ != before)
                return;

            if (c.targets.unresolved && messages_)
            {
                std::string names;
                for (std::size_t i = 0; i < d.objects.size() && i < 5; ++i)
                    names += (i ? ", " : "") + d.objects[i];
                messages_->report("STA-SRC-011", util::Severity::warning,
                                  std::format("set_timing_derate on {}{}: some of its objects are no longer in the design", names, d.objects.size() > 5 ? ", ..." : ""));
            }
            any_ = true;
            // No objects at all: the design. One whose objects are gone keeps their names.
            if (c.targets.design || (d.objects.empty() && d.cells.empty() && d.nets.empty() && d.lib_cells.empty()))
                design_.push_back(&d);
            for (Index i : c.targets.blocks_named)
                add(blocks_[i], d);
            for (Index i : c.targets.instances)
                add(cells_[i], d);
            for (Index i : c.targets.nets)
                add(nets_[i], d);
            for (const std::string &name : d.lib_cells)
            {
                out_.by_library_cell_ = out_.named_library_cells_ = true;
                add(lib_cells_[name], d);
                add(cell_names_[name.substr(name.rfind('/') + 1)], d);
            }
        }

        // An object named twice in one command counts once.
        static void add(List &list, const le::StaDerateData &d)
        {
            if (list.empty() || list.back() != &d)
                list.push_back(&d);
        }

        static void put(Layer &layer, const List &list, int mm)
        {
            for (const le::StaDerateData *d : list)
                apply(*d, mm, layer);
        }
        static void put(Layer &layer, const List &list)
        {
            for (int mm : {early, late})
                put(layer, list, mm);
        }

        // The derates of a leaf's library cell in the corner: those that name it in
        // its own library, else those that name the same cell in another (a
        // mode's corners have different libraries).
        const List *library_list(Index i, int mm)
        {
            const graph::CornerBinding &binding = *binding_[mm];
            const le::liberty::CompiledCell *bound = binding.cells[i];
            if (!bound || cell_names_.empty())
                return nullptr;
            const auto [it, added] = library_lists_.try_emplace(bound, nullptr);
            if (added)
            {
                if (const auto exact = lib_cells_.find(binding.libraries[i]->name() + "/" + bound->name); exact != lib_cells_.end())
                    it->second = &exact->second;
                else if (const auto named = cell_names_.find(bound->name); named != cell_names_.end())
                    it->second = &named->second;
            }
            return it->second;
        }

        // The design's settings, then each block's on the way down to `h`.
        std::uint32_t layer_of(Index h)
        {
            std::vector<Index> down;
            while (h != netlist::none && hier_layers_[h] == graph::none)
            {
                down.push_back(h);
                h = n_.hier_instances()[h].parent;
            }
            std::uint32_t at = h == netlist::none ? 0 : hier_layers_[h];
            for (; !down.empty(); down.pop_back())
            {
                if (const auto own = blocks_.find(down.back()); own != blocks_.end())
                {
                    Layer layer = layers_[at];
                    put(layer, own->second);
                    at = static_cast<std::uint32_t>(layers_.size());
                    layers_.push_back(layer);
                }
                hier_layers_[down.back()] = at;
            }
            return at;
        }

        template <typename Name>
        std::uint32_t set(const Key &key, Kind kind, Name name)
        {
            const auto [it, added] = known_[kind].try_emplace(key, static_cast<std::uint32_t>(out_.sets_.size()));
            if (!added)
                return it->second;
            const auto &[block, early_cell, late_cell, own] = key;
            Layer layer = layers_[block];
            if (early_cell)
                put(layer, *early_cell, early);
            if (late_cell)
                put(layer, *late_cell, late);
            if (own)
                put(layer, *own);
            Derates::Factors &out = out_.sets_.emplace_back();
            bool positive = true;
            Derates::Parts parts{};
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                {
                    for (int use : {0, 1})
                    {
                        const double guardband = kind == cell ? layer.total(cell_guardband, mm, rf, use) : 1.0;
                        out.arc[mm][rf][use] = layer.total(kind, mm, rf, use) * guardband;
                        if (out_.by_depth_)
                        {
                            const double by_depth = layer.of(kind == cell ? cell_depth_guardband : net_depth_guardband, mm, rf, use);
                            const int k = 4 * mm + 2 * rf + use;
                            parts.base[k] = layer.of(kind, mm, rf, use);
                            parts.guardband[k] = by_depth;
                            parts.increment[k] = layer.increment[kind][mm][rf][use];
                            out.arc[mm][rf][use] = parts.base[k] * by_depth + parts.increment[k];
                        }
                        // (With depth derates a leaf's factors are settled later.)
                        positive &= (out_.by_depth_ && kind == cell) || out.arc[mm][rf][use] > 0;
                        out.sigma[mm][rf][use] = kind == cell ? layer.total(cell_deviation, mm, rf, use) * guardband : 1.0;
                        out.crosstalk[mm][rf][use] = kind == net ? layer.total(crosstalk, mm, rf, use) : 1.0;
                        positive &= out.crosstalk[mm][rf][use] > 0;
                    }
                    const double guardband = kind == cell ? layer.total(check_guardband, mm, rf, 0) : 1.0;
                    out.check[mm][rf] = kind == cell ? layer.total(check, mm, rf, 0) * guardband : 1.0;
                    out.check_sigma[mm][rf] = kind == cell ? layer.total(check_deviation, mm, rf, 0) * guardband : 1.0;
                    positive &= out.check[mm][rf] > 0;
                }
            if (out_.by_depth_)
                out_.parts_.push_back(parts);
            if (!positive && non_positive_++ == 0)
                first_non_positive_ = name();
            return it->second;
        }
    };

    std::shared_ptr<const Derates> Derates::build(const le::Root &root, const sdc::CompiledSdc &sdc, std::shared_ptr<const graph::TimingGraph> graph,
                                                  const std::shared_ptr<const graph::CornerBinding> (&binding)[2], util::MessageLog *messages, double sigmas, const DepthOptions &depth,
                                                  const ClockNetwork *network, util::Executor *executor)
    {
        auto out = std::make_shared<Derates>();
        out->sigmas_ = sigmas;
        out->graph_ = std::move(graph);
        // Tables are of library cells, so the leaves' cells count.
        out->by_depth_ = depth.on;
        out->by_library_cell_ = depth.used();
        DerateBuilder builder(root, binding, messages, *out);
        out->by_distance_ = depth.statistical && builder.any_by_distance();
        builder.run(sdc);
        if (depth.on)
            builder.run_depth(root, depth, *network, executor);
        else if (out->by_distance_)
            builder.run_distance(root, depth, *network, executor);
        return out;
    }

    std::pair<Derates::Own, Derates::Own> Derates::with_distance(const DepthTables::Choice &choice, Index leaf) const
    {
        std::pair<Own, Own> out;
        const Factors &plain = sets_[cells_[leaf]];
        for (int k = 0; k < 8; ++k)
        {
            const int mm = k / 4, rf = k / 2 % 2, use = k % 2;
            const std::size_t at = static_cast<std::size_t>(k);
            out.first[at] = choice.statistical_factor(mm, rf, use, extents_->cells[use][leaf]);
            out.second[at] = plain.arc[mm][rf][use] * out.first[at];
        }
        return out;
    }

    std::shared_ptr<const Derates> Derates::rebound(const std::shared_ptr<const Derates> &previous, const std::shared_ptr<const graph::CornerBinding> (&before)[2],
                                                    const std::shared_ptr<const graph::CornerBinding> (&now)[2], std::vector<graph::EdgeId> &edges)
    {
        const Derates &old = *previous;
        if (!(old.by_depth_ || old.by_distance_) || old.named_library_cells_ || !old.unsupported_.empty() || !old.extents_)
            return nullptr;
        std::vector<Index> leaves;
        for (const int mm : {early, late})
        {
            const auto other = graph::rebound_leaves(*before[mm], *now[mm]);
            if (!other)
                return nullptr;
            leaves.insert(leaves.end(), other->begin(), other->end());
        }
        std::ranges::sort(leaves);
        leaves.erase(std::ranges::unique(leaves).begin(), leaves.end());

        const netlist::FlatNetlist &n = old.graph_->netlist();
        const auto into = [&](Index leaf, const auto &fn)
        {
            const netlist::FlatInstance &instance = n.instances()[leaf];
            for (Index pin = instance.first_pin; pin < instance.first_pin + instance.pin_count; ++pin)
                if (n.pins()[pin].drives())
                    old.graph_->for_each_in(old.graph_->vertex(pin, true),
                                            [&](graph::EdgeId e)
                                            {
                                                if (old.graph_->edges()[e].kind == graph::EdgeKind::cell)
                                                    fn(e);
                                            });
        };
        const graph::CornerBinding *const was[2] = {before[early].get(), before[late].get()}, *const is[2] = {now[early].get(), now[late].get()};
        DepthTables tables(old.tables_);
        const auto choice = [&](const graph::CornerBinding *const (&binding)[2], Index i) -> const std::pair<DepthTables::Choice, std::uint16_t> &
        { return tables.cell({binding[early]->cells[i], binding[early]->libraries[i]}, {binding[late]->cells[i], binding[late]->libraries[i]}); };
        struct Other
        {
            Index leaf;
            Own own, by_distance;
            std::uint16_t sources;
        };
        std::vector<Other> other;
        std::vector<graph::EdgeId> differ;
        for (const Index i : leaves)
        {
            bool same_depth = true;
            into(i, [&](graph::EdgeId e) { same_depth &= arc_depth(*old.graph_, was, e) == arc_depth(*old.graph_, is, e); });
            const DepthTables::Choice then = choice(was, i).first;
            const auto &[chosen, sources] = choice(is, i);
            // (What the warnings count: leaves without a table, and whether distances matter.)
            if (!same_depth || (old.by_depth_ && then.any() != chosen.any()) || (old.by_depth_ && old.extents_->unplaced && then.distance != chosen.distance))
                return nullptr;
            Other one{i, {}, {}, sources};
            if (old.by_distance_)
                std::tie(one.by_distance, one.own) = old.with_distance(chosen, i);
            else
                for (int k = 0; k < 8; ++k)
                    one.own[static_cast<std::size_t>(k)] = old.parts_[old.cells_[i]].factor(k, chosen.factor(k / 4, k / 2 % 2, k % 2, old.extents_->cells[k % 2][i]));
            if (!std::ranges::all_of(one.own, [](double f) { return f > 0; }))
                return nullptr;
            // (The plain factors stay, so with the one the other changes too.)
            const bool same = one.own == old.own_cells_[i];
            if (!same)
                into(i, [&](graph::EdgeId e) { differ.push_back(e); });
            if (!same || (old.by_depth_ && sources != old.sources_[i]))
                other.push_back(one);
        }
        if (old.by_distance_ && !has_distance_tables(*is[early]) && !has_distance_tables(*is[late]))
            return nullptr;
        edges.insert(edges.end(), differ.begin(), differ.end());
        if (other.empty())
            return previous;
        auto out = std::make_shared<Derates>(old);
        for (const Other &one : other)
        {
            out->own_cells_[one.leaf] = one.own;
            if (old.by_distance_)
                out->by_distance_factors_[one.leaf] = one.by_distance;
            else
                out->sources_[one.leaf] = one.sources;
        }
        return out;
    }
}
