#pragma once
// The engine's view of the core RcCorner and NetParasitics objects (plan
// §5.6): each flat net's RC network at each RC corner, holding the
// objects' shared arrays (nothing copied), with coupling capacitances
// mirrored and de-duplicated, and which nets changed since last asked.

#include "netlist/flat_netlist.hpp"
#include "parasitics/network.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sta::parasitics
{
    /// @brief An RC corner's scale factors (unset fields are 1).
    struct Scales
    {
        double r = 1.0;
        double c = 1.0;
        double cc = 1.0;
        bool operator==(const Scales &) const = default;
    };

    /// @brief A coupling capacitance seen from one net: from its `node` to
    /// node `other_node` of the `other` net's NetParasitics, in farads
    /// (unscaled). `other` is unset for one to neighbours that aren't known,
    /// as before routing.
    struct Coupling
    {
        std::uint32_t node = 0;
        le::NetParasiticsId other;
        std::uint32_t other_node = 0;
        double farads = 0;
        bool operator==(const Coupling &) const = default;
    };

    /// @brief One net's RC network at one RC corner, read from its
    /// NetParasitics. Immutable; share it.
    class NetRc
    {
    public:
        le::NetParasiticsId id;
        le::RcCornerId corner;
        netlist::Index net = netlist::none;
        std::uint32_t node_count = 0;
        le::SharedArray<unsigned int> res_a, res_b, cap_node;
        le::SharedArray<double> res_ohms, cap_farads;
        Scales scales;
        /// @brief (flat pin, node) for each pin and port on the network, by pin.
        std::vector<std::pair<netlist::Index, std::uint32_t>> pin_nodes;
        /// @brief Its coupling capacitances: its own entries, then those other
        /// nets give towards it, without duplicates (same node, other net
        /// and other node: the first wins).
        std::vector<Coupling> couplings;
        /// @brief A reduced pi model given with the network (SPEF `*R_NET`),
        /// scaled.
        std::optional<PiModel> reduced;

        /// @brief The node a flat pin is on.
        std::optional<std::uint32_t> node_of(netlist::Index pin) const;
        /// @brief Ground capacitance per node, scaled, with each coupling
        /// capacitance grounded and multiplied by `coupling_factor`.
        std::vector<double> ground_caps(double coupling_factor) const;
        /// @brief The wire's capacitance: its nodes', or a reduced_only()
        /// net's pi model's.
        double total_capacitance(double coupling_factor) const;
        /// @brief Whether the network is only a reduced pi model: no
        /// resistors or ground capacitances of its own.
        bool reduced_only() const { return reduced && res_a.empty() && cap_node.empty(); }
        Result<Moments> moments(std::uint32_t driver, double coupling_factor, const MomentOptions &options = {}) const;
        /// @brief The moments with `caps[k]` (farads) to ground at node k:
        /// ground_caps() with the pins' capacitances added.
        Result<Moments> moments(std::uint32_t driver, std::span<const double> caps, const MomentOptions &options = {}) const;
        /// @brief The driving-point pi model at `driver`, cached per
        /// (driver, coupling_factor).
        Result<PiModel> pi(std::uint32_t driver, double coupling_factor) const;
        /// @brief The same object, values and scales (arrays compared by
        /// identity: an update stores new ones).
        bool same_network(const NetRc &other) const;

    private:
        mutable std::mutex mutex_;
        mutable std::vector<std::tuple<std::uint32_t, double, PiModel>> pi_cache_;
    };

    /// @brief Thread-safe: queries take a shared lock, rebuild and update an
    /// exclusive one, and a NetRc stays valid after either replaces it.
    class ParasiticCache
    {
    public:
        explicit ParasiticCache(std::shared_ptr<const netlist::FlatNetlist> netlist) : netlist_(std::move(netlist)) {}

        /// @brief Reads every RcCorner and NetParasitics again. Nets whose
        /// network changed become dirty. Malformed objects (STA-PAR-001) and
        /// objects naming a net the netlist doesn't have (STA-PAR-003) are
        /// skipped with a warning.
        void rebuild(const le::Root &root, util::MessageLog *messages = nullptr, util::Executor *executor = nullptr);
        /// @brief Applies NetParasitics and RcCorner changes (others are
        /// ignored): only nets whose network changed become dirty, which
        /// includes a net another net's coupling towards it changed, and one with a
        /// coupling to an object that came, went or is another net's now. A bulk
        /// change or an RcCorner change rebuilds. `netlist`: the one to go on with, when it
        /// followed from the last one or the other way round (FlatNetlist::same_link());
        /// objects on nets that differ, or that name something that wasn't there, are read again.
        void update(const le::Root &root, std::span<const le::ChangeLogEntry> changes, util::MessageLog *messages = nullptr,
                    std::shared_ptr<const netlist::FlatNetlist> netlist = nullptr, util::Executor *executor = nullptr);
        /// @brief How far a reader has read which nets changed: at first, not at all.
        struct Position
        {
            std::uint64_t epoch = 0;
            std::size_t seen = 0;
        };
        /// @brief The nets whose network changed since `position`, sorted, and moves
        /// it on; nothing when they are too many to have been kept.
        std::optional<std::vector<netlist::Index>> changed_since(Position &position) const;

        std::shared_ptr<const NetRc> find(netlist::Index net, le::RcCornerId corner) const;
        /// @brief The RC corners, in database order.
        std::vector<le::RcCornerId> corners() const;
        std::optional<le::RcCornerId> corner(std::string_view name) const;
        /// @brief The flat net a NetParasitics is read as, or none.
        netlist::Index net_of(le::NetParasiticsId id) const;
        /// @brief The nets with a coupling to `net` in their own RC or in `net`'s, unsorted and
        /// maybe repeated. More than its find()->couplings where it has several objects: other
        /// nets' couplings to an older one still are to this net.
        std::vector<netlist::Index> neighbours(netlist::Index net, le::RcCornerId corner) const;
        /// @brief Objects skipped: malformed or naming no net of the netlist.
        std::size_t skipped() const;
        std::shared_ptr<const netlist::FlatNetlist> netlist_ptr() const
        {
            std::shared_lock lock(mutex_);
            return netlist_;
        }

    private:
        struct Corner
        {
            le::RcCornerId id;
            std::string name;
            Scales scales;
            std::unordered_map<netlist::Index, std::shared_ptr<const NetRc>> nets;
        };
        struct Object
        {
            le::NetParasiticsId id;
            std::uint32_t corner = 0;
            netlist::Index net = netlist::none;
            std::vector<std::uint32_t> others;
        };

        // What an object is, or why it is left out.
        struct Read
        {
            le::NetParasiticsId id;
            bool here = false, no_net = false; // here: it exists, at one of the corners
            Object object;
            std::optional<std::string> malformed;
        };

        void read_corners(const le::Root &root);
        Read read(const le::Root &root, le::NetParasiticsId id) const;
        // Puts it into objects_/incoming_/by_net_, or counts it skipped.
        void enter(Read read, util::MessageLog *messages);
        void read_object(const le::Root &root, le::NetParasiticsId id, util::MessageLog *messages) { enter(read(root, id), messages); }
        void forget_object(std::uint32_t index);
        // Makes the nets with a coupling to an object dirty when that isn't the net it was `before`.
        void note_neighbours(const std::unordered_map<std::uint32_t, Object> &before, std::uint32_t index);
        // `loose`: whether the object is to be in loose_.
        std::shared_ptr<const NetRc> make(const le::Root &root, const Corner &corner, const Object &object, bool &loose) const;
        void note_loose(const Object &object, bool loose);
        // Each object's place among its corner's, by index; empty until needed.
        using Places = std::unordered_map<std::uint32_t, std::size_t>;
        // The one made last of a net's `objects` at a corner.
        const Object &newest(const le::Root &root, const std::vector<std::uint32_t> &objects, Places &places) const;
        // Rebuilds a net's NetRc at a corner from its newest object.
        void refresh(const le::Root &root, std::uint32_t corner, netlist::Index net, Places &places);
        static std::uint64_t key(std::uint32_t corner, netlist::Index net) { return (std::uint64_t{corner} << 32) | net; }

        std::shared_ptr<const netlist::FlatNetlist> netlist_;
        mutable std::shared_mutex mutex_;
        std::vector<Corner> corners_;
        std::unordered_map<std::uint32_t, std::uint32_t> corner_slot_;
        std::unordered_map<std::uint32_t, Object> objects_;
        // An object's index -> the objects whose couplings name it.
        std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> incoming_;
        // (corner, net) -> its objects (normally one).
        std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> by_net_;
        // Objects left out, by index.
        std::unordered_set<std::uint32_t> skipped_;
        // Those that name a net, pin or port the netlist doesn't have, or a pin on
        // another net: an edit of the netlist elsewhere may change what they are.
        std::unordered_map<std::uint32_t, le::NetParasiticsId> loose_;
        // The nets that became dirty, in order, for each reader to go on from where
        // it was; another epoch means they were dropped.
        std::vector<netlist::Index> dirty_;
        std::uint64_t epoch_ = 0;
        void drop_dirty();
    };
}
