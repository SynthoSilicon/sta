#pragma once
// The cells' SPICE netlists (plan §5.16.1): the port order of each .subckt, and
// which Liberty pin or supply each port is. CDL files have the same .subckt lines.

#include "liberty/compiled.hpp"
#include "spice/setup.hpp"
#include "util/error.hpp"

#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sta::spice
{
    struct Subckt
    {
        std::string name;
        std::vector<std::string> ports;
        std::string file;
        int line = 0;
    };

    /// @brief The .subckts of some files and the files they .include. A .subckt inside
    /// another is that one's own, so it isn't here; .lib files (device models) aren't read.
    class CellNetlists
    {
    public:
        /// @brief STA-SPC-004 for a file that can't be read or includes itself,
        /// STA-SPC-005 for one that isn't well formed or gives a cell other ports
        /// than an earlier one.
        static Result<CellNetlists> read(std::span<const std::string> files);
        /// @brief The same for text; `file` is for messages and relative .includes.
        static Result<CellNetlists> parse(std::string_view text, const std::string &file);

        /// @brief A cell's .subckt whatever the case of its name, as SPICE has it, or
        /// null.
        const Subckt *find(std::string_view name) const;
        const std::vector<Subckt> &subckts() const { return subckts_; }

    private:
        friend class NetlistReader;
        std::vector<Subckt> subckts_;
        std::unordered_map<std::string, std::size_t> by_name_; // in lower case
    };

    /// @brief What a .subckt's port is.
    struct CellPort
    {
        enum class Kind
        {
            pin,    ///< `index` in the cell's pins
            pg_pin, ///< `index` in its pg_pins
            supply, ///< `supply`, a supply net of a cell whose library has no pg_pins
        };
        Kind kind{};
        int index = -1;
        std::string supply;
        bool operator==(const CellPort &) const = default;
    };

    /// @brief What each port of `subckt` is, in its order: by the setup's pin maps, by
    /// name whatever the case, then by the setup's supply nodes. STA-SPC-006 when a
    /// port is none of the cell's, two are the same, or a pin of the cell has none. A pg_pin
    /// may have none: a body the netlist ties to a supply, or a global node.
    Result<std::vector<CellPort>> match_ports(const liberty::CompiledCell &cell, const Subckt &subckt, const Setup &setup);
}
