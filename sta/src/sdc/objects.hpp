#pragma once
// SDC objects (plan §5.4.3, STA-031): what get_* commands find, as
// references into the linked netlist and the compiled libraries, converted
// to and from LE tokens (`instance:u1/u2`, `pin:u1/A`, `port:clk`,
// `net:n1`, `liberty_cell:LIB/CELL`). Constraint commands (STA-032…035)
// resolve their object arguments with objects().

#include "sdc/command_table.hpp"
#include "sdc/filter.hpp"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sta::search
{
    class ClockNetwork;
}

namespace sta::sdc
{
    /// @brief Where the mode's clocks go, as its constraints stand now: no
    /// delays, and no messages. Built on each call; null with no netlist.
    std::shared_ptr<const search::ClockNetwork> clock_network(const SdcContext &context);

    enum class ObjectKind : std::uint8_t
    {
        cell,      // a leaf instance: netlist.instances()[a]
        hier_cell, // a hierarchical instance: netlist.hier_instances()[a] (never the top)
        pin,       // a leaf pin: netlist.pins()[a] (not a port)
        hier_pin,  // a hierarchical instance's pin: netlist.hier_pins()[a]
        port,      // a top port: netlist.pins()[a]
        net,       // a net segment: netlist.nets()[a], segments[b]
        lib,       // libraries[a]
        lib_cell,  // libraries[a].cells()[b]
        lib_pin,   // libraries[a].cells()[b].pins[c]
        clock,     // the mode's clocks: root.get_sta_mode_clocks(mode)[a]
    };

    /// @brief The SDC class name: cell, pin, port, net, lib, lib_cell, lib_pin.
    std::string_view class_name(ObjectKind kind);

    struct ObjectRef
    {
        ObjectKind kind = ObjectKind::cell;
        std::uint32_t a = 0;
        std::uint32_t b = 0;
        std::uint32_t c = 0;

        friend bool operator==(const ObjectRef &, const ObjectRef &) = default;
        friend auto operator<=>(const ObjectRef &, const ObjectRef &) = default;
    };

    /// @brief Which classes an argument takes, as a bit set over ObjectKind;
    /// cells and pins include their hierarchical forms.
    struct KindSet
    {
        std::uint32_t bits = 0;
        KindSet() = default;
        KindSet(std::initializer_list<ObjectKind> kinds);
        bool has(ObjectKind kind) const { return (bits >> static_cast<unsigned>(kind)) & 1u; }
    };

    /// @brief The object's LE token.
    std::string token(const SdcContext &context, const ObjectRef &ref);
    /// @brief Its full name, with the mode's hierarchy separator.
    std::string full_name(const SdcContext &context, const ObjectRef &ref);

    /// @brief The object a token names (STA-SDC-023 if it names nothing STA
    /// knows, or no design is linked for a netlist object).
    Result<ObjectRef> resolve(const SdcContext &context, std::string_view token);

    /// @brief The objects an argument names: tokens, or bare names looked up
    /// (exactly, from current_instance) in the order ports, pins, cells,
    /// nets, keeping the kinds in `allowed`. A name found as two kinds takes
    /// the first and warns (STA-SDC-024); a name found as none is
    /// STA-SDC-025 (a warning, skipped, when `quiet`).
    Result<std::vector<ObjectRef>> objects(SdcContext &context, const std::vector<std::string> &words, KindSet allowed, bool quiet = false);

    /// @brief An attribute (plan §5.4.3): STA-SDC-026 if the object's class
    /// has none of that name, nullopt if it has no value.
    Result<std::optional<AttrValue>> attribute(const SdcContext &context, const ObjectRef &ref, std::string_view name);
    /// @brief The attributes an object's class has, sorted.
    std::vector<std::string> attribute_names(ObjectKind kind);

    /// @brief Keeps the objects `filter` passes.
    Result<std::vector<ObjectRef>> apply_filter(const SdcContext &context, std::vector<ObjectRef> refs, const Filter &filter);

    /// @brief The objects a constraint applies to, as its saved fields hold
    /// them (schema_ext.py's _targets): clock names, occurrence references,
    /// and every object's full name.
    struct Targets
    {
        std::vector<std::string> clocks;
        std::vector<le::OccurrenceOf<le::PinId>> pins;
        std::vector<le::PortId> ports;
        std::vector<le::OccurrenceOf<le::InstanceId>> cells;
        std::vector<le::OccurrenceOf<le::NetId>> nets;
        /// @brief Library cells and pins by full name (LIB/CELL, LIB/CELL/PIN): libraries aren't saved.
        std::vector<std::string> lib_cells;
        std::vector<std::string> lib_pins;
        std::vector<std::string> objects;
    };
    Targets targets(const SdcContext &context, const std::vector<ObjectRef> &refs);

    /// @brief The mode's clock named `name`, or nullopt.
    std::optional<le::StaClockId> find_clock(const SdcContext &context, std::string_view name);

    /// @brief A Tcl list of the objects' tokens.
    std::string token_list(const SdcContext &context, const std::vector<ObjectRef> &refs);
}
