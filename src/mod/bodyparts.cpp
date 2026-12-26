#include "mod/bodyparts.hpp"

#include <windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "imgui.h"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/probe.hpp"
#include "mod/puppet.hpp"

namespace ds2coop::bodyparts {
namespace {

template <class T>
T Rd(const void* p, std::size_t off) {
    T v{};
    if (p) game::ReadMemory(static_cast<const char*>(p) + off, &v, sizeof(v));
    return v;
}

constexpr const char* kSlot[19] = {"Backpack", "OdradekArm", "BBPod", "BB", "Canteen", "Shoes", "SpareShoes",
    "RingTerminal", "FakeHolo", "DollMan", "AmmoLoader", "Cap", "Glasses", "Glove", "BoomerangHolder", "HandgunHolster",
    "Harmonica", "WeaponProhibitedRing", "HoodBalloon"};

// One line of the list: a whole entity (controller null) or one mesh switch inside it (docs/re/hair-and-hidden-parts.md:
// entity+0xD8 art parts -> +0x58 controllers, 0x30 each; +0x28 the mesh, -1 none; +0x2C asked on).
struct Row {
    void* entity = nullptr;
    char* controller = nullptr;
    int parent = -1;  // the entity's row, for a mesh
    std::string key, label;
    bool hidden = false;
    bool gone = false;  // its entity was deleted since the list was made: never touched again
};

// Game thread's own list, and what the menu sees (a copy, under g_lock).
std::vector<Row> g_rows;
void* g_me = nullptr;
ULONGLONG g_kept_ms = 0;

std::mutex g_lock;
struct View {
    std::string key, label;
    int parent = -1;
    bool hidden = false;
    int pieces = 0;  // an entity's mesh rows
};
std::vector<View> g_view;
std::vector<std::pair<int, bool>> g_asked;  // (row, hide) from the menu
bool g_refresh = true;
std::map<std::string, std::array<char, 64>> g_names;
std::map<std::string, std::string> g_name_labels;  // key -> the line's text when it was named (to find it again)
bool g_names_read = false;

// A line's text without its key: for entities the " | <key8>" at the end, for pieces the parent's text is not in it.
std::string Unkeyed(const std::string& label) {
    const std::size_t bar = label.rfind(" | ");
    return bar == std::string::npos || label.size() - bar != 11 ? label : label.substr(0, bar);
}

std::wstring NamesFile() {
    wchar_t exe[MAX_PATH] = {};
    const std::wstring path(exe, GetModuleFileNameW(nullptr, exe, MAX_PATH));
    return path.substr(0, path.find_last_of(L"\\/") + 1) + L"ds2coop-parts-names.txt";
}

void ReadNames() {  // g_lock held
    g_names_read = true;
    std::ifstream f(NamesFile());
    for (std::string line; std::getline(f, line);) {
        const std::size_t tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const std::size_t tab2 = line.find('\t', tab + 1);
        std::array<char, 64> b{};
        std::snprintf(b.data(), b.size(), "%s", line.substr(tab + 1, tab2 == std::string::npos ? std::string::npos : tab2 - tab - 1).c_str());
        g_names[line.substr(0, tab)] = b;
        if (tab2 != std::string::npos) g_name_labels[line.substr(0, tab)] = line.substr(tab2 + 1);
    }
}

void SaveNames() {  // g_lock held
    std::ofstream f(NamesFile(), std::ios::trunc);
    for (const auto& [k, v] : g_names)
        if (v[0]) f << k << '\t' << v.data() << '\t' << g_name_labels[k] << '\n';
}

// The part's resource GUID: entity+0x68 -> [0] -> +0x20 the resource (puppet PartResource), its GUID at +0x10. (The first
// build read +0x68 as the resource itself: keys from heap bytes, not the same next run.)
std::string GuidOf(void* e) {
    std::uint8_t g[16] = {};
    void* node = Rd<void*>(e, 0x68);
    if (void* res = Rd<void*>(Rd<void*>(node, 0), 0x20)) game::ReadMemory(static_cast<char*>(res) + 0x10, g, 16);
    char b[40];
    for (int i = 0; i < 16; ++i) std::snprintf(b + 2 * i, 3, "%02X", g[i]);
    return b;
}

// The DS components of an entity past the common ones, short names, comma separated.
std::string Components(void* e) {
    std::string out;
    const std::string sig = game::PartSignature(e);
    for (std::size_t a = sig.find('|'); a != std::string::npos && out.size() < 120;) {
        const std::size_t z = sig.find('|', a + 1);
        std::string c = sig.substr(a + 1, (z == std::string::npos ? sig.size() : z) - a - 1);
        a = z;
        if (c.rfind(".?AV", 0) == 0) c = c.substr(4);
        if (c.size() > 2 && c.ends_with("@@")) c.resize(c.size() - 2);
        if (c.rfind("DS", 0) == 0 && c.find("MeshAlpha") == std::string::npos && c.find("Corrosion") == std::string::npos &&
            c.find("SimpleAnimation") == std::string::npos)
            out += (out.empty() ? "" : ", ") + c.substr(2);
    }
    return out;
}

// The game deletes and remakes parts (weapons above all), and a row keeps the pointer: 2026-12-22 01:28:51, hiding a deleted
// weapon faulted inside entity_set_hidden (docs/re/past-mistakes.md). A row is good while its entity is still you or under
// you with the same resource, and a mesh switch still in that entity's array.
void MarkGone(void* me) {
    std::vector<void*> ents{me};
    puppet::ChildEntities(me, ents);
    for (Row& r : g_rows) {
        if (r.gone) continue;
        bool good = std::find(ents.begin(), ents.end(), r.entity) != ents.end() && r.key.compare(0, 32, GuidOf(r.entity)) == 0;
        if (good && r.controller) {
            void* art = Rd<void*>(r.entity, 0xD8);
            void* res = art ? Rd<void*>(art, 0x30) : nullptr;
            const std::int32_t n = res ? Rd<std::int32_t>(res, 0x88) : 0;
            char* cs = art ? Rd<char*>(art, 0x58) : nullptr;
            good = cs && r.controller >= cs && r.controller < cs + std::ptrdiff_t(n) * 0x30;
        }
        if (good) continue;
        r.gone = true;
        if (r.hidden) LOG("[parts] gone while hidden, left alone: %s", r.label.c_str());
        r.hidden = false;
    }
}

void Build(void* me) {
    for (const Row& r : g_rows)  // all shown again before a new list
        if (r.hidden) {
            if (r.controller) game::SetArtControllerVisible(r.controller, true);
            else game::SetEntityHidden(r.entity, false);
        }
    g_rows.clear();
    if (!me) return;
    std::vector<void*> ents{me};
    puppet::ChildEntities(me, ents);
    void* slots[19];
    for (int i = 0; i < 19; ++i) slots[i] = game::EquipmentEntity(me, i);
    std::map<std::string, int> seen;
    for (void* e : ents) {
        if (!game::IsKindOf(e, ".?AVEntity@@")) continue;
        int slot = -1;
        for (int i = 0; i < 19; ++i) slot = slots[i] == e ? i : slot;
        const probe::SkeletonSummary sk = probe::SummarizeSkeleton(e);
        std::string key = GuidOf(e);
        if (const int n = seen[key]++) key += "@" + std::to_string(n);
        std::string cls = game::ClassName(e);
        if (cls.rfind(".?AV", 0) == 0) cls = cls.substr(4, cls.size() - 6);
        char b[400];
        std::snprintf(b, sizeof(b), "%s%s%s | %s | %d joints%s%s%s | %s | %.8s", e == me ? "YOU (the player) " : "",
                      slot >= 0 ? kSlot[slot] : "", slot >= 0 ? " |" : "", cls.c_str(), sk.joints,
                      sk.hair ? (" (" + std::to_string(sk.hair) + " hair)").c_str() : "", sk.sample.empty() ? "" : ": ",
                      sk.sample.c_str(), Components(e).c_str(), key.c_str());
        const int parent = int(g_rows.size());
        g_rows.push_back({e, nullptr, -1, key, b, false});
        void* art = Rd<void*>(e, 0xD8);
        void* res = art ? Rd<void*>(art, 0x30) : nullptr;
        const std::int32_t n = res ? Rd<std::int32_t>(res, 0x88) : 0;
        char* cs = art && Rd<void*>(art, 0x48) == e ? Rd<char*>(art, 0x58) : nullptr;
        for (int i = 0; cs && i < n && i < 1024; ++i) {
            char* c = cs + i * 0x30;
            const int mesh = Rd<std::int32_t>(c, 0x28);
            if (mesh < 0) continue;
            std::snprintf(b, sizeof(b), "piece %d (mesh %d)%s", i, mesh, Rd<std::uint8_t>(c, 0x2C) ? "" : " - off now");
            g_rows.push_back({e, c, parent, key + "#" + std::to_string(i), b, false});
        }
    }
    LOG("[parts] list: %zu line(s) for Sam's parts tab", g_rows.size());
    for (const Row& r : g_rows)
        if (!r.controller) LOG("[parts]   %s", r.label.c_str());
}

}  // namespace

const char* SlotName(int slot) { return kSlot[slot]; }

void Tick(void* me) {
    std::vector<std::pair<int, bool>> asked;
    bool refresh;
    {
        std::lock_guard<std::mutex> l(g_lock);
        asked.swap(g_asked);
        refresh = g_refresh || me != g_me;
        g_refresh = false;
    }
    if (me != g_me) g_rows.clear();  // another world: the old entities are gone
    if (me && (!asked.empty() || std::any_of(g_rows.begin(), g_rows.end(), [](const Row& r) { return r.hidden; }))) MarkGone(me);
    if (refresh) {
        g_me = me;
        Build(me);
    }
    for (auto [i, hide] : asked) {
        if (i < 0 || i >= int(g_rows.size())) continue;
        Row& r = g_rows[i];
        if (r.gone) {
            LOG("[parts] not %s, the game has deleted it (refresh the list): %s", hide ? "hidden" : "shown", r.label.c_str());
            continue;
        }
        r.hidden = hide;
        if (r.controller) game::SetArtControllerVisible(r.controller, !hide);
        else game::SetEntityHidden(r.entity, hide);
        LOG("[parts] %s %s: %s", hide ? "hidden" : "shown", r.key.c_str(), r.label.c_str());
    }
    // The game switches meshes back (its player model control, 0xEB8A70) and may show entities again: kept as asked.
    const ULONGLONG now = GetTickCount64();
    const bool entities = now - g_kept_ms >= 500;
    if (entities) g_kept_ms = now;
    for (Row& r : g_rows) {
        if (!r.hidden) continue;
        if (r.controller) {
            if (Rd<std::uint8_t>(r.controller, 0x2D)) game::SetArtControllerVisible(r.controller, false);
        } else if (entities && !game::EntityHiddenOverride(r.entity)) {
            game::SetEntityHidden(r.entity, true);
        }
    }
    std::vector<View> view;
    view.reserve(g_rows.size());
    for (const Row& r : g_rows) {
        view.push_back({r.key, r.label, r.parent, r.hidden, 0});
        if (r.parent >= 0) ++view[r.parent].pieces;
    }
    std::lock_guard<std::mutex> l(g_lock);
    g_view.swap(view);
}

void Draw(float wrap) {
    std::lock_guard<std::mutex> l(g_lock);
    if (!g_names_read) ReadNames();
    // A line not named under its key gets the name given to a line with the same text (names saved by the first build,
    // whose keys changed each run, and a part made again).
    const auto text = [](int i) {  // a piece: its part's text first, so piece 0 of one part is not piece 0 of another
        const View& v = g_view[i];
        return v.parent >= 0 ? Unkeyed(g_view[v.parent].label) + " / " + v.label : Unkeyed(v.label);
    };
    for (int i = 0; i < int(g_view.size()); ++i) {
        const View& v = g_view[i];
        if (g_names[v.key][0]) continue;
        const std::string want = text(i);
        for (const auto& [k, label] : g_name_labels)
            if (label == want && g_names[k][0]) {
                g_names[v.key] = g_names[k];
                g_name_labels[v.key] = want;
                break;
            }
    }
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
    ImGui::TextDisabled("Everything on Sam. Untick to hide it (your screen only, not saved). Type what it is in the box: "
                        "names are saved for next time (ds2coop-parts-names.txt). \"+\" opens the pieces inside a part.");
    ImGui::PopTextWrapPos();
    if (ImGui::Button("Refresh the list")) g_refresh = true;
    ImGui::SameLine();
    if (ImGui::Button("Show everything"))
        for (int i = 0; i < int(g_view.size()); ++i)
            if (g_view[i].hidden) g_asked.push_back({i, false});
    ImGui::SameLine();
    ImGui::Text("%zu lines", g_view.size());
    static std::vector<std::string> s_open;  // keys of the parts opened
    ImGui::BeginChild("##parts", ImVec2(0, ImGui::GetFontSize() * 28), ImGuiChildFlags_Borders);
    bool open_parent = false;
    for (int i = 0; i < int(g_view.size()); ++i) {
        const View& v = g_view[i];
        if (v.parent < 0) open_parent = std::find(s_open.begin(), s_open.end(), v.key) != s_open.end();
        else if (!open_parent) continue;
        ImGui::PushID(i);
        if (v.parent >= 0) ImGui::Indent(ImGui::GetFontSize() * 1.5f);
        bool shown = !v.hidden;
        if (ImGui::Checkbox("##shown", &shown)) g_asked.push_back({i, !shown});
        ImGui::SameLine();
        auto& name = g_names[v.key];
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9);
        ImGui::InputTextWithHint("##name", "what is it?", name.data(), name.size());
        if (ImGui::IsItemDeactivatedAfterEdit()) {
            g_name_labels[v.key] = text(i);
            SaveNames();
            LOG("[parts] named %s: \"%s\" (%s)", v.key.c_str(), name.data(), v.label.c_str());
        }
        ImGui::SameLine();
        if (v.parent < 0 && v.pieces > 0) {
            char b[24];
            std::snprintf(b, sizeof(b), "%s%d", open_parent ? "-" : "+", v.pieces);
            if (ImGui::SmallButton(b)) {
                if (open_parent) std::erase(s_open, v.key);
                else s_open.push_back(v.key);
            }
            ImGui::SameLine();
        }
        ImGui::TextUnformatted(v.label.c_str());
        if (v.parent >= 0) ImGui::Unindent(ImGui::GetFontSize() * 1.5f);
        ImGui::PopID();
    }
    ImGui::EndChild();
}

}  // namespace ds2coop::bodyparts
