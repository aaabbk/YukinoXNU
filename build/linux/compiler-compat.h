/*
 * Experimental generic-Clang build profile, not an Apple compiler replacement.
 * Generic Clang lacks XNU's proprietary allocator layout builtins. The profile
 * loses layout-based zone segregation and the pointer/data split. Its build
 * receipt MUST report this. Pointer type assertions remain real type checks.
 * Never include this implicitly in other build profiles.
 */
#ifndef YUKINO_XNU_COMPILER_COMPAT_H
#define YUKINO_XNU_COMPILER_COMPAT_H
#ifndef YUKINO_EXPERIMENTAL_CLANG
#error "this compatibility profile requires an explicit build selection"
#endif
#if !__has_builtin(__builtin_xnu_type_signature)
/* Unknown layout is conservatively mixed pointer/data, never data-only.
 * All types share this placeholder signature: it provides no type isolation.
 * An empty signature plus data-only classification empties XNU's variable
 * typed-allocation table and crashes its bootstrap initialization. */
#define __builtin_xnu_type_signature(T) "3"
#ifdef __cplusplus
template <class T> struct yukino_type_summary {
    static constexpr unsigned long value = (__is_arithmetic(T) || __is_enum(T)) ? (1UL << 2) : (1UL << 3);
};
template <class T, __SIZE_TYPE__ N> struct yukino_type_summary<T[N]> : yukino_type_summary<T> {};
#define __builtin_xnu_type_summary(T) (yukino_type_summary<T>::value)
template <class T> struct yukino_pointee;
template <class T> struct yukino_pointee<T *> { using type = T; };
#define YUKINO_POINTEE(P) typename yukino_pointee<__typeof__(P)>::type
#define __builtin_xnu_types_compatible(A, B) (__is_same(A, B))
#else
/* C has no reflection over record members. Only scalar arithmetic types are
 * known data; pointer/array/record layouts remain conservatively mixed. */
#define YUKINO_CLASSIFY(T) __builtin_classify_type(*(T *)0)
#define __builtin_xnu_type_summary(T) \
    ((YUKINO_CLASSIFY(T) == 1 || YUKINO_CLASSIFY(T) == 8 || YUKINO_CLASSIFY(T) == 9) ? (1UL << 2) : (1UL << 3))
#define YUKINO_POINTEE(P) __typeof__(*(P))
#define __builtin_xnu_types_compatible(A, B) (__builtin_types_compatible_p(A, B))
#endif
#else
#ifdef __cplusplus
/* Apple clang has the proprietary type builtins, so the C fallback below is
 * what it would take; but IOLib.h applies YUKINO_POINTEE to void * and
 * "*void" is an error under -Werror. The C++ form never dereferences. */
template <class T> struct yukino_pointee;
template <class T> struct yukino_pointee<T *> { using type = T; };
#define YUKINO_POINTEE(P) typename yukino_pointee<__typeof__(P)>::type
#else
#define YUKINO_POINTEE(P) __typeof__(*(P))
#endif
#endif
#endif

/* C23 counted-leading/trailing-zeros builtins. clang 18 has neither, and 12377's
 * osfmk/kern/bits.h uses them, so supply the same two-argument contract: the
 * value, then the answer for zero. */
#ifndef __has_builtin
#define __has_builtin(x) 0
#endif
#if !__has_builtin(__builtin_clzg)
#define __builtin_clzg(x, ...) ({ __typeof__(x) yukino_clzg_ = (x); \
        yukino_clzg_ ? __builtin_clzll((unsigned long long)yukino_clzg_) : (__VA_ARGS__); })
#endif
#if !__has_builtin(__builtin_ctzg)
#define __builtin_ctzg(x, ...) ({ __typeof__(x) yukino_ctzg_ = (x); \
        yukino_ctzg_ ? __builtin_ctzll((unsigned long long)yukino_ctzg_) : (__VA_ARGS__); })
#endif
