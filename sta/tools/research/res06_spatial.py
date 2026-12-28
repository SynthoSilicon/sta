#!/usr/bin/env python3
"""RES-06 (plan section 9): what variation that near cells share does to a slack's spread.

Each cell's delay has a part of its own, sigma 1 (what LVF libraries give), and one that depends on
where it is, sigma `share`, whose correlation between two cells `d` apart is exp(-d / reach). Exact
covariances, no sampling. Lengths are in units of `reach`.

  slack = capture clock - launch clock - data      (hold's is its negative)

    res06_spatial.py [share]
"""
import sys

import numpy as np


def line(a, b, n):
    """`n` cells evenly from a to b, both left out."""
    t = (np.arange(n) + 0.5) / n
    return np.outer(1 - t, a) + np.outer(t, b)


def spread(cells, signs, share, covered):
    """The sigma of sum(sign * delay) over that of the cells' own parts alone. `covered`: a corner stands for the shared
    part at the launching register, so only how it differs elsewhere from there is left."""
    near = np.exp(-np.linalg.norm(cells[:, None] - cells[None, :], axis=2))
    if covered:
        to = np.exp(-np.linalg.norm(cells, axis=1))
        near = 1 + near - to[:, None] - to[None, :]
    own = float(signs @ signs)
    return np.sqrt(1 + share**2 * float(signs @ near @ signs) / own)


def path(size, data, clock, straight):
    """A clock splits at the origin's side; the registers are `size` apart, the data goes straight or
    out and back by as much again."""
    root, launch, capture = np.array([size / 2, size]), np.array([0.0, 0.0]), np.array([size, 0.0])
    if straight:
        way = line(launch, capture, data)
    else:
        far = np.array([size / 2, -size])
        way = np.vstack([line(launch, far, data // 2), line(far, capture, data - data // 2)])
    cells = np.vstack([way, line(root, launch, clock), line(root, capture, clock)])
    signs = np.concatenate([-np.ones(data), -np.ones(clock), np.ones(clock)])
    return cells, signs


share = float(sys.argv[1]) if len(sys.argv) > 1 else 0.5
sizes = (0.01, 0.1, 0.3, 1, 3, 10)
print(f"shared part {share} of each cell's own sigma; sigma of the slack over that of independent cells, by the path's size in correlation lengths")
for covered in (False, True):
    print("beyond what a corner covers at the launching register" if covered else "in all")
    print(f"{'  data, clock cells':30}" + "".join(f"{x:>8}" for x in sizes))
    for data, clock in ((2, 8), (2, 30), (6, 8), (20, 8), (20, 30), (50, 8)):
        for straight in (True, False):
            row = "".join(f"{spread(*path(x, data, clock, straight), share, covered):8.2f}" for x in sizes)
            print(f"  {data:3}, {clock:3} {'straight' if straight else 'out and back':20}{row}")
