#pragma once
// Which supply feeds each power pin, signal pin and port (plan §5.11.2): worked
// out from the power intent that the upf extension read and from the power pins
// the netlist connects. Which voltage a supply has isn't said here.

#include "netlist/flat_netlist.hpp"
#include "util/messages.hpp"

#include <le/extension.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// Not sta::upf: that would hide the upf extension's own namespace.
namespace sta::power
{
    using netlist::Index;
    using netlist::none;

    /// @brief What is electrically one supply: supply nets, supply ports and
    /// supply sets' functions that are connected to each other. A power switch's
    /// input and output are two.
    struct Supply
    {
        /// @brief Its best known name: a net's or port's nearest the top, else a
        /// supply set function's (`SS.power`).
        std::string name;
        /// @brief Every full name it has, sorted.
        std::vector<std::string> names;
        /// @brief The power switches that feed it, as indices into switches().
        std::vector<Index> switches;
    };

    struct Switch
    {
        le::UpfPowerSwitchId id;
        /// @brief The supply of each input port, in UpfPowerSwitch.input_ports' order; none where the port isn't known.
        std::vector<Index> inputs;
        Index output = none;
    };

    /// @brief Whether a power pin is a ground, by its type or, without one, its voltage.
    bool is_ground(const le::liberty::CompiledPgPin &pin);

    struct Rails
    {
        /// @brief Supplies, or none where that isn't known.
        Index power = none, ground = none;
        bool operator==(const Rails &) const = default;
    };

    struct Domain
    {
        le::UpfPowerDomainId id;
        std::string name;
        /// @brief Its primary supply.
        Rails primary;
    };

    /// @brief An isolation cell with a strategy.
    struct Isolation
    {
        Index instance = none;
        le::UpfIsolationId strategy;
        /// @brief The pin its data comes from, seen through level shifters and other isolation cells; none for no such.
        Index source = none;
    };

    /// @brief What said which supply a power pin has.
    enum class Origin : std::uint8_t
    {
        unknown,
        /// @brief connect_supply_net -pins.
        pin,
        /// @brief connect_supply_net -pg_type or connect_supply_set.
        pg_type,
        netlist,
        /// @brief An isolation, level shifter or retention strategy, a power switch,
        /// or the domain's other supplies.
        strategy,
        domain,
    };

    /// @brief A power pin that the netlist has on another supply than the power intent.
    struct Disagreement
    {
        Index instance = none;
        std::size_t pg_pin = 0;
        /// @brief What the power intent gives it, and the netlist.
        Index said = none, wired = none;
        /// @brief Whether `said` is only its domain's primary supply: the pin has `wired` then. Else
        /// a connection names it, and the pin has `said`.
        bool by_domain = false;
    };

    /// @brief The supplies of one linked netlist. Immutable: share it freely.
    class Supplies
    {
    public:
        /// @brief Works them out. Without power intent only what the netlist
        /// connects has a supply. Problems with the intent go to `messages`.
        static std::shared_ptr<const Supplies> build(const le::Root &root, std::shared_ptr<const netlist::FlatNetlist> netlist,
                                                     std::shared_ptr<const netlist::LeafCells> cells, util::MessageLog *messages = nullptr);

        const std::vector<Supply> &supplies() const { return supplies_; }
        const std::vector<Domain> &domains() const { return domains_; }
        const std::vector<Switch> &switches() const { return switches_; }
        const std::vector<Isolation> &isolations() const { return isolations_; }
        /// @brief In the leaves' order. A netlist net that the power intent doesn't have isn't among them, nor
        /// is a pin that often has another supply than its domain: a backup pin, one of an isolation cell,
        /// level shifter or power switch, or one of an always-on cell without a backup pin.
        const std::vector<Disagreement> &disagreements() const { return disagreements_; }
        /// @brief The supply with this full name; none for no such.
        Index find(const std::string &full_name) const;
        /// @brief A supply's name; empty for none.
        std::string_view name(Index supply) const { return supply == none ? std::string_view() : std::string_view(supplies_[supply].name); }

        /// @brief The domain of a leaf, or of a hierarchical instance (0: the top
        /// design itself), as an index into domains(); none for no domain.
        Index domain(Index instance) const { return instance_domains_.empty() ? none : instance_domains_[instance]; }
        Index hier_domain(Index hier_instance) const { return hier_domains_.empty() ? none : hier_domains_[hier_instance]; }

        /// @brief The supply of a leaf's power pin, by its index in the pg_pins of the
        /// cell the leaf has now; none where it isn't known.
        Index pg_supply(Index instance, std::size_t pg_pin) const { return pg_.empty() ? none : pg_[first_pg_[instance] + pg_pin]; }
        Origin pg_origin(Index instance, std::size_t pg_pin) const { return origins_.empty() ? Origin::unknown : origins_[first_pg_[instance] + pg_pin]; }
        /// @brief The supplies whose voltages a leaf's signal pin or a port switches between.
        Rails rails(Index pin) const;

        const std::shared_ptr<const netlist::FlatNetlist> &netlist() const { return netlist_; }
        const std::shared_ptr<const netlist::LeafCells> &cells() const { return cells_; }

    private:
        friend class Builder;
        std::shared_ptr<const netlist::FlatNetlist> netlist_;
        std::shared_ptr<const netlist::LeafCells> cells_;
        std::vector<Supply> supplies_;
        std::unordered_map<std::string, Index> by_name_;
        std::vector<Domain> domains_;
        std::vector<Switch> switches_;
        std::vector<Isolation> isolations_;
        std::vector<Disagreement> disagreements_;
        // By leaf and by hierarchical instance; empty without domains.
        std::vector<Index> instance_domains_, hier_domains_;
        // A leaf's power pins are pg_[first_pg_[leaf]...]; all empty when no pin has a supply.
        std::vector<Index> first_pg_, pg_;
        std::vector<Origin> origins_;
        // By port, as an index into the netlist's pins.
        std::unordered_map<Index, Rails> ports_;
    };
}
