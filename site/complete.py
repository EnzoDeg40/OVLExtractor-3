#!/usr/bin/env python3
"""Check that what the extractor writes is complete, not only written.

"Extracted" on the site says that an extractor writes a resource in a standard
format. This script says whether that output carries everything the game's
data has. It reads every OVL pair of the install itself (a small reader of
its own, below: header, blocks, symbols, loader references, symbol resolves,
extra data), so that each output is compared with the game's bytes rather
than with what the extractor believes it read, and opens what a full
`-t all` extraction wrote:

    ftx    .tga of the header's width x height, _rgba.tga when a frame has
           an alpha plane, _fNN.tga for every extra frame, .ftx.json sidecar
    tex    .tga of the page's size (FlicHeader of the tex -> flic -> btbl
           chain); a tex with no FlicStruct is a render target
    gsi    .tga of the rect's size (.gsi.tga when a texture of the pair has
           the same name), the rect inside its page
    snd    .wav of the header's channels / rate / bits, data of exactly
           channel1 + channel2 bytes, a smpl chunk when the sound loops
    txt    every string of the pair in its .txt.json, equal to the OVL's
           UTF-16 text; the language files hold the same symbols
    fct    .font.json with the OVL's glyph count, its page .tga
    ter    .terrain.json record with every documented field
    shs    .obj with every vertex, triangle and sub-mesh of the OVL, and in
    bsh    the .mtl a texture for every sub-mesh's ftx (bsh: same)
    ban    .anim.json with the OVL's bones and key counts
    spl    written in a track / ride / flat-ride / splines JSON with the
           OVL's node count
    tks    section in .tracks.json, its connection state (curve, slope,
           bank, special, direction) equal to the OVL's
    trr    .ride.json with as many pieces as the OVL lists
    rit    .train.json with every car its slots name
    ric    car record (in a .train.json or .car.json) with the moving part,
           wheels and axles the OVL references
    anr    .flatride.json
    data   every symbol of a `--types data` tag in the pair's .data.json
    svd, mms, ssk   the .glb checks below
    btbl, flic      no symbol of their own: read through `tex`

For JSON outputs, a field still named `unk*` counts against the resource
unless the format docs name it as read by nothing in the game (then it is
reported as soft). The .glb checks (svd, mms, ssk):

    texture     a material names its texture (extras.ftx / extras.texture)
                but has no baseColorTexture: the texture was not found
    image       an embedded image is empty or not a PNG
    morph       a mesh has morph targets but no animation drives them
    anim        an svd whose LOD lists bone animations (ban, scene
                extras.animations) that the .glb does not carry, or that
                could not be read (extras.unreadable_animations); for a
                .glb without that list: a skinned mesh whose pair has ban
                but no animation
    head        a skinned head (ssk) whose .glb has no animation
    missing     a resource of a type that is written as .glb has no .glb

and, without counting it against the resource:

    engine      the material names a texture that is in no OVL of the
                install and that the engine does not make either (lim_hi,
                5default, station, lightsphere): a dangling reference of the
                game's own data, the game has no image for it either and
                never finishes loading the mesh (docs §12.3; the .mtl says
                `# dead:`, the glb extras.dead_reference). A
                material whose txs style never samples its texture
                (SIOpaqueChrome draws ChromeEnvMap, SIWater the sky cubemap,
                SIFillZ only depth: chrome / siwater / fakeglass / watermask
                are placeholder names) has extras.texture_unused (.mtl:
                `# unused:`) and is complete; one whose texture the engine
                binds by code names it in extras.texture_from (SkySphere's
                skycol → SkyColour:tex)
    skeleton    svd .glb with no mesh: its bsh has bones but 0 vertices (a
                train car's pivot / bogie / link, whose body is another
                svd); the .glb holds the skeleton and its animations
    void        svd .glb with nothing at all: its LODs are shs with 0
                vertices (Track34's 99 `*joined_r` pieces, water-slide and
                bobsleigh bogies, Shelters/invisibleproxy)
    billboard   the svd's only LOD is a billboard (mesh type 4): the .glb is
                the textured quad the game turns towards the camera
    unbound     the animations the LOD lists have no track for a bone of
                this skeleton (the steam train's pistons, listed on its
                carriage and tender too) or no bone at all (an empty "no
                motion" ban): glTF has no channel-less animation
    lost        the svd names a LOD mesh or an animation that is in no OVL
                of the install (a dangling reference of the game's data)

With --log (the extractor's stderr of a -v batch run), the extractor's own
errors are counted per resource tag (complete.json "errors"); without -v
the log only gives a count per pair and extractor.

The verdict per tag goes to site/complete.json, which build.py merges into
the site.

Usage, from the repository root:

    build/cli/ovlextract --build-index idx.json "$ASSETS"
    build/cli/ovlextract -t all --texture-index idx.json --assets-root "$ASSETS" -o "$OUT" "$ASSETS"
    python3 site/complete.py "$OUT"            # [--assets "$ASSETS"], default: inventory's

Standard library only.
"""

from __future__ import annotations

import argparse
import bisect
import json
import math
import os
import re
import struct
import sys
from collections import Counter, defaultdict

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HERE = os.path.join(ROOT, 'site')
INVENTORY = os.path.join(HERE, 'inventory.json')
OUT = os.path.join(HERE, 'complete.json')
FORMAT_DOC = os.path.join(ROOT, 'docs', 'RCT3_OVL_FORMAT.md')
GLB_TAGS = ('svd', 'mms', 'ssk')  # resource types written one .glb each
# tags written by --types data (DataExtractor_*.cpp)
DATA_TAGS = ('ptd', 'qtd', 'pty', 'chg', 'vwg', 'enc', 'asd', 'cid', 'ced', 'rcg', 'psi', 'wai', 'was', 'ent',
             'san', 'sal', 'modelanim', 'wad', 'mdl', 'sid', 'sta', 'sat', 'prt', 'ppg', 'phd', 'ssk', 'mam')
NO_SYMBOL = ('btbl', 'flic')
EXAMPLES = 12

LABELS = {
    'texture': 'texture introuvable',
    'image': 'image vide ou illisible',
    'morph': 'morphs sans animation',
    'anim': 'animations ban absentes',
    'head': 'tête sans animation',
    'missing': 'aucun .glb écrit',
    'engine': 'référence morte du jeu : texture dans aucun OVL ni faite par le moteur ; le jeu ne finit jamais de charger ce maillage (pas un manque)',
    'skeleton': 'squelette sans géométrie (pivot / bogie / attelage de wagon : bsh à 0 sommet)',
    'void': 'visuel vide (shs à 0 sommet ni os : pièces *joined_r de Track34, bogies, proxy invisible)',
    'billboard': 'billboard seul (quad texturé tourné vers la caméra, LOD type 4)',
    'unbound': 'animations sans piste pour ces os (ou ban vide « immobile »)',
    'lost': 'LOD ou animation dans aucun OVL de l’installation (référence morte du jeu)',
    'nofile': 'aucune sortie écrite',
    'size': 'taille différente de l’OVL',
    'trunc': 'fichier tronqué ou illisible',
    'alpha': 'plan alpha non écrit (_rgba.tga)',
    'frames': 'images d’animation manquantes (_fNN.tga)',
    'sidecar': 'sidecar .json différent de l’en-tête',
    'rendertarget': 'cible de rendu sans page (rien à extraire)',
    'degenerate': 'rectangle vide dans l’OVL (rien à extraire)',
    'nopage': 'page définie par aucun OVL (rien à extraire)',
    'outside': 'rectangle qui déborde de sa page',
    'format': 'format différent de l’OVL (canaux, fréquence, bits)',
    'length': 'durée différente de l’OVL',
    'loop': 'boucle (smpl) perdue',
    'text': 'texte différent de l’OVL',
    'lang': 'absente d’une des trois langues',
    'glyphs': 'glyphes différents de l’OVL',
    'geometry': 'sommets ou triangles manquants',
    'submesh': 'sous-maillage manquant',
    'empty': 'maillage vide dans l’OVL (rien à extraire)',
    'tracks': 'os ou clés différents de l’OVL',
    'nodes': 'nœuds différents de l’OVL',
    'mismatch': 'état de connexion différent de l’OVL',
    'sections': 'pièces manquantes',
    'cars': 'voiture du train absente',
    'parts': 'partie de voiture non écrite (mobile, roues, essieux)',
    'fields': 'champ documenté absent',
    'unk': 'champ unk* que la doc ne décrit pas',
    'unk_doc': 'champ unk* sans lecteur dans le jeu (documenté, pas un manque)',
}
SOFT = {'engine', 'rendertarget', 'degenerate', 'nopage', 'empty', 'unk_doc',
        'skeleton', 'void', 'billboard', 'unbound', 'lost'}
INDEX: set[str] = set()  # base names (lower case) of every ftx / tex of the install

RULES = {
    'ftx': '.tga à la taille de l’en-tête, _rgba si alpha, _fNN par image, .ftx.json',
    'tex': '.tga à la taille de la page (FlicHeader)',
    'gsi': '.tga à la taille du rectangle, rectangle dans sa page',
    'snd': '.wav : canaux, fréquence, bits, octets et boucle de l’en-tête',
    'txt': 'chaîne du .txt.json = texte UTF-16 de l’OVL ; mêmes symboles dans les 3 langues',
    'fct': '.font.json avec tous les glyphes, page .tga',
    'ter': 'enregistrement .terrain.json complet',
    'shs': '.obj avec tous les sommets, triangles, sous-maillages ; texture de chaque sous-maillage dans le .mtl',
    'bsh': '.obj avec tous les sommets, triangles, sous-maillages ; texture de chaque sous-maillage dans le .mtl',
    'ban': '.anim.json avec les os et clés de l’OVL',
    'spl': 'écrite dans un JSON de piste / manège avec ses nœuds',
    'tks': 'section du .tracks.json, connexions = OVL, pas de unk*',
    'trr': '.ride.json avec toutes les pièces',
    'rit': '.train.json avec chaque voiture de ses emplacements',
    'ric': 'voiture avec sa partie mobile, ses roues, ses essieux',
    'anr': '.flatride.json, pas de unk*',
    'svd': '.glb : textures, images, animations ban',
    'mms': '.glb : textures, images, morphs animés',
    'ssk': '.glb : textures, images, animations de tête',
    'btbl': 'aucun symbole : lu à travers les tex',
    'flic': 'aucun symbole : lu à travers les tex',
}
for _t in DATA_TAGS:
    RULES.setdefault(_t, 'enregistrement dans le .data.json, pas de unk* non documenté')


# --- the install: a minimal OVL pair reader -----------------------------------
class Ref:
    __slots__ = ('tag', 'dp', 'sym', 'side', 'idx', 'ioff', 'extra', 'version')

    def __init__(self, tag, dp, sym, side, idx, ioff, extra, version):
        self.tag, self.dp, self.sym, self.side, self.idx = tag, dp, sym, side, idx
        self.ioff, self.extra, self.version = ioff, extra, version

    @property
    def name(self) -> str:
        return self.sym.rsplit(':', 1)[0]


class Ovl:
    """Both sides of an OVL pair as one address space of internal offsets
    (core/src/OvlParser.cpp, docs §1): blocks, loader references with their
    symbol and extra-data records, symbol resolves."""

    def __init__(self, common: str):
        self.starts: list[int] = []
        self.blocks: list[tuple[bytes, int, int]] = []
        self.refs: list[Ref] = []           # loader references that own a symbol
        self.allrefs: list[list[Ref]] = []  # per side, every loader reference in order
        self.resolves: dict[int, str] = {}  # pointer slot -> "name:tag"
        self.by_loader: dict[int, list[str]] = defaultdict(list)  # loadpointer -> resolves in order
        off = 0
        raw = []
        for side, path in enumerate((common, common[:-len('.common.ovl')] + '.unique.ovl')):
            if not os.path.exists(path):
                continue
            with open(path, 'rb') as fh:
                b = fh.read()
            parsed, off = self._side(b, off)
            raw.append((side, parsed))
        for side, (loaders, lrefs, syms, sres) in raw:
            symoff = {s[0]: s[1] for s in syms}
            row = []
            for i, (num, dp, ssp, ioff, extra) in enumerate(lrefs):
                tag, version = loaders[num] if num < len(loaders) else ('?', 0)
                sp = symoff.get(ssp)
                r = Ref(tag, dp, self.cstr(sp) if sp is not None else '', side, i, ioff, extra, version)
                row.append(r)
                if sp is not None:
                    self.refs.append(r)
            self.allrefs.append(row)
            for ptr, strp, lp in sres:
                s = self.cstr(strp)
                self.resolves[ptr] = s
                self.by_loader[lp].append(s)

    def _side(self, b: bytes, off: int):
        p = 0

        def u32():
            nonlocal p
            v = struct.unpack_from('<I', b, p)[0]
            p += 4
            return v

        def u16():
            nonlocal p
            v = struct.unpack_from('<H', b, p)[0]
            p += 2
            return v

        def skip_str():
            nonlocal p
            n = u16()
            s = b[p:p + n].decode('latin-1')
            p += n
            return s

        magic, hv, ver = u32(), u32(), u32()
        if magic != 0x4B524746:
            raise ValueError('not an OVL')
        nrefs, sub = 0, 0
        if hv == 2:
            u32()
            if ver == 4:
                nrefs = u32()
        if ver == 5:
            sub = u32()
            if sub == 1:
                u32(), u32(), u32()
                n = 0
                while True:
                    c = b[p]
                    p += 1
                    n = (n + 1) % 4
                    if c == 0:
                        break
                p += 4 - n
            nrefs = u32()
        if ver == 1:
            nrefs = u32()
        if ver not in (1, 4, 5):
            raise ValueError(f'OVL version {ver}')
        for _ in range(nrefs):
            skip_str()
        u32()
        nload = u32()
        loaders = []
        for _ in range(nload):
            skip_str(), skip_str()
            version = u32()
            loaders.append((skip_str(), version))
        sizes: list = []
        if ver == 5:
            p += 8 * nload
            for _ in range(9):
                n = u32()
                u32()
                if sub == 1:
                    u32()
                sizes.append([u32() for _ in range(n)])
            t = u32()
            if t >= 4:
                u32()
                p += t - 4
            n = u32()
            p += 4 * n
        else:
            for _ in range(9):
                n = u32()
                if ver == 4:
                    n = u32()
                    sizes.append([u32() for _ in range(n)])
                else:
                    sizes.append(n)
            if ver == 4:
                u32(), u32()
        chunk2 = []
        for i in range(9):
            count = sizes[i] if ver == 1 else len(sizes[i])
            for j in range(count):
                size = u32() if ver == 1 else sizes[i][j]
                if i == 2:
                    chunk2.append((off, size, p))
                if size:
                    self.starts.append(off)
                    self.blocks.append((b, p, size))
                off += size
                p += size
        nrel = u32()
        p += 4 * nrel
        extra_start = p + (4 if ver == 4 or (ver == 5 and sub == 1) else 0)
        per = 12 if ver == 1 else 16
        syms, lrefs, sres = [], [], []
        if len(chunk2) >= 1:
            io, size, pos = chunk2[0]
            for k in range(size // per):
                sp, dp = struct.unpack_from('<II', b, pos + k * per)
                syms.append((io + k * per, sp))
        has_res = False
        if len(chunk2) >= 2:
            io, size, pos = chunk2[1]
            q = extra_start
            for k in range(size // 20):
                num, dp, nex, _, ssp, nres = struct.unpack_from('<IIHHII', b, pos + k * 20)
                extra = []
                for _ in range(nex):
                    if q + 4 > len(b):
                        break
                    sz = struct.unpack_from('<I', b, q)[0]
                    extra.append(b[q + 4:q + 4 + sz])
                    q += 4 + sz
                lrefs.append((num, dp, ssp, io + k * 20, extra))
                has_res |= nres > 0
        if len(chunk2) >= 3 and has_res:
            io, size, pos = chunk2[2]
            for k in range(size // per):
                ptr, strp, lp = struct.unpack_from('<III', b, pos + k * per)
                sres.append((ptr, strp, lp))
        return (loaders, lrefs, syms, sres), off

    def at(self, o: int, n: int):
        i = bisect.bisect_right(self.starts, o) - 1
        if i < 0:
            return None
        b, pos, size = self.blocks[i]
        rel = o - self.starts[i]
        if rel < 0 or rel + n > size:
            return None
        return b[pos + rel:pos + rel + n]

    def u32(self, o: int):
        d = self.at(o, 4)
        return None if d is None else struct.unpack('<I', d)[0]

    def f32(self, o: int):
        d = self.at(o, 4)
        return None if d is None else struct.unpack('<f', d)[0]

    def cstr(self, o: int) -> str:
        i = bisect.bisect_right(self.starts, o) - 1
        if i < 0:
            return ''
        b, pos, size = self.blocks[i]
        s = pos + o - self.starts[i]
        e = b.find(b'\0', s, pos + size)
        return b[s:e if e >= 0 else pos + size].decode('latin-1')

    def utf16(self, o: int) -> str | None:
        i = bisect.bisect_right(self.starts, o) - 1
        if i < 0:
            return None
        b, pos, size = self.blocks[i]
        s = pos + o - self.starts[i]
        e = s
        while e + 1 < pos + size and (b[e] or b[e + 1]):
            e += 2
        return b[s:e].decode('utf-16-le', 'replace')

    # --- texture sizes ---
    def ftx_info(self, r: Ref):
        h = self.at(r.dp, 36)
        if h is None:
            return None
        _scale, w, hgt, fps, _rec, _noff, _offs, nframes, frames = struct.unpack('<9I', h)
        alphas = []
        for k in range(min(nframes, 64)):
            a = self.u32(frames + 28 * k + 0x18)
            alphas.append(bool(a))
        return w, hgt, nframes, alphas

    def tex_size(self, r: Ref):
        """tex -> FlicStruct** -> flic -> its btbl slot (docs §4.1). None: no page."""
        slot = self.u32(r.dp + 0x34)
        if not slot:
            return None
        fs = self.u32(slot)
        if fs is None:
            return None
        for row in self.allrefs:
            for k, fl in enumerate(row):
                if fl.tag != 'flic' or fl.dp != fs or not fl.extra:
                    continue
                ch = fl.extra[0]
                if fl.version == 2:  # inline FlicHeader + mips, no btbl
                    if len(ch) < 16:
                        return None
                    _fmt, w, hgt, _m = struct.unpack_from('<4I', ch, 0)
                    return w, hgt
                if len(ch) < 4:  # (an animated page lists several slots: the first is frame 0)
                    return None
                index = struct.unpack_from('<I', ch, 0)[0]
                for bt in reversed(row[:k]):
                    if bt.tag == 'btbl' and bt.extra:
                        hdr = bt.extra[0]
                        o = 8 + 16 * index
                        if o + 16 <= len(hdr):
                            _fmt, w, hgt, _m = struct.unpack_from('<4I', hdr, o)
                            return w, hgt
                        return None
                return None
        return None


# --- outputs -----------------------------------------------------------------
def tga_size(path: str):
    """(width, height, complete) of an uncompressed or RLE TGA, None if unreadable."""
    try:
        size = os.path.getsize(path)
        with open(path, 'rb') as fh:
            h = fh.read(18)
    except OSError:
        return None
    if len(h) < 18:
        return None
    idlen, cmt, kind = h[0], h[1], h[2]
    w, hgt, bpp = struct.unpack_from('<HHB', h, 12)
    if kind in (2, 3) and cmt == 0:
        return w, hgt, size >= 18 + idlen + w * hgt * bpp // 8
    return w, hgt, kind in (10, 11)


def wav_info(path: str):
    try:
        with open(path, 'rb') as fh:
            b = fh.read()
    except OSError:
        return None
    if b[:4] != b'RIFF' or b[8:12] != b'WAVE':
        return None
    p, info = 12, {'smpl': False}
    while p + 8 <= len(b):
        cid, sz = b[p:p + 4], struct.unpack_from('<I', b, p + 4)[0]
        if cid == b'fmt ':
            _f, ch, rate, _br, _ba, bits = struct.unpack_from('<HHIIHH', b, p + 8)
            info.update(channels=ch, rate=rate, bits=bits)
        elif cid == b'data':
            info['data'] = min(sz, len(b) - p - 8)
            info['declared'] = sz
        elif cid == b'smpl':
            info['smpl'] = True
        p += 8 + sz + (sz & 1)
    return info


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


def in_install(named: str) -> bool:
    base = named.rsplit(':', 1)[0].lower()
    return not INDEX or base in INDEX


def glb_problems(j: dict, blob: bytes, tag: str, pair_tags: Counter) -> list[tuple[str, str]]:
    found = []
    for m in j.get('materials', []):
        ex = m.get('extras', {})
        named = ex.get('texture_from') or ex.get('ftx') or ex.get('texture')
        if ex.get('texture_unused') or ex.get('runtime_texture'):
            continue   # the txs style draws an env map / nothing, or the game binds it at run time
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
    ex = (j.get('scenes') or [{}])[0].get('extras') or {}
    meshed = [n for n in j.get('nodes', []) if 'mesh' in n]
    if tag == 'svd' and not meshed:   # one root node = an empty shs; more = bones
        found.append(('skeleton' if len(j.get('nodes', [])) > 1 else 'void', ''))
    if tag == 'svd' and meshed and all((n.get('extras') or {}).get('billboard') for n in meshed):
        found.append(('billboard', ''))
    if tag == 'svd' and 'animations' in ex:   # what the LOD lists (SceneryExtractor scene extras)
        bound = {a.get('name', '').lower() for a in anims}
        quiet = {a.lower().split(':')[0] for k in ('unbound_animations', 'empty_animations', 'lost_animations')
                 for a in ex.get(k, [])}
        if ex.get('unreadable_animations'):
            found.append(('anim', 'illisible : ' + ', '.join(ex['unreadable_animations'])))
        gone = [a for a in ex['animations'] if a.lower().split(':')[0] not in bound | quiet]
        if gone:
            found.append(('anim', ', '.join(gone)))
        elif not anims and (ex.get('unbound_animations') or ex.get('empty_animations')):
            found.append(('unbound', ', '.join(ex.get('unbound_animations', []) + ex.get('empty_animations', []))))
        if ex.get('lost_lods') or ex.get('lost_animations'):
            found.append(('lost', ', '.join(ex.get('lost_lods', []) + ex.get('lost_animations', []))))
    elif tag == 'svd' and skinned and pair_tags.get('ban') and not anims:
        found.append(('anim', ''))
    if tag == 'ssk' and not anims:
        found.append(('head', ''))
    return found


UNK_RUN = re.compile(r'unk_?([0-9A-Fa-f]+)((?:\s*(?:\.\.|/|…)\s*(?:unk_?)?\+?(?:0x)?[0-9A-Fa-f]+)*)')


def unk_names(text: str) -> set[str]:
    """unk* names in a text, runs written `unk_40..4C` / `unk_04/08/0C` expanded (step 4)."""
    names = set()
    for m in UNK_RUN.finditer(text):
        first = m.group(1)
        names.add('unk' + first.upper())
        parts = [first] + re.findall(r'(?:\.\.|/|…)\s*(?:unk_?)?\+?(?:0x)?([0-9A-Fa-f]+)', m.group(2))
        for a, b in zip(parts, parts[1:]):
            lo, hi = int(a, 16), int(b, 16)
            if m.group(2).find('..') >= 0 and 0 < hi - lo <= 0x40:
                names.update(f'unk{v:X}' for v in range(lo, hi + 1, 4))
            names.add('unk' + b.upper())
    return {n.lower() for n in names}


def doc_unk_names(tag: str, doc: str) -> set[str]:
    """unk* names the format docs give for a tag: its registry row and its sections."""
    text = []
    for line in doc.splitlines():
        if line.startswith(f'| `{tag}`'):
            text.append(line)
    for m in re.finditer(r'^#{2,4} .*`' + re.escape(tag) + r'`.*$', doc, re.M):
        end = re.search(r'^#{2,4} ', doc[m.end():], re.M)
        text.append(doc[m.end():m.end() + (end.start() if end else 4000)])
    return unk_names('\n'.join(text))


def unk_keys(v, path='') -> list[str]:
    out = []
    if isinstance(v, dict):
        for k, x in v.items():
            if k.lower().startswith('unk'):
                out.append(path + k)
            out.extend(unk_keys(x, path + k + '.'))
    elif isinstance(v, list):
        for x in v[:8]:
            out.extend(unk_keys(x, path))
    return out


def lower_names(d: dict) -> dict:
    return {k.lower(): v for k, v in d.items()}


# --- the extractor's own errors (--log) ------------------------------------
# Log lines that are not errors (the extractor does not count them).
NOT_ERRORS = re.compile(r'^(wrote |skip|Loaded |.*: texture \S+ not found$|.* in no OVL of the install$|'
                        r'.* skipped: |.*: head animations .* not found)')
SUMMARY = re.compile(r'^(\w+): \d+ \S+ written, (\d+) error')
PAIR = re.compile(r'^\[(\d+)/(\d+)\] (.*)')


def read_log(path: str) -> dict:
    """Extractor errors of a batch log, per resource tag.

    An error line is `[extractor] <tag> <symbol>: why` (svd, tks, trr…) or
    `[extractor] <symbol>:<tag>: why` (a mesh no svd uses). Lines are kept
    per pair and only when that extractor's summary counts errors, so a
    warning of a pair that ends with 0 errors is not reported.
    """
    by_tag: dict[str, dict] = defaultdict(lambda: dict(n=0, ex=[]))
    pair, batch, failed = '?', '', 0
    buf: dict[str, list[str]] = defaultdict(list)

    def note(tag: str, msg: str, n: int = 1) -> None:
        by_tag[tag]['n'] += n
        if len(by_tag[tag]['ex']) < EXAMPLES:
            by_tag[tag]['ex'].append(f'{pair} : {msg}')

    with open(path, encoding='utf-8', errors='replace') as fh:
        for raw in fh:
            line = raw.rstrip('\n')
            m = PAIR.match(line)
            if m:
                pair = m.group(3).split('Contents/Assets/')[-1].removesuffix('.common.ovl')
                buf = defaultdict(list)
            elif line.startswith('Batch: '):
                batch = line[7:]
            elif line.startswith('error: '):   # the pair threw: nothing was extracted
                failed += 1
                note('ovl', line[7:])
            elif (m := SUMMARY.match(line)):
                ext, n = m.group(1), int(m.group(2))
                lines = buf.pop(ext, [])
                if not n:
                    continue
                failed += 1
                for msg in lines[:n]:
                    t = (re.match(r'^(\w{3}) \S+: ', msg) or re.match(r'^[^ :]+:(\w{3}): ', msg)
                         or re.match(r'^(\w{3}): ', msg))
                    note(t.group(1) if t else ext, msg)
                if len(lines) < n:   # a run without -v: only the count is known
                    note(ext, f'{n - len(lines)} erreur(s), détail avec -v', n - len(lines))
            elif (m := re.match(r'^\[(\w+)\] (.*)', line)) and not NOT_ERRORS.match(m.group(2)):
                buf[m.group(1)].append(m.group(2))
    m = re.search(r'(\d+) failed', batch)   # without -v only every 100th pair is named
    return dict(batch=batch, failed=int(m.group(1)) if m else failed,
                tags={t: d for t, d in sorted(by_tag.items(), key=lambda kv: -kv[1]['n'])})


# --- the checks --------------------------------------------------------------
class Report:
    def __init__(self):
        self.t = defaultdict(lambda: dict(n=0, ok=0, issues=Counter(), ex=defaultdict(list)))

    def add(self, tag: str, where: str, found: list[tuple[str, str]]) -> None:
        d = self.t[tag]
        d['n'] += 1
        if all(k in SOFT for k, _ in found):
            d['ok'] += 1
        for kind in dict.fromkeys(k for k, _ in found):
            detail = next(x for k, x in found if k == kind)
            d['issues'][kind] += 1
            if len(d['ex'][kind]) < EXAMPLES:
                d['ex'][kind].append(where + (f' ({detail})' if detail else ''))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('output', help='folder of a full extraction (-t all)')
    ap.add_argument('--assets', help='Assets folder of the game install (default: the one site/inventory.json scanned)')
    ap.add_argument('--index', help='ignored: the texture names now come from the install itself')
    ap.add_argument('--log', help="the extractor's stderr of a -v batch run: its errors, per tag")
    args = ap.parse_args()
    if not os.path.exists(INVENTORY):
        sys.exit(f'{INVENTORY} missing: run site/build.py first')
    with open(INVENTORY, encoding='utf-8') as fh:
        inventory = json.load(fh)
    assets = args.assets or inventory['assets']
    with open(FORMAT_DOC, encoding='utf-8') as fh:
        doc = fh.read()
    out_root = os.path.abspath(args.output)
    pairs = [p['p'] for p in inventory['pairs']]
    pair_set = set(pairs)

    # every output file, by the pair folder that owns it (the folder itself or a parent)
    files: dict[str, dict[str, str]] = defaultdict(dict)
    for folder, _dirs, names in os.walk(out_root):
        rel = os.path.relpath(folder, out_root).replace(os.sep, '/')
        probe = rel
        while probe and probe != '.' and probe not in pair_set:
            probe = probe.rsplit('/', 1)[0] if '/' in probe else ''
        if not probe or probe == '.':
            continue
        for f in names:
            files[probe].setdefault(f.lower(), os.path.join(folder, f))
    print(f'{sum(map(len, files.values()))} output files under {len(files)} pair folders', file=sys.stderr)

    # pass 1: read every pair, texture sizes of the whole install (gsi pages live anywhere)
    ovls: dict[str, Ovl] = {}
    tex_dims: dict[str, tuple[int, int]] = {}
    for p in pairs:
        try:
            o = Ovl(os.path.join(assets, p + '.common.ovl'))
        except (OSError, ValueError, struct.error) as e:
            print(f'{p}: {e}', file=sys.stderr)
            continue
        ovls[p] = o
        for r in o.refs:
            if r.tag == 'ftx':
                fi = o.ftx_info(r)
                INDEX.add(r.name.lower())
                if fi:
                    tex_dims.setdefault(r.sym.lower(), fi[:2])
                    tex_dims.setdefault(r.name.lower() + ':*', fi[:2])
            elif r.tag == 'tex':
                INDEX.add(r.name.lower())
                ts = o.tex_size(r)
                if ts:
                    tex_dims.setdefault(r.sym.lower(), ts)
                    tex_dims.setdefault(r.name.lower() + ':*', ts)

    rep = Report()
    unk_doc = {t: doc_unk_names(t, doc) for t in set(DATA_TAGS) | {'ter', 'tks', 'trr', 'anr', 'rit', 'ric'}}
    unk_doc['ter'].add('unk')  # §19: the 3 trailing floats, "read by nothing in the game"
    # the Attraction block is shared (§16.1, written out under chg in §21.2)
    shared = {'attraction': doc_unk_names('chg', doc) | unk_names(
        doc[doc.find('### 16.1'):doc.find('### 16.2')])}
    languages = {}
    trains_later: list = []
    cars_written: set[str] = set()
    ssk_data: dict[tuple[str, str], list] = {}

    def unk_found(tag: str, record) -> list[tuple[str, str]]:
        found = []
        for k in unk_keys(record):
            leaf = k.rsplit('.', 1)[-1].lower().replace('_', '')
            known = unk_doc.get(tag, set()) | shared.get(k.split('.', 1)[0] if '.' in k else '', set())
            found.append(('unk_doc' if leaf in known else 'unk', k))
        return found

    def load(path: str):
        try:
            with open(path, encoding='utf-8') as fh:
                return json.load(fh)
        except (OSError, ValueError):
            return None

    for p in pairs:
        o = ovls.get(p)
        if o is None:
            continue
        here = files.get(p, {})
        base = p.rsplit('/', 1)[-1]
        tags = Counter(r.tag for r in o.refs)

        def out(name: str):
            return here.get(name.lower())

        # JSON outputs of the pair, loaded once
        jsons: dict[str, list] = defaultdict(list)
        for f, path in here.items():
            m = re.search(r'\.(data|people|tracks|ride|train|car|flatride|sids|splines|txt|terrain|font)\.json$', f)
            if m:
                j = load(path)
                if j is not None:
                    jsons[m.group(1)].append((f, j))
        data_records: dict[str, dict[str, dict]] = defaultdict(dict)
        for _f, j in jsons['data']:
            for tag, recs in j.items():
                for rec in recs if isinstance(recs, list) else []:
                    data_records[tag][str(rec.get('symbol', '')).lower()] = rec
        splines: dict[str, dict] = {}
        for kind in ('tracks', 'ride', 'flatride', 'splines'):
            for _f, j in jsons[kind]:
                sp = j if kind == 'splines' else j.get('splines', {})
                if isinstance(sp, dict):
                    for k, v in sp.items():
                        if isinstance(v, dict):
                            splines[k.lower()] = v
        sections = {}
        for _f, j in jsons['tracks']:
            for s in j.get('sections', []):
                sections[s.get('name', '').lower()] = s
        cars = {}
        for f, j in jsons['train']:
            for k, v in j.get('cars', {}).items():
                cars[k.lower()] = v
        for f, j in jsons['car']:
            cars[str(j.get('symbol', f)).lower()] = j
        texts = {}
        for _f, j in jsons['txt']:
            texts.update(j)
        terrain = {}
        for _f, j in jsons['terrain']:
            for rec in j if isinstance(j, list) else []:
                terrain[rec.get('symbol', '').lower()] = rec
        fonts = {f[:-len('.font.json')]: j for f, j in jsons['font']}
        people = defaultdict(set)
        for _f, j in jsons['people']:
            for key, tag in (('parts', 'prt'), ('part_groups', 'ppg'), ('heads', 'phd'), ('simple_skins', 'ssk'),
                             ('morph_meshes', 'mms')):
                people[tag].update(str(x.get('symbol', '')).lower() for x in j.get(key, []))
        trains = {str(j.get('train', '')).lower(): j for _f, j in jsons['train']}
        rides = {}
        for f, j in jsons['ride']:
            rides[f[:-len('.ride.json')]] = j
        flats = {f[:-len('.flatride.json')]: j for f, j in jsons['flatride']}

        for r in o.refs:
            tag, name, where = r.tag, r.name, f'{p}/{r.name}'
            low = name.lower()
            found: list[tuple[str, str]] = []

            if tag == 'ftx':
                fi = o.ftx_info(r)
                t = out(name + '.tga')
                ts = tga_size(t) if t else None
                if not t:
                    found.append(('nofile', ''))
                elif ts is None or not ts[2]:
                    found.append(('trunc', ''))
                elif fi and ts[:2] != fi[:2]:
                    found.append(('size', f'{ts[0]}×{ts[1]} au lieu de {fi[0]}×{fi[1]}'))
                if fi:
                    w, hgt, nframes, alphas = fi
                    if alphas and alphas[0] and not out(name + '_rgba.tga'):
                        found.append(('alpha', ''))
                    lost = [k for k in range(1, nframes) if not out(f'{name}_f{k:02d}.tga')]
                    if lost:
                        found.append(('frames', f'{len(lost)} sur {nframes - 1}'))
                    side = load(out(name + '.ftx.json')) if out(name + '.ftx.json') else None
                    if not side or side.get('width') != w or side.get('height') != hgt or \
                            side.get('frame_count', 1) != nframes:
                        found.append(('sidecar', ''))
                rep.add(tag, where, found)

            elif tag == 'tex':
                size = o.tex_size(r)
                t = out(name + '.tga')
                if size is None:
                    found.append(('rendertarget', '') if not t else ('size', 'page introuvable dans l’OVL'))
                elif not t:
                    found.append(('nofile', ''))
                else:
                    ts = tga_size(t)
                    if ts is None or not ts[2]:
                        found.append(('trunc', ''))
                    elif ts[:2] != size:
                        found.append(('size', f'{ts[0]}×{ts[1]} au lieu de {size[0]}×{size[1]}'))
                rep.add(tag, where, found)

            elif tag == 'gsi':
                page = o.resolves.get(r.dp + 4) or o.resolves.get(r.dp) or ''
                co = o.u32(r.dp + 8)
                rect = [o.u32(co + 4 * k) for k in range(4)] if co is not None else [None] * 4
                if None in rect:
                    found.append(('trunc', 'rectangle illisible'))
                else:
                    left, top, right, bottom = rect
                    dims = tex_dims.get(page.lower()) or tex_dims.get(page.rsplit(':', 1)[0].lower() + ':*')
                    # <name>.gsi.tga when a texture of the pair has the same name (LoadingScreen)
                    t = out(name + '.gsi.tga') or out(name + '.tga')
                    if right <= left or bottom <= top:
                        found.append(('degenerate', f'{left},{top},{right},{bottom}'))
                    elif dims is None:
                        found.append(('nopage', page))
                    else:
                        pw, ph = dims
                        if right > pw or bottom > ph:
                            found.append(('outside', f'{left},{top},{right},{bottom} dans {page} {pw}×{ph}'))
                        want = (min(right, pw) - min(left, pw), min(bottom, ph) - min(top, ph))
                        ts = tga_size(t) if t else None
                        if not t:
                            found.append(('nofile', ''))
                        elif ts is None or not ts[2]:
                            found.append(('trunc', ''))
                        elif ts[:2] != want:
                            found.append(('size', f'{ts[0]}×{ts[1]} au lieu de {want[0]}×{want[1]}'))
                rep.add(tag, where, found)

            elif tag == 'snd':
                h = o.at(r.dp, 80)
                t = out(name + '.wav')
                wi = wav_info(t) if t else None
                if not t:
                    found.append(('nofile', ''))
                elif wi is None or 'data' not in wi:
                    found.append(('trunc', ''))
                elif h:
                    _fmt, ch, rate = struct.unpack_from('<HHI', h, 0)
                    bits = struct.unpack_from('<H', h, 0x0E)[0]
                    loop = struct.unpack_from('<i', h, 0x3C)[0]
                    s1, s2 = struct.unpack_from('<i', h, 0x44)[0], struct.unpack_from('<i', h, 0x4C)[0]
                    want = s1 + (s2 if ch == 2 else 0)
                    if (wi.get('channels'), wi.get('rate'), wi.get('bits')) != (ch, rate, bits):
                        found.append(('format', f"{wi.get('channels')} can. {wi.get('rate')} Hz {wi.get('bits')} b "
                                                f"au lieu de {ch} can. {rate} Hz {bits} b"))
                    if wi['data'] != want or wi['declared'] != want:
                        found.append(('length', f"{wi['data']} octets au lieu de {want}"))
                    if bool(loop == 1) != wi['smpl']:
                        found.append(('loop', ''))
                rep.add(tag, where, found)

            elif tag == 'txt':
                if not jsons['txt']:
                    found.append(('nofile', ''))
                elif name not in texts:
                    found.append(('nofile', 'chaîne absente du .txt.json'))
                else:
                    want = o.utf16(r.dp)
                    if want is not None and texts[name] != want:
                        found.append(('text', repr(texts[name][:30])))
                if p.lower().startswith('gui/'):
                    languages.setdefault(p, set()).add(name)
                rep.add(tag, where, found)

            elif tag == 'fct':
                fj = fonts.get(low) or next((v for k, v in fonts.items() if k.lower() == low), None)
                if fj is None:
                    found.append(('nofile', ''))
                else:
                    n = o.u32(r.dp + 0x10)
                    if fj.get('glyph_count') != n or len(fj.get('glyphs', [])) != n:
                        found.append(('glyphs', f"{len(fj.get('glyphs', []))} au lieu de {n}"))
                    page = o.resolves.get(r.dp + 0x14, name + ':tex')
                    if not out(name + '.tga'):
                        found.append(('nopage' if page.rsplit(':', 1)[0].lower() not in INDEX else 'nofile', page))
                rep.add(tag, where, found)

            elif tag == 'ter':
                rec = terrain.get(low)
                if rec is None:
                    found.append(('nofile', ''))
                else:
                    for k in ('addon', 'number', 'type', 'texture', 'description', 'icon', 'colour_simple',
                              'colour_map', 'inv_width', 'inv_height'):
                        if rec.get(k) is None:
                            found.append(('fields', k))
                    found += unk_found(tag, rec)
                rep.add(tag, where, found)

            elif tag in ('shs', 'bsh'):
                hd = o.at(r.dp, 0x2C)
                objp, mtlp = out(name + '.obj'), out(name + '.mtl')
                if hd is None:
                    found.append(('trunc', 'en-tête illisible'))
                else:
                    vc, ic = struct.unpack_from('<II', hd, 0x18)
                    table = struct.unpack_from('<I', hd, 0x28)[0]
                    nsub = 0
                    while nsub < 256:
                        v = o.u32(table + 4 * nsub)
                        if v is None or v == 0xFFFFFFFF:
                            break
                        nsub += 1
                    if vc == 0 or ic == 0:
                        found.append(('empty', ''))
                    elif not objp:
                        found.append(('nofile', ''))
                    else:
                        with open(objp, 'rb') as fh:
                            ob = b'\n' + fh.read()
                        nv, nf, ng = ob.count(b'\nv '), ob.count(b'\nf '), ob.count(b'\nusemtl ')
                        if nv != vc or nf != ic // 3:
                            found.append(('geometry', f'{nv} sommets / {nf} faces au lieu de {vc} / {ic // 3}'))
                        if ng < nsub:
                            found.append(('submesh', f'{ng} sur {nsub}'))
                        mats = o.by_loader.get(r.ioff, [])
                        ftxs = [m for m in mats if m.endswith(':ftx') or m.endswith(':tex')]
                        mtl = open(mtlp, encoding='utf-8', errors='replace').read() if mtlp else ''
                        blocks = {}
                        for blk in mtl.split('newmtl ')[1:]:
                            m = re.search(r'# tex: (\S+)', blk)
                            if m:
                                blocks.setdefault(m.group(1).lower(), []).append(
                                    'map_Kd' in blk or '# unused:' in blk or '# runtime:' in blk)
                        for tx in dict.fromkeys(ftxs):
                            if tx.lower() in ('null:ftx', ':ftx'):
                                continue
                            if not any(blocks.get(tx.lower(), [False])):
                                found.append(('texture' if in_install(tx) else 'engine', tx))
                rep.add(tag, where, found)

            elif tag == 'ban':
                aj = load(out(name + '.anim.json')) if out(name + '.anim.json') else None
                if not o.u32(r.dp):
                    found.append(('empty', 'aucun os'))
                elif aj is None:
                    found.append(('nofile', ''))
                else:
                    nb, bones = o.u32(r.dp), o.u32(r.dp + 4)
                    want = []
                    for k in range(min(nb or 0, 512)):
                        e = o.at(bones + 20 * k, 20)
                        if e:
                            _n, tc, _tp, rc, _rp = struct.unpack('<5I', e)
                            want.append((tc, rc))
                    got = [(len(b.get('translate', [])), len(b.get('rotate', []))) for b in aj.get('bones', [])]
                    if got != want:
                        found.append(('tracks', f'{len(got)} os au lieu de {len(want)}' if len(got) != len(want)
                                      else 'nombre de clés'))
                rep.add(tag, where, found)

            elif tag == 'spl':
                sj = splines.get(low)
                if sj is None:
                    found.append(('nofile', ''))
                else:
                    n = o.u32(r.dp)
                    if len(sj.get('nodes', [])) != n:
                        found.append(('nodes', f"{len(sj.get('nodes', []))} au lieu de {n}"))
                rep.add(tag, where, found)

            elif tag == 'tks':
                s = sections.get(low)
                if s is None:
                    found.append(('nofile', ''))
                else:
                    v = [o.u32(r.dp + k) for k in (0x08, 0x0C, 0x10, 0x14, 0x48, 0x4C, 0x64, 0x68)]
                    ent, ext = s.get('entry', {}), s.get('exit', {})
                    got = [ent.get('curve'), ext.get('curve'), s.get('special'), s.get('direction'),
                           ent.get('slope'), ent.get('bank'), ext.get('slope'), ext.get('bank')]
                    names = ('entry.curve', 'exit.curve', 'special', 'direction', 'entry.slope', 'entry.bank',
                             'exit.slope', 'exit.bank')
                    bad = [nm for nm, a, b in zip(names, got, v) if a != b]
                    if bad:
                        found.append(('mismatch', ', '.join(bad)))
                    for k in ('geometry', 'sid', 'splines'):
                        if not s.get(k):
                            found.append(('fields', k))
                    found += unk_found(tag, s)
                rep.add(tag, where, found)

            elif tag == 'trr':
                rj = rides.get(low) or next((v for k, v in rides.items() if k.lower() == low), None)
                if rj is None:
                    found.append(('nofile', ''))
                else:
                    first = o.u32(r.dp)
                    n = o.u32(r.dp + 300 + 4) if first == 0xFFFFFFFF else o.u32(r.dp + 80)
                    got = len(rj.get('sections', []))
                    if n is not None and got != n:
                        found.append(('sections', f'{got} au lieu de {n}'))
                    found += unk_found(tag, rj)
                rep.add(tag, where, found)

            elif tag == 'rit':
                tj = trains.get(low)
                if tj is None:
                    found.append(('nofile', ''))
                else:
                    want = {v for v in tj.get('car_roles', {}).values() if v}
                    for k in range(6):
                        s = o.resolves.get(r.dp + 8 + 4 * k)
                        if s:
                            want.add(s.rsplit(':', 1)[0])
                    # a link car (ArrowsLink…) lives in a pair of its own: checked once every pair is read
                    trains_later.append((where, {c.lower() for c in want if c.lower() not in cars},
                                         found + unk_found(tag, {k: v for k, v in tj.items() if k != 'cars'})))
                    continue
                rep.add(tag, where, found)

            elif tag == 'ric':
                cj = cars.get(low)
                if cj is not None:
                    cars_written.add(low)
                if cj is None:
                    found.append(('nofile', ''))
                else:
                    if o.resolves.get(r.dp + 20) and not cj.get('moving_svd'):
                        found.append(('parts', 'moving_svd'))
                    wheels = sum(1 for k in (164, 172, 180, 188) if o.resolves.get(r.dp + k))
                    if wheels > sum(1 for k in cj if k.startswith('wheels_')):
                        found.append(('parts', 'roues'))
                    axles = sum(1 for k in (196, 200) if o.resolves.get(r.dp + k))
                    if axles > sum(1 for k in cj if k.startswith('axle_')):
                        found.append(('parts', 'essieux'))
                    found += unk_found(tag, cj)
                rep.add(tag, where, found)

            elif tag == 'anr':
                fj = flats.get(low) or next((v for k, v in flats.items() if k.lower() == low), None)
                if fj is None:
                    found.append(('nofile', ''))
                else:
                    for k in ('attraction', 'ride', 'sid'):
                        if not fj.get(k):
                            found.append(('fields', k))
                    found += unk_found(tag, fj)
                rep.add(tag, where, found)

            elif tag in GLB_TAGS:
                pass  # the .glb pass below

            if tag in DATA_TAGS and tag not in GLB_TAGS or tag == 'ssk':
                rec = data_records.get(tag, {}).get(r.sym.lower())
                dfound = []
                if rec is None:
                    dfound.append(('nofile', 'absent du .data.json'))
                else:
                    dfound += unk_found(tag, rec)
                if tag in ('prt', 'ppg', 'phd') and p.startswith('Characters/') and low not in people[tag]:
                    dfound.append(('nofile', 'absent du .people.json'))
                if tag == 'ssk':
                    ssk_data[(p, low)] = dfound  # one verdict with its .glb, below
                else:
                    rep.add(tag, where, dfound)

        # the .glb pass (svd, mms, ssk): every glb of the pair folder
        wanted = {r.name.lower(): r.tag for r in o.refs if r.tag in GLB_TAGS}
        seen = set()
        for f, path in here.items():
            if not f.endswith('.glb') or f[:-4] not in wanted:
                continue
            tag = wanted[f[:-4]]
            seen.add(f[:-4])
            try:
                j, blob = read_glb(path)
                found = glb_problems(j, blob, tag, tags)
            except (ValueError, KeyError, IndexError, struct.error) as e:
                found = [('image', f'glb illisible: {e}')]
            rep.add(tag, os.path.relpath(path, out_root), found + ssk_data.get((p, f[:-4]), []))
        for nm, tag in wanted.items():
            if nm not in seen:
                rep.add(tag, f'{p}/{nm}', [('missing', '')] + ssk_data.get((p, nm), []))

    for where, want, found in trains_later:
        lost = sorted(c for c in want if c not in cars_written)
        rep.add('rit', where, found + ([('cars', ', '.join(lost[:3]))] if lost else []))

    # the three language files hold the same symbols
    if len(languages) > 1:
        every = set().union(*languages.values())
        for p, syms in languages.items():
            lost = every - syms
            if lost:
                d = rep.t['txt']
                d['issues']['lang'] += len(lost)
                d['ex']['lang'].extend(f'{p}/{s}' for s in sorted(lost)[:EXAMPLES - len(d['ex']['lang'])])

    for t in NO_SYMBOL:
        rep.t[t]  # noqa: B018 — listed with n = 0

    result = {}
    for tag in sorted(rep.t):
        d = rep.t[tag]
        result[tag] = dict(
            n=d['n'], ok=d['ok'], rule=RULES.get(tag, ''),
            issues=[dict(k=k, label=LABELS[k], n=c, ex=d['ex'][k], soft=k in SOFT) for k, c in d['issues'].most_common()],
        )
        pct = 100 * d['ok'] / d['n'] if d['n'] else 100
        print(f"{tag}: {d['ok']}/{d['n']} complets ({pct:.1f} %)")
        for k, c in d['issues'].most_common():
            print(f"    {c:>6}  {LABELS[k]}   ex. {d['ex'][k][0] if d['ex'][k] else ''}")
    errors = read_log(args.log) if args.log else None
    if errors:
        print(f"extracteur : {errors['batch'] or '?'} ; {errors['failed']} paire(s) en erreur")
        for t, d in errors['tags'].items():
            print(f"    {d['n']:>6}  {t}   ex. {d['ex'][0] if d['ex'] else ''}")
    with open(OUT, 'w', encoding='utf-8') as fh:
        json.dump(dict(output=out_root, tags=result, errors=errors), fh, ensure_ascii=False, indent=1)
    print(f'-> {OUT}')
    return 0


if __name__ == '__main__':
    sys.exit(main())
