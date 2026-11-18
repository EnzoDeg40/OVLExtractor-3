#!/usr/bin/env python3
"""Check that what the extractor writes is complete, not only written.

"Extracted" on the site says that an extractor writes a resource in a standard
format. This script says whether that output carries everything the game's
data has, by opening every .glb of a full extraction and looking for:

    texture     a material names its texture (extras.ftx / extras.texture)
                but has no baseColorTexture: the texture was not found
    image       an embedded image is empty or not a PNG
    morph       a mesh has morph targets but no animation drives them
    anim        a skinned scenery mesh whose pair has bone animations (ban)
                but the .glb has none
    head        a skinned head (ssk) whose .glb has no animation
    missing     a resource of a type that is written as .glb has no .glb

and, without counting it against the .glb:

    engine      the material names a texture that is in no OVL of the
                install (chrome, siwater, fakeglass, watermask…): the game
                builds it at run time, there is nothing to extract

Every .glb is matched to its resource by the folder of its pair and its name
(site/inventory.json, written by build.py). The verdict per tag goes to
site/complete.json, which build.py merges into the site.

Usage, from the repository root:

    build/cli/ovlextract -t scenery -t people -t track -o "$OUT" "$ASSETS"
    python3 site/complete.py "$OUT" --index idx.json   # idx.json: --build-index

Standard library only.
"""

from __future__ import annotations

import argparse
import json
import os
import struct
import sys
from collections import Counter, defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HERE = os.path.join(ROOT, 'site')
INVENTORY = os.path.join(HERE, 'inventory.json')
OUT = os.path.join(HERE, 'complete.json')
GLB_TAGS = ('svd', 'mms', 'ssk')  # resource types written one .glb each
EXAMPLES = 12

LABELS = {
    'texture': 'texture introuvable',
    'image': 'image vide ou illisible',
    'morph': 'morphs sans animation',
    'anim': 'animations ban absentes',
    'head': 'tête sans animation',
    'missing': 'aucun .glb écrit',
    'engine': 'texture du moteur (dans aucun OVL, pas un manque)',
}
SOFT = {'engine'}  # reported, but the .glb still counts as complete
INDEX: set[str] = set()  # base names of every texture of the install, when --index is given


def in_install(named: str) -> bool:
    base = named.rsplit(':', 1)[0].lower()
    return not INDEX or base in INDEX


def read_glb(path: str) -> tuple[dict, bytes]:
    with open(path, 'rb') as fh:
        b = fh.read()
    if b[:4] != b'glTF':
        raise ValueError('not a glb')
    jlen = struct.unpack_from('<I', b, 12)[0]
    j = json.loads(b[20:20 + jlen])
    rest = b[20 + jlen:]
    blob = rest[8:8 + struct.unpack_from('<I', rest, 0)[0]] if len(rest) >= 8 else b''
    return j, blob


def problems(j: dict, blob: bytes, tag: str, pair_tags: Counter) -> list[str]:
    found = []
    for m in j.get('materials', []):
        ex = m.get('extras', {})
        named = ex.get('ftx') or ex.get('texture')
        if named and str(named).lower() != 'null' and 'baseColorTexture' not in m.get('pbrMetallicRoughness', {}):
            found.append(('texture' if in_install(str(named)) else 'engine', str(named)))
    views = j.get('bufferViews', [])
    for img in j.get('images', []):
        v = views[img['bufferView']] if 'bufferView' in img else None
        if v is None and 'uri' not in img:
            found.append(('image', img.get('name', '?')))
        elif v is not None:
            start = v.get('byteOffset', 0)
            if v['byteLength'] == 0 or blob[start:start + 8] != b'\x89PNG\r\n\x1a\n':
                found.append(('image', img.get('name', '?')))
    anims = j.get('animations', [])
    weighted = {c['target']['node'] for a in anims for c in a['channels'] if c['target'].get('path') == 'weights'}
    for i, n in enumerate(j.get('nodes', [])):
        if 'mesh' in n and any(p.get('targets') for p in j['meshes'][n['mesh']]['primitives']) and i not in weighted:
            found.append(('morph', j['meshes'][n['mesh']].get('name', '?')))
    skinned = any(len(s.get('joints', [])) > 1 for s in j.get('skins', []))
    if tag == 'svd' and skinned and pair_tags.get('ban') and not anims:
        found.append(('anim', ''))
    if tag == 'ssk' and not anims:
        found.append(('head', ''))
    return found


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('output', help='folder of a full extraction (-t scenery -t people -t track)')
    ap.add_argument('--index', help='the --build-index JSON: tells engine textures from lost ones')
    args = ap.parse_args()
    if args.index:
        with open(args.index, encoding='utf-8') as fh:
            INDEX.update(k.rsplit(':', 1)[0] for k, v in json.load(fh).items() if v.get('tag') in ('ftx', 'tex'))
    if not os.path.exists(INVENTORY):
        sys.exit(f'{INVENTORY} missing: run site/build.py first')
    with open(INVENTORY, encoding='utf-8') as fh:
        inventory = json.load(fh)

    # resource name -> tag, per pair folder (the extractor writes a pair's files to its folder)
    wanted: dict[str, dict[str, str]] = defaultdict(dict)
    pair_tags: dict[str, Counter] = {}
    for pair in inventory['pairs']:
        folder = pair['p']
        tags = Counter()
        for sym in pair['r']:
            if ':' not in sym:
                continue
            name, tag = sym.rsplit(':', 1)
            tags[tag] += 1
            if tag in GLB_TAGS:
                wanted[folder][name.lower()] = tag
        pair_tags[folder] = tags

    seen: set[tuple[str, str]] = set()
    per_tag = {t: dict(n=0, ok=0, issues=Counter(), ex=defaultdict(list)) for t in GLB_TAGS}

    def note(tag: str, kind: str, where: str) -> None:
        per_tag[tag]['issues'][kind] += 1
        if len(per_tag[tag]['ex'][kind]) < EXAMPLES:
            per_tag[tag]['ex'][kind].append(where)

    for folder, _dirs, files in os.walk(args.output):
        rel = os.path.relpath(folder, args.output).replace(os.sep, '/')
        for f in sorted(files):
            if not f.endswith('.glb'):
                continue
            stem = f[:-4].lower()
            # the pair folder is the glb's folder, or (people) one of its parents
            owner, tag = None, None
            probe = rel
            while probe and probe != '.':
                if stem in wanted.get(probe, {}):
                    owner, tag = probe, wanted[probe][stem]
                    break
                probe = probe.rsplit('/', 1)[0] if '/' in probe else ''
            if tag is None:
                continue
            seen.add((owner, stem))
            per_tag[tag]['n'] += 1
            try:
                j, blob = read_glb(os.path.join(folder, f))
                found = problems(j, blob, tag, pair_tags[owner])
            except (ValueError, KeyError, IndexError, struct.error) as e:
                found = [('image', f'glb illisible: {e}')]
            if all(k in SOFT for k, _ in found):
                per_tag[tag]['ok'] += 1
            for kind in dict.fromkeys(k for k, _ in found):
                detail = next(d for k, d in found if k == kind)
                note(tag, kind, f'{owner}/{f}' + (f' ({detail})' if detail else ''))

    for folder, names in wanted.items():
        for name, tag in names.items():
            if (folder, name) not in seen:
                per_tag[tag]['n'] += 1
                note(tag, 'missing', f'{folder}/{name}')

    result = {}
    for tag, d in per_tag.items():
        result[tag] = dict(
            n=d['n'], ok=d['ok'],
            issues=[dict(k=k, label=LABELS[k], n=c, ex=d['ex'][k], soft=k in SOFT) for k, c in d['issues'].most_common()],
        )
        pct = 100 * d['ok'] / d['n'] if d['n'] else 0
        print(f"{tag}: {d['ok']}/{d['n']} complets ({pct:.1f} %)")
        for k, c in d['issues'].most_common():
            print(f"    {c:>6}  {LABELS[k]}   ex. {d['ex'][k][0]}")
    with open(OUT, 'w', encoding='utf-8') as fh:
        json.dump(dict(output=os.path.abspath(args.output), tags=result), fh, ensure_ascii=False, indent=1)
    print(f'-> {OUT}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
