#include "library.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>

using nlohmann::json;

namespace catalog {
namespace {

std::string text(const json& j, const char* key) {
    const auto at = j.find(key);
    return at != j.end() && at->is_string() ? at->get<std::string>() : std::string();
}
std::int64_t number(const json& j, const char* key) {
    const auto at = j.find(key);
    return at != j.end() && at->is_number() ? at->get<std::int64_t>() : 0;
}
std::string lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::int64_t most(const Entry& e, Order order) {
    std::int64_t n = 0;
    for (const auto& m : e.models) n = std::max(n, order == Order::Clips ? m.clips : m.triangles);
    return n;
}

Shot read_shot(const json& j) { return {text(j, "name"), text(j, "path"), static_cast<int>(number(j, "width")), static_cast<int>(number(j, "height"))}; }

Listed read_model(const json& j) {
    Listed m;
    m.piece = text(j, "piece"); m.name = text(j, "name"); m.label = text(j, "label");
    m.effect = text(j, "effect");
    m.glb = text(j, "glb"); m.picture = text(j, "picture"); m.key = text(j, "key");
    m.variant = text(j, "variant");
    m.slot = text(j, "slot"); m.layer = text(j, "layer"); m.set = text(j, "set"); m.words = text(j, "words");
    if (const auto wear = j.find("wear"); wear != j.end() && wear->is_object())
        for (const auto& [body, file] : wear->items()) if (file.is_string()) m.wear[body] = file.get<std::string>();
    if (const auto all = j.find("effects"); all != j.end() && all->is_array())
        for (const auto& e : *all) {
            if (!e.is_object()) continue;
            Playing p{text(e, "file"), text(e, "name"), {}, e.value("time", 0.0)};
            if (const auto at = e.find("at"); at != e.end() && at->is_array() && at->size() == 3)
                for (int i = 0; i < 3; ++i) p.at[i] = (*at)[i].is_number() ? (*at)[i].get<float>() : 0;
            if (!p.file.empty()) m.effects.push_back(std::move(p));
        }
    m.time = j.value("time", 0.0);
    m.stale = j.value("stale", false);
    m.after = j.value("after", 0.0);
    m.sketch = j.value("sketch", false);
    m.loading = j.value("loading", false);
    if (const auto s = j.find("stats"); s != j.end()) {
        m.triangles = number(*s, "triangles"); m.vertices = number(*s, "vertices"); m.objects = number(*s, "objects");
        m.materials = number(*s, "materials"); m.bones = number(*s, "bones"); m.clips = number(*s, "clips");
        m.reduced = s->value("preview_decimated", false);
        if (const auto size = s->find("size"); size != s->end() && size->is_array() && size->size() == 3)
            for (int i = 0; i < 3; ++i) m.size[i] = (*size)[i].is_number() ? (*size)[i].get<float>() : 0;
    }
    if (const auto sets = j.find("textures"); sets != j.end())
        for (const auto& s : *sets) {
            TextureSet set{text(s, "set"), {}};
            for (const auto& f : s.at("maps")) {
                set.maps.push_back({text(f, "kind"), text(f, "path"), text(f, "size")});
                m.painted |= set.maps.back().kind == "basecolor";
            }
            m.textures.push_back(std::move(set));
        }
    if (const auto steps = j.find("process"); steps != j.end())
        for (const auto& s : *steps) {
            Step step{text(s, "id"), text(s, "name"), text(s, "why"), text(s, "state"), static_cast<int>(number(s, "attempt")), s.value("start", 0.0), s.value("end", 0.0), s.value("live", false), {}, {}, s.value("share", 0.f)};
            for (const auto& p : s.at("pictures")) step.pictures.push_back(read_shot(p));
            if (const auto made = s.find("materials"); made != s.end())
                for (const auto& p : *made) step.materials.push_back({text(p, "name"), text(p, "state"), text(p, "fresh"), p.value("since", 0.0)});
            m.steps.push_back(std::move(step));
        }
    if (const auto taken = j.find("screenshots"); taken != j.end()) {
        m.staged = true;
        for (const auto& p : *taken) {
            Photograph o;
            static_cast<Shot&>(o) = read_shot(p);
            o.set = text(p, "set");
            o.own = p.value("own", false);
            o.state = text(p, "state");
            if (const auto lens = p.find("lens"); lens != p.end()) {
                o.lens = lens->get<std::array<float, 10>>();
                o.framed = true;
            }
            m.photographs.push_back(std::move(o));
        }
    }
    m.lods = j.value("lods", std::vector<std::string>{});
    for (const auto& p : j.value("paints", json::array())) m.paints.push_back({text(p, "folder"), text(p, "set")});
    if (const auto scene = j.find("scene"); scene != j.end())
        for (const auto& o : *scene) {
            m.scene.push_back({text(o, "name"), number(o, "triangles"), number(o, "vertices"), o.contains("photo") ? read_shot(o["photo"]) : Shot{}, text(o, "state"), o.value("share", 0.f), {}, text(o, "folder"), {}, text(o, "look")});
            if (const auto seen = o.find("pictures"); seen != o.end()) for (const auto& p : *seen) m.scene.back().pictures.push_back(read_shot(p));
            if (const auto looks = o.find("looks"); looks != o.end()) for (const auto& l : *looks) m.scene.back().looks.push_back({text(l, "name"), text(l, "glb"), l.value("time", 0.)});
        }
    m.unit = j.value("unit", m.unit);
    if (const auto photo = j.find("photo"); photo != j.end()) m.photo = read_shot(*photo);
    if (const auto view = j.find("view"); view != j.end()) {   // in degrees
        m.seen_from = true;
        m.yaw = view->at(0).get<float>() * 3.14159265f / 180;
        m.pitch = view->at(1).get<float>() * 3.14159265f / 180;
    }
    m.painted |= !m.scene.empty();
    return m;
}

}  // namespace

std::string list_text(const std::filesystem::path& index) {
    std::ifstream in(index, std::ios::binary);
    if (!in) throw std::runtime_error("the list has not been written yet");
    return {std::istreambuf_iterator<char>(in), {}};
}

Library read_library(const std::filesystem::path& index) { return library_of(list_text(index)); }

Library library_of(const std::string& list) {
    Library out;
    try {
        const json j = json::parse(list);
        if (j.at("format") != "uz.catalog/1") throw std::runtime_error("the list has an unknown format");
        for (const auto& e : j.at("entries")) {
            Entry entry{text(e, "id"), text(e, "name"), text(e, "family"), text(e, "group"), text(e, "section") == "scenery", e.value("time", 0.0), {}, text(e, "area")};
            if (entry.area.empty()) entry.area = kAreas[entry.scenery ? 2 : 0];
            for (const auto& m : e.at("models")) entry.models.push_back(read_model(m));
            if (!entry.models.empty()) out.entries.push_back(std::move(entry));
        }
        out.groups = j.value("groups", std::vector<std::string>{});
        out.problems = j.value("problems", std::vector<std::string>{});
    } catch (const json::exception& e) {
        throw std::runtime_error(std::string("the list cannot be read: ") + e.what());
    }
    return out;
}

std::vector<const Entry*> arrange(const Library& library, const std::string& filter, Order order, const std::string& area, const std::string& slot) {
    std::vector<std::string> words;
    std::istringstream in(lower(filter));
    for (std::string w; in >> w;) words.push_back(w);
    std::vector<const Entry*> out;
    for (const auto& e : library.entries) {
        if (!area.empty() && e.area != area) continue;
        if (!slot.empty() && std::none_of(e.models.begin(), e.models.end(), [&](const Listed& m) { return m.slot == slot; })) continue;
        std::string all = e.name + ' ' + e.family + ' ' + e.group;
        for (const auto& m : e.models) all += ' ' + m.name;
        all = lower(all);
        if (std::all_of(words.begin(), words.end(), [&](const std::string& w) { return all.find(w) != std::string::npos; })) out.push_back(&e);
    }
    const auto place = [&](const Entry* e) { return std::find(library.groups.begin(), library.groups.end(), e->group); };
    std::stable_sort(out.begin(), out.end(), [&](const Entry* a, const Entry* b) {
        if (const auto x = place(a), y = place(b); x != y) return x < y;
        if (a->scenery != b->scenery) return b->scenery;
        if (order == Order::Name) return lower(a->name) < lower(b->name);
        if (order == Order::Newest) return a->time > b->time;
        return most(*a, order) > most(*b, order);
    });
    return out;
}

Found find(const Library& library, const std::string& wanted) {
    if (wanted.empty()) {
        const auto newest = std::min_element(library.entries.begin(), library.entries.end(), [](const Entry& a, const Entry& b) {
            const bool x = a.area == kAreas[0], y = b.area == kAreas[0];
            return x != y ? x : a.time > b.time;
        });
        return newest == library.entries.end() ? Found{} : Found{&*newest, &newest->models.front()};
    }
    for (const auto& e : library.entries)
        for (const auto& id : {e.id, e.family + '/' + e.name, e.name}) {
            if (wanted == id) return {&e, &e.models.front()};
            for (const auto& m : e.models)
                if (wanted == id + '/' + m.piece || (!m.variant.empty() && wanted == id + '/' + m.variant)) return {&e, &m};
        }
    constexpr std::string_view live = "@live";
    if (wanted.ends_with(live)) {
        auto row = wanted.substr(0, wanted.size() - live.size());
        if (row.ends_with('/')) row.pop_back();
        if (!row.empty()) return find(library, row);
    }
    return {};
}

std::vector<std::string> folders_of(const Library& library) {
    std::vector<std::string> out{"Creatures", "Races", "Environments", "VFX", "Equipment"};
    for (const auto& e : library.entries)
        if (const auto top = e.id.substr(0, e.id.find('/')); !top.empty() && std::find(out.begin(), out.end(), top) == out.end()) out.push_back(top);
    return out;
}

bool same_mesh(const std::string& piece, const std::string& other) {
    return piece.substr(0, piece.find('@')) == other.substr(0, other.find('@'));
}

int current_step(const Listed& model) {
    const auto at = std::find_if(model.steps.begin(), model.steps.end(), [](const Step& s) { return !s.done(); });
    return static_cast<int>(at == model.steps.end() ? model.steps.size() : at - model.steps.begin() + 1) - 1;
}

bool being_painted(const Listed& model) {
    if (model.steps.empty() || model.glb.empty() || !model.scene.empty()) return false;   // a map shows each piece as far as it is
    const auto& now = model.steps[current_step(model)];
    return now.id == "paint" && !now.done() && now.state != "next" && now.state != "waiting";
}

bool opens_on_model(const Listed& model) { return !model.glb.empty() || !model.effect.empty() || model.steps.empty(); }

Progress progress(const Entry& entry) {
    Progress p;
    for (const auto& m : entry.models) {
        if (!m.variant.empty()) continue;   // it shares the steps of its piece
        for (const auto& s : m.steps) {
            ++p.total;
            p.done += s.done();
            if (!s.done() && !p.now) p.now = &s;
        }
    }
    return p;
}

bool finished(const Entry& entry) {
    if (!progress(entry).total) return false;
    return std::all_of(entry.models.begin(), entry.models.end(), [](const Listed& m) { return !m.variant.empty() || finished(m.steps); });
}

bool finished(const std::vector<Step>& steps) {
    const bool delivered = std::any_of(steps.begin(), steps.end(), [](const Step& s) { return s.id == "final" && s.done(); });
    return std::all_of(steps.begin(), steps.end(), [&](const Step& s) { return s.done() || (delivered && s.id == "cloth"); });
}

const char* state_title(const std::string& state) {
    return state == "done" ? "done" : state == "working" ? "in progress" : state == "review" ? "in review" : state == "redo" ? "being redone"
         : state == "late" ? "over its time" : state == "stopped" ? "stopped" : state == "next" ? "next" : "waiting";
}

std::string lasted(double seconds) {
    const auto minutes = static_cast<std::int64_t>(seconds / 60);
    if (minutes < 1) return "under 1 min";
    if (minutes < 60) return std::to_string(minutes) + " min";
    return std::to_string(minutes / 60) + " h" + (minutes % 60 ? " " + std::to_string(minutes % 60) + " min" : "");
}

std::string thousands(std::int64_t n) {
    std::string s = std::to_string(n);
    for (int i = static_cast<int>(s.size()) - 3; i > (n < 0 ? 1 : 0); i -= 3) s.insert(static_cast<std::size_t>(i), ",");
    return s;
}

std::string shortened(std::int64_t n) {
    char out[32];
    if (n < 1000) std::snprintf(out, sizeof out, "%d", static_cast<int>(n));
    else if (n < 1'000'000) std::snprintf(out, sizeof out, n < 10'000 ? "%.1fk" : "%.0fk", static_cast<double>(n) / 1e3);
    else if (n < 1'000'000'000) std::snprintf(out, sizeof out, "%.1fM", static_cast<double>(n) / 1e6);
    else std::snprintf(out, sizeof out, "%.1fB", static_cast<double>(n) / 1e9);
    return out;
}

std::string ago(double time, double now) {
    const auto minutes = static_cast<std::int64_t>((now - time) / 60);
    if (minutes < 1) return "now";
    if (minutes < 60) return std::to_string(minutes) + " min";
    if (minutes < 1440) return std::to_string(minutes / 60) + " h";
    return std::to_string(minutes / 1440) + " d";
}

const char* map_title(const std::string& kind) {
    return kind == "basecolor" ? "Base colour" : kind == "normal" ? "Normal" : kind == "orm" ? "ORM" : kind == "ao" ? "Occlusion"
         : kind == "emissive" ? "Glow" : kind == "opacity" ? "Opacity" : "Map";
}

std::filesystem::path wide(const std::string& utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

}  // namespace catalog
