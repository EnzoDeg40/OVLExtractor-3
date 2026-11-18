#pragma once

#include "ovl/extract/GltfWriter.hpp"

#include <string>

namespace ovl {

// RCT3's `txs` texture styles (SIOpaque, SIAlphaMaskLow, SIOpaqueChrome…), as
// the game defines them in Assets/rct3.dgf (docs/RCT3_OVL_FORMAT.md §12). The
// table is generated from that file by scripts/txs_table.py; each row is the
// first pass of the variant a scenery item uses (no `_alpha` parameter).

enum class TxsBlend {
    Opaque,         // SrcBlend=One DestBlend=Zero (texture alpha is not opacity)
    Alpha,          // SrcAlpha / InvSrcAlpha: a blended surface
    Premultiplied,  // One / InvSrcAlpha: SIGlass (colour added, alpha darkens behind)
    DepthOnly,      // Zero / One: writes depth, never colour (SIFillZ)
};

enum class TxsEnv {
    None,
    Add,             // SIReflection: env map added on top (ShinyEnvMap)
    Gloss,           // SIGlossReflection: env map × texture alpha, added
    Chrome,          // SIChrome: env map × lighting replaces the texture colour
    ChromeModulate,  // env map × texture
    Glass,           // ShapeGlass: env map added, alpha from the texture
    Water,           // SimpleWater: theme cubemap × EnvCubemapColour, Fresnel alpha
};

struct TxsStyle {
    const char* name;
    TxsBlend    blend;
    bool        alpha_test;      // AlphaFunc=Greater
    unsigned    alpha_ref;       // 0..255
    bool        lit;             // Lighting
    float       specular;        // Specular colour (grey) when SpecularEnable, else 0
    float       specular_power;  // Blinn-Phong exponent
    bool        gloss_specular;  // specular × texture alpha (SIGlossSpecular)
    TxsEnv      env;
    const char* env_map;         // texture the env stage samples ("EnvMapShiny"…), "" = none
    bool        uses_texture;    // false: the mesh's ftx is a placeholder the style never reads
    bool        emissive_mask;   // + texture × texture alpha after lighting
    bool        caustics;        // + animated CausticsBitmap pass (underwater light)
    bool        depth_only;
    bool        two_sided;       // the style's default CullMode is none (*DS)
};

// The style a `txs` symbol names ("SIOpaque:txs", case-insensitive), or
// nullptr for one that is not in rct3.dgf.
const TxsStyle* find_txs_style(const std::string& txs_symbol);

// What a material needs from its texture for this style.
struct TxsTextureUse {
    bool base = true;        // baseColorTexture (rgb, + alpha when the alpha mode uses it)
    bool alpha_only = false; // the style keeps only the texture alpha (Chrome with a mask)
    bool alpha_mask = false; // the alpha channel masks specular / reflection / emission
    bool emissive = false;   // emissiveTexture = rgb × alpha
};
TxsTextureUse txs_texture_use(const TxsStyle* s);

// Fill the glTF side of `m` (alpha mode, cutoff, metallic / roughness,
// KHR_materials_specular / ior / unlit / transmission, emissive factor,
// double-sidedness) for style `s` (nullptr = SIOpaque). `tex_alpha`: the
// texture has an alpha plane. Images are the caller's: it sets m.image /
// m.specular_image / m.emissive_image from txs_texture_use().
void apply_txs_style(const TxsStyle* s, bool tex_alpha, gltf::Material& m);

// The texture the engine binds by code in place of the one a mesh names
// ("Skycol:ftx" → "SkyColour:tex"), or `ftx` itself.
std::string engine_bound_texture(const std::string& ftx);

// A JSON object describing the style for a material's extras ("" for none).
std::string txs_style_extras(const TxsStyle* s);

}  // namespace ovl
