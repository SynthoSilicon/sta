#include "engine/engine.hpp"

#include "model/analysis.hpp"
#include "sta/sta.hpp"

namespace sta
{
    void Engine::note_changes(const le::ext::MutationEvent &event)
    {
        changes_.note(event);
        bool library = event.everything, updated = event.everything, netlist = event.everything;
        for (const le::ChangeLogEntry &change : event.changes)
        {
            if (incremental::is_library_class(change.klass))
            {
                library = true;
                if (change.op == le::ChangeOp::UPDATE || change.op == le::ChangeOp::NOTE)
                    updated = true;
            }
            netlist = netlist || incremental::is_netlist_class(change.klass);
        }
        if (netlist || library)
        {
            std::lock_guard lock(netlist_mutex_);
            netlist_dirty_ = true;
        }
        if (!library)
            return;
        std::lock_guard lock(libraries_mutex_);
        libraries_dirty_ = true;
        libraries_updated_ = libraries_updated_ || updated;
    }

    std::shared_ptr<const liberty::CompiledLibraries> Engine::libraries(const le::Root &root)
    {
        std::lock_guard lock(libraries_mutex_);
        if (libraries_dirty_ || !libraries_)
        {
            libraries_ = liberty::CompiledLibraries::compile(root, libraries_.get(), libraries_updated_);
            libraries_dirty_ = false;
            libraries_updated_ = false;
        }
        return libraries_;
    }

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

    std::shared_ptr<Engine> engine(le::ext::ExtensionContext &ctx)
    {
        return ctx.with_data<SessionHolder>(
            [](SessionHolder &holder)
            {
                if (!holder.engine)
                    holder.engine = std::make_shared<Engine>();
                return holder.engine;
            });
    }

    std::shared_ptr<Engine> existing_engine(le::ext::ExtensionContext &ctx)
    {
        return ctx.with_data<SessionHolder>([](SessionHolder &holder) { return holder.engine; });
    }

    void reset(le::ext::ExtensionContext &ctx)
    {
        // Queries already running keep their shared_ptr to the old engine
        // and finish on it; the next one gets the new engine.
        auto fresh = std::make_shared<Engine>();
        ctx.with_data<SessionHolder>([&](SessionHolder &holder) { holder.engine = std::move(fresh); });
    }
}
