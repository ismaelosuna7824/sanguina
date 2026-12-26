// Text in the code pages of Windows.
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>

// The page for old programs in the country of this Windows. Not `CP_OEMCP`: in a program whose own page is UTF-8,
// as its manifest may say, that is UTF-8 too.
static UINT oem_page(void) {
    DWORD page = 0;
    int n = GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT, LOCALE_IDEFAULTCODEPAGE | LOCALE_RETURN_NUMBER, (WCHAR *)&page, sizeof page / sizeof(WCHAR));
    return n ? page : CP_OEMCP;
}

// Writes `raw`, text of the code page `page`, to `out` as UTF-8; returns its length, 0 when it is no such text.
// The page 0 is the one for old programs.
uint64_t ventanas_page_text(uint32_t page, const uint8_t *raw, size_t len, uint8_t *out, size_t cap) {
    if (!len || len > 65535 || cap > INT32_MAX) return 0;
    WCHAR *wide = malloc(len * sizeof *wide);
    if (!wide) return 0;
    int n = MultiByteToWideChar(page ? page : oem_page(), MB_ERR_INVALID_CHARS, (const char *)raw, (int)len, wide, (int)len);
    n = n > 0 ? WideCharToMultiByte(CP_UTF8, 0, wide, n, (char *)out, (int)cap, NULL, NULL) : 0;
    free(wide);
    return n > 0 ? (uint64_t)n : 0;
}
