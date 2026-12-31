"""What lights a level's sky model, and the air before it, from the map's own tags: for h3x_skybake.py --own-light.

On the Xbox 360 a sky is an object like any other. Its light is in its render model's tag (nine spherical harmonics a
colour), a surface of it has albedo x E(normal) + self-illumination, and the level's atmosphere ('skya') lies before each
of its surfaces by their distance (render_lightmap_shadows_compute_scattering). All of it is linear light, in the unit of
the level's lightmaps. Which rooms see a sky, and which atmosphere a room has, says the level; so does the eye's place:
the middle of what stands in those rooms."""
import math
import struct

import numpy as np

SKY_REFERENCE, BSP_REFERENCE, ZONE_SET_PVS, BSP_PVS, CLUSTER, SETTING = 20, 108, 44, 84, 0xDC, 0xA4


def irradiance(light, n):
    """E(n), a colour a row: sh_reconstruct_order_3 (spherical_harmonics.cpp). light: 3 x 9"""
    x, y, z = n[..., 0], n[..., 1], n[..., 2]
    terms = np.stack([np.full_like(x, 0.282095), -0.325735 * y, 0.325735 * z, -0.325735 * x, 0.273137 * x * y, -0.273137 * y * z,
                      0.078848 * (3 * z * z - 1), -0.273137 * x * z, 0.136568 * (x * x - y * y)], -1)
    return np.maximum(terms @ np.asarray(light, np.float64).T, 0)


EXPOSED = 0.66943294


def shown(light):
    """What the Xbox 360's last pass makes of exposed light: x = 0.66943294 of it (render_player_view_compute_exposure's), up to
    1, and 1.5 x - 0.5 x^3: about as it is where it is dark, and white from one and a half times white on"""
    x = np.clip(np.asarray(light) * EXPOSED, 0, 1)
    return x * (1.5 - 0.5 * x * x)


def model_light(m, tag):
    v = struct.unpack_from(">48f", m.tags, m.at(m.tag_addresses[tag], 0x1CC) + 0xF4)
    return np.array([v[0:9], v[16:25], v[32:41]])


def sun_of(m, tag):
    """(colour, the way to it): the sky model's last light, as atmosphere_query_sky_sun_parameters takes it"""
    lights = m.block(m.at(m.tag_addresses[tag]) + 0xE8, 28)
    if not lights.count:
        return np.ones(3), np.array([0, 0, -1.0])
    v = np.array(struct.unpack_from(">7f", m.tags, lights.offset(lights.count - 1)))
    return v[3:6] * v[6] * 0.2, v[:3]


class Air:
    """A setting of the level's atmosphere with its sun."""

    def __init__(self, m, at, default_sky):
        f = lambda offset, count=1: np.array(struct.unpack_from(f">{count}f", m.tags, at + offset))
        self.flags = m.u16(at)
        self.sea, self.height_m, self.height_p = float(f(0x20)[0]), float(f(0x24)[0]), float(f(0x28)[0])
        self.g, self.bias, self.most = float(f(0x34)[0]), float(f(0x3C)[0]), float(f(0x40)[0])
        self.beta_m, self.beta_p, self.prefix_m, self.prefix_p = f(0x44, 3), f(0x50, 3), f(0x5C, 3), f(0x68, 3)
        if self.flags & 2:      # (a sun of its own: atmosphere_get_sun_parameters. Its colour at an intensity: xyY and back)
            colour = f(0x10, 3)
            grey = float(np.array([0.212656, 0.715158, 0.0721856]) @ colour)
            self.sun = colour * (float(f(0x1C)[0]) / grey) if grey else colour * 0
            pitch, yaw = np.radians(f(8, 2))
            self.way = np.array([math.sin(pitch) * math.cos(yaw), math.sin(pitch) * math.sin(yaw), math.cos(pitch)])
        else:
            self.sun, self.way = sun_of(m, default_sky) if default_sky is not None else (np.ones(3), np.array([0, 0, -1.0]))

    def at(self, eye_z, up, distance, toward_sun):
        """(what comes through, what is scattered in) a colour; up: the ray's vertical part, toward_sun: its cosine"""
        if not self.flags & 1:
            return np.ones(np.shape(distance) + (3,)), np.zeros(np.shape(distance) + (3,))
        s = np.clip(distance + self.bias, 0, self.most)
        here, there = max(eye_z - self.sea, 0), np.maximum(eye_z + up * distance - self.sea, 0)
        rise = there - here

        def depth(height):
            height = max(height, 0.01)
            level = np.abs(rise) < 0.032
            mean = (math.exp(-here / height) - np.exp(-there / height)) * height / np.where(level, 1, rise)
            return np.where(level, np.exp(-there / height), mean) * s
        # (the tag's names are crossed: beta_p goes by the height scale at 0x28, beta_m by the one at 0x24)
        through = np.exp(-(depth(self.height_p)[..., None] * self.beta_p + depth(self.height_m)[..., None] * self.beta_m))
        mie = (1 - self.g ** 2) * np.maximum(1 + self.g - 2 * self.g * toward_sun, 1e-4) ** -1.5
        light = (1 + toward_sun ** 2)[..., None] * self.prefix_m + mie[..., None] * self.prefix_p
        return through, self.sun * light * (1 - through) / np.maximum(self.beta_m + self.beta_p, 1e-7)


def views(m):
    """{a sky's render model: (its number in the scenario, the eye, its Air or None, from where to where the rooms reach that see
    it)} for the skies some room is open to"""
    s = m.at(m.tag_addresses[next(t for t, g in m.tag_groups.items() if g == "scnr")])
    skies, bsps, sets = m.block(s + 0x30, SKY_REFERENCE), m.block(s + 0x14, BSP_REFERENCE), m.block(s + 0x3C, ZONE_SET_PVS)

    def model(number):
        tag = m.u32(skies.offset(number) + 12) & 0xFFFF if 0 <= number < skies.count else 0xFFFF
        tag = m.u32(m.at(m.tag_addresses[tag]) + 0x34 + 12) & 0xFFFF if tag in m.tag_addresses else 0xFFFF
        tag = m.u32(m.at(m.tag_addresses[tag]) + 12) & 0xFFFF if m.tag_groups.get(tag) == "hlmt" else 0xFFFF
        return tag if m.tag_groups.get(tag) == "mode" else None
    air_tag = next((t for t, g in m.tag_groups.items() if g == "skya"), None)
    settings = m.block(m.at(m.tag_addresses[air_tag]) + 0x34, SETTING) if air_tag is not None else None
    rooms = [{}, {}]    # a sky: {(bsp, cluster): (its bounds, its air, the bsp's own sky)}, of the rooms open to it and that see it
    for number in range(sets.count):
        at = sets.offset(number)
        inside = [b for b in range(bsps.count) if m.u32(at) >> b & 1]
        pvs = m.block(at + 20, BSP_PVS)
        for bsp, index in zip(inside, range(pvs.count)):
            tag = m.u32(bsps.offset(bsp) + 12) & 0xFFFF
            if tag not in m.tag_addresses:
                continue
            b = m.at(m.tag_addresses[tag])
            clusters, palette = m.block(b + 0xB4, CLUSTER), m.block(b + 0x84, 8)
            for kind, field in enumerate((24, 36)):
                skies_of = m.block(pvs.offset(index) + field, 1)
                for cluster in range(min(clusters.count, skies_of.count)):
                    sky = struct.unpack_from(">b", m.tags, skies_of.offset(cluster))[0]
                    if sky < 0:
                        continue
                    c = clusters.offset(cluster)
                    bounds = struct.unpack_from(">6f", m.tags, c)
                    k = struct.unpack_from(">b", m.tags, c + 25)[0]
                    setting = 0 if k < 0 else m.u16(palette.offset(k) + 4) if k < palette.count else -1
                    rooms[kind].setdefault(sky, {})[bsp, cluster] = (bounds, setting, m.s16(bsps.offset(bsp) + 0x42))
    placed = []     # (scenery, weapons, machines, crates: h3x_objcut.py, KINDS)
    for field, size in ((0xBC, 0xB4), (0x11C, 0xA8), (0x140, 0x70), (0x5E8, 0xB0)):
        things = m.block(s + field, size)
        placed += [struct.unpack_from(">3f", m.tags, things.offset(k) + 8) for k in range(things.count)]
    placed = np.array(placed or [(1e9,) * 3])
    found = {}
    for sky in sorted(set(rooms[0]) | set(rooms[1])):
        tag = model(sky)
        if tag is None:
            continue
        # (a cutscene's room is empty, its size nothing: that sky is seen from its own middle)
        full = [{k: r for k, r in kind.get(sky, {}).items() if all(-1e5 < v < 1e5 for v in r[0])} for kind in rooms]
        seen = full[0] or full[1] or {k: ((0.0,) * 6,) + r[1:] for k, r in {**rooms[1].get(sky, {}), **rooms[0].get(sky, {})}.items()}
        bounds = np.array([r[0] for r in seen.values()])
        size = np.maximum(bounds[:, 1::2] - bounds[:, 0::2], 0.1)
        floor = size[:, 0] * size[:, 1]
        eye = np.append((bounds[:, [0, 2]] + bounds[:, [1, 3]]).T @ floor / floor.sum() / 2, 0)
        eye[2] = (bounds[:, 4] + np.minimum(size[:, 2] * 0.25, 10)) @ floor / floor.sum()
        if not (full[0] or full[1]):
            eye = np.zeros(3)
        # (rooms reach far down and up: people are where things stand)
        inside = ((placed[:, None] >= bounds[None, :, 0::2]) & (placed[:, None] <= bounds[None, :, 1::2])).all(2).any(1)
        if inside.sum() >= 5:
            eye = np.median(placed[inside], axis=0) + (0, 0, 1)
        shares = {}
        for (_, setting, own), area in zip(seen.values(), floor):
            shares[setting, own] = shares.get((setting, own), 0) + area
        setting, own = max(shares, key=shares.get)
        air = Air(m, settings.offset(setting), model(own)) if settings and 0 <= setting < settings.count else None
        reach = np.array([r[0] for kind in full for r in kind.values()] or [(0.0,) * 6])
        found.setdefault(tag, (sky, eye, air, np.array([reach[:, 0::2].min(0), reach[:, 1::2].max(0)])))
    return found


if __name__ == "__main__":      # h3x_skylight.py MAP...: what it finds, and that the parts agree with each other
    import sys

    from h3x_map import MapFile
    sun = np.zeros((3, 9))
    sun[:, 0], sun[:, 2] = 0.886227, 1.534990       # (one light from straight above, of brightness pi)
    assert abs(shown(0.1) - 0.1) < 1e-3 and shown(1.5) == 1
    assert abs(irradiance(sun, np.array([0, 0, 1.0]))[0] - 0.75) < 0.01 and irradiance(sun, np.array([0, 0, -1.0]))[0] == 0
    for path in sys.argv[1:]:
        m = MapFile(path)
        for tag, (number, eye, air, _) in views(m).items():
            print(m.name, number, m.tag_names[tag].split("\\")[-1], "eye", eye.round(0), "up", irradiance(model_light(m, tag), np.array([0, 0, 1.0])).round(2),
                  *(("air", air.flags, "sun", air.sun.round(2), "way", air.way.round(2), "through at 1000",
                     air.at(eye[2], np.array(0.05), np.array(1000.0), np.array(0.0))[0].round(2)) if air else ("no air",)))
