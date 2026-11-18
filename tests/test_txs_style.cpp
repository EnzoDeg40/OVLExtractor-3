#include "ovl/extract/GltfWriter.hpp"
#include "ovl/extract/TxsStyle.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace ovl;
using Catch::Matchers::WithinAbs;

TEST_CASE("txs styles come from rct3.dgf", "[txs]") {
    const TxsStyle* low = find_txs_style("SIAlphaMaskLow:txs");
    REQUIRE(low);
    CHECK(low->blend == TxsBlend::Opaque);      // One / Zero: a cutout, not a blend
    CHECK(low->alpha_test);
    CHECK(low->alpha_ref == 0x64);               // AlphaRefSILow
    CHECK(find_txs_style("sialphamask")->alpha_ref == 0xD0);   // AlphaRefSI, case-insensitive
    CHECK(find_txs_style("SIAlpha")->blend == TxsBlend::Alpha);
    CHECK_FALSE(find_txs_style("SIOpaqueUnlit")->lit);
    CHECK(find_txs_style("SIOpaqueSpecular50")->specular == 0.55f);
    CHECK(find_txs_style("SIOpaqueGlossSpecular100")->gloss_specular);
    CHECK(find_txs_style("SIOpaqueSpecular50Reflection")->env == TxsEnv::Add);
    CHECK(find_txs_style("SIFillZ")->depth_only);
    CHECK(find_txs_style("SIOpaqueCaustics")->caustics);
    CHECK(find_txs_style("SIEmissiveMask")->emissive_mask);
    CHECK(find_txs_style("SIOpaqueDS")->two_sided);
    for (const char* placeholder : {"SIOpaqueChrome", "SIWater", "SIFillZ"})
        CHECK_FALSE(find_txs_style(placeholder)->uses_texture);
    CHECK(find_txs_style("BillboardStandard")->alpha_ref == 0x80);
    CHECK(find_txs_style("NoSuchStyle:txs") == nullptr);
}

TEST_CASE("txs styles map onto glTF materials", "[txs][gltf]") {
    gltf::Material chrome;
    apply_txs_style(find_txs_style("SIOpaqueChrome"), false, chrome);
    CHECK(chrome.metallic == 1.0f);
    CHECK(chrome.roughness < 0.1f);
    CHECK_FALSE(txs_texture_use(find_txs_style("SIOpaqueChrome")).base);

    gltf::Material plain;
    apply_txs_style(find_txs_style("SIOpaque"), true, plain);
    CHECK(plain.alpha_mode == gltf::AlphaMode::Opaque);   // texture alpha ignored
    CHECK(plain.specular_factor == 0.0f);                 // SpecularEnable=false

    gltf::Material spec;
    apply_txs_style(find_txs_style("SIOpaqueSpecular100"), false, spec);
    CHECK_THAT(spec.roughness, WithinAbs(0.549, 0.01));   // Blinn-Phong 20

    gltf::Material cut;
    apply_txs_style(find_txs_style("SIAlphaMask"), true, cut);
    CHECK(cut.alpha_mode == gltf::AlphaMode::Mask);
    CHECK_THAT(cut.alpha_cutoff, WithinAbs(209.0 / 255, 1e-4));
    gltf::Material cut_no_alpha;
    apply_txs_style(find_txs_style("SIAlphaMask"), false, cut_no_alpha);
    CHECK(cut_no_alpha.alpha_mode == gltf::AlphaMode::Opaque);

    gltf::Material unlit;
    apply_txs_style(find_txs_style("SIAlphaUnlit"), true, unlit);
    CHECK(unlit.unlit);
    CHECK(unlit.alpha_mode == gltf::AlphaMode::Blend);

    gltf::Material fillz;
    apply_txs_style(find_txs_style("SIFillZ"), false, fillz);
    CHECK(fillz.base_color[3] == 0.0f);

    gltf::Material water;
    apply_txs_style(find_txs_style("SIWater"), false, water);
    CHECK(water.transmission == 1.0f);
    CHECK(water.ior == 1.33f);

    CHECK(txs_texture_use(find_txs_style("SIOpaqueGlossSpecular50")).alpha_mask);
    CHECK(txs_texture_use(find_txs_style("SIEmissiveMask")).emissive);
    CHECK(txs_texture_use(find_txs_style("SIAlphaMaskChrome")).alpha_only);
}

TEST_CASE("write_glb writes the material extensions it uses", "[txs][gltf]") {
    gltf::Scene sc;
    sc.name = "m";
    gltf::Material m;
    apply_txs_style(find_txs_style("SIWater"), false, m);
    gltf::Material u;
    apply_txs_style(find_txs_style("SIOpaqueUnlit"), false, u);
    sc.materials = {m, u};
    gltf::Mesh me;
    gltf::Primitive p;
    p.positions = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    p.indices = {0, 1, 2};
    p.material = 0;
    me.primitives.push_back(p);
    sc.meshes.push_back(me);
    gltf::Node n;
    n.mesh = 0;
    sc.nodes.push_back(n);
    auto path = std::filesystem::temp_directory_path() / "ovl_test_txs.glb";
    std::string err;
    REQUIRE(gltf::write_glb(path, sc, err));
    std::ifstream f(path, std::ios::binary);
    std::string b((std::istreambuf_iterator<char>(f)), {});
    std::filesystem::remove(path);
    CHECK(b.find("\"extensionsUsed\":[\"KHR_materials_ior\",\"KHR_materials_specular\","
                 "\"KHR_materials_transmission\",\"KHR_materials_unlit\"]") != std::string::npos);
    CHECK(b.find("\"KHR_materials_transmission\":{\"transmissionFactor\":1}") != std::string::npos);
    CHECK(b.find("\"KHR_materials_unlit\":{}") != std::string::npos);
}
