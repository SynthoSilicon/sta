#pragma once
// The next version of an immutable shared result, made from the last one.

#include <atomic>
#include <memory>
#include <utility>

namespace sta::util
{
    /// @brief `result`, to change, when the caller's pointer is the only one to
    /// it; else null. For results made by make_shared<T>, which aren't const objects.
    template <typename T>
    T *sole_owner(const std::shared_ptr<const T> &result)
    {
        if (result.use_count() != 1)
            return nullptr;
        // Pairs with the release of whoever let go of it last.
        std::atomic_thread_fence(std::memory_order_acquire);
        return const_cast<T *>(result.get());
    }

    /// @brief A new object with `previous`' value, to change and share: moved
    /// out of it when the caller held it alone, else a copy, so that whoever
    /// else holds `previous` never sees it change.
    template <typename T>
    std::shared_ptr<T> reuse(std::shared_ptr<const T> previous)
    {
        if (T *own = sole_owner(previous))
            return std::make_shared<T>(std::move(*own));
        return std::make_shared<T>(*previous);
    }
}
