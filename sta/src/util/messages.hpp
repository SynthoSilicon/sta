#pragma once
// Diagnostics (plan §4.5): ids STA-<AREA>-<nnn>, a per-id print limit,
// suppression and counts. Thread-safe: parallel tasks report into it.

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sta::util
{
    enum class Severity
    {
        info,
        warning,
        error,
    };

    std::string_view severity_name(Severity severity);

    /// @brief What happened with one message id.
    struct MessageCount
    {
        std::string id;
        Severity severity = Severity::info;
        std::uint64_t count = 0;    // every report
        std::uint64_t printed = 0;  // reports that were printed
        std::string first_text;
        std::string first_source;
    };

    class MessageLog
    {
    public:
        using Sink = std::function<void(const std::string &line)>;
        static constexpr std::uint64_t default_limit = 100;

        /// @brief Whether `id` is a well-formed STA id (`STA-SDC-012`), with
        /// one of the areas of plan §4.5.
        static bool valid_id(std::string_view id);

        /// @brief Where printed lines go. Without a sink they are kept for
        /// take_output().
        void set_sink(Sink sink);

        /// @brief Counts a message and prints it unless it is suppressed or
        /// over its limit. `source` is `file:line` when there is one. Returns
        /// whether it was printed.
        bool report(std::string_view id, Severity severity, std::string_view text, std::string_view source = {});

        void suppress(std::string_view id);
        void unsuppress(std::string_view id);
        bool suppressed(std::string_view id) const;
        /// @brief The print limit of every id without its own.
        void set_limit(std::uint64_t limit);
        /// @brief The print limit of one id.
        void set_limit(std::string_view id, std::uint64_t limit);
        std::uint64_t limit(std::string_view id) const;

        /// @brief Every id reported so far, sorted by id.
        std::vector<MessageCount> counts() const;
        std::optional<MessageCount> count(std::string_view id) const;
        /// @brief Total reports of a severity.
        std::uint64_t total(Severity severity) const;

        /// @brief Printed lines kept since the last call (when no sink is set).
        std::vector<std::string> take_output();

        /// @brief The `sta_report_messages` table.
        std::string report_text() const;

    private:
        void emit(const std::string &line);

        mutable std::mutex mutex_;
        Sink sink_;
        std::vector<std::string> output_;
        std::map<std::string, MessageCount, std::less<>> counts_;
        std::map<std::string, std::uint64_t, std::less<>> limits_;
        std::map<std::string, bool, std::less<>> suppressed_;
        std::uint64_t default_limit_ = default_limit;
    };
}
