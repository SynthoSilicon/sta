#include "incremental/change_tracker.hpp"

#include <utility>

namespace sta::incremental
{
    void ChangeTracker::note(const le::ext::MutationEvent &event)
    {
        std::lock_guard lock(mutex_);
        if (pending_.everything)
            return;
        // STA's own classes are classified as they arrive, so the flag survives
        // the entries being dropped below.
        for (const le::ChangeLogEntry &change : event.changes)
            if (change.klass == le::ChangeKlass::StaAnalysis)
                pending_.options_changed = true;
        if (event.everything || pending_.entries.size() + event.changes.size() > max_entries)
        {
            pending_.everything = true;
            pending_.options_changed = true;
            pending_.entries = {};
            return;
        }
        pending_.entries.insert(pending_.entries.end(), event.changes.begin(), event.changes.end());
    }

    Changes ChangeTracker::take()
    {
        std::lock_guard lock(mutex_);
        return std::exchange(pending_, Changes{});
    }

    bool ChangeTracker::empty() const
    {
        std::lock_guard lock(mutex_);
        return !pending_.everything && pending_.entries.empty();
    }

    std::size_t ChangeTracker::size() const
    {
        std::lock_guard lock(mutex_);
        return pending_.entries.size();
    }
}
