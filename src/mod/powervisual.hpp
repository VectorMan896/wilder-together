#pragma once
#include <cstddef>

namespace ds2coop::abilities::fx::native {
// Only the game constructs, grows and clears the lists of intrusive weak handles.
// Keep their storage stable for the process lifetime. Never borrow an actor's
// active lists: stopping our power must not interrupt ordinary game effects.
struct List {
    int count, capacity;
    void* handles;
};
struct Collection {
    void* target;
    void* resource;
    int count, capacity;
    List* lists;
};
static_assert(sizeof(List) == 16 && offsetof(Collection, lists) == 0x18);

}  // namespace ds2coop::abilities::fx::native
