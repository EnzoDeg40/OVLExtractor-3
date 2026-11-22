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

#include <cstdio>
#include <map>
#include <stdexcept>

namespace rct3mod {

using namespace ovl;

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
    if (r.addon && !sw)
        throw std::runtime_error("ride " + nn + ": addon needs a Soaked/Wild-layout base (" + r.base.string() +
                                 " is Vanilla: no addon_pack field)");

    std::map<std::string, std::string> renamed{{trr->name, nn + ":trr"}};
    if (auto s = v.symref(attr + 4)) renamed[*s] = nn + "_Name:txt";
    if (auto s = v.symref(attr + 8)) renamed[*s] = nn + "_Description:txt";
    if (!r.icon.empty())
        if (auto s = v.symref(attr + 12)) renamed[*s] = r.icon + ":gsi";

    struct Patch {
        std::uint32_t addr, value;
    };
    std::vector<Patch> patches;
    if (r.addon) patches.push_back({attr + 0x38, std::uint32_t(*r.addon)});
    if (r.cost) patches.push_back({attr + 0x10, std::uint32_t(*r.cost)});

    CloneHooks h;
    h.rename = [&](const std::string& s) {
        auto it = renamed.find(s);
        return it == renamed.end() ? s : it->second;
    };
    h.rename_reference = [](const std::string& s) { return s; };
    h.patch_block = [&](std::uint32_t start, Bytes& data) {
        for (auto& p : patches)
            if (p.addr >= start && p.addr + 4 <= start + data.size())
                for (int k = 0; k < 4; ++k) data[p.addr - start + std::uint32_t(k)] = std::uint8_t(p.value >> (8 * k));
    };
    OvlBuilder ob = clone_pair(im, h);
    add_texts(ob, {{nn + "_Name", utf16(r.title)}, {nn + "_Description", utf16(r.description.empty() ? r.title : r.description)}});

    const fs::path folder = r.folder.empty() ? r.base.parent_path().parent_path() / nn : r.folder;
    if (folder.parent_path() != r.base.parent_path().parent_path())
        throw std::runtime_error("ride " + nn + ": folder must sit beside the base's (the trr finds its track set by ../ path)");
    fs::create_directories(out_assets / folder);
    auto out = ob.build();
    write_image_file(out[0], out_assets / folder / (nn + ".common.ovl"));
    write_image_file(out[1], out_assets / folder / (nn + ".unique.ovl"));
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
