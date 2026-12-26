#include "mod/inspector.hpp"
#include "mod/inspector_logic.hpp"

#include <windows.h>
#include <share.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include <mutex>
#include <string>
#include <vector>

#include "imgui.h"
#include "mod/game.hpp"
#include "mod/log.hpp"

namespace ds2coop::inspector {
namespace {

using Time = unsigned long long;
constexpr Time kInterval = 50, kLearn = 2000, kDuration = 180000;
constexpr unsigned kRowsPerTick = 64, kMaxRows = 24000;
constexpr const char* kSubjects[] = {"You", "Partner slot 1", "Partner slot 2", "Partner slot 3"};
constexpr const char* kItems[] = {"Backpack", "Odradek", "BB pod", "BB", "Canteen", "Shoes", "Spare shoes",
    "Ring terminal", "Hologram", "Dollman", "Ammo loader", "Cap", "Glasses", "Glove", "Boomerang holder",
    "Handgun holster", "Harmonica", "Weapon ring", "Hood balloon"};
constexpr const char* kSources[] = {"Inventory", "Equipment", "Links", "Item", "Game state"};
constexpr unsigned kOffsets[] = {0, 0, 0x56D0, 0, 0x160};
constexpr unsigned kWidths[] = {1, 4, 8};
constexpr const char* kFormats[] = {"Byte", "32-bit", "64-bit"};
struct Options { int slot = 0, item = 12, format = 1; };
struct Capture {
    Options options;
    Block blocks[5];
    Time start = 0, sampled = 0, markedAt = 0;
    std::uintptr_t actor = 0;
    unsigned mark = 0, logged = 0, omitted = 0, samples = 0;
    bool running = false, learning = false, waiting = false, fileError = false;
    std::string file;
};

std::mutex g_mutex;
Capture g_capture;
std::atomic<bool> g_active{false}, g_mark{false};
FILE* g_file = nullptr;  // game thread only

void OpenFile(Capture& c) {
    wchar_t path[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!len || len >= MAX_PATH) return;
    std::wstring folder(path, len);
    folder.resize(folder.find_last_of(L"\\/") + 1);
    folder += L"ds2coop-logs\\";
    // Separate local TSV. Neither log relay nor the launcher selects these files.
    const auto run = log::CurrentName();
    const auto copy = run.find(L"-copy");
    std::string suffix;
    if (copy != std::wstring::npos && copy + 5 < run.size())
        suffix = "-copy" + std::to_string(int(run[copy + 5] - L'0'));
    c.file = "inspect-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(c.start) + suffix + ".tsv";
    const std::wstring name(c.file.begin(), c.file.end());
    g_file = _wfsopen((folder + name).c_str(), L"wt", _SH_DENYWR);
    if (!g_file) return;
    SYSTEMTIME wall{};
    GetLocalTime(&wall);
    std::fprintf(g_file, "# %s\titem=%s\twidth=%u\tclock=GetTickCount64\tstart=%02u:%02u:%02u.%03u\tms=%llu\n",
                 kSubjects[c.options.slot], kItems[c.options.item], kWidths[c.options.format],
                 unsigned(wall.wHour), unsigned(wall.wMinute), unsigned(wall.wSecond), unsigned(wall.wMilliseconds), c.start);
    std::fprintf(g_file, "ms\tmark\tregion\toffset\taddress\tbaseline\tbefore\tafter\tchanges\tmarked_windows\tidle\n");
}

void CloseFile(Capture& c) {
    if (!g_file) return;
    if (std::fclose(g_file)) c.fileError = true;
    g_file = nullptr;
}

void Event(Time now, const char* text, unsigned number) {
    if (g_file) std::fprintf(g_file, "# %llu\t%s\t%u\n", now, text, number);
}

void Sample(Capture& c, void* actor, Time now) {
    static game::GearSnapshot gear;
    game::TakeGearSnapshot(actor, &gear);
    const auto width = kWidths[c.options.format];
    auto read = [&](unsigned i, const void* ptr, const void* bytes, std::size_t size) {
        auto& b = c.blocks[i];
        const auto base = reinterpret_cast<std::uintptr_t>(ptr);
        if (!ptr || !bytes) {
            if (b.base && g_file) std::fprintf(g_file, "# %llu\tunavailable\t%s\n", now, kSources[i]);
            b.Clear();
            return;
        }
        if (b.Sample(base, bytes, size, width, now, c.learning, c.mark, c.markedAt) && g_file)
            std::fprintf(g_file, "# %llu\tbase\t%s\t0x%llX\t+0x%X\n", now, kSources[i], base, kOffsets[i]);
    };
    read(0, gear.inv, gear.inv_ok ? gear.inv_bytes : nullptr, sizeof(gear.inv_bytes));
    read(1, gear.eqm, gear.eqm_ok ? gear.eqm_bytes : nullptr, sizeof(gear.eqm_bytes));
    auto region = [&](unsigned i, const void* base, std::size_t size) {
        std::uint8_t bytes[0xB0]{};
        const bool ok = base && size <= sizeof(bytes) &&
                        game::ReadMemory(static_cast<const char*>(base) + kOffsets[i], bytes, size);
        read(i, base, ok ? bytes : nullptr, size);
    };
    region(2, actor, 0x50);  // known player component links through +0x5718
    region(3, game::EquipmentEntity(actor, c.options.item), 0xB0);  // entity header, including visible flags
    void* state = nullptr;
    const void* global = game::Get().game_state_global;
    if (!global || !game::ReadMemory(global, &state, sizeof(state))) state = nullptr;
    region(4, state, 32);
    ++c.samples;

    // Prioritize non-idle changes in the file. Keep the complete history counters in the panel.
    if (!g_file || c.learning) return;
    unsigned written = 0;
    for (bool noisy : {false, true}) {
        for (unsigned i = 0; i < std::size(c.blocks); ++i) {
            const auto& b = c.blocks[i];
            for (std::size_t j = 0; j < b.fields.size(); ++j) {
                const auto& f = b.fields[j];
                if (f.changedAt != now || f.noisy != noisy) continue;
                if (written >= kRowsPerTick || c.logged >= kMaxRows) {
                    ++c.omitted;
                    continue;
                }
                const auto off = kOffsets[i] + static_cast<unsigned>(j) * width;
                std::fprintf(g_file, "%llu\t%u\t%s\t0x%X\t0x%llX\t0x%llX\t0x%llX\t0x%llX\t%u\t%u\t%d\n",
                             now, c.mark, kSources[i], off, b.base + off, f.initial, f.previous, f.value,
                             f.changes, f.repeats, int(f.noisy));
                ++written;
                ++c.logged;
            }
        }
    }
}

struct Row {
    Field field;
    unsigned region, offset;
    std::uintptr_t address;
};

}  // namespace

void Mark() {
    if (g_active.load()) g_mark.store(true);
}

void Tick(void* local, Time now) {
    if (!g_active.load()) return;
    std::unique_lock lock(g_mutex, std::try_to_lock);
    if (!lock) return;
    Capture& c = g_capture;
    if (!c.running || (c.start && now - c.start >= kDuration)) {
        Event(now, "stop, omitted rows", c.omitted);
        CloseFile(c);
        c.running = false;
        g_active.store(false);
        return;
    }
    if (now - c.sampled < kInterval) return;
    c.sampled = now;
    if (!c.start) {
        c.start = now;
        OpenFile(c);
        c.fileError = !g_file;
        LOG("[inspector] started on %s, local capture only", kSubjects[c.options.slot]);
    }
    const auto state = game::ReadGameState();
    void* actor = c.options.slot ? game::BodyInSlot(c.options.slot) : local;
    const bool marker = g_mark.exchange(false);
    if (!local || !actor || !state.known || state.loading || !game::IsKindOf(actor, ".?AVEntity@@")) {
        if (!c.waiting) {
            Event(now, "waiting for target", 0);
            for (auto& block : c.blocks) block.Clear();
        }
        c.waiting = true;
    } else {
        if (c.waiting || !c.samples || c.actor != reinterpret_cast<std::uintptr_t>(actor)) {
            c.waiting = false;
            c.actor = reinterpret_cast<std::uintptr_t>(actor);
            c.learning = true;
            c.mark = 0;
            c.markedAt = now;
            for (auto& block : c.blocks) block.Clear();
            Event(now, "learning idle", 0);
        }
        if (c.learning && now - c.markedAt >= kLearn) {
            c.learning = false;
            Event(now, "baseline ready", 0);
        }
        if (marker && !c.learning) {
            c.markedAt = now;
            Event(now, "mark", ++c.mark);
        }
        Sample(c, actor, now);
    }
    if (g_file && (std::fflush(g_file) || std::ferror(g_file))) {
        c.fileError = true;
        CloseFile(c);
    }
}

void Draw(float wrap) {
    static Options opts;
    static bool hideIdle = true, repeat = false, different = false;
    static int region = 0;
    static std::vector<Row> rows;
    rows.clear();
    std::unique_lock lock(g_mutex, std::try_to_lock);
    if (!lock) {
        ImGui::TextDisabled("Sampling...");
        return;
    }
    Capture& c = g_capture;
    ImGui::TextDisabled("Read only   /   20 Hz   /   3 min per capture");
    ImGui::BeginDisabled(g_active.load());
    ImGui::SetNextItemWidth(wrap * 0.41f);
    ImGui::Combo("##subject", &opts.slot, kSubjects, IM_ARRAYSIZE(kSubjects));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(wrap * 0.36f);
    ImGui::Combo("##item", &opts.item, kItems, IM_ARRAYSIZE(kItems));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(wrap * 0.26f);
    ImGui::Combo("##width", &opts.format, kFormats, IM_ARRAYSIZE(kFormats));
    if (ImGui::Button("Start capture")) {
        c = Capture{};
        c.options = opts;
        c.running = true;
        c.learning = true;
        g_mark.store(false);
        g_active.store(true);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!c.running);
    if (ImGui::Button("Stop")) c.running = false;
    ImGui::SameLine();
    ImGui::BeginDisabled(c.waiting || c.learning);
    if (ImGui::Button("Mark (F3)")) Mark();
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    const char* status = !c.running ? (c.start ? "Stopped" : "Ready") : c.waiting ? "Waiting for target" :
                         c.learning ? "Stay still for 2 s" : "Recording";
    ImGui::SameLine();
    ImGui::Text("%s  /  %u marks", status, c.mark);
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap * 1.25f);
    ImGui::TextDisabled("Close Delete. Tap F3 just before an action. Repeat twice. Each mark tracks 3 seconds.");
    if (c.fileError) ImGui::TextColored(ImVec4(1, 0.55f, 0.3f, 1), "Local file unavailable. Use the live table.");
    else if (!c.file.empty()) ImGui::TextDisabled("ds2coop-logs/%s   %u rows, %u omitted", c.file.c_str(), c.logged, c.omitted);
    ImGui::PopTextWrapPos();
    ImGui::Checkbox("Hide idle", &hideIdle);
    ImGui::SameLine();
    ImGui::Checkbox("Repeated", &repeat);
    ImGui::SameLine();
    ImGui::Checkbox("Off baseline", &different);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(wrap * 0.32f);
    ImGui::Combo("##region", &region, "All regions\0Inventory\0Equipment\0Links\0Item\0Game state\0");
    for (unsigned i = 0; i < std::size(c.blocks); ++i) {
        if (region && region != int(i + 1)) continue;
        const auto& b = c.blocks[i];
        for (std::size_t j = 0; j < b.fields.size(); ++j) {
            const auto& f = b.fields[j];
            if (!f.Matches(hideIdle, repeat, different)) continue;
            const auto off = kOffsets[i] + static_cast<unsigned>(j) * b.width;
            rows.push_back({f, i, off, b.base + off});
        }
    }
    const auto width = kWidths[c.options.format];
    if (region && c.start && !c.blocks[region - 1].base) ImGui::TextDisabled("This target is unavailable.");
    lock.unlock();
    std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
        if (a.field.repeats != b.field.repeats) return a.field.repeats > b.field.repeats;
        return a.field.changedAt > b.field.changedAt;
    });
    ImGui::TextDisabled("%zu fields   /   marked windows, then most recent", rows.size());
    if (ImGui::BeginTable("##inspect", 6, ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable, ImVec2(wrap * 1.3f, ImGui::GetFontSize() * 12))) {
        ImGui::TableSetupScrollFreeze(1, 1);
        for (const char* name : {"Field", "Address", "Baseline", "Before", "Now", "Hits / marks"})
            ImGui::TableSetupColumn(name, ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        ImGuiListClipper clip;
        clip.Begin(static_cast<int>(rows.size()));
        while (clip.Step()) for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i) {
            const Row& r = rows[i];
            const Field& f = r.field;
            ImGui::TableNextColumn();
            ImGui::Text("%s +%04X", kSources[r.region], r.offset);
            ImGui::TableNextColumn();
            ImGui::Text("%llX", r.address);
            for (auto v : {f.initial, f.previous, f.value}) {
                ImGui::TableNextColumn();
                ImGui::Text("%0*llX", int(width * 2), v);
                if (ImGui::IsItemHovered()) {
                    if (width == 4) ImGui::SetTooltip("%u / %.7g", unsigned(v), std::bit_cast<float>(unsigned(v)));
                    else ImGui::SetTooltip("%llu", v);
                }
            }
            ImGui::TableNextColumn();
            ImGui::Text("%u / %u", f.changes, f.repeats);
        }
        ImGui::EndTable();
    }
}

}  // namespace ds2coop::inspector
