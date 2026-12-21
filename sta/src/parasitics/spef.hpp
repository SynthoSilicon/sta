#pragma once
// SPEF (IEEE 1481) reading and writing (plan §5.6.3). parse() turns a file
// into plain structs, the nets in parallel; import() writes them as Layout
// Engine's RcCorner and NetParasitics objects for the linked netlist;
// write() turns a corner's objects back into SPEF.

#include "netlist/flat_netlist.hpp"
#include "util/error.hpp"
#include "util/messages.hpp"
#include "util/parallel.hpp"

#include <le/extension.hpp>

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sta::parasitics::spef
{
    /// @brief A node on a net's `*CONN` list: a port (`*P`) or an instance
    /// pin (`*I`), with its direction (`I`, `O` or `B`) and coordinates.
    struct Conn
    {
        std::string name;
        bool port = false;
        char direction = 'B';
        std::optional<std::pair<double, double>> xy;
        std::size_t line = 0;
    };

    /// @brief A `*CAP` or `*RES` entry, SI. A ground capacitance has no `b`.
    struct Element
    {
        std::string a, b;
        double value = 0;
        std::size_t line = 0;
    };

    /// @brief A `*D_NET` (a network) or `*R_NET` (a reduced pi model).
    struct Net
    {
        std::string name;
        std::size_t line = 0;
        bool reduced = false;
        double total = 0;
        std::vector<Conn> conns;
        /// @brief `*N` internal-node coordinates.
        std::vector<std::pair<std::string, std::pair<double, double>>> node_xy;
        std::vector<Element> caps;
        std::vector<Element> res;
        std::size_t inductors = 0;
        /// @brief `*R_NET`: its driver and `*C2_R1_C1` (far capacitance,
        /// resistance, near capacitance), SI.
        std::string driver;
        std::optional<std::array<double, 3>> c2_r1_c1;
    };

    struct File
    {
        std::string design;
        /// @brief Hierarchy divider and pin delimiter.
        char divider = '/';
        char delimiter = ':';
        /// @brief Bus bit delimiters (`[` `]` by default).
        char bus_open = '[';
        char bus_close = ']';
        /// @brief Seconds, farads, ohms and henries per unit.
        double t_unit = 1e-9, c_unit = 1e-12, r_unit = 1.0, l_unit = 1.0;
        std::vector<Net> nets;
        /// @brief Inductors in every net (ignored) and sections not read
        /// (`*D_PNET`, `*R_PNET`, `*DEFINE`, `*PDEFINE`).
        std::size_t inductors = 0;
        std::size_t ignored_sections = 0;
    };

    /// @brief Parses SPEF text. Names come back with the name map applied,
    /// as written otherwise (escapes kept). Each `*D_NET`/`*R_NET` is parsed
    /// as its own task when `executor` is given; the result is the same for
    /// any thread count. Errors give `source:line` (STA-PAR-004 syntax,
    /// STA-PAR-005 units).
    Result<File> parse(std::string_view text, std::string_view source, util::Executor *executor = nullptr);
    /// @brief parse() of a file (STA-PAR-009 if it can't be read).
    Result<File> parse_file(const std::string &path, util::Executor *executor = nullptr);

    /// @brief A SPEF name in Layout Engine's form: escapes removed, the
    /// divider as `/`, bus delimiters as `[` `]`.
    std::string to_le_name(std::string_view name, const File &file);

    struct ImportOptions
    {
        /// @brief The RcCorner to write into, made if it doesn't exist.
        std::string corner = "default";
        /// @brief Multiply what is read.
        double scale_res = 1.0, scale_cap = 1.0, scale_coupling = 1.0;
        /// @brief The instance the file describes (its names are below it);
        /// empty: the top.
        std::string path;
        /// @brief NetParasitics `source` (`spef:<file>`).
        std::string source;
    };

    struct ImportStats
    {
        le::RcCornerId corner;
        std::size_t created = 0;
        std::size_t replaced = 0;
        std::size_t unknown_nets = 0;
        std::size_t unknown_pins = 0;
        /// @brief Coupling capacitances to nodes of nets not in the file,
        /// grounded instead.
        std::size_t grounded_couplings = 0;
    };

    /// @brief Writes `file`'s nets as NetParasitics at the corner, replacing
    /// (updating) what a net already had there; others stay. Unknown nets
    /// (STA-PAR-006), pins (STA-PAR-007), grounded couplings (STA-PAR-010),
    /// ignored inductors and sections (STA-PAR-008) are reported as counts.
    Result<ImportStats> import(le::ext::WriteView &view, const netlist::FlatNetlist &netlist, const File &file, const ImportOptions &options,
                               util::MessageLog *messages = nullptr);

    /// @brief A corner's NetParasitics of the netlist's nets as SPEF (units
    /// 1 NS, 1 FF, 1 OHM, 1 HENRY).
    std::string write(const le::ReadView &view, const netlist::FlatNetlist &netlist, le::RcCornerId corner);
}
