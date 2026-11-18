#include "ovl/extract/PeopleExtractor.hpp"

#include "ovl/BinaryReader.hpp"
#include "ovl/OvlParser.hpp"
#include "ovl/extract/GltfWriter.hpp"
#include "ovl/extract/ShapeReader.hpp"
#include "ovl/extract/TextureExtractor.hpp"
#include "ovl/extract/TextureIndex.hpp"

#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace ovl {

namespace {

// ------------------------------------------------------------ small helpers

std::optional<BinaryReader> open_at(const OvlParser& parser, std::uint32_t off) {
    auto p = parser.offset_to_position(off);
    if (!p.found) return std::nullopt;
    BinaryReader r(parser.side(p.currentOVL).ovlname);
    r.seek(p.position);
    return r;
}

std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string untagged(const std::string& s) {
    auto colon = s.rfind(':');
    return colon == std::string::npos ? s : s.substr(0, colon);
}

std::string sanitize(std::string s) {
    for (auto& c : s)
        if (c == '/' || c == '\\' || c == ':' || c == '?' || c == '*' ||
            c == '"' || c == '<' || c == '>' || c == '|') c = '_';
    return s.empty() ? "unnamed" : s;
}

std::string js(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += static_cast<char>(c); }
        else if (c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += static_cast<char>(c);
    }
    return o + "\"";
}

std::string jf(float f) {
    char b[32];
    std::snprintf(b, sizeof b, "%.7g", static_cast<double>(f));
    return b;
}

std::string pair_stem(const OvlParser& parser) {
    std::string s = std::filesystem::path(parser.side(OvlSide::Common).ovlname).filename().string();
    for (std::string suffix : {".common.ovl", ".unique.ovl", ".ovl"})
        if (s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0)
            return s.substr(0, s.size() - suffix.size());
    return s;
}

// Symbol (untagged, "" if none) that a pointer slot resolves to.
std::string ref(const OvlParser& parser, std::uint32_t slot) {
    return untagged(resolved_symbol_at(parser, slot));
}

// ------------------------------------------------------------ records (§20)

// PeoplePart (prt), 20 B: u32 (1, never read), u32 runtime cache slot (0 on
// disk), tex*, mms*, u32 palette. palette is the Person colour byte the
// part's UVs are offset by: 0 skin, 1 upper clothing, 2 lower clothing,
// 3 upper swimsuit, 4 lower swimsuit. Three stray objects of
// Characters/CF/CF01/SS_SkinLegs_CF01 use another order (tex* at +0, 0, 0,
// u32 1, mms* at +0x10) and no palette: `stray` is set, palette -1.
struct PartRec {
    std::string   symbol, texture, mesh;
    std::uint32_t unk0 = 0;
    int           palette = 0;
    bool          stray = false;
};

// One level of detail of a part group: {u8 count, u8 optional, u16, prt*[]}.
struct LodRec {
    std::vector<std::string> parts, optional;
};

// PeoplePartGroup (ppg), 0x54 B:
//   +0x00 u32 (1, 2 on Wild!), +0x04 u32 expansion (0 base, 1 Soaked!, 2 Wild!),
//   +0x08 u32, +0x0C u8 person_type, u8 sub_type (0 male, 1 female),
//   u8 slot (0 head, 1 body, 2 legs, 3 swimsuit body, 4 swimsuit legs),
//   u8 optional_part_count, +0x10 u32 (1 on four heads),
//   +0x14 f32*[optional_part_count] chance of each optional part,
//   +0x18 f32 selection weight (weighted random pick among the groups of a
//   person type / sub type / slot),
//   +0x1C 3 LOD records (clothes) + phd* (heads),
//   +0x38 3 LOD records (swimsuit) + phd* (heads).
struct GroupRec {
    std::string              symbol;
    std::uint32_t            unk0 = 0, expansion = 0, unk8 = 0, unk10 = 0;
    std::uint8_t             person_type = 0, sub_type = 0, slot = 0, optional_count = 0;
    std::vector<float>       optional_chances;
    float                    weight = 0;
    LodRec                   lods[3], swim_lods[3];
    std::string              head, swim_head;
};

// PeopleHead (phd), 0xC0 B: hat and face attachment matrices (4×4, applied
// after the Bip01 Head bone), u32 (1, never read), u32 runtime cache slot
// (0 on disk), tex*, sal*,
// ssk*[6] for LOD 1 and ssk*[6] for LOD 2 (neutral, Angry, Happy, Sad,
// Scared, Sick).
struct HeadRec {
    std::string              symbol, texture, animations;
    float                    m[2][16] = {};
    std::uint32_t            unk80 = 0;
    std::vector<std::string> skins[2];
};

bool read_part(const OvlParser& parser, std::uint32_t base, PartRec& p) {
    auto r = open_at(parser, base);
    if (!r) return false;
    if (!ref(parser, base).empty()) {
        p.stray = true;
        p.palette = -1;
        p.texture = ref(parser, base);
        p.mesh = ref(parser, base + 16);
        return true;
    }
    p.unk0 = r->read_u32();
    (void)r->read_u32();
    (void)r->read_u32();
    (void)r->read_u32();
    p.palette = static_cast<int>(r->read_u32());
    p.texture = ref(parser, base + 8);
    p.mesh = ref(parser, base + 12);
    return true;
}

bool read_lod(const OvlParser& parser, std::uint32_t slot, LodRec& out) {
    auto r = open_at(parser, slot);
    if (!r) return false;
    const std::uint8_t count = r->read_u8();
    const std::uint8_t optional = r->read_u8();
    (void)r->read_u16();
    const std::uint32_t arr = r->read_u32();
    for (std::uint32_t k = 0; k < count + optional; ++k) {
        std::string s = ref(parser, arr + k * 4);
        (k < count ? out.parts : out.optional).push_back(s);
    }
    return true;
}

bool read_group(const OvlParser& parser, std::uint32_t base, GroupRec& g) {
    auto r = open_at(parser, base);
    if (!r) return false;
    g.unk0 = r->read_u32();
    g.expansion = r->read_u32();
    g.unk8 = r->read_u32();
    g.person_type = r->read_u8();
    g.sub_type = r->read_u8();
    g.slot = r->read_u8();
    g.optional_count = r->read_u8();
    g.unk10 = r->read_u32();
    const std::uint32_t chances = r->read_u32();
    g.weight = r->read_f32();
    if (g.optional_count && chances) {
        if (auto c = open_at(parser, chances))
            for (int k = 0; k < g.optional_count; ++k) g.optional_chances.push_back(c->read_f32());
    }
    for (int k = 0; k < 3; ++k) {
        if (!read_lod(parser, base + 0x1C + k * 8, g.lods[k])) return false;
        if (!read_lod(parser, base + 0x38 + k * 8, g.swim_lods[k])) return false;
    }
    g.head = ref(parser, base + 0x34);
    g.swim_head = ref(parser, base + 0x50);
    return true;
}

bool read_head(const OvlParser& parser, std::uint32_t base, HeadRec& h) {
    auto r = open_at(parser, base);
    if (!r) return false;
    for (auto& m : h.m)
        for (float& f : m) f = r->read_f32();
    h.unk80 = r->read_u32();
    (void)r->read_u32();
    h.texture = ref(parser, base + 0x88);
    h.animations = ref(parser, base + 0x8C);
    for (int lod = 0; lod < 2; ++lod)
        for (int k = 0; k < 6; ++k)
            h.skins[lod].push_back(ref(parser, base + 0x90 + (lod * 6 + k) * 4));
    return true;
}

// ------------------------------------------------------------ glTF output

// Paths of the pairs `parser` references ("..\\TM\\TM01_Skin", "Shared\\Head_AM01"),
// resolved against the pair's folder.
std::vector<std::filesystem::path> referenced_pairs(const OvlParser& parser) {
    std::vector<std::filesystem::path> out;
    const auto dir = std::filesystem::path(parser.side(OvlSide::Common).ovlname).parent_path();
    for (std::size_t sd = 0; sd < (parser.has_unique() ? 2u : 1u); ++sd)
        for (const auto& ref : parser.side(static_cast<OvlSide>(sd)).references) {
            std::string f = ref.file;
            for (auto& c : f) if (c == '\\') c = '/';
            out.push_back((dir / f).lexically_normal());
        }
    return out;
}

// A `tex` of the pair or of a pair it references (skins and uniforms live in
// their own pairs: VM01_Body_Main uses VM01_Body and ..\TM\TM01_Skin), turned
// upright (docs §4.3).
class Textures {
public:
    Textures(const OvlParser& parser, const TextureIndex* index) : parser_(parser), index_(index) {}
    int image(gltf::Scene& sc, const std::string& tex) {
        if (tex.empty()) return -1;
        const OvlParser* owner = &parser_;
        auto ref = find_linked(parser_, tex + ":tex");
        if (!ref) {
            load_references();
            for (const auto& other : refs_) {
                ref = find_linked(*other, tex + ":tex");
                if (ref) { owner = other.get(); break; }
            }
        }
        if (!ref) {
            // Staff uniforms (MaintenanceUniforms_Lower…) are in a pair the game
            // loads on its own, StaffUniforms/Standard/Uniforms: no reference
            // leads there. The texture index finds it, else the install's copy.
            for (const auto& other : global_pairs(tex)) {
                ref = find_linked(*other, tex + ":tex");
                if (ref) { owner = other; break; }
            }
        }
        if (!ref) return -1;
        gltf::Image im;
        std::vector<std::uint8_t> bgra;
        if (!TextureExtractor::decode_tex_bgra(*owner, ref->side, ref->index,
                                               im.width, im.height, bgra))
            return -1;
        TextureExtractor::flip_rows(im.width, im.height, bgra);
        im.name = tex;
        im.rgba.resize(bgra.size());
        for (std::size_t i = 0; i + 3 < bgra.size(); i += 4) {
            im.rgba[i] = bgra[i + 2];
            im.rgba[i + 1] = bgra[i + 1];
            im.rgba[i + 2] = bgra[i];
            im.rgba[i + 3] = 255;
        }
        sc.images.push_back(std::move(im));
        return static_cast<int>(sc.images.size()) - 1;
    }
private:
    void load_references() {
        if (loaded_) return;
        loaded_ = true;
        for (const auto& path : referenced_pairs(parser_)) {
            auto p = std::make_unique<OvlParser>();
            try { p->parse(path); } catch (...) { continue; }
            refs_.push_back(std::move(p));
        }
    }
    std::vector<const OvlParser*> global_pairs(const std::string& tex) {
        std::vector<std::filesystem::path> paths;
        if (index_ && !index_->assets_root().empty())
            if (const auto* e = index_->lookup(lower(tex + ":tex")))
                paths.push_back(index_->resolve_ovl_path(*e));
        auto dir = std::filesystem::path(parser_.side(OvlSide::Common).ovlname).parent_path();
        for (; !dir.empty() && dir != dir.parent_path(); dir = dir.parent_path()) {
            auto u = dir / "StaffUniforms" / "Standard" / "Uniforms.common.ovl";
            if (std::filesystem::exists(u)) { paths.push_back(u); break; }
        }
        std::vector<const OvlParser*> out;
        for (const auto& path : paths) {
            auto key = path.lexically_normal().string();
            auto it = globals_.find(key);
            if (it == globals_.end()) {
                auto p = std::make_unique<OvlParser>();
                try { p->parse(key); } catch (...) { p.reset(); }
                it = globals_.emplace(key, std::move(p)).first;
            }
            if (it->second) out.push_back(it->second.get());
        }
        return out;
    }
    const OvlParser& parser_;
    const TextureIndex* index_;
    bool loaded_ = false;
    std::vector<std::unique_ptr<OvlParser>> refs_;
    std::map<std::string, std::unique_ptr<OvlParser>> globals_;
};

// One-mesh .glb. Positions mirrored on Z (Direct3D → glTF, as SceneryExtractor
// does); V turned to the top-down convention of the upright image.
bool write_mesh_glb(const std::filesystem::path& path, const std::string& name,
                    const std::vector<ShapeVertex>& verts,
                    const std::vector<std::uint32_t>& indices,
                    int image_tex, gltf::Scene sc, const std::string& extras,
                    std::string& err,
                    std::vector<gltf::MorphTarget> targets = {},
                    std::vector<std::string> target_names = {},
                    std::vector<std::uint16_t> joints = {}) {
    sc.name = name;
    gltf::Material mat;
    mat.name = name;
    mat.image = image_tex;
    mat.extras_json = extras;
    sc.materials.push_back(mat);
    gltf::Primitive p;
    p.material = 0;
    for (const auto& v : verts) {
        p.positions.insert(p.positions.end(), {v.pos[0], v.pos[1], -v.pos[2]});
        p.normals.insert(p.normals.end(), {v.normal[0], v.normal[1], -v.normal[2]});
        p.uvs.insert(p.uvs.end(), {v.uv[0], 1.0f - v.uv[1]});
    }
    // Mirroring flips the winding: swap two corners of each triangle.
    for (std::size_t t = 0; t + 2 < indices.size(); t += 3)
        p.indices.insert(p.indices.end(), {indices[t], indices[t + 2], indices[t + 1]});
    p.targets = std::move(targets);
    if (!joints.empty() && joints.size() == verts.size() * 4) {
        p.joints = std::move(joints);
        for (std::size_t v = 0; v < verts.size(); ++v) p.weights.insert(p.weights.end(), {1, 0, 0, 0});
    }
    gltf::Mesh mesh;
    mesh.name = name;
    mesh.target_names = std::move(target_names);
    mesh.primitives.push_back(std::move(p));
    sc.meshes.push_back(std::move(mesh));
    // The mesh node is node 0; nodes already in `sc` (skeleton) follow it.
    gltf::Node node;
    node.name = name;
    node.mesh = 0;
    if (!sc.skins.empty()) node.skin = 0;
    for (auto& n : sc.nodes) if (n.parent >= 0) ++n.parent;
    for (auto& s : sc.skins) for (int& j : s.joints) ++j;
    for (auto& a : sc.animations)
        for (auto& c : a.channels) if (!c.weights) ++c.node;   // weights target the mesh node
    sc.nodes.insert(sc.nodes.begin(), node);
    return gltf::write_glb(path, sc, err);
}

// ------------------------------------------------------------ sal / san (§21.4)

// One key of one channel of a SimpleAnim: bone translation in its parent and
// rotation columns x, y (z = x × y), Direct3D space.
struct SanKey { float t[3]; float x[3]; float y[3]; };

struct SanAnim {
    std::string                       name;
    std::vector<float>                times;
    std::vector<std::vector<SanKey>>  channels;   // [channel][key]
};

// SimpleAnimList (sal, 40 B): bone_count, char** names, i32* parents,
// 4 × u32 0, anim_count, char** anim names, san&[anim_count].
struct SalRec {
    std::string              symbol;
    std::vector<std::string> bones;
    std::vector<int>         parents;
    std::vector<SanAnim>     anims;
};

// SimpleAnim (san, 16 B): key_count, channel_count, f32* times,
// 24 B records key-major (f32[3] translation, i16[3] x axis, i16[3] y axis).
bool read_san(const OvlParser& parser, std::uint32_t base, SanAnim& a) {
    auto r = open_at(parser, base);
    if (!r) return false;
    const std::uint32_t keys = r->read_u32(), chans = r->read_u32();
    const std::uint32_t times = r->read_u32(), recs = r->read_u32();
    if (keys == 0 || keys > 4096 || chans == 0 || chans > 16) return false;
    auto tr = open_at(parser, times);
    auto vr = open_at(parser, recs);
    if (!tr || !vr) return false;
    for (std::uint32_t k = 0; k < keys; ++k) a.times.push_back(tr->read_f32());
    a.channels.assign(chans, std::vector<SanKey>(keys));
    for (std::uint32_t k = 0; k < keys; ++k)
        for (std::uint32_t c = 0; c < chans; ++c) {
            SanKey& key = a.channels[c][k];
            for (float& f : key.t) f = vr->read_f32();
            for (float& f : key.x) f = static_cast<float>(static_cast<std::int16_t>(vr->read_u16())) / 32767.0f;
            for (float& f : key.y) f = static_cast<float>(static_cast<std::int16_t>(vr->read_u16())) / 32767.0f;
        }
    return true;
}

bool read_sal(const OvlParser& parser, std::uint32_t base, SalRec& s) {
    auto r = open_at(parser, base);
    if (!r) return false;
    const std::uint32_t bones = r->read_u32(), names = r->read_u32(), parents = r->read_u32();
    r->seek(r->tell() + 16);
    const std::uint32_t anims = r->read_u32(), anim_names = r->read_u32(), refs = r->read_u32();
    if (bones == 0 || bones > 16 || anims > 4096) return false;
    auto nr = open_at(parser, names);
    auto pr = open_at(parser, parents);
    auto ar = open_at(parser, anim_names);
    if (!nr || !pr || !ar) return false;
    for (std::uint32_t b = 0; b < bones; ++b) {
        s.bones.push_back(string_at_slot(parser, nr->read_u32(), names + b * 4));
        s.parents.push_back(static_cast<std::int32_t>(pr->read_u32()));
    }
    for (std::uint32_t k = 0; k < anims; ++k) {
        SanAnim a;
        a.name = string_at_slot(parser, ar->read_u32(), anim_names + k * 4);
        auto san = find_linked(parser, resolved_symbol_at(parser, refs + k * 4));
        if (!san) continue;
        const std::uint32_t at = parser.side(san->side).linkedfiles[san->index].loaderreference.datapointer;
        if (read_san(parser, at, a)) s.anims.push_back(std::move(a));
    }
    return true;
}

// Every sal of `pair` into `out`.
void collect_sals(const OvlParser& pair, const ExtractContext& ctx, std::map<std::string, SalRec>& out) {
    for (std::size_t s2 = 0; s2 < (pair.has_unique() ? 2u : 1u); ++s2) {
        auto side = static_cast<OvlSide>(s2);
        const auto& d = pair.side(side);
        for (std::size_t i = 0; i < d.linkedfiles.size(); ++i) {
            if (pair.loader_by_id(d.linkedfiles[i].loaderreference.loadernumber, side).tag != "sal")
                continue;
            SalRec rec;
            rec.symbol = linked_symbol(pair, side, i, false);
            if (read_sal(pair, d.linkedfiles[i].loaderreference.datapointer, rec))
                out.emplace(lower(rec.symbol), std::move(rec));
            else
                ctx.log("sal " + rec.symbol + ": unreadable");
        }
    }
}

// Every sal of this pair and of the pairs it references: heads keep their
// animation list in Characters/<group>/Shared/Head_* ("Shared\Head_AM01"),
// the lifeguard in its own Head_Main pair.
std::map<std::string, SalRec> head_sals(const OvlParser& parser, const ExtractContext& ctx) {
    std::map<std::string, SalRec> out;
    collect_sals(parser, ctx, out);
    for (const auto& path : referenced_pairs(parser)) {
        OvlParser other;
        try { other.parse(path); } catch (...) { continue; }
        collect_sals(other, ctx, out);
    }
    return out;
}

// glTF rotation (x y z w) of the Direct3D rotation with columns x, y, x × y,
// mirrored on Z (M' = S M S, S = diag(1, 1, -1)).
std::array<float, 4> mirrored_quat(const float* x, const float* y) {
    const float z[3] = {x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]};
    // m[row][col], columns x, y, z, then S M S flips the signs of (0,2),(1,2),(2,0),(2,1).
    float m[3][3] = {{x[0], y[0], -z[0]}, {x[1], y[1], -z[1]}, {-x[2], -y[2], z[2]}};
    float qw, qx, qy, qz;
    const float tr = m[0][0] + m[1][1] + m[2][2];
    if (tr > 0) {
        float s = std::sqrt(tr + 1.0f) * 2;
        qw = 0.25f * s; qx = (m[2][1] - m[1][2]) / s; qy = (m[0][2] - m[2][0]) / s; qz = (m[1][0] - m[0][1]) / s;
    } else if (m[0][0] > m[1][1] && m[0][0] > m[2][2]) {
        float s = std::sqrt(1.0f + m[0][0] - m[1][1] - m[2][2]) * 2;
        qw = (m[2][1] - m[1][2]) / s; qx = 0.25f * s; qy = (m[0][1] + m[1][0]) / s; qz = (m[0][2] + m[2][0]) / s;
    } else if (m[1][1] > m[2][2]) {
        float s = std::sqrt(1.0f + m[1][1] - m[0][0] - m[2][2]) * 2;
        qw = (m[0][2] - m[2][0]) / s; qx = (m[0][1] + m[1][0]) / s; qy = 0.25f * s; qz = (m[1][2] + m[2][1]) / s;
    } else {
        float s = std::sqrt(1.0f + m[2][2] - m[0][0] - m[1][1]) * 2;
        qw = (m[1][0] - m[0][1]) / s; qx = (m[0][2] + m[2][0]) / s; qy = (m[1][2] + m[2][1]) / s; qz = 0.25f * s;
    }
    const float n = std::sqrt(qw * qw + qx * qx + qy * qy + qz * qz);
    return {qx / n, qy / n, qz / n, qw / n};
}

// Rigidly skinned head: one node per sal bone (indices from 0).
// Vertices stay in their bone's space with identity inverse bind matrices, so
// the joint's world matrix places them (docs §20.5). Rest pose = key 0 of
// `pose`; every san of the list becomes a glTF animation.
void build_head_scene(const SimpleSkin& k, const SalRec& sal, int pose, gltf::Scene& sc,
                      std::vector<std::uint16_t>& joints, std::string& warn) {
    std::vector<int> joint_of_bone;   // ssk bone → sal channel
    for (const auto& b : k.bones) {
        int c = -1;
        for (std::size_t i = 0; i < sal.bones.size(); ++i)
            if (lower(sal.bones[i]) == lower(b.name)) c = static_cast<int>(i);
        if (c < 0) warn += " bone '" + b.name + "' not in " + sal.symbol + ";";
        joint_of_bone.push_back(c < 0 ? 0 : c);
    }
    for (std::size_t b = 0; b < k.bones.size(); ++b)
        for (std::uint32_t v = 0; v < k.bones[b].vertex_count; ++v)
            joints.insert(joints.end(), {static_cast<std::uint16_t>(joint_of_bone[b]), 0, 0, 0});
    const SanAnim* rest = pose >= 0 ? &sal.anims[static_cast<std::size_t>(pose)] : nullptr;
    gltf::Skin skin;
    skin.name = sal.symbol;
    for (std::size_t i = 0; i < sal.bones.size(); ++i) {
        gltf::Node n;
        n.name = sal.bones[i];
        n.parent = sal.parents[i];
        if (rest && i < rest->channels.size()) {
            const SanKey& key = rest->channels[i][0];
            n.translation = {key.t[0], key.t[1], -key.t[2]};
            n.rotation = mirrored_quat(key.x, key.y);
        }
        sc.nodes.push_back(n);   // skeleton node i (write_mesh_glb puts the mesh node first)
        skin.joints.push_back(static_cast<int>(i));
        skin.inverse_bind.push_back({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
    }
    sc.skins.push_back(skin);
    for (const auto& a : sal.anims) {
        gltf::Animation anim;
        anim.name = a.name;
        std::vector<float> times;
        for (float t : a.times) {
            if (!times.empty() && t <= times.back()) t = times.back() + 1e-4f;
            times.push_back(t);
        }
        for (std::size_t c = 0; c < a.channels.size() && c < sal.bones.size(); ++c) {
            gltf::Channel tc, rc;
            tc.node = rc.node = static_cast<int>(c);
            rc.rotation = true;
            tc.times = rc.times = times;
            for (const auto& key : a.channels[c]) {
                tc.values.insert(tc.values.end(), {key.t[0], key.t[1], -key.t[2]});
                auto q = mirrored_quat(key.x, key.y);
                rc.values.insert(rc.values.end(), q.begin(), q.end());
            }
            anim.channels.push_back(std::move(tc));
            anim.channels.push_back(std::move(rc));
        }
        sc.animations.push_back(std::move(anim));
    }
}

}  // namespace

ExtractResult PeopleExtractor::extract(const OvlParser& parser, const ExtractContext& ctx) {
    ExtractResult res{};
    std::vector<PartRec> parts;
    std::vector<GroupRec> groups;
    std::vector<HeadRec> heads;
    std::vector<MorphMesh> morphs;
    std::vector<SimpleSkin> skins;
    std::map<std::string, std::string> mesh_texture;   // mesh/ssk → tex (lower-case key)

    for (std::size_t s = 0; s < (parser.has_unique() ? 2u : 1u); ++s) {
        auto side = static_cast<OvlSide>(s);
        const auto& d = parser.side(side);
        for (std::size_t i = 0; i < d.linkedfiles.size(); ++i) {
            const std::string tag =
                parser.loader_by_id(d.linkedfiles[i].loaderreference.loadernumber, side).tag;
            const std::uint32_t base = d.linkedfiles[i].loaderreference.datapointer;
            const std::string sym = linked_symbol(parser, side, i, false);
            std::string err;
            bool ok = true;
            if (tag == "prt") {
                PartRec p; p.symbol = sym;
                ok = read_part(parser, base, p);
                if (ok) parts.push_back(p);
            } else if (tag == "ppg") {
                GroupRec g; g.symbol = sym;
                ok = read_group(parser, base, g);
                if (ok) groups.push_back(g);
            } else if (tag == "phd") {
                HeadRec h; h.symbol = sym;
                ok = read_head(parser, base, h);
                if (ok) heads.push_back(h);
            } else if (tag == "mms") {
                MorphMesh m;
                ok = read_morph_mesh(parser, side, i, m, err);
                if (ok) morphs.push_back(std::move(m));
            } else if (tag == "ssk") {
                SimpleSkin k;
                ok = read_simple_skin(parser, side, i, k, err);
                if (ok) skins.push_back(std::move(k));
            } else {
                continue;
            }
            if (!ok) {
                ++res.errors;
                ctx.log(tag + " " + sym + ": " + (err.empty() ? "unreadable" : err));
            }
        }
    }
    if (parts.empty() && groups.empty() && heads.empty() && morphs.empty() && skins.empty())
        return res;

    for (const auto& p : parts)
        if (!p.mesh.empty()) mesh_texture.emplace(lower(p.mesh), p.texture);
    for (const auto& h : heads)
        for (const auto& lod : h.skins)
            for (const auto& k : lod)
                if (!k.empty()) mesh_texture.emplace(lower(k), h.texture);

    std::filesystem::create_directories(ctx.output_dir);
    const std::string stem = pair_stem(parser);

    // ---- JSON sidecar
    std::ostringstream o;
    o << "{\n  \"ovl\": " << js(stem) << ",\n  \"parts\": [";
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto& p = parts[i];
        o << (i ? "," : "") << "\n    {\"symbol\": " << js(p.symbol)
          << ", \"texture\": " << js(p.texture) << ", \"mesh\": " << js(p.mesh)
          << ", \"palette\": " << p.palette << ", \"unk0\": " << p.unk0
          << (p.stray ? ", \"stray_layout\": true" : "") << "}";
    }
    o << "\n  ],\n  \"part_groups\": [";
    auto lods_json = [&](const LodRec (&lods)[3]) {
        std::string s = "[";
        for (int k = 0; k < 3; ++k) {
            s += k ? ", " : "";
            s += "{\"parts\": [";
            for (std::size_t j = 0; j < lods[k].parts.size(); ++j)
                s += (j ? ", " : "") + js(lods[k].parts[j]);
            s += "], \"optional\": [";
            for (std::size_t j = 0; j < lods[k].optional.size(); ++j)
                s += (j ? ", " : "") + js(lods[k].optional[j]);
            s += "]}";
        }
        return s + "]";
    };
    for (std::size_t i = 0; i < groups.size(); ++i) {
        const auto& g = groups[i];
        o << (i ? "," : "") << "\n    {\"symbol\": " << js(g.symbol)
          << ", \"person_type\": " << int(g.person_type) << ", \"sub_type\": " << int(g.sub_type)
          << ", \"slot\": " << int(g.slot) << ", \"weight\": " << jf(g.weight)
          << ", \"expansion\": " << g.expansion << ", \"optional_part_chances\": [";
        for (std::size_t k = 0; k < g.optional_chances.size(); ++k) o << (k ? ", " : "") << jf(g.optional_chances[k]);
        o << "], \"unk0\": " << g.unk0
          << ", \"unk8\": " << g.unk8 << ", \"unk10\": " << g.unk10
          << ",\n     \"lods\": " << lods_json(g.lods)
          << ",\n     \"swim_lods\": " << lods_json(g.swim_lods)
          << ",\n     \"head\": " << js(g.head) << ", \"swim_head\": " << js(g.swim_head) << "}";
    }
    o << "\n  ],\n  \"heads\": [";
    for (std::size_t i = 0; i < heads.size(); ++i) {
        const auto& h = heads[i];
        o << (i ? "," : "") << "\n    {\"symbol\": " << js(h.symbol)
          << ", \"texture\": " << js(h.texture) << ", \"animations\": " << js(h.animations);
        for (int m = 0; m < 2; ++m) {
            o << (m ? ", \"face_attachment\": [" : ", \"hat_attachment\": [");
            for (int k = 0; k < 16; ++k) o << (k ? ", " : "") << jf(h.m[m][k]);
            o << "]";
        }
        o << ", \"unk80\": " << h.unk80;
        for (int lod = 0; lod < 2; ++lod) {
            o << ", \"skins_lod" << lod + 1 << "\": [";
            for (std::size_t k = 0; k < h.skins[lod].size(); ++k)
                o << (k ? ", " : "") << js(h.skins[lod][k]);
            o << "]";
        }
        o << "}";
    }
    o << "\n  ],\n  \"morph_meshes\": [";
    for (std::size_t i = 0; i < morphs.size(); ++i) {
        const auto& m = morphs[i];
        o << (i ? "," : "") << "\n    {\"symbol\": " << js(m.symbol)
          << ", \"vertices\": " << m.verts.size() << ", \"triangles\": " << m.indices.size() / 3
          << ", \"positions\": " << m.position_count << ", \"normals\": " << m.normal_count
          << ", \"type_flag\": " << m.type_flag << ", \"animations\": [";
        for (std::size_t k = 0; k < m.morphs.size(); ++k) {
            const auto& mo = m.morphs[k];
            o << (k ? ", " : "") << "[" << js(mo.name) << ", " << mo.times.size() << ", "
              << jf(mo.times.empty() ? 0.f : mo.times.back()) << "]";
        }
        o << "]}";
    }
    o << "\n  ],\n  \"simple_skins\": [";
    for (std::size_t i = 0; i < skins.size(); ++i) {
        const auto& k = skins[i];
        o << (i ? "," : "") << "\n    {\"symbol\": " << js(k.symbol)
          << ", \"vertices\": " << k.verts.size() << ", \"triangles\": " << k.indices.size() / 3
          << ", \"bones\": [";
        for (std::size_t b = 0; b < k.bones.size(); ++b)
            o << (b ? ", " : "") << "[" << js(k.bones[b].name) << ", " << k.bones[b].vertex_count << "]";
        o << "]}";
    }
    o << "\n  ]\n}\n";
    {
        auto path = ctx.output_dir / (stem + ".people.json");
        if (ctx.overwrite || !std::filesystem::exists(path)) {
            std::ofstream(path) << o.str();
            ++res.files_written;
        }
    }

    // ---- one .glb per mesh
    Textures textures(parser, ctx.texture_index);
    auto texture_of = [&](const std::string& mesh) {
        auto it = mesh_texture.find(lower(mesh));
        return it == mesh_texture.end() ? std::string() : it->second;
    };
    auto emit = [&](const std::string& symbol, const std::vector<ShapeVertex>& verts,
                    const std::vector<std::uint32_t>& indices, const std::string& extras,
                    gltf::Scene sc = {}, std::vector<gltf::MorphTarget> targets = {},
                    std::vector<std::string> target_names = {},
                    std::vector<std::uint16_t> joints = {}) {
        auto path = ctx.output_dir / (sanitize(symbol) + ".glb");
        if (!ctx.overwrite && std::filesystem::exists(path)) return;
        const std::string tex = texture_of(symbol);
        int img = textures.image(sc, tex);
        std::string err;
        std::string ex = "{\"texture\": " + js(tex) + (extras.empty() ? "" : ", " + extras) + "}";
        if (write_mesh_glb(path, symbol, verts, indices, img, std::move(sc), ex, err,
                           std::move(targets), std::move(target_names), std::move(joints))) {
            ++res.files_written;
            ctx.log("wrote " + path.filename().string());
        } else {
            ++res.errors;
            ctx.log(symbol + ": " + err);
        }
    };
    for (const auto& m : morphs) {
        if (m.morphs.empty()) continue;
        int morph = find_morph(m, "IdleStandard");
        if (morph < 0) morph = 0;
        std::vector<ShapeVertex> verts;
        std::string err;
        if (!morph_pose(parser, m, static_cast<std::size_t>(morph), 0, verts, err)) {
            ++res.errors;
            ctx.log(m.symbol + ": " + err);
            continue;
        }
        // Every keyframe of every morph becomes a morph target (displacement
        // from the base pose); each morph becomes a glTF animation that moves
        // weight 1 from one keyframe's target to the next (the game lerps
        // positions between keyframes the same way, docs §7.4).
        gltf::Scene sc;
        std::vector<gltf::MorphTarget> targets;
        std::vector<std::string> names;
        std::uint32_t total = 0;
        for (const auto& mo : m.morphs) total += static_cast<std::uint32_t>(mo.times.size());
        bool ok = true;
        for (std::size_t a = 0; a < m.morphs.size() && ok; ++a) {
            const auto& mo = m.morphs[a];
            gltf::Animation anim;
            anim.name = mo.name;
            gltf::Channel ch;
            ch.node = 0;
            ch.weights = true;
            ch.weight_count = total;
            for (std::size_t k = 0; k < mo.times.size(); ++k) {
                std::vector<ShapeVertex> pose;
                if (!morph_pose(parser, m, a, k, pose, err) || pose.size() != verts.size()) {
                    ok = false;
                    break;
                }
                gltf::MorphTarget t;
                t.positions.reserve(pose.size() * 3);
                t.normals.reserve(pose.size() * 3);
                for (std::size_t v = 0; v < pose.size(); ++v) {
                    t.positions.insert(t.positions.end(),
                        {pose[v].pos[0] - verts[v].pos[0], pose[v].pos[1] - verts[v].pos[1],
                         -(pose[v].pos[2] - verts[v].pos[2])});
                    t.normals.insert(t.normals.end(),
                        {pose[v].normal[0] - verts[v].normal[0], pose[v].normal[1] - verts[v].normal[1],
                         -(pose[v].normal[2] - verts[v].normal[2])});
                }
                const auto target = static_cast<std::uint32_t>(targets.size());
                targets.push_back(std::move(t));
                names.push_back(mo.name + "." + std::to_string(k));
                // glTF wants strictly increasing key times.
                float time = mo.times[k];
                if (!ch.times.empty() && time <= ch.times.back()) time = ch.times.back() + 1e-4f;
                ch.sparse_index.push_back(static_cast<std::uint32_t>(ch.times.size()) * total + target);
                ch.values.push_back(1.0f);
                ch.times.push_back(time);
            }
            anim.channels.push_back(std::move(ch));
            sc.animations.push_back(std::move(anim));
        }
        if (!ok) {
            ++res.errors;
            ctx.log(m.symbol + ": " + err);
            continue;
        }
        emit(m.symbol, verts, m.indices,
             "\"pose\": " + js(m.morphs[morph].name) + ", \"morph_targets\": " + std::to_string(total),
             std::move(sc), std::move(targets), std::move(names));
    }
    // Heads: the sal named by the phd lives in a referenced pair (Shared/Head_*).
    std::map<std::string, SalRec> sals;
    std::map<std::string, std::string> skin_sal;   // ssk (lower) → sal (lower)
    for (const auto& h : heads)
        for (const auto& lod : h.skins)
            for (const auto& k : lod)
                if (!k.empty() && !h.animations.empty()) skin_sal.emplace(lower(k), lower(h.animations));
    if (!skins.empty() && !skin_sal.empty()) sals = head_sals(parser, ctx);
    for (const auto& k : skins) {
        std::string bones = "\"bones\": [";
        for (std::size_t b = 0; b < k.bones.size(); ++b)
            bones += (b ? ", " : "") + js(k.bones[b].name);
        bones += "]";
        auto si = skin_sal.find(lower(k.symbol));
        auto sal = si == skin_sal.end() ? sals.end() : sals.find(si->second);
        if (sal == sals.end() || sal->second.anims.empty()) {
            if (si != skin_sal.end()) ctx.log(k.symbol + ": head animations " + si->second + " not found, bone space");
            emit(k.symbol, k.verts, k.indices, bones + ", \"space\": \"bone-local\"");
            continue;
        }
        int pose = -1;
        for (std::size_t a = 0; a < sal->second.anims.size(); ++a)
            if (lower(sal->second.anims[a].name) == "idlestandard") pose = static_cast<int>(a);
        if (pose < 0) pose = 0;
        gltf::Scene sc;
        std::vector<std::uint16_t> joints;
        std::string warn;
        build_head_scene(k, sal->second, pose, sc, joints, warn);
        if (!warn.empty()) ctx.log(k.symbol + ":" + warn);
        emit(k.symbol, k.verts, k.indices,
             bones + ", \"space\": \"skinned\", \"animations\": " + js(sal->second.symbol) +
             ", \"pose\": " + js(sal->second.anims[pose].name),
             std::move(sc), {}, {}, std::move(joints));
    }
    return res;
}

}  // namespace ovl
