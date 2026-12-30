#include "mod/cargotable.hpp"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <iterator>
#include <share.h>
#include <unordered_map>
#include <utility>

#include "mod/cargo.hpp"
#include "mod/floor.hpp"
#include "mod/game.hpp"
#include "mod/log.hpp"
#include "mod/orderlog.hpp"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include "imgui.h"
#include "mod/config.hpp"
#include "mod/cargo-presets.hpp"
#include "mod/selfcheck.hpp"
#include "preset-panel.inc"

namespace ds2coop::cargotable {
namespace {

template <class T>
T Rd(const void* base, std::size_t off) {
    T v{};
    if (base) game::ReadMemory(static_cast<const char*>(base) + off, &v, sizeof(v));
    return v;
}

// The game's own names (EDSGameBaggageListItem_*, EDSBaggage*: read in both exes, docs/re/cargo-table.md).
constexpr const char* kAttribute[] = {"Locked", "Personal", "Discarded", "DummyBaggage", "NonBaggage", "DestructionTarget"};
constexpr const char* kCase[] = {"Normal", "LiquidOnly", "Weapon", "Item", "Equipment", "BBPod", "BodyBag", "Material",
                                 "Cart", "ConstructionMachine", "Ladder", "Vehicle", "LivingThing", "SmallDelicate",
                                 "ToxicGas", "Fragile", "Pizza", "Danger", "Coffinboard", "Danger_Cool"};
constexpr const char* kCountry[] = {"Normal", "Mex", "Aus"};
constexpr const char* kDamage[] = {"Normal", "Fragile", "Delicate", "Danger", "SensitiveToTimefall", "Equipment",
                                   "LivingThing", "MustKeepHorizontally", "Cool", "Danger_Cool"};
constexpr const char* kContents[] = {"Commodity", "Weapon", "Equipment", "Special", "RawMaterial"};
constexpr const char* kVolume[] = {"S", "M", "L", "LL", "2L", "3L", "4L", "Human", "Coffinboard"};
constexpr const char* kAnimal[] = {"None", "Kangaroo", "Quokka", "Koala", "Mole", "Wombat", "TasmanianDevil", "Platypus",
                                   "Emu", "Bilby", "Lyrebird"};
constexpr const char* kExtra[] = {"DisabledBringIntoNirvanaArea", "DisabledBringIntoNirvanaArea2",
                                  "DisabledBringIntoNirvanaArea3", "DisabledBringBackFromNirvanaArea",
                                  "ProhibitedMagellanSailingDelivery", "MissionNoOnline"};
constexpr const char* kCarrier[] = {
    "None", "Player", "Bandit", "GhostMech", "Cart", "Bike", "Truck", "Post", "Terminal", "BanditPost", "Catapult",
    "CatapultShell", "Monorail", "SupportHunter", "Jellyfish", "Ground", "TerminalShelf", "Warehouse", "BackupTrash",
    "PlayerBackpack", "TerminalBaggageLift", "TerminalBaggageRack", "EnemyCart", "MinedMaterialShelf", "WeaponStorager",
    "BuildingOnCatcher", "AnotherAreaBandit", "SubspaceMonorail", "PrivateRoomElevator"};
constexpr const char* kSlot[] = {
    "Default", "Backpack", "BanditBackpack", "TerroristBackpack", "RightArm", "LeftArm", "RightWaist", "LeftWaist",
    "RightHand", "LeftHand", "MainWeapon", "Handgun", "SubWeaponPouch", "Tool", "Shoes", "SpareShoes", "Item", "Skeleton",
    "Glove", "Mask", "Chest", "CoffinboardHook", "BackpackHook", "GlobalA", "GlobalC", "BackpackItem", "BackpackGrenade",
    "Private", "Public", "PublicReceived", "AnimalReceived", "Supply", "Material", "Animal", "CatapultTray",
    "PassengerSeat", "PlaceForBackpack", "SecretShelf", "TerminalShelfMission", "TerminalShelfSupply",
    "TerminalShelfOrder", "TerminalShelfDonation", "TerminalShelfBridgesDonation", "TerminalShelfReturn",
    "TerminalShelfProtection", "TerminalShelfCommit", "TerminalShelfProcurement", "TerminalShelfReward",
    "TerminalShelfPublicCommit", "TerminalShelfPublicCommitMission", "TerminalShelfRankingReward",
    "TerminalShelfDelivered", "TerminalShelfMaterial", "TerminalShelfPrivateRoomVehicle",
    "TerminalShelfPrivateRoomOnElevator", "TerminalShelfDeliveredMaterial", "Trash", "Reserved", "BackUpGround",
    "BackUpTrash", "MissionTemporary", "WeaponStorage", "BackUpPlayer", "SuppressDeletion", "ExtrudedFromBackpack",
    "CoffinboardStorage", "RelocateAtNextArea", "BackpackTmp", "WillThrowAway", "MonorailInTransitVehicle",
    "MagellanInTransitVehicle", "BuildingOnCatcherA", "BuildingOnCatcherB", "BuildingOnCatcherC"};
static_assert(std::size(kCase) == 20 && std::size(kCarrier) == 29 && std::size(kSlot) == 74);

template <std::size_t N>
std::string Name(const char* const (&names)[N], unsigned v) {
    return v < N ? names[v] : "? " + std::to_string(v);
}

// The separator and the decimal mark Windows is set to: a spreadsheet opened by a double click expects those.
char Locale(LCTYPE what, char otherwise) {
    wchar_t w[8] = L"";
    return GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, what, w, static_cast<int>(std::size(w))) > 1 && w[0] < 0x80
               ? static_cast<char>(w[0]) : otherwise;
}
char Decimal() {
    static const char c = Locale(LOCALE_SDECIMAL, '.');
    return c;
}
char Separator() {
    static const char c = Locale(LOCALE_SLIST, ',');
    return c == Decimal() ? ';' : c;
}

std::string Num(double v) {
    char b[48];
    std::snprintf(b, sizeof(b), "%.2f", v);
    std::string s = b;
    std::replace(s.begin(), s.end(), '.', Decimal());
    return s;
}
std::string Hex(std::uint64_t v, int digits = 8) {  // with 0x: a spreadsheet would take 12E45678 for a number
    char b[24];
    std::snprintf(b, sizeof(b), "0x%0*llX", digits, static_cast<unsigned long long>(v));
    return b;
}
template <std::size_t Bytes>
std::string Raw(const void* at) {
    std::uint8_t b[Bytes];
    if (!at || !game::ReadMemory(at, b, Bytes)) return "";
    std::string s = "0x";
    char x[3];
    for (std::uint8_t c : b) std::snprintf(x, sizeof(x), "%02X", c), s += x;
    return s;
}
// LocalizedTextResource: +0x20 the text in the game's language, +0x28 its length (u16).
std::string Text(const void* res) {
    const char* chars = Rd<const char*>(res, 0x20);
    std::string s(Rd<std::uint16_t>(res, 0x28), '\0');
    if (!chars || s.empty() || !game::ReadMemory(chars, s.data(), s.size())) return "";
    return s;
}

const char* EventName(Event e) {
    switch (e) {
        case Event::carried: return "already carried";
        case Event::picked_up: return "picked up";
        case Event::more: return "more added";
        default: return "left you";
    }
}

// Where a piece is now, from its record; a record of another id, or a deleted one, is no longer that piece.
std::string Where(const Piece& p) {
    if (Rd<std::uint64_t>(p.record, 0x18) != p.id || (Rd<std::uint32_t>(p.record, 0xE8) & 8))
        return "gone (delivered, used up or deleted)";
    const char* slot = Rd<const char*>(p.record, 0x98);
    if (!slot) return "on the ground";
    return Name(kCarrier, Rd<std::uint8_t>(Rd<const char*>(slot, 8), 0x10)) + ": " + Name(kSlot, Rd<std::uint8_t>(slot, 0));
}

using Row = std::vector<std::pair<const char*, std::string>>;
Row Describe(const Change& c, const net::CargoPiece* place, void* player) {
    const char* b = c.piece.record;
    const bool here = Rd<std::uint64_t>(b, 0x18) == c.piece.id;  // else its record is another piece's by now
    const char* item = here ? Rd<const char*>(b, 0x38) : nullptr;
    const auto flags = here ? Rd<std::uint32_t>(b, 0xE8) : 0, flags2 = here ? Rd<std::uint32_t>(b, 0xEC) : 0;
    const auto share = [](float left, std::uint32_t most) { return most ? Num(left * 100.0 / most) : std::string(); };
    SYSTEMTIME t;
    GetLocalTime(&t);
    char when[16];
    std::snprintf(when, sizeof(when), "%02u:%02u:%02u", t.wHour, t.wMinute, t.wSecond);
    game::WorldTransform at{};
    game::GetWorldTransform(player, &at);

    static std::unordered_map<std::uint32_t, std::string> s_names;  // for a piece whose record is gone
    if (item) s_names[c.piece.name] = Text(Rd<const void*>(item, 0x20));
    std::string name = s_names[c.piece.name];
    if (const auto hole = name.find("{0}"); hole != name.npos) name.replace(hole, 3, std::to_string(std::lround(c.piece.amount)));

    Row r{{"time", when}, {"event", EventName(c.event)}, {"name", name}};
    r.emplace_back("amount", Num(c.piece.amount));
    r.emplace_back("amount_before", c.event == Event::more ? Num(c.before) : "");
    r.emplace_back("where_now", Where(c.piece));
    r.emplace_back("stack", place ? std::to_string(place->stack) : "");
    r.emplace_back("level", place ? std::to_string(place->level) : "");
    r.emplace_back("you_x", Num(at.pos[0]));
    r.emplace_back("you_y", Num(at.pos[1]));
    r.emplace_back("you_z", Num(at.pos[2]));
    r.emplace_back("name_code", Hex(c.piece.name));
    r.emplace_back("piece_id", Hex(c.piece.id, 16));
    if (!here) return r;

    // What kind of thing it is: the same for every piece of this name.
    const auto u8 = [&](std::size_t off) { return Rd<std::uint8_t>(item, off); };
    const auto u32 = [&](std::size_t off) { return Rd<std::uint32_t>(item, off); };
    r.emplace_back("description", Text(Rd<const void*>(item, 0x28)));
    r.emplace_back("contents_type", Name(kContents, u8(0x4C)));
    r.emplace_back("case_type", Name(kCase, u8(0x49)));
    r.emplace_back("case_country", Name(kCountry, u8(0x4A)));
    r.emplace_back("damage_rule", Name(kDamage, u8(0x4B)));
    r.emplace_back("size", Name(kVolume, u8(0x4D)));
    r.emplace_back("attribute", Name(kAttribute, u8(0x48)));
    r.emplace_back("weight", Num(Rd<float>(item, 0x60)));
    r.emplace_back("full_amount", std::to_string(u32(0x58)));
    r.emplace_back("sub_amount", std::to_string(u32(0x5C)));
    r.emplace_back("rarity", std::to_string(u32(0x78)));
    r.emplace_back("animal", Name(kAnimal, u8(0x7C)));
    r.emplace_back("animal_colour", std::to_string(u32(0x80)));
    std::string extra;
    for (std::size_t i = 0; i < std::size(kExtra); ++i)
        if (u32(0x84) >> i & 1) extra += (extra.empty() ? "" : " ") + std::string(kExtra[i]);
    r.emplace_back("extra_attributes_if_bits", extra);
    r.emplace_back("extra_attributes_raw", Hex(u32(0x84)));
    r.emplace_back("item_id", std::to_string(u32(0x40)));
    r.emplace_back("item_mission_id", std::to_string(u32(0x74)));

    // Its condition.
    const auto case_left = Rd<float>(b, 0x84), contents_left = Rd<float>(b, 0x88);
    r.emplace_back("case_percent", share(case_left, u32(0x68)));
    r.emplace_back("case_left", Num(case_left));
    r.emplace_back("case_most", std::to_string(u32(0x68)));
    r.emplace_back("case_when_new", std::to_string(u32(0x70)));
    r.emplace_back("contents_percent", share(contents_left, u32(0x64)));
    r.emplace_back("contents_left", Num(contents_left));
    r.emplace_back("contents_most", std::to_string(u32(0x64)));
    r.emplace_back("contents_when_new", std::to_string(u32(0x6C)));

    // Whose it is: a guest's copy of the host's order piece has no order of its own.
    const auto own = Rd<std::uint64_t>(b, 0x28), link = own ? own : floor::OrderLinkOf(c.piece.id);
    const auto order = link ? orderlog::About(link) : orderlog::OrderFacts{};
    const auto yes = [](bool v) { return std::string(v ? "yes" : "no"); };
    r.emplace_back("order", link ? Hex(link & orderlog::kLinkMask, 16) : "");
    r.emplace_back("order_name", order.name);
    r.emplace_back("order_type", order.type);
    r.emplace_back("order_state", order.state);
    r.emplace_back("order_piece", link ? std::to_string(link >> 52 & 0x1FF) : "");
    r.emplace_back("order_is_the_hosts", link ? yes(!own) : "");
    r.emplace_back("lost_cargo", yes((flags & 0x1020) == 0x1020 || order.type == "lost cargo"));
    r.emplace_back("another_porters", yes(flags2 & 1));

    // As the game stores it: for what has no known meaning yet.
    r.emplace_back("area", std::to_string(Rd<std::uint16_t>(b, 0x80)));
    r.emplace_back("state", std::to_string(Rd<std::uint8_t>(b, 0x83)));
    r.emplace_back("flags_E8", Hex(flags));
    r.emplace_back("flags_EC", Hex(flags2));
    r.emplace_back("flags_F0", Hex(Rd<std::uint32_t>(b, 0xF0)));
    r.emplace_back("record_30", Hex(Rd<std::uint64_t>(b, 0x30), 16));
    r.emplace_back("record_90", Hex(Rd<std::uint32_t>(b, 0x90)));
    r.emplace_back("record_B0", Hex(Rd<std::uint64_t>(b, 0xB0), 16));
    r.emplace_back("record_B8", Hex(Rd<std::uint64_t>(b, 0xB8), 16));
    r.emplace_back("record_120", Hex(Rd<std::uint64_t>(b, 0x120), 16));
    r.emplace_back("raw_record", Raw<0x160>(b));
    r.emplace_back("raw_item", Raw<0x88>(item));
    r.emplace_back("raw_extra_block", Raw<0x38>(Rd<const void*>(b, 0xD0)));
    return r;
}

FILE* g_file = nullptr;
bool g_failed = false;

// Next to the run's log, with its time; the oldest go, as many as logs stay.
void OpenTable(const Row& columns) {
    HMODULE self = nullptr;
    wchar_t path[MAX_PATH] = L"";
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<const wchar_t*>(&OpenTable), &self);
    GetModuleFileNameW(self, path, MAX_PATH);
    std::wstring dir = path, name = log::CurrentName();
    dir = dir.substr(0, dir.find_last_of(L'\\')) + L"\\ds2coop-logs\\";
    if (const auto run = name.find(L"-run-"); run != name.npos) name.replace(run, 5, L"-cargo-");
    if (const auto dot = name.rfind(L".log"); dot != name.npos) name.replace(dot, 4, L".csv");
    std::vector<std::wstring> old;  // the names sort by date
    WIN32_FIND_DATAW f;
    if (const HANDLE h = FindFirstFileW((dir + L"ds2coop-cargo-*.csv").c_str(), &f); h != INVALID_HANDLE_VALUE) {
        do old.emplace_back(f.cFileName);
        while (FindNextFileW(h, &f));
        FindClose(h);
    }
    std::sort(old.begin(), old.end());
    for (std::size_t i = 0; i + log::kKeptRuns <= old.size(); ++i) DeleteFileW((dir + old[i]).c_str());
    g_file = _wfsopen((dir + name).c_str(), L"wb", _SH_DENYWR);
    g_failed = !g_file;
    LOG("[cargo] table of what you pick up: %ls%s", name.c_str(), g_file ? "" : " could NOT be made");
    if (!g_file) return;
    std::string head = "\xEF\xBB\xBF";  // UTF-8, for spreadsheets
    for (std::size_t i = 0; i < columns.size(); ++i) (i ? head += Separator() : head) += columns[i].first;
    std::fputs((head + "\r\n").c_str(), g_file);
}

void Write(const Row& row) {
    if (!g_file) return;
    std::string line;
    for (std::size_t i = 0; i < row.size(); ++i) (i ? line += Separator() : line) += Cell(row[i].second, Separator());
    std::fputs((line + "\r\n").c_str(), g_file);
    std::fflush(g_file);
}

}  // namespace

void Tick(void* player, bool ready, std::uint64_t now_ms) {
    static Tracker s_tracker;
    static std::uint64_t s_next = 0, s_since = 0;  // s_since: in the world since
    static void* s_player = nullptr;
    if (!ready || g_failed) {
        s_since = 0;
        return;
    }
    if (!s_since || player != s_player) s_since = now_ms, s_player = player;
    if (now_ms < s_next) return;
    s_next = now_ms + 250;
    std::vector<const char*> records;
    net::Cargo places;
    if (!game::AllCarried(player, &places, &records)) return;
    std::vector<Piece> now;
    std::vector<net::CargoPiece> at;
    for (std::size_t i = 0; i < records.size(); ++i) {
        const char* b = records[i];
        if (Rd<std::uint32_t>(b, 0xE8) & 2) continue;  // a display copy, no piece of yours
        now.push_back({Rd<std::uint64_t>(b, 0x18), places.pieces[i].name, Rd<float>(b, 0x8C), b});
        at.push_back(places.pieces[i]);
    }
    if (GetTickCount64()<presets::watch_until.load()) {
        presets::List eligible;
        for (size_t i=0;i<now.size();++i) {
            auto b=now[i].record;
            auto& p=at[i];
            const auto item=Rd<const void*>(b,0x38);
            const auto bits=Rd<unsigned>(b,0xE8);
            if (!item || !p.name || Rd<uint64_t>(b,0x28) || floor::OrderLinkOf(now[i].id) ||
                (bits&0x1020)==0x1020 || (Rd<unsigned>(b,0xEC)&1) || (p.flags&net::kCargoHostPiece)) continue;
            auto label=Text(Rd<const void*>(item,0x20));
            for (char& ch:label) if (ch=='\r'||ch=='\n') ch=' ';
            if (label.size()>512) label.clear();
            float weight=Rd<float>(item,0x60);
            eligible.push_back({p.name,p.amount,p.slot,p.stack,p.level,Rd<unsigned char>(item,0x4D),
                std::isfinite(weight)?weight:0.f,label});
        }
        presets::Publish(std::move(eligible));
    }
    for (const Change& c : s_tracker.Look(now, now_ms - s_since < 5000)) {
        const net::CargoPiece* place = nullptr;
        for (std::size_t i = 0; i < now.size(); ++i)
            if (now[i].record == c.piece.record && c.event != Event::gone) place = &at[i];
        const Row row = Describe(c, place, player);
        if (!g_file) {
            // A piece already gone has only the first columns: the header comes from a whole row.
            if (c.event == Event::gone) continue;
            OpenTable(row);
        }
        Write(row);
        LOG("[cargo] %s: \"%s\" (%08X), amount %.0f, %s", EventName(c.event), row[2].second.c_str(), c.piece.name,
            c.piece.amount, row[5].second.c_str());
    }
}

}  // namespace ds2coop::cargotable
