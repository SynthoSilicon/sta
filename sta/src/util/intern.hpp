#pragma once
// String interning: equal strings share one id and one copy. Not
// synchronized: one owner fills a pool (a library builder, the netlist
// linker), and readers use it once filled.

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace sta::util
{
    class StringPool
    {
    public:
        using Id = std::uint32_t;

        /// @brief The id of `text`, adding it if new. Ids are dense, from 0.
        Id intern(std::string_view text);
        /// @brief The id of `text` if it was interned.
        std::optional<Id> find(std::string_view text) const;
        /// @brief The text of an id; valid as long as the pool lives.
        std::string_view str(Id id) const { return strings_[id]; }
        std::size_t size() const { return strings_.size(); }

    private:
        std::deque<std::string> strings_;  // stable addresses for the views below
        std::unordered_map<std::string_view, Id> ids_;
    };
}
