#pragma once
// Two ways a feature says whether it works (the owner, 2026-12-29): by itself where the code can tell, else by asking the player.
//   Auto: "[check] ID: PASS, what was seen" or "[check] ID: FAIL, ...": once per result, again only when the result changes.
//   Ask:  one question on the screen, right after the thing happened, answered with a key: "[eyes] ID: YES, the question".
//         The answers are kept in ds2coop-eyes.txt beside the game (AskAgain); a deleted line is asked again.
// ID is the entry in docs/tests.json, whose patterns name these lines ("[check] deer-gone: PASS", "[eyes] deer-gone: YES").
// Ask only what no value in either game can tell (does it look or sound right). The players' edition asks nothing.
#include <cstddef>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <utility>

namespace ds2coop::selfcheck {

enum class Answer { yes, no, unsure, none };
inline constexpr const char* AnswerText(Answer a) {
    return a == Answer::yes ? "YES" : a == Answer::no ? "NO" : a == Answer::unsure ? "NOT SURE" : "no answer";
}

// Whether a question answered in an earlier run is asked again: never after a yes, else once in each new build (it may be fixed there).
inline constexpr bool AskAgain(Answer last, bool same_build) { return last == Answer::none || (last != Answer::yes && !same_build); }

// The rules, without the game: one question at a time, each ID once per run (again after "no answer", at most 3 times).
class Questions {
public:
    static constexpr unsigned long long kShowMs = 45000;  // on the screen
    static constexpr unsigned long long kStaleMs = 60000;  // waited behind another: too late to remember
    static constexpr std::size_t kWaiting = 4;
    struct Item {
        std::string id, text;
        unsigned long long asked = 0, shown = 0;
    };

    bool Ask(const std::string& id, const std::string& text, unsigned long long now) {
        if (id.empty() || done_.contains(id) || asked_[id] >= 3 || items_.size() > kWaiting) return false;
        for (const Item& i : items_)
            if (i.id == id) return false;
        items_.push_back({id, text, now, 0});
        ++asked_[id];
        return true;
    }
    // The one on the screen now, or null. `gone`: one that ran out, to be logged.
    const Item* Current(unsigned long long now, Item* gone) {
        while (!items_.empty()) {
            Item& i = items_.front();
            if (!i.shown && now - i.asked <= kStaleMs) i.shown = now;
            if (i.shown && now - i.shown < kShowMs) return &i;
            if (gone) *gone = i;
            items_.pop_front();
            if (gone) return items_.empty() ? nullptr : Current(now, nullptr);
        }
        return nullptr;
    }
    bool Give(Answer a, Item* what) {
        if (items_.empty() || !items_.front().shown) return false;
        *what = std::move(items_.front());
        items_.pop_front();
        if (a != Answer::none) done_.insert(what->id);
        return true;
    }

private:
    std::deque<Item> items_;
    std::map<std::string, int> asked_;
    std::set<std::string> done_;
};

// Any thread. printf format.
void Auto(const char* id, bool ok, const char* fmt, ...);
void Ask(const char* id, const char* fmt, ...);
// The window's thread: a key while no menu is open. True when it answered a question.
bool OnKey(int vk);
bool Visible();  // a question is up
void Draw();     // the drawing thread, inside a frame of ImGui

}  // namespace ds2coop::selfcheck
