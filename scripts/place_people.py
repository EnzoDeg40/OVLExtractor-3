#!/usr/bin/env python3
"""Put a person (the .glb parts written by `--types people`) on a marker bone
of another .glb (a stall or a ride entrance from `--types scenery` / `track`).

Stalls and the standard ride entrance carry a `vendor` bone (docs §8.6): the
game stands the vendor there. Every part (body, skin body, legs, head, hat…)
is parented to that bone; the parts' animations of the same name are merged
into one glTF animation, so playing "Serve" moves every part together. The
host's own animations are kept.

    scripts/place_people.py out/stalls/IceCreamStall/IceCreamStall.glb \\
        out/people/VM/VM01_Body_Main/Body_VM01_L1.glb \\
        out/people/VM/VM01_Body_Main/SkinBody_VM01_L1.glb \\
        out/people/VM/VM01_Legs_Main/Legs_VM01_L1.glb \\
        out/people/VM/VM01_Head_Main/Head_VM01_L1.glb \\
        out/people/VM/VM01_Head_Main/Hat_VM01_L1.glb \\
        -o IceCreamStall_vendor.glb

    --vendor VM01 (with --people-dir) picks those five L1 parts for you.
Standard library only.
"""
import argparse
import json
import struct
import sys
from pathlib import Path


def read_glb(path):
    b = Path(path).read_bytes()
    if b[:4] != b"glTF":
        sys.exit(f"{path}: not a .glb")
    jlen = struct.unpack_from("<I", b, 12)[0]
    j = json.loads(b[20:20 + jlen])
    rest = b[20 + jlen:]
    bin_ = b""
    if len(rest) >= 8:
        blen = struct.unpack_from("<I", rest, 0)[0]
        bin_ = rest[8:8 + blen]
    return j, bytearray(bin_)


def write_glb(path, j, bin_):
    while len(bin_) % 4:
        bin_.append(0)
    j["buffers"] = [{"byteLength": len(bin_)}]
    js = json.dumps(j, separators=(",", ":")).encode()
    js += b" " * (-len(js) % 4)
    total = 12 + 8 + len(js) + 8 + len(bin_)
    with open(path, "wb") as f:
        f.write(struct.pack("<III", 0x46546C67, 2, total))
        f.write(struct.pack("<II", len(js), 0x4E4F534A) + js)
        f.write(struct.pack("<II", len(bin_), 0x004E4942) + bytes(bin_))


def append(host, hbin, part, pbin):
    """Append every object of `part` to `host`; return the part's node offset."""
    while len(hbin) % 4:
        hbin.append(0)
    boff = len(hbin)
    hbin += pbin
    off = {k: len(host.get(k, [])) for k in
           ("bufferViews", "accessors", "images", "samplers", "textures",
            "materials", "meshes", "nodes", "skins")}

    def add(key, items):
        host.setdefault(key, []).extend(items)

    views = []
    for v in part.get("bufferViews", []):
        v = dict(v, byteOffset=v.get("byteOffset", 0) + boff)
        views.append(v)
    add("bufferViews", views)
    accs = []
    for a in part.get("accessors", []):
        a = json.loads(json.dumps(a))
        if "bufferView" in a:
            a["bufferView"] += off["bufferViews"]
        if "sparse" in a:
            a["sparse"]["indices"]["bufferView"] += off["bufferViews"]
            a["sparse"]["values"]["bufferView"] += off["bufferViews"]
        accs.append(a)
    add("accessors", accs)
    add("images", [dict(i, bufferView=i["bufferView"] + off["bufferViews"]) if "bufferView" in i else i
                   for i in part.get("images", [])])
    add("samplers", part.get("samplers", []))
    add("textures", [dict(t, source=t["source"] + off["images"],
                          **({"sampler": t["sampler"] + off["samplers"]} if "sampler" in t else {}))
                     for t in part.get("textures", [])])
    mats = []
    for m in part.get("materials", []):
        m = json.loads(json.dumps(m))
        t = m.get("pbrMetallicRoughness", {}).get("baseColorTexture")
        if t:
            t["index"] += off["textures"]
        mats.append(m)
    add("materials", mats)
    meshes = []
    for me in part.get("meshes", []):
        me = json.loads(json.dumps(me))
        for p in me["primitives"]:
            p["attributes"] = {k: v + off["accessors"] for k, v in p["attributes"].items()}
            if "indices" in p:
                p["indices"] += off["accessors"]
            if "material" in p:
                p["material"] += off["materials"]
            for t in p.get("targets", []):
                for k in t:
                    t[k] += off["accessors"]
        meshes.append(me)
    add("meshes", meshes)
    nodes = []
    for n in part.get("nodes", []):
        n = json.loads(json.dumps(n))
        if "mesh" in n:
            n["mesh"] += off["meshes"]
        if "skin" in n:
            n["skin"] += off["skins"]
        if "children" in n:
            n["children"] = [c + off["nodes"] for c in n["children"]]
        nodes.append(n)
    add("nodes", nodes)
    skins = []
    for s in part.get("skins", []):
        s = json.loads(json.dumps(s))
        s["joints"] = [k + off["nodes"] for k in s["joints"]]
        if "inverseBindMatrices" in s:
            s["inverseBindMatrices"] += off["accessors"]
        if "skeleton" in s:
            s["skeleton"] += off["nodes"]
        skins.append(s)
    add("skins", skins)
    anims = []
    for a in part.get("animations", []):
        a = json.loads(json.dumps(a))
        for s in a["samplers"]:
            s["input"] += off["accessors"]
            s["output"] += off["accessors"]
        for c in a["channels"]:
            c["target"]["node"] += off["nodes"]
        anims.append(a)
    roots = part["scenes"][part.get("scene", 0)]["nodes"]
    return [r + off["nodes"] for r in roots], anims


def merge_animations(groups, prefix):
    """Merge animations of the same name (one list per part) into one."""
    merged = {}
    order = []
    for anims in groups:
        for a in anims:
            name = a["name"]
            if name not in merged:
                merged[name] = {"name": prefix + name, "samplers": [], "channels": []}
                order.append(name)
            m = merged[name]
            base = len(m["samplers"])
            m["samplers"].extend(a["samplers"])
            for c in a["channels"]:
                m["channels"].append(dict(c, sampler=c["sampler"] + base))
    return [merged[n] for n in order]


def vendor_parts(people_dir, vid):
    d = Path(people_dir)
    names = [f"{vid}_Body_Main/Body_{vid}_L1.glb", f"{vid}_Body_Main/SkinBody_{vid}_L1.glb",
             f"{vid}_Legs_Main/Legs_{vid}_L1.glb", f"{vid}_Head_Main/Head_{vid}_L1.glb",
             f"{vid}_Head_Main/Hat_{vid}_L1.glb"]
    found = [p for p in (next(d.rglob(n), None) for n in names) if p]
    if not found:
        sys.exit(f"no {vid} parts under {people_dir}")
    return found


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", help="stall / entrance .glb with a marker bone")
    ap.add_argument("parts", nargs="*", help="person part .glb files")
    ap.add_argument("--vendor", help="vendor id (VM01, VF01): take its L1 parts from --people-dir")
    ap.add_argument("--people-dir", default="out/people", help="output of --types people")
    ap.add_argument("--marker", default="vendor", help="marker node name (default: vendor)")
    ap.add_argument("--prefix", default="Vendor_", help="prefix of the merged animation names")
    ap.add_argument("--play", help="name of the person animation to list first (players start with it)")
    ap.add_argument("-o", "--output", required=True)
    a = ap.parse_args()

    parts = [Path(p) for p in a.parts]
    if a.vendor:
        parts += vendor_parts(a.people_dir, a.vendor)
    if not parts:
        sys.exit("no person parts given")

    host, hbin = read_glb(a.host)
    marker = next((i for i, n in enumerate(host["nodes"]) if n.get("name", "").lower() == a.marker.lower()), None)
    if marker is None:
        sys.exit(f"{a.host}: no node named '{a.marker}'")

    holder = len(host["nodes"])
    host["nodes"].append({"name": "person", "children": []})
    host["nodes"][marker].setdefault("children", []).append(holder)
    groups = []
    for p in parts:
        pj, pb = read_glb(p)
        roots, anims = append(host, hbin, pj, pb)
        host["nodes"][holder]["children"].extend(roots)
        groups.append(anims)
    person = merge_animations(groups, a.prefix)
    if a.play:
        person.sort(key=lambda x: x["name"] != a.prefix + a.play)
    host["animations"] = person + host.get("animations", [])
    host.setdefault("extras", {})
    host["asset"]["generator"] = host["asset"].get("generator", "") + " + place_people.py"
    write_glb(a.output, host, hbin)
    print(f"{a.output}: {len(parts)} parts on '{a.marker}', {len(person)} person animations")


if __name__ == "__main__":
    main()
