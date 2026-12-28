#pragma once
// Which supplies are on in a mode, and what voltage each has at a corner (plan
// §5.11.3). A mode's power state says the first; a corner's own voltages, the
// mode's set_voltage and the state's nominal voltages, in that order, the second.

#include "upf/supplies.hpp"
#include "util/error.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace sta::power
{
    /// @brief What a power state says of a supply.
    struct SupplyState
    {
        enum class Status : std::uint8_t
        {
            unknown, ///< nothing says: taken as on
            on,
            off,
        };
        Status status = Status::unknown;
        /// @brief Its nominal voltage and its range, where the state gives them.
        std::optional<double> voltage, min, max;
        bool operator==(const SupplyState &) const = default;
    };

    /// @brief The state of every supply in one power state. Immutable.
    class PowerState
    {
    public:
        /// @brief The state called `name`: a row of a power state table (`TABLE.STATE`) or a
        /// state of a domain or supply set (`OBJECT.STATE`); or just `STATE`, where one has it.
        /// STA-UPF-010 for no such state or several, STA-UPF-011 for one that contradicts
        /// itself. A power switch's output without a state of its own is as its inputs are.
        static Result<std::shared_ptr<const PowerState>> build(const le::Root &root, std::shared_ptr<const Supplies> supplies, const std::string &name);

        /// @brief Every state there is; not those that build() refuses.
        static std::vector<std::shared_ptr<const PowerState>> all(const le::Root &root, const std::shared_ptr<const Supplies> &supplies);

        const std::string &name() const { return name_; }
        const std::shared_ptr<const Supplies> &supplies() const { return supplies_; }
        const SupplyState &of(Index supply) const { return states_[supply]; }
        bool off(Index supply) const { return supply != none && states_[supply].status == SupplyState::Status::off; }
        /// @brief Whether what a signal pin or port switches between is off.
        bool off(const Rails &rails) const { return off(rails.power) || off(rails.ground); }
        bool any_off() const { return any_off_; }
        /// @brief file:line of the UPF command that made the state.
        const std::string &source() const { return source_; }
        /// @brief file:line of the command that made the state a supply's status is from: this one,
        /// or one it names; for a switched supply that of its input. Empty where nothing says it.
        const std::string &source(Index supply) const { return sources_[supply]; }
        /// @brief A state of a supply set, which others are usually made of.
        bool of_supply_set() const { return of_supply_set_; }

    private:
        friend class StateReader;
        std::string name_;
        std::shared_ptr<const Supplies> supplies_;
        std::vector<SupplyState> states_;
        std::string source_;
        std::vector<std::string> sources_; // by supply
        bool any_off_ = false;
        bool of_supply_set_ = false;
    };

    struct SupplyVoltage
    {
        enum class Origin : std::uint8_t
        {
            unknown,
            corner,      ///< the corner's StaSupplyVoltage
            sdc,         ///< set_voltage
            power_state,
        };
        /// @brief Volts for early and for late analysis; none where nothing says.
        std::array<std::optional<double>, 2> volts;
        Origin origin = Origin::unknown;
        /// @brief The switched supply it is taken from; none for its own.
        Index from = none;
        bool operator==(const SupplyVoltage &) const = default;
    };

    /// @brief The voltage of each supply for a mode at a corner. `state` is null for a mode
    /// without a power state. An off supply has none. A switched supply that neither the corner
    /// nor SDC names has its input's, where they name that one or it has none at all. Names that
    /// aren't a supply's go to `messages` (STA-UPF-012).
    std::vector<SupplyVoltage> voltages(const le::Root &root, const Supplies &supplies, const PowerState *state, le::StaModeId mode, le::StaCornerId corner,
                                        util::MessageLog *messages = nullptr);
}
