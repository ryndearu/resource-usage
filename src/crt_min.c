#define WIN32_LEAN_AND_MEAN
#include <intrin.h>
#include <stddef.h>
#include <windows.h>

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmd, int show);
void mainCRTStartup(void);

// Compiled with -fno-builtin; __stosb/__movsb lower to x64 ERMS rep stosb/movsb.
void *memset(void *dst, int val, size_t n) {
    __stosb((unsigned char *)dst, (unsigned char)val, n);
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n) {
    __movsb((unsigned char *)dst, (const unsigned char *)src, n);
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = (const unsigned char *)a;
    const unsigned char *y = (const unsigned char *)b;
    while (n--) {
        if (*x != *y) {
            return (int)*x - (int)*y;
        }
        ++x;
        ++y;
    }
    return 0;
}

size_t wcslen(const wchar_t *s) {
    size_t n = 0;
    while (s[n]) {
        ++n;
    }
    return n;
}

void mainCRTStartup(void) {
    int rc = wWinMain(GetModuleHandleW(NULL), NULL, NULL, SW_SHOWDEFAULT);
    ExitProcess((UINT)rc);
}
