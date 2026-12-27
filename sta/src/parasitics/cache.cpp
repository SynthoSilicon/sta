#include "parasitics/cache.hpp"

#include <le/parasitics.hpp>

#include <algorithm>
#include <format>
#include <map>
#include <numeric>
#include <set>
#include <tuple>
#include <utility>

namespace sta::parasitics
{
    std::optional<std::uint32_t> NetRc::node_of(netlist::Index pin) const
    {
        auto it = std::ranges::lower_bound(pin_nodes, pin, {}, &std::pair<netlist::Index, std::uint32_t>::first);
        if (it == pin_nodes.end() || it->first != pin)
            return std::nullopt;
        return it->second;
    }

    std::vector<double> NetRc::ground_caps(double coupling_factor) const
    {
        std::vector<double> caps(node_count, 0.0);
        for (std::size_t i = 0; i < cap_node.size(); ++i)
            caps[cap_node[i]] += cap_farads[i] * scales.c;
        for (const Coupling &c : couplings)
            caps[c.node] += c.farads * scales.cc * coupling_factor;
        return caps;
    }

    double NetRc::total_capacitance(double coupling_factor) const
    {
        double total = reduced_only() ? reduced->total() : 0;
        for (double c : ground_caps(coupling_factor))
            total += c;
        return total;
    }

    Result<Moments> NetRc::moments(std::uint32_t driver, double coupling_factor, const MomentOptions &options) const
    {
        return moments(driver, ground_caps(coupling_factor), options);
    }

    Result<Moments> NetRc::moments(std::uint32_t driver, std::span<const double> caps, const MomentOptions &options) const
    {
        return parasitics::moments(node_count, {.a = res_a, .b = res_b, .ohms = res_ohms, .scale = scales.r}, caps, driver, options);
    }

    Result<PiModel> NetRc::pi(std::uint32_t driver, double coupling_factor) const
    {
        if (reduced_only())
            return *reduced;
        {
            std::lock_guard lock(mutex_);
            for (const auto &[d, factor, model] : pi_cache_)
                if (d == driver && factor == coupling_factor)
                    return model;
        }
        const std::vector<double> caps = ground_caps(coupling_factor);
        auto m = moments(driver, caps);
        if (!m)
            return std::unexpected(m.error());
        const PiModel model = pi_model(admittance(*m, caps));
        std::lock_guard lock(mutex_);
        pi_cache_.emplace_back(driver, coupling_factor, model);
        return model;
    }

    bool NetRc::same_network(const NetRc &o) const
    {
        auto same = [](const auto &a, const auto &b) { return a.size() == b.size() && (a.empty() || a.begin() == b.begin()); };
        return id == o.id && corner == o.corner && net == o.net && node_count == o.node_count && scales == o.scales && same(res_a, o.res_a)
            && same(res_b, o.res_b) && same(res_ohms, o.res_ohms) && same(cap_node, o.cap_node) && same(cap_farads, o.cap_farads)
            && pin_nodes == o.pin_nodes && couplings == o.couplings && reduced == o.reduced;
    }

    namespace
    {
        // Leaves the first of those between the same two nodes, since both
        // nets may give one. One to neighbours that aren't known has no other
        // side to come from.
        void drop_repeated(std::vector<Coupling> &couplings)
        {
            // A net of many pins may have a hundred thousand: compare only
            // neighbours in sorted order.
            const auto ends = [&](std::uint32_t i) { return std::tie(couplings[i].other, couplings[i].node, couplings[i].other_node); };
            std::vector<std::uint32_t> order(couplings.size());
            std::ranges::iota(order, 0u);
            std::ranges::stable_sort(order, {}, ends);
            std::vector<bool> repeated(couplings.size(), false);
            for (std::size_t i = 1; i < order.size(); ++i)
                repeated[order[i]] = couplings[order[i]].other.valid() && ends(order[i]) == ends(order[i - 1]);
            std::size_t kept = 0;
            for (std::size_t i = 0; i < couplings.size(); ++i)
                if (!repeated[i])
                    couplings[kept++] = couplings[i];
            couplings.resize(kept);
        }

        double scale(const std::optional<double> &value) { return value.value_or(1.0); }
    }

    void ParasiticCache::read_corners(const le::Root &root)
    {
        corners_.clear();
        corner_slot_.clear();
        for (le::RcCornerId id : root.get_rc_corner_ids())
        {
            const le::RcCornerData *data = root.get_rc_corner(id);
            corner_slot_[id.index] = static_cast<std::uint32_t>(corners_.size());
            corners_.push_back({id, data->name, {scale(data->resistance_scale), scale(data->capacitance_scale), scale(data->coupling_scale)}, {}});
        }
    }

    ParasiticCache::Read ParasiticCache::read(const le::Root &root, le::NetParasiticsId id) const
    {
        Read out{.id = id};
        const le::NetParasiticsData *data = root.get_net_parasitics(id);
        if (!data)
            return out;
        const auto slot = corner_slot_.find(data->rc_corner.index);
        if (slot == corner_slot_.end())
            return out;
        out.here = true;
        const netlist::Index net = netlist_->net(data->net);
        out.no_net = net == netlist::none;
        out.object = {id, slot->second, net, {}};
        if (out.no_net || (out.malformed = le::edit::check_net_parasitics(root, *data)))
            return out;
        std::vector<std::uint32_t> &others = out.object.others;
        for (le::NetParasiticsId other : data->cc_other)
            if (other.valid() && std::ranges::find(others, other.index) == others.end())
                others.push_back(other.index);
        return out;
    }

    void ParasiticCache::enter(Read read, util::MessageLog *messages)
    {
        const std::uint32_t index = read.id.index;
        skipped_.erase(index);
        loose_.erase(index);
        if (!read.here)
            return;
        if (read.no_net)
        {
            skipped_.insert(index);
            loose_[index] = read.id;
            if (messages)
                messages->report("STA-PAR-003", util::Severity::warning,
                                 std::format("net_parasitics:{} names a net the linked design doesn't have; it is ignored", index));
            return;
        }
        if (read.malformed)
        {
            skipped_.insert(index);
            if (messages)
                messages->report("STA-PAR-001", util::Severity::warning,
                                 std::format("the parasitics of net {} are malformed ({}); they are ignored", netlist_->nets()[read.object.net].name,
                                             *read.malformed));
            return;
        }
        for (std::uint32_t other : read.object.others)
            incoming_[other].push_back(index);
        by_net_[key(read.object.corner, read.object.net)].push_back(index);
        objects_[index] = std::move(read.object);
    }

    void ParasiticCache::forget_object(std::uint32_t index)
    {
        auto it = objects_.find(index);
        if (it == objects_.end())
            return;
        for (std::uint32_t other : it->second.others)
            if (auto in = incoming_.find(other); in != incoming_.end())
            {
                std::erase(in->second, index);
                if (in->second.empty())
                    incoming_.erase(in);
            }
        if (auto same = by_net_.find(key(it->second.corner, it->second.net)); same != by_net_.end())
        {
            std::erase(same->second, index);
            if (same->second.empty())
                by_net_.erase(same);
        }
        objects_.erase(it);
    }

    std::shared_ptr<const NetRc> ParasiticCache::make(const le::Root &root, const Corner &corner, const Object &object, bool &loose) const
    {
        const le::NetParasiticsData &d = *root.get_net_parasitics(object.id);
        auto rc = std::make_shared<NetRc>();
        rc->id = object.id;
        rc->corner = corner.id;
        rc->net = object.net;
        rc->node_count = static_cast<std::uint32_t>(d.node_count);
        rc->res_a = d.res_a;
        rc->res_b = d.res_b;
        rc->res_ohms = d.res_ohms;
        rc->cap_node = d.cap_node;
        rc->cap_farads = d.cap_farads;
        rc->scales = corner.scales;
        loose = false;
        const auto add = [&](netlist::Index pin, std::uint32_t node)
        {
            loose = loose || pin == netlist::none || netlist_->pins()[pin].net != object.net;
            if (pin != netlist::none)
                rc->pin_nodes.push_back({pin, node});
        };
        for (std::size_t i = 0; i < d.node_pins.size(); ++i)
            add(netlist_->pin(d.node_pins[i]), d.node_pin_index[i]);
        for (std::size_t i = 0; i < d.node_ports.size(); ++i)
            add(netlist_->port(d.node_ports[i].id), d.node_port_index[i]);
        std::ranges::sort(rc->pin_nodes);
        rc->couplings.reserve(d.cc_node.size());
        for (std::size_t i = 0; i < d.cc_node.size(); ++i)
            rc->couplings.push_back({d.cc_node[i], d.cc_other[i], d.cc_other_node[i], d.cc_farads[i]});
        if (auto in = incoming_.find(object.id.index); in != incoming_.end())
        {
            std::vector<std::uint32_t> referrers = in->second;
            std::ranges::sort(referrers);
            for (std::uint32_t r : referrers)
            {
                const Object &from = objects_.at(r);
                const le::NetParasiticsData &o = *root.get_net_parasitics(from.id);
                for (std::size_t i = 0; i < o.cc_node.size(); ++i)
                    if (o.cc_other[i] == object.id)
                        rc->couplings.push_back({o.cc_other_node[i], from.id, o.cc_node[i], o.cc_farads[i]});
            }
        }
        drop_repeated(rc->couplings);
        if (d.c1 && d.r && d.c2)
            rc->reduced = PiModel{.c_near = *d.c1 * corner.scales.c, .r = *d.r * corner.scales.r, .c_far = *d.c2 * corner.scales.c};
        return rc;
    }

    void ParasiticCache::note_loose(const Object &object, bool loose)
    {
        if (loose)
            loose_[object.id.index] = object.id;
        else
            loose_.erase(object.id.index);
    }

    // There should be one (docs/PARASITICS.md). The database lists a corner's objects in
    // the order they were made, whatever slots undo freed, so this depends on it alone.
    const ParasiticCache::Object &ParasiticCache::newest(const le::Root &root, const std::vector<std::uint32_t> &objects, Places &places) const
    {
        if (objects.size() == 1)
            return objects_.at(objects.front());
        if (places.empty())
            for (const Corner &corner : corners_)
                for (std::size_t i = 0; const le::NetParasiticsId id : root.get_rc_corner_net_parasitics(corner.id))
                    places[id.index] = i++;
        return objects_.at(*std::ranges::max_element(objects, {}, [&](std::uint32_t index) { return places.at(index); }));
    }

    void ParasiticCache::refresh(const le::Root &root, std::uint32_t slot, netlist::Index net, Places &places)
    {
        Corner &corner = corners_[slot];
        std::shared_ptr<const NetRc> fresh;
        if (auto same = by_net_.find(key(slot, net)); same != by_net_.end())
        {
            const Object &object = newest(root, same->second, places);
            bool loose = false;
            fresh = make(root, corner, object, loose);
            note_loose(object, loose);
        }
        auto old = corner.nets.find(net);
        const bool had = old != corner.nets.end();
        if (!fresh && !had)
            return;
        if (fresh && had && fresh->same_network(*old->second))
            return;
        dirty_.push_back(net);
        if (fresh)
            corner.nets[net] = std::move(fresh);
        else
            corner.nets.erase(old);
    }

    // A coupling names an object: where that came or went, or is another net's now,
    // the net at the other end has another neighbour, though its own RC is the same.
    void ParasiticCache::note_neighbours(const std::unordered_map<std::uint32_t, Object> &before, std::uint32_t index)
    {
        const auto was = before.find(index);
        const auto is = objects_.find(index);
        const bool had = was != before.end(), has = is != objects_.end();
        if (had == has && (!had || (was->second.id == is->second.id && was->second.net == is->second.net)))
            return;
        if (const auto in = incoming_.find(index); in != incoming_.end())
            for (const std::uint32_t referrer : in->second)
                dirty_.push_back(objects_.at(referrer).net);
    }

    void ParasiticCache::rebuild(const le::Root &root, util::MessageLog *messages, util::Executor *executor)
    {
        std::unique_lock lock(mutex_);
        const auto objects_before = std::exchange(objects_, {});
        // What each net had, by corner name: a corner that keeps its name
        // keeps its unchanged nets clean.
        std::map<std::string, std::unordered_map<netlist::Index, std::shared_ptr<const NetRc>>> before;
        for (Corner &corner : corners_)
            before[corner.name] = std::move(corner.nets);
        incoming_.clear();
        by_net_.clear();
        skipped_.clear();
        loose_.clear();
        read_corners(root);
        const auto each = [&](std::size_t n, const std::function<void(std::size_t, std::size_t)> &body)
        {
            if (executor)
                executor->parallel_for(n, 256, body);
            else
                body(0, n);
        };
        // Looked at in parallel, and entered in order.
        const std::vector<le::NetParasiticsId> ids = root.get_net_parasitics_ids();
        {
            std::vector<Read> found(ids.size());
            each(ids.size(), [&](std::size_t begin, std::size_t end) { for (std::size_t i = begin; i < end; ++i) found[i] = read(root, ids[i]); });
            objects_.reserve(ids.size());
            by_net_.reserve(ids.size());
            for (Read &one : found)
                enter(std::move(one), messages);
        }
        std::vector<netlist::Index> dirty;
        struct Work
        {
            netlist::Index net;
            const Object *object;
            std::shared_ptr<const NetRc> rc;
            bool loose = false, same = false;
        };
        std::vector<std::vector<Work>> work(corners_.size());
        Places places;
        for (const auto &[k, indices] : by_net_)
            work[k >> 32].push_back({static_cast<netlist::Index>(k & 0xffffffffu), &newest(root, indices, places), nullptr});
        for (std::uint32_t slot = 0; slot < corners_.size(); ++slot)
        {
            Corner &corner = corners_[slot];
            auto old = before.find(corner.name);
            each(work[slot].size(),
                 [&](std::size_t begin, std::size_t end)
                 {
                     for (std::size_t i = begin; i < end; ++i)
                     {
                         Work &w = work[slot][i];
                         w.rc = make(root, corner, *w.object, w.loose);
                         if (old != before.end())
                             if (const auto was = old->second.find(w.net); was != old->second.end())
                                 w.same = w.rc->same_network(*was->second);
                     }
                 });
            corner.nets.reserve(work[slot].size());
            for (Work &w : work[slot])
            {
                note_loose(*w.object, w.loose);
                if (old != before.end())
                    old->second.erase(w.net);
                if (!w.same)
                    dirty.push_back(w.net);
                corner.nets.emplace(w.net, std::move(w.rc));
            }
            if (old != before.end())
            {
                for (const auto &[net, rc] : old->second)
                    dirty.push_back(net);
                before.erase(old);
            }
        }
        for (const auto &[name, nets] : before)
            for (const auto &[net, rc] : nets)
                dirty.push_back(net);
        std::ranges::sort(dirty);
        dirty.erase(std::ranges::unique(dirty).begin(), dirty.end());
        dirty_.insert(dirty_.end(), dirty.begin(), dirty.end());
        for (const auto &[index, object] : objects_before)
            note_neighbours(objects_before, index);
        for (const auto &[index, object] : objects_)
            if (!objects_before.contains(index))
                note_neighbours(objects_before, index);
        drop_dirty();
    }

    void ParasiticCache::update(const le::Root &root, std::span<const le::ChangeLogEntry> changes, util::MessageLog *messages,
                                std::shared_ptr<const netlist::FlatNetlist> netlist, util::Executor *executor)
    {
        std::vector<std::uint32_t> touched;
        // Objects that may be something else in the other netlist.
        std::vector<le::NetParasiticsId> again;
        if (netlist)
        {
            std::unique_lock lock(mutex_);
            const auto other = netlist::difference(*netlist_, *netlist);
            const auto nets = static_cast<netlist::Index>(netlist_->nets().size());
            netlist_ = std::move(netlist);
            if (!other)
            {
                lock.unlock();
                return rebuild(root, messages, executor);
            }
            for (const auto &[index, id] : loose_)
                again.push_back(id);
            const auto on_net = [&](netlist::Index net)
            {
                for (std::uint32_t slot = 0; slot < corners_.size(); ++slot)
                    if (const auto here = by_net_.find(key(slot, net)); here != by_net_.end())
                        for (const std::uint32_t index : here->second)
                            again.push_back(objects_.at(index).id);
            };
            for (const netlist::Index net : other->other_nets)
                on_net(net);
            for (netlist::Index net = other->nets; net < nets; ++net)
                on_net(net);
            for (const le::NetParasiticsId id : again)
                touched.push_back(id.index);
        }
        for (const le::ChangeLogEntry &change : changes)
        {
            if (change.klass == le::ChangeKlass::RcCorner
                || (change.klass == le::ChangeKlass::NetParasitics && change.op == le::ChangeOp::BULK))
                return rebuild(root, messages, executor);
            if (change.klass == le::ChangeKlass::NetParasitics)
                touched.push_back(change.index);
        }
        if (touched.empty())
            return;
        std::ranges::sort(touched);
        touched.erase(std::ranges::unique(touched).begin(), touched.end());
        std::unique_lock lock(mutex_);
        std::set<std::pair<std::uint32_t, netlist::Index>> affected;
        std::unordered_map<std::uint32_t, Object> before;
        auto note_others = [&](const std::vector<std::uint32_t> &others)
        {
            for (std::uint32_t other : others)
                if (auto it = objects_.find(other); it != objects_.end())
                    affected.insert({it->second.corner, it->second.net});
        };
        for (std::uint32_t index : touched)
        {
            if (auto it = objects_.find(index); it != objects_.end())
            {
                affected.insert({it->second.corner, it->second.net});
                note_others(it->second.others);
                before.emplace(index, it->second);
                forget_object(index);
            }
            skipped_.erase(index);
            loose_.erase(index);
        }
        // Read what is at each touched index now (an update, or a new object).
        for (const le::ChangeLogEntry &change : changes)
            if (change.klass == le::ChangeKlass::NetParasitics && change.op != le::ChangeOp::DELETE && !objects_.contains(change.index))
            {
                const le::NetParasiticsId id{change.index, change.generation};
                if (!root.get_net_parasitics(id))
                    continue;
                read_object(root, id, messages);
                if (auto it = objects_.find(change.index); it != objects_.end())
                {
                    affected.insert({it->second.corner, it->second.net});
                    note_others(it->second.others);
                }
            }
        for (const le::NetParasiticsId id : again)
            if (!objects_.contains(id.index) && root.get_net_parasitics(id))
            {
                // (Said before of those that weren't read then either.)
                read_object(root, id, before.contains(id.index) ? messages : nullptr);
                if (const auto it = objects_.find(id.index); it != objects_.end())
                {
                    affected.insert({it->second.corner, it->second.net});
                    note_others(it->second.others);
                }
            }
        Places places;
        for (const auto &[slot, net] : affected)
            refresh(root, slot, net, places);
        for (const std::uint32_t index : touched)
            note_neighbours(before, index);
        drop_dirty();
    }

    void ParasiticCache::drop_dirty()
    {
        if (dirty_.size() <= 2 * netlist_->nets().size())
            return;
        dirty_.clear();
        ++epoch_;
    }

    std::optional<std::vector<netlist::Index>> ParasiticCache::changed_since(Position &position) const
    {
        std::shared_lock lock(mutex_);
        const Position from = std::exchange(position, Position{epoch_, dirty_.size()});
        if (from.epoch != epoch_)
            return std::nullopt;
        std::vector<netlist::Index> out(dirty_.begin() + static_cast<std::ptrdiff_t>(from.seen), dirty_.end());
        // (Nets that are gone from the netlist.)
        std::erase_if(out, [&](netlist::Index net) { return net >= netlist_->nets().size(); });
        std::ranges::sort(out);
        out.erase(std::ranges::unique(out).begin(), out.end());
        return out;
    }

    std::shared_ptr<const NetRc> ParasiticCache::find(netlist::Index net, le::RcCornerId corner) const
    {
        std::shared_lock lock(mutex_);
        auto slot = corner_slot_.find(corner.index);
        if (slot == corner_slot_.end() || corners_[slot->second].id != corner)
            return nullptr;
        const auto &nets = corners_[slot->second].nets;
        auto it = nets.find(net);
        return it == nets.end() ? nullptr : it->second;
    }

    std::vector<le::RcCornerId> ParasiticCache::corners() const
    {
        std::shared_lock lock(mutex_);
        std::vector<le::RcCornerId> out;
        for (const Corner &c : corners_)
            out.push_back(c.id);
        return out;
    }

    std::optional<le::RcCornerId> ParasiticCache::corner(std::string_view name) const
    {
        std::shared_lock lock(mutex_);
        for (const Corner &c : corners_)
            if (c.name == name)
                return c.id;
        return std::nullopt;
    }

    netlist::Index ParasiticCache::net_of(le::NetParasiticsId id) const
    {
        std::shared_lock lock(mutex_);
        auto it = objects_.find(id.index);
        return it == objects_.end() || it->second.id != id ? netlist::none : it->second.net;
    }

    std::vector<netlist::Index> ParasiticCache::neighbours(netlist::Index net, le::RcCornerId corner) const
    {
        std::shared_lock lock(mutex_);
        std::vector<netlist::Index> out;
        const auto slot = corner_slot_.find(corner.index);
        if (slot == corner_slot_.end() || corners_[slot->second].id != corner)
            return out;
        const auto same = by_net_.find(key(slot->second, net));
        if (same == by_net_.end())
            return out;
        const auto add = [&](const std::vector<std::uint32_t> &indices)
        {
            for (const std::uint32_t index : indices)
                if (const auto it = objects_.find(index); it != objects_.end())
                    out.push_back(it->second.net);
        };
        for (const std::uint32_t index : same->second)
        {
            add(objects_.at(index).others);
            if (const auto in = incoming_.find(index); in != incoming_.end())
                add(in->second);
        }
        return out;
    }

    std::size_t ParasiticCache::skipped() const
    {
        std::shared_lock lock(mutex_);
        return skipped_.size();
    }
}
