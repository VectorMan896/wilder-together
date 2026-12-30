#include "mod/selfcheck.hpp"

#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>

#include "imgui.h"
#include "mod/edition.hpp"
#include "mod/log.hpp"
#include "mod/session.hpp"

namespace ds2coop::selfcheck {
namespace {
std::mutex g_mutex;
Questions g_questions;
std::map<std::string, std::pair<bool, int>> g_results;  // by ID: the last result, lines logged
std::atomic<bool> g_up{false};

struct Before {
    Answer answer = Answer::none;
    std::string build;
};
std::map<std::string, Before> g_before;  // by "host ID" / "guest ID": the last answer of the runs before this one
bool g_before_read = false;
std::set<std::string> g_not_asked;  // logged once

// Host and guest are asked about different screens, and two games on one PC share the file.
std::string Side(const std::string& id) { return (session::MyPlayer() > 0 ? "guest " : "host ") + id; }

FILE* OpenAnswers(const wchar_t* mode) {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring path = exe;
    path = path.substr(0, path.find_last_of(L"\\/") + 1) + L"ds2coop-eyes.txt";
    return _wfsopen(path.c_str(), mode, _SH_DENYNO);
}
// Lines "host|guest ID yes|no|unsure BUILD"; the last one of an ID counts.
void ReadAnswers() {
    if (g_before_read) return;
    g_before_read = true;
    FILE* f = OpenAnswers(L"r");
    if (!f) return;
    char line[300], side[8], id[64], answer[8], build[96];
    while (std::fgets(line, sizeof(line), f))
        if (sscanf_s(line, "%7s %63s %7s %95s", side, 8u, id, 64u, answer, 8u, build, 96u) == 4)
            g_before[std::string(side) + " " + id] = {answer[0] == 'y' ? Answer::yes : answer[0] == 'n' ? Answer::no : Answer::unsure, build};
    std::fclose(f);
}
void KeepAnswer(const std::string& id, Answer a) {
    FILE* f = OpenAnswers(L"a");
    if (!f) return;
    std::fprintf(f, "%s %s %s\n", Side(id).c_str(), a == Answer::yes ? "yes" : a == Answer::no ? "no" : "unsure", session::BuildId());
    std::fclose(f);
}

std::string Format(const char* fmt, va_list args) {
    char b[300];
    std::vsnprintf(b, sizeof(b), fmt, args);
    return b;
}
}  // namespace

void Auto(const char* id, bool ok, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const std::string what = Format(fmt, args);
    va_end(args);
    {
        std::lock_guard lock(g_mutex);
        const auto [it, fresh] = g_results.try_emplace(id, ok, 0);
        if ((!fresh && it->second.first == ok) || it->second.second >= 20) return;
        it->second = {ok, it->second.second + 1};
    }
    LOG("[check] %s: %s, %s", id, ok ? "PASS" : "FAIL", what.c_str());
}

void Ask(const char* id, const char* fmt, ...) {
    if constexpr (!kDevTools) return;
    va_list args;
    va_start(args, fmt);
    const std::string text = Format(fmt, args);
    va_end(args);
    std::lock_guard lock(g_mutex);
    ReadAnswers();
    if (const auto it = g_before.find(Side(id)); it != g_before.end() && !AskAgain(it->second.answer, it->second.build == session::BuildId())) {
        if (g_not_asked.insert(id).second) LOG("[eyes] %s: not asked again, answered %s in %s", id, AnswerText(it->second.answer), it->second.build.c_str());
        return;
    }
    if (!g_questions.Ask(id, text, GetTickCount64())) return;
    g_up = true;
    LOG("[eyes] %s: asked, %s", id, text.c_str());
}

bool Visible() { return kDevTools && g_up.load(std::memory_order_relaxed); }

bool OnKey(int vk) {
    if constexpr (!kDevTools) return false;
    if (!Visible()) return false;
    const Answer a = vk == VK_F1 ? Answer::yes : vk == VK_F2 ? Answer::no : vk == VK_F4 ? Answer::unsure : Answer::none;
    Questions::Item what;
    if (a == Answer::none) return false;
    {
        std::lock_guard lock(g_mutex);
        if (!g_questions.Give(a, &what)) return false;
        KeepAnswer(what.id, a);
    }
    LOG("[eyes] %s: %s, %s", what.id.c_str(), AnswerText(a), what.text.c_str());
    return true;
}

void Draw() {
    if constexpr (!kDevTools) return;
    if (!Visible()) return;
    std::string text;
    Questions::Item gone;
    {
        std::lock_guard lock(g_mutex);
        const Questions::Item* now = g_questions.Current(GetTickCount64(), &gone);
        if (now) text = now->text;
        g_up = now != nullptr;
    }
    if (!gone.id.empty()) LOG("[eyes] %s: %s, %s", gone.id.c_str(), AnswerText(Answer::none), gone.text.c_str());
    if (text.empty()) return;
    const float f = ImGui::GetFontSize();
    ImGui::SetNextWindowPos({ImGui::GetIO().DisplaySize.x * 0.5f, f * 3}, ImGuiCond_Always, {0.5f, 0});
    ImGui::SetNextWindowBgAlpha(0.85f);
    if (ImGui::Begin("##question", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                                                ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_AlwaysAutoResize |
                                                ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::PushTextWrapPos(f * 30);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::TextDisabled("F1: yes     F2: no     F4: not sure");
    }
    ImGui::End();
}

}  // namespace ds2coop::selfcheck
