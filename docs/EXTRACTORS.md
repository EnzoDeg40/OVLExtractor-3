# Extractors & Tooling

How `OVLExtractor-3` turns the raw bytes documented in
[RCT3_OVL_FORMAT.md](RCT3_OVL_FORMAT.md) into files you can open in standard
tools (Audacity, Blender, GIMP, Preview, browsers …). For the file-format
spec itself, see the sibling document.


## 1. Architecture overview

```
core/                    libovlcore — pure C++17 parser
  └─ OvlParser           reads .common.ovl + .unique.ovl into two OvlData,
                         resolves internal offsets → file positions, hands
                         out linked-file / loader / symbol-resolve tables.

extractors/              libovlextractors — strategy per loader tag
  ├─ DumpExtractor       textual structural dump (debug)
  ├─ SoundExtractor      snd → .wav (PCM, optional `smpl` loop chunk)
  ├─ TextureExtractor    ftx/tex/fts/ftt → .tga + .ovltex + .json
  ├─ AtlasExtractor      gsi → cropped sprite .tga
  ├─ ModelExtractor      shs/bsh/mms → .obj + .mtl, ban → .anim.json
  ├─ PeopleExtractor     prt/ppg/phd/mms/ssk → .people.json + one .glb per mesh (§5.5)
  ├─ SceneryExtractor    svd → self-contained .glb per scenery item (§5.4)
  ├─ ShapeReader         shared in-memory readers: shs/bsh (+ bones), ban, svd, mms, ssk
  ├─ GltfWriter          dependency-free glTF 2.0 .glb writer + PNG encoder
  └─ TextureIndex        symbol → OVL JSON map + lookup helper

cli/                     ovlextract single binary, CLI11-based
```

All extractors implement `IResourceExtractor`:

```cpp
class IResourceExtractor {
    virtual std::string_view name() const = 0;
    virtual ExtractResult extract(const OvlParser&, const ExtractContext&) = 0;
};

struct ExtractContext {
    std::filesystem::path                  output_dir;
    bool                                   overwrite = false;
    std::function<void(std::string_view)>  log;
    const TextureIndex*                    texture_index = nullptr;  // §6
    bool                                   auto_extract_textures = false;
    bool                                   all_lods = false;         // §5.4
};
```

The split is intentional: `core/` has **zero** UI / runtime dependencies and
can be embedded into other projects (Qt, command-line, web); `extractors/`
contains the per-resource decoding strategies.


## 2. SoundExtractor — `snd` → `.wav`

Per §6 of the format doc, each `snd` has an 80-byte header + 1-2 raw PCM
channel blobs at internal offsets.

What the extractor does:

1. Read the SidSoundHeader at `datapointer`.
2. Sanity check (`fmt == 1`, `channels ∈ {1, 2}`, `1000 ≤ samplerate ≤ 192000`).
3. Read `channel1_size` bytes from `channel1` (and same for channel2 if
   stereo). Interleave to `LRLRLR…` when stereo.
4. Write a minimal RIFF WAVE — `fmt ` (16 B) + `data` (raw PCM).
5. If `loop == 1`, append a `smpl` chunk per the WAV sampler-data spec:
   one forward-loop entry, start=0, end=`total_samples - 1`, infinite play
   count. Audacity / SoundForge / most DAWs round-trip it automatically.

Output: `<symbol>.wav` per `snd` linkedfile, mono or stereo PCM 16-bit (or
8-bit if the source is 8-bit).

CLI:
```bash
ovlextract --types sound --output-dir /tmp/wavs Sounds.common.ovl
```

Real-world numbers (`Sounds.{common,unique}.ovl`): 334 sounds total, 58
of them looping (ambient SFX: water, hums, lava, gears, hydraulics).


## 3. TextureExtractor — `ftx/tex/fts/ftt` → `.tga` + `.ovltex` + `.json`

Per §3 of the format doc, all FTX format codes (3–9) share the same
indexed8 + BGRA palette layout, so a single decode path handles them all;
`tex` pages go through the bitmap-table chain instead (§3.1 below).

What the extractor does for each linked file with tag `ftx`, `fts`,
or `ftt`:

1. Locate the data block, read its full size (header + palette + small
   metadata) and dump it verbatim as `<symbol>.ovltex` — kept around so
   future RE can be done offline without re-running the extractor.
2. Parse the FlexiTexture header (format docs §3.1) and follow its pointers:
   frame 0 → palette, index plane, alpha plane.
3. Sanity check dimensions (`0 < w,h ≤ 8192`); skip otherwise.
4. Map each index through the BGRA palette.
5. Write `<symbol>.tga` **opaque** (alpha 255) and, when the texture has an
   alpha plane, `<symbol>_rgba.tga` with it (32-bit, top-down). The split is
   deliberate — the plane is only meaningful where an alpha-tested material
   samples the texture and is often 0 elsewhere (format docs §3.5).
6. Write `<symbol>.ftx.json` sidecar with parsed header fields (not `<symbol>.json`: a scenery item of the same name, e.g. `Alpine:svd` next to `Alpine:ftx`, writes its manifest there).

Output per linked file:
- `<symbol>.tga`       — opaque, viewable in any tool
- `<symbol>_rgba.tga`  — same pixels + the ftx alpha plane (cut-outs)
- `<symbol>.ovltex`    — raw bytes (for offline RE)
- `<symbol>.ftx.json`  — `{symbol, loader_tag, format_code, width, height,
                          recolorable, frame_count, has_alpha_plane,
                          pixel_internal_offset, raw_block_size}`

Recolorable textures (`recolorable` ≠ 0) come out in their blue / magenta /
yellow remap-mask colours — see format docs §3.8. Animated textures
(`frame_count` > 1) write every frame: frame 0 as `<symbol>.tga`, frame k as
`<symbol>_fNN.tga`, with `fps` and `frame_sequence` in the `.json` (§3.9).

Full-install check: 1594 / 1594 ftx decode (≈ 15 s, 618 MB of output).

CLI:
```bash
ovlextract --types texture --output-dir /tmp/textures Main.common.ovl
```

There's also a programmatic single-symbol entry point used by the auto-
texture pipeline (§6.2):

```cpp
bool TextureExtractor::extract_symbol(const OvlParser&,
                                      const std::string& symbol_lc,
                                      const ExtractContext&);
```

It case-insensitively matches the requested symbol against every
linkedfile and extracts just that one.

### 3.1 `tex` pages

A `tex` symbol is one page of the pair's bitmap table (format docs §4.1):
`resolve_tex_page` follows the wrapper's `FlicStruct**` to the `flic` loader
reference, reads the page index from that loader's extra-data record, and
takes the `FlicHeader` + packed mip chain of that slot from the preceding
`btbl`'s two records (or, for a version-2 `flic`, the inline per-mip layout
with its row pitch). Level 0 is decoded — DXT1 / DXT3 / DXT5 blocks or raw
A8R8G8B8 — and written as `<symbol>.tga` (32-bit BGRA, top-left origin, as
stored: some pages are authored bottom-up, format docs §4.3). No `.ovltex` /
`.json` sidecar for `tex`.

Full-install check: 766 of the 783 `tex` symbols decode; the 17 others are
render targets with no page (`DrawSolidColour`, `GUIRenderer*`, `WaterSurface`
…) and are logged as skipped. `--verbose` prints the page's size, format, mip
count and table slot for each.

## 4. AtlasExtractor — `gsi` + parent `ftx`/`tex` → cropped `.tga`

Per §5 of the format doc, each `gsi` describes a rectangle within a parent
texture (referenced symbolically through the symbol-resolves table).

What the extractor does:

1. **Pass 1**: walk both sides of the OVL pair; for every texture loader
   (`ftx`/`tex`/`fts`/`ftt`), decode it to a `DecodedTexture { width, height,
   BGRA pixels }` — ftx through `TextureExtractor::decode_ftx_bgra`, tex
   through `TextureExtractor::decode_tex_bgra` (the bitmap-table chain,
   §3.1). Store decoded textures in a map keyed by lower-cased symbol
   (symbols are case-insensitive: `Gui2LargeIcons2` and `GUI2LargeIcons2`
   are the same page).
2. **Pass 2**: walk both sides for `gsi` linked files. For each:
   - Read the texture-ref slot via `symbolresolves` (`gsi+4` then `gsi+0`).
   - Read the four-u32 rectangle at the coord-block offset (gsi+8).
   - Look up the parent texture in the map. A page of another pair
     (StaffUniforms' `Icon` → `IconsShared:tex`) is found through the
     global index (`--texture-index` + `--assets-root`), each OVL parsed and
     each page decoded once per pair; skip with a log line if absent.
   - Crop the rectangle (clamped to the texture's bounds) and write
     `<gsi_symbol>.tga`, or `<gsi_symbol>.gsi.tga` when a texture of the pair
     has the same name (`LoadingScreen:gsi` and `LoadingScreen:tex`: the page
     keeps `LoadingScreen.tga`). A degenerate rect (zero area, a few of
     `Main`'s) is skipped, not counted as an error.

Sprite transparency comes from the ftx alpha plane or the DXT3 / A8R8G8B8
alpha of the page. A `tex` page is stored bottom-up and its gsi rects count
from the top of the upright page (format docs §4.3, §5), so the page is
turned upright (`TextureExtractor::flip_rows`) before it is sliced: every
sprite comes out upright. `--types texture` writes the pages upright too.

Output: one `<sprite>.tga` (or `<sprite>.gsi.tga`) per resolvable `gsi` linked file.

CLI:
```bash
ovlextract --types atlas --output-dir /tmp/sprites Main.common.ovl
```

Full-install check: 3 651 sprites from the 3 679 `gsi` of the game (17 pairs  0 errors); the 28 left are 20 degenerate rects and gsi whose page is `RCT1_icons` (defined by no OVL) or a render target.

### 4.1 FontExtractor — `fct` → `.font.json` + glyph page

Format docs §17. For each `fct` (the six fonts of `Main` and the four
resolution-scaled ones of each `gui/<800|1024|1280>/Resolution`):

1. Read the 112-byte font: face name, weight, line gap / ascent / descent
   (em), glyph count, the code-point table flag, the glyph and code tables.
2. Decode its `<name>:tex` page through the bitmap-table chain and flip it
   upright (font pages are stored bottom-up) → `<name>.tga`.
3. Write `<name>.font.json`: the face, metrics, `page`, `page_size` and a
   `glyphs` array with, per glyph, `code`, `advance_em`, `spacing_em`,
   `offset` (x right of the pen, y up from the baseline to the bitmap's
   bottom edge, pixels), and for the glyphs the page pre-renders, `uv`
   (stored orientation) and `rect` (upright pixel rect in the `.tga`).

To draw a string: `x += advance_em × size` per glyph, each bitmap at
`(pen_x + offset_x, baseline − height − offset_y)`; the size is the font's
`<name>:flt` symbol (Tiny 9, Small 12, Medium 16, Large 21).

```bash
ovlextract --types font -o /tmp/fonts gui/1024/Resolution.common.ovl
# → GUIFontScaledTiny/Small/Medium/Large.font.json + .tga (Tahoma 9, Verdana 12, Arial 16, Arial bold 21)
```

All 18 fonts of the install decode (`LucidaConsole` keeps uv only: its page
is declared by no OVL).

### 4.2 TextExtractor — `txt` → `.txt.json`

Format docs §18. Every `txt` of the pair (null-terminated UTF-16LE) is read
through `read_text` and written as UTF-8 into one `<ovl>.txt.json`,
`{"Symbol": "string", …}` sorted by symbol.

```bash
ovlextract --types text -o /tmp/text gui/French.common.ovl
# → French.txt.json (12 388 strings)
```

The 16 pairs that carry text (the three language files, `Main`, the
`Style` packs, the content packs, the staff-uniform icons) give 38 726
strings, 0 errors.

### 4.2.1 TerrainExtractor — `ter` → `.terrain.json`

Format docs §19. Every `ter` of the pair (ground and cliff surfaces of the land
tools) as one JSON record: symbol, addon, number, type (`ground`, `cliff`,
`blended_ground`), texture symbol, interface key and icon, colours, and the
inverse world size of the texture (`inv_width`, `inv_height`).

```bash
ovlextract -t terrain -t texture -o out/terrain terrain/RCT3/Terrain_RCT3.common.ovl
# → Terrain_RCT3.terrain.json (32 types) + Terrain_NN.tga, TerrainCliffN.tga
```

The two terrain pairs give 38 types and 38 textures, 0 errors.

### 4.3 `scripts/ovl_text_pack.py` — write a language file back

The reverse of 4.2, for `gui/<Language>` pairs only (format docs §18.1): take
a template pair, a JSON of texts and write a new pair whose strings may have
any length. Symbols the JSON omits keep the template text; symbols it adds
are refused (the symbol set, and so the hashes, come from the template).

```bash
# edit out/gui/French/French.txt.json (any subset of symbols), then:
python3 scripts/ovl_text_pack.py "$ASSETS/gui/French.common.ovl" French.txt.json \
        "$ASSETS/gui/French.common.ovl"      # the .unique.ovl is written next to it
python3 scripts/ovl_text_pack.py --roundtrip "$ASSETS/gui/German.common.ovl"   # self-check
```

Back the originals up first: the game's language list is fixed to the three
shipped files, so a new language has to take one of their names. Verified in
the game on 2026-10-10 (menu texts of free length, see the screenshot in the
format doc's §18.1 narrative).


## 5. ModelExtractor — `shs`/`mms` → `.obj` + `.mtl`

Per §7 and §8 of the format doc. The extractor handles both loader tags
but treats them very differently:

### 5.1 `shs` — full multi-material OBJ

For each `shs` linkedfile:

1. Read `vertex_count` / `index_count` from header `+0x18` / `+0x1C`.
2. Walk the sub-mesh table at header `+0x28`. For each descriptor, pull
   its local `vc` / `ic` / `verts_off` / `idx_off` from offsets
   `+0x18` / `+0x1C` / `+0x20` / `+0x24`.
3. Validate the sum of per-sub-mesh `vc`/`ic` equals the header totals.
4. Collect the SHS's material list from its `SymbolResolve` slice
   (`loadpointer == lf.loaderreference.internal_offset`), paired as
   consecutive `(ftx_symbol, txs_symbol)` — one pair per sub-mesh in order.
5. For each sub-mesh, read `vc` × 36-byte vertices (3f pos + 3f normal +
   u32 sentinel + 2f UV) and `ic` × u32 indices (sub-mesh-local).
6. Emit:
   - `<symbol>.obj` — one concatenated vertex/UV stream, then one `g`/`usemtl`
     group per sub-mesh with a per-sub-mesh index base offset.
   - `<symbol>.mtl` — one `newmtl` per unique `(ftx, txs)` pair. When a
     texture index is provided and the ftx symbol resolves, opaque materials
     get `map_Kd <ftx>.tga`, cutout/blend materials get `map_Kd` + `map_d
     <ftx>_rgba.tga` — otherwise just a stub with `Kd 1 1 1` and a
     `# unresolved` comment so the file remains valid. A sub-mesh whose
     texture the game binds at run time (`textureFlags & 0x9000`:
     `UseAdTexture`, `UseTerrainTexture`, `UseCliffTexture`, format §8.3) is
     kept, with `Kd 0.6 0.6 0.6` and `# runtime: advert|terrain|cliff`.

Geometry is converted from Direct3D's left-handed frame: Z is mirrored and
the triangle winding swapped (without it every model is mirrored — sign
text reads backwards). UV `v` is flipped on output (`vt v` = `1 - input_v`)
to match OBJ conventions.

`bsh` meshes go through the same path (rest pose = frame 0 of their
animation); their `ban` tracks are written as `<name>.anim.json`. For a
rigged, animated, texture-embedded export use `--types scenery` (§5.4).

Survey on a 40-OVL random sample: **75 / 76 (99 %)** of SHS files extract.
The one failure is an empty placeholder (`vc = ic = 0`). Sub-mesh
distribution: 29× single, 19× double, 20× triple, 7× quad.

### 5.2 `mms` — one pose as OBJ

`read_morph_mesh` / `morph_pose` (ShapeReader) decode the header, the
indexed vertices and any keyframe of any morph (format doc §7). The model
extractor writes one `<symbol>.obj` per `mms`, posed at `IdleStandard`
keyframe 0 when the mesh has that animation (people), else at the first
morph's first keyframe; Z mirrored like `shs`, UV `v` flipped, normals
included. All 785 `Characters/` meshes and the 13 of `Animals/` extract.

### 5.3 SHS survey mode

Setting environment variable `OVL_SHS_SURVEY=1` switches `process_shs` to
a CSV-on-stdout one-shot:

- Per linkedfile row: `side, ovlbase, symbol, vc, ic, w00..w24, p00..p24`,
  where `wNN` is the hex value of the u32 at `+0xNN*4` of the header and
  `pNN` is `R` if that offset appears in the relocations table else `.`
  (i.e. a quick "is this a pointer slot" map for the 100-byte header).
- A `SMTABLE` line listing the sub-mesh pointers, and `SMDESC` lines for
  the first 48 bytes of each sub-mesh descriptor.

Used during initial RE of the multi-material layout — kept around because
running with `OVL_SHS_SURVEY=1` on a new OVL collection quickly tells you
whether the same header conventions hold.


### 5.4 SceneryExtractor — `svd` → self-contained `.glb`

The "give me the whole stall" path. For each `svd` (SceneryItemVisual) in the
OVL pair:

1. Read the LOD table (format docs §13.4): per LOD the mesh symbol
   (`shs`/`bsh`) or the billboard (texture, size, texture rectangle), the
   switch distance and the `ban` animations. Meshes and animations missing
   from the pair are read through the global index.
2. Read every LOD mesh with `ShapeReader` (vertices, sub-meshes, `(ftx, txs)`
   pairs, and for `bsh` the bone table: names, parent indices, local and
   model-space bind matrices — format docs §8.6).
3. Pick the most detailed LOD (most triangles) and build a glTF scene:
   Z-mirrored geometry, one material per `(ftx, txs)` translated from the
   style's definition in the game's `rct3.dgf` (`TxsStyle.hpp`, format docs
   §12.2: alpha mode and cutoff, specular / reflection / chrome / glass /
   water / emissive / unlit through `KHR_materials_*`), textures decoded from wherever they live (same OVL
   pair first, then the global index — needs `--texture-index` +
   `--assets-root`; a name given as `X:ftx` that only exists as `X:tex`,
   as the sky's, is read as that `tex`) and embedded as PNG, a skin + one glTF animation per
   `ban` for skinned LODs.
4. Write `<svd>.glb`, plus `<svd>_<mesh>.glb` for each other LOD with
   `--all-lods`, and the `<svd>.json` manifest (LODs, distances, counts,
   animations, materials, texture sources, unresolved textures, and the shop
   record — display name, description, items sold — from the `sta`/`sat`
   found in the pair or, by svd name, through the index).

A billboard LOD becomes a textured quad (node extras `billboard: true`); an
empty `bsh` (train-car pivot / bogie / link, 0 vertices) a skeleton with its
animations and no mesh; animations that drive no bone of the LOD, empty
ones and references to resources in no OVL are listed in the scene extras.
Meshes that no `svd` references are written standalone as `<mesh>.glb`
(`<mesh>_<tag>.glb` if an svd took the name). Format details of the
mapping: format docs §14.

`site/complete.py` opens every `.glb` of a full extraction and reports what
each misses; give it the `-v` batch log (`--log`) to also list the
extractor's errors per tag on the site.

```bash
ovlextract --types scenery --texture-index idx.json --assets-root "$ASSETS" \
    -o out/stalls "$ASSETS/Style/Vanilla/ShopsAndStalls/IceCreamStall/IceCreamStall.common.ovl"
# → IceCreamStall.glb (skinned, cone-spin animation), IceCreamStall.json

# Every shop, stall, restaurant and utility (toilets, ATM, first aid):
find "$ASSETS" \( -ipath '*shopsandstalls*' -o -ipath '*Resturants*' -o -ipath '*Utilities*' \) \
     -name '*.common.ovl' | while read f; do
  ovlextract --types scenery --texture-index idx.json --assets-root "$ASSETS" \
      -o "out/stalls/$(basename "$f" .common.ovl)" "$f"
done
```

Result on the Complete Edition: 71 items (23 skinned + animated), 0
extraction errors, 0 glTF-validator errors/warnings, ~12 MB total. The
`.glb` files open directly in Blender (`File → Import → glTF 2.0`), three.js,
Godot, Unity (glTFast), online viewers…

Known gaps: chrome/reflection parts are untextured (their environment maps
`chrome:ftx` / `two:ftx` ship with the engine, not in any OVL); generic stall
signs bind the runtime advert placeholder `UseAdTexture:ftx` (kept, grey,
`extras.runtime_texture: "advert"`); recolorable
textures keep their mask colours.


### 5.5 TrackExtractor — `trr` / `tks` / `spl` / `sid` → JSON

The ride-logic path (format docs §15). For an OVL pair it writes:

- `<set>.tracks.json` for a track set (`Tracks/Coasters/Track20`…): every
  piece with its connection state (slope / bank / curve / groups at entry
  and exit), flags, special type, speeds, animations, the `sid` footprint +
  svd names, and the entry / exit **poses measured on the rail splines**,
  plus those splines;
- `<ride>.ride.json` for a ride (`Tracks/Coasters/WoodenRC`…): its piece
  list and costs, trains, station/lift names, speed presets, upkeep, group
  definitions, the relative path of the track set, the profile splines.

```bash
# every ride and track set of the game (≈4 s):
find "$ASSETS/Tracks" "$ASSETS/tracks" -name '*.common.ovl' ! -name '*_data.*' ! -name '*_Textures.*' |
  while read f; do ovlextract -t track -o out/track "$f"; done
```

`scripts/rct3_track.py` (stdlib only) builds on these files:

```bash
python3 scripts/rct3_track.py next  out/track WoodenRC straight2medslope   # what may follow
python3 scripts/rct3_track.py show  out/track ride.trk                     # pieces, travel order, reversal
python3 scripts/rct3_track.py check out/track "$ASSETS/Coaster Designs"/*.trk
```

Train (`rit`) and car (`ric`) OVLs give `<train>.train.json` (car roles,
counts, friction, each car's svd / moving part / animations / wheels), and
an OVL holding only scenery items (station platforms, support parts) gives
`<ovl>.sids.json`.

A whole ride, track + platforms + a parked train (format docs §15.9):

```bash
python3 scripts/rct3_track.py layout out/track design.trk --glb-dir out/glb --cars 4
blender -b --python scripts/blender_ride.py -- design.layout.json out/glb \
    --glb ride.glb --render ride.png [--focus car|platform] [--elev 30] [--zoom 1.3]
```

`rct3_track.py` also exposes `Catalog`, `piece_transform`, `can_follow`, `successors`,
`next_placement` (grid placement that attaches a piece to a joint) for
other tools. `scripts/trk_to_gltf.py --track-json out/track` uses the exact
footprints.

### 5.5 PeopleExtractor — `--types people`

For the `Characters/` OVLs (format doc §20). Per pair it writes
`<ovl>.people.json` (parts with their texture, mesh and palette slot; part
groups with their person type / sub type / slot, selection weight, optional
part chances and three clothes and three swimsuit LODs; heads with their hat
and face attachment matrices and 12 `ssk`; every `mms` with its animation list; every `ssk` with
its bone runs) and one `.glb` per `mms` and per `ssk`, animated: an `mms`
becomes morph targets (one per keyframe) with one glTF animation per morph
(sparse `weights` channels), an `ssk` head becomes a rigidly skinned mesh on
its `sal` bones with one glTF animation per `san` (format doc §20.6). The
part's `tex` is embedded when it is in the pair or in a pair it references,
upright, its UVs on palette cell 0 (top-left). Otherwise it is looked up in
the global index (`--texture-index` + `--assets-root`: a guest's legs on
another type's skin, `TF05_Skin`), and the staff uniforms
(`MaintenanceUniforms_Lower`…), which no reference leads to because the game
loads them on its own, in `StaffUniforms/Standard/Uniforms` found by walking
up from the pair's folder. A whole-folder run over
`Characters/` (598 pairs) writes 1 799 meshes (785 morph, 1 012 skinned
heads, 69 548 + head animations) with no error.
`scripts/place_people.py` parents a person's parts to the `vendor` bone of a
stall or ride entrance glb.
`scripts/place_guests.py` assembles whole guests from the `ppg` / `prt` /
`phd` of every `.people.json` under `--people-dir` (weighted pick per slot or
given ids, palette cells as `KHR_texture_transform`, one animation kept per
part) and stands them on the guest bones the game reads (format doc §20.7):
stall `peep01..04` with the vendor, car seats `peepNN` posed from the car's
`seating`, or a `queue` line of `qtd` pieces ending at a ride entrance.

Assembling one person means reading several pairs: the `ppg` (`_Stub`) names
the `prt` (`_Main`), whose skin parts use the `_Skin` texture of the head.

### 5.6 DataExtractor — `--types data` → `<ovl>.data.json`

Every data-only loader type with a declarative layout (format doc §21): path,
queue and pool types, changing rooms, fences, shelters, viewing galleries,
carried items and condiments, research categories, particle skins, wild
animal items and species, entertainers, people animations (`san` / `sal`),
wild-animal clips, clip sets and skinned models (`modelanim`, `wad`, `mdl`),
scenery items, stalls, special attractions, people parts / groups / heads /
skins and manifold meshes — 27 tags. One `<ovl>.data.json` per pair holds
`{"<tag>": [ {"symbol": …, every field…} ]}`, pointers followed, symbol
references as `"name:tag"`, keyframes and vertices as number arrays.

```bash
./build/cli/ovlextract --types data -o out "$ASSETS"        # 719 files, 215 MB, ≈13 s
./build/cli/ovl_layout_check "$ASSETS"                     # every object of the 27 tags: 0 issues
./build/cli/ovl_layout_check "$ASSETS" pty --dump pty      # one object's JSON
./build/cli/ovl_survey "$ASSETS" was --words 32            # per-word statistics to lay out a struct
```

A layout is a list of fields (`f(off, name, kind)`, `zero()`, `raw()`,
`sub()` for inline / pointed structs and arrays, `custom()` for anything
else) registered per group in `extractors/src/DataExtractor_<Group>.cpp`.
`ovl_layout_check` proves it against the game: all bytes claimed, every
pointer and symbol-reference slot consumed, zero fields zero (§21.1).

## 6. Cross-OVL texture resolution

A `shs` mesh and the `:ftx` it references usually live in **different**
OVLs — e.g. coaster pieces in `tracks/coasters/Track6/45medslopechain_data.unique.ovl`
reference `gigacoaster:ftx` from `tracks/coasters/Track6/Track6_Textures.common.ovl`.
To resolve these, the toolchain has a two-step "build then consume"
pattern.

### 6.1 `--build-index` — write the global symbol map

```
ovlextract --build-index <out.json> <Assets/>
```

Walks every `.common.ovl` under the given directory, parses each OVL pair,
and writes a sorted JSON map of every linked-file symbol → defining OVL.
See §9 of the format doc for the JSON layout.

Operational notes:
- The input must be a directory (the CLI errors out otherwise).
- Keys are lowercased (RCT3 symbol resolution is case-insensitive); the
  original case is preserved in the `symbol` field.
- First match wins on collision (commonly-duplicated textures across
  content packs).
- Duplicate count is reported on stdout for diagnostics.
- Full install: ~7 500 OVL pairs → ~53 000 indexed symbols → ~5.5 MB JSON
  in ~10 s cold-cache.

The parser is intentionally hand-rolled (`extractors/src/TextureIndex.cpp`)
to avoid a JSON dependency; it expects one entry per line, the format
emitted by `--build-index`.

### 6.2 `--texture-index` + `--auto-textures` — consume it

```
ovlextract --types model --texture-index idx.json \
    --auto-textures --assets-root <Assets/> \
    <Assets/.../some_data.unique.ovl>
```

`--texture-index` alone: model extraction writes `map_Kd <symbol>.tga` in
each per-shs `.mtl` for materials whose `:ftx` symbol resolves
(case-insensitive lookup); unresolved materials get a `# unresolved` comment
and no `map_Kd` line. The user is then expected to extract textures
separately and place the `.tga` files next to the `.obj`.

`--auto-textures` (requires `--assets-root`): for each resolved symbol, the
index entry is followed to the defining OVL,
`TextureExtractor::extract_symbol()` pulls just that one texture into the
model's output directory. `OvlParser` instances are cached in an
`AutoTextureState` across the whole `extract()` call so a single shared
texture OVL (e.g. `Track6_Textures`) is parsed only once even when many
shs reference it. Already-extracted symbols are tracked across the whole
batch to avoid duplicate disk writes.

End-to-end example (extract one coaster piece, complete with textures):

```bash
ovlextract --types model --texture-index idx.json --auto-textures \
    --assets-root /path/to/Assets \
    /path/to/Assets/tracks/coasters/Track6/45medslopechain_data.unique.ovl
```

Output directory contains `45medslopechain_HI.obj`, `…HI.mtl`, the same
for `_ME`/`_LO`, plus `gigacoaster.tga`, `chain.tga`, `struts.tga`,
`coaster_LO_textures02.tga` — all sourced from four different texture OVLs
and stitched together via the index.

Validation: Blender import + Cycles render shows textures bound to the
correct sub-meshes.


## 7. CLI reference (`ovlextract`)

```
ovlextract [options] <input>
```

`input` accepts:
- A path ending in `.common.ovl` or `.unique.ovl` (the other side is
  auto-resolved)
- A path ending in `.ovl`
- A basename without extension
- A **directory** — triggers recursive batch mode (every `.common.ovl`
  under the tree is processed, mirroring the directory layout in the output)

### Options

| Option | Description |
|---|---|
| `--dump` | Write a structural text dump (`OverlayDump_<name>_<side>.txt`) |
| `--list-loaders` | List loaders + linked files to stdout |
| `--build-index FILE` | Recursively scan a directory and write the global symbol → OVL JSON map to `FILE` |
| `--texture-index FILE` | Load the JSON map from a previous `--build-index` run (enables `map_Kd` emission) |
| `--assets-root DIR` | Root directory the texture index was built against (required with `--auto-textures`) |
| `--auto-textures` | When extracting models with `--texture-index`, also extract each referenced texture from its source OVL |
| `-t,--types TYPE` | Resource type to extract (`sound`, `texture`, `atlas`, `font`, `text`, `terrain`, `people`, `model`, `scenery`, `track`, `dump`, `all`). Repeatable. |
| `--all-lods` | With `scenery`: also write a `.glb` per lower LOD |
| `-o,--output-dir DIR` | Output directory (default: `./extracted/<basename>/` for single file, `./extracted/` for directory input) |
| `--overwrite` | Overwrite existing output files (default skip) |
| `-v,--verbose` | Verbose logging to stderr |
| `-V,--version` | Print version |

### Output file conventions

| Extractor | Files produced (per linked file) |
|---|---|
| `--dump` | `OverlayDump_<name>_common.txt` and `_unique.txt` |
| `--types sound` | `<symbol>.wav` per `snd` loader (mono or stereo PCM, optional `smpl` loop chunk) |
| `--types texture` | ftx: `<symbol>.ovltex` (raw block) + `<symbol>.ftx.json` (metadata) + `<symbol>.tga` / `_rgba.tga`; tex: `<symbol>.tga` (page level 0) |
| `--types atlas` | `<symbol>.tga` per resolvable `gsi` (ftx- or tex-backed, page of the pair or of another through the index); `<symbol>.gsi.tga` when a texture of the pair has the same name |
| `--types font` | `<fct>.font.json` (face, metrics, glyph table) + `<fct>.tga` (glyph page, upright) |
| `--types text` | `<ovl>.txt.json` — every `txt` string of the pair, UTF-8 |
| `--types model` | `<symbol>.obj` + `<symbol>.mtl` per `shs`/`bsh`, `<symbol>.anim.json` per `ban`. With `--auto-textures`, also each referenced `<ftx>.tga` / `_rgba.tga` |
| `--types scenery` | `<svd>.glb` (best LOD, textures embedded, skin + animations) + `<svd>.json` manifest per `svd`; `<mesh>.glb` for orphan meshes |
| `--build-index` | One JSON file mapping every lowercased symbol → `{symbol, ovl, side, tag}` |

### Worked examples

```bash
# Inspect an OVL: list its loaders and linked files
ovlextract --list-loaders path/to/Main.common.ovl

# Write a structural text dump (.txt) — equivalent to legacy "Dump OVL"
ovlextract --dump --output-dir /tmp/dump path/to/Main.common.ovl

# Extract all sounds → .wav files
ovlextract --types sound --output-dir /tmp/wavs Sounds.common.ovl

# Extract all textures → .tga + .ovltex + .json
ovlextract --types texture --output-dir /tmp/textures Main.common.ovl

# Combine multiple extractors
ovlextract --types sound --types texture --dump \
    --output-dir /tmp/everything --overwrite path/to/anything.common.ovl

# Build the cross-OVL symbol index once for a whole install
ovlextract --build-index ovl_index.json /path/to/Assets

# Extract a static mesh end-to-end (.obj + .mtl + sibling .tga from
# wherever each referenced texture lives)
ovlextract --types model \
    --texture-index ovl_index.json --auto-textures \
    --assets-root /path/to/Assets \
    /path/to/Assets/Scenery/Dice/Dice.unique.ovl
```

### Batch example (preserve directory layout)

```bash
ASSETS="$HOME/Library/Application Support/Steam/steamapps/common/RollerCoaster Tycoon 3 Complete Edition/RollerCoaster Tycoon 3 Platinum.app/Contents/Assets"
cd "$ASSETS"
find . -name '*.common.ovl' | while read f; do
    sub=$(dirname "$f" | sed 's|^./||')
    base=$(basename "$f" .common.ovl)
    out="$HOME/rct3-out/texture/$sub/$base"
    mkdir -p "$out"
    ovlextract --types texture --overwrite -o "$out" "$f"
done
```

Yields ~1 100 decoded TGAs plus the raw blocks for other format codes.

Or use the built-in recursive mode (since `e9e0cb8`) — pass a directory as
`input` and the layout is mirrored automatically:

```bash
ovlextract --types texture -o ~/rct3-out "$ASSETS"
```


## 8. Blender helper script

`scripts/blender_import_objs.py` imports a directory tree of `.obj` files
(produced by `--types model`) into a Blender scene, laying them out in a
square-ish grid so they don't pile up at the origin.

```bash
# Open Blender with everything imported
blender --python scripts/blender_import_objs.py -- out/static_models

# Headless: save to .blend instead of opening the UI
blender -b --python scripts/blender_import_objs.py -- out/static_models out/scene.blend

# Optional filtering
blender --python scripts/blender_import_objs.py -- out/static_models --high-only
blender --python scripts/blender_import_objs.py -- out/static_models --limit 200
```

- `--high-only`: skip multi-LOD `_LO` / `_ME` / `_ULOW` variants, keep only
  the high-detail mesh per asset.
- `--limit N`: pick `N` random files from the filtered set (useful for
  spot-checking a large extraction without loading the whole batch).

Uses the Blender 4.x `bpy.ops.wm.obj_import` operator with a fallback to
the legacy `bpy.ops.import_scene.obj` for older versions. Materials and
textures are picked up automatically because the script imports the
`.obj` (which references the sibling `.mtl` via `mtllib`), provided the
`.tga` files were placed next to the `.obj` (which `--auto-textures`
guarantees).

### 8.1 Render helpers (visual checks)

```bash
# 4 views of one model (.obj or .glb) side by side; --frame N poses an animated glb
blender -b --python scripts/blender_render_obj.py -- out/IceCreamStall.glb shot.png --frame 70

# one tile per model for a whole batch (labels need Pillow in Blender's
# Python; without it the tiles are left as _tile_NNN.png next to out.png)
blender -b --python scripts/blender_contact_sheet.py -- out/stalls sheet.png --cols 9
```

