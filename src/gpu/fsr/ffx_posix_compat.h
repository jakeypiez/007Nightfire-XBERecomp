#pragma once
// Minimal POSIX/macOS CRT compatibility helpers force-included for third_party/fidelityfx
#ifndef _WIN32
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwchar>

#ifndef _TRUNCATE
#define _TRUNCATE ((size_t)-1)
#endif
#ifndef UNREFERENCED_PARAMETER
#define UNREFERENCED_PARAMETER(x) (void)(x)
#endif

#ifndef _countof
template <typename T, size_t N>
constexpr size_t _xbe_countof(const T (&)[N]) noexcept {
    return N;
}
#define _countof(arr) _xbe_countof(arr)
#endif

inline int wcscpy_s(wchar_t* dst, size_t dst_count, const wchar_t* src) {
    if (!dst || !dst_count) return -1;
    if (!src) {
        dst[0] = L'\0';
        return -1;
    }
    size_t i = 0;
    for (; i + 1 < dst_count && src[i] != L'\0'; i++) dst[i] = src[i];
    dst[i] = L'\0';
    return 0;
}

template <size_t N>
inline int wcscpy_s(wchar_t (&dst)[N], const wchar_t* src) {
    return wcscpy_s(dst, N, src);
}

inline int strcpy_s(char* dst, size_t dst_count, const char* src) {
    if (!dst || !dst_count) return -1;
    if (!src) {
        dst[0] = '\0';
        return -1;
    }
    size_t i = 0;
    for (; i + 1 < dst_count && src[i] != '\0'; i++) dst[i] = src[i];
    dst[i] = '\0';
    return 0;
}

template <size_t N>
inline int strcpy_s(char (&dst)[N], const char* src) {
    return strcpy_s(dst, N, src);
}

inline int strncpy_s(char* dst, size_t dst_count, const char* src, size_t count) {
    if (!dst || !dst_count) return -1;
    if (!src) {
        dst[0] = '\0';
        return -1;
    }
    size_t limit = dst_count - 1;
    if (count != _TRUNCATE && count < limit) limit = count;
    size_t i = 0;
    for (; i < limit && src[i] != '\0'; i++) dst[i] = src[i];
    dst[i] = '\0';
    return 0;
}

inline int swprintf_s(wchar_t* dst, size_t dst_count, const wchar_t* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = std::vswprintf(dst, dst_count, fmt, ap);
    va_end(ap);
    return r;
}

#endif  // !_WIN32
