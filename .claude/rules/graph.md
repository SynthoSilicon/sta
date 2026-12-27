---
paths:
  - "sta/src/netlist/**"
  - "sta/src/graph/**"
  - "sta/tests/unit/{netlist,graph}_test.cpp"
  - "sta/tests/unit/design_fixture.hpp"
---

# Netlist and timing graph

Netlist (STA-020, plan §5.2): `netlist::FlatNetlist::link(root, libraries,
options, messages)` (`src/netlist/flat_netlist.hpp`) flattens the top design
into `HierInstance`s (index 0 is the top), `FlatInstance`s (leaves; a black box
has a null `shape`), `FlatPin`s (a leaf's Liberty signal pins, then the top
ports) and `FlatNet`s (merged by union-find over (occurrence, Net); named after
the highest segment, the rest are `aliases`). It is immutable after link: share
the `shared_ptr`. Name indexes (`find_*`, `match_*`) are orders of what was linked,
each built on first use, that hold no names;
occurrences convert both ways in O(depth) (`instance`, `pin`, `net`,
`occurrence`, `pin_occurrence`, `net_occurrence`). The engine keeps the netlist
(`engine->netlist(view)`, relinked lazily when a netlist, Placement or library
change was seen, or the link's options or the default top changed;
`engine->link(view)` forces it). `sta_bind -top`/`-allow_black_boxes` are StaAnalysis's `top` and
`link_allow_black_boxes` (`model::set_link`). Tests build designs with
`view.read_verilog({cells.v, design.v}, true, lib)` and
`link_unresolved_instances()` (`tests/unit/netlist_test.cpp`).

An instance that gets another cell `alike()` (a resize: the same pins, functions
and arcs) keeps the netlist and the graph. `FlatInstance::shape` is the cell it was
linked with: read pins, functions and arcs from it, and nothing else. The cell it has
now is in `netlist::LeafCells` (`engine->leaf_cells(view)`, `CornerBinding::leaves`)
and, for a corner, in `CornerBinding::cells`: take names, tables, capacitances and
libraries from those. What is worked out from the leaves' cells must keep the
`LeafCells` or binding it used and compare it. New code that reads something else of
`shape` has to add it to `alike()`.

After pins of the top were connected elsewhere, or cells and nets added at or deleted
from its end, `FlatNetlist::follow()` gives the netlist a new link would give, without
linking; `TimingGraph::follow()` does the same for the graph. Null from either: link or
build again. Both rely on the numbering (the top's ports, then leaves in walk order,
blocks' nets before the top's own, edges by the pin they lead to): a change to it changes
both, and `Netlist.FollowsRandomEdits` compares them with new ones. Their arrays are
`util::Chunks`, shared between the netlists that follow each other: an element changes
only through `edit()` on the new one.

What keeps values per vertex, edge, net or instance goes from one graph to the next with
`graph::difference()` (the counts both share, and the edges, drivers, pins and nets that
differ), `GraphChanges::same()` and `graph::refit()`. Size such values with `graph::fill()` in a full run: it leaves
room, so that `refit()` doesn't move them all after it. Vertices past the shared count are
new even if the last graph had some there too. Compare a kept value's inputs over the
shared part, and work out the rest.

Timing graph (STA-021, plan §5.3): `graph::TimingGraph::build(netlist)`
(`src/graph/timing_graph.hpp`) makes one `Vertex` per flat pin (a
bidirectional pin's load side, then its driver side: `vertex(pin,
driver_side)`), cell edges (an arc enters `arc_to_vertex`, the driver side, and
leaves `arc_from_vertex`, the load side), net edges from every driver to every
load, and `CheckArc`s apart (`checks_at(v)`; `is_check(type)`).
Clock-tree-path and retaining arcs make nothing. Walk edges with
`for_each_out/for_each_in` (CSR, then insertions); `add_edge`/`remove_edge`
use overflow lists and tombstones, and `compact()` runs past 5 % of the edges.
`bind_corners(graph, leaves, corners)` binds each corner's cells by name and maps arcs
by (from, to, timing_type, when, and timing_sense for delay arcs) (`CornerBinding::enabled`); an
empty corner list is the netlist's own binding. `engine->graph(view)` patches
or rebuilds the graph when the netlist is another, and levelizes it. `rebind()` binds again
only the leaves whose cell differs, and `rebound_leaves()` lists them.

Levelization (STA-022): `graph.levelize(disabled, messages)` walks delay edges
only (`is_delay_edge`: not removed, latch D->Q, loop-break or `disabled[edge]`),
breaks loops (iterative Tarjan, one edge per component and pass: the lowest-id
edge entering its lowest-id vertex from inside; `loop_breaks()`, `Edge::loop_break`,
STA-GRF-005, reported by `engine->mode_graph()`), then levels by longest path (Kahn): `level(v)`, `level_count()`,
`level_vertices(l)` in id order. Pass SDC's disabled edges as `disabled` so a
user's break wins. Tests share
`tests/unit/design_fixture.hpp` (a session with the NLDM library, extra Liberty
texts and a design).
