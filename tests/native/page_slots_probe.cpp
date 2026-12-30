#include "../../src/world/page_slots.hpp"
#include <cassert>

int main() {
    venn::PageSlots pages(4);
    for (unsigned cycle = 0; cycle < 1000; ++cycle) {
        for (unsigned i = 0; i < 4; ++i) {
            const auto request = pages.request(i);
            assert(pages.commit(request,i));
            assert(!pages.commit(request,i+4));
            assert(pages[i] == i);
        }
        assert(!pages.commit(pages.request(1),0));
        assert(pages[1] == 1);
        assert(pages.commit(pages.request(1),7));
        const auto late = pages.request(1);
        for (unsigned i = 0; i < 4; ++i) pages.reset(i);
        assert(!pages.commit(late,8));
        assert(!pages.usage().active && pages.size() == 4);
    }
    const auto stats = pages.usage();
    assert(stats.expansions == 4 && stats.stale == 5000 && stats.resets == 5000 && stats.saturated == 1000);
    venn::PageSlots small(1);
    assert(small.commit(small.request(0),1));
    assert(!small.commit(small.request(1),2));
    assert(small.size() == 1 && small[0] == 1);
}
