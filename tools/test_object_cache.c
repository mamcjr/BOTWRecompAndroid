#include <assert.h>
#include <stdio.h>
#include "nvn/vulkan/object_cache.h"

int main(void) {
    VkObjectCache cache = {0};
    enum { N = 20000 };
    static int objects[N];
    // More distinct entries than both former fixed limits, including colliding buckets.
    for (int i = 0; i < N; i++) {
        uint64_t key = (uint64_t)(i + 1) << 16;
        VkObjectEntry *entry = vk_object_slot(&cache, key);
        assert(!entry->object);
        objects[i] = i;
        entry->object = &objects[i];
    }
    assert(cache.count == N);
    for (int i = N - 1; i >= 0; i--) {
        VkObjectEntry *entry = vk_object_slot(&cache, (uint64_t)(i + 1) << 16);
        assert(entry->object == &objects[i]);
        assert(*(int *)entry->object == i);
    }
    assert(cache.count == N);
    free(cache.entries);

    // A hit at the 75% growth threshold must not allocate or rehash the index.
    VkObjectCache threshold = {0};
    static int threshold_objects[768];
    for (int i = 0; i < 768; i++) {
        VkObjectEntry *entry = vk_object_slot(&threshold, (uint64_t)i + 1);
        threshold_objects[i] = i;
        entry->object = &threshold_objects[i];
    }
    assert(threshold.capacity == 1024 && threshold.count == 768);
    VkObjectEntry *entries_before_hit = threshold.entries;
    VkObjectEntry *hit = vk_object_slot(&threshold, 1);
    assert(hit->object == &threshold_objects[0]);
    assert(threshold.entries == entries_before_hit);
    assert(threshold.capacity == 1024 && threshold.count == 768);

    // A miss at the same threshold still grows before inserting.
    VkObjectEntry *miss = vk_object_slot(&threshold, 769);
    assert(threshold.entries != entries_before_hit);
    assert(threshold.capacity == 2048 && threshold.count == 769);
    assert(!miss->object);
    free(threshold.entries);
    puts("PASS: 20000 cache entries, collisions, growth and stable object pointers");
    return 0;
}
