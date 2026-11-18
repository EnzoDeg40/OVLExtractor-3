#!/usr/bin/env python3
"""Put whole guests (head, body, legs, skin and clothes colours) on the guest
markers of a stall, a ride entrance, a ride car or a queue (docs §20.7).

Markers, all read by the game by name (Mac binary):
  - stalls: `peep01`..`peep04` = the customers at the counter (SceneryItem:
    "No peep bones for stall"), `vendor` = the vendor;
  - ride entrance `StandardEntrance`: `peep01` = the guest paying, `vendor`;
  - ride cars (`ric` svd): `peep01`..`peepNN` = the seats (RideCarInstance,
    "Peep0%d"/"Peep%d"); the car's `seating` gives the pose;
  - flat rides: `Peep01`.. bones of the ride svd (AnimatedRideInstance).
  Queues have no marker: `queue` builds a queue line of `qtd` pieces and
  stands the guests on its centre line.

A guest is assembled the way the game does it (§20.2-20.4): one part group
(`ppg`) per slot -- head, body, legs -- picked among the groups of the same
person type and sex; the high-LOD `prt`s of the body and legs groups (plus
their optional parts when the optional mask says so); the head group's `phd`,
whose LOD 1 `ssk` of the chosen expression is the head. Each part's texture
cell comes from the person's palette byte for that part's palette slot (skin,
upper clothes, lower clothes): written as KHR_texture_transform offsets.
Every part is cut down to the one animation it plays, so a scene with many
guests stays small.

    # stall: vendor serving, guests buying at peep01..peep04
    scripts/place_guests.py out/stalls/IceCreamStall/IceCreamStall.glb \\
        --vendor VM01 --vendor-anim Serve \\
        --guest peep01=AM01:CheckChange --guest peep02=AF06:NoMoney \\
        -o icecream_guests.glb
    # ride car: every peepNN seat, pose from the train json's seating
    scripts/place_guests.py out/track_wood/train/glb/WoodenCoaster.glb \\
        --seats --train-json out/track_wood/train/json/WoodenCoaster.train.json \\
        -o woodencoaster_guests.glb
    # queue: 4 straight QueueSet1 tiles ending at a ride entrance
    scripts/place_guests.py queue --pieces out/paths/queue_QueueSet1 --tiles 4 \\
        --entrance out/track_wood/station/StandardEntrance/StandardEntrance.glb \\
        --count 8 -o queue_guests.glb

Guest spec: `ID` (head = body = legs = ID's groups, e.g. AM01) or
`HEAD/BODY/LEGS` (AM03/AM01/AM05), then optional `:ANIM`, `@skin,upper,lower`
palette bytes (0..15) and `!expression` (Angry, Happy, Sad, Scared, Sick).
`random` (or `random-AF`, `random-TM`...) draws one like the game: weighted
pick of each slot's groups, palette bytes uniform in 0..15.
Standard library only (imports place_people.py from the same folder).
"""
import argparse
import json
import random
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from place_people import append, read_glb, vendor_parts, write_glb, merge_animations  # noqa: E402

# RideCar / AnimatedRide `seating` (rct3-importer rct3constants.h, r3::Constants::Seating)
# -> the guest morph that loops while riding. Names that match an animation one to one are
# the game's; the others (marked "?") are the nearest animation, the game picks them by index.
SEATING = {
    0: ("Stand", "RideStandLoop"), 1: ("Sit", "RideSitBarLoop?"), 2: ("Sledge", "RideSitBarLoop?"),
    3: ("Lay", "RideLayLoop"), 4: ("Bike", "RideBikeLoop"), 5: ("Car", "RideCar"),
    6: ("Horse", "RideHorseMerryGoR?"), 7: ("Row1Oar", "RowCanoe?"), 8: ("Row2Oar", "RowLOar?"),
    9: ("SitVReel", "RideSitVreel"), 10: ("SitHarness", "RideSitHarnessLoop"),
    11: ("SitBar", "RideSitBarLoop"), 12: ("Observation", "RideStandLoop?"),
    13: ("Sit_Harness_Feet_Dangle", "RideSitHarnessFeetDangleLoop"),
    14: ("Horse_Steeple", "RideHorseSteeple"), 15: ("Pedalo", "RidePedalo"),
    16: ("Pedal_Bike", "RidePedalBike"), 17: ("Canoe", "RowCanoe"), 18: ("Dinghy", "RideDinghyLoop"),
    19: ("Lay_Front", "RideLayFrontLoop"), 20: ("Row_L_Oar", "RowLOar"), 21: ("Row_R_Oar", "RowROar"),
    22: ("Horse_Merry_Go_Round", "RideHorseMerryGoR"), 23: ("Horse_Steeplechase", "RideHorseSteeple"),
    24: ("Bum_Bounce", "BumBounce"), 25: ("Jump", "Jump"), 26: ("Dance", "Dance"),
}
EXPRESSIONS = ["", "Angry", "Happy", "Sad", "Scared", "Sick"]
SLOTS = {"head": 0, "body": 1, "legs": 2}
TYPES = {"C": 0, "T": 1, "A": 2}
SEXES = {"M": 0, "F": 1}


# --------------------------------------------------------------------------- people index
class People:
    """Every prt / ppg / phd of `--types people`, by symbol, with the glb next to its json."""

    def __init__(self, root):
        self.root = Path(root)
        self.parts, self.groups, self.heads, self.glbs = {}, {}, {}, {}
        for f in sorted(self.root.rglob("*.people.json")):
            j = json.loads(f.read_text())
            for p in j.get("parts", []):
                self.parts.setdefault(p["symbol"], p)
            for g in j.get("part_groups", []):
                self.groups.setdefault(g["symbol"], g)
            for h in j.get("heads", []):
                self.heads.setdefault(h["symbol"], h)
            for m in j.get("morph_meshes", []) + j.get("simple_skins", []):
                g = f.parent / f"{m['symbol']}.glb"
                if g.exists():
                    self.glbs.setdefault(m["symbol"], g)

    def group(self, gid, slot):
        name = f"{gid}_{slot.capitalize()}"
        g = self.groups.get(name)
        if g is None:
            sys.exit(f"no part group {name} under {self.root}")
        return g

    def candidates(self, ptype, sex, slot):
        return [g for g in self.groups.values()
                if g["person_type"] == ptype and g["sub_type"] == sex and g["slot"] == SLOTS[slot]]


def weighted(rng, groups):
    tot = sum(g["weight"] for g in groups)
    x = rng.random() * tot
    for g in groups:
        x -= g["weight"]
        if x < 0:
            return g
    return groups[-1]


def parse_guest(spec, people, rng):
    """'AM03/AM01/AM05:QIdle@3,7,12!Happy' -> dict(groups, anim, palettes, expression)."""
    anim = pal = expr = None
    if "!" in spec:
        spec, expr = spec.split("!", 1)
    if "@" in spec:
        spec, pal = spec.split("@", 1)
    if ":" in spec:
        spec, anim = spec.split(":", 1)
    if spec.startswith("random"):
        kind = spec[7:] or rng.choice(["AM", "AF", "TM", "TF", "CM", "CF"])
        ptype, sex = TYPES[kind[0]], SEXES[kind[1]]
        groups = {s: weighted(rng, people.candidates(ptype, sex, s)) for s in SLOTS}
    else:
        ids = spec.split("/")
        if len(ids) == 1:
            ids *= 3
        groups = {s: people.group(i, s) for s, i in zip(SLOTS, ids)}
    if pal:
        skin, up, low = (int(x) for x in pal.split(","))
    else:
        skin, up, low = rng.randrange(16), rng.randrange(16), rng.randrange(16)
    # optional parts: rand() < chance[i] sets bit i of the mask (§20.3)
    masks = {s: sum(1 << i for i, c in enumerate(g["optional_part_chances"]) if rng.random() < c)
             for s, g in groups.items()}
    return {"groups": groups, "anim": anim, "palettes": [skin, up, low, 0, 0],
            "expression": expr or "", "masks": masks}


def guest_part_files(g, people):
    """[(glb path, palette slot)] for one guest: body + legs high-LOD prts, phd LOD-1 ssk head."""
    out = []
    for slot in ("body", "legs"):
        grp = g["groups"][slot]
        lod = grp["lods"][0]
        names = list(lod["parts"]) + [p for i, p in enumerate(lod["optional"]) if g["masks"][slot] >> i & 1]
        for n in names:
            if n.startswith("Attachment"):
                continue  # 3-vertex attachment frames (hands), nothing to draw
            prt = people.parts.get(n)
            if prt is None or prt["mesh"] not in people.glbs:
                print(f"  warning: part {n} has no glb", file=sys.stderr)
                continue
            out.append((people.glbs[prt["mesh"]], prt["palette"]))
    head = people.heads.get(g["groups"]["head"]["head"])
    if head is None:
        sys.exit(f"head group {g['groups']['head']['symbol']} has no phd")
    e = EXPRESSIONS.index(g["expression"]) if g["expression"] in EXPRESSIONS else 0
    ssk = head["skins_lod1"][e]
    if ssk not in people.glbs:
        sys.exit(f"no glb for head {ssk}")
    out.append((people.glbs[ssk], 0))  # the head wears the skin palette
    return out


# --------------------------------------------------------------------------- glTF surgery
def acc_bytes(j, b, ai):
    a = j["accessors"][ai]
    v = j["bufferViews"][a["bufferView"]]
    n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT4": 16}[a["type"]] * a["count"]
    off = v.get("byteOffset", 0) + a.get("byteOffset", 0)
    return struct.unpack_from(f"<{n}f", b, off)


def add_acc(j, b, data, typ, fmt="f", comp=5126, minmax=False):
    while len(b) % 4:
        b.append(0)
    raw = struct.pack(f"<{len(data)}{fmt}", *data)
    j["bufferViews"].append({"buffer": 0, "byteOffset": len(b), "byteLength": len(raw)})
    b += raw
    n = {"SCALAR": 1, "VEC3": 3, "VEC4": 4}[typ]
    a = {"bufferView": len(j["bufferViews"]) - 1, "componentType": comp, "count": len(data) // n, "type": typ}
    if minmax:
        a["min"] = [min(data[i::n]) for i in range(n)]
        a["max"] = [max(data[i::n]) for i in range(n)]
    j["accessors"].append(a)
    return len(j["accessors"]) - 1


def aliases(anim):
    """The queue idle is `QIdle` in some files and `Q-Idle` in others."""
    if not anim:
        return []
    return [anim] + [x for x in (anim.replace("Q-Idle", "QIdle"), anim.replace("QIdle", "Q-Idle")) if x != anim]


def trim_to_animation(j, b, anim):
    """Keep one animation (named `anim`, else IdleStandard) and only the morph targets it uses."""
    names = [a["name"] for a in j.get("animations", [])]
    if anim not in names:
        alt = next((x for x in aliases(anim) if x in names), None)
        anim = alt or ("IdleStandard" if "IdleStandard" in names else (names[0] if names else None))
    keep = [a for a in j.get("animations", []) if a["name"] == anim]
    for me in j.get("meshes", []):
        tn = me.get("extras", {}).get("targetNames")
        if not tn:
            continue
        kept = [i for i, n in enumerate(tn) if n.rsplit(".", 1)[0] == anim]
        for p in me["primitives"]:
            p["targets"] = [p["targets"][i] for i in kept]
            if not p["targets"]:
                del p["targets"]
        me["extras"]["targetNames"] = [tn[i] for i in kept]
        me["weights"] = [0.0] * len(kept)
        if not kept:
            me.pop("weights")
        mesh_index = j["meshes"].index(me)
        nodes = [i for i, n in enumerate(j["nodes"]) if n.get("mesh") == mesh_index]
        for a in keep:
            for c in a["channels"]:
                if c["target"]["path"] == "weights" and c["target"]["node"] in nodes:
                    s = a["samplers"][c["sampler"]]
                    t = acc_bytes(j, b, s["input"])
                    # key k: weight 1 on target k (the game's lerp between keyframes, LINEAR)
                    w = []
                    for k in range(len(t)):
                        row = [0.0] * len(kept)
                        if k < len(kept):
                            row[k] = 1.0
                        w += row
                    s["output"] = add_acc(j, b, w, "SCALAR")
    j["animations"] = keep
    return anim


def compact(j, b):
    """Drop every bufferView / accessor nothing references; rebuild the binary chunk."""
    used_acc = set()
    for me in j.get("meshes", []):
        for p in me["primitives"]:
            used_acc |= set(p["attributes"].values())
            if "indices" in p:
                used_acc.add(p["indices"])
            for t in p.get("targets", []):
                used_acc |= set(t.values())
    for s in j.get("skins", []):
        if "inverseBindMatrices" in s:
            used_acc.add(s["inverseBindMatrices"])
    for a in j.get("animations", []):
        for s in a["samplers"]:
            used_acc |= {s["input"], s["output"]}
    amap = {o: n for n, o in enumerate(sorted(used_acc))}
    accs = [json.loads(json.dumps(j["accessors"][o])) for o in sorted(used_acc)]
    used_bv = set()
    for a in accs:
        if "bufferView" in a:
            used_bv.add(a["bufferView"])
        if "sparse" in a:
            used_bv |= {a["sparse"]["indices"]["bufferView"], a["sparse"]["values"]["bufferView"]}
    for im in j.get("images", []):
        if "bufferView" in im:
            used_bv.add(im["bufferView"])
    nb = bytearray()
    bmap = {}
    views = []
    for o in sorted(used_bv):
        v = dict(j["bufferViews"][o])
        while len(nb) % 4:
            nb.append(0)
        off = v.get("byteOffset", 0)
        data = b[off:off + v["byteLength"]]
        v["byteOffset"] = len(nb)
        v["buffer"] = 0
        nb += data
        bmap[o] = len(views)
        views.append(v)
    for a in accs:
        if "bufferView" in a:
            a["bufferView"] = bmap[a["bufferView"]]
        if "sparse" in a:
            a["sparse"]["indices"]["bufferView"] = bmap[a["sparse"]["indices"]["bufferView"]]
            a["sparse"]["values"]["bufferView"] = bmap[a["sparse"]["values"]["bufferView"]]
    for im in j.get("images", []):
        if "bufferView" in im:
            im["bufferView"] = bmap[im["bufferView"]]
    for me in j.get("meshes", []):
        for p in me["primitives"]:
            p["attributes"] = {k: amap[v] for k, v in p["attributes"].items()}
            if "indices" in p:
                p["indices"] = amap[p["indices"]]
            for t in p.get("targets", []):
                for k in t:
                    t[k] = amap[t[k]]
    for s in j.get("skins", []):
        if "inverseBindMatrices" in s:
            s["inverseBindMatrices"] = amap[s["inverseBindMatrices"]]
    for a in j.get("animations", []):
        for s in a["samplers"]:
            s["input"], s["output"] = amap[s["input"]], amap[s["output"]]
    j["accessors"], j["bufferViews"] = accs, views
    return nb


def set_palette(j, p):
    """Texture cell p of the 4x4 grid: UV offset ((p&3)/4, (p>>2&3)/4) (§20.1)."""
    for m in j.get("materials", []):
        t = m.get("pbrMetallicRoughness", {}).get("baseColorTexture")
        if t is not None and p:
            t.setdefault("extensions", {})["KHR_texture_transform"] = {
                "offset": [(p & 3) * 0.25, ((p >> 2) & 3) * 0.25]}


def load_guest_parts(g, people, anim, tag):
    """[(json, bin)] of one guest, trimmed to `anim`, palettes applied, names tagged."""
    loaded = [(read_glb(path), slot) for path, slot in guest_part_files(g, people)]
    # every part must play the same animation: fall back together when one part lacks it
    have = [{x["name"] for x in j.get("animations", [])} for (j, _), _ in loaded]
    common = set.intersection(*have) if have else set()
    for want in aliases(anim) + ["IdleStandard"]:
        if want in common:
            anim = want
            break
    else:
        print(f"  warning: {tag}: no animation common to all parts for {anim}", file=sys.stderr)
    parts = []
    played = None
    for (j, b), slot in loaded:
        played = trim_to_animation(j, b, anim)
        b = compact(j, b)
        set_palette(j, g["palettes"][slot])
        for a in j.get("animations", []):
            a["name"] = f"{tag}_{a['name']}"
        for n in j["nodes"]:
            n["name"] = f"{tag}_{n.get('name', '')}"
        parts.append((j, b))
    return parts, played


def describe(g):
    ids = [g["groups"][s]["symbol"] for s in SLOTS]
    return f"{'/'.join(ids)} palettes skin {g['palettes'][0]} upper {g['palettes'][1]} lower {g['palettes'][2]}" + \
        (f" {g['expression']}" if g["expression"] else "")


# --------------------------------------------------------------------------- placing
def find_node(host, name):
    return next((i for i, n in enumerate(host["nodes"]) if n.get("name", "").lower() == name.lower()), None)


def attach(host, hbin, parent, parts, name, trs=None):
    """Append `parts` under a new holder node (child of `parent`, or a scene root)."""
    holder = len(host["nodes"])
    node = {"name": name, "children": []}
    if trs:
        node.update(trs)
    host["nodes"].append(node)
    if parent is None:
        host["scenes"][host.get("scene", 0)]["nodes"].append(holder)
    else:
        host["nodes"][parent].setdefault("children", []).append(holder)
    anims = []
    for pj, pb in parts:
        roots, a = append(host, hbin, pj, pb)
        host["nodes"][holder]["children"].extend(roots)
        anims.append(a)
    return anims


def finish(host, hbin, groups, out):
    """One glTF animation per person (its parts merged by name), host animations kept."""
    merged = []
    for g in groups:
        merged += merge_animations(g, "")
    host["animations"] = merged + host.get("animations", [])
    if any("KHR_texture_transform" in json.dumps(m) for m in host.get("materials", [])):
        host.setdefault("extensionsUsed", [])
        if "KHR_texture_transform" not in host["extensionsUsed"]:
            host["extensionsUsed"].append("KHR_texture_transform")
    host["asset"]["generator"] = host["asset"].get("generator", "") + " + place_guests.py"
    write_glb(out, host, hbin)


def add_vendor(host, hbin, people_dir, vid, anim, groups):
    marker = find_node(host, "vendor")
    if marker is None:
        sys.exit("host has no 'vendor' node")
    parts = []
    for p in vendor_parts(people_dir, vid):
        j, b = read_glb(p)
        played = trim_to_animation(j, b, anim)
        b = compact(j, b)
        for a in j.get("animations", []):
            a["name"] = f"Vendor_{a['name']}"
        parts.append((j, b))
    groups.append(attach(host, hbin, marker, parts, "vendor_person"))
    print(f"  vendor {vid} on 'vendor': {played}")


def seat_markers(host):
    out = []
    for i, n in enumerate(host["nodes"]):
        nm = n.get("name", "")
        if nm.lower().startswith("peep") and nm[4:].isdigit():
            out.append((int(nm[4:]), i, nm))
    return [x[1:] for x in sorted(out)]


def cmd_host(a, people, rng):
    host, hbin = read_glb(a.host)
    groups = []
    if a.vendor:
        add_vendor(host, hbin, a.people_dir, a.vendor, a.vendor_anim, groups)
    jobs = []
    for spec in a.guest:
        marker, gspec = spec.split("=", 1)
        jobs.append((marker, gspec))
    if a.seats:
        anim = a.anim
        if a.train_json:
            tj = json.loads(Path(a.train_json).read_text())
            car = next(iter(tj["cars"].values()))
            seating = car["seating"]
            name, anim = SEATING.get(seating, ("?", "RideSitBarLoop?"))
            print(f"  car {car['symbol']}: seating {seating} ({name}) -> {anim}")
            anim = anim.rstrip("?")
        taken = {m.lower() for m, _ in jobs}
        pool = a.mix.split(",") if a.mix else ["random"]
        for k, (_, nm) in enumerate(seat_markers(host)):
            if nm.lower() not in taken:
                jobs.append((nm, f"{pool[k % len(pool)]}:{anim or 'IdleStandard'}"))
    for k, (marker, gspec) in enumerate(jobs):
        m = find_node(host, marker)
        if m is None:
            sys.exit(f"{a.host}: no node named '{marker}'")
        g = parse_guest(gspec, people, rng)
        parts, played = load_guest_parts(g, people, g["anim"] or a.anim or "IdleStandard", f"guest{k + 1}")
        groups.append(attach(host, hbin, m, parts, f"guest{k + 1}"))
        print(f"  guest{k + 1} on '{marker}': {describe(g)}, {played}")
    finish(host, hbin, groups, a.output)
    print(f"{a.output}: {len(jobs)} guests" + (" + vendor" if a.vendor else ""))


def cmd_queue(a, people, rng):
    """A straight queue line of `--tiles` 4 m `qtd` Straight pieces along +Z, a ride entrance
    at its head.

    The entrance's `peep01` (the guest paying, facing the booth at -Z) is put on the queue's
    centre line (x = 0); the queue tiles follow it along +Z and every queued guest stands on the
    centre line plus its RideQueueOffset, facing the head of the queue."""
    piece = Path(a.pieces) / "Straight.glb"
    host = {"asset": {"version": "2.0", "generator": "place_guests.py queue"},
            "scene": 0, "scenes": [{"nodes": []}], "nodes": [], "bufferViews": [], "accessors": []}
    hbin = bytearray()
    groups = []
    if a.entrance:
        ej, eb = read_glb(a.entrance)
        p1 = next(n for n in ej["nodes"] if n.get("name", "").lower() == "peep01")
        px = p1.get("translation", [0, 0, 0])[0]
        attach(host, hbin, None, [(ej, eb)], "entrance", {"translation": [-px, 0.0, 0.0]})
        if a.vendor:
            add_vendor(host, hbin, a.people_dir, a.vendor, a.vendor_anim, groups)
        g = parse_guest(a.first or "random:HandTicket", people, rng)
        parts, played = load_guest_parts(g, people, g["anim"] or "HandTicket", "guest1")
        groups.append(attach(host, hbin, find_node(host, "peep01"), parts, "guest1"))
        print(f"  guest1 on entrance 'peep01': {describe(g)}, {played}")
    first_tile = 1 if a.entrance else 0
    for t in range(a.tiles):
        pj, pb = read_glb(piece)
        # a Straight queue piece runs along its X (its x = +-2 faces are the hidden joints, the
        # z = +-2 faces the visible green skirts): turn it a quarter so it runs along Z
        attach(host, hbin, None, [(pj, pb)], f"queue_tile_{t}",
               {"translation": [0.0, 0.0, 4.0 * (t + first_tile)], "rotation": [0.0, 0.7071068, 0.0, 0.7071068]})
    pool = a.mix.split(",") if a.mix else ["random"]
    start = 2 if a.entrance else 1
    # the queued guests stand on the queue tiles; the entrance tile (|z| <= 2) holds the gate
    # and the guest paying at peep01
    z = (2.0 if a.entrance else -2.0) + a.spacing / 2
    for k in range(start, a.count + 1):
        g = parse_guest(f"{pool[k % len(pool)]}:{a.anim or 'Q-Idle'}", people, rng)
        parts, played = load_guest_parts(g, people, g["anim"], f"guest{k}")
        # identity = facing -Z, like peep01 and the stall vendor (§8.6)
        # RideQueueOffset: lateral offset from the centre line, uniform in [-1, 1] m (§20.7)
        x = rng.uniform(-a.lateral, a.lateral)
        groups.append(attach(host, hbin, None, parts, f"guest{k}", {"translation": [x, 0.0, z]}))
        print(f"  guest{k} in queue at z={z:.2f} x={x:+.2f}: {describe(g)}, {played}")
        z += a.spacing
    finish(host, hbin, groups, a.output)
    print(f"{a.output}: queue of {a.tiles} tiles, {a.count} guests")


def main():
    argv = sys.argv[1:]
    queue = bool(argv) and argv[0] == "queue"
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    if queue:
        argv = argv[1:]
        ap.add_argument("--pieces", required=True, help="queue style dir of --types paths (Straight.glb…)")
        ap.add_argument("--tiles", type=int, default=4)
        ap.add_argument("--entrance", help="ride entrance glb (StandardEntrance) at the head of the queue")
        ap.add_argument("--count", type=int, default=6, help="guests in the queue, the paying one included")
        ap.add_argument("--spacing", type=float, default=0.3,
                        help="metres between queued guests along the line (0.3: campaign saves, docs §20.7)")
        ap.add_argument("--lateral", type=float, default=1.0,
                        help="RideQueueOffset range: lateral offset drawn in [-L, L] m (1.0 in the saves)")
        ap.add_argument("--first", help="guest spec of the one paying at the entrance (default random:HandTicket)")
    else:
        ap.add_argument("host", help="stall / entrance / car / flat ride glb with marker bones")
        ap.add_argument("--guest", action="append", default=[], metavar="MARKER=SPEC")
        ap.add_argument("--seats", action="store_true", help="fill every peepNN marker")
        ap.add_argument("--train-json", help="<train>.train.json: its car's seating picks the pose")
    ap.add_argument("--anim", help="default guest animation")
    ap.add_argument("--mix", help="comma list of guest specs to cycle through for --seats / queue")
    ap.add_argument("--vendor", help="vendor id (VM01, VF01) on the 'vendor' bone")
    ap.add_argument("--vendor-anim", default="Serve")
    ap.add_argument("--people-dir", default="out/people")
    ap.add_argument("--seed", type=int, default=3)
    ap.add_argument("-o", "--output", required=True)
    a = ap.parse_args(argv)
    rng = random.Random(a.seed)
    people = People(a.people_dir)
    (cmd_queue if queue else cmd_host)(a, people, rng)


if __name__ == "__main__":
    main()
