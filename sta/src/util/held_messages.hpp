#pragma once
// Diagnostics kept back until it is known that they count: an update that
// gives up is followed by a full run, which says it all itself.

#include "util/messages.hpp"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sta::util
{
    /// @brief One thread's.
    class HeldMessages
    {
    public:
        void report(std::string_view id, Severity severity, std::string text) { held_.push_back({std::string(id), severity, std::move(text)}); }
        /// @brief Reports them all to `log` (null: to nobody), in order.
        void send(MessageLog *log) const
        {
            if (log)
                for (const Held &m : held_)
                    log->report(m.id, m.severity, m.text);
        }
        void clear() { held_.clear(); }

    private:
        struct Held
        {
            std::string id;
            Severity severity;
            std::string text;
        };
        std::vector<Held> held_;
    };
}
