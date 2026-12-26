#include "results/messages.hpp"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace sta::results
{
    namespace
    {
        int narrow(std::uint64_t n) { return static_cast<int>(std::min<std::uint64_t>(n, std::numeric_limits<int>::max())); }

        le::StaMessageSeverity stored(util::Severity severity)
        {
            switch (severity)
            {
            case util::Severity::info:
                return le::StaMessageSeverity::INFO;
            case util::Severity::warning:
                return le::StaMessageSeverity::WARNING;
            case util::Severity::error:
                return le::StaMessageSeverity::ERROR;
            }
            return {};
        }

        std::map<std::string, le::StaMessageData> wanted(const util::MessageLog &log)
        {
            std::map<std::string, le::StaMessageData> out;
            for (util::MessageCount &m : log.counts())
            {
                const bool muted = log.suppressed(m.id);
                const int limit = narrow(log.limit(m.id));
                out.emplace(m.id, le::StaMessageData{.name = m.id, .severity = stored(m.severity), .count = narrow(m.count), .printed = narrow(m.printed), .first_text = std::move(m.first_text),
                                                     .first_source = std::move(m.first_source), .muted = muted, .limit = limit});
            }
            return out;
        }

        bool same(const le::StaMessageData &a, const le::StaMessageData &b)
        {
            return a.severity == b.severity && a.count == b.count && a.printed == b.printed && a.first_text == b.first_text && a.first_source == b.first_source && a.muted == b.muted &&
                   a.limit == b.limit;
        }

        struct Difference
        {
            std::vector<le::StaMessageId> gone;
            std::vector<std::pair<le::StaMessageId, le::StaMessageData>> changed;
            std::vector<le::StaMessageData> fresh;
            bool any() const { return !gone.empty() || !changed.empty() || !fresh.empty(); }
        };

        Difference difference(const le::Root &root, std::map<std::string, le::StaMessageData> all)
        {
            Difference out;
            root.for_each_sta_message_id(
                [&](le::StaMessageId id)
                {
                    const le::StaMessageData &here = *root.get_sta_message(id);
                    const auto at = all.find(here.name);
                    if (at == all.end())
                        out.gone.push_back(id);
                    else
                    {
                        if (!same(here, at->second))
                            out.changed.emplace_back(id, std::move(at->second));
                        all.erase(at);
                    }
                });
            for (auto &[name, data] : all)
                out.fresh.push_back(std::move(data));
            return out;
        }
    }

    void store_messages(le::ext::ExtensionContext &ctx, const util::MessageLog &log)
    {
        const std::map<std::string, le::StaMessageData> all = wanted(log);
        {
            const le::ext::ReadView view = ctx.read();
            if (!difference(view.root(), all).any())
                return;
        }
        le::ext::WriteView view = ctx.write();
        Difference d = difference(view.root(), all);
        for (const le::StaMessageId id : d.gone)
            (void)view.delete_sta_message(id);
        for (auto &[id, data] : d.changed)
            (void)view.update_sta_message(id, {.severity = data.severity, .count = data.count, .printed = data.printed, .first_text = std::move(data.first_text),
                                               .first_source = std::move(data.first_source), .muted = data.muted, .limit = data.limit});
        (void)view.create_sta_message_batch(std::move(d.fresh));
    }
}
