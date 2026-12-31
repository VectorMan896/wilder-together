#include "mod/binds.hpp"

#include <windows.h>

#include <atomic>
#include <string>

#include "imgui.h"
#include "mod/abilities.hpp"
#include "mod/config.hpp"
#include "mod/likes.hpp"
#include "mod/log.hpp"
#include "mod/overlay.hpp"
#include "mod/pad.hpp"

namespace ds2coop::binds {
namespace {
std::atomic<bool> g_up{false};

std::string Name(int vk) { return vk ? KeyName(vk) : "off"; }

// `mine`: about the character you wear now.
void Row(bool mine, const char* what, const std::string& key, const char* playstation, const char* xbox) {
    ImGui::TableNextRow();
    if (mine) ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(139, 230, 247, 255));
    ImGui::TableNextColumn(), ImGui::TextUnformatted(what);
    ImGui::TableNextColumn(), ImGui::TextUnformatted(key.c_str());
    if (pad::Ready()) {
        ImGui::TableNextColumn(), ImGui::TextUnformatted(playstation);
        ImGui::TableNextColumn(), ImGui::TextUnformatted(xbox);
    }
    if (mine) ImGui::PopStyleColor();
}
}  // namespace

void OnKey(int vk) {
    const int menu = OverlayKeyCode(overlay::GetView().toggle);
    if (vk != VK_F1 || menu == VK_F1 || likes::Key() == VK_F1 || abilities::Key() == VK_F1) return;  // picked for something else
    g_up = !g_up;
    LOG("[binds] the list of controls is %s", g_up ? "shown" : "hidden");
}

bool Visible() { return g_up.load(std::memory_order_relaxed); }

void Draw() {
    if (!Visible()) return;
    bool under = false;
    const auto who = abilities::PadPower(GetTickCount64(), &under);
    using perks::Character;
    const bool fragile = who == Character::fragile, tomorrow = who == Character::tomorrow, rainy = who == Character::rainy;
    const std::string key = Name(abilities::Key());
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos({screen.x * .5f, screen.y * .5f}, ImGuiCond_Always, {.5f, .5f});
    ImGui::SetNextWindowBgAlpha(.9f);
    if (ImGui::Begin("##binds", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize |
                                             ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextUnformatted("Wilder Together: controls");
        ImGui::Spacing();
        if (ImGui::BeginTable("##list", pad::Ready() ? 4 : 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_PadOuterX)) {
            ImGui::TableSetupColumn("Power of the character you wear");
            ImGui::TableSetupColumn("Keyboard");
            if (pad::Ready()) ImGui::TableSetupColumn("PlayStation"), ImGui::TableSetupColumn("Xbox");
            ImGui::TableHeadersRow();
            Row(fragile, "Fragile: jump to where you look", key, "Square twice, or hold L1 + Cross twice", "X twice, or hold LB + A twice");
            Row(fragile, "Fragile: jump back (10 s)", key, "R1 twice", "RB twice");
            Row(tomorrow, "Tomorrow: go under the ground", key, "L3 + R3", "LS + RS");
            Row(tomorrow, "Tomorrow: come up", key, "L3 + R3, or Square", "LS + RS, or X");
            Row(rainy, "Rainy: rain that mends cargo", key, "L3 + R3", "LS + RS");
            Row(false, "Co-op menu", overlay::GetView().toggle, "-", "-");
            Row(false, "Give the nearest player a like", Name(likes::Key()), "-", "-");
            ImGui::EndTable();
        }
        ImGui::Spacing();
        ImGui::TextDisabled("F1 hides this list. The power key can be changed in the menu: Settings, Character.");
    }
    ImGui::End();
}
}  // namespace ds2coop::binds
