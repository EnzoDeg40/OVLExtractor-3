// mod.toml, build, install, uninstall (rct3mod/Mod.hpp).
#include "rct3mod/Mod.hpp"

#include "Util.hpp"

#include <toml++/toml.hpp>

#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>

namespace rct3mod {

namespace {

[[noreturn]] void bad(const std::string& where, const std::string& what) {
    throw std::runtime_error("mod.toml: " + where + ": " + what);
}

std::string req_str(const toml::table& t, const char* key, const std::string& where) {
    auto v = t[key].value<std::string>();
    if (!v || v->empty()) bad(where, std::string("missing ") + key);
    return *v;
}

std::string opt_str(const toml::table& t, const char* key, const std::string& def = {}) {
    return t[key].value<std::string>().value_or(def);
}

std::optional<Crop> opt_crop(const toml::table& t, const char* key, const std::string& where) {
    auto* a = t[key].as_array();
    if (!a) return std::nullopt;
    if (a->size() != 3) bad(where, std::string(key) + " = [x, y, size]");
    Crop c;
    int* f[3] = {&c.x, &c.y, &c.size};
    for (std::size_t i = 0; i < 3; ++i) {
        auto v = (*a)[i].value<std::int64_t>();
        if (!v) bad(where, std::string(key) + " = [x, y, size] (integers)");
        *f[i] = int(*v);
    }
    return c;
}

std::vector<std::string> str_list(const toml::table& t, const char* key) {
    std::vector<std::string> out;
    if (auto* a = t[key].as_array())
        for (auto& e : *a)
            if (auto s = e.value<std::string>()) out.push_back(*s);
    return out;
}

fs::path resolve(const fs::path& dir, const std::string& f) {
    if (f.empty()) return {};
    fs::path p = fs::path(f).is_absolute() ? fs::path(f) : dir / f;
    if (!fs::exists(p)) throw std::runtime_error("mod.toml: file not found: " + p.string());
    return p;
}

fs::path record_dir(const fs::path& game_assets) { return game_assets / ".rct3mod"; }

void check_id(const std::string& id) {
    if (id.empty() || !std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '-'; }))
        throw std::runtime_error("mod id \"" + id + "\": use letters, digits, - and _ only");
}

Installed read_record(const fs::path& f) {
    Installed r;
    r.id = strip_suffix(f.filename().string(), ".files");
    std::ifstream in(f);
    for (std::string line; std::getline(in, line);)
        if (!line.empty()) r.files.emplace_back(fs::path(line));
    return r;
}

// Every file under root, relative to it.
std::vector<fs::path> files_under(const fs::path& root) {
    std::vector<fs::path> out;
    if (!fs::exists(root)) return out;
    for (auto& e : fs::recursive_directory_iterator(root))
        if (e.is_regular_file()) out.push_back(e.path().lexically_relative(root));
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace

Mod load_mod(const fs::path& dir) {
    const fs::path f = dir / "mod.toml";
    toml::table root;
    try {
        root = toml::parse_file(f.string());
    } catch (const toml::parse_error& e) {
        std::ostringstream s;
        s << f.string() << ":" << e.source().begin.line << ": " << e.description();
        throw std::runtime_error(s.str());
    }
    Mod m;
    m.dir = dir;
    auto* mt = root["mod"].as_table();
    if (!mt) bad("[mod]", "missing");
    m.id = req_str(*mt, "id", "[mod]");
    check_id(m.id);
    m.name = opt_str(*mt, "name", m.id);
    m.version = opt_str(*mt, "version", "0.0.0");
    m.author = opt_str(*mt, "author");

    if (auto* a = root["path"].as_array())
        for (std::size_t i = 0; i < a->size(); ++i) {
            auto* t = (*a)[i].as_table();
            const std::string where = "[[path]] #" + std::to_string(i + 1);
            if (!t) bad(where, "not a table");
            PathType p;
            p.name = req_str(*t, "name", where);
            p.title = opt_str(*t, "title", p.name);
            p.base = opt_str(*t, "base", p.base);
            p.texture = resolve(dir, req_str(*t, "texture", where));
            p.crop = opt_crop(*t, "crop", where);
            p.icon = resolve(dir, opt_str(*t, "icon"));
            p.icon_crop = opt_crop(*t, "icon_crop", where);
            m.paths.push_back(std::move(p));
        }
    if (auto* a = root["scenery"].as_array())
        for (std::size_t i = 0; i < a->size(); ++i) {
            auto* t = (*a)[i].as_table();
            const std::string where = "[[scenery]] #" + std::to_string(i + 1);
            if (!t) bad(where, "not a table");
            SceneryItem s;
            s.name = req_str(*t, "name", where);
            s.title = opt_str(*t, "title", s.name);
            s.visual = req_str(*t, "visual", where);
            s.svd = req_str(*t, "svd", where);
            s.style = req_str(*t, "style", where);
            s.sid = req_str(*t, "sid", where);
            s.folder = opt_str(*t, "folder", "Style/Custom/" + m.id + "/" + s.name);
            s.theme = int((*t)["theme"].value<std::int64_t>().value_or(0));
            if (auto* tint = (*t)["tint"].as_array()) {
                if (tint->size() != 3) bad(where, "tint = [r, g, b]");
                std::array<float, 3> c{};
                for (std::size_t k = 0; k < 3; ++k) c[k] = float((*tint)[k].value<double>().value_or(0));
                s.tint = c;
            }
            if (auto c = (*t)["cost"].value<std::int64_t>()) s.cost = int(*c);
            s.meshes = resolve(dir, opt_str(*t, "meshes"));
            s.texture = resolve(dir, opt_str(*t, "texture"));
            if (s.meshes.empty() != s.texture.empty()) bad(where, "meshes and texture go together");
            s.icon = resolve(dir, opt_str(*t, "icon"));
            if (auto c = (*t)["addon"].value<std::int64_t>()) s.addon = int(*c);
            m.scenery.push_back(std::move(s));
        }
    if (auto* a = root["ride"].as_array())
        for (std::size_t i = 0; i < a->size(); ++i) {
            auto* t = (*a)[i].as_table();
            const std::string where = "[[ride]] #" + std::to_string(i + 1);
            if (!t) bad(where, "not a table");
            TrackedRide r;
            r.name = req_str(*t, "name", where);
            r.title = opt_str(*t, "title", r.name);
            r.description = opt_str(*t, "description");
            r.base = req_str(*t, "base", where);
            r.trr = opt_str(*t, "trr");
            r.folder = opt_str(*t, "folder");
            r.icon = opt_str(*t, "icon");
            r.icon_image = resolve(dir, opt_str(*t, "icon_image"));
            if (!r.icon.empty() && !r.icon_image.empty()) bad(where, "icon (a gsi name) or icon_image (a picture), not both");
            if (auto c = (*t)["addon"].value<std::int64_t>()) r.addon = int(*c);
            if (auto c = (*t)["cost"].value<std::int64_t>()) r.cost = int(*c);
            r.trains = str_list(*t, "trains");
            r.track = opt_str(*t, "track");
            r.platform = opt_str(*t, "platform");
            m.rides.push_back(std::move(r));
        }
    if (auto* a = root["train"].as_array())
        for (std::size_t i = 0; i < a->size(); ++i) {
            auto* t = (*a)[i].as_table();
            const std::string where = "[[train]] #" + std::to_string(i + 1);
            if (!t) bad(where, "not a table");
            TrainCar c;
            c.name = req_str(*t, "name", where);
            c.title = opt_str(*t, "title");
            c.base = req_str(*t, "base", where);
            c.rit = opt_str(*t, "rit");
            c.mesh = resolve(dir, req_str(*t, "mesh", where));
            c.texture = resolve(dir, req_str(*t, "texture", where));
            c.ftx = req_str(*t, "ftx", where);
            c.ftx_aliases = str_list(*t, "ftx_aliases");
            c.body = str_list(*t, "body");
            c.hide = str_list(*t, "hide");
            c.bone = opt_str(*t, "bone");
            c.name_text = opt_str(*t, "name_text");
            if (auto l = (*t)["lower"].value<double>()) c.lower = *l;
            c.lower_bones = str_list(*t, "lower_bones");
            c.platform = opt_str(*t, "platform");
            c.folder = opt_str(*t, "folder");
            if (c.body.empty()) bad(where, "body = [bsh names]");
            m.trains.push_back(std::move(c));
        }
    if (auto* a = root["trackset"].as_array())
        for (std::size_t i = 0; i < a->size(); ++i) {
            auto* t = (*a)[i].as_table();
            const std::string where = "[[trackset]] #" + std::to_string(i + 1);
            if (!t) bad(where, "not a table");
            TrackSet ts;
            ts.name = req_str(*t, "name", where);
            ts.base = req_str(*t, "base", where);
            ts.pieces = opt_str(*t, "pieces");
            ts.supports = opt_str(*t, "supports");
            if (auto* dc = (*t)["drop_columns"].as_table())
                for (auto& [k, val] : *dc)
                    if (auto* arr = val.as_array())
                        for (auto& x : *arr)
                            if (auto n = x.value<std::int64_t>()) ts.drop_columns[std::string(k.str())].push_back(int(*n));
            if (auto me = opt_str(*t, "meshes"); !me.empty()) ts.meshes = resolve(dir, me);
            ts.mesh_ftx = str_list(*t, "mesh_ftx");
            ts.hide = str_list(*t, "hide");
            if (!ts.meshes.empty() && ts.mesh_ftx.empty()) bad(where, "meshes needs mesh_ftx = [ftx names]");
            if (auto* tx = (*t)["textures"].as_table())
                for (auto& [k, val] : *tx)
                    if (auto s = val.value<std::string>()) ts.textures[std::string(k.str())] = resolve(dir, *s);
            m.tracksets.push_back(std::move(ts));
        }
    if (auto* a = root["supportset"].as_array())
        for (std::size_t i = 0; i < a->size(); ++i) {
            auto* t = (*a)[i].as_table();
            const std::string where = "[[supportset]] #" + std::to_string(i + 1);
            if (!t) bad(where, "not a table");
            SupportSet p;
            p.name = req_str(*t, "name", where);
            if (auto b = opt_str(*t, "base"); !b.empty()) p.base = b;
            if (auto b = opt_str(*t, "registry"); !b.empty()) p.registry = b;
            p.texture_pair = req_str(*t, "texture_pair", where);
            if (auto* tx = (*t)["textures"].as_table())
                for (auto& [k, val] : *tx)
                    if (auto s = val.value<std::string>()) p.textures[std::string(k.str())] = resolve(dir, *s);
            if (auto me = opt_str(*t, "meshes"); !me.empty()) p.meshes = resolve(dir, me);
            p.mesh_ftx = str_list(*t, "mesh_ftx");
            m.supportsets.push_back(std::move(p));
        }
    if (auto* a = root["platform"].as_array())
        for (std::size_t i = 0; i < a->size(); ++i) {
            auto* t = (*a)[i].as_table();
            const std::string where = "[[platform]] #" + std::to_string(i + 1);
            if (!t) bad(where, "not a table");
            Platform p;
            p.name = req_str(*t, "name", where);
            p.base = req_str(*t, "base", where);
            if (auto* tx = (*t)["textures"].as_table())
                for (auto& [k, val] : *tx)
                    if (auto s = val.value<std::string>()) p.textures[std::string(k.str())] = resolve(dir, *s);
            if (auto me = opt_str(*t, "meshes"); !me.empty()) p.meshes = resolve(dir, me);
            p.mesh_ftx = str_list(*t, "mesh_ftx");
            p.hide = str_list(*t, "hide");
            if (!p.meshes.empty() && p.mesh_ftx.empty()) bad(where, "meshes needs mesh_ftx = [ftx names]");
            m.platforms.push_back(std::move(p));
        }
    if (auto* a = root["design"].as_array())
        for (std::size_t i = 0; i < a->size(); ++i) {
            auto* t = (*a)[i].as_table();
            const std::string where = "[[design]] #" + std::to_string(i + 1);
            if (!t) bad(where, "not a table");
            Design d;
            d.base = req_str(*t, "base", where);
            d.from_ride = req_str(*t, "from_ride", where);
            d.ride = req_str(*t, "ride", where);
            d.title = req_str(*t, "title", where);
            d.from_track = opt_str(*t, "from_track");
            d.track = opt_str(*t, "track");
            m.designs.push_back(std::move(d));
        }
    if (auto* t = root["pack"].as_table()) {
        ContentPack p;
        p.index = int((*t)["index"].value<std::int64_t>().value_or(-1));
        p.title = opt_str(*t, "title", m.name);
        p.logo = resolve(dir, opt_str(*t, "logo"));
        p.badge = resolve(dir, opt_str(*t, "badge"));
        p.menu_badge = resolve(dir, opt_str(*t, "menu_badge"));
        if (p.index < 2) bad("[pack]", "index must be 2 or more (0 and 1 are Soaked! and Wild!)");
        m.pack = p;
    }
    if (m.paths.empty() && m.scenery.empty() && m.rides.empty() && m.trains.empty() && m.designs.empty() && m.tracksets.empty() && m.platforms.empty() && m.supportsets.empty() && !m.pack)
        bad("", "no [[path]], [[scenery]], [[ride]] or [pack]");

    // Names must not collide inside the mod (one Style pair per folder).
    std::set<std::string> names;
    std::set<fs::path> folders;
    for (auto& p : m.paths)
        if (!names.insert("path:" + p.name).second) bad("[[path]]", "two path types named " + p.name);
    for (auto& s : m.scenery) {
        if (!names.insert("scenery:" + s.name).second) bad("[[scenery]]", "two items named " + s.name);
        if (!folders.insert(s.folder).second) bad("[[scenery]]", "one item per folder: " + s.folder.generic_string());
    }
    for (auto& r : m.rides)
        if (!names.insert("ride:" + r.name).second) bad("[[ride]]", "two rides named " + r.name);
    return m;
}

void new_mod(const fs::path& dir, const std::string& id) {
    check_id(id);
    const fs::path f = dir / "mod.toml";
    if (fs::exists(f)) throw std::runtime_error(f.string() + " exists");
    fs::create_directories(dir);
    std::string name;
    for (char c : id)
        if (std::isalnum(static_cast<unsigned char>(c))) name += c;
    if (name.empty()) name = "MyPath";
    name[0] = char(std::toupper(static_cast<unsigned char>(name[0])));
    std::ofstream o(f);
    o << "# RCT3 mod: build with `rct3mod build .`, install with `rct3mod install .`\n"
         "[mod]\n"
         "id = \"" << id << "\"\n"
         "name = \"" << name << "\"\n"
         "version = \"1.0.0\"\n"
         "author = \"\"\n"
         "\n"
         "# A path type, copied from a game one (a folder of Assets/Path/), with\n"
         "# your picture on the ground and as its menu icon.\n"
         "[[path]]\n"
         "name = \"" << name << "\"       # letters, digits, _ (used in file and symbol names)\n"
         "title = \"" << name << "\"      # shown in the game\n"
         "base = \"Asphalt\"\n"
         "texture = \"texture.png\"   # TGA, PNG, JPEG or BMP, put it beside mod.toml\n"
         "# crop = [x, y, size]      # square part of the picture (default: centred)\n"
         "# icon = \"icon.png\"        # default: texture\n"
         "# icon_crop = [x, y, size]\n"
         "\n"
         "# A scenery item, copied from a game one:\n"
         "# [[scenery]]\n"
         "# name = \"MyBench\"\n"
         "# title = \"My bench\"\n"
         "# visual = \"Style/Themed/Vanilla/Bench/Bench.common.ovl\"   # pair with the svd\n"
         "# svd = \"Bench\"\n"
         "# style = \"Style/Themed/Vanilla/Style.common.ovl\"          # pair with the sid\n"
         "# sid = \"Bench\"\n"
         "# theme = 0                 # 0 Vanilla, 1 Wild West, 2 Spooky, 3 Space, ...\n"
         "# tint = [255, 120, 40]\n"
         "# cost = 50\n";
}

std::vector<fs::path> build_mod(const Mod& m, const fs::path& game_assets, const fs::path& out_assets,
                                const fs::path& preview) {
    if (!fs::is_directory(game_assets / "Path")) throw std::runtime_error(game_assets.string() + " is not the game's Assets folder");
    fs::remove_all(out_assets);
    fs::create_directories(out_assets);
    if (!preview.empty()) fs::create_directories(preview);
    for (auto& p : m.paths) build_path_type(p, game_assets, out_assets, preview);
    for (auto& s : m.scenery) build_scenery_item(s, game_assets, out_assets);
    for (auto t : m.trains) {
        for (auto& p : m.platforms)
            if (!t.platform.empty() && p.name == t.platform) t.platform_from = p.base.filename().string();
        if (!t.platform.empty() && t.platform_from.empty())
            throw std::runtime_error("train " + t.name + ": no [[platform]] named " + t.platform);
        build_train(t, game_assets, out_assets);
    }
    for (auto& s : m.supportsets) build_supportset(s, game_assets, out_assets);
    for (auto ts : m.tracksets) {
        if (!ts.supports.empty()) {
            const SupportSet* ss = nullptr;
            for (auto& s : m.supportsets)
                if (s.name == ts.supports) ss = &s;
            if (!ss) throw std::runtime_error("track set " + ts.name + ": no [[supportset]] named " + ts.supports);
            ts.supports_from = ss->base.filename().string();
            // Its sid pair (Supports/<name>/<name>Supports) is not loaded by the track set: the game only
            // files support sids of overlays added to its SIDDatabase (rct3_minecraft patch, FUN_100aa0f9c).
        }
        build_trackset(ts, game_assets, out_assets);
    }
    for (auto& p : m.platforms) build_platform(p, game_assets, out_assets);
    for (auto r : m.rides) {
        for (auto& ts : m.tracksets)
            if (!r.track.empty() && ts.name == r.track) {
                r.track_from = ts.base.filename().string();
                r.track_pieces = ts.pieces;
            }
        for (auto& p : m.platforms)
            if (!r.platform.empty() && p.name == r.platform) r.platform_from = p.base.filename().string();
        if (!r.platform.empty() && r.platform_from.empty())
            throw std::runtime_error("ride " + r.name + ": no [[platform]] named " + r.platform);
        build_tracked_ride(r, game_assets, out_assets);
    }
    for (auto& d : m.designs) build_design(d, game_assets, out_assets);
    if (m.pack) {
        build_content_pack(*m.pack, out_assets);
        build_pack_art(*m.pack, game_assets, out_assets);
    }
    return files_under(out_assets);
}

std::vector<Installed> installed_mods(const fs::path& game_assets) {
    std::vector<Installed> out;
    const fs::path d = record_dir(game_assets);
    if (!fs::is_directory(d)) return out;
    for (auto& e : fs::directory_iterator(d))
        if (ends_with(e.path().filename().string(), ".files")) out.push_back(read_record(e.path()));
    std::sort(out.begin(), out.end(), [](const Installed& a, const Installed& b) { return a.id < b.id; });
    return out;
}

Installed install_mod(const Mod& m, const fs::path& game_assets) {
    const fs::path staged = m.dir / "build" / "Assets";
    auto files = build_mod(m, game_assets, staged);

    // Who owns what: a file may be replaced only if this mod installed it.
    std::map<fs::path, std::string> owner;
    for (auto& r : installed_mods(game_assets))
        for (auto& f : r.files) owner[f] = r.id;
    for (auto& f : files) {
        auto it = owner.find(f);
        if (it != owner.end() && it->second != m.id)
            throw std::runtime_error(f.generic_string() + " belongs to mod " + it->second);
        if (it == owner.end() && fs::exists(game_assets / f))
            throw std::runtime_error(f.generic_string() + " already exists in the game (not installed by rct3mod)");
    }
    // Drop the previous version first (it may have had other files).
    for (auto& r : installed_mods(game_assets))
        if (r.id == m.id) uninstall_mod(m.id, game_assets);

    for (auto& f : files) {
        fs::create_directories((game_assets / f).parent_path());
        fs::copy_file(staged / f, game_assets / f, fs::copy_options::overwrite_existing);
    }
    fs::create_directories(record_dir(game_assets));
    std::ofstream o(record_dir(game_assets) / (m.id + ".files"));
    for (auto& f : files) o << f.generic_string() << "\n";
    return {m.id, files};
}

Installed uninstall_mod(const std::string& id, const fs::path& game_assets) {
    check_id(id);
    const fs::path rec = record_dir(game_assets) / (id + ".files");
    if (!fs::exists(rec)) throw std::runtime_error("mod " + id + " is not installed");
    Installed r = read_record(rec);
    std::set<fs::path> dirs;
    for (auto& f : r.files) {
        if (f.is_absolute() || f.lexically_normal().generic_string().rfind("..", 0) == 0) continue;  // never outside Assets
        fs::remove(game_assets / f);
        for (fs::path d = f.parent_path(); !d.empty(); d = d.parent_path()) dirs.insert(d);
    }
    // Folders left empty, deepest first.
    std::vector<fs::path> ds(dirs.begin(), dirs.end());
    std::sort(ds.begin(), ds.end(), [](const fs::path& a, const fs::path& b) {
        return std::distance(a.begin(), a.end()) > std::distance(b.begin(), b.end());
    });
    for (auto& d : ds)
        if (fs::is_directory(game_assets / d) && fs::is_empty(game_assets / d)) fs::remove(game_assets / d);
    fs::remove(rec);
    if (fs::is_empty(record_dir(game_assets))) fs::remove(record_dir(game_assets));
    return r;
}

}  // namespace rct3mod
