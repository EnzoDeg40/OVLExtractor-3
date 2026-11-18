# OVLExtractor-3

**Cross-platform extractor for RollerCoaster Tycoon 3 `.ovl` files.**

A clean-room C++17 rewrite of [OVLExtractor-2](https://github.com/gamemodderz/OVLExtractor-2)
(C++/CLI .NET WinForms, Windows-only) targeting **Windows, Linux, and macOS** —
and going further: not just dumping the OVL structure but actually
**extracting resources** (sounds → `.wav`, textures → `.tga`, static meshes
→ `.obj` + `.mtl` + `.tga`) that can be opened in standard tools.

## Why a v3?

`OVLExtractor-2` is a great inspector for the RCT3 OVL binary format, but it has
two practical limitations:

1. **Windows-only**: built on C++/CLI + WinForms + .NET Framework 4.5, it cannot
   compile or run on Linux or macOS.
2. **Inspector, not extractor**: it produces a textual hex dump useful for
   format reverse-engineering, but does not output usable resource files.

This project addresses both:

- 100% portable C++17 + CMake — builds on AppleClang, GCC 11+, Clang 14+, and
  MSVC 2022.
- Real resource extraction with file formats anyone can open (`.wav`, `.tga`,
  `.obj` + `.mtl`, `.json` sidecars).
- Same parsing fidelity as the legacy reader, verified on **14 952 real OVL
  files** from a complete RCT3 installation (Main + all expansions).

## Status

- ✅ **Parser core**: all OVL versions 1, 4, 5 handled (v6 deferred — format
  incomplete in the legacy reader too).
- ✅ **CLI** (`ovlextract`): `--dump`, `--list-loaders`, `--types
  sound/texture/atlas/model`, `--build-index`, `--texture-index`,
  `--auto-textures`, recursive directory input.
- ✅ **Sound extractor** (`snd` loader → standard PCM WAV, with a `smpl`
  loop chunk for the 58 / 334 ambient-SFX entries that are looping).
- ✅ **Texture extractor** (`ftx` FlexiTexture, all format codes 3–9):
  indexed8 + BGRA palette + 8-bit alpha plane → opaque `.tga` and
  `_rgba.tga`, with raw `.ovltex` + `.ftx.json` sidecar (recolor flags, frames).
  1594 / 1594 ftx of a full install decode.
- ✅ **Texture extractor** (`tex` bitmap-table pages): every `tex` symbol is
  followed through the `tex → flic → btbl` chain and the per-loader
  extra-data stream to its page — DXT1 / DXT3 / DXT5 / A8R8G8B8, including the
  multi-page GUI sheets of `Main` and the inline (per-mip) layout. 766 / 783
  `tex` of a full install decode; the other 17 are render targets with no
  pixels (see `docs/RCT3_OVL_FORMAT.md` §4).
- ✅ **Atlas extractor** (`gsi` → cropped `.tga`): every sprite of the game,
  `Main`'s 1 860 interface icons included.
- ✅ **Fonts** (`--types font`: `fct` → `.font.json` + glyph page) and
  **text** (`--types text`: `txt` → `.txt.json`, the 12 388 interface strings
  per language) — the whole `gui/` tree extracts (docs §17–18). And the way
  back: `scripts/ovl_text_pack.py` re-encodes a language pair from a JSON of
  strings of any length, verified in the running game (docs §18.1).
- ✅ **Writer core** (`OvlImage`, `OvlBuilder`): the way back, for every
  type. `OvlImage` reads and rewrites all 14 952 game files byte for byte;
  `OvlBuilder` lays out a pair from data blocks + pointers, symbols, loaders
  and symbol references and rebuilds 7 403 / 7 476 game pairs byte for byte
  (`ovl_roundtrip --rebuild`). First type on top: `ovlwrite text
  strings.json out` builds a `txt` pair from scratch — verified in the game.
  See `docs/LIBOVLNG_WRITER.md`.
- ✅ **Scenery writer** (`SceneryCodec`: ftx, shs, svd, sid): every game
  object of these types round-trips through decode → encode → decode
  (`ovl_scenery_check`); `ovlwrite scenery-clone` turns a game item into a new
  one (own name, price, tinted textures) that the game lists and places —
  see `docs/LIBOVLNG_WRITER.md` §6 for the Style rules it needs.
- ✅ **Path writer** (`ovlwrite path-clone`): a new path type from a game
  one and a picture (TGA) — every pair of `Path/<From>/` re-encoded under new
  names by `clone_pair`, the picture on the walking surface and on the
  ground pages (256-colour ftx, DXT3 tex), and as its menu icon. Verified in the game: the path
  « Enzo » is listed with the others and placed in a park
  (`docs/LIBOVLNG_WRITER.md` §6.1).
- ✅ **Mod kit** (`modkit/`, `rct3mod`): a mod is a folder with a
  `mod.toml` and pictures; `rct3mod build / install / uninstall / list`
  turns it into OVLs and installs them into the game's Assets, tracking every
  file and never overwriting the game's or another mod's. Content types so
  far: path types and scenery items (the two writers above, now library
  builders); pictures in TGA, PNG, JPEG or BMP. Guide: `docs/MODKIT.md`.
- ✅ **Scenery packager** (`--types scenery`: `svd` → `.glb`): one
  self-contained glTF 2.0 per scenery item — most detailed LOD, embedded
  PNG textures, opaque / alpha-mask / blend materials, skeleton and
  animations for skinned (`bsh` + `ban`) items, plus a JSON manifest of all
  LODs. All 71 shops, stalls, restaurants and utilities (toilets, ATM, first
  aid) export and pass the Khronos glTF validator with 0 errors.
- ✅ **Ride logic** (`--types track`: `trr`/`tks`/`spl`/`sid`/`rit`/`ric`/`anr`
  → JSON): every tracked ride (121), track set (79 sets, 3 805 pieces),
  train (186) and flat ride (86) with 0 errors — piece connection states
  (slope / bank / curve / groups), rail splines, footprints, train
  composition, guest / mechanic paths, ratings, entrance limits.
  `scripts/rct3_track.py` gives the exact placement transform and the
  "what may follow this piece" rules (validated on the 208 shipped designs
  and the 42 campaign parks), and `scripts/blender_ride.py` assembles a whole
  ride (track + station platforms + train). See docs §15–16.
- ✅ **Static mesh extractor** (`shs`/`bsh` → `.obj` + `.mtl` + `.tga`): full
  multi-material sub-mesh decoding, 99 % success on a 40-OVL random sample.
  Cross-OVL texture binding resolves via the global symbol index built by
  `--build-index`; `--auto-textures` pulls referenced `.tga` files into the
  model's output directory in one pass.
- ✅ **Animated mesh extractor** (`mms` → `.obj`): positions, normals and UVs
  of every keyframe of every animation (format doc §7); exported in one pose.
- ✅ **People** (`--types people`): guest/staff part groups, parts, heads and
  their meshes → `.people.json` + animated `.glb` per mesh: body parts as
  morph targets, detailed heads skinned on their neck/head bones, every
  animation of the game (format doc §20). `scripts/place_people.py` puts the
  vendor in a stall or a ride entrance booth.
- ✅ **Game data** (`--types data`): the 27 data-only loader types (paths,
  queues, pools, fences, shelters, carried items, research, particles, wild
  animals and their models and clips, people animations, scenery items,
  stalls, people parts…) field by field → `<ovl>.data.json`; every object of
  the game is checked by `ovl_layout_check` (format doc §21).
- ✅ **Qt 6 GUI** (`ovlextract_gui`): file picker, tree of resources grouped
  by category (textures / models / sounds / atlas / other), texture preview,
  embedded OpenGL viewer for shs meshes, "open externally" playback for snd
  items, and bulk "Extract all to folder…". Off by default — pass
  `-DOVL_BUILD_GUI=ON`.

For the full file-format reverse-engineering notes, see
[docs/RCT3_OVL_FORMAT.md](docs/RCT3_OVL_FORMAT.md). For extractor
implementations, CLI flags and the Blender import helper, see
[docs/EXTRACTORS.md](docs/EXTRACTORS.md).

## Build

Requires CMake ≥ 3.21 and a C++17 compiler.

```bash
git clone <this-repo>
cd OVLExtractor-3
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

### Build options

| Option | Default | Effect |
|---|---|---|
| `OVL_BUILD_CLI` | `ON`  | Build the `ovlextract` CLI binary |
| `OVL_BUILD_MODKIT` | `ON`  | Build the mod kit (`rct3modkit` library, `rct3mod` and `ovlwrite`); fetches toml++ |
| `OVL_BUILD_TESTS` | `ON`  | Build Catch2 unit tests |
| `OVL_BUILD_GUI` | `OFF` | Build the `ovlextract_gui` Qt 6 desktop app — needs Qt 6.5+ (Widgets / OpenGL / OpenGLWidgets). On macOS with Homebrew: `cmake -B build -DOVL_BUILD_GUI=ON -DCMAKE_PREFIX_PATH="$(brew --prefix qtbase)"` |
| `OVL_ENABLE_SANITIZERS` | `OFF` | ASan + UBSan in Debug builds |

## Usage

```bash
# Build a global symbol → OVL path index over an install tree (one-shot, ~10s
# for 7.5k pairs). Used to resolve cross-OVL texture references when
# generating MTL files for shs models.
./build/cli/ovlextract --build-index ovl_index.json /path/to/Assets

# Extract a static mesh end-to-end (.obj + .mtl + sibling .tga files pulled
# from whichever OVL declares each referenced texture)
./build/cli/ovlextract --types model \
    --texture-index ovl_index.json --auto-textures \
    --assets-root /path/to/Assets \
    /path/to/Assets/Scenery/Dice/Dice.unique.ovl

# Package a whole stall (mesh + textures + skeleton + animations) as .glb
./build/cli/ovlextract --types scenery \
    --texture-index ovl_index.json --assets-root /path/to/Assets \
    /path/to/Assets/Style/Vanilla/ShopsAndStalls/IceCreamStall/IceCreamStall.common.ovl

# Inspect an OVL: list its loaders and linked files
./build/cli/ovlextract --list-loaders path/to/Main.common.ovl

# Write a structural text dump (.txt) — equivalent to legacy "Dump OVL"
./build/cli/ovlextract --dump --output-dir /tmp/dump path/to/Main.common.ovl

# Extract all sounds (snd) → .wav files
./build/cli/ovlextract --types sound --output-dir /tmp/wavs Sounds.common.ovl

# Extract all textures (ftx) → .tga + .ovltex + .json
./build/cli/ovlextract --types texture --output-dir /tmp/textures Main.common.ovl

# Combine multiple extractors
./build/cli/ovlextract --types sound --types texture --dump \
    --output-dir /tmp/everything --overwrite path/to/anything.common.ovl
```

The `input` argument accepts:
- a path ending in `.common.ovl` or `.unique.ovl` (the other side is auto-resolved)
- a path ending in `.ovl`
- a basename without extension

### Output files

| Extractor | Files produced |
|---|---|
| `--dump` | `OverlayDump_<name>_common.txt` and `_unique.txt` |
| `--types sound` | `<symbol>.wav` per `snd` loader (mono or stereo PCM, plus `smpl` chunk if loop=1) |
| `--types texture` | ftx: `<symbol>.ovltex` (raw block), `<symbol>.ftx.json` (metadata), `<symbol>.tga` (+ `_rgba.tga`); tex: `<symbol>.tga`, the page decoded from the bitmap table (DXT1/3/5, A8R8G8B8) |
| `--types atlas` | `<symbol>.tga` per `gsi` (`<symbol>.gsi.tga` when a texture of the pair has its name), cropped from its parent texture (`ftx` or `tex` page, of the pair or, through `--texture-index`, of another) |
| `--types font` | `<fct>.font.json` (face, metrics, glyph table with upright pixel rects) + `<fct>.tga` (glyph page) |
| `--types text` | `<ovl>.txt.json` — every `txt` string of the pair as UTF-8 |
| `--types data` | `<ovl>.data.json` — every field of every data-only object of the pair (27 tags, format doc §21) |
| `--types scenery` | `<svd>.glb` (best LOD, textures embedded, skin + animations) + `<svd>.json` manifest per scenery item; `--all-lods` adds the other LODs |
| `--types track`   | `<set>.tracks.json`, `<ride>.ride.json`, `<train>.train.json`, `<anr>.flatride.json`, `<ovl>.sids.json` / `.splines.json` (docs §15–16) |
| `--types model`   | `<symbol>.obj` + `<symbol>.mtl` per `shs` static mesh, sub-meshes as `g`/`usemtl` groups; with `--texture-index` the `.mtl` gets `map_Kd` lines, with `--auto-textures` the referenced `.tga` files are pulled in too |
| `--build-index`   | A JSON file mapping every linked-file symbol (lowercased) to its defining OVL path, side, and loader tag — used for cross-OVL texture lookups |

### Batch example

Extract every texture from a full RCT3 installation, preserving the directory
structure (the example below uses the macOS Steam install path):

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

On a typical installation this yields ~1 100 decoded TGA textures plus the
raw blocks for other format codes.

### Reconstruct a saved ride (`.trk` → glTF)

`scripts/trk_to_gltf.py` turns a **saved coaster design** (`.trk`, written by
the game under `…/Coasters/`) into a `.glb` scene, placing each extracted
track-piece mesh at the grid position / rotation / height stored in the file.
Textures are embedded when Pillow is installed; without it (or `--no-textures`)
it falls back to flat colours and needs only the standard library.

```bash
# Prerequisite: extract the coaster's track-piece set with --types model, so
# that out/models/tracks/coasters/<set>/ exists (e.g. Track20 = wooden coaster).

# The piece set is auto-detected from the .trk's Tracks\Coasters\<set>\ refs;
# --track-json (output of `ovlextract -t track`) gives the exact footprints.
python3 scripts/trk_to_gltf.py '[WoodenRC]MR_compact.trk' -o MR_compact.glb --track-json out/track
#   110 pieces, coaster set = Track20
#   wrote MR_compact.glb  (110 pieces placed, 22 unique meshes, 4 textures)
```

Open the `.glb` in Blender, macOS Quick Look, or any glTF viewer. The ride is
recentred on the origin and scaled to `--tile-size` metres per tile (default
`1.0` → a straight piece is 1 m). Other flags: `--models DIR` (default
`out/models`), `--set NAME`, `--lod HI|ME|LO`, `--textures DIR`,
`--no-textures`, `--report`. See [docs/TRK_FORMAT.md](docs/TRK_FORMAT.md) for
the `.trk` layout.

For the full ride with the textured scenery meshes, station platforms and a
train, and for the piece-connection rules:

```bash
python3 scripts/rct3_track.py next   out/track WoodenRC straight2medslope   # what may follow
python3 scripts/rct3_track.py check  out/track "$ASSETS/Coaster Designs"/*.trk
python3 scripts/rct3_track.py layout out/track ride.trk --glb-dir out/glb --cars 4
blender -b --python scripts/blender_ride.py -- ride.layout.json out/glb --glb ride.glb --render ride.png
```

## Extraction map (`site/`)

`site/index.html` is a static page (open it directly, no server needed) that
shows every OVL pair of an install as one cell, and for each of its resources
what the extractor does with it today: written as a standard file, partial,
documented but not extracted, or untouched. A per-tag table gives the counts
and the evidence (doc section, extractor source line) behind each verdict.

Nothing in the page is typed in by hand. `site/build.py` lists each pair with
`ovlextract --list-loaders`, then classifies each loader tag from three
sources: the loader registry in `docs/RCT3_OVL_FORMAT.md` §2 and the section
headings that name a tag, the tags quoted in `extractors/src/*Extractor.cpp`,
and `site/annotations.json` for what the registry has not caught up with.

```bash
python3 site/build.py "$ASSETS"      # rescan the install (~10 s) and rebuild
python3 site/build.py --cached       # docs and code changed, install did not
```

The output is `site/data.js`; the scan cache `site/inventory.json` is not
versioned.

## Architecture

```
OVLExtractor-3/
├── core/                       libovlcore — pure C++17 parser
│   ├── include/ovl/
│   │   ├── BinaryReader.hpp    portable replacement for fopen_s + FILE*
│   │   ├── Endianness.hpp      little-endian fixed-width readers
│   │   ├── OvlHeader.hpp       header structs (V1/V4/V5/V6 variants)
│   │   ├── OvlTypes.hpp        POD types (Reference, Loader, Block, …)
│   │   ├── OvlData.hpp         aggregate for one side (common / unique)
│   │   ├── OvlParser.hpp       parsing + lookup API
│   │   ├── SFStructs.hpp       RCT3-specific resource layouts
│   │   └── Error.hpp           OvlError exception type
│   └── src/                    BinaryReader.cpp, OvlParser.cpp
├── extractors/                 libovlextractors — strategy per loader tag
│   ├── include/ovl/extract/
│   │   ├── IResourceExtractor.hpp
│   │   ├── DumpExtractor.hpp
│   │   ├── SoundExtractor.hpp
│   │   ├── TextureExtractor.hpp
│   │   ├── AtlasExtractor.hpp
│   │   ├── ModelExtractor.hpp
│   │   └── TextureIndex.hpp
│   └── src/
├── modkit/                     librct3modkit + rct3mod — mods from mod.toml
│   ├── include/rct3mod/
│   │   ├── Content.hpp         PathType, SceneryItem and their builders
│   │   └── Mod.hpp             mod.toml, build, install / uninstall
│   ├── src/
│   └── rct3mod.cpp             the modder's CLI (docs/MODKIT.md)
├── cli/                        ovlextract, ovlwrite, checks — CLI11 single-header
├── gui/                        ovlextract_gui — Qt 6 Widgets desktop app
│   └── src/
│       ├── main.cpp
│       ├── MainWindow.{hpp,cpp}     menu, tree, stacked detail pages
│       ├── OvlInventory.{hpp,cpp}   group linked-files by category
│       ├── TexturePreview.{hpp,cpp} BGRA-TGA decoder + QLabel preview
│       └── MeshViewer.{hpp,cpp}     QOpenGLWidget viewer for .obj
├── scripts/                    auxiliary tooling
│   ├── blender_import_objs.py  bulk-import extracted .obj into Blender
│   └── trk_to_gltf.py          reconstruct a saved coaster (.trk) → .glb
├── tests/                      Catch2 unit + smoke tests
├── third_party/CLI11/          vendored single-header
├── cmake/                      build configuration helpers
└── docs/                       RCT3_OVL_FORMAT.md, EXTRACTORS.md, TRK_FORMAT.md
```

The split is intentional: `core/` has **zero** UI / runtime dependencies and
can be embedded into other projects (Qt, command-line, web), while
`extractors/` contains the per-resource decoding strategies and `modkit/`
the way back for modders (content built from game objects, mod manifests,
install). The CLI and GUI are independent executables linking those libraries — building one does
not require the other.

### Running the GUI

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DOVL_BUILD_GUI=ON \
    -DCMAKE_PREFIX_PATH="$(brew --prefix qtbase)"
cmake --build build --target ovlextract_gui -j

./build/gui/ovlextract_gui                       # empty window, File → Open
./build/gui/ovlextract_gui path/to/Main.common.ovl   # opens that OVL on start
```

The window shows a tree on the left grouped by category. Click a leaf:

- **Texture** (ftx/tex/fts/ftt) → image preview pane (only ftx + DXT1 `tex`
  decode currently; others fall back to a status message).
- **3D Model** (shs) → embedded OpenGL viewer; left-drag to rotate, scroll
  to zoom. Animated meshes (mms) are shown but not rendered by the viewer yet.
- **Sound** (snd) → Play button opens the extracted .wav in the OS-default
  audio player via QDesktopServices (no QtMultimedia dep needed).
- Anything else shows the symbol / loader metadata only.

`File → Extract all to folder…` runs every extractor in one go, equivalent
to `ovlextract --types all -o <folder> file.ovl`.

## Cross-platform substitutions vs the legacy reader

| Legacy (OVLExtractor-2) | OVLExtractor-3 |
|---|---|
| `fopen_s` + `FILE*` | `std::ifstream` wrapped in `BinaryReader` (RAII) |
| `Windows.h`, `vcclr.h` | removed |
| `unsigned long` (4 bytes on Win32, 8 on Linux) | `std::uint32_t` everywhere |
| `fread(&struct, sizeof, 1, ovl)` | field-by-field `read_u32()` / `read_u16()` |
| `Debug::WriteLine`, `gcnew String` | `std::cerr`, `std::string` |
| `System::Windows::Forms` (WinForms) | (Phase 2: Qt 6) |
| MSVC `#pragma pack` / alignment | banned; never read whole structs raw |
| `.vcxproj` (Visual Studio 2012) | CMake (≥ 3.21) |

## Format notes

The reverse-engineered file format is documented in
[docs/RCT3_OVL_FORMAT.md](docs/RCT3_OVL_FORMAT.md) — container structure,
loader table, FTX / TEX / GSI / SND / MMS / SHS payload layouts, and the
quirks/open items we hit along the way.

How the extractors turn that into `.wav` / `.tga` / `.obj` / `.mtl` (plus
the cross-OVL texture pipeline and the Blender import helper) lives in
[docs/EXTRACTORS.md](docs/EXTRACTORS.md).

## Testing

```bash
ctest --test-dir build --output-on-failure          # all tests
./build/tests/ovl_tests "[endianness]"              # filter by tag
./build/tests/ovl_tests "[real]"                    # tests that touch real OVLs
```

Tests tagged `[real]` are skipped automatically if the RCT3 Steam install
path is not present (CI / clean dev environments).

Smoke test on a real installation:

```bash
ASSETS="$HOME/Library/Application Support/Steam/steamapps/common/RollerCoaster Tycoon 3 Complete Edition/RollerCoaster Tycoon 3 Platinum.app/Contents/Assets"
find "$ASSETS" -name '*.common.ovl' | xargs -I{} ./build/cli/ovlextract --list-loaders {} > /tmp/batch.log 2>&1
echo "Errors: $(grep -c error /tmp/batch.log)"      # expected: 0
```

## Credits & License

- Format research and the original C++/CLI implementation:
  [gamemodderz/OVLExtractor-2](https://github.com/gamemodderz/OVLExtractor-2)
- This cross-platform rewrite: see commit history.

The OVL format is RCT3's proprietary container; this project only reads
files the user already owns through their RCT3 installation. No game assets
are bundled.

License: same as the upstream OVLExtractor-2 (see `LICENSE`).

## Contributing

The biggest open work items, in priority order:

1. People heads: place the bone-space `ssk` heads on the body with the
   decoded `san` pose (Bip01 Neck × Bip01 Head, format doc §20.5, §21.4).
2. Default colours: recolour `--types scenery` output with the `sid`
   default colours (decoded, §21.5) — needs the `sid` → `svd` link across pairs.
3. `txs` shader semantics — enrich `.mtl` output with spec/reflection
   flags per sub-mesh.
4. Polish the Qt 6 GUI: cross-platform launcher (`brew install qtbase` /
   `apt install qt6-base-dev` / vcpkg notes), DXT3/5 texture preview once
   the decoder lands, optional texture-mapped 3D viewer.
6. CI matrix (GitHub Actions: Linux + macOS + Windows).

PRs welcome. If you have format documentation from the RCT3 modding community,
adding it to [docs/RCT3_OVL_FORMAT.md](docs/RCT3_OVL_FORMAT.md) is a great way to help.
