#include "util/messages.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <format>
#include <utility>

namespace sta::util
{
    namespace
    {
        constexpr std::array<std::string_view, 14> areas = {"LIB", "LNK", "GRF", "SDC", "UPF", "PAR", "DLY",
                                                              "SRC", "VAR", "SI",  "INC", "RPT", "SPC", "API"};
    }

    std::string_view severity_name(Severity severity)
    {
        switch (severity)
        {
        case Severity::info: return "Info";
        case Severity::warning: return "Warning";
        case Severity::error: return "Error";
        }
        return "";
    }

    bool MessageLog::valid_id(std::string_view id)
    {
        if (!id.starts_with("STA-"))
            return false;
        id.remove_prefix(4);
        const std::size_t dash = id.find('-');
        if (dash == std::string_view::npos || std::ranges::find(areas, id.substr(0, dash)) == areas.end())
            return false;
        const std::string_view number = id.substr(dash + 1);
        return number.size() == 3 && std::ranges::all_of(number, [](char c) { return std::isdigit(static_cast<unsigned char>(c)); });
    }

    void MessageLog::set_sink(Sink sink)
    {
        std::lock_guard lock(mutex_);
        sink_ = std::move(sink);
    }

    void MessageLog::emit(const std::string &line)
    {
        if (sink_)
            sink_(line);
        else
            output_.push_back(line);
    }

    bool MessageLog::report(std::string_view id, Severity severity, std::string_view text, std::string_view source)
    {
        std::lock_guard lock(mutex_);
        auto it = counts_.find(id);
        if (it == counts_.end())
            it = counts_.emplace(std::string(id), MessageCount{std::string(id), severity, 0, 0, std::string(text), std::string(source)}).first;
        MessageCount &entry = it->second;
        ++entry.count;

        const auto quiet = suppressed_.find(id);
        if (quiet != suppressed_.end() && quiet->second)
            return false;
        const auto own = limits_.find(id);
        const std::uint64_t limit = own != limits_.end() ? own->second : default_limit_;
        if (entry.printed >= limit)
            return false;

        ++entry.printed;
        std::string line = source.empty() ? std::format("[{}] {}: {}", id, severity_name(severity), text)
                                          : std::format("{}: [{}] {}: {}", source, id, severity_name(severity), text);
        emit(line);
        if (entry.printed == limit)
            emit(std::format("[{}] Info: limit of {} reached; further messages with this id are only counted "
                             "(sta_report_messages)",
                             id, limit));
        return true;
    }

    void MessageLog::suppress(std::string_view id)
    {
        std::lock_guard lock(mutex_);
        suppressed_[std::string(id)] = true;
    }

    void MessageLog::unsuppress(std::string_view id)
    {
        std::lock_guard lock(mutex_);
        suppressed_.erase(std::string(id));
    }

    bool MessageLog::suppressed(std::string_view id) const
    {
        std::lock_guard lock(mutex_);
        const auto it = suppressed_.find(id);
        return it != suppressed_.end() && it->second;
    }

    void MessageLog::set_limit(std::uint64_t limit)
    {
        std::lock_guard lock(mutex_);
        default_limit_ = limit;
    }

    void MessageLog::set_limit(std::string_view id, std::uint64_t limit)
    {
        std::lock_guard lock(mutex_);
        limits_[std::string(id)] = limit;
    }

    std::uint64_t MessageLog::limit(std::string_view id) const
    {
        std::lock_guard lock(mutex_);
        const auto it = limits_.find(id);
        return it != limits_.end() ? it->second : default_limit_;
    }

    std::vector<MessageCount> MessageLog::counts() const
    {
        std::lock_guard lock(mutex_);
        std::vector<MessageCount> result;
        result.reserve(counts_.size());
        for (const auto &[id, entry] : counts_)
            result.push_back(entry);
        return result;
    }

    std::optional<MessageCount> MessageLog::count(std::string_view id) const
    {
        std::lock_guard lock(mutex_);
        const auto it = counts_.find(id);
        if (it == counts_.end())
            return std::nullopt;
        return it->second;
    }

    std::uint64_t MessageLog::total(Severity severity) const
    {
        std::lock_guard lock(mutex_);
        std::uint64_t sum = 0;
        for (const auto &[id, entry] : counts_)
            if (entry.severity == severity)
                sum += entry.count;
        return sum;
    }

    std::vector<std::string> MessageLog::take_output()
    {
        std::lock_guard lock(mutex_);
        return std::exchange(output_, {});
    }

    std::string MessageLog::report_text() const
    {
        const std::vector<MessageCount> all = counts();
        if (all.empty())
            return "No messages.\n";
        std::string text = std::format("{:<14} {:<8} {:>10} {:>10}  {}\n", "Id", "Severity", "Count", "Printed", "First message");
        for (const MessageCount &entry : all)
        {
            std::string first = entry.first_source.empty() ? entry.first_text : entry.first_source + ": " + entry.first_text;
            if (suppressed(entry.id))
                first += " (suppressed)";
            text += std::format("{:<14} {:<8} {:>10} {:>10}  {}\n", entry.id, severity_name(entry.severity), entry.count, entry.printed, first);
        }
        return text;
    }
}
