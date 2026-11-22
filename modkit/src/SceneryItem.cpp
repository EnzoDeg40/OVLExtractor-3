// Scenery items: a game item (sid + svd + its shs / ftx) re-encoded under a
// new name (docs/LIBOVLNG_WRITER.md §6).
#include "Util.hpp"
#include "rct3mod/Content.hpp"

#include "ovl/OvlImage.hpp"
#include "ovl/PairClone.hpp"
#include "ovl/PairView.hpp"
#include "ovl/SceneryCodec.hpp"
#include "ovl/TextOvl.hpp"

#include <cmath>
#include <cstring>
#include <map>
#include <stdexcept>

namespace rct3mod {

using namespace ovl;

namespace {

void put32(Bytes& b, std::size_t o, std::uint32_t v) {
    for (int k = 0; k < 4; ++k) b[o + std::size_t(k)] = std::uint8_t(v >> (8 * k));
}
void putf(Bytes& b, std::size_t o, float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    put32(b, o, v);
}

// The ftx `name` ("x:ftx") in the visual pair or one of the pairs it references (shared texture pairs).
std::optional<Ftx> find_ftx(const PairView& V, const fs::path& visual_common, const std::string& name) {
    if (auto* o = V.find(name)) return decode_ftx(V, o->data);
    for (auto side : {OvlSide::Unique, OvlSide::Common})
        for (auto ref : V.references(side)) {
            std::replace(ref.begin(), ref.end(), '\\', '/');
            const fs::path c = (visual_common.parent_path() / (ref + ".common.ovl")).lexically_normal();
            if (!fs::exists(c)) continue;
            auto R = PairView::load(c);
            if (auto* o = R.find(name)) return decode_ftx(R, o->data);
        }
    return std::nullopt;
}

// The texture picture as an ftx shaped like `t` (one frame, not recolourable).
Ftx picture_ftx(Ftx t, const fs::path& picture) {
    const img::Image pic = img::read_image(picture);
    auto pow2 = [](int x) { return x > 0 && (x & (x - 1)) == 0; };
    if (!pow2(pic.w) || !pow2(pic.h)) throw std::runtime_error(picture.string() + ": width and height must be powers of 2");
    if (t.frames.empty()) throw std::runtime_error("template ftx has no frame");
    t.frames.resize(1);
    t.offsets = {0};
    t.has_offsets = true;
    auto& f = t.frames[0];
    const auto q = img::quantise(pic);
    f.palette = Bytes(q.palette_bgra.begin(), q.palette_bgra.end());
    f.texture = Bytes(q.indices.begin(), q.indices.end());
    bool opaque = true;
    Bytes a(std::size_t(pic.w) * std::size_t(pic.h));
    for (int y = 0; y < pic.h; ++y)
        for (int x = 0; x < pic.w; ++x) {
            a[std::size_t(y) * std::size_t(pic.w) + std::size_t(x)] = pic.at(x, y)[3];
            opaque = opaque && pic.at(x, y)[3] == 255;
        }
    if (opaque) f.alpha.reset();
    else f.alpha = a;
    // +0 scale: log2 size class, width = height = 2^scale; 8 = free dimensions (docs/RCT3_OVL_FORMAT.md §3)
    std::uint32_t scale = 8;
    if (pic.w == pic.h)
        for (scale = 0; (1 << scale) < pic.w; ++scale) {}
    for (Bytes* r : {&t.raw, &f.raw}) {
        put32(*r, 0, scale);
        put32(*r, 4, std::uint32_t(pic.w));
        put32(*r, 8, std::uint32_t(pic.h));
    }
    put32(t.raw, 0x10, 0);  // recolourable
    put32(f.raw, 0x0C, 0);
    return t;
}

// The OBJ as one shs sub-mesh (identical vertices shared), on the template sub-mesh's struct.
ShsMesh obj_mesh(const fs::path& obj, const ShsMesh& tmpl, float lo[3], float hi[3]) {
    const auto tris = read_obj(obj);
    ShsMesh m = tmpl;
    m.vertices.clear();
    m.indices.clear();
    std::map<Bytes, std::uint32_t> seen;
    for (auto& t : tris) {
        Bytes e(36, 0);
        for (int k = 0; k < 3; ++k) {
            putf(e, std::size_t(4 * k), t.p[k]);
            putf(e, std::size_t(12 + 4 * k), t.n[k]);
            lo[k] = std::min(lo[k], t.p[k]);
            hi[k] = std::max(hi[k], t.p[k]);
        }
        put32(e, 24, 0xFFFFFFFF);
        putf(e, 28, t.uv[0]);
        putf(e, 32, t.uv[1]);
        auto [it, fresh] = seen.try_emplace(e, std::uint32_t(m.vertices.size() / 36));
        if (fresh) m.vertices.insert(m.vertices.end(), e.begin(), e.end());
        Bytes x(4, 0);
        put32(x, 0, it->second);
        m.indices.insert(m.indices.end(), x.begin(), x.end());
    }
    put32(m.raw, 0x0C, 0);  // opaque: one index list
    put32(m.raw, 0x18, std::uint32_t(m.vertices.size() / 36));
    put32(m.raw, 0x1C, std::uint32_t(m.indices.size() / 4));
    return m;
}

}  // namespace

fs::path build_scenery_item(const SceneryItem& s, const fs::path& game_assets, const fs::path& out_assets) {
    check_name(s.name, "scenery name");
    if (s.title.empty()) throw std::runtime_error("scenery " + s.name + ": no title");
    if (s.folder.empty() || *s.folder.begin() != "Style")
        throw std::runtime_error("scenery " + s.name + ": folder must be under Style/");
    const std::string& nn = s.name;

    auto V = PairView::load(game_assets / s.visual);
    auto S = PairView::load(game_assets / s.style);
    auto* so = S.find(s.sid + ":sid");
    auto* vo = V.find(s.svd + ":svd");
    if (!so) throw std::runtime_error("no " + s.sid + ":sid in " + s.style.string());
    if (!vo) throw std::runtime_error("no " + s.svd + ":svd in " + s.visual.string());

    // Two pairs, as the game does: <name> holds the visual (ftx, shs, svd);
    // Style holds the item (sid), its name and the StyleIndex. The game scans
    // Style/ for files named Style.common.ovl and loads the visual pair through
    // the sid's ovl_path when the item is used; pointing ovl_path at the Style
    // pair itself makes the game load it twice ("Detected cycle").
    OvlBuilder b(5), sb(5);
    std::map<std::string, std::string> renamed;  // old name:tag -> new name:tag
    auto rename = [&](const std::string& old) {
        auto it = renamed.find(old);
        return it == renamed.end() ? old : it->second;
    };

    // Textures and shapes that live in the visual pair get new names; anything
    // else (shared atlases, txs styles) stays a reference to the game's own.
    Svd svd = decode_svd(V, vo->data);
    std::vector<std::pair<std::string, Shs>> shapes;
    for (auto& l : svd.lods) {
        if (!l.shs) continue;
        auto* o = V.find(*l.shs);
        if (!o) continue;
        Shs sh = decode_shs(V, o->data);
        for (auto& m : sh.meshes)
            if (m.ftx && V.find(*m.ftx) && !renamed.count(*m.ftx)) renamed[*m.ftx] = nn + "_" + base_name(*m.ftx) + ":ftx";
        renamed[*l.shs] = nn + "_" + base_name(*l.shs) + ":shs";
        shapes.emplace_back(*l.shs, std::move(sh));
    }
    if (!s.meshes.empty()) {  // new geometry + texture: one sub-mesh per LOD, on the first shape's first one
        if (shapes.empty() || shapes[0].second.meshes.empty()) throw std::runtime_error("scenery " + nn + ": base has no shape");
        const ShsMesh tmpl = shapes[0].second.meshes[0];
        if (!tmpl.ftx) throw std::runtime_error("scenery " + nn + ": base shape has no ftx");
        auto t = find_ftx(V, game_assets / s.visual, *tmpl.ftx);
        if (!t) throw std::runtime_error("scenery " + nn + ": " + *tmpl.ftx + " not found beside " + s.visual.string());
        const std::string tex = nn + "_Texture:ftx";
        encode_ftx(b, base_name(tex), picture_ftx(*t, s.texture));
        for (auto& [old, sh] : shapes) {
            float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
            ShsMesh m = obj_mesh(s.meshes / (base_name(old) + ".obj"), tmpl, lo, hi);
            m.ftx = tex;
            sh.meshes = {m};
            for (int k = 0; k < 3; ++k) {
                putf(sh.raw, std::size_t(4 * k), lo[k]);
                putf(sh.raw, std::size_t(12 + 4 * k), hi[k]);
            }
            put32(sh.raw, 0x18, rd32(m.raw, 0x18));
            put32(sh.raw, 0x1C, rd32(m.raw, 0x1C));
        }
        for (auto it = renamed.begin(); it != renamed.end();)  // the base's own textures are not needed
            it = ends_with(it->first, ":ftx") ? renamed.erase(it) : std::next(it);
    }
    for (auto& [old, nw] : renamed) {
        if (!ends_with(old, ":ftx")) continue;
        Ftx f = decode_ftx(V, V.find(old)->data);
        if (s.tint) {
            const auto& t = *s.tint;
            for (auto& fr : f.frames)
                for (std::size_t i = 0; i < 256; ++i) {
                    auto* p = &fr.palette[4 * i];  // B, G, R, 0
                    const float lum = (0.114f * p[0] + 0.587f * p[1] + 0.299f * p[2]) / 255.f;
                    for (int c = 0; c < 3; ++c) p[c] = std::uint8_t(std::lround(std::min(255.f, lum * t[std::size_t(2 - c)])));
                }
        }
        encode_ftx(b, base_name(nw), f);
    }
    for (auto& [old, sh] : shapes) {
        for (auto& m : sh.meshes)
            if (m.ftx) m.ftx = rename(*m.ftx);
        encode_shs(b, base_name(rename(old)), sh);
    }
    for (auto& l : svd.lods)
        if (l.shs) l.shs = rename(*l.shs);
    encode_svd(b, nn, svd);

    Sid sid = decode_sid(S, so->data);
    sid.svds = {nn + ":svd"};
    sid.name = nn + "_Name:txt";
    sid.ovl_path = game_path(s.folder / (nn + ".common.ovl"));
    if (s.cost) {
        sid.set_cost(*s.cost);
        sid.set_removal_cost(-sid.cost() * 9 / 10);
    }
    if (s.addon) put32(sid.raw, 0xDC, std::uint32_t(*s.addon));  // addon_pack (SceneryItem_V v2+)
    if (!s.icon.empty()) sid.icon = nn + "Icon:gsi";
    encode_sid(sb, nn, sid);
    add_texts(sb, {{nn + "_Name", utf16(s.title)}});
    // A Style file tells the menus which theme its items belong to (0 Vanilla,
    // 1 Wild West, 2 Spooky, 3 Space, 4 Adventure, 5 Atlantis, 6 Island
    // Paradise, 7 Jungle, 8 Prehistoric); without it the items are not listed.
    sb.add_data_symbol(OvlSide::Common, "StyleIndex:int", std::uint32_t(s.theme));

    // File references (the OVLs the pair depends on: icons, shared textures…)
    // of both source pairs, re-anchored to the new folder. The game writes them
    // with backslashes: "..\\..\\SceneryIcons".
    auto add_refs = [&](OvlBuilder& dst, const PairView& src, const fs::path& src_rel) {
        const fs::path dir = (game_assets / src_rel).parent_path();
        for (auto& ref : src.references(OvlSide::Unique)) {
            std::string r = ref;
            std::replace(r.begin(), r.end(), '\\', '/');
            auto target = (dir / r).lexically_normal();
            auto rel = target.lexically_relative(game_assets / s.folder).generic_string();
            std::replace(rel.begin(), rel.end(), '/', '\\');
            dst.add_file_reference(OvlSide::Unique, rel);
        }
    };
    add_refs(sb, S, s.style);
    if (!s.icon.empty()) sb.add_file_reference(OvlSide::Unique, nn + "Icons");
    add_refs(b, V, s.visual);

    fs::create_directories(out_assets / s.folder);
    auto save = [&](OvlBuilder& bb, const std::string& stem) {
        auto im = bb.build();
        const auto outbase = (out_assets / s.folder / stem).string();
        write_image_file(im[0], outbase + ".common.ovl");
        write_image_file(im[1], outbase + ".unique.ovl");
    };
    save(b, nn);
    save(sb, "Style");

    // Menu icon: Path/PathIcons cloned as <name>Icons with its page replaced by the picture (64², one gsi
    // <name>Icon over it; the pair's other gsi renamed <name>Icons_* out of the way). PackArt.cpp does the same.
    if (!s.icon.empty()) {
        const img::Image pic = img::resize(img::read_image(s.icon), 64, 64);
        const fs::path ip = game_assets / "Path" / "PathIcons.common.ovl";
        std::array<OvlImage, 2> im{read_image_file(ip), read_image_file(game_assets / "Path" / "PathIcons.unique.ovl")};
        PairView v(im[0], im[1]);
        const PairView::Object* g = nullptr;
        for (auto& o : v.objects())
            if (o.tag == "gsi" && (!g || o.name < g->name)) g = &o;
        if (!g) throw std::runtime_error("Path/PathIcons: no gsi");
        const std::uint32_t rect = *v.ptr(g->data + 8);
        const std::string first = g->name;
        CloneHooks h;
        h.rename = [&](const std::string& x) {
            if (x == first) return nn + "Icon:gsi";
            if (ends_with(x, ":gsi") || ends_with(x, ":tex")) return nn + "Icons_" + x;
            return x;
        };
        h.patch_block = [&](std::uint32_t start, Bytes& data) {
            if (rect < start || rect + 16 > start + data.size()) return;
            const std::size_t o = rect - start;
            put32(data, o, 0);
            put32(data, o + 4, 0);
            put32(data, o + 8, 64);
            put32(data, o + 12, 64);
        };
        h.patch_extra = [&](OvlSide, std::uint32_t, std::vector<Bytes>& chunks) {
            if (chunks.size() != 2 || chunks[0].size() != 24) return;
            put32(chunks[0], 8, 0x13);
            put32(chunks[0], 12, 64);
            put32(chunks[0], 16, 64);
            put32(chunks[0], 20, 1);
            chunks[1] = encode_dxt3_bytes(pic);
        };
        OvlBuilder ib = clone_pair(im, h);
        save(ib, nn + "Icons");
    }
    return s.folder;
}

}  // namespace rct3mod
