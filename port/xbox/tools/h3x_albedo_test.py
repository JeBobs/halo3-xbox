#!/usr/bin/env python3
"""h3x_albedo.mean_factor against the bakes: over a tile the base map times the mean colour has the bake's sum."""
import h3x_albedo as a

base = (4, 4, [[40.0, 90.0, 140.0, 200.0] * 4, [60.0] * 16, [250.0, 10.0] * 8, [0.0, 85.0, 170.0, 255.0] * 4])
flat = lambda *colour: (1, 1, [[float(v)] for v in colour])
d1, d2, over = flat(120, 110, 100), flat(90, 130, 150), flat(200, 180, 160)
mask = (2, 1, [[0.0, 255.0], [255.0, 0.0], [0.0, 0.0]])
colours, neutral = [(0.5, 0.4, 0.3), (0.2, 0.3, 0.4), (1.0, 1.0, 1.0)], (0.18, 0.18, 0.18)


def near(factor, baked, plain):
    for got, b, p in zip(factor, baked, plain):
        assert abs(got * sum(p) - sum(b)) < 0.01 * sum(b), (got, sum(b) / sum(p))


near(a.mean_factor(6, base, d1, d2, over, None, None),
     a.bake(a.Whole(base), a.Whole(d1), a.Whole(d2), a.Whole(over), 4, 4), base[2])
even = (4, 4, [[100.0] * 16] * 4)
near(a.mean_factor(8, even, d1, d1, mask, colours, neutral),
     a.bake_mask(a.Whole(even), a.Whole(d1), a.Whole(mask), colours, neutral, 4, 4), even[2])
print("h3x_albedo_test: OK")
