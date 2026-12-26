#include "search/exceptions.hpp"

#include "sdc/exceptions.hpp"
#include "search/point_set.hpp"

#include <algorithm>
#include <format>
#include <numeric>
#include <set>
#include <tuple>

namespace sta::search
{
    namespace
    {
        using delaycalc::early;
        using delaycalc::late;
        using graph::EdgeId;
        using graph::VertexId;
        using Kind = le::StaExceptionKind;
        using Role = le::StaPointRole;

        const char *command(Kind kind)
        {
            switch (kind)
            {
            case Kind::FALSE_PATH:
                return "set_false_path";
            case Kind::MULTICYCLE:
                return "set_multicycle_path";
            case Kind::MAX_DELAY:
                return "set_max_delay";
            case Kind::MIN_DELAY:
                return "set_min_delay";
            case Kind::GROUP_PATH:
                return "group_path";
            }
            return "";
        }
    }

    class ExceptionBuilder
    {
    public:
        ExceptionBuilder(const le::Root &root, const ClockNetwork &network, const std::function<bool(VertexId)> &starts, Exceptions &out)
            : root_(root), network_(network), graph_(network.graph()), n_(graph_.netlist()), sdc_(*network.sdc_ptr()), starts_(starts), out_(out)
        {
        }

        void run()
        {
            const auto found = sdc_.of(le::ChangeKlass::StaException);
            const auto groups = sdc_.of(le::ChangeKlass::StaPathGroup);
            for (const sdc::CompiledConstraint *c : groups)
                if (const le::StaPathGroupData *g = root_.get_sta_path_group(le::StaPathGroupId{c->index, c->generation}))
                    group(g->name);
            if (found.empty())
                return;
            find_endpoints();
            out_.flags_.assign(graph_.vertices().size(), 0);
            std::vector<sdc::ExceptionShape> shapes;
            using Class = std::tuple<sdc::CompiledTargets, le::StaRiseFall, std::uint8_t, bool, bool, bool>;
            std::map<Class, std::uint32_t> false_classes;
            for (const sdc::CompiledConstraint *c : found)
            {
                const le::StaExceptionId id{c->index, c->generation};
                const le::StaExceptionData *d = root_.get_sta_exception(id);
                const auto points = sdc::exception_points(root_, id);
                // Without a point (they can be deleted) it names no paths.
                if (!d || points.empty() || points.size() != c->points.size())
                    continue;
                const auto index = static_cast<std::uint32_t>(out_.all_.size());
                Exception e{.id = id,
                            .kind = d->kind,
                            .on = {d->setup_hold != le::StaSetupHold::SETUP, d->setup_hold != le::StaSetupHold::HOLD},
                            .rf = rf_mask(d->rf),
                            .multiplier = d->multiplier,
                            .start = d->start,
                            .end = d->end,
                            .value = d->value,
                            .ignore_clock_latency = d->ignore_clock_latency};
                const bool delay = d->kind == Kind::MAX_DELAY || d->kind == Kind::MIN_DELAY;
                if (delay)
                {
                    e.on[early] = d->kind == Kind::MIN_DELAY;
                    e.on[late] = !e.on[early];
                    out_.has_delays_[e.on[late] ? late : early] = true;
                    if (d->probe)
                        unsupported_.insert(std::format("{} -probe", command(d->kind)));
                    if (e.ignore_clock_latency)
                        out_.ignore_latency_.push_back(index);
                }
                if (d->kind == Kind::GROUP_PATH)
                    e.group = d->default_group ? clocks() + 2 : group(d->group);
                bool unresolved = false;
                sdc::CompiledTargets to;
                le::StaRiseFall to_rf = le::StaRiseFall::BOTH;
                for (std::size_t k = 0; k < points.size(); ++k)
                {
                    const le::StaExceptionPointData &p = *points[k];
                    const sdc::CompiledTargets &t = c->points[k];
                    unresolved |= t.unresolved;
                    const std::uint8_t mask = rf_mask(p.rf);
                    switch (p.role)
                    {
                    case Role::FROM:
                        e.has_from = true;
                        e.from_pins |= !t.pins.empty() || !t.instances.empty() || t.unresolved;
                        unresolved |= !add_clocks(e.from_clocks, t, mask);
                        hits(out_.from_, Exceptions::from_flag, t, {index, 0, mask});
                        outputs(e, t, {index, 0, mask});
                        check_ends(e, t, "-from", [&](VertexId v) { return starts_path(v); });
                        break;
                    case Role::THROUGH:
                        hits(out_.through_, Exceptions::through_flag, t, {index, e.throughs++, mask});
                        break;
                    case Role::TO:
                        e.has_to = true;
                        e.to_pins |= !t.pins.empty() || !t.instances.empty() || t.unresolved;
                        unresolved |= !add_clocks(e.to_clocks, t, mask);
                        hits(out_.to_, Exceptions::to_flag, t, {index, 0, mask});
                        check_ends(e, t, "-to", [&](VertexId v) { return ends_[v] != 0; });
                        to = t;
                        to_rf = p.rf;
                        break;
                    }
                }
                if (unresolved)
                    out_.unresolved_.push_back(std::format("{}{}", command(e.kind), d->source.empty() ? "" : std::format(" ({})", d->source)));
                if (e.from_pins && !e.from_clocks.empty())
                    out_.mixed_from_.push_back(index);
                out_.same_false_.push_back(e.kind != Kind::FALSE_PATH || out_.every_
                                               ? index
                                               : false_classes.try_emplace(Class{to, to_rf, e.rf, e.on[early], e.on[late], e.has_to}, index).first->second);
                shapes.push_back(sdc::shape(root_, id));
                out_.all_.push_back(std::move(e));
            }
            std::vector<std::uint32_t> order(shapes.size());
            std::iota(order.begin(), order.end(), 0u);
            std::ranges::stable_sort(order, [&](std::uint32_t a, std::uint32_t b) { return sdc::overrides(shapes[b], shapes[a]); });
            for (std::size_t i = 0; i < order.size(); ++i)
                out_.all_[order[i]].rank = static_cast<int>(i);
            for (const std::string &what : unsupported_)
                out_.unsupported_ += (out_.unsupported_.empty() ? "" : ", ") + what;
        }

    private:
        const le::Root &root_;
        const ClockNetwork &network_;
        const graph::TimingGraph &graph_;
        const netlist::FlatNetlist &n_;
        const sdc::CompiledSdc &sdc_;
        const std::function<bool(VertexId)> &starts_;
        Exceptions &out_;
        std::set<std::string> unsupported_;
        // By vertex: paths can end there.
        std::vector<std::uint8_t> ends_;

        int clocks() const { return static_cast<int>(network_.clocks().size()); }

        // A group's number: a clock's own for its name.
        int group(const std::string &name)
        {
            if (const int c = network_.clock(name); c >= 0)
                return c;
            auto it = std::ranges::find(out_.groups_, name);
            if (it == out_.groups_.end())
                it = out_.groups_.insert(it, name);
            return clocks() + 3 + static_cast<int>(it - out_.groups_.begin());
        }

        // False when one of the clocks no longer exists.
        bool add_clocks(Exception::ClockEdges &into, const sdc::CompiledTargets &t, std::uint8_t mask) const
        {
            bool all = true;
            for (const std::string &name : t.clocks)
            {
                const int c = network_.clock(name);
                all &= c >= 0;
                if (c >= 0)
                    into.emplace_back(c, mask);
            }
            return all;
        }

        void hits(Exceptions::Hits &into, std::uint8_t flag, const sdc::CompiledTargets &t, Exceptions::Hit hit)
        {
            each_target_vertex(graph_, t,
                               [&](VertexId v)
                               {
                                   out_.flags_[v] |= flag;
                                   std::vector<Exceptions::Hit> &here = into[v];
                                   // A cell and its pin both named.
                                   if (here.empty() || here.back().exception != hit.exception || here.back().index != hit.index)
                                       here.push_back(hit);
                               });
        }

        void find_endpoints()
        {
            ends_.assign(graph_.vertices().size(), 0);
            for (const graph::CheckArc &c : graph_.checks())
                if (c.related != graph::none)
                    ends_[c.constrained] = 1;
            for (const netlist::Index p : n_.ports())
                if (n_.pins()[p].loads())
                    ends_[graph_.vertex(p, false)] = 1;
            for (const sdc::CompiledConstraint *c : sdc_.of(le::ChangeKlass::StaIoDelay))
                if (const auto *d = root_.get_sta_io_delay(le::StaIoDelayId{c->index, c->generation}); d && d->output)
                    for (const netlist::Index p : c->targets.pins)
                        ends_[graph_.vertex(p, false)] = 1;
            for (const sdc::CompiledConstraint *c : sdc_.of(le::ChangeKlass::StaDataCheck))
                if (c->points.size() == 2)
                    for (const netlist::Index p : c->points[1].pins)
                        ends_[graph_.vertex(p, false)] = 1;
            for (const ClockGate &gate : network_.gates())
                ends_[gate.enable_pin] = 1;
        }

        bool starts_path(VertexId v) const
        {
            const graph::Vertex &vertex = graph_.vertices()[v];
            const netlist::FlatPin &pin = n_.pins()[vertex.pin];
            if ((vertex.drives && (pin.is_port() || n_.instances()[pin.instance].black_box())) || network_.is_clock_source(v) || starts_(v))
                return true;
            bool launches = false;
            graph_.for_each_out(v, [&](EdgeId e) { launches |= clock_edge(graph_, e) == ClockEdge::sequential; });
            return launches;
        }

        // -from naming a register's or latch's output: the paths launched there
        // that leave through it, from the clock pin on. A cell's outputs don't
        // count: the cell stands for its clock pin.
        void outputs(const Exception &e, const sdc::CompiledTargets &t, Exceptions::Hit hit)
        {
            for (const netlist::Index p : t.pins)
                if (const VertexId v = graph_.vertex(p, true); launch_output(graph_, v))
                {
                    out_.flags_[v] |= Exceptions::output_flag;
                    out_.outputs_[v].push_back(hit);
                    // Starting at the output instead would leave out the launch
                    // clock's latency and the register's delay, and give a worse hold slack.
                    if (e.kind == Kind::MIN_DELAY && !starts_path(v))
                        unsupported_.insert(std::format("{} -from {} (whether the clock's latency and the register's delay count is unclear: {})", command(e.kind),
                                                        n_.pin_name(p), hint(n_.pins()[p].instance, true)));
                }
        }

        // What to name instead of a pin in the middle of a path.
        std::string hint(netlist::Index instance, bool from) const
        {
            std::vector<std::string> names;
            if (instance != netlist::none)
                for (netlist::Index k = 0; k < n_.instances()[instance].pin_count; ++k)
                {
                    const netlist::Index p = n_.instances()[instance].first_pin + k;
                    const VertexId v = graph_.vertex(p, false);
                    if (from ? starts_path(v) : ends_[v] != 0)
                        names.push_back(n_.pin_name(p));
                }
            if (names.empty() || names.size() > 3)
                return "use -through";
            std::string out = "use ";
            for (std::size_t i = 0; i < names.size(); ++i)
                out += (i ? " or " : "") + names[i];
            return out;
        }

        // Each pin, and one pin of each cell, has to be where paths start or end.
        template <typename Ends>
        void check_ends(const Exception &e, const sdc::CompiledTargets &t, const char *flag, Ends ends)
        {
            auto pin = [&](netlist::Index p) { return ends(graph_.vertex(p, false)) || ends(graph_.vertex(p, true)); };
            const bool from = std::string_view(flag) == "-from";
            std::vector<std::pair<std::string, std::string>> wrong; // and what to do
            for (const netlist::Index p : t.pins)
                if (!pin(p) && !(from && launch_output(graph_, graph_.vertex(p, true))))
                    wrong.emplace_back(n_.pin_name(p), hint(n_.pins()[p].is_port() ? netlist::none : n_.pins()[p].instance, from));
            // A hierarchical cell stands for the cells in it, not all of which count.
            if (!t.blocks)
                for (const netlist::Index i : t.instances)
                {
                    const netlist::FlatInstance &instance = n_.instances()[i];
                    bool any = false;
                    for (netlist::Index k = 0; k < instance.pin_count; ++k)
                        any |= pin(instance.first_pin + k);
                    if (!any)
                        wrong.emplace_back(instance.name, "use -through");
                }
            for (const auto &[name, instead] : wrong)
            {
                const std::string what = std::format("{} {} {}", command(e.kind), flag, name);
                // set_max_delay would cut the paths through it in two.
                if (e.kind == Kind::MAX_DELAY || e.kind == Kind::MIN_DELAY)
                    unsupported_.insert(std::format("{} (no path {} there: {})", what, from ? "starts" : "ends", instead));
                else
                    out_.ignored_.push_back(std::format("{} ({})", what, instead));
            }
        }
    };

    bool Exceptions::same_as(const Exceptions &other, const graph::GraphChanges &changes) const
    {
        const auto same = [&](const Hits &a, const Hits &b)
        {
            const auto all_in = [&](const Hits &x, const Hits &y)
            {
                return std::ranges::all_of(x,
                                           [&](const auto &hits)
                                           {
                                               const auto it = hits.first < changes.vertices ? y.find(hits.first) : y.end();
                                               return hits.first >= changes.vertices || (it != y.end() && it->second == hits.second);
                                           });
            };
            return all_in(a, b) && all_in(b, a);
        };
        return all_ == other.all_ && groups_ == other.groups_ && unsupported_ == other.unsupported_ && ignored_ == other.ignored_ && unresolved_ == other.unresolved_ &&
               std::ranges::equal(has_delays_, other.has_delays_) && graph::GraphChanges::same(flags_, other.flags_, flags_.empty() || other.flags_.empty() ? graph::none : changes.vertices) &&
               same(from_, other.from_) && same(outputs_, other.outputs_) && same(through_, other.through_) && same(to_, other.to_) && mixed_from_ == other.mixed_from_ &&
               ignore_latency_ == other.ignore_latency_ && same_false_ == other.same_false_;
    }

    std::shared_ptr<const Exceptions> Exceptions::build(const le::Root &root, const ClockNetwork &network, const std::function<bool(VertexId)> &starts, bool every)
    {
        auto out = std::make_shared<Exceptions>();
        out->every_ = every;
        ExceptionBuilder(root, network, starts, *out).run();
        return out;
    }

    bool Exceptions::has(const Exception::ClockEdges &set, int clock, int edge)
    {
        return std::ranges::any_of(set, [&](const auto &x) { return x.first == clock && (x.second & (1u << edge)); });
    }

    void Exceptions::tidy(PathState &state) const
    {
        for (auto &entry : state)
            if (complete(entry))
            {
                entry.first = same_false_[entry.first];
                entry.second = all_[entry.first].throughs;
            }
        std::ranges::sort(state);
        // The further one of two entries for one exception.
        std::vector<std::pair<std::uint32_t, std::uint32_t>> kept;
        for (const auto &entry : state)
            if (!kept.empty() && kept.back().first == entry.first)
                kept.back() = entry;
            else
                kept.push_back(entry);
        state = std::move(kept);
    }

    PathState Exceptions::start(int clock, int edge, VertexId v, int rf, VertexId source, int source_rf) const
    {
        PathState out;
        if (all_.empty())
            return out;
        auto from = [&](VertexId at, int as)
        {
            if (at != graph::none && (flags_[at] & from_flag))
                for (const Hit &h : from_.at(at))
                    if (h.mask & (1u << as))
                        out.emplace_back(h.exception, 0);
        };
        from(v, rf);
        from(source, source_rf);
        for (const std::uint32_t e : mixed_from_)
            if (has(all_[e].from_clocks, clock, edge))
                out.emplace_back(e, 0);
        tidy(out);
        advance(out, clock, edge, v, rf);
        return out;
    }

    void Exceptions::launch(PathState &state, VertexId v, int rf) const
    {
        if (!launches_at(v))
            return;
        bool changed = false;
        for (const Hit &h : outputs_.at(v))
            if (h.mask & (1u << rf))
            {
                state.emplace_back(h.exception, 0);
                changed = true;
            }
        if (changed)
            tidy(state);
    }

    void Exceptions::advance(PathState &state, int clock, int edge, VertexId v, int rf) const
    {
        if (!passes(v))
            return;
        bool changed = false;
        // By exception, then set, so that one pin can meet several in order.
        for (const Hit &h : through_.at(v))
        {
            if (!(h.mask & (1u << rf)))
                continue;
            const auto it = std::ranges::find(state, h.exception, [](const auto &entry) { return entry.first; });
            if (it != state.end())
            {
                if (it->second == h.index)
                {
                    ++it->second;
                    changed = true;
                }
            }
            else if (const Exception &e = all_[h.exception]; h.index == 0 && !e.from_pins && from_any_pin(e, clock, edge))
            {
                state.emplace_back(h.exception, 1);
                changed = true;
            }
        }
        if (changed)
            tidy(state);
    }

    bool Exceptions::all_false(const PathState &state, int mm) const
    {
        return !every_ &&
               std::ranges::any_of(state,
                                   [&](const auto &entry)
                                   {
                                       const Exception &e = all_[entry.first];
                                       return e.kind == Kind::FALSE_PATH && complete(entry) && !e.has_to && e.rf == 3 && e.on[mm];
                                   });
    }

    bool Exceptions::may_ignore_latency(const PathState &state, int clock, int edge, int mm) const
    {
        return std::ranges::any_of(ignore_latency_,
                                   [&](std::uint32_t i)
                                   {
                                       const Exception &e = all_[i];
                                       return e.on[mm] && (e.from_pins ? std::ranges::any_of(state, [&](const auto &entry) { return entry.first == i; })
                                                                       : from_any_pin(e, clock, edge));
                                   });
    }

    std::vector<std::uint32_t> Exceptions::between(int from, int from_edge, int to, int to_edge) const
    {
        std::vector<std::uint32_t> out;
        for (std::uint32_t i = 0; i < all_.size(); ++i)
            if (const Exception &e = all_[i]; e.throughs == 0 && !e.from_pins && from_any_pin(e, from, from_edge) && (!e.has_to || has(e.to_clocks, to, to_edge)))
                out.push_back(i);
        return out;
    }

    Effect Exceptions::effect(const PathState &state, std::span<const std::uint32_t> between, int from, int from_edge, int to, int to_edge, VertexId v, int rf,
                              int mm, Matches *seen) const
    {
        Effect out;
        const Exception *setup = nullptr, *hold = nullptr, *group = nullptr;
        auto better = [](const Exception *&best, const Exception &e)
        {
            if (!best || e.rank > best->rank)
                best = &e;
        };
        auto matches = [&](const Exception &e)
        {
            if (!(e.rf & (1u << rf)))
                return;
            // (A setup multicycle moves the hold edge too, which follows the setup edge.)
            const auto index = static_cast<std::uint32_t>(&e - all_.data());
            if (seen && (e.on[mm] || (e.kind == Kind::MULTICYCLE && mm == early) || e.kind == Kind::GROUP_PATH))
                seen->all.push_back(index);
            if (seen && e.kind == Kind::FALSE_PATH && e.on[mm])
                seen->deciding.push_back(index);
            switch (e.kind)
            {
            case Kind::FALSE_PATH:
                out.timed &= !e.on[mm];
                break;
            case Kind::MAX_DELAY:
            case Kind::MIN_DELAY:
                if (e.on[mm])
                    better(out.delay, e);
                break;
            case Kind::MULTICYCLE:
                // The hold edge follows the setup edge, so hold needs both.
                if (e.on[late])
                    better(setup, e);
                if (e.on[early])
                    better(hold, e);
                break;
            case Kind::GROUP_PATH:
                better(group, e);
                break;
            }
        };
        for (const std::uint32_t i : between)
            matches(all_[i]);
        std::span<const Hit> ends;
        if (!flags_.empty() && (flags_[v] & to_flag))
            ends = to_.at(v);
        for (const Hit &h : ends)
            if (const Exception &e = all_[h.exception]; (h.mask & (1u << rf)) && e.throughs == 0 && !e.from_pins && from_any_pin(e, from, from_edge))
                matches(e);
        for (const auto &entry : state)
        {
            const Exception &e = all_[entry.first];
            if (complete(entry) && (!e.has_to || has(e.to_clocks, to, to_edge) ||
                                    std::ranges::any_of(ends, [&](const Hit &h) { return h.exception == entry.first && (h.mask & (1u << rf)); })))
                matches(e);
        }
        if (setup)
        {
            out.multicycle.setup = setup->multiplier;
            out.multicycle.setup_start = setup->start;
        }
        // Without -setup or -hold the multiplier is setup's, and hold's is 0.
        if (hold && !hold->on[late])
        {
            out.multicycle.hold = hold->multiplier;
            out.multicycle.hold_end = hold->end;
        }
        if (group)
            out.group = group->group;
        if (seen && out.timed)
        {
            const auto decides = [&](const Exception *e)
            {
                if (e)
                    seen->deciding.push_back(static_cast<std::uint32_t>(e - all_.data()));
            };
            decides(group);
            decides(out.delay);
            if (!out.delay)
            {
                decides(setup);
                if (mm == early && hold && !hold->on[late])
                    decides(hold);
            }
        }
        return out;
    }
}
