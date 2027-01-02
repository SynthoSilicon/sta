#pragma once
// Timing for other extensions (docs/API.md): bring it up to date, then read
// slacks, arrivals and delays from results that never change.
//
//     auto timing = sta::Timing::of(ctx);        // your ExtensionContext
//     auto results = timing->update();           // no view open on this thread
//     auto slack = results->slack(*results->pin("u1/A"), sta::Analysis::setup);
//
// Times are in seconds, capacitances in farads. What sta_run stores
// (StaPath, StaViolation, ...) is read through Layout Engine's database API and needs
// none of this.

#include "sta/error.hpp"

#include <le/extension.hpp>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sta
{
    enum class Analysis : std::uint8_t
    {
        hold,  ///< the earliest arrivals: hold, removal
        setup, ///< the latest ones: setup, recovery, output delays
    };
    enum class Transition : std::uint8_t
    {
        rise,
        fall,
    };

    /// @brief A leaf cell's pin or a port of the top design, by its number: 0 to
    /// TimingResults::pin_count() - 1. Good for the results it is from, and for others
    /// that have the same_pins().
    struct Pin
    {
        std::uint32_t index = 0;
        auto operator<=>(const Pin &) const = default;
    };

    /// @brief What arrives at a pin from one edge of one clock. Where exceptions
    /// treat some of its paths apart, those have one of their own.
    struct PinArrival
    {
        /// @brief The launching clock; empty for data that no clock launches.
        std::string clock;
        /// @brief Which of that clock's edges.
        Transition launch = Transition::rise;
        /// @brief The clock itself, used as data.
        bool clock_as_data = false;
        /// @brief The transition at the pin.
        Transition transition = Transition::rise;
        /// @brief After the launching edge: the latest for setup, the earliest for hold.
        double arrival = 0;
        /// @brief The latest it may be, or for hold the earliest; none where nothing checks it.
        std::optional<double> required;
    };

    /// @brief The delay to a pin from one before it, through a cell or along a net.
    struct PinDelay
    {
        Pin from;
        Transition from_transition = Transition::rise;
        Transition transition = Transition::rise;
        /// @brief Along a net; else through a cell.
        bool net = false;
        /// @brief Before derates and what an override adds.
        double delay = 0;
        /// @brief The transition time it gives at the pin, between the thresholds of the options
        /// transition_lower_pct and transition_upper_pct.
        double slew = 0;
        /// @brief The part of `delay` that is crosstalk.
        double crosstalk = 0;
    };

    struct SlackSummary
    {
        std::size_t endpoints = 0;
        std::size_t failing = 0;
        /// @brief None without endpoints.
        std::optional<double> worst;
        /// @brief The sum of the endpoints' negative slacks.
        double total_negative = 0;
    };
    struct GroupSummary
    {
        /// @brief The path group's number in this scenario, as EndpointSlack has it.
        int group = 0;
        std::string name;
        SlackSummary slack;
    };
    struct EndpointSlack
    {
        Pin pin;
        /// @brief The path group (TimingResults::groups()).
        int group = 0;
        double slack = 0;
    };

    /// @brief The worst slacks near a cell, with the cell it has and with another
    /// (Timing::estimate_resize()).
    struct ResizeEstimate
    {
        /// @brief None where no checked path goes.
        struct Slack
        {
            std::optional<double> now;
            std::optional<double> resized;
        };
        Slack setup;
        Slack hold;
    };

    /// @brief The timing of some scenarios as it was at one moment. Nothing changes it, and it
    /// takes no lock: read it from any thread, with or without a view open. Copies share
    /// the same data. An update while somebody holds results can't reuse their
    /// memory and is slower: let go of them before the next edit.
    ///
    /// A scenario that isn't one of scenarios() has no values.
    class TimingResults
    {
    public:
        /// @brief Every scenario timed, in the order they were made.
        std::span<const le::StaScenarioId> scenarios() const;
        /// @brief The design timed.
        le::DesignId design() const;

        /// @brief The pins and ports there are: Pin{0} and on. Some may be of a cell deleted since
        /// the design was linked: on no net, without timing, and with no pin_id().
        std::size_t pin_count() const;
        /// @brief By its full name, `u1/A`, or a port's.
        std::optional<Pin> pin(std::string_view name) const;
        /// @brief A leaf cell's pin at its place in the hierarchy.
        std::optional<Pin> pin(const le::OccurrenceOf<le::PinId> &pin) const;
        std::optional<Pin> port(le::PortId port) const;
        std::string name(Pin pin) const;
        /// @brief Its database Pin and place; an invalid id for a port, and for a pin that has none
        /// or is deleted.
        le::OccurrenceOf<le::PinId> pin_id(Pin pin) const;
        /// @brief Its database Port; invalid for a cell's pin.
        le::PortId port_id(Pin pin) const;
        /// @brief Whether a Pin of either means the same in the other: when only cells,
        /// constraints or parasitics changed between them.
        bool same_pins(const TimingResults &other) const;

        /// @brief The worst slack of the paths through a pin, in one scenario or in them all. It is a
        /// bound that no path is worse than: clock reconvergence pessimism is still in it, which
        /// endpoints() is without. None where no checked path goes, and on a clock's own network.
        std::optional<double> slack(Pin pin, Analysis analysis, le::StaScenarioId scenario) const;
        std::optional<double> slack(Pin pin, Analysis analysis) const;
        /// @brief What arrives at a pin as data. Empty on a clock's own network.
        std::vector<PinArrival> arrivals(Pin pin, Analysis analysis, le::StaScenarioId scenario) const;
        /// @brief The transition time at a pin: the slowest for setup, the quickest for hold. 0 where
        /// nothing arrives.
        std::optional<double> slew(Pin pin, Analysis analysis, Transition transition, le::StaScenarioId scenario) const;
        /// @brief The capacitance a pin drives, wire and pins; none for one that drives no net.
        std::optional<double> load(Pin pin, Analysis analysis, Transition transition, le::StaScenarioId scenario) const;
        /// @brief Every delay to a pin.
        std::vector<PinDelay> delays_to(Pin pin, Analysis analysis, le::StaScenarioId scenario) const;

        /// @brief Of all endpoints, each with its worst slack.
        SlackSummary summary(Analysis analysis, le::StaScenarioId scenario) const;
        /// @brief Of each path group with endpoints.
        std::vector<GroupSummary> groups(Analysis analysis, le::StaScenarioId scenario) const;
        /// @brief Each endpoint's worst slack in each path group, in the order of the pins.
        std::vector<EndpointSlack> endpoints(Analysis analysis, le::StaScenarioId scenario) const;

        struct Data;
        /// @brief For sta itself.
        explicit TimingResults(std::shared_ptr<const Data> data) : data_(std::move(data)) {}

    private:
        friend class Timing;
        std::shared_ptr<const Data> data_;
    };

    /// @brief A session's timing. Cheap to make and to copy.
    class Timing
    {
    public:
        /// @brief Of the session `ctx` is on, whichever extension's it is. An error when sta isn't built in.
        static Result<Timing> of(const le::ext::ExtensionContext &ctx);
        static Timing of(LeHandle *session);

        /// @brief Brings the active scenarios' timing up to date with the database, only where
        /// something changed, and gives it. Makes the default scenario if there is none. Opens
        /// views itself: never call it with one open on this thread, where it would wait for ever
        /// (debug builds of Layout Engine stop and say so). Calls the listeners.
        Result<TimingResults> update();
        /// @brief The same with a view that is open, made by an ExtensionContext. It needs a scenario, and
        /// calls no listener.
        Result<TimingResults> update(const le::ext::ReadView &view);
        /// @brief sta_run with its arguments (docs/COMMANDS.md): also stores a StaSnapshot with paths, violations
        /// and so on, and gives it. Like update(), without a view open.
        Result<le::StaSnapshotId> run(std::span<const std::string> args = {});

        /// @brief Whether nothing that timing depends on has changed since. Works nothing out.
        bool up_to_date(const TimingResults &results, const le::ext::ReadView &view) const;

        /// @brief What another cell, `lib_cell`, in the place of `pin`'s would do to the slack near it, without
        /// changing anything. It has to have the same pins and functions. The delays of the cell, of what drives
        /// it and of everything on its nets are worked out as an update would, and the
        /// transition times they give one cell further. It is an estimate: beyond that, and in
        /// the clocks and in crosstalk, everything is taken to stay as it is. Not for a cell in a clock's network.
        ///
        /// `results` must be up_to_date(). `view` is an open one, made by an ExtensionContext; several
        /// threads may ask at once.
        Result<ResizeEstimate> estimate_resize(const TimingResults &results, const le::ext::ReadView &view, Pin pin, std::string_view lib_cell,
                                               le::StaScenarioId scenario) const;

        /// @brief Calls `updated` with the results after each update(), run() or sta_run that timed something
        /// it hasn't been given yet: on the thread that updated and with no lock held, so it
        /// may open views. It isn't called for an update that it makes itself.
        using Listener = std::function<void(const TimingResults &)>;
        using ListenerId = std::uint64_t;
        ListenerId on_update(Listener updated);
        void remove_listener(ListenerId id);

    private:
        explicit Timing(le::ext::ExtensionContext ctx) : ctx_(std::move(ctx)) {}
        le::ext::ExtensionContext ctx_; // sta's own
    };
}
