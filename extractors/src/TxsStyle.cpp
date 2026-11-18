#include "ovl/extract/TxsStyle.hpp"

#include <cctype>
#include <cmath>
#include <cstring>
#include <sstream>

namespace ovl {

namespace {

const TxsStyle kStyles[] = {
#include "TxsStyleTable.inc"
};

bool iequal(const char* a, const std::string& b) {
    std::size_t n = std::strlen(a);
    if (n != b.size()) return false;
    for (std::size_t i = 0; i < n; ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

// Blinn-Phong exponent → glTF roughness, by the usual equivalence of the
// lobes: alpha_GGX^2 = 2 / (n + 2), roughness = sqrt(alpha).
float phong_roughness(float n) { return std::pow(2.0f / (n + 2.0f), 0.25f); }

// The env stages sample their map with MipFilter=None: a sharp mirror.
constexpr float kMirrorRoughness = 0.1f;
constexpr float kChromeRoughness = 0.05f;

}  // namespace

const TxsStyle* find_txs_style(const std::string& txs_symbol) {
    std::string n = txs_symbol;
    auto colon = n.rfind(':');
    if (colon != std::string::npos) n = n.substr(0, colon);
    for (const auto& s : kStyles)
        if (iequal(s.name, n)) return &s;
    return nullptr;
}

TxsTextureUse txs_texture_use(const TxsStyle* s) {
    TxsTextureUse u;
    if (!s) return u;
    if (!s->uses_texture) { u.base = false; return u; }
    // SIAlphaChrome / SIAlphaMaskChrome: colour = env map (SIChromePassAlpha
    // selects the env texel), alpha = the mesh's texture.
    if (s->env == TxsEnv::Chrome) u.alpha_only = true;
    u.alpha_mask = s->gloss_specular || s->env == TxsEnv::Gloss;
    u.emissive = s->emissive_mask;
    return u;
}

void apply_txs_style(const TxsStyle* s, bool tex_alpha, gltf::Material& m) {
    static const TxsStyle* opaque = find_txs_style("SIOpaque");
    if (!s) s = opaque;
    m.metallic = 0.0f;
    m.unlit = !s->lit;
    m.double_sided = s->two_sided;

    // Alpha: blended styles blend, alpha-tested opaque ones cut out at their
    // AlphaRef (AlphaFunc=Greater), the others ignore the texture alpha.
    m.alpha_mode = gltf::AlphaMode::Opaque;
    if (s->blend == TxsBlend::Alpha || s->blend == TxsBlend::Premultiplied) {
        if (tex_alpha || s->env == TxsEnv::Water) m.alpha_mode = gltf::AlphaMode::Blend;
    } else if (s->alpha_test && tex_alpha) {
        m.alpha_mode = gltf::AlphaMode::Mask;
        m.alpha_cutoff = static_cast<float>(s->alpha_ref + 1) / 255.0f;
    }

    // Highlights: SpecularEnable=false → no specular lobe at all; otherwise
    // the Specular colour and the exponent's roughness.
    if (s->specular > 0.0f) {
        m.specular_factor = 1.0f;
        m.specular_color = {s->specular, s->specular, s->specular};
        m.roughness = phong_roughness(s->specular_power);
    } else {
        m.specular_factor = 0.0f;
        m.roughness = 1.0f;
    }

    switch (s->env) {
    case TxsEnv::None:
        break;
    case TxsEnv::Add:
    case TxsEnv::Gloss:
        // An unfiltered reflection added on top of the lit texture: a
        // dielectric with a sharp, full-strength specular lobe.
        m.specular_factor = 1.0f;
        if (s->specular <= 0.0f) m.specular_color = {1, 1, 1};
        m.roughness = kMirrorRoughness;
        break;
    case TxsEnv::Chrome:
    case TxsEnv::ChromeModulate:
        // colour = env map × lit diffuse (× texture): a mirror metal whose
        // tint is the diffuse (white) or the texture.
        m.metallic = 1.0f;
        m.roughness = kChromeRoughness;
        m.specular_factor = -1.0f;   // metals take F0 from the base colour
        m.base_color = {1, 1, 1, m.base_color[3]};
        break;
    case TxsEnv::Glass:
        m.specular_factor = 1.0f;
        m.specular_color = {1, 1, 1};
        m.roughness = kMirrorRoughness;
        m.ior = 1.5f;
        break;
    case TxsEnv::Water:
        // SimpleWater: no diffuse term, colour = cubemap reflection +
        // highlights, alpha = Fresnel. The see-through dielectric of glTF;
        // the tint is VerySimpleWater's (the fixed-function fallback).
        m.alpha_mode = gltf::AlphaMode::Opaque;
        m.transmission = 1.0f;
        m.ior = 1.33f;
        m.roughness = kChromeRoughness;
        m.specular_factor = 1.0f;
        m.specular_color = {1, 1, 1};
        m.base_color = {0.23f, 0.38f, 0.48f, 1.0f};
        break;
    }

    if (s->emissive_mask) m.emissive = {1, 1, 1};

    if (s->depth_only) {
        // Writes depth only (it hides the water inside a boat's hull): no
        // colour ever reaches the screen.
        m.alpha_mode = gltf::AlphaMode::Blend;
        m.base_color = {0, 0, 0, 0};
        m.unlit = true;
        m.specular_factor = 0.0f;
        m.roughness = 1.0f;
    }
}

// SkySphere's "skycol" is in no OVL: the sky (decompiled FUN_1005224d6)
// loads SkySphere:shs with SkyColour:tex of the same pair, the time-of-day
// gradient, and draws one with the other.
std::string engine_bound_texture(const std::string& ftx) {
    if (iequal("skycol:ftx", ftx)) return "SkyColour:tex";
    return ftx;
}

std::string txs_style_extras(const TxsStyle* s) {
    if (!s) return "";
    std::ostringstream o;
    const char* blend = s->blend == TxsBlend::Opaque ? "opaque"
                      : s->blend == TxsBlend::Alpha ? "alpha"
                      : s->blend == TxsBlend::Premultiplied ? "premultiplied" : "depth_only";
    const char* env = s->env == TxsEnv::None ? "" : s->env == TxsEnv::Add ? "add"
                    : s->env == TxsEnv::Gloss ? "gloss" : s->env == TxsEnv::Chrome ? "chrome"
                    : s->env == TxsEnv::ChromeModulate ? "chrome_modulate"
                    : s->env == TxsEnv::Glass ? "glass" : "water";
    o << "{\"blend\":\"" << blend << "\"";
    if (s->alpha_test) o << ",\"alpha_ref\":" << s->alpha_ref;
    if (!s->lit) o << ",\"lit\":false";
    if (s->specular > 0) o << ",\"specular\":" << s->specular << ",\"specular_power\":" << s->specular_power;
    if (s->gloss_specular) o << ",\"specular_mask\":\"texture alpha\"";
    if (*env) {
        o << ",\"env\":\"" << env << "\"";
        if (*s->env_map) {
            // EnvCubemap: the theme's six faces (Sky/EnvCubemap_<theme>); the
            // others: the 2D reflection images of Main.unique.ovl.
            o << ",\"env_map\":\"" << s->env_map
              << (std::strcmp(s->env_map, "EnvCubemap") == 0 ? "PX..NZ:tex (Sky/EnvCubemap_<theme>)" : ":tex")
              << "\"";
        }
    }
    if (s->emissive_mask) o << ",\"emissive\":\"texture x texture alpha\"";
    if (s->caustics) o << ",\"caustics\":\"Water/Water Caustics00..:tex, underwater only\"";
    if (s->depth_only) o << ",\"depth_only\":true";
    o << "}";
    return o.str();
}

}  // namespace ovl
