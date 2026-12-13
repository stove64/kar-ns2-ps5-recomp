// SPDX-License-Identifier: GPL-3.0-or-later
// PS5 build only: included before every source of a PS5 build (-include ps5_prelude.h), for what the
// payload SDK's C++ library (libc++ 18) lacks and the runtime uses.
#pragma once
// FreeBSD's <sys/endian.h> defines bswap16/32/64 as macros, which break the lifter's inline functions of the same
// names (nxrecomp/ctx.h). Take it in once here and drop the macros; its include guard keeps them out afterwards.
#include <sys/endian.h>
#undef bswap16
#undef bswap32
#undef bswap64
#ifdef __cplusplus
#include <atomic>
#include <cstdio>
#include <type_traits>

#if !defined(__cpp_lib_atomic_ref)
// std::atomic_ref (C++20, libc++ 19): the members the runtime uses, on the compiler's atomic builtins.
namespace std {
template <class T>
class atomic_ref {
    static_assert(is_trivially_copyable_v<T>);
    T* p_;
    static constexpr int order(memory_order m) {
        switch (m) {
            case memory_order_relaxed: return __ATOMIC_RELAXED;
            case memory_order_consume: return __ATOMIC_CONSUME;
            case memory_order_acquire: return __ATOMIC_ACQUIRE;
            case memory_order_release: return __ATOMIC_RELEASE;
            case memory_order_acq_rel: return __ATOMIC_ACQ_REL;
            default: return __ATOMIC_SEQ_CST;
        }
    }

public:
    using value_type = T;
    static constexpr size_t required_alignment = alignof(T);
    static constexpr bool is_always_lock_free = __atomic_always_lock_free(sizeof(T), 0);
    explicit atomic_ref(T& object) noexcept : p_(&object) {}
    atomic_ref(const atomic_ref&) noexcept = default;
    atomic_ref& operator=(const atomic_ref&) = delete;
    T load(memory_order m = memory_order_seq_cst) const noexcept {
        T v;
        __atomic_load(p_, &v, order(m));
        return v;
    }
    void store(T v, memory_order m = memory_order_seq_cst) const noexcept { __atomic_store(p_, &v, order(m)); }
    operator T() const noexcept { return load(); }
    T operator=(T v) const noexcept {
        store(v);
        return v;
    }
    T exchange(T v, memory_order m = memory_order_seq_cst) const noexcept {
        T old;
        __atomic_exchange(p_, &v, &old, order(m));
        return old;
    }
    bool compare_exchange_strong(T& expected, T desired, memory_order m = memory_order_seq_cst) const noexcept {
        return __atomic_compare_exchange(p_, &expected, &desired, false, order(m),
                                         m == memory_order_acq_rel ? __ATOMIC_ACQUIRE
                                         : m == memory_order_release ? __ATOMIC_RELAXED : order(m));
    }
    bool compare_exchange_weak(T& expected, T desired, memory_order m = memory_order_seq_cst) const noexcept {
        return __atomic_compare_exchange(p_, &expected, &desired, true, order(m),
                                         m == memory_order_acq_rel ? __ATOMIC_ACQUIRE
                                         : m == memory_order_release ? __ATOMIC_RELAXED : order(m));
    }
    template <class U = T, class = enable_if_t<is_integral_v<U>>>
    T fetch_add(T v, memory_order m = memory_order_seq_cst) const noexcept { return __atomic_fetch_add(p_, v, order(m)); }
    template <class U = T, class = enable_if_t<is_integral_v<U>>>
    T fetch_sub(T v, memory_order m = memory_order_seq_cst) const noexcept { return __atomic_fetch_sub(p_, v, order(m)); }
    template <class U = T, class = enable_if_t<is_integral_v<U>>>
    T fetch_or(T v, memory_order m = memory_order_seq_cst) const noexcept { return __atomic_fetch_or(p_, v, order(m)); }
    template <class U = T, class = enable_if_t<is_integral_v<U>>>
    T fetch_and(T v, memory_order m = memory_order_seq_cst) const noexcept { return __atomic_fetch_and(p_, v, order(m)); }
};
}  // namespace std
#endif
// _wfopen: MSVC's stdio has it; here it opens the UTF-8 form of the path (ps5/compat/win32_files.cpp).
FILE* _wfopen(const wchar_t* path, const wchar_t* mode);
FILE* _wfopen(const char* path, const wchar_t* mode);
#endif
