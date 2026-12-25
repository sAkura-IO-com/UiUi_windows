//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

// Dawn's prebuilt Windows binaries were compiled against a Microsoft STL that exposes the vectorized
// unsigned min/max-element helpers (__std_min_element_4u, __std_min_element_8u and
// __std_max_element_4u). Visual Studio 2026's STL (MSVC 14.50) uses different internal entry points
// and does not export those symbols, so linking webgpu_dawn.lib reports them as unresolved. These
// definitions provide the same functions over flat ranges of unsigned 32-bit and 64-bit integers.
#if defined(_MSC_VER) && _MSC_VER >= 1950
#include <cstdint>

extern "C" {
const void *__std_min_element_4u(const void *first, const void *last) {
    const auto *begin = static_cast<const uint32_t *>(first);
    const auto *end = static_cast<const uint32_t *>(last);
    if (begin == end) {
        return end;
    }
    const uint32_t *smallest = begin;
    for (++begin; begin != end; ++begin) {
        if (*begin < *smallest) {
            smallest = begin;
        }
    }
    return smallest;
}

const void *__std_min_element_8u(const void *first, const void *last) {
    const auto *begin = static_cast<const uint64_t *>(first);
    const auto *end = static_cast<const uint64_t *>(last);
    if (begin == end) {
        return end;
    }
    const uint64_t *smallest = begin;
    for (++begin; begin != end; ++begin) {
        if (*begin < *smallest) {
            smallest = begin;
        }
    }
    return smallest;
}

const void *__std_max_element_4u(const void *first, const void *last) {
    const auto *begin = static_cast<const uint32_t *>(first);
    const auto *end = static_cast<const uint32_t *>(last);
    if (begin == end) {
        return end;
    }
    const uint32_t *largest = begin;
    for (++begin; begin != end; ++begin) {
        if (*begin > *largest) {
            largest = begin;
        }
    }
    return largest;
}
}
#endif
