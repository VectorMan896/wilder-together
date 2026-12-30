// Included in cargotable.cpp. Only value copies cross the game/render boundary.
namespace ds2coop::presets {
static std::atomic<ULONGLONG> watch_until{};
static std::mutex mu;
static List current;
static ULONGLONG sampled;
static void Publish(List list) {
    std::lock_guard lock(mu);
    current.swap(list);
    sampled=GetTickCount64();
}
static std::filesystem::path Path() {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr,exe,MAX_PATH);
    return std::filesystem::path(exe).parent_path() / (g_ini_name + L".presets");
}
static bool Save(const Book& book) {
    const auto path=Path();
    auto temp=path;
    temp+=L".tmp";
    std::ofstream out(temp);
    Write(out,book);
    out.close();
    return out.good() && MoveFileExW(temp.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH);
}
static std::string Place(const Piece& p) {
    const char* name="Another place";
    switch (p.slot) {  // EDSBaggageSlotType, cargotable.cpp kSlot
        case 1: name="Backpack"; break;
        case 4: name="Right arm"; break;
        case 5: name="Left arm"; break;
        case 6: name="Right hip"; break;
        case 7: name="Left hip"; break;
        case 8: name="Right hand"; break;
        case 9: name="Left hand"; break;
        case 10: name="Main weapon"; break;
        case 11: name="Handgun"; break;
        case 12: name="Weapon pouch"; break;
        case 13: name="Tool rack"; break;
        case 14: name="Boots, worn"; break;
        case 15: name="Boots, spare"; break;
        case 16: name="Item pouch"; break;
        case 17: name="Exoskeleton"; break;
        case 18: name="Gloves"; break;
        case 19: name="Mask"; break;
        case 22: name="Backpack hook"; break;
        case 25: name="Backpack items"; break;
        case 26: name="Grenade pouch"; break;
    }
    std::string s=name;
    if (p.slot==1) s+=", stack "+std::to_string(p.stack+1)+", place "+std::to_string(p.level+1);
    return s;
}
// What was written is read back: the file, not our memory of it.
static void Check(const Book& book,const std::string& name) {
    Book back;
    std::ifstream in(Path());
    const bool ok=in && Read(in,back) && back.contains(name) && back.at(name).size()==book.at(name).size() &&
        std::ranges::none_of(Plan(book.at(name),back.at(name)),[](int i){return i<0;});
    selfcheck::Auto("cargo-presets",ok,"%zu piece(s) saved, %zu read back",book.at(name).size(),back.contains(name)?back.at(name).size():size_t{0});
    if (ok) selfcheck::Ask("cargo-presets","You just saved a cargo preset. Did its list match what you carry (without order cargo)?");
}
void Panel() {
    if (!ImGui::CollapsingHeader("Cargo presets")) return;
    watch_until=GetTickCount64()+1000;
    static Book book;
    static bool loaded=false;
    if (!loaded) {
        std::error_code ec;
        if (std::filesystem::exists(Path(),ec) || ec) {
            std::ifstream in(Path());
            if (!in || !Read(in,book)) { ImGui::TextDisabled("Cannot read presets. File left intact."); return; }
        }
        loaded=true;
    }
    List have;
    {
        std::lock_guard lock(mu);
        if (!sampled || GetTickCount64()-sampled>1200) { ImGui::TextDisabled("Waiting for live inventory"); return; }
        have=current;
    }
    static char name[64]{};
    static std::string selection;
    static bool error=false;
    ImGui::TextWrapped("Save what you carry now, and see later what is missing or in another place. You move the cargo yourself. Order cargo is left out.");
    ImGui::InputText("Preset name",name,sizeof(name));
    if (*name && !book.contains(name) && book.size()<32 && !have.empty() && have.size()<=512 &&
        ImGui::Button("Save current layout")) {
        auto next=book;
        next[name]=have;
        error=!Save(next);
        if (!error) { book.swap(next); selection=name; Check(book,selection); }
    }
    if (error) ImGui::TextDisabled("Save failed. Previous presets kept.");
    for (auto& [n,list]:book) if (ImGui::Selectable(n.c_str(),selection==n)) selection=n;
    if (!book.contains(selection)) return;
    if (*name && !book.contains(name) && ImGui::Button("Rename selected preset")) {
        auto next=book;
        next[name]=next.at(selection);
        next.erase(selection);
        error=!Save(next);
        if (!error) { book.swap(next); selection=name; }
    }
    if (ImGui::Button("Delete selected preset")) {
        auto next=book;
        next.erase(selection);
        error=!Save(next);
        if (!error) { book.swap(next); selection.clear(); }
        return;
    }
    static int order=0;
    ImGui::Combo("Order of the list",&order,"As saved\0Largest first\0Heaviest first\0");
    auto want=book.at(selection);
    if (order) std::stable_sort(want.begin(),want.end(),[](const Piece& a,const Piece& b){
        return order==1 ? a.size>b.size : a.weight>b.weight;
    });
    auto plan=Plan(want,have);
    size_t ready=0, missing=0;
    for (size_t i=0;i<want.size();++i) {
        const auto& p=want[i];
        const int j=plan[i];
        if (j<0) ++missing;
        else if (have[j].slot==p.slot && have[j].stack==p.stack && have[j].level==p.level) ++ready;
    }
    ImGui::Text("%zu ready   %zu to move   %zu missing",ready,want.size()-ready-missing,missing);
    for (size_t i=0;i<want.size();++i) {
        auto& p=want[i];
        int j=plan[i];
        const char* state=j<0?"Missing":have[j].slot==p.slot && have[j].stack==p.stack &&
            have[j].level==p.level?"Ready":"Move";
        const std::string many=p.amount>1?" x"+std::to_string(p.amount):"";
        ImGui::TextWrapped("%s:  %s%s  (%s)",state,p.label.empty()?"Unnamed cargo":p.label.c_str(),many.c_str(),Place(p).c_str());
    }
}
}
