"""Pieces of a map made by several processes at once (h3x_resources.py, --jobs above 1): its textures and its lightmaps.

Each is a piece of work of its own: h3x_cut.build needs a texture's plan and its retail parts and gives its new part,
h3x_lightmap.bake_image an image and its numbers. The pieces go to a pool of processes, the longest first; what comes back
is then used in the map's own order, as if it had been made there. So the map is the same byte for byte however many
processes made it.
"""

import h3x_cut
import h3x_native

SEVERAL = 8                     # fewer textures than this are not worth starting processes for


def _call(job):
    index, function, args = job
    lines = []
    return index, function(lines.append, *args), lines


def run(function, jobs, count, options):
    """jobs: gives (index, the arguments of function after its log), the longest first. Returns [(what it gave, the lines it
    logged)], by index."""
    import multiprocessing
    found = [None] * count
    with multiprocessing.Pool(min(options.jobs, count)) as pool:
        for index, result, lines in pool.imap_unordered(_call, ((index, function, args) for index, args in jobs)):
            found[index] = result, lines
    return found


def _cost(cut):
    """About how long a texture takes, to start the longest first (it changes no result)."""
    t = cut.texture
    return getattr(t, "people", None) is not None, t.width * t.height


def _texture(log, cut, alone, primary, secondary):
    h3x_cut._ONE_LEVEL.clear()
    for k in alone:
        h3x_cut._ONE_LEVEL[id(cut.shapes[k])] = cut.shapes[k]
    masked = getattr(h3x_native, "MASKED_LOG", [])
    masked.clear()
    for t in cut.textures:
        if getattr(t, "people", None) is not None:
            t.people.log = log
    data = h3x_cut.build(cut, primary, secondary)
    return data, [(shape.levels, shape.word, shape.native) for shape in cut.shapes], cut.error, cut.new_primary, list(masked)


def textures(work, options, log):
    """work: [(cut, what gives its primary part, what gives its secondary part or None)]. Returns {id(cut): its new part}, or
    nothing when one process does it all (h3x_resources.py then makes each in its turn)."""
    if options.jobs < 2 or len(work) < SEVERAL:
        return {}

    def jobs():
        for i in sorted(range(len(work)), key=lambda i: _cost(work[i][0]), reverse=True):
            cut, primary, secondary = work[i]
            alone = [k for k, shape in enumerate(cut.shapes) if h3x_cut._ONE_LEVEL.get(id(shape)) is shape]
            yield i, (cut, alone, primary(), secondary() if secondary else None)

    made = {}
    for (cut, _, _), ((data, shapes, error, new_primary, masked), lines) in zip(work, run(_texture, jobs(), len(work), options)):
        for shape, (levels, word, native) in zip(cut.shapes, shapes):
            shape.levels, shape.word, shape.native = levels, word, native
        cut.error, cut.new_primary = error, new_primary
        for line in lines:
            log(line)
        if masked:
            h3x_native.MASKED_LOG.extend(masked)
        made[id(cut)] = data
    return made
