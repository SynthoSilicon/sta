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
            double total(Kind k, int mm, int rf, int use) const
            {
                const double b = base[k][mm][rf][use];
                return (is_set(b) ? b : 1.0) + increment[k][mm][rf][use];
            }
        };

        bool any_kind(const le::StaDerateData &d) { return d.cell_delay || d.net_delay || d.cell_check; }

        bool statistical(const le::StaDerateData &d) { return d.pocvm_guardband || d.pocvm_coefficient_scale_factor; }

        // Puts a derate over what `layer` has, for early or late analysis only.
        void apply(const le::StaDerateData &d, int mm, Layer &layer)
        {
            if (d.early_late != le::StaEarlyLate::BOTH && (d.early_late == le::StaEarlyLate::LATE) != (mm == late))
                return;
            // Neither -static nor -dynamic: both.
            const bool still = d.static_delay || !d.dynamic_delay, moving = d.dynamic_delay || !d.static_delay, nets = d.net_delay || !any_kind(d);
            const bool cells = d.cell_delay || !any_kind(d), plain = !statistical(d);
            const bool wanted[kinds] = {plain && still && cells, plain && still && nets, plain && still && d.cell_check, plain && moving && nets,
                                        d.pocvm_guardband && cells, d.pocvm_guardband && d.cell_check,
                                        d.pocvm_coefficient_scale_factor && cells, d.pocvm_coefficient_scale_factor && d.cell_check};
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

    double Derates::derated(const delaycalc::DelayCalc &delays, double delay, graph::EdgeId e, int mm, int rf, PathUse use) const
    {
        const Factors &f = factors(e);
        const double still = f.arc[mm][rf][static_cast<int>(use)], moving = f.crosstalk[mm][rf][static_cast<int>(use)];
        if (still != moving && graph_->edges()[e].kind == graph::EdgeKind::net)
            if (const delaycalc::CrosstalkDelta *noise = delays.crosstalk(e))
                return (delay - noise->delay[mm][rf]) * still + noise->delay[mm][rf] * moving;
        return delay * still;
    }

    double Derates::varied(double sigma, graph::EdgeId e, int mm, int rf, PathUse use) const
    {
        if (!plain_)
            sigma *= factors(e).sigma[mm][rf][static_cast<int>(use)];
        return sigma * sigma;
    }

    bool Derates::same_as(const Derates &other, const graph::GraphChanges &changes) const
    {
        if (sigmas_ != other.sigmas_ || plain_ != other.plain_ || by_library_cell_ != other.by_library_cell_ || unsupported_ != other.unsupported_)
            return false;
        // (The sets may be numbered otherwise.)
        const auto same = [&](const std::vector<std::uint32_t> &a, const std::vector<std::uint32_t> &b, std::uint32_t kept)
        {
            const std::size_t m = std::min<std::size_t>(a.size(), kept), n = std::min<std::size_t>(b.size(), kept);
            return std::ranges::equal(std::span(a).first(m), std::span(b).first(n), [&](std::uint32_t x, std::uint32_t y) { return sets_[x] == other.sets_[y]; });
        };
        return same(cells_, other.cells_, changes.instances) && same(nets_, other.nets_, changes.nets);
    }

    double Derates::crosstalk(const delaycalc::DelayCalc &delays, graph::EdgeId e, int mm, int rf, PathUse use) const
    {
        const delaycalc::CrosstalkDelta *noise = graph_->edges()[e].kind == graph::EdgeKind::net ? delays.crosstalk(e) : nullptr;
        return !noise ? 0.0 : noise->delay[mm][rf] * (plain_ ? 1.0 : factors(e).crosstalk[mm][rf][static_cast<int>(use)]);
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
            if (!out_.unsupported_.empty() || !any_)
                return;
            out_.plain_ = false;
            hier_layers_.assign(n_.hier_instances().size(), graph::none);
            Layer top;
            put(top, design_);
            layers_.push_back(top);

            out_.cells_.resize(n_.instances().size());
            for (Index i = 0; i < n_.instances().size(); ++i)
            {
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
        std::unordered_map<const liberty::CompiledCell *, const List *> library_lists_;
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
                                              {d.aocvm_guardband, "-aocvm_guardband"},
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
                out_.by_library_cell_ = true;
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
            const liberty::CompiledCell *bound = binding.cells[i];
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
            for (int mm : {early, late})
                for (int rf : {rise, fall})
                {
                    for (int use : {0, 1})
                    {
                        const double guardband = kind == cell ? layer.total(cell_guardband, mm, rf, use) : 1.0;
                        positive &= (out.arc[mm][rf][use] = layer.total(kind, mm, rf, use) * guardband) > 0;
                        out.sigma[mm][rf][use] = kind == cell ? layer.total(cell_deviation, mm, rf, use) * guardband : 1.0;
                        out.crosstalk[mm][rf][use] = kind == net ? layer.total(crosstalk, mm, rf, use) : 1.0;
                        positive &= out.crosstalk[mm][rf][use] > 0;
                    }
                    const double guardband = kind == cell ? layer.total(check_guardband, mm, rf, 0) : 1.0;
                    out.check[mm][rf] = kind == cell ? layer.total(check, mm, rf, 0) * guardband : 1.0;
                    out.check_sigma[mm][rf] = kind == cell ? layer.total(check_deviation, mm, rf, 0) * guardband : 1.0;
                    positive &= out.check[mm][rf] > 0;
                }
            if (!positive && non_positive_++ == 0)
                first_non_positive_ = name();
            return it->second;
        }
    };

    std::shared_ptr<const Derates> Derates::build(const le::Root &root, const sdc::CompiledSdc &sdc, std::shared_ptr<const graph::TimingGraph> graph,
                                                  const std::shared_ptr<const graph::CornerBinding> (&binding)[2], util::MessageLog *messages, double sigmas)
    {
        auto out = std::make_shared<Derates>();
        out->sigmas_ = sigmas;
        out->graph_ = std::move(graph);
        DerateBuilder(root, binding, messages, *out).run(sdc);
        return out;
    }
}
