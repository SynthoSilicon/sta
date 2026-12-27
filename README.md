# sta

[![CI](https://github.com/SynthoSilicon/sta/actions/workflows/ci.yml/badge.svg)](https://github.com/SynthoSilicon/sta/actions/workflows/ci.yml)

A static timing analysis extension for [Layout Engine](https://github.com/SynthoSilicon/layout_engine):
Liberty (NLDM, CCS, LVF), SDC, concurrent scenarios, OCV/AOCV/POCV, crosstalk and
glitch analysis, UPF multi-voltage, incremental updates, a C++ API for other
extensions, text reports and SPICE correlation.

It is under construction. The design and the order of work are in
[`sta/plans/PLAN.md`](sta/plans/PLAN.md); progress is tracked in this repository's
issues and milestones.

## Building and testing

With [`le`](https://github.com/SynthoSilicon/layout_engine/tree/main/tools/le)
installed, from this directory:

```
le doctor        # what this machine lacks
le install       # builds Layout Engine with the extension into .le/
le test sta      # builds what changed and runs sta's tests
le shell         # le_shell with sta loaded
```

[`sta/docs/USER_GUIDE.md`](sta/docs/USER_GUIDE.md) shows how to time a design, from the
first report to several corners, crosstalk and SPICE.

The extension itself is in [`sta/`](sta/); `sta/AGENTS.md` has the conventions for
working on it. Other extensions can use its timing from C++: see
[`sta/docs/API.md`](sta/docs/API.md) and the example in [`examples/`](examples/slack_history).

CI reports line and branch coverage nightly, on the run's summary page and as
its `coverage` artifact, with no minimum. To run it on a branch:
`gh workflow run ci.yml --ref <branch> -f coverage=true`.

## License

Apache-2.0: see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE).
