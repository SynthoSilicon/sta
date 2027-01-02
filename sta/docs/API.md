# C++ API

How another Layout Engine extension uses sta. There are two ways:

| | For | Needs |
|---|---|---|
| **Database objects** | Constraints, libraries, and the paths, violations and glitches that `sta_run` stored | Nothing of sta's: Layout Engine generates the C++ for each class |
| **`sta::Timing`** | Slack, arrival, slew, load and delay at any pin; timing updates; being told of them | `#include <sta/timing.hpp>` and a dependency on sta |

[`examples/slack_history`](../../examples/slack_history) is a small extension that uses the second.

## Database objects

Every class in `OBJECTS.md` has an id type, a data struct and accessors in `le::Root`, such as `StaClock`,
`le::StaClockId`, `le::StaClockData` and `get_sta_clock()`. Values are SI: seconds, farads, ohms, volts.

The worst paths of the last `sta_run`:

```cpp
const le::ext::ReadView view = ctx.read();
const le::Root &root = view.root();
root.for_each_sta_path_id([&](le::StaPathId id)
{
    const le::StaPathData &path = *root.get_sta_path(id);
    for (const le::StaPathStepId step : root.get_sta_path_steps(id))
        use(path.slack, root.get_sta_path_step(step)->name);
});
```

sta's inputs are made the same way, and sta sees them at the next update:

```cpp
le::ext::WriteView view = ctx.write("slow down");
const auto made = view.create_sta_derate({.mode = mode, .value = 1.05, .early_late = le::StaEarlyLate::LATE});
```

## Setting up `sta::Timing`

In `le_extension.toml`:

```toml
[dependencies]
sta = ">=0.1, <0.2"
```

That puts sta's headers on the include path and links its library. Only the headers in `include/sta/` are API.

## Reading timing

```cpp
#include <sta/timing.hpp>

auto timing = sta::Timing::of(ctx);     // ctx: your own ExtensionContext
if (!timing)
    return timing.error().text;
auto results = timing->update();        // only works out what changed
if (!results)
    return results.error().text;        // .id is one of MESSAGES.md

for (std::uint32_t i = 0; i < results->pin_count(); ++i)
    if (auto slack = results->slack(sta::Pin{i}, sta::Analysis::setup); slack && *slack < 0)
        use(results->name(sta::Pin{i}), *slack);
```

`TimingResults` is timing as it was at one moment. Nothing changes it, reading it takes no lock, and several
threads may read it at once.

| Function | Gives |
|---|---|
| `pin`, `port` | A `sta::Pin`, by name or by database id |
| `name`, `pin_id`, `port_id` | What a `sta::Pin` is |
| `slack` | The worst slack through a pin, in one scenario or all |
| `arrivals` | Each clock's arrival at a pin, with the required time |
| `slew`, `load` | The transition time at a pin, and the capacitance it drives |
| `delays_to` | The cell or net delays to a pin |
| `summary`, `groups`, `endpoints` | The endpoints' slacks: together, by path group, one by one |

A `sta::Pin` is a number. It means the same in later results as long as `same_pins()` says so, which it does after
a resize or a change of constraints or parasitics, but not after a change of the netlist.

Some numbers may be of pins of cells that have been deleted. Those have no slack, no arrivals and an invalid `pin_id()`.

The slack at a pin still has clock reconvergence pessimism in it, so no path is worse than it says. `endpoints()` is
without. Pins on a clock's own network have no slack and no arrivals.

For whole paths call `timing->run(args)`. It is `sta_run`, takes the same arguments, and stores the paths as objects.

## Trying a resize

`estimate_resize` says what another cell would do to the slack near it, without changing the database or the timing:

```cpp
const le::ext::ReadView view = ctx.read();
const auto now = timing->update(view);
if (!now)
    return now.error().text;
const auto e = timing->estimate_resize(*now, view, *now->pin("u1/A"), "NAND2_X4", scenario);
if (e && e->setup.now && *e->setup.resized > *e->setup.now)
    ...                                 // then make the change, and update
```

It takes any pin of the cell, and a cell with the same pins and functions. `now` is the worst slack of the paths near
the cell and `resized` what it would become, for setup and for hold.

It works out again the delays of the cell, of what drives it, and of everything on its nets, and
what their new transition times do to the next cells. Those are what the resize itself would give. Everything
further on is taken to stay as it is, and so are the clocks, crosstalk, standard deviations, derates that depend on the library cell or on the depth of its paths, and
what latches borrow. So use it to choose between cells, and an update to know. A cell in a clock's network is refused.

An estimate takes about 0.02 ms, whatever the size of the design, but grows with the number of loads on the cell's nets.
Several threads may ask at once, each with its own view.

## Views and locks

- `update()` and `run()` open views themselves. **Never call them while your thread has a `ReadView` or `WriteView`
  open**: they would wait for ever. A debug build of Layout Engine stops and says so.
- With a view open, call `update(view)`, or read results that you have.
- `up_to_date(results, view)` says whether anything timing depends on has changed since. It works nothing out.
- Let go of results before the next edit when you can. An update can't reuse their memory while somebody holds them, so it
  copies it.

## Being told of updates

```cpp
timing->on_update([ctx](const sta::TimingResults &results) mutable { ... });
```

The function is called after each `update()`, `run()` or `sta_run` that timed something it hasn't been given yet. It runs
on the thread that updated, with no lock held, so it may open views, edit, and update again; it isn't
called for its own updates. Reports such as `sta_paths` and `update(view)` don't call it. `on_update` returns a number for
`remove_listener`. Listeners belong to the session and stay after `sta_reset`.
