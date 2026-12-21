#include "engine/engine.hpp"

#include "model/scenario.hpp"

#include "model/analysis.hpp"
#include "sta/sta.hpp"

#include <algorithm>
#include <span>

namespace sta
{
    void Engine::note_changes(const le::ext::MutationEvent &event)
    {
        changes_.note(event);
        bool library = event.everything, netlist = event.everything;
        for (const le::ChangeLogEntry &change : event.changes)
        {
            library = library || liberty::is_library_class(change.klass);
            netlist = netlist || incremental::is_netlist_class(change.klass);
        }
        {
            std::lock_guard lock(sdc_mutex_);
            if (event.everything)
            {
                sdc_.clear();
                sdc_log_.clear();
            }
            else
                for (const le::ChangeLogEntry &change : event.changes)
                    if (incremental::is_constraint_class(change.klass))
                        sdc_log_.push_back(change);
            if (sdc_log_.size() > incremental::ChangeTracker::max_entries)
            {
                sdc_.clear();
                sdc_log_.clear();
            }
        }
        if (netlist || library)
        {
            std::lock_guard lock(netlist_mutex_);
            netlist_dirty_ = true;
        }
        {
            std::lock_guard lock(parasitics_mutex_);
            if (event.everything)
                parasitics_everything_ = true;
            else
                for (const le::ChangeLogEntry &change : event.changes)
                    if (incremental::is_parasitics_class(change.klass))
                        parasitics_log_.push_back(change);
            if (parasitics_log_.size() > incremental::ChangeTracker::max_entries)
                parasitics_everything_ = true;
            if (parasitics_everything_)
                parasitics_log_.clear();
        }
    }

    Result<std::shared_ptr<parasitics::ParasiticCache>> Engine::parasitics(const le::ReadView &view)
    {
        auto linked = netlist(view);
        if (!linked)
            return std::unexpected(linked.error());
        std::lock_guard lock(parasitics_mutex_);
        if (!parasitics_ || parasitics_->netlist_ptr() != *linked)
        {
            parasitics_ = std::make_shared<parasitics::ParasiticCache>(*linked);
            parasitics_->rebuild(view.root(), &messages_);
        }
        else if (parasitics_everything_)
            parasitics_->rebuild(view.root(), &messages_);
        else if (!parasitics_log_.empty())
            parasitics_->update(view.root(), parasitics_log_, &messages_);
        parasitics_log_.clear();
        parasitics_everything_ = false;
        return parasitics_;
    }

    std::shared_ptr<const liberty::CompiledLibraries> Engine::libraries(const le::Root &root) { return liberty::libraries(liberty_, root); }

    namespace
    {
        netlist::LinkOptions link_options(const le::ReadView &view)
        {
            const le::Root &root = view.root();
            const le::StaAnalysisData options = model::options(root);
            netlist::LinkOptions link{.top = options.top, .allow_black_boxes = options.link_allow_black_boxes};
            if (!root.get_design(link.top))
                link.top = netlist::default_top(root, view.current_layout(), view.current_schematic());
            link.layout = root.get_design_layout(link.top);
            return link;
        }
    }

    Result<std::shared_ptr<const netlist::FlatNetlist>> Engine::netlist(const le::ReadView &view)
    {
        {
            std::lock_guard lock(netlist_mutex_);
            if (netlist_ && !netlist_dirty_ && netlist_->top() == link_options(view).top)
                return netlist_;
        }
        return link(view);
    }

    Result<std::shared_ptr<const netlist::FlatNetlist>> Engine::link(const le::ReadView &view)
    {
        auto compiled = libraries(view.root());
        std::lock_guard lock(netlist_mutex_);
        auto linked = netlist::FlatNetlist::link(view.root(), std::move(compiled), link_options(view), &messages_);
        if (!linked)
            return std::unexpected(linked.error());
        netlist_ = *linked;
        netlist_dirty_ = false;
        return netlist_;
    }

    std::shared_ptr<const netlist::FlatNetlist> Engine::linked_netlist()
    {
        std::lock_guard lock(netlist_mutex_);
        return netlist_;
    }

    Result<std::shared_ptr<const graph::TimingGraph>> Engine::graph(const le::ReadView &view)
    {
        auto linked = netlist(view);
        if (!linked)
            return std::unexpected(linked.error());
        std::lock_guard lock(graph_mutex_);
        if (!graph_ || graph_->netlist_ptr() != *linked)
        {
            graph_ = graph::TimingGraph::build(*linked);
            graph_->levelize({}, &messages_);
        }
        return std::shared_ptr<const graph::TimingGraph>(graph_);
    }

    Result<std::shared_ptr<const graph::CornerBinding>> Engine::corner_binding(const le::ReadView &view, le::StaCornerId corner, bool late)
    {
        const le::StaCornerData *data = view.root().get_sta_corner(corner);
        if (!data)
            return fail("STA-SCN-007", "the corner doesn't exist");
        auto timing = graph(view);
        if (!timing)
            return std::unexpected(timing.error());
        const auto libs = libraries(view.root());
        auto chosen = model::corner_libraries(*data, *libs, late);
        if (!chosen)
            return std::unexpected(chosen.error());
        std::lock_guard lock(binding_mutex_);
        BindingCache &cache = bindings_[{corner.index, late}];
        // Library pointers are only compared while `libs` holds them.
        if (!cache.binding || cache.generation != corner.generation || cache.graph != *timing || cache.libraries != *chosen
            || cache.libs != libs)
        {
            auto bound = graph::bind_corners(**timing, {*chosen}, &messages_);
            cache = {corner.generation, *timing, *chosen, libs, std::make_shared<const graph::CornerBinding>(std::move(bound.front()))};
        }
        return cache.binding;
    }

    std::shared_ptr<const sdc::CompiledSdc> Engine::compiled_sdc(const le::ReadView &view, le::StaModeId mode)
    {
        if (!view.root().get_sta_mode(mode))
            return nullptr;
        std::shared_ptr<const netlist::FlatNetlist> linked;
        if (auto found = netlist(view))
            linked = *found;
        std::lock_guard lock(sdc_mutex_);
        SdcCache &cache = sdc_[mode.index];
        if (!cache.compiled || cache.compiled->netlist() != linked || cache.compiled->mode() != mode)
            cache.compiled = std::make_shared<const sdc::CompiledSdc>(sdc::CompiledSdc::compile(view.root(), mode, linked));
        else if (cache.seen < sdc_log_.size())
        {
            auto patched = std::make_shared<sdc::CompiledSdc>(*cache.compiled);
            patched->patch(view.root(), std::span(sdc_log_).subspan(cache.seen));
            cache.compiled = std::move(patched);
        }
        cache.seen = sdc_log_.size();
        // Every mode has caught up: the log can start again.
        if (std::ranges::all_of(sdc_, [&](const auto &entry) { return entry.second.seen == sdc_log_.size(); }))
        {
            sdc_log_.clear();
            for (auto &[index, c] : sdc_)
                c.seen = 0;
        }
        return cache.compiled;
    }

    namespace
    {
        // sta depends on liberty, so it is always built in.
        le::ext::ExtensionContext liberty_context(const le::ext::ExtensionContext &ctx) { return ctx.other("liberty").value(); }
    }

    std::shared_ptr<Engine> existing_engine(le::ext::ExtensionContext &ctx)
    {
        return ctx.with_data<SessionHolder>([](SessionHolder &holder) { return holder.engine; });
    }

    std::shared_ptr<Engine> engine(le::ext::ExtensionContext &ctx)
    {
        if (auto existing = existing_engine(ctx))
            return existing;
        // Outside with_data: no other extension's state is reached under its lock.
        le::ext::ExtensionContext liberty = liberty_context(ctx);
        return ctx.with_data<SessionHolder>(
            [&](SessionHolder &holder)
            {
                if (!holder.engine)
                    holder.engine = std::make_shared<Engine>(std::move(liberty));
                return holder.engine;
            });
    }

    void reset(le::ext::ExtensionContext &ctx)
    {
        // Queries already running keep their shared_ptr to the old engine
        // and finish on it; the next one gets the new engine.
        auto fresh = std::make_shared<Engine>(liberty_context(ctx));
        ctx.with_data<SessionHolder>([&](SessionHolder &holder) { holder.engine = std::move(fresh); });
    }
}
