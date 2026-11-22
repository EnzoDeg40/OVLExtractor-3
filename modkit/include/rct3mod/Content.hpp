#pragma once

// The kinds of content a mod can add, each built from a game object of the
// same kind (the "base") so that everything the format needs and we do not
// author (meshes, supports, sounds, research data) comes from the game. The
// builders read the base from the game's Assets folder and write new OVL
// pairs under an output folder laid out like Assets; they never write into
// the game's own files.

#include <array>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace rct3mod {

namespace fs = std::filesystem;

// Square crop of a picture, in source pixels. Unset: the largest centred one.
struct Crop {
    int x = 0, y = 0, size = 0;
};

// A path type: Path/<name>/, a copy of Path/<base>/ with the picture on the
// walking surface and the ground pages, <title> in the menus and its own icon.
struct PathType {
    std::string         name;              // letters and digits: folder and symbol names
    std::string         title;             // shown in the game
    std::string         base = "Asphalt";  // a folder of Path/
    fs::path            texture;           // TGA, PNG, JPEG or BMP
    std::optional<Crop> crop;
    fs::path            icon;              // default: texture
    std::optional<Crop> icon_crop;         // default: crop
};

// A scenery item: a game item (its sid in a Style pair, the svd of its
// visual pair) under a new name, in <folder>/ (a folder under Style/).
struct SceneryItem {
    std::string                         name;
    std::string                         title;
    fs::path                            visual;  // pair holding the svd, relative to Assets (.common.ovl)
    std::string                         svd;     // its name, without ":svd"
    fs::path                            style;   // pair holding the sid, relative to Assets
    std::string                         sid;     // its name, without ":sid"
    fs::path                            folder;  // output folder, relative to Assets, under Style/
    int                                 theme = 0;  // StyleIndex: 0 Vanilla, 1 Wild West, 2 Spooky…
    std::optional<std::array<float, 3>> tint;       // recolour the textures (0-255 RGB)
    std::optional<int>                  cost;
    // New geometry: <meshes>/<shape>.obj for every LOD shape of the svd (the base's shs names, e.g.
    // RideFenceFlexiHLOD.obj; triangulated, game axes, vt from the top of the picture), one sub-mesh each,
    // textured by `texture` (power-of-two picture; its alpha becomes the ftx alpha plane when not opaque) under
    // the first sub-mesh's shader (txs). Both or neither.
    fs::path                            meshes;
    fs::path                            texture;
    fs::path                            icon;       // menu icon picture (64², transparent background)
    std::optional<int>                  addon;      // sid addon_pack (1 Soaked!, 2 Wild!, 3 a 3rd pack…): list badge
};

// A tracked ride (trr pair under tracks/): the base's under a new name, in a
// sibling folder of the base (the trr finds its track set by "../" path).
// Track set, trains and splines stay the base's.
struct TrackedRide {
    std::string        name;         // symbol / file name
    std::string        title;        // shown in the game
    std::string        description;  // default: title
    fs::path           base;         // the base trr pair (.common.ovl), relative to Assets
    std::string        trr;          // its trr symbol, without ":trr" (default: the pair's only one)
    fs::path           folder;       // default: <base's parent folder>/<name>
    std::string        icon;         // a gsi symbol name for the menu icon (default: the base's)
    fs::path           icon_image;   // or a picture (79×63 like RideIcons, transparent): <name>Icons beside the trr
    std::optional<int> addon;        // addon_pack: 1 Soaked!, 2 Wild!, 3+ needs the AOP patch
    std::optional<int> cost;
    std::vector<std::string> trains; // replace the base's train list (rit names), at most as many
    std::string        track;        // use the track set tracks/coasters/<track> ([[trackset]]) instead of the base's
    std::string        track_from;   // (set by build_mod) the base track set's folder name, e.g. "Track21"
    std::string        track_pieces; // (set by build_mod) the [[trackset]]'s piece prefix: tks names renamed alike
    std::string        platform;     // use the platform type <platform> ([[platform]]) instead of the base's
    std::string        platform_from;// (set by build_mod) the base platform type, e.g. "standard"
};

// A train (Cars/CoasterCars/<base>): the base pair under a new name, the car
// body replaced by an OBJ mesh (metres, car frame: Z forward, Y up; vt from the
// top of the picture) skinned to one bone, the body texture by a picture.
struct TrainCar {
    std::string              name;
    std::string              title;        // display name (text <name>CarName), optional
    fs::path                 base;         // train pair (.common.ovl), relative to Assets
    std::string              rit;          // base rit name (default: the pair's stem)
    fs::path                 mesh;         // OBJ
    fs::path                 texture;      // picture, resized to the base ftx
    std::string              ftx;          // base ftx whose pixels become the texture
    std::vector<std::string> ftx_aliases;  // other ftx names the body used (shared textures) -> ours
    std::vector<std::string> body;         // bsh whose last sub-mesh gets the mesh
    std::vector<std::string> hide;         // bsh emptied (wheels, bars…)
    std::string              bone;         // skeleton bone the mesh follows (by name; root if absent)
    std::string              name_text;    // base display-name text (renamed to <name>CarName)
    // Bones moved down by `lower` m in every body bsh (both bind matrices): with a body mesh sitting lower
    // than the base's, the seats (peep01…), bars and ride camera follow it.
    double                   lower = 0;
    std::vector<std::string> lower_bones;
    // Station platform type: the train's (rit) platform string — the game takes it before the ride's — set to
    // a [[platform]] name.
    std::string              platform;
    std::string              platform_from;  // (set by build_mod) the [[platform]]'s base type, e.g. "standard"
    fs::path                 folder;       // default: <base folder's parent>/<name>
};

// An add-on pack marker: ContentPacks/ContentPack<index>, its Name text.
struct ContentPack {
    int         index = -1;  // 0 Soaked!, 1 Wild!, 2+ new packs (AOP patch)
    std::string title;
    // Optional art, written to GUI/ContentPack<index>/Logo and /Badges (any
    // TGA/PNG/JPEG/BMP, resized): launch logo 512², list badge 32², menu badge 100².
    fs::path    logo, badge, menu_badge;
};

// Each returns the folder it wrote (relative to out_assets). preview, when
// set, receives TGA copies of the textures it made.
fs::path build_path_type(const PathType& p, const fs::path& game_assets, const fs::path& out_assets,
                         const fs::path& preview = {});
fs::path build_scenery_item(const SceneryItem& s, const fs::path& game_assets, const fs::path& out_assets);
fs::path build_tracked_ride(const TrackedRide& r, const fs::path& game_assets, const fs::path& out_assets);
// A coaster design copied for another ride (Coaster Designs/[<ride>]<title>.trk).
struct Design {
    fs::path    base;       // a .trk, relative to Assets
    std::string from_ride;  // the ride it was made for (trr name)
    std::string ride;       // the new ride
    std::string title;      // file name after "[ride]"
    std::string from_track, track;  // track set the pieces name, and the new one (same length)
};
// A track set copied under a new name with some of its textures repainted.
struct TrackSet {
    std::string                     name;      // new folder / file stem; must start with "Track" (see build_trackset)
    fs::path                        base;      // e.g. tracks/coasters/Track21 (relative to Assets)
    std::map<std::string, fs::path> textures;  // ftx name -> picture
    // Piece prefix: every piece's symbols (Straight:tks / :sid / :svd, Straight_HI:shs, Straightl_spline:spl…)
    // get their first letters overwritten by it (same length: "MC" -> MCraight:tks), so they differ from the
    // base set's. Empty: names kept.
    std::string                     pieces;
    // New piece geometry: <meshes>/<Shape>.obj (e.g. Straight_HI.obj, the base's shs name; triangulated, game
    // axes, vt measured from the top of the picture) replaces the sub-meshes textured by the first ftx of
    // mesh_ftx; sub-meshes textured by the others are emptied and pointed at that first ftx. Sub-meshes
    // textured by a `hide` ftx are emptied (one degenerate triangle).
    fs::path                        meshes;
    std::vector<std::string>        mesh_ftx;
    std::vector<std::string>        hide;
    // Support style of the pieces (sid.supports, e.g. "ts3") replaced by a [[supportset]]: set by build_mod
    std::string                     supports;           // the [[supportset]] name
    std::string                     supports_from;      // its base style
    std::string                     supports_registry;  // optional reference to its sid pair (see build_mod)
    // Footprint squares that get no support column (by base piece name, square index lz * w + lx)
    std::map<std::string, std::vector<int>> drop_columns;
};
// A support style (Supports/<style>: column pieces) copied as another style: the pieces' pairs, their texture
// pair (as <name>Textures) and the style's sids out of the global registry (as <name>Supports), every "<style>"
// renamed (case-insensitive). The support manager files sids of type 12..17 by their style string, so the copy is
// a style of its own once <name>Supports is added to the game's SIDDatabase (done by the add-on's patch dylib, like
// the game's Supports/Supports); a [[trackset]] uses it with supports = "<name>".
struct SupportSet {
    std::string                     name;
    fs::path                        base = "Supports/ts3";
    fs::path                        registry = "Supports/Supports";
    fs::path                        texture_pair;      // e.g. tracks/SharedTextures/ts3 (holds <style>:ftx)
    std::map<std::string, fs::path> textures;
    fs::path                        meshes;
    std::vector<std::string>        mesh_ftx;
};
fs::path build_supportset(const SupportSet& s, const fs::path& game_assets, const fs::path& out_assets);
// The renamer of a track set's piece symbols (see TrackSet::pieces): `piece_names` are the base set's tks
// names (without ":tks"); returns s unchanged when it is not a piece symbol.
std::string rename_piece_symbol(const std::string& s, const std::vector<std::string>& piece_names, const std::string& prefix);
std::vector<std::string> trackset_pieces(const fs::path& game_assets, const fs::path& base);
// A station platform type (tracks/Platforms/<Style>/<type>: the <type> pair of sids, <type>_Textures and the
// <type><Piece>_data pairs) copied as another type: every "<type>" in strings, symbols, references and file
// names becomes <name> (case-insensitive; text keys :txt kept). The game builds the path from the trr's
// platform string (Tracks\Platforms\<Style>\<type>); a ride uses it with [[ride]] platform = "<name>".
struct Platform {
    std::string                     name;
    fs::path                        base;      // e.g. tracks/Platforms/Vanilla/standard
    std::map<std::string, fs::path> textures;
    fs::path                        meshes;    // as TrackSet::meshes (<meshes>/<base shape name>.obj)
    std::vector<std::string>        mesh_ftx;
    std::vector<std::string>        hide;
};
fs::path build_platform(const Platform& p, const fs::path& game_assets, const fs::path& out_assets);
fs::path build_trackset(const TrackSet& ts, const fs::path& game_assets, const fs::path& out_assets);
fs::path build_design(const Design& d, const fs::path& game_assets, const fs::path& out_assets);
fs::path build_train(const TrainCar& t, const fs::path& game_assets, const fs::path& out_assets);
fs::path build_content_pack(const ContentPack& p, const fs::path& out_assets);
void     build_pack_art(const ContentPack& p, const fs::path& game_assets, const fs::path& out_assets);

}  // namespace rct3mod
