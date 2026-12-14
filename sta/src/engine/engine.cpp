#include "engine/engine.hpp"

#include "sta/sta.hpp"

namespace sta
{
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
