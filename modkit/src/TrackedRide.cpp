// Tracked rides: a game ride (its trr pair under tracks/) under a new name,
// with its own name / description texts and add-on pack number. The track
// set, trains, profile splines and research data stay the base's: the trr
// names them by relative path ("../Track12/Track12") and by symbol, so the
// clone goes in a sibling folder of the base (docs/RCT3_OVL_FORMAT.md §15.5).
#include "Util.hpp"
#include "rct3mod/Content.hpp"

#include "ovl/OvlImage.hpp"
#include "ovl/PairClone.hpp"
#include "ovl/PairView.hpp"
#include "ovl/TextOvl.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <stdexcept>

namespace rct3mod {

using namespace ovl;

namespace {
std::string lower_ascii(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
}  // namespace

fs::path build_tracked_ride(const TrackedRide& r, const fs::path& game_assets, const fs::path& out_assets) {
    check_name(r.name, "ride name");
    if (r.title.empty()) throw std::runtime_error("ride " + r.name + ": no title");
    const std::string& nn = r.name;

    const fs::path cp = game_assets / r.base;
    const std::string stem = strip_suffix(cp.filename().string(), ".common.ovl");
    const fs::path up = cp.parent_path() / (stem + ".unique.ovl");
    std::array<OvlImage, 2> im{read_image_file(cp), read_image_file(up)};
    PairView v(im[0], im[1]);

    const PairView::Object* trr = nullptr;
    for (auto& o : v.objects())
        if (o.tag == "trr" && (r.trr.empty() || o.name == r.trr + ":trr")) trr = &o;
    if (!trr) throw std::runtime_error("ride " + nn + ": no trr in " + r.base.string());

    // Attraction block: at the start of a Vanilla trr; Soaked/Wild layout (first
    // u32 0xFFFFFFFF) reaches it through the extension's Ride_S (+0x18). Only
    // the Soaked/Wild Attraction_S has the addon_pack word (+0x38).
    const std::uint32_t b = trr->data;
    const bool sw = v.u32(b) == 0xFFFFFFFFu;
    std::uint32_t attr = b;
    if (sw) {
        const auto ride = v.ptr(b + 300);
        if (!ride) throw std::runtime_error("ride " + nn + ": Soaked/Wild trr without Ride_S");
        const auto a = v.ptr(*ride + 0x18);
        if (!a) throw std::runtime_error("ride " + nn + ": Ride_S without attraction");
        attr = *a;
    }
    // A Vanilla base with an addon is converted to the Soaked/Wild layout (below).
    const bool convert = r.addon && !sw;

    std::map<std::string, std::string> renamed{{trr->name, nn + ":trr"}};
    if (auto s = v.symref(attr + 4)) renamed[*s] = nn + "_Name:txt";
    if (auto s = v.symref(attr + 8)) renamed[*s] = nn + "_Description:txt";
    if (!r.icon.empty())
        if (auto s = v.symref(attr + 12)) renamed[*s] = r.icon + ":gsi";
    // icon_image: our own gsi <name>Icon in <name>Icons beside the trr, which then references that pair
    // instead of the game's RideIcons/RideIcons.
    if (!r.icon_image.empty())
        if (auto s = v.symref(attr + 12)) renamed[*s] = nn + "Icon:gsi";

    // Train list (Common slots 2 / 3: count, char*[]): the first trains.size()
    // names are replaced, the count cut to that.
    const std::uint32_t common = sw ? b : b + 80;
    std::map<std::string, std::string> strings;
    if (!r.track.empty()) {
        // track path(s): "../Track21/Track21" -> "../<track>/<track>"
        std::vector<std::string> paths;
        if (sw) {
            const std::uint32_t n = v.u32(b + 300 + 15 * 4);
            if (auto arr = v.ptr(b + 300 + 16 * 4))
                for (std::uint32_t i = 0; i < n; ++i) paths.push_back(v.cstr(*v.ptr(*arr + 4 * i)));
        } else if (auto p = v.ptr(common + 52 * 4)) paths.push_back(v.cstr(*p));
        for (auto& p : paths) strings[p] = "../" + r.track + "/" + r.track;
    }
    if (!r.trains.empty()) {
        const std::uint32_t n = v.u32(common + 8);
        const auto arr = v.ptr(common + 12);
        if (!arr || r.trains.size() > n)
            throw std::runtime_error("ride " + nn + ": the base has " + std::to_string(n) + " trains, at most that many in trains = [...]");
        for (std::size_t i = 0; i < r.trains.size(); ++i) {
            const std::string old = v.cstr(*v.ptr(*arr + 4 * std::uint32_t(i)));
            if (old != r.trains[i]) strings[old] = r.trains[i];
        }
    }
    struct Patch {
        std::uint32_t addr, value;
    };
    std::vector<Patch> patches;
    if (!r.trains.empty()) patches.push_back({common + 8, std::uint32_t(r.trains.size())});
    if (r.addon && sw) patches.push_back({attr + 0x38, std::uint32_t(*r.addon)});
    if (r.cost) patches.push_back({attr + 0x10, std::uint32_t(*r.cost)});

    // The track set's piece symbols (tks names, bare section names) renamed like the [[trackset]] did.
    const std::vector<std::string> pieces =
        r.track_pieces.empty() ? std::vector<std::string>{} : trackset_pieces(game_assets, r.base.parent_path().parent_path() / r.track_from);
    CloneHooks h;
    h.rename = [&](const std::string& s) {
        auto it = renamed.find(s);
        if (it != renamed.end()) return it->second;
        auto st = strings.find(s);
        if (st != strings.end()) return st->second;
        if (!r.platform.empty() && lower_ascii(s) == lower_ascii(r.platform_from)) return r.platform;
        return rename_piece_symbol(s, pieces, r.track_pieces);
    };
    h.rename_reference = [&](const std::string& s) {
        std::string f = s;
        std::replace(f.begin(), f.end(), '\\', '/');
        if (!r.icon_image.empty() && ends_with(f, "RideIcons/RideIcons")) return nn + "Icons";
        return s;
    };
    h.patch_block = [&](std::uint32_t start, Bytes& data) {
        for (auto& p : patches)
            if (p.addr >= start && p.addr + 4 <= start + data.size())
                for (int k = 0; k < 4; ++k) data[p.addr - start + std::uint32_t(k)] = std::uint8_t(p.value >> (8 * k));
    };
    // State of the conversion below, read by the clone hooks when clone_pair runs (after this block): it
    // must outlive the block — the hooks capture by reference (a local path here came out as "" in the
    // ride's track paths, so the game never loaded the track set: "Unresolved TrackSection").
    std::uint32_t c = 0, sections = 0, attractivity = 0;
    std::string path;
    std::optional<Loc> new_common;
    if (convert) {
        // Vanilla TrackedRide_V = Attraction_V (56 B) + Ride_V (24 B) + Common (300 B)
        // -> Soaked/Wild: the trr points at a new Common whose first word is
        // 0xFFFFFFFF, followed by the 112-byte extension (MineRide's, docs §15.5):
        // e0 Ride_S*, e1 section count, e7/e8 group definitions (none),
        // e15/e16 track-path count / char*[]. Ride_S = Ride_V (attractivity -1)
        // + {Attraction_S*, attractivity, station limits 0/0, 3, 3, -2, -2, -2};
        // Attraction_S = Attraction_V (type | 0x200) + {addon_pack, 0}.
        // The old structs stay in their block, unreferenced.
        c = b + 80;
        sections = v.u32(c);
        attractivity = v.u32(b + 56);
        path = v.ptr(c + 52 * 4) ? v.cstr(*v.ptr(c + 52 * 4)) : std::string();
        if (path.empty()) throw std::runtime_error("ride " + nn + ": Vanilla trr without a track path");
        const std::array<std::uint32_t, 28> ext = {0, sections, 0, 0, 0, 0, 0x3A83126F, 0, 0, 0, 0, 0, 0xFFFFFFFF, 0x3F800000,
                                       0x3F800000, 1, 0, 0xBF800000, 0xBF800000, 0, 0xFFFFFFFF, 0, 0, 0xBF800000,
                                       0, 0, 0x40800000, 0};
        static constexpr auto le = [](Bytes& d, std::size_t o, std::uint32_t x) {
            for (int k = 0; k < 4; ++k) d[o + std::size_t(k)] = std::uint8_t(x >> (8 * k));
        };
        h.remap_data = [&](std::uint32_t a) -> std::optional<Loc> {
            if (a == b) return new_common;
            return std::nullopt;
        };
        // remap_data is read while the symbols are added, before extend: the new
        // Common block is reserved first (h.reserve) and filled in extend.
        h.extend = [&, ext](CloneContext& ctx) {
            const Loc at = ctx.locate(b);
            const OvlSide side = at.block.side;
            const std::uint32_t chunk = at.block.chunk;
            Bytes cm = v.bytes(c, 300);
            cm.resize(300 + 112, 0);
            le(cm, 0, 0xFFFFFFFFu);
            if (!r.trains.empty()) le(cm, 8, std::uint32_t(r.trains.size()));
            for (int i = 0; i < 28; ++i) le(cm, 300 + 4 * std::size_t(i), ext[i]);
            Bytes rs = v.bytes(b + 56, 24);
            rs.resize(60, 0);
            le(rs, 0, 0xFFFFFFFFu);
            const std::uint32_t rext[9] = {0, attractivity, 0, 0, 3, 3, 0xFFFFFFFE, 0xFFFFFFFE, 0xFFFFFFFE};
            for (int i = 0; i < 9; ++i) le(rs, 24 + 4 * std::size_t(i), rext[i]);
            Bytes as = v.bytes(b, 56);
            as.resize(64, 0);
            le(as, 0, (v.u32(b) & 0xFF) | 0x200);
            if (r.cost) le(as, 0x10, std::uint32_t(*r.cost));
            le(as, 0x38, std::uint32_t(*r.addon));
            // With a renamed track set, the base set stays as a second track path: pieces placed before
            // (saved as "<Piece>:tks" of this ride) still resolve, through it.
            const bool keep_base = !r.track.empty() && !r.track_pieces.empty();
            le(cm, 300 + 15 * 4, keep_base ? 2 : 1);
            Bytes paths(keep_base ? 8 : 4, 0);
            const BlockRef RB = ctx.b.add_block(side, chunk, std::move(rs));
            const BlockRef AB = ctx.b.add_block(side, chunk, std::move(as));
            const BlockRef PB = ctx.b.add_block(side, chunk, std::move(paths));
            ctx.b.block(new_common->block) = std::move(cm);
            ctx.copy_fields(c, 300, *new_common);
            ctx.copy_fields(b + 56, 24, Loc{RB, 0});
            ctx.copy_fields(b, 56, Loc{AB, 0});
            ctx.b.set_pointer(Loc{new_common->block, 300}, Loc{RB, 0});
            ctx.b.set_pointer(Loc{new_common->block, 300 + 16 * 4}, Loc{PB, 0});
            ctx.b.set_string_pointer(Loc{PB, 0}, h.rename(path));
            if (keep_base) ctx.b.set_string_pointer(Loc{PB, 4}, path);
            ctx.b.set_pointer(Loc{RB, 24}, Loc{AB, 0});
        };
        h.reserve = [&](OvlBuilder& bb, std::function<Loc(std::uint32_t)> locate) {
            const Loc at = locate(b);
            new_common = Loc{bb.add_block(at.block.side, at.block.chunk, Bytes(412, 0)), 0};
        };
    }
    OvlBuilder ob = clone_pair(im, h);
    add_texts(ob, {{nn + "_Name", utf16(r.title)}, {nn + "_Description", utf16(r.description.empty() ? r.title : r.description)}});

    const fs::path folder = r.folder.empty() ? r.base.parent_path().parent_path() / nn : r.folder;
    if (folder.parent_path() != r.base.parent_path().parent_path())
        throw std::runtime_error("ride " + nn + ": folder must sit beside the base's (the trr finds its track set by ../ path)");
    fs::create_directories(out_assets / folder);
    auto out = ob.build();
    write_image_file(out[0], out_assets / folder / (nn + ".common.ovl"));
    write_image_file(out[1], out_assets / folder / (nn + ".unique.ovl"));
    if (!r.icon_image.empty()) {
        auto ic = picture_pair(game_assets, nn + "Icon:gsi", nn + "Icons", img::read_image(r.icon_image));
        write_image_file(ic[0], out_assets / folder / (nn + "Icons.common.ovl"));
        write_image_file(ic[1], out_assets / folder / (nn + "Icons.unique.ovl"));
    }
    return folder;
}

// An add-on pack: ContentPacks/ContentPack<NNNN> with its Name text. The game
// only reads ContentPack0000 (Soaked!) and 0001 (Wild!); index 2 and up needs
// the rct3_aop patch (decompile/mac/aop), which raises the loop bound.
fs::path build_content_pack(const ContentPack& p, const fs::path& out_assets) {
    if (p.index < 0 || p.index > 31) throw std::runtime_error("content pack index must be 0..31");
    if (p.title.empty()) throw std::runtime_error("content pack: no title");
    char stem[32];
    std::snprintf(stem, sizeof stem, "ContentPack%04d", p.index);
    OvlBuilder b(5);
    add_texts(b, {{"Name", utf16(p.title)}});
    fs::create_directories(out_assets / "ContentPacks");
    auto out = b.build();
    write_image_file(out[0], out_assets / "ContentPacks" / (std::string(stem) + ".common.ovl"));
    write_image_file(out[1], out_assets / "ContentPacks" / (std::string(stem) + ".unique.ovl"));
    return "ContentPacks";
}

}  // namespace rct3mod
