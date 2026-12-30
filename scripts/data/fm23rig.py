#!/usr/bin/env python3
"""A car's moving parts from FM2023's rig and motions, in FM4's form.

FM4 moves a part by the Granny bone `<part>_LOD0` of its `car_skeleton_lod05.gr2`, with one `car_animations_lod05.gr2`
holding every motion as a time range; FM2023 ships one file a motion on a bone tree of its own.  So each FM2023 bone's motion
is worked out in the car's space (the bone's change from its rest pose), carried into FM4's frame (3ds Max axes at 20 units a
metre, FM4's own files) and written on a flat rig, per part:

    <root>  >  bone_<part>_LOD0 (at the hinge at rest, keyed)  >  <part>_LOD0 (rest world = identity, as FM4's winga_LOD0)

Registry (`newer_cars.json`, "moving_parts"):
    groups: [{"root": Model name, "rest": state, "parts": {FM2023 bone: FM4 part}, "states": {name: pose}, "motions": [motion]}]
    fixed_parts: {FM2023 bone: FM4 part}: a part of its own that stays put (fm23car.py)
    pose:   {"file": motion file, "at": "start" / "end"} or a list of those, later entries over earlier ones (the bones each has)
    motion: {"trigger": <Animations> triggerName, "file": FM2023's motion, "from": state, "to": state}
    events: the <Part> tree of caranimationevents.xml
    own_rig: a rig of our own beside the source's (a car whose source has none) -
             {"bones": {bone: {"at": [x, y, z]}},  the hinge at rest, in the source car's space, axes along the car's
              "motions": {name: {"duration": s, "keys": {bone: [[t, degrees about the car's x, dy, dz], ...]}}}}, the
             degrees and the hinge's travel (metres) counted from rest, straight lines between keys
"""
import math

import grannyfile as gr

MOTION_DIR = "animations/"
UNITS = 20.0                  # FM4's files: 20 units a metre
STEP = 1.0 / 30.0             # keys of the written curves, before simplifying
TOLERANCE_ANGLE = 0.0005      # radians a simplified orientation curve may be off
TOLERANCE_POS = 0.001         # units (a twentieth of a millimetre) a simplified position curve may be off
GAP = 0.1                     # idle seconds where a motion does not start from the pose the last one ended on


# ---------------------------------------------------------------------------------------------------------------------
# Small rigid-transform algebra: (R as 3 rows, column vectors; p)

def q_mat(q):
    x, y, z, w = q
    return ((1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)),
            (2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)),
            (2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)))


def mat_q(m):
    t = m[0][0] + m[1][1] + m[2][2]
    if t > 0:
        s = math.sqrt(t + 1) * 2
        return ((m[2][1] - m[1][2]) / s, (m[0][2] - m[2][0]) / s, (m[1][0] - m[0][1]) / s, s / 4)
    i = max(range(3), key=lambda k: m[k][k])
    j, k = (i + 1) % 3, (i + 2) % 3
    s = math.sqrt(1 + m[i][i] - m[j][j] - m[k][k]) * 2
    q = [0.0] * 4
    q[i] = s / 4
    q[j] = (m[j][i] + m[i][j]) / s
    q[k] = (m[k][i] + m[i][k]) / s
    q[3] = (m[k][j] - m[j][k]) / s
    return tuple(q)


def m_mul(a, b):
    return tuple(tuple(sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)) for i in range(3))


def m_t(a):
    return tuple(zip(*a))


def m_v(a, v):
    return tuple(sum(a[i][k] * v[k] for k in range(3)) for i in range(3))


def compose(a, b):
    return (m_mul(a[0], b[0]), tuple(x + y for x, y in zip(m_v(a[0], b[1]), a[1])))


def inverse(a):
    r = m_t(a[0])
    return (r, tuple(-v for v in m_v(r, a[1])))


def slerp(a, b, u):
    d = sum(x * y for x, y in zip(a, b))
    if d < 0:
        b, d = tuple(-v for v in b), -d
    if d > 0.9995:
        q = tuple(x + (y - x) * u for x, y in zip(a, b))
    else:
        th = math.acos(d)
        sa, sb = math.sin((1 - u) * th) / math.sin(th), math.sin(u * th) / math.sin(th)
        q = tuple(sa * x + sb * y for x, y in zip(a, b))
    n = math.sqrt(sum(v * v for v in q))
    return tuple(v / n for v in q)


# ---------------------------------------------------------------------------------------------------------------------

class Rig:
    """FM2023's bones and motion files: a bone's world transform at any pose, the rest from the model file's `Skel`."""

    def __init__(self, bones, files):
        self.bones = {b["name"]: b for b in bones}
        self.order = [b["name"] for b in bones]
        self.parent = {b["name"]: (bones[b["parent"]]["name"] if b["parent"] >= 0 else None) for b in bones}
        # file -> (duration, {bone: (orientation keys, position keys)})
        self.motions = {}
        for name, data in files.items():
            a = gr.File(data).tree()["Animations"][0]
            tracks = a["TrackGroups"][0]["TransformTracks"]
            self.motions[name] = (a["Duration"], {
                t["Name"]: (gr.curve_keys(t["OrientationCurve"]["CurveData"]),
                            gr.curve_keys(t["PositionCurve"]["CurveData"])) for t in tracks})

    def add_own(self, own):
        """Registry "own_rig" (see above) as bones without a parent and motions in the files' form."""
        for name, bone in own["bones"].items():
            x, y, z = (float(v) for v in bone["at"])
            self.bones[name] = {"name": name, "parent": -1, "world": ((1.0, 0.0, 0.0, 0.0), (0.0, 1.0, 0.0, 0.0),
                                                                    (0.0, 0.0, 1.0, 0.0), (x, y, z, 1.0))}
            self.order.append(name)
            self.parent[name] = None
        for name, m in own["motions"].items():
            tracks = {}
            for bone, keys in m["keys"].items():
                x, y, z = self.bones[bone]["world"][3][:3]
                times = [float(k[0]) for k in keys]
                tracks[bone] = (
                    (1, times, [(math.sin(math.radians(k[1]) / 2), 0.0, 0.0, math.cos(math.radians(k[1]) / 2)) for k in keys]),
                    (1, times, [(x, y + k[2], z + k[3]) for k in keys]))
            self.motions[name] = (float(m["duration"]), tracks)

    def rest_world(self, bone):
        # the model file's matrix: row vectors, the rows the bone's axes in the car's space
        w = self.bones[bone]["world"]
        return (m_t(tuple(tuple(w[k][:3]) for k in range(3))), tuple(w[3][:3]))

    def rest_offset(self, bone):
        """The bone's place in its parent at rest: a motion with no position curve for a bone (FM2023's lower piston,
        DaIdentity) leaves it there."""
        parent = self.parent[bone]
        if parent is None:
            return self.rest_world(bone)[1]
        return compose(inverse(self.rest_world(parent)), self.rest_world(bone))[1]


def _poses(rig, group):
    """{bone: local transform at each named state} from the registry's states: the later file's value wins."""
    out = {}
    for state, spec in group["states"].items():
        at = {}
        for e in (spec if isinstance(spec, list) else [spec]):
            duration, tracks = rig.motions[e["file"]]
            t = 0.0 if e["at"] == "start" else duration
            for bone, (o, p) in tracks.items():
                at[bone] = (gr.sample(o, t) if o else (0.0, 0.0, 0.0, 1.0),
                            gr.sample(p, t) if p else rig.rest_offset(bone))
        out[state] = at
    return out


def _track_at(rig, group, poses, motion, u):
    """Each bone's (quaternion, position) in its motion's parent frame at progress u of the motion (0..1).  A bone in the
    file runs on the file's own curve, re-based from the `from` pose to the `to` pose by how far the curve has gone (a
    motion written from another base: FM2023's airbrake starts from the wing's closed pose, plays from its open one); a
    bone not in the file holds."""
    duration, tracks = rig.motions[motion["file"]]
    t = u * duration
    start, end = poses[motion["from"]], poses[motion["to"]]
    out = {}
    for bone in start:
        qa, pa = start[bone]
        qb, pb = end[bone]
        if bone not in tracks:
            out[bone] = (qa, pa)
            continue
        o, p = tracks[bone]
        qs, qe = gr.sample(o, 0) if o else None, gr.sample(o, duration) if o else None
        ps, pe = gr.sample(p, 0) if p else None, gr.sample(p, duration) if p else None
        q = gr.sample(o, t) if o else qa
        pos = gr.sample(p, t) if p else pa
        if o and (max(abs(x - y) for x, y in zip(qa, qs)) > 1e-3 or max(abs(x - y) for x, y in zip(qb, qe)) > 1e-3):
            d = abs(sum(x * y for x, y in zip(qs, qe)))
            total = math.acos(min(1.0, d))
            done = math.acos(min(1.0, abs(sum(x * y for x, y in zip(qs, q)))))
            q = slerp(qa, qb, done / total if total > 1e-6 else u)
        if p and (max(abs(x - y) for x, y in zip(pa, ps)) > 1e-4 or max(abs(x - y) for x, y in zip(pb, pe)) > 1e-4):
            span = max(math.dist(ps, pe), 1e-9)
            done = min(1.0, math.dist(ps, pos) / span)
            pos = tuple(x + (y - x) * done for x, y in zip(pa, pb))
        out[bone] = (q, pos)
    return out


def _worlds(rig, locals_):
    """World transform of every keyed bone, its unkeyed ancestors at rest; the parent frames as the rest pose implies."""
    worlds = {}

    def world(bone):
        if bone in worlds:
            return worlds[bone]
        par = rig.parent[bone]
        if bone not in locals_:
            worlds[bone] = rig.rest_world(bone)
        elif par in locals_:
            q, p = locals_[bone]
            worlds[bone] = compose(world(par), (q_mat(q), p))
        else:
            q, p = locals_[bone]
            worlds[bone] = compose(rig.anchor[bone], (q_mat(q), p))
        return worlds[bone]
    for b in locals_:
        world(b)
    return worlds


def _anchors(rig, group, poses):
    """The frame a top keyed bone's curves are in.  FM2023's files key some bones against a parent the model file's bone tree
    does not have (the louvres, on `root` there, sit 1.7 m off in the file): rest world x inverse(the curve's value at
    rest), from the rest state."""
    rig.anchor = getattr(rig, "anchor", {})
    rest = poses[group["rest"]]
    for bone, (q, p) in rest.items():
        if rig.parent[bone] not in rest:
            rig.anchor[bone] = compose(rig.rest_world(bone), inverse((q_mat(q), p)))


def _simplify(times, values, dist, tol):
    """Indices of the keys to keep so that linear interpolation stays within tol."""
    keep = [0, len(times) - 1]

    def split(a, b):
        worst, at = 0.0, None
        for i in range(a + 1, b):
            u = (times[i] - times[a]) / (times[b] - times[a])
            d = dist(values[i], values[a], values[b], u)
            if d > worst:
                worst, at = d, i
        if at is not None and worst > tol:
            keep.append(at)
            split(a, at)
            split(at, b)
    split(0, len(times) - 1)
    return sorted(set(keep))


def _dist_pos(v, a, b, u):
    return math.dist(v, tuple(x + (y - x) * u for x, y in zip(a, b)))


def _dist_ori(v, a, b, u):
    q = tuple(x + (y - x) * u for x, y in zip(a, b))
    n = math.sqrt(sum(c * c for c in q)) or 1.0
    return 2 * math.acos(min(1.0, abs(sum(x * y / n for x, y in zip(v, q)))))


def curve_of(times, values, dist, tol):
    """A written curve: a constant when nothing moves, else simplified (knots, controls); quaternion signs made continuous by
    the caller."""
    first = values[0]
    if all(max(abs(x - y) for x, y in zip(v, first)) < 1e-6 for v in values):
        return tuple(float(c) for c in first)
    keep = _simplify(times, values, dist, tol)
    return ([times[i] for i in keep], [values[i] for i in keep])


def build(bones, motion_files, moving, to_fm4):
    """(skeleton file bytes, animation file bytes, <Animations> lines, events xml, facts).  bones: the model file's `Skel`
    list; motion_files: {name: gr2 bytes}; moving: the registry block; to_fm4: FM2023 point -> FM4 model point (the
    converter's own shift)."""
    rig = Rig(bones, motion_files)
    if moving.get("own_rig"):
        rig.add_own(moving["own_rig"])

    def to_max(p):
        x, y, z = to_fm4(p)
        return (x * UNITS, -z * UNITS, y * UNITS)
    # FM2023's space (x right, y up, z forward) -> FM4's Max axes (x right, y forward, z up): y and z swap.  Mirroring both
    # sides of a rotation keeps it a rotation, with the handedness of the new space.
    swap = ((1.0, 0.0, 0.0), (0.0, 0.0, 1.0), (0.0, 1.0, 0.0))
    models, groups, lines = [], [], []
    facts = {}
    total = 0.0
    # every motion a range of one animation; each group's own from time 0, as FM4's (the Reventon's vent beside its doors)
    for group in moving["groups"]:
        clock = 0.0
        poses = _poses(rig, group)
        _anchors(rig, group, poses)
        ranges, samples = [], {part: ([], [], []) for part in group["parts"].values()}
        rest_locals = poses[group["rest"]]
        rest_world = _worlds(rig, rest_locals)
        pivots = {group["parts"][b]: rest_world[b][1] for b in group["parts"]}
        previous_end = None
        for m in group["motions"]:
            # a motion not starting from the last one's end pose starts after a gap (a range's end stays exact)
            if previous_end is not None and previous_end != m["from"]:
                clock += GAP
            start = clock
            duration = rig.motions[m["file"]][0]
            n = max(2, int(round(duration / STEP)))
            for i in range(n + 1):
                u = i / n
                t = start + u * duration
                worlds = _worlds(rig, _track_at(rig, group, poses, m, u))
                for bone, part in group["parts"].items():
                    r0, p0 = rest_world[bone]
                    r, p = worlds[bone]
                    delta = m_mul(r, m_t(r0))
                    q = mat_q(m_mul(m_mul(swap, delta), swap))
                    ts, qs, ps = samples[part]
                    if qs and sum(x * y for x, y in zip(q, qs[-1])) < 0:
                        q = tuple(-v for v in q)
                    if ts and t <= ts[-1]:
                        continue
                    ts.append(t)
                    qs.append(q)
                    ps.append(to_max(p))
            clock = start + duration
            ranges.append((m["trigger"], start, clock))
            previous_end = m["to"]
        total = max(total, clock)
        root = group["root"]
        bones_out = [{"name": root, "parent": -1, "transform": gr.IDENTITY_TRANSFORM,
                      "inverse_world": (1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0)}]
        tracks = {root: ((0.0, 0.0, 0.0, 1.0), (0.0, 0.0, 0.0))}
        meshes = []
        for part, (ts, qs, ps) in samples.items():
            hinge = to_max(pivots[part])
            hinge_bone, part_bone = f"bone_{part}_LOD0", f"{part}_LOD0"
            bones_out.append({"name": hinge_bone, "parent": 0,
                              "transform": (1, *hinge, 0.0, 0.0, 0.0, 1.0, 1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0),
                              "inverse_world": (1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0,
                                                -hinge[0], -hinge[1], -hinge[2], 1.0)})
            parent_index = len(bones_out) - 1
            bones_out.append({"name": part_bone, "parent": parent_index,
                              "transform": (1, -hinge[0], -hinge[1], -hinge[2], 0.0, 0.0, 0.0, 1.0,
                                            1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0),
                              "inverse_world": (1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0,
                                                0.0, 0.0, 0.0, 1.0)})
            meshes.append(part_bone)
            tracks[hinge_bone] = (curve_of(ts, qs, _dist_ori, TOLERANCE_ANGLE), curve_of(ts, ps, _dist_pos, TOLERANCE_POS))
            tracks[part_bone] = ((0.0, 0.0, 0.0, 1.0), tuple(-v for v in hinge))
            facts[part] = {"hinge_m": tuple(round(v / UNITS, 4) for v in hinge)}
        models.append({"name": root, "bones": bones_out, "meshes": meshes})
        groups.append({"name": root, "tracks": tracks})
        lines += [(trig, a, b, root) for trig, a, b in ranges]
    skeleton = gr.skeleton_file(models, moving.get("source", "FM4ever"))
    animation = gr.animation_file(moving.get("source", "FM4ever"), total, groups, moving.get("source", "FM4ever"))
    animations = "".join(
        f'    <Animation triggerName="{trig}" startTime="{a:.6f}" endTime="{b:.6f}" rootbone="{root}" inrace="true"/>\n'
        for trig, a, b, root in lines)
    return skeleton, animation, animations, events_xml(moving["events"]), facts


def events_xml(parts):
    """caranimationevents.xml from the registry's tree (as FM4's own files)."""
    out = ["<CarAnimationEvents>\n"]
    for part in parts:
        out.append(f'  <Part Name="{part["name"]}" DefaultState="{part["default"]}">\n')
        for state, triggers in part["states"].items():
            out.append(f'    <State Name="{state}">\n')
            for tr in triggers:
                delay = f' Delay="{tr["delay"]}"' if "delay" in tr else ""
                out.append(f'      <Trigger Target="{tr["target"]}" AnimationName="{tr["animation"]}" '
                           f'AudioEventName="" Duration="{tr["duration"]:.6f}"{delay}>\n')
                for inp, op, val in tr["when"]:
                    out.append(f'        <Condition InputType="{inp}" Operator="{op}" Value="{val:.6f}"/>\n')
                out.append("      </Trigger>\n")
            out.append("    </State>\n")
        out.append("  </Part>\n")
    out.append("</CarAnimationEvents>\n")
    return "".join(out).encode("latin-1")
