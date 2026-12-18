#include "engine/engine.hpp"

#include "sta/sta.hpp"

namespace sta
{
    void Engine::note_changes(const le::ext::MutationEvent &event)
    {
        changes_.note(event);
        bool library = event.everything, updated = event.everything;
        for (const le::ChangeLogEntry &change : event.changes)
            if (incremental::is_library_class(change.klass))
            {
                library = true;
                if (change.op == le::ChangeOp::UPDATE || change.op == le::ChangeOp::NOTE)
                    updated = true;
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
