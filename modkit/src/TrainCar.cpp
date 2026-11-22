// Trains: a game train pair (Cars/CoasterCars/<Train>: rit + ric + car svd /
// bsh / ban / ftx) under a new name, with the car body replaced by an OBJ mesh
// and its texture by a picture. Everything else — skeleton (peep seats,
// cameras, pivot, wheels), restraint animations, physics, seating — stays the
// base's: the new geometry is skinned to one bone of the base skeleton
// (docs/RCT3_OVL_FORMAT.md §8.6, §15.7).
//
// bsh mesh (40 B, same table as shs): +0x18 vertex count, +0x1C index count,
// +0x20 vertices (VERTEX2, 44 B: pos, normal, 4 × u8 bone indices, 4 × u8
// weights, colour, uv), +0x24 u16 indices. Header: +0x00..+0x14 bounding box,
// +0x18 / +0x1C total counts, +0x28 mesh table (0xFFFFFFFF-terminated).
// Body bsh: the geometry goes into the last sub-mesh; the other sub-meshes and
// every "hide" bsh keep one degenerate triangle (nothing drawn, valid buffers).
#include "Util.hpp"
#include "rct3mod/Content.hpp"

#include "ovl/OvlImage.hpp"
#include "ovl/PairClone.hpp"
#include "ovl/PairView.hpp"
#include "ovl/TextOvl.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace rct3mod {

using namespace ovl;

std::vector<ObjVertex> read_obj(const fs::path& f) {
    std::ifstream in(f);
    if (!in) throw std::runtime_error("cannot read " + f.string());
    std::vector<std::array<float, 3>> P, N;
    std::vector<std::array<float, 2>> T;
    std::vector<ObjVertex> out;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream s(line);
        std::string k;
        s >> k;
        if (k == "v") { std::array<float, 3> a{}; s >> a[0] >> a[1] >> a[2]; P.push_back(a); }
        else if (k == "vn") { std::array<float, 3> a{}; s >> a[0] >> a[1] >> a[2]; N.push_back(a); }
        else if (k == "vt") { std::array<float, 2> a{}; s >> a[0] >> a[1]; T.push_back(a); }
        else if (k == "f") {
            std::vector<ObjVertex> face;
            std::string w;
            while (s >> w) {
                int iv = 0, it = 0, in_ = 0;
                if (std::sscanf(w.c_str(), "%d/%d/%d", &iv, &it, &in_) != 3)
                    throw std::runtime_error(f.string() + ": faces must be v/vt/vn");
                ObjVertex x{};
                std::memcpy(x.p, P.at(std::size_t(iv - 1)).data(), 12);
                std::memcpy(x.n, N.at(std::size_t(in_ - 1)).data(), 12);
                std::memcpy(x.uv, T.at(std::size_t(it - 1)).data(), 8);
                face.push_back(x);
            }
            for (std::size_t i = 1; i + 1 < face.size(); ++i) {
                out.push_back(face[0]);
                out.push_back(face[i]);
                out.push_back(face[i + 1]);
            }
        }
    }
    if (out.empty()) throw std::runtime_error(f.string() + ": no faces");
    return out;
}

namespace {

void le32(Bytes& b, std::size_t o, std::uint32_t v) {
    for (int k = 0; k < 4; ++k) b[o + std::size_t(k)] = std::uint8_t(v >> (8 * k));
}
void lef(Bytes& b, std::size_t o, float f) {
    std::uint32_t v;
    std::memcpy(&v, &f, 4);
    le32(b, o, v);
}

Bytes vertex2(const float p[3], const float n[3], const float uv[2], std::uint8_t bone) {
    Bytes b(44, 0);
    for (int k = 0; k < 3; ++k) lef(b, std::size_t(4 * k), p[k]);
    for (int k = 0; k < 3; ++k) lef(b, std::size_t(12 + 4 * k), n[k]);
    le32(b, 24, bone);        // blend indices (bone, 0, 0, 0)
    le32(b, 28, 0xFF);        // blend weights (255, 0, 0, 0)
    le32(b, 32, 0xFFFFFFFF);  // colour
    lef(b, 36, uv[0]);
    lef(b, 40, uv[1]);
    return b;
}

std::string lower(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string replace_ci(const std::string& s, const std::string& from, const std::string& to) {
    const std::string ls = lower(s), lf = lower(from);
    std::string out;
    std::size_t i = 0;
    for (std::size_t j; (j = ls.find(lf, i)) != std::string::npos; i = j + lf.size()) out += s.substr(i, j - i) + to;
    return out + s.substr(i);
}

}  // namespace

fs::path build_train(const TrainCar& t, const fs::path& game_assets, const fs::path& out_assets) {
    check_name(t.name, "train name");
    const std::string& nn = t.name;
    const fs::path cp = game_assets / t.base;
    const std::string stem = strip_suffix(cp.filename().string(), ".common.ovl");
    std::array<OvlImage, 2> im{read_image_file(cp), read_image_file(cp.parent_path() / (stem + ".unique.ovl"))};
    PairView v(im[0], im[1]);

    const std::string base_train = t.rit.empty() ? stem : t.rit;
    if (!v.find(base_train + ":rit")) throw std::runtime_error("train " + nn + ": no " + base_train + ":rit in " + t.base.string());

    // ---- names: rit / ric / strings take the new name; every other symbol of the
    // pair gets a prefix so nothing collides with the base train. The game
    // resolves symbols case-insensitively (ric "MineCar:svd" → "Minecar:svd").
    std::map<std::string, std::string> sym;  // lower("name:tag") -> new
    for (auto& o : v.objects()) {
        if (o.name.empty()) continue;
        const std::string b = base_name(o.name), tag = o.name.substr(o.name.rfind(':') + 1);
        if (o.name == base_train + ":rit" || o.name == base_train + ":ric") sym[lower(o.name)] = nn + ":" + tag;
        else sym[lower(o.name)] = nn + "_" + b + ":" + tag;
    }
    const std::string ftx_new = nn + "_" + t.ftx + ":ftx";
    for (auto& s : t.ftx_aliases) sym[lower(s + ":ftx")] = ftx_new;  // shared textures the body used
    std::map<std::string, std::string> str{{base_train, nn}};
    if (!t.name_text.empty()) str[t.name_text] = nn + "CarName";

    // ---- the texture: base ftx resized picture, not recolourable.
    const PairView::Object* fo = v.find(t.ftx + ":ftx");
    if (!fo) throw std::runtime_error("train " + nn + ": no " + t.ftx + ":ftx in the base");
    struct Patch {
        std::uint32_t addr;
        Bytes         data;
    };
    std::vector<Patch> patches;
    {
        const std::uint32_t info = fo->data;
        const int w = int(v.u32(info + 4)), h = int(v.u32(info + 8));
        img::Image pic = img::resize(img::read_image(t.texture), w, h);
        auto q = img::quantise(pic);
        const std::uint32_t frame = *v.ptr(info + 0x20);
        patches.push_back({*v.ptr(frame + 0x10), q.palette_bgra});
        patches.push_back({*v.ptr(frame + 0x14), q.indices});
        patches.push_back({info + 0x10, Bytes(4, 0)});   // recolorable
        patches.push_back({frame + 0x0C, Bytes(4, 0)});  // (repeated in the frame)
    }

    // ---- geometry
    const auto tris = read_obj(t.mesh);
    float lo[3] = {1e9f, 1e9f, 1e9f}, hi[3] = {-1e9f, -1e9f, -1e9f};
    for (auto& x : tris)
        for (int k = 0; k < 3; ++k) {
            lo[k] = std::min(lo[k], x.p[k]);
            hi[k] = std::max(hi[k], x.p[k]);
        }
    if (tris.size() > 0xFFFF) throw std::runtime_error("train " + nn + ": mesh over 65535 vertices");
    // Vertex buffers per bone index (each bsh has its own skeleton: the LODs
    // keep fewer bones, so the bone is found by name in each).
    std::map<std::uint8_t, Bytes> body_v, dead_v;
    auto body_for = [&](std::uint8_t bone) -> const Bytes& {
        Bytes& b = body_v[bone];
        if (b.empty())
            for (auto& x : tris) {
                auto e = vertex2(x.p, x.n, x.uv, bone);
                b.insert(b.end(), e.begin(), e.end());
            }
        return b;
    };
    auto dead_for = [&](std::uint8_t bone) -> const Bytes& {
        Bytes& b = dead_v[bone];
        if (b.empty()) {
            const float z[3] = {0, 0, 0}, up[3] = {0, 1, 0}, uv[2] = {0, 0};
            for (int k = 0; k < 3; ++k) {
                auto e = vertex2(z, up, uv, bone);
                b.insert(b.end(), e.begin(), e.end());
            }
        }
        return b;
    };
    Bytes body_i, dead_i(6, 0);
    for (std::size_t i = 0; i < tris.size(); ++i) {
        body_i.push_back(std::uint8_t(i & 0xFF));
        body_i.push_back(std::uint8_t(i >> 8));
    }
    dead_i[2] = 1;
    dead_i[4] = 2;

    struct MeshEdit {
        std::uint32_t mesh;  // mesh struct address
        bool          body;
        std::uint8_t  bone;
    };
    std::vector<MeshEdit> edits;
    auto meshes_of = [&](const std::string& bsh) {
        const auto* o = v.find(bsh + ":bsh");
        if (!o) throw std::runtime_error("train " + nn + ": no " + bsh + ":bsh in the base");
        std::vector<std::uint32_t> m;
        if (auto tp = v.ptr(o->data + 0x28))
            for (std::uint32_t i = 0; v.u32(*tp + 4 * i) != 0xFFFFFFFFu; ++i) m.push_back(*v.ptr(*tp + 4 * i));
        return std::make_pair(o->data, m);
    };
    auto bone_of = [&](std::uint32_t a) -> std::uint8_t {  // index of t.bone in this bsh, else 0 (root)
        const std::uint32_t n = v.u32(a + 0x2C);
        if (auto bp = v.ptr(a + 0x30))
            for (std::uint32_t i = 0; i < n && i < 256; ++i)
                if (auto np = v.ptr(*bp + 8 * i); np && v.cstr(*np) == t.bone) return std::uint8_t(i);
        return 0;
    };
    auto header = [&](std::uint32_t a, std::uint32_t vc, std::uint32_t ic, bool bbox) {
        Bytes hd = v.bytes(a, 0x20);
        if (bbox)
            for (int k = 0; k < 3; ++k) {
                lef(hd, std::size_t(4 * k), lo[k]);
                lef(hd, std::size_t(12 + 4 * k), hi[k]);
            }
        le32(hd, 0x18, vc);
        le32(hd, 0x1C, ic);
        patches.push_back({a, hd});
    };
    const std::uint32_t nbody = std::uint32_t(tris.size());
    for (auto& name : t.body) {
        auto [a, ms] = meshes_of(name);
        if (ms.empty()) continue;
        const std::uint8_t bone = bone_of(a);
        for (std::size_t i = 0; i < ms.size(); ++i) edits.push_back({ms[i], i + 1 == ms.size(), bone});
        const std::uint32_t n_dead = std::uint32_t(ms.size() - 1);
        header(a, nbody + 3 * n_dead, nbody + 3 * n_dead, true);
    }
    // Seats, bars, ride camera: bone translations (D3DMATRIX _42, +52) lowered in both bind matrices
    // (+0x34 parent-relative, +0x38 model space; the skeletons are flat, every bone under the root).
    if (t.lower != 0)
        for (auto& name : t.body) {
            const auto* o = v.find(name + ":bsh");
            if (!o) continue;
            const std::uint32_t a = o->data, n = v.u32(a + 0x2C);
            const auto bp = v.ptr(a + 0x30);
            for (std::uint32_t i = 0; bp && i < n && i < 256; ++i) {
                const auto np = v.ptr(*bp + 8 * i);
                if (!np || std::find(t.lower_bones.begin(), t.lower_bones.end(), v.cstr(*np)) == t.lower_bones.end()) continue;
                for (std::uint32_t off : {0x34u, 0x38u})
                    if (auto mp = v.ptr(a + off)) {
                        const std::uint32_t at = *mp + 64 * i + 52;
                        Bytes f(4, 0);
                        lef(f, 0, float(v.f32(at) - t.lower));
                        patches.push_back({at, f});
                    }
            }
        }
    for (auto& name : t.hide) {
        auto [a, ms] = meshes_of(name);
        for (auto m : ms) edits.push_back({m, false, bone_of(a)});
        header(a, 3 * std::uint32_t(ms.size()), 3 * std::uint32_t(ms.size()), false);
    }
    for (auto& e : edits) {
        Bytes c(8, 0);
        le32(c, 0, e.body ? nbody : 3);
        le32(c, 4, e.body ? nbody : 3);
        patches.push_back({e.mesh + 0x18, c});
    }

    CloneHooks h;
    h.rename = [&](const std::string& s) {
        auto it = sym.find(lower(s));
        if (it != sym.end()) return it->second;
        auto st = str.find(s);
        if (st != str.end()) return st->second;
        if (!t.platform.empty() && lower(s) == lower(t.platform_from)) return t.platform;
        return s;
    };
    h.rename_reference = [](const std::string& s) { return s; };
    h.patch_block = [&](std::uint32_t start, Bytes& data) {
        for (auto& p : patches)
            if (p.addr >= start && p.addr + p.data.size() <= start + data.size())
                std::copy(p.data.begin(), p.data.end(), data.begin() + std::ptrdiff_t(p.addr - start));
    };
    h.extend = [&](CloneContext& ctx) {
        // New vertex / index buffers next to the old ones (same side and chunk);
        // the mesh pointers are redirected, the old buffers stay unreferenced.
        std::map<std::pair<bool, std::uint8_t>, BlockRef> vb;
        std::optional<BlockRef> bi, di;
        for (auto& e : edits) {
            const BlockRef where = ctx.locate(*v.ptr(e.mesh + 0x20)).block;
            const auto key = std::make_pair(e.body, e.bone);
            if (!vb.count(key))
                vb[key] = ctx.b.add_block(where.side, where.chunk, e.body ? body_for(e.bone) : dead_for(e.bone));
            if (!bi) {
                bi = ctx.b.add_block(where.side, where.chunk, body_i);
                di = ctx.b.add_block(where.side, where.chunk, dead_i);
            }
            ctx.b.set_pointer(ctx.locate(e.mesh + 0x20), Loc{vb[key], 0});
            ctx.b.set_pointer(ctx.locate(e.mesh + 0x24), Loc{e.body ? *bi : *di, 0});
        }
    };
    OvlBuilder ob = clone_pair(im, h);
    if (!t.title.empty()) add_texts(ob, {{nn + "CarName", utf16(t.title)}});

    const fs::path folder = t.folder.empty() ? t.base.parent_path().parent_path() / nn : t.folder;
    fs::create_directories(out_assets / folder);
    auto out = ob.build();
    write_image_file(out[0], out_assets / folder / (nn + ".common.ovl"));
    write_image_file(out[1], out_assets / folder / (nn + ".unique.ovl"));
    return folder;
}

}  // namespace rct3mod

namespace rct3mod {

// A coaster design (.trk, docs/TRK_FORMAT.md) for another ride: every
// "ef ef ef ef" record whose UTF-16 text names the base ride (its trr symbol,
// its "Tracks\coasters\<Ride>\<Ride>" path) is rewritten for the new one, the
// record's u32 byte length (marker + text) adjusted. Written to
// Coaster Designs/[<ride>]<title>.trk.
fs::path build_design(const Design& d, const fs::path& game_assets, const fs::path& out_assets) {
    std::ifstream in(game_assets / d.base, std::ios::binary);
    if (!in) throw std::runtime_error("design: cannot read " + d.base.string());
    Bytes src((std::istreambuf_iterator<char>(in)), {});
    auto u16 = [](const std::string& s) {
        Bytes b;
        for (char c : s) { b.push_back(std::uint8_t(c)); b.push_back(0); }
        return b;
    };
    const Bytes from = u16(d.from_ride), to = u16(d.ride);
    Bytes out;
    std::size_t i = 0, n = 0;
    while (i < src.size()) {
        if (i + 8 <= src.size() && src[i + 4] == 0xEF && src[i + 5] == 0xEF && src[i + 6] == 0xEF && src[i + 7] == 0xEF) {
            const std::uint32_t len = std::uint32_t(src[i] | src[i + 1] << 8 | src[i + 2] << 16 | std::uint32_t(src[i + 3]) << 24);
            if (len >= 4 && i + 4 + len <= src.size() && len % 2 == 0) {
                Bytes text(src.begin() + std::ptrdiff_t(i + 8), src.begin() + std::ptrdiff_t(i + 4 + len));
                bool ascii = true;
                for (std::size_t k = 0; k + 1 < text.size(); k += 2) ascii &= text[k + 1] == 0 && text[k] >= 0x20 && text[k] < 0x7F;
                if (ascii && std::search(text.begin(), text.end(), from.begin(), from.end()) != text.end()) {
                    Bytes t2;
                    for (std::size_t k = 0; k < text.size();) {
                        if (k + from.size() <= text.size() && std::equal(from.begin(), from.end(), text.begin() + std::ptrdiff_t(k))) {
                            t2.insert(t2.end(), to.begin(), to.end());
                            k += from.size();
                        } else t2.push_back(text[k++]);
                    }
                    const std::uint32_t nl = 4 + std::uint32_t(t2.size());
                    for (int k = 0; k < 4; ++k) out.push_back(std::uint8_t(nl >> (8 * k)));
                    out.insert(out.end(), {0xEF, 0xEF, 0xEF, 0xEF});
                    out.insert(out.end(), t2.begin(), t2.end());
                    i += 4 + len;
                    ++n;
                    continue;
                }
            }
        }
        out.push_back(src[i++]);
    }
    if (!n) throw std::runtime_error("design " + d.base.string() + ": no record names " + d.from_ride);
    // Each placed piece also names its track set ("Tracks\coasters\Track21\Track21", UTF-16, in a
    // length-prefixed field of another kind): same-length names only, replaced in place.
    if (!d.track.empty()) {
        if (d.track.size() != d.from_track.size())
            throw std::runtime_error("design: track \"" + d.track + "\" must have as many letters as \"" + d.from_track + "\"");
        const Bytes a = u16("\\" + d.from_track + "\\" + d.from_track), b = u16("\\" + d.track + "\\" + d.track);
        std::size_t hits = 0;
        for (auto it = std::search(out.begin(), out.end(), a.begin(), a.end()); it != out.end();
             it = std::search(it + std::ptrdiff_t(a.size()), out.end(), a.begin(), a.end())) {
            std::copy(b.begin(), b.end(), it);
            ++hits;
        }
        if (!hits) throw std::runtime_error("design " + d.base.string() + ": no piece on track " + d.from_track);
    }
    const fs::path rel = fs::path("Coaster Designs") / ("[" + d.ride + "]" + d.title + ".trk");
    fs::create_directories(out_assets / rel.parent_path());
    std::ofstream o(out_assets / rel, std::ios::binary);
    o.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size()));
    return rel;
}

}  // namespace rct3mod

namespace rct3mod {

// A track set (tracks/coasters/<Base>/: the pieces' <Piece>_data pairs, the
// <Base> pair with the sections / splines, <Base>_Textures) copied to
// tracks/coasters/<name>/, every string, file reference and file name holding
// "<Base>" rewritten (the pairs find each other by those paths), and the
// listed ftx of the set repainted (not recolourable any more). A ride uses it
// with [[ride]] track = "<name>".
std::vector<std::string> trackset_pieces(const fs::path& game_assets, const fs::path& base) {
    const std::string stem = base.filename().string();
    const fs::path d = game_assets / base;
    std::array<OvlImage, 2> im{read_image_file(d / (stem + ".common.ovl")), read_image_file(d / (stem + ".unique.ovl"))};
    PairView v(im[0], im[1]);
    std::vector<std::string> out;
    for (auto& o : v.objects())
        if (o.tag == "tks") out.push_back(base_name(o.name));
    if (out.empty()) throw std::runtime_error("track set " + base.string() + ": no tks");
    return out;
}

// Piece symbols, case-insensitively: <P> (bare names), <P>:tks / :sid / :svd, <P>_HI / _ME / _LO (:shs),
// <P>l_spline:spl / <P>r_spline:spl. The text keys (SceneryItem_<P>:txt), textures and file names stay.
std::string rename_piece_symbol(const std::string& s, const std::vector<std::string>& piece_names, const std::string& prefix) {
    if (prefix.empty()) return s;
    static const char* const suffixes[] = {"", ":tks", ":sid", ":svd", "_hi", "_me", "_lo", "_hi:shs", "_me:shs",
                                           "_lo:shs", "l_spline:spl", "r_spline:spl"};
    const std::string ls = lower(s);
    for (auto& p : piece_names) {
        const std::string lp = lower(p);
        if (ls.compare(0, lp.size(), lp) != 0) continue;
        for (auto* x : suffixes)
            if (ls.substr(lp.size()) == x) {
                if (p.size() <= prefix.size()) throw std::runtime_error("piece " + p + " is not longer than the prefix " + prefix);
                return prefix + s.substr(prefix.size());
            }
    }
    return s;
}

namespace {

// What copy_set_pair does to one pair of a copied set (track set, platform).
struct PairCopy {
    std::function<std::string(const std::string&)> rename;      // every string / symbol
    std::function<std::string(const std::string&)> rename_ref;  // file references
    std::map<std::string, fs::path> textures;                    // ftx name -> picture (repainted)
    fs::path                        meshes;                      // see TrackSet::meshes
    std::vector<std::string>        mesh_ftx, hide;
    // Repainted textures get this prefix ("<set>_"): the game resolves ftx names across overlays, the base set's
    // users must keep the original texture.
    std::string                     ftx_prefix;
    std::function<bool(const std::string&)>       keep_symbol;       // see CloneHooks
    std::map<std::string, std::vector<int>>      drop_columns;      // lower(sid name) -> footprint squares
    std::vector<std::pair<OvlSide, std::string>> extra_references;
};

void copy_set_pair(const fs::path& common, const fs::path& unique_, const fs::path& out_common,
                   const fs::path& out_unique, const PairCopy& pc, std::set<std::string>& painted) {
    std::array<OvlImage, 2> im{read_image_file(common), read_image_file(unique_)};
    PairView v(im[0], im[1]);
    struct Patch {
        std::uint32_t addr;
        Bytes         data;
    };
    std::vector<Patch> patches;
    for (auto& o : v.objects()) {
        if (o.tag != "ftx") continue;
        auto it = pc.textures.find(base_name(o.name));
        if (it == pc.textures.end()) continue;
        const std::uint32_t info = o.data;
        const int w = int(v.u32(info + 4)), h = int(v.u32(info + 8));
        const img::Image pic = img::resize(img::read_image(it->second), w, h);
        auto q = img::quantise(pic);
        const std::uint32_t frame = *v.ptr(info + 0x20);
        patches.push_back({*v.ptr(frame + 0x10), q.palette_bgra});
        patches.push_back({*v.ptr(frame + 0x14), q.indices});
        if (auto ap = v.ptr(frame + 0x18)) {  // separate alpha plane (cut-out textures): the picture's alpha
            Bytes a(std::size_t(w) * std::size_t(h));
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) a[std::size_t(y) * std::size_t(w) + std::size_t(x)] = pic.at(x, y)[3];
            patches.push_back({*ap, a});
        }
        patches.push_back({info + 0x10, Bytes(4, 0)});
        patches.push_back({frame + 0x0C, Bytes(4, 0)});
        painted.insert(it->first);
    }
    // ---- support columns dropped: the square's "has a column" flag (cell +0, bit 1) cleared
    for (auto& o : v.objects()) {
        if (o.tag != "sid") continue;
        auto it = pc.drop_columns.find(lower(base_name(o.name)));
        if (it == pc.drop_columns.end()) continue;
        const std::uint32_t n = v.u32(o.data + 0x10) * v.u32(o.data + 0x14);
        const auto cells = v.ptr(o.data + 0x18);
        for (int i : it->second) {
            if (!cells || i < 0 || std::uint32_t(i) >= n)
                throw std::runtime_error(o.name + ": no footprint square " + std::to_string(i));
            Bytes f(4, 0);
            le32(f, 0, v.u32(*cells + 20 * std::uint32_t(i)) & ~2u);
            patches.push_back({*cells + 20 * std::uint32_t(i), f});
        }
    }
    // ---- new geometry (TrackSet::meshes) and hidden sub-meshes
    struct MeshEdit {
        std::uint32_t mesh;  // sub-mesh struct
        const Bytes*  verts; // nullptr: one degenerate triangle
        const Bytes*  idx;
        bool          skinned;  // bsh: 44-byte VERTEX2, u16 indices (shs: 36-byte VERTEX, u32)
    };
    std::vector<MeshEdit> edits;
    std::vector<std::unique_ptr<Bytes>> keep;  // buffers the edits point at
    static const Bytes dead_v = [] {
        Bytes b;
        for (int k = 0; k < 3; ++k) {
            Bytes e(36, 0);
            lef(e, 16, 1.0f);           // normal (0, 1, 0)
            le32(e, 24, 0xFFFFFFFF);    // colour
            b.insert(b.end(), e.begin(), e.end());
        }
        return b;
    }();
    static const Bytes dead_i = [] {
        Bytes b(12, 0);
        le32(b, 4, 1);
        le32(b, 8, 2);
        return b;
    }();
    static const Bytes dead_v2 = [] {
        Bytes b;
        const float z[3] = {0, 0, 0}, up[3] = {0, 1, 0}, uv[2] = {0, 0};
        for (int k = 0; k < 3; ++k) {
            auto e = vertex2(z, up, uv, 0);
            b.insert(b.end(), e.begin(), e.end());
        }
        return b;
    }();
    static const Bytes dead_i16 = [] {
        Bytes b(6, 0);
        b[2] = 1;
        b[4] = 2;
        return b;
    }();
    std::map<std::string, std::string> ftx_retarget;  // lower("x:ftx") -> first mesh ftx
    if (!pc.meshes.empty() || !pc.hide.empty()) {
        auto in = [](const std::vector<std::string>& l, const std::string& ftx) {
            for (auto& x : l)
                if (lower(x + ":ftx") == lower(ftx)) return true;
            return false;
        };
        for (std::size_t k = 1; k < pc.mesh_ftx.size(); ++k)
            ftx_retarget[lower(pc.mesh_ftx[k] + ":ftx")] = pc.mesh_ftx[0] + ":ftx";
        for (auto& o : v.objects()) {
            if (o.tag != "shs" && o.tag != "bsh") continue;
            const bool skinned = o.tag == "bsh";  // animated pieces (station signals): geometry on bone 0
            const std::string shape = base_name(o.name);
            const fs::path objf = pc.meshes.empty() ? fs::path() : pc.meshes / (shape + ".obj");
            const bool has_obj = !objf.empty() && fs::exists(objf);
            std::vector<std::uint32_t> ms;
            if (auto tp = v.ptr(o.data + 0x28))
                for (std::uint32_t i = 0; v.u32(*tp + 4 * i) != 0xFFFFFFFFu; ++i) ms.push_back(*v.ptr(*tp + 4 * i));
            const Bytes* nv = nullptr;
            const Bytes* ni = nullptr;
            float lo[3], hi[3];
            for (int k = 0; k < 3; ++k) {
                lo[k] = v.f32(o.data + 4 * std::uint32_t(k));
                hi[k] = v.f32(o.data + 12 + 4 * std::uint32_t(k));
            }
            bool given = false;
            std::uint32_t tv = 0, ti = 0;
            for (auto m : ms) {
                const std::string ftx = v.symref(m + 4).value_or("");
                if (has_obj && !pc.mesh_ftx.empty() && in(pc.mesh_ftx, ftx)) {
                    if (!given) {
                        const auto tris = read_obj(objf);
                        auto vb = std::make_unique<Bytes>();
                        auto ib = std::make_unique<Bytes>();
                        std::map<Bytes, std::uint32_t> seen;
                        for (std::size_t i = 0; i < tris.size(); ++i) {
                            for (int k = 0; k < 3; ++k) {
                                lo[k] = std::min(lo[k], tris[i].p[k]);
                                hi[k] = std::max(hi[k], tris[i].p[k]);
                            }
                            // identical vertices shared (the game skips a platform shs past ~1000 vertices)
                            Bytes e;
                            if (skinned) e = vertex2(tris[i].p, tris[i].n, tris[i].uv, 0);
                            else {
                                e.assign(36, 0);
                                for (int k = 0; k < 3; ++k) {
                                    lef(e, std::size_t(4 * k), tris[i].p[k]);
                                    lef(e, std::size_t(12 + 4 * k), tris[i].n[k]);
                                }
                                le32(e, 24, 0xFFFFFFFF);
                                lef(e, 28, tris[i].uv[0]);
                                lef(e, 32, tris[i].uv[1]);
                            }
                            auto [it, fresh] = seen.try_emplace(e, std::uint32_t(vb->size() / e.size()));
                            if (fresh) vb->insert(vb->end(), e.begin(), e.end());
                            const std::uint32_t ix = it->second;
                            if (skinned) {
                                if (ix > 0xFFFF) throw std::runtime_error(objf.string() + ": over 65535 vertices");
                                ib->push_back(std::uint8_t(ix & 0xFF));
                                ib->push_back(std::uint8_t(ix >> 8));
                            } else {
                                Bytes x(4, 0);
                                le32(x, 0, ix);
                                ib->insert(ib->end(), x.begin(), x.end());
                            }
                        }
                        nv = vb.get();
                        ni = ib.get();
                        keep.push_back(std::move(vb));
                        keep.push_back(std::move(ib));
                        edits.push_back({m, nv, ni, skinned});
                        given = true;
                    } else edits.push_back({m, nullptr, nullptr, skinned});
                } else if (in(pc.hide, ftx)) edits.push_back({m, nullptr, nullptr, skinned});
                else {
                    tv += v.u32(m + 0x18);
                    ti += v.u32(m + 0x1C);
                    continue;
                }
                const MeshEdit& e = edits.back();
                const std::uint32_t n = e.verts ? std::uint32_t(e.verts->size() / (skinned ? 44 : 36)) : 3;
                const std::uint32_t ni_ = e.idx ? std::uint32_t(e.idx->size() / (skinned ? 2 : 4)) : 3;
                tv += n;
                ti += ni_;
                Bytes c(8, 0);
                le32(c, 0, n);
                le32(c, 4, ni_);
                patches.push_back({m + 0x18, c});
            }
            if (tv == 0 && ti == 0) continue;
            Bytes hd(0x20, 0);
            for (int k = 0; k < 3; ++k) {
                lef(hd, std::size_t(4 * k), lo[k]);
                lef(hd, std::size_t(12 + 4 * k), hi[k]);
            }
            le32(hd, 0x18, tv);
            le32(hd, 0x1C, ti);
            patches.push_back({o.data, hd});
        }
    }

    CloneHooks h;
    h.rename = [&](const std::string& s) {
        auto it = ftx_retarget.find(lower(s));
        const std::string r = it != ftx_retarget.end() ? it->second : s;
        for (auto& [k, pic] : pc.textures)
            if (lower(r) == lower(k + ":ftx")) return pc.ftx_prefix + pc.rename(r);
        return it != ftx_retarget.end() ? r : pc.rename(s);
    };
    if (!edits.empty())
        h.extend = [&](CloneContext& ctx) {
            std::optional<BlockRef> dv, di, dv2, di2;
            for (auto& e : edits) {
                const BlockRef where = ctx.locate(*v.ptr(e.mesh + 0x20)).block;
                BlockRef vb, ib;
                if (e.verts) {
                    vb = ctx.b.add_block(where.side, where.chunk, *e.verts);
                    ib = ctx.b.add_block(where.side, where.chunk, *e.idx);
                } else if (e.skinned) {
                    if (!dv2) {
                        dv2 = ctx.b.add_block(where.side, where.chunk, dead_v2);
                        di2 = ctx.b.add_block(where.side, where.chunk, dead_i16);
                    }
                    vb = *dv2;
                    ib = *di2;
                } else {
                    if (!dv) {
                        dv = ctx.b.add_block(where.side, where.chunk, dead_v);
                        di = ctx.b.add_block(where.side, where.chunk, dead_i);
                    }
                    vb = *dv;
                    ib = *di;
                }
                ctx.b.set_pointer(ctx.locate(e.mesh + 0x20), Loc{vb, 0});
                ctx.b.set_pointer(ctx.locate(e.mesh + 0x24), Loc{ib, 0});
            }
        };
    h.rename_reference = pc.rename_ref;
    h.keep_symbol = pc.keep_symbol;
    h.extra_references = pc.extra_references;
    h.patch_block = [&](std::uint32_t start, Bytes& data) {
        for (auto& p : patches)
            if (p.addr >= start && p.addr + p.data.size() <= start + data.size())
                std::copy(p.data.begin(), p.data.end(), data.begin() + std::ptrdiff_t(p.addr - start));
    };
    auto out = clone_pair(im, h).build();
    write_image_file(out[0], out_common);
    write_image_file(out[1], out_unique);
}

}  // namespace

fs::path build_trackset(const TrackSet& ts, const fs::path& game_assets, const fs::path& out_assets) {
    check_name(ts.name, "track set name");
    // The game's SIDDatabase (SIDDatabaseEntry::v3, FUN_100a9c11a) treats any Tracks\Coasters\<X> folder whose
    // name does not start with "Track" as a RIDE: it opens the overlay for a moment to read ride data and drops it
    // within the same resource change. That leaves a created-but-never-loaded Resource_OverlayData whose
    // destructor hits an int3 (Resource_SymbolNotifier link check) when a park using the set is loaded right after
    // start-up. Track sets must be named Track<…> like the game's (Track21, Track15…).
    if (ts.name.rfind("Track", 0) != 0)
        throw std::runtime_error("track set " + ts.name + ": the name must start with \"Track\" (e.g. TrackMC); "
                                 "the game takes any other Tracks/Coasters folder for a ride and crashes on park load");
    const std::vector<std::string> pieces = ts.pieces.empty() ? std::vector<std::string>{} : trackset_pieces(game_assets, ts.base);
    if (!pieces.empty()) {  // the overwritten names must stay distinct
        std::set<std::string> seen;
        for (auto& p : pieces)
            if (!seen.insert(lower(rename_piece_symbol(p, pieces, ts.pieces))).second)
                throw std::runtime_error("track set " + ts.name + ": two pieces become " + rename_piece_symbol(p, pieces, ts.pieces));
    }
    const fs::path src = game_assets / ts.base;
    const std::string base = src.filename().string();
    if (!fs::is_directory(src)) throw std::runtime_error("track set: no folder " + ts.base.string());
    const fs::path folder = ts.base.parent_path() / ts.name;
    fs::create_directories(out_assets / folder);
    std::set<std::string> painted;
    for (auto& e : fs::directory_iterator(src)) {
        const std::string fn = e.path().filename().string();
        if (!ends_with(fn, ".common.ovl")) continue;
        const std::string stem = strip_suffix(fn, ".common.ovl");
        PairCopy pc;
        pc.rename = [&](const std::string& s) {
            if (!ts.supports.empty() && lower(s) == lower(ts.supports_from)) return ts.supports;  // sid.supports
            return rename_piece_symbol(replace_all(s, base, ts.name), pieces, ts.pieces);
        };
        if (!ts.supports_registry.empty() && lower(stem) == lower(base))  // the sids' pair loads the style's pieces
            pc.extra_references.push_back({OvlSide::Unique, ts.supports_registry});
        pc.rename_ref = [&](const std::string& s) { return replace_all(s, base, ts.name); };
        pc.textures = ts.textures;
        pc.meshes = ts.meshes;
        pc.mesh_ftx = ts.mesh_ftx;
        pc.hide = ts.hide;
        pc.ftx_prefix = ts.name + "_";
        for (auto& [piece, squares] : ts.drop_columns) pc.drop_columns[lower(piece)] = squares;
        const std::string ostem = replace_all(stem, base, ts.name);
        copy_set_pair(e.path(), src / (stem + ".unique.ovl"), out_assets / folder / (ostem + ".common.ovl"),
                      out_assets / folder / (ostem + ".unique.ovl"), pc, painted);
    }
    for (auto& [name, pic] : ts.textures)
        if (!painted.count(name)) throw std::runtime_error("track set " + ts.name + ": no " + name + ":ftx in " + ts.base.string());
    return folder;
}



fs::path build_platform(const Platform& p, const fs::path& game_assets, const fs::path& out_assets) {
    check_name(p.name, "platform name");
    const fs::path dir = game_assets / p.base.parent_path();
    const std::string type = p.base.filename().string(), ltype = lower(type);
    if (!fs::is_directory(dir)) throw std::runtime_error("platform: no folder " + p.base.parent_path().string());
    fs::create_directories(out_assets / p.base.parent_path());
    PairCopy pc;
    pc.rename = [&](const std::string& s) { return ends_with(lower(s), ":txt") ? s : replace_ci(s, type, p.name); };
    pc.rename_ref = [&](const std::string& s) { return replace_ci(s, type, p.name); };
    pc.textures = p.textures;
    pc.meshes = p.meshes;
    pc.mesh_ftx = p.mesh_ftx;
    pc.hide = p.hide;
    pc.ftx_prefix = p.name + "_";
    std::set<std::string> painted;
    int n = 0;
    for (auto& e : fs::directory_iterator(dir)) {
        const std::string fn = e.path().filename().string();
        if (!ends_with(lower(fn), ".common.ovl")) continue;
        const std::string stem = fn.substr(0, fn.size() - std::string(".common.ovl").size());
        const std::string ls = lower(stem);
        if (ls.compare(0, ltype.size(), ltype) != 0) continue;
        const std::string rest = ls.substr(ltype.size());
        if (!(rest.empty() || rest == "_textures" || rest.rfind("start", 0) == 0 || rest.rfind("end", 0) == 0 ||
              rest.rfind("middle", 0) == 0))
            continue;  // StandardWater… is another type
        fs::path uq = dir / (stem + ".unique.ovl");
        if (!fs::exists(uq)) uq = dir / (stem + ".Unique.ovl");
        const std::string ostem = replace_ci(stem, type, p.name);
        copy_set_pair(e.path(), uq, out_assets / p.base.parent_path() / (ostem + ".common.ovl"),
                      out_assets / p.base.parent_path() / (ostem + ".unique.ovl"), pc, painted);
        ++n;
    }
    if (!n) throw std::runtime_error("platform: no " + type + " pairs in " + p.base.parent_path().string());
    for (auto& [name, pic] : p.textures)
        if (!painted.count(name)) throw std::runtime_error("platform " + p.name + ": no " + name + ":ftx in " + type);
    return p.base.parent_path();
}


fs::path build_supportset(const SupportSet& ss, const fs::path& game_assets, const fs::path& out_assets) {
    check_name(ss.name, "support set name");
    const fs::path src = game_assets / ss.base;
    const std::string style = ss.base.filename().string();
    if (!fs::is_directory(src)) throw std::runtime_error("support set: no folder " + ss.base.string());
    const fs::path folder = ss.base.parent_path() / ss.name;
    fs::create_directories(out_assets / folder);
    PairCopy pc;
    pc.rename = [&](const std::string& s) { return ends_with(lower(s), ":txt") ? s : replace_ci(s, style, ss.name); };
    pc.rename_ref = pc.rename;
    pc.textures = ss.textures;
    pc.meshes = ss.meshes;
    pc.mesh_ftx = ss.mesh_ftx;
    std::set<std::string> painted;
    auto unique_of = [](const fs::path& common) {
        const std::string fn = common.filename().string();
        const std::string stem = fn.substr(0, fn.size() - std::string(".common.ovl").size());
        for (auto u : {".unique.ovl", ".Unique.ovl"})
            if (fs::exists(common.parent_path() / (stem + u))) return common.parent_path() / (stem + u);
        throw std::runtime_error("no unique side for " + common.string());
    };
    // the pieces (shapes + visuals)
    for (auto& e : fs::directory_iterator(src)) {
        const std::string fn = e.path().filename().string();
        if (!ends_with(lower(fn), ".common.ovl")) continue;
        const std::string stem = fn.substr(0, fn.size() - std::string(".common.ovl").size());
        if (lower(stem) == lower(style + "Textures")) continue;  // replaced by the texture pair below
        const std::string ostem = replace_ci(stem, style, ss.name);
        copy_set_pair(e.path(), unique_of(e.path()), out_assets / folder / (ostem + ".common.ovl"),
                      out_assets / folder / (ostem + ".unique.ovl"), pc, painted);
    }
    // the texture the pieces name (<style>:ftx), as <name>Textures (the pieces reference "<style>Textures")
    {
        const fs::path tc = game_assets / (ss.texture_pair.string() + ".common.ovl");
        PairCopy tp = pc;
        tp.meshes.clear();
        copy_set_pair(tc, unique_of(tc), out_assets / folder / (ss.name + "Textures.common.ovl"),
                      out_assets / folder / (ss.name + "Textures.unique.ovl"), tp, painted);
    }
    // the style's sids, from the global registry (Supports.common.ovl), alone: the support manager files every
    // sid of type 12..17 under its style string, so they make the style <name>
    {
        const fs::path rc = game_assets / (ss.registry.string() + ".common.ovl");
        PairCopy rp = pc;
        rp.meshes.clear();
        rp.textures.clear();
        rp.keep_symbol = [&](const std::string& n) { return lower(n).rfind(lower(style) + "_", 0) == 0; };
        copy_set_pair(rc, unique_of(rc), out_assets / folder / (ss.name + "Supports.common.ovl"),
                      out_assets / folder / (ss.name + "Supports.unique.ovl"), rp, painted);
    }
    for (auto& [name, pic] : ss.textures)
        if (!painted.count(name)) throw std::runtime_error("support set " + ss.name + ": no " + name + ":ftx");
    return folder;
}

}  // namespace rct3mod
