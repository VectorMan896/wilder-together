#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace ds2coop::inspector {

struct Field {
    std::uint64_t initial = 0, previous = 0, value = 0, changedAt = 0;
    unsigned changes = 0, repeats = 0, lastMark = 0;
    bool noisy = false;

    bool Matches(bool hideIdle, bool repeated, bool different) const {
        return changes && (!hideIdle || !noisy) && (!repeated || repeats >= 2) && (!different || initial != value);
    }
};

// One bounded, known component. Never carry a field history across object replacement.
// A mark starts a three-second correlation window. Count each field once per window.
struct Block {
    std::uintptr_t base = 0;
    unsigned width = 0;
    std::vector<Field> fields;

    bool Sample(std::uintptr_t address, const void* data, std::size_t size, unsigned step,
                std::uint64_t now, bool learning, unsigned mark, std::uint64_t markedAt) {
        if (!address || !data || (step != 1 && step != 4 && step != 8) || !size || size > 0x2000 || size % step) {
            Clear();
            return false;
        }
        const bool reset = address != base || width != step || fields.size() != size / step;
        if (reset) {
            base = address;
            width = step;
            fields.assign(size / step, Field{});
        }
        for (std::size_t i = 0; i < fields.size(); ++i) {
            auto& f = fields[i];
            std::uint64_t v = 0;
            std::memcpy(&v, static_cast<const std::uint8_t*>(data) + i * step, step);
            if (reset || learning) {
                if (!reset && v != f.value) f.noisy = true;
                f.initial = f.previous = f.value = v;
            } else if (v != f.value) {
                f.previous = f.value;
                f.value = v;
                f.changedAt = now;
                ++f.changes;
                if (mark && mark != f.lastMark && now >= markedAt && now - markedAt <= 3000) {
                    ++f.repeats;
                    f.lastMark = mark;
                }
            }
        }
        return reset;
    }

    void Clear() {
        base = 0;
        fields.clear();
    }
};

}  // namespace ds2coop::inspector
