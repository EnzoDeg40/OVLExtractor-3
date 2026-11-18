#include "ovl/extract/SceneryExtractor.hpp"

#include "ovl/OvlParser.hpp"
#include "ovl/extract/GltfWriter.hpp"
#include "ovl/extract/ShapeReader.hpp"
#include "ovl/extract/TextureExtractor.hpp"
#include "ovl/extract/TextureIndex.hpp"
#include "ovl/extract/TxsStyle.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <map>
#include <memory>
#include <set>
#include <sstream>

namespace ovl {

namespace {

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string strip_tag(std::string s) {
    auto cut = s.rfind(':');
    if (cut != std::string::npos) s.resize(cut);
    return s;
}

std::string tag_of(const std::string& s) {
    auto cut = s.rfind(':');
    return cut == std::string::npos ? std::string() : lower(s.substr(cut + 1));
}

std::string sanitize(std::string s) {
    for (auto& c : s)
        if (c == '/' || c == '\\' || c == ':' || c == '?' || c == '*' ||
            c == '"' || c == '<' || c == '>' || c == '|' || c == ' ') c = '_';
    return s.empty() ? std::string("unnamed") : s;
}

std::string jstr(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (static_cast<unsigned char>(c) >= 0x20) o += c;
    }
    return o + "\"";
}

// ------------------------------------------------------- handedness / maths
//
// RCT3 data is Direct3D: left-handed, Y-up, row vectors (v' = v·M, translation
// in elements 12..14). glTF is right-handed, Y-up, column vectors. Mirroring
// Z (S = diag(1,1,-1)) fixes the handedness; conjugating a matrix by S negates
// the elements where exactly one of row/column is Z. A row-vector matrix
// stored row-major has the same 16 floats as its column-vector transpose
// stored column-major, so after the mirror the array can go to glTF as is.

using Mat = std::array<float, 16>;

Mat mirror(const float* m) {
    Mat o{};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            o[r * 4 + c] = ((r == 2) != (c == 2)) ? -m[r * 4 + c] : m[r * 4 + c];
    return o;
}

Mat invert(const Mat& m) {
    // General 4×4 inverse (cofactors), layout-agnostic.
    Mat inv{};
    inv[0] = m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4] = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8] = m[4]*m[9]*m[15] - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14] + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];
    inv[1] = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5] = m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9] = -m[0]*m[9]*m[15] + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] = m[0]*m[9]*m[14] - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];
    inv[2] = m[1]*m[6]*m[15] - m[1]*m[7]*m[14] - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7] - m[13]*m[3]*m[6];
    inv[6] = -m[0]*m[6]*m[15] + m[0]*m[7]*m[14] + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7] + m[12]*m[3]*m[6];
    inv[10] = m[0]*m[5]*m[15] - m[0]*m[7]*m[13] - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7] - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14] + m[0]*m[6]*m[13] + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6] + m[12]*m[2]*m[5];
    inv[3] = -m[1]*m[6]*m[11] + m[1]*m[7]*m[10] + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7] + m[9]*m[3]*m[6];
    inv[7] = m[0]*m[6]*m[11] - m[0]*m[7]*m[10] - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7] - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11] + m[0]*m[7]*m[9] + m[4]*m[1]*m[11] - m[4]*m[3]*m[9] - m[8]*m[1]*m[7] + m[8]*m[3]*m[5];
    inv[15] = m[0]*m[5]*m[10] - m[0]*m[6]*m[9] - m[4]*m[1]*m[10] + m[4]*m[2]*m[9] + m[8]*m[1]*m[6] - m[8]*m[2]*m[5];
    float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    if (std::fabs(det) < 1e-12f) return Mat{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    for (float& f : inv) f /= det;
    // Affine input: pin the last column exactly (glTF validators reject
    // 0.99999994 in an inverse bind matrix).
    inv[3] = inv[7] = inv[11] = 0.f;
    inv[15] = 1.f;
    return inv;
}

// Decompose a mirrored row-vector matrix (rows 0..2 = basis vectors scaled,
// row 3 = translation) into glTF TRS.
void decompose(const Mat& m, gltf::Node& n) {
    n.translation = {m[12], m[13], m[14]};
    float s[3];
    for (int r = 0; r < 3; ++r)
        s[r] = std::sqrt(m[r*4]*m[r*4] + m[r*4+1]*m[r*4+1] + m[r*4+2]*m[r*4+2]);
    // Column-vector rotation R[i][j] = M[j][i] / s[j].
    auto R = [&](int i, int j) { return s[j] > 0 ? m[j * 4 + i] / s[j] : (i == j ? 1.f : 0.f); };
    float tr = R(0,0) + R(1,1) + R(2,2);
    float x, y, z, w;
    if (tr > 0) {
        float k = 0.5f / std::sqrt(tr + 1.0f);
        w = 0.25f / k; x = (R(2,1) - R(1,2)) * k; y = (R(0,2) - R(2,0)) * k; z = (R(1,0) - R(0,1)) * k;
    } else if (R(0,0) > R(1,1) && R(0,0) > R(2,2)) {
        float k = 2.0f * std::sqrt(1.0f + R(0,0) - R(1,1) - R(2,2));
        w = (R(2,1) - R(1,2)) / k; x = 0.25f * k; y = (R(0,1) + R(1,0)) / k; z = (R(0,2) + R(2,0)) / k;
    } else if (R(1,1) > R(2,2)) {
        float k = 2.0f * std::sqrt(1.0f + R(1,1) - R(0,0) - R(2,2));
        w = (R(0,2) - R(2,0)) / k; x = (R(0,1) + R(1,0)) / k; y = 0.25f * k; z = (R(1,2) + R(2,1)) / k;
    } else {
        float k = 2.0f * std::sqrt(1.0f + R(2,2) - R(0,0) - R(1,1));
        w = (R(1,0) - R(0,1)) / k; x = (R(0,2) + R(2,0)) / k; y = (R(1,2) + R(2,1)) / k; z = 0.25f * k;
    }
    float len = std::sqrt(x*x + y*y + z*z + w*w);
    n.rotation = {x / len, y / len, z / len, w / len};
    if (std::fabs(s[0] - 1) > 1e-4f || std::fabs(s[1] - 1) > 1e-4f || std::fabs(s[2] - 1) > 1e-4f)
        n.scale = {s[0], s[1], s[2]};
}

// ban rotation key → glTF quaternion. The key is an axis-angle vector
// (|v| = angle) in D3D space; rct3dump's rotmath() builds the row-vector form
// of the same rotation. Mirroring Z turns rotation (a, θ) into ((-ax,-ay,az), θ).
std::array<float, 4> axis_angle_quat(float x, float y, float z) {
    float a = std::sqrt(x*x + y*y + z*z);
    if (a < 1e-9f) return {0, 0, 0, 1};
    float s = std::sin(a / 2) / a;
    return {-x * s, -y * s, z * s, std::cos(a / 2)};
}

// ------------------------------------------------------------ textures

struct DecodedTex {
    bool                      ok = false;
    std::uint32_t             w = 0, h = 0;
    std::vector<std::uint8_t> bgra;
    bool                      has_alpha = false;
    std::uint32_t             recolorable = 0;
    std::string               source;   // OVL it came from
};

// Finds linked files by symbol — in the OVL pair being extracted first, then
// anywhere in the install through the global index — and decodes textures
// and texts from them, with per-extract caches.
class AssetSource {
public:
    AssetSource(const OvlParser& local, const TextureIndex* index, const int* recolor = nullptr)
        : local_(local), index_(index), recolor_(recolor) {}

    // Lookups go through the whole install (an index with its assets root).
    bool has_index() const { return index_ && !index_->assets_root().empty(); }

    const DecodedTex& texture(const std::string& symbol_with_tag) {
        std::string key = lower(symbol_with_tag);
        auto it = textures_.find(key);
        if (it != textures_.end()) return it->second;
        DecodedTex& t = textures_[key];
        locate(symbol_with_tag, [&](const OvlParser& p, const LinkedRef& ref, const std::string& where) {
            t.ok = TextureExtractor::decode_linked_bgra(p, ref.side, ref.index, t.w, t.h,
                                                        t.bgra, &t.has_alpha, &t.recolorable, recolor_);
            t.source = where;
            return t.ok;
        });
        // A few shapes name as `X:ftx` a texture that only exists as `X:tex`
        // (the sky's milkyway / stars / clouds, test ships): same pixels.
        const std::string ftx = ":ftx";
        if (!t.ok && key.size() > ftx.size() && key.compare(key.size() - ftx.size(), ftx.size(), ftx) == 0) {
            std::string as_tex = symbol_with_tag.substr(0, symbol_with_tag.size() - ftx.size()) + ":tex";
            locate(as_tex, [&](const OvlParser& p, const LinkedRef& ref, const std::string& where) {
                t.ok = TextureExtractor::decode_linked_bgra(p, ref.side, ref.index, t.w, t.h,
                                                            t.bgra, &t.has_alpha, &t.recolorable, recolor_);
                t.source = where;
                return t.ok;
            });
        }
        return t;
    }

    // Most stalls' `sta` lives in the theme's Style OVL, named after the svd
    // ("HotDogStall:sta"); look it up through the index.
    template <class ReadFn>
    bool find_and_read(const std::string& symbol_with_tag, ReadFn&& fn) {
        bool ok = false;
        locate(symbol_with_tag, [&](const OvlParser& p, const LinkedRef& ref, const std::string&) {
            ok = fn(p, ref);
            return ok;
        });
        return ok;
    }

    // A `txt` resource as UTF-8 ("" if not found).
    std::string text(const std::string& symbol_with_tag) {
        std::string key = lower(symbol_with_tag);
        auto it = texts_.find(key);
        if (it != texts_.end()) return it->second;
        std::string& out = texts_[key];
        locate(symbol_with_tag, [&](const OvlParser& p, const LinkedRef& ref, const std::string&) {
            out = read_text(p, ref.side, ref.index);
            return !out.empty();
        });
        return out;
    }

private:
    template <class Fn>
    void locate(const std::string& symbol_with_tag, Fn&& fn) {
        if (auto ref = find_linked(local_, symbol_with_tag)) {
            auto where = std::filesystem::path(local_.side(ref->side).ovlname).filename().string();
            if (fn(local_, *ref, where)) return;
        }
        if (!index_ || index_->assets_root().empty()) return;
        const auto* e = index_->lookup(lower(symbol_with_tag));
        if (!e) return;
        OvlParser* p = parser_for(index_->resolve_ovl_path(*e));
        if (!p) return;
        if (auto ref = find_linked(*p, symbol_with_tag)) fn(*p, *ref, e->ovl);
    }

    OvlParser* parser_for(const std::filesystem::path& path) {
        auto key = path.string();
        auto it = parsers_.find(key);
        if (it != parsers_.end()) return it->second.get();
        std::unique_ptr<OvlParser> p;
        try {
            p = std::make_unique<OvlParser>();
            p->parse(key);
        } catch (const std::exception&) {
            p.reset();
        }
        return parsers_.emplace(key, std::move(p)).first->second.get();
    }

    const OvlParser&                                  local_;
    const TextureIndex*                               index_;
    const int*                                        recolor_ = nullptr;
    std::map<std::string, std::unique_ptr<OvlParser>> parsers_;
    std::map<std::string, DecodedTex>                 textures_;
    std::map<std::string, std::string>                texts_;
};

// Shop metadata from the pair's `sta` (Stall) or `sat` (SpecialAttraction:
// toilets, ATM, first aid): its symbol resolves name the display name and
// description texts, the items sold (`cid`) and the scenery item (`sid`).
struct ShopInfo {
    std::string              symbol;      // "IceCream:sta"
    std::string              name, description;
    std::vector<std::string> items;       // "IceCream:cid", …
    std::string              sid;
};

ShopInfo read_shop(const OvlParser& parser, OvlSide side, std::size_t i, AssetSource& assets) {
    const auto& d = parser.side(side);
    const auto& lf = d.linkedfiles[i];
    ShopInfo shop;
    shop.symbol = linked_symbol(parser, side, i, true);
    for (const auto& sr : d.symbolresolves) {
        if (sr.loadpointer != lf.loaderreference.internal_offset) continue;
        std::string sym = parser.string_from_offset(sr.stringpointer);
        std::string t = tag_of(sym);
        std::string base = lower(strip_tag(sym));
        if (t == "txt") {
            bool desc = base.size() >= 11 && base.compare(base.size() - 11, 11, "description") == 0;
            (desc ? shop.description : shop.name) = assets.text(sym);
        } else if (t == "cid") {
            shop.items.push_back(sym);
        } else if (t == "sid") {
            shop.sid = sym;
        }
    }
    return shop;
}

// Shops declared in the pair itself (a few stalls ship their own `sta`).
std::vector<ShopInfo> read_shops(const OvlParser& parser, AssetSource& assets) {
    std::vector<ShopInfo> out;
    for (std::size_t s = 0; s < (parser.has_unique() ? 2u : 1u); ++s) {
        auto side = static_cast<OvlSide>(s);
        const auto& d = parser.side(side);
        for (std::size_t i = 0; i < d.linkedfiles.size(); ++i) {
            std::string tag = parser.loader_by_id(d.linkedfiles[i].loaderreference.loadernumber, side).tag;
            if (tag == "sta" || tag == "sat") out.push_back(read_shop(parser, side, i, assets));
        }
    }
    return out;
}

// ------------------------------------------------------------ scene builder

class SceneBuilder {
public:
    SceneBuilder(std::string name, AssetSource& tex) : tex_(tex) { sc_.name = std::move(name); }

    gltf::Scene& scene() { return sc_; }
    const std::set<std::string>& unresolved() const { return unresolved_; }
    const std::vector<std::string>& material_info() const { return material_info_; }
    const std::vector<std::string>& unbound_animations() const { return unbound_; }
    const std::vector<std::string>& empty_animations() const { return empty_; }

    // Add a mesh (and, if skinned, its skeleton + the given animations) under
    // a fresh root node.
    void add_shape(const Shape& shape, const std::vector<BoneAnimation>& anims) {
        gltf::Mesh mesh;
        mesh.name = shape.symbol;
        for (const auto& part : shape.parts) {
            gltf::Primitive p;   // runtime-textured sub-meshes (UseAdTexture…) included
            p.material = material(part.ftx_symbol, part.txs_symbol, part.double_sided,
                                  runtime_texture(part.texture_flags));
            std::size_t n = part.verts.size();
            p.positions.reserve(n * 3);
            for (const auto& v : part.verts) {
                p.positions.insert(p.positions.end(), {v.pos[0], v.pos[1], -v.pos[2]});
                p.normals.insert(p.normals.end(), {v.normal[0], v.normal[1], -v.normal[2]});
                p.uvs.insert(p.uvs.end(), {v.uv[0], v.uv[1]});
                if (shape.skinned) {
                    float sum = v.weights[0] + v.weights[1] + v.weights[2] + v.weights[3];
                    for (int k = 0; k < 4; ++k) {
                        bool used = v.weights[k] > 0;
                        p.joints.push_back(used ? v.bones[k] : 0);
                        p.weights.push_back(used && sum > 0 ? v.weights[k] / sum : (k == 0 && sum <= 0 ? 1.f : 0.f));
                    }
                }
            }
            // Mirroring flips the winding: swap two corners per triangle.
            p.indices = part.indices;
            for (std::size_t t = 0; t + 2 < p.indices.size(); t += 3)
                std::swap(p.indices[t + 1], p.indices[t + 2]);
            normalize_normals(p.normals);
            mesh.primitives.push_back(std::move(p));
        }
        // No visible geometry (an empty bsh: train-car pivot / bogie / link,
        // or only shadow parts): glTF forbids a mesh without primitives, so
        // the file keeps the skeleton and its animations alone.
        int mesh_id = -1;
        if (!mesh.primitives.empty()) {
            sc_.meshes.push_back(std::move(mesh));
            mesh_id = static_cast<int>(sc_.meshes.size()) - 1;
        }

        gltf::Node root;
        root.name = shape.symbol;
        sc_.nodes.push_back(root);
        int root_id = static_cast<int>(sc_.nodes.size()) - 1;

        if (!shape.skinned || shape.bones.empty()) {
            sc_.nodes[root_id].mesh = mesh_id;
            return;
        }

        // Skeleton: one node per bone under the root, hierarchy from `parent`.
        int base = static_cast<int>(sc_.nodes.size());
        gltf::Skin skin;
        skin.name = shape.symbol;
        for (std::size_t b = 0; b < shape.bones.size(); ++b) {
            const auto& bone = shape.bones[b];
            gltf::Node jn;
            jn.name = bone.name.empty() ? "bone" + std::to_string(b) : bone.name;
            decompose(mirror(bone.local), jn);
            jn.parent = bone.parent >= 0 ? base + bone.parent : root_id;
            sc_.nodes.push_back(jn);
            skin.joints.push_back(base + static_cast<int>(b));
            skin.inverse_bind.push_back(invert(mirror(bone.world)));
        }
        if (mesh_id < 0) {   // nothing to skin: joints + animations only
            for (const auto& anim : anims) add_animation(shape, base, anim);
            return;
        }
        sc_.skins.push_back(std::move(skin));
        gltf::Node mn;
        mn.name = shape.symbol + "_mesh";
        mn.mesh = mesh_id;
        mn.skin = static_cast<int>(sc_.skins.size()) - 1;
        sc_.nodes.push_back(mn);   // a root of its own: skinned mesh transforms are ignored

        for (const auto& anim : anims) add_animation(shape, base, anim);
    }

    // A billboard LOD (svd mesh type 4, docs §13.4): the game draws one
    // camera-facing quad, `width` wide (centred) and `height` tall (from the
    // ground up), textured with the LOD's ftx through BillboardStandard. glTF
    // has no camera-facing node, so the quad is written facing +Z and the node
    // says so in its extras (a viewer turns it about Y towards the camera).
    void add_billboard(const VisualLod& lod) {
        gltf::Primitive p;
        p.material = material(lod.billboard_ftx, lod.billboard_txs);
        float hw = lod.billboard_size[0] * 0.5f, h = lod.billboard_size[1];
        float u0 = lod.billboard_uv[0], u1 = lod.billboard_uv[1];
        float v0 = lod.billboard_uv[2], v1 = lod.billboard_uv[3];
        p.positions = {-hw, 0, 0,   hw, 0, 0,   hw, h, 0,   -hw, h, 0};
        p.normals   = {0, 0, 1,  0, 0, 1,  0, 0, 1,  0, 0, 1};
        p.uvs       = {u0, v1,  u1, v1,  u1, v0,  u0, v0};
        p.indices   = {0, 1, 2,  0, 2, 3};
        gltf::Mesh mesh;
        mesh.name = lod.name.empty() ? "billboard" : lod.name;
        mesh.primitives.push_back(std::move(p));
        sc_.meshes.push_back(std::move(mesh));
        gltf::Node n;
        n.name = sc_.meshes.back().name;
        n.mesh = static_cast<int>(sc_.meshes.size()) - 1;
        std::ostringstream ex;
        ex << "{\"billboard\":true,\"width\":" << lod.billboard_size[0]
           << ",\"height\":" << lod.billboard_size[1] << ",\"uv\":[" << u0 << "," << u1 << ","
           << v0 << "," << v1 << "]}";
        n.extras_json = ex.str();
        sc_.nodes.push_back(std::move(n));
    }

private:
    static void normalize_normals(std::vector<float>& n) {
        for (std::size_t i = 0; i + 2 < n.size(); i += 3) {
            float l = std::sqrt(n[i]*n[i] + n[i+1]*n[i+1] + n[i+2]*n[i+2]);
            if (l > 1e-8f) { n[i] /= l; n[i+1] /= l; n[i+2] /= l; }
            else { n[i] = 0; n[i+1] = 1; n[i+2] = 0; }
        }
    }

    void add_animation(const Shape& shape, int base, const BoneAnimation& anim) {
        gltf::Animation ga;
        ga.name = anim.symbol;
        for (const auto& track : anim.bones) {
            for (std::size_t b = 0; b < shape.bones.size(); ++b) {
                if (lower(shape.bones[b].name) != lower(track.name)) continue;
                int node = base + static_cast<int>(b);
                if (!track.translate.empty()) {
                    gltf::Channel c;
                    c.node = node;
                    for (const auto& k : track.translate) {
                        c.times.push_back(k.t);
                        c.values.insert(c.values.end(), {k.x, k.y, -k.z});
                    }
                    ga.channels.push_back(std::move(c));
                }
                if (!track.rotate.empty()) {
                    gltf::Channel c;
                    c.node = node;
                    c.rotation = true;
                    std::array<float, 4> prev{0, 0, 0, 1};
                    for (std::size_t i = 0; i < track.rotate.size(); ++i) {
                        const auto& k = track.rotate[i];
                        auto q = axis_angle_quat(k.x, k.y, k.z);
                        // Keep consecutive keys in the same hemisphere so
                        // LINEAR (slerp) takes the short way round.
                        if (i && q[0]*prev[0] + q[1]*prev[1] + q[2]*prev[2] + q[3]*prev[3] < 0)
                            for (float& f : q) f = -f;
                        prev = q;
                        c.times.push_back(k.t);
                        c.values.insert(c.values.end(), q.begin(), q.end());
                    }
                    ga.channels.push_back(std::move(c));
                }
            }
        }
        // An svd lists the same animations on every car of a train (the steam
        // train's pistons on the carriage too); one with no track for any
        // bone of this skeleton moves nothing here, and glTF forbids an
        // animation without channels: record it instead.
        if (!ga.channels.empty()) sc_.animations.push_back(std::move(ga));
        else if (anim.bones.empty()) empty_.push_back(anim.symbol);   // a 0-bone "no motion" ban
        else unbound_.push_back(anim.symbol);
    }

    // What image of a texture a material slot needs (TxsStyle.hpp).
    enum class ImageUse { Rgb, Rgba, AlphaOnly, Emissive };

    int image(const std::string& ftx, ImageUse use) {
        static const char* kSuffix[] = {"", "_rgba", "_alpha", "_emissive"};
        const char* suffix = kSuffix[static_cast<int>(use)];
        std::string key = lower(ftx) + "#" + suffix;
        auto it = images_.find(key);
        if (it != images_.end()) return it->second;
        const DecodedTex& t = tex_.texture(ftx);
        int id = -1;
        if (t.ok) {
            gltf::Image im;
            im.name = strip_tag(ftx) + suffix;
            im.width = t.w;
            im.height = t.h;
            im.rgba.resize(t.bgra.size());
            for (std::size_t i = 0; i + 3 < t.bgra.size(); i += 4) {
                std::uint8_t r = t.bgra[i + 2], g = t.bgra[i + 1], b = t.bgra[i], a = t.bgra[i + 3];
                switch (use) {
                case ImageUse::Rgb:       a = 255; break;
                case ImageUse::Rgba:      break;
                case ImageUse::AlphaOnly: r = g = b = 255; break;   // colour comes from the env map
                case ImageUse::Emissive:                             // ModulateAlphaAddColour: rgb × a
                    r = static_cast<std::uint8_t>(r * a / 255);
                    g = static_cast<std::uint8_t>(g * a / 255);
                    b = static_cast<std::uint8_t>(b * a / 255);
                    a = 255;
                    break;
                }
                im.rgba[i] = r;
                im.rgba[i + 1] = g;
                im.rgba[i + 2] = b;
                im.rgba[i + 3] = a;
            }
            sc_.images.push_back(std::move(im));
            id = static_cast<int>(sc_.images.size()) - 1;
        } else {
            unresolved_.insert(ftx);
        }
        images_[key] = id;
        return id;
    }

    // `runtime`: the texture is bound by the game at run time (ShapePart
    // textureFlags: advert, terrain, cliff); `ftx` is only a placeholder name.
    int material(const std::string& ftx, const std::string& txs, bool double_sided = false,
                 const char* runtime = nullptr) {
        std::string key = lower(ftx) + "|" + lower(txs) + (double_sided ? "|ds" : "") +
                          (runtime ? std::string("|") + runtime : std::string());
        auto it = materials_.find(key);
        if (it != materials_.end()) return it->second;
        gltf::Material m;
        std::string txs_name = strip_tag(txs);
        m.name = strip_tag(ftx) + (txs_name.empty() ? "" : "__" + txs_name);
        // The style, as rct3.dgf defines it (docs §12). No txs = SIOpaque.
        const TxsStyle* style = txs.empty() ? find_txs_style("SIOpaque") : find_txs_style(txs);
        TxsTextureUse use = txs_texture_use(style);
        // The image the game binds instead of the one the mesh names.
        std::string source = engine_bound_texture(ftx);
        const bool unused = !ftx.empty() && !use.base;   // Chrome / Water / FillZ ignore it
        const DecodedTex* t = ftx.empty() || unused || runtime ? nullptr : &tex_.texture(source);
        const bool tex_alpha = t && t->ok && t->has_alpha;
        apply_txs_style(style, tex_alpha, m);
        m.double_sided = m.double_sided || double_sided;
        if (runtime) m.base_color = {0.6f, 0.6f, 0.6f, 1.f};
        if (t) {
            const bool alpha_used = m.alpha_mode != gltf::AlphaMode::Opaque || use.alpha_mask;
            m.image = image(source, use.alpha_only ? ImageUse::AlphaOnly
                                  : alpha_used && tex_alpha ? ImageUse::Rgba : ImageUse::Rgb);
            if (m.image >= 0 && use.alpha_mask && tex_alpha) m.specular_image = m.image;
            if (m.image >= 0 && use.emissive) m.emissive_image = image(source, ImageUse::Emissive);
            if (m.image < 0 && m.metallic == 0.0f) m.base_color = {0.6f, 0.6f, 0.6f, 1.f};
        }
        std::ostringstream ex;
        ex << "{\"ftx\":" << jstr(ftx) << ",\"txs\":" << jstr(txs);
        if (source != ftx) ex << ",\"texture_from\":" << jstr(source);
        if (unused) ex << ",\"texture_unused\":true";   // the style never samples the ftx
        if (runtime) ex << ",\"runtime_texture\":" << jstr(runtime);   // advert / terrain / cliff
        if (t && t->ok && t->recolorable) ex << ",\"recolorable\":" << t->recolorable;
        if (t && !t->ok) {
            ex << ",\"unresolved\":true";
            // Searched through the whole install and in no OVL: a dangling
            // reference of the game's data (docs §12.3), the game never
            // finishes loading the shape either.
            if (tex_.has_index()) ex << ",\"dead_reference\":true";
        }
        if (!txs.empty() && !style) ex << ",\"style_unknown\":true";
        std::string se = txs_style_extras(style);
        if (!se.empty()) ex << ",\"style\":" << se;
        ex << "}";
        m.extras_json = ex.str();
        sc_.materials.push_back(m);
        int id = static_cast<int>(sc_.materials.size()) - 1;
        materials_[key] = id;
        const char* mode = m.alpha_mode == gltf::AlphaMode::Mask ? "MASK"
                         : m.alpha_mode == gltf::AlphaMode::Blend ? "BLEND" : "OPAQUE";
        material_info_.push_back("{\"name\":" + jstr(m.name) + ",\"ftx\":" + jstr(ftx) +
                                 ",\"txs\":" + jstr(txs) + ",\"alpha_mode\":\"" + mode +
                                 "\",\"texture_source\":" +
                                 jstr(t && t->ok ? t->source : std::string()) + "}");
        return id;
    }

    gltf::Scene                 sc_;
    AssetSource&                tex_;
    std::map<std::string, int>  images_;
    std::map<std::string, int>  materials_;
    std::set<std::string>       unresolved_;
    std::vector<std::string>    material_info_;
    std::vector<std::string>    unbound_;
    std::vector<std::string>    empty_;
};

std::size_t triangle_count(const Shape& s) {
    std::size_t n = 0;
    for (const auto& p : s.parts) n += p.indices.size() / 3;
    return n;
}

struct LoadedLod {
    VisualLod                  lod;
    bool                       ok = false;
    Shape                      shape;
    std::vector<BoneAnimation> anims;
    std::vector<std::string>   bad_anims;   // listed but unreadable
    std::vector<std::string>   lost_anims;  // listed, in no OVL of the install
    bool                       billboard = false;
    bool                       lost = false;   // mesh in no OVL of the install
    std::string                error;
};

std::size_t lod_triangles(const LoadedLod& L) { return L.billboard ? 2 : triangle_count(L.shape); }

// The LOD's mesh, from this pair or (test/SceneryItemVisuals → test/Shapes,
// Supports' girders) from the OVL of the install the index names.
// `lost` = in no OVL at all (a dangling reference of the game's data).
bool load_shape_by_symbol(AssetSource& assets, const std::string& sym, Shape& out,
                          std::string& err, bool& lost) {
    lost = false;
    std::string tag = tag_of(sym);
    if (tag != "shs" && tag != "bsh") { err = "unsupported mesh tag " + tag; return false; }
    bool found = false, ok = false;
    assets.find_and_read(sym, [&](const OvlParser& p, const LinkedRef& ref) {
        found = true;
        ok = read_shape(p, ref.side, ref.index, tag == "bsh", out, err);
        return ok;
    });
    if (!found) {
        lost = true;
        err = "mesh " + sym + " in no OVL of the install";
    }
    return ok;
}

}  // namespace

ExtractResult SceneryExtractor::extract(const OvlParser& parser, const ExtractContext& ctx) {
    ExtractResult res{};
    const bool recolor = ctx.recolor[0] >= 0 || ctx.recolor[1] >= 0 || ctx.recolor[2] >= 0;
    AssetSource textures(parser, ctx.texture_index, recolor ? ctx.recolor : nullptr);
    const auto shops = read_shops(parser, textures);
    std::set<std::string> used_meshes;   // lowercased "name:tag"
    std::set<std::string> svd_files;     // lowercased glb names an svd wrote
    std::filesystem::create_directories(ctx.output_dir);

    auto write_scene = [&](SceneBuilder& b, const std::filesystem::path& path) {
        if (!ctx.overwrite && std::filesystem::exists(path)) {
            ctx.log("skip (exists): " + path.filename().string());
            return true;
        }
        std::string err;
        if (!gltf::write_glb(path, b.scene(), err)) {
            ctx.log("glb: " + err);
            ++res.errors;
            return false;
        }
        ++res.files_written;
        ctx.log("wrote " + path.filename().string());
        return true;
    };

    for (std::size_t s = 0; s < (parser.has_unique() ? 2u : 1u); ++s) {
        auto side = static_cast<OvlSide>(s);
        const auto& d = parser.side(side);
        for (std::size_t i = 0; i < d.linkedfiles.size(); ++i) {
            const auto& lf = d.linkedfiles[i];
            if (parser.loader_by_id(lf.loaderreference.loadernumber, side).tag != "svd") continue;
            SceneryVisual svd;
            std::string err;
            if (!read_scenery_visual(parser, side, i, svd, err)) {
                ctx.log("svd " + linked_symbol(parser, side, i) + ": " + err);
                ++res.errors;
                continue;
            }

            auto svd_shops = shops;
            if (svd_shops.empty()) {
                for (const char* tag : {":sta", ":sat"}) {
                    textures.find_and_read(svd.symbol + tag, [&](const OvlParser& p, const LinkedRef& ref) {
                        svd_shops.push_back(read_shop(p, ref.side, ref.index, textures));
                        return true;
                    });
                    if (!svd_shops.empty()) break;
                }
            }

            std::vector<LoadedLod> lods;
            for (const auto& lod : svd.lods) {
                LoadedLod L;
                L.lod = lod;
                used_meshes.insert(lower(lod.mesh_symbol));
                if (lod.mesh_type == 4) {   // billboard: a textured quad, no mesh
                    L.billboard = L.ok = true;
                    if (lod.billboard_ftx.empty()) {
                        L.ok = false;
                        L.error = "billboard without texture";
                        ctx.log("svd " + svd.symbol + ": LOD " + lod.name + " " + L.error);
                        ++res.errors;
                    }
                    lods.push_back(std::move(L));
                    continue;
                }
                L.ok = load_shape_by_symbol(textures, lod.mesh_symbol, L.shape, L.error, L.lost);
                if (!L.ok && L.lost) {
                    // Not an extractor failure: the game data points at a mesh
                    // that ships nowhere; the other LODs still describe the item.
                    ctx.log("svd " + svd.symbol + ": LOD " + lod.mesh_symbol + " skipped: " + L.error);
                } else if (!L.ok) {
                    // Counted as an error: silently falling back to a coarser LOD
                    // would ship the wrong model.
                    ctx.log("svd " + svd.symbol + ": LOD " + lod.mesh_symbol + " unreadable: " + L.error);
                    ++res.errors;
                }
                if (L.ok && L.shape.skinned) {
                    for (const auto& a : lod.animations) {
                        BoneAnimation ba;
                        std::string aerr;
                        bool found = false;
                        bool ok = textures.find_and_read(a, [&](const OvlParser& p, const LinkedRef& ref) {
                            found = true;
                            return read_bone_animation(p, ref.side, ref.index, ba, aerr);
                        });
                        if (ok) {
                            L.anims.push_back(std::move(ba));
                        } else if (!found) {   // dangling reference of the game data
                            ctx.log("svd " + svd.symbol + ": animation " + a + " in no OVL of the install");
                            L.lost_anims.push_back(a);
                        } else {
                            ctx.log("svd " + svd.symbol + ": animation " + a + " unreadable: " + aerr);
                            L.bad_anims.push_back(a);
                            ++res.errors;
                        }
                    }
                }
                lods.push_back(std::move(L));
            }

            // Most detailed LOD = most triangles (names and distances vary
            // between content packs; the triangle count never lies).
            int best = -1;
            for (std::size_t k = 0; k < lods.size(); ++k)
                if (lods[k].ok && (best < 0 || lod_triangles(lods[k]) > lod_triangles(lods[best])))
                    best = static_cast<int>(k);
            if (best < 0) {
                ctx.log("svd " + svd.symbol + ": no readable LOD");
                ++res.errors;
                continue;
            }

            std::string base = sanitize(svd.symbol);
            std::set<std::string> unresolved;
            std::vector<std::string> mat_info;
            for (std::size_t k = 0; k < lods.size(); ++k) {
                if (!lods[k].ok) continue;
                bool is_best = static_cast<int>(k) == best;
                if (!is_best && !ctx.all_lods) continue;
                SceneBuilder b(svd.symbol, textures);
                if (lods[k].billboard) b.add_billboard(lods[k].lod);
                else b.add_shape(lods[k].shape, lods[k].anims);
                std::ostringstream ex;
                ex << "{\"rct3_svd\":" << jstr(svd.symbol) << ",\"lod\":" << jstr(lods[k].lod.name)
                   << ",\"lod_distance\":" << lods[k].lod.distance;
                auto jlist = [&](const char* key, const std::vector<std::string>& v) {
                    ex << ",\"" << key << "\":[";
                    for (std::size_t q = 0; q < v.size(); ++q) ex << (q ? "," : "") << jstr(v[q]);
                    ex << "]";
                };
                jlist("animations", lods[k].lod.animations);
                if (!b.unbound_animations().empty()) jlist("unbound_animations", b.unbound_animations());
                if (!b.empty_animations().empty()) jlist("empty_animations", b.empty_animations());
                if (!lods[k].lost_anims.empty()) jlist("lost_animations", lods[k].lost_anims);
                std::vector<std::string> lost_lods;
                for (const auto& o : lods) if (o.lost) lost_lods.push_back(o.lod.mesh_symbol);
                if (!lost_lods.empty()) jlist("lost_lods", lost_lods);
                if (!lods[k].bad_anims.empty()) jlist("unreadable_animations", lods[k].bad_anims);
                if (!svd_shops.empty() && !svd_shops[0].name.empty())
                    ex << ",\"name\":" << jstr(svd_shops[0].name);
                ex << "}";
                b.scene().extras_json = ex.str();
                auto path = ctx.output_dir /
                    (is_best ? base + ".glb"
                             : base + "_" + sanitize(lods[k].billboard ? lods[k].lod.name + "_billboard"
                                                                       : strip_tag(lods[k].lod.mesh_symbol)) + ".glb");
                write_scene(b, path);
                svd_files.insert(lower(path.filename().string()));
                unresolved.insert(b.unresolved().begin(), b.unresolved().end());
                if (is_best) mat_info = b.material_info();
            }

            // Manifest.
            std::ofstream j(ctx.output_dir / (base + ".json"));
            j << "{\n  \"svd\": " << jstr(svd.symbol) << ",\n  \"flags\": " << svd.flags
              << ",\n  \"glb\": " << jstr(base + ".glb")
              << ",\n  \"best_lod\": " << jstr(lods[best].lod.name) << ",\n  \"lods\": [\n";
            for (std::size_t k = 0; k < lods.size(); ++k) {
                const auto& L = lods[k];
                j << "    {\"name\": " << jstr(L.lod.name) << ", \"mesh\": " << jstr(L.lod.mesh_symbol)
                  << ", \"mesh_type\": " << L.lod.mesh_type << ", \"distance\": " << L.lod.distance;
                if (L.ok && L.billboard) {
                    j << ", \"billboard\": {\"ftx\": " << jstr(L.lod.billboard_ftx)
                      << ", \"txs\": " << jstr(L.lod.billboard_txs) << ", \"width\": " << L.lod.billboard_size[0]
                      << ", \"height\": " << L.lod.billboard_size[1] << ", \"uv\": [" << L.lod.billboard_uv[0]
                      << ", " << L.lod.billboard_uv[1] << ", " << L.lod.billboard_uv[2] << ", "
                      << L.lod.billboard_uv[3] << "]}";
                } else if (L.ok) {
                    std::size_t verts = 0;
                    for (const auto& p : L.shape.parts) verts += p.verts.size();
                    j << ", \"vertices\": " << verts << ", \"triangles\": " << triangle_count(L.shape)
                      << ", \"submeshes\": " << L.shape.parts.size() << ", \"bones\": " << L.shape.bones.size();
                } else {
                    j << ", \"error\": " << jstr(L.error);
                }
                j << ", \"animations\": [";
                for (std::size_t a = 0; a < L.lod.animations.size(); ++a)
                    j << (a ? ", " : "") << jstr(L.lod.animations[a]);
                j << "]}" << (k + 1 < lods.size() ? "," : "") << "\n";
            }
            j << "  ],\n  \"materials\": [\n";
            for (std::size_t m = 0; m < mat_info.size(); ++m)
                j << "    " << mat_info[m] << (m + 1 < mat_info.size() ? "," : "") << "\n";
            j << "  ],\n  \"shops\": [";
            for (std::size_t m = 0; m < svd_shops.size(); ++m) {
                const auto& sh = svd_shops[m];
                j << (m ? "," : "") << "\n    {\"symbol\": " << jstr(sh.symbol)
                  << ", \"name\": " << jstr(sh.name) << ", \"description\": " << jstr(sh.description)
                  << ", \"sid\": " << jstr(sh.sid) << ", \"items\": [";
                for (std::size_t q = 0; q < sh.items.size(); ++q)
                    j << (q ? ", " : "") << jstr(sh.items[q]);
                j << "]}";
            }
            j << (svd_shops.empty() ? "" : "\n  ") << "],\n  \"unresolved_textures\": [";
            std::size_t u = 0;
            for (const auto& x : unresolved) j << (u++ ? ", " : "") << jstr(x);
            j << "]\n}\n";
            for (const auto& x : unresolved)
                ctx.log("svd " + svd.symbol + ": texture " + x + " not found");
        }
    }

    // Meshes no svd points at (track pieces, standalone shapes…).
    for (std::size_t s = 0; s < (parser.has_unique() ? 2u : 1u); ++s) {
        auto side = static_cast<OvlSide>(s);
        const auto& d = parser.side(side);
        for (std::size_t i = 0; i < d.linkedfiles.size(); ++i) {
            std::string tag = parser.loader_by_id(d.linkedfiles[i].loaderreference.loadernumber, side).tag;
            if (tag != "shs" && tag != "bsh") continue;
            std::string sym = linked_symbol(parser, side, i, true);
            if (used_meshes.count(lower(sym))) continue;
            Shape shape;
            std::string err;
            if (!read_shape(parser, side, i, tag == "bsh", shape, err)) {
                ctx.log(sym + ": " + err);
                ++res.errors;
                continue;
            }
            SceneBuilder b(shape.symbol, textures);
            b.add_shape(shape, {});
            // A billboard svd and a stray shs can share a name (BBBush01:svd,
            // BBBush01:shs): the svd keeps it, the mesh takes its tag.
            std::string file = sanitize(shape.symbol) + ".glb";
            if (svd_files.count(lower(file))) file = sanitize(shape.symbol) + "_" + tag + ".glb";
            write_scene(b, ctx.output_dir / file);
        }
    }
    return res;
}

}  // namespace ovl
