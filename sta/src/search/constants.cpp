#include "search/constants.hpp"

#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>

namespace sta::search
{
    namespace
    {
        using graph::VertexId;
        using netlist::Index;

        class ConstantFinder
        {
        public:
            ConstantFinder(const le::Root &root, const ClockNetwork &network) : root_(root), graph_(network.graph()), n_(graph_.netlist()), arcs_(*network.arcs_ptr())
            {
                for (const sdc::CompiledConstraint *c : network.sdc_ptr()->of(le::ChangeKlass::StaCaseAnalysis))
                    if (const le::StaCaseAnalysisId id{c->index, c->generation}; root_.get_sta_case_analysis(id))
                        for (const Index pin : c->targets.pins)
                            for (const bool driver : {false, true})
                                given_[graph_.vertex(pin, driver)] = id; // the later command wins
            }

            std::vector<Constant> run()
            {
                std::vector<Constant> out;
                // By vertex: its place in `out`.
                std::vector<std::uint32_t> place(graph_.vertices().size(), graph::none);
                for (VertexId v = 0; v < place.size(); ++v)
                {
                    const bool one = arcs_.makes(v, delaycalc::rise) != arcs_.makes(v, delaycalc::fall);
                    if (!arcs_.value(v) && !one)
                        continue;
                    place[v] = static_cast<std::uint32_t>(out.size());
                    Constant c{.vertex = v, .value = arcs_.value(v), .origin = Constant::Origin::logic};
                    if (const auto by = given_.find(v); by != given_.end())
                    {
                        c.origin = Constant::Origin::given;
                        c.by = by->second;
                    }
                    else if (arcs_.isolates(v))
                        c.origin = Constant::Origin::power;
                    else if (is_tie(v))
                        c.origin = Constant::Origin::tie;
                    out.push_back(std::move(c));
                }
                // Back from each to where it comes from, those before it first.
                std::vector<std::uint8_t> known(out.size(), 0);
                for (std::uint32_t first = 0; first < out.size(); ++first)
                {
                    std::vector<std::pair<std::uint32_t, std::vector<std::uint32_t>>> way;
                    const auto enter = [&](std::uint32_t i)
                    {
                        if (std::exchange(known[i], 1))
                            return;
                        std::vector<std::uint32_t> before;
                        if (out[i].origin != Constant::Origin::logic)
                            out[i].from = {out[i].vertex};
                        else
                            for (const VertexId v : causes(out[i].vertex))
                                before.push_back(place[v]);
                        way.emplace_back(i, std::move(before));
                    };
                    enter(first);
                    std::vector<std::size_t> next{0};
                    while (!way.empty())
                    {
                        next.resize(way.size(), 0);
                        if (const std::size_t k = next.back(); k < way.back().second.size())
                        {
                            ++next.back();
                            enter(way.back().second[k]);
                            continue;
                        }
                        Constant &c = out[way.back().first];
                        for (const std::uint32_t i : way.back().second)
                        {
                            c.from.insert(c.from.end(), out[i].from.begin(), out[i].from.end());
                            c.more |= out[i].more;
                        }
                        std::ranges::sort(c.from);
                        c.from.erase(std::ranges::unique(c.from).begin(), c.from.end());
                        if (c.from.size() > most_origins)
                        {
                            c.from.resize(most_origins);
                            c.more = true;
                        }
                        way.pop_back();
                        next.pop_back();
                    }
                }
                return out;
            }

        private:
            const le::Root &root_;
            const graph::TimingGraph &graph_;
            const netlist::FlatNetlist &n_;
            const ModeArcs &arcs_;
            std::unordered_map<VertexId, le::StaCaseAnalysisId> given_;

            const netlist::FlatPin &pin(VertexId v) const { return n_.pins()[graph_.vertices()[v].pin]; }
            // The function of an output; null for anything else.
            const le::liberty::Function *function(VertexId v) const
            {
                const netlist::FlatPin &p = pin(v);
                if (p.is_port() || !graph_.vertices()[v].drives || p.lib_pin < 0)
                    return nullptr;
                return n_.instances()[p.instance].shape->pins[static_cast<std::size_t>(p.lib_pin)].function.get();
            }
            bool is_tie(VertexId v) const
            {
                const le::liberty::Function *f = function(v);
                return f && f->variables().empty();
            }

            // The constant pins right before one that gets its value through logic.
            std::vector<VertexId> causes(VertexId v) const
            {
                std::vector<VertexId> out;
                if (const le::liberty::Function *f = function(v))
                {
                    const netlist::FlatInstance &inst = n_.instances()[pin(v).instance];
                    std::vector<std::optional<bool>> values(f->variables().size());
                    std::vector<VertexId> at(values.size(), graph::none);
                    for (Index p = inst.first_pin; p < inst.first_pin + inst.pin_count; ++p)
                        if (const int i = f->variable(n_.pins()[p].name); i >= 0)
                        {
                            at[static_cast<std::size_t>(i)] = graph_.vertex(p, false);
                            values[static_cast<std::size_t>(i)] = arcs_.value(at[static_cast<std::size_t>(i)]);
                        }
                    // Without those the value doesn't need.
                    for (std::size_t i = 0; i < values.size(); ++i)
                        if (values[i])
                        {
                            const auto value = std::exchange(values[i], std::nullopt);
                            if (!f->evaluate(std::span<const std::optional<bool>>(values)))
                                values[i] = value;
                        }
                    for (std::size_t i = 0; i < values.size(); ++i)
                        if (values[i])
                            out.push_back(at[i]);
                }
                else if (const Index net = pin(v).net; net != netlist::none && graph_.vertices()[v].loads)
                    for (const Index p : n_.nets()[net].pins)
                        if (const VertexId driver = graph_.vertex(p, true); n_.pins()[p].drives() && arcs_.value(driver))
                        {
                            out.push_back(driver); // the others have the same value
                            break;
                        }
                return out;
            }
        };
    }

    std::vector<Constant> constants(const le::Root &root, const ClockNetwork &network) { return ConstantFinder(root, network).run(); }
}
