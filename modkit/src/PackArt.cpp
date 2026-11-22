// Add-on pack art: the launch logo (AOPLogo_<n>:tex, 512²), the object-list
// badge (ObjectSelectionWindow_AOPBadge_<n>:gsi, 32²), the front-screen badge
// (FrontScreen_AOPBadge_<n>:gsi, 100²) and the pack's name (AOP_Name_<n>:txt).
// The game looks these up by name through its global GUI symbol path; the
// AOP patch (rct3-minecraft) adds GUI/ContentPack<NNNN>/Logo and /Badges to
// that path and loops over pack n. Both pairs are clones of Path/PathIcons
// (one DXT3 bitmap-table page + gsi rects) with the page replaced and every
// symbol renamed so nothing collides with the game's.
#include "Util.hpp"
#include "rct3mod/Content.hpp"

#include "ovl/OvlImage.hpp"
#include "ovl/PairClone.hpp"
#include "ovl/PairView.hpp"
#include "ovl/TextOvl.hpp"

#include <cstdio>
#include <map>
#include <stdexcept>

namespace rct3mod {

using namespace ovl;

namespace {

void put32(Bytes& b, std::size_t o, std::uint32_t v) {
    for (int k = 0; k < 4; ++k) b[o + std::size_t(k)] = std::uint8_t(v >> (8 * k));
}

// btbl chunks {0, 0, FlicHeader{fmt, w, h, mips}} + pixels -> one DXT3 page.
void set_page(std::vector<Bytes>& chunks, const img::Image& upright) {
    if (chunks.size() != 2 || chunks[0].size() != 24) return;
    put32(chunks[0], 8, 0x13);
    put32(chunks[0], 12, std::uint32_t(upright.w));
    put32(chunks[0], 16, std::uint32_t(upright.h));
    put32(chunks[0], 20, 1);
    chunks[1] = encode_dxt3_bytes(upright);
}

}  // namespace

Bytes encode_dxt3_bytes(const img::Image& upright) {
    auto e = img::encode_dxt3(flipped_v(upright));  // pages are stored bottom-up
    return Bytes(e.begin(), e.end());
}

std::array<OvlImage, 2> picture_pair(const fs::path& game_assets, const std::string& gsi, const std::string& junk,
                                    const img::Image& pic) {
    auto pow2 = [](int n) {
        int p = 4;
        while (p < n) p *= 2;
        return p;
    };
    img::Image page = img::make(pow2(pic.w), pow2(pic.h));  // transparent
    img::paste(page, pic, 0, 0);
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
        if (x == first) return gsi;
        if (ends_with(x, ":gsi") || ends_with(x, ":tex")) return junk + "_" + x;
        return x;
    };
    h.patch_block = [&](std::uint32_t start, Bytes& data) {
        if (rect < start || rect + 16 > start + data.size()) return;
        const std::size_t o = rect - start;  // l, t, r, b (r, b exclusive)
        put32(data, o, 0);
        put32(data, o + 4, 0);
        put32(data, o + 8, std::uint32_t(pic.w));
        put32(data, o + 12, std::uint32_t(pic.h));
    };
    h.patch_extra = [&](OvlSide, std::uint32_t, std::vector<Bytes>& chunks) { set_page(chunks, page); };
    return clone_pair(im, h).build();
}

void build_pack_art(const ContentPack& p, const fs::path& game_assets, const fs::path& out_assets) {
    if (p.logo.empty() && p.badge.empty() && p.menu_badge.empty()) return;
    char d[32];
    std::snprintf(d, sizeof d, "ContentPack%04d", p.index);
    const fs::path dir = out_assets / "GUI" / d;
    fs::create_directories(dir);
    const std::string n = std::to_string(p.index), tag = std::string("CP") + n + "_";

    const fs::path ip = game_assets / "Path" / "PathIcons.common.ovl";
    std::array<OvlImage, 2> im{read_image_file(ip), read_image_file(game_assets / "Path" / "PathIcons.unique.ovl")};
    PairView v(im[0], im[1]);
    std::vector<const PairView::Object*> gsis;
    for (auto& o : v.objects())
        if (o.tag == "gsi") gsis.push_back(&o);
    std::sort(gsis.begin(), gsis.end(), [](auto* a, auto* b) { return a->name < b->name; });
    if (gsis.size() < 2) throw std::runtime_error("Path/PathIcons: fewer than 2 gsi");

    auto save = [&](OvlBuilder& b, const std::string& stem) {
        auto out = b.build();
        write_image_file(out[0], dir / (stem + ".common.ovl"));
        write_image_file(out[1], dir / (stem + ".unique.ovl"));
    };
    auto junk = [&](const std::string& s, const std::string& pair) {
        if (ends_with(s, ":gsi") || ends_with(s, ":tex")) return tag + pair + "_" + s;
        return s;
    };

    if (!p.logo.empty()) {
        const img::Image logo = img::resize(img::read_image(p.logo), 512, 512);
        CloneHooks h;
        h.rename = [&](const std::string& s) {
            if (s == "PathIcons:tex") return "AOPLogo_" + n + ":tex";
            return junk(s, "Logo");
        };
        h.patch_extra = [&](OvlSide, std::uint32_t, std::vector<Bytes>& chunks) { set_page(chunks, logo); };
        OvlBuilder b = clone_pair(im, h);
        save(b, "Logo");
    }

    // Badges page (256²): list badge at (0,0) 32², menu badge at (32,0) 100².
    img::Image page = img::make(256, 256);  // transparent
    struct Rect {
        std::uint32_t addr, l, t, r, b;
    };
    std::vector<Rect> rects;
    std::map<std::string, std::string> names;
    auto place = [&](const PairView::Object* g, const std::string& name, const fs::path& pic, int x, int size) {
        names[g->name] = name + ":gsi";
        img::paste(page, img::resize(img::read_image(pic), size, size), x, 0);
        rects.push_back({*v.ptr(g->data + 8), std::uint32_t(x), 0, std::uint32_t(x + size), std::uint32_t(size)});
    };
    if (!p.badge.empty()) place(gsis[0], "ObjectSelectionWindow_AOPBadge_" + n, p.badge, 0, 32);
    if (!p.menu_badge.empty()) place(gsis[1], "FrontScreen_AOPBadge_" + n, p.menu_badge, 32, 100);
    CloneHooks h;
    h.rename = [&](const std::string& s) {
        auto it = names.find(s);
        if (it != names.end()) return it->second;
        return junk(s, "Badges");
    };
    h.patch_block = [&](std::uint32_t start, Bytes& data) {
        for (auto& r : rects)
            if (r.addr >= start && r.addr + 16 <= start + data.size()) {
                const std::size_t o = r.addr - start;
                put32(data, o, r.l);
                put32(data, o + 4, r.t);
                put32(data, o + 8, r.r);
                put32(data, o + 12, r.b);
            }
    };
    h.patch_extra = [&](OvlSide, std::uint32_t, std::vector<Bytes>& chunks) { set_page(chunks, page); };
    OvlBuilder b = clone_pair(im, h);
    add_texts(b, {{"AOP_Name_" + n, utf16(p.title)}});
    save(b, "Badges");
}

}  // namespace rct3mod
