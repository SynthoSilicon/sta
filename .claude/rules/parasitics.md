---
paths:
  - "sta/src/parasitics/**"
  - "sta/tests/unit/parasitics_test.cpp"
---

# Parasitics

Parasitics (STA-041, plan §5.6): RC networks are Layout Engine's core `RcCorner` and
`NetParasitics` objects (its `docs/PARASITICS.md`); STA only reads them.
`engine->parasitics(view)` is the `parasitics::ParasiticCache` (`src/parasitics/cache.hpp`)
of the linked netlist: `find(net, corner)` gives an immutable `NetRc` (shared arrays,
corner scales, `node_of(pin)`, mirrored and de-duplicated `couplings`, `moments`, `pi`
cached per driver and coupling factor), and `changed_since(position)` the nets whose network
changed since. The numerics are `src/parasitics/network.hpp` (`moments`: tree
recursions, or dense Cholesky / Jacobi-preconditioned CG on loops; `admittance`;
`pi_model`), plain arrays in, so test them without a database. Tests write RC with
`le::ext::ParasiticsBuilder` (`tests/unit/parasitics_test.cpp`'s mock extractor).
`moments` gives three per node; pass it `caps` to include the pins' capacitances
(`ground_caps` plus them). A `reduced_only()` net (SPEF `*R_NET`) has no resistors or node
capacitances: only `reduced`, already scaled, and any couplings.
