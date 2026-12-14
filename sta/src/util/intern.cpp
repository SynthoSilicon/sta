#include "util/intern.hpp"

namespace sta::util
{
    StringPool::Id StringPool::intern(std::string_view text)
    {
        if (const auto it = ids_.find(text); it != ids_.end())
            return it->second;
        const Id id = static_cast<Id>(strings_.size());
        const std::string &stored = strings_.emplace_back(text);
        ids_.emplace(std::string_view(stored), id);
        return id;
    }

    std::optional<StringPool::Id> StringPool::find(std::string_view text) const
    {
        if (const auto it = ids_.find(text); it != ids_.end())
            return it->second;
        return std::nullopt;
    }
}
