// Fonts: DirectWrite answers metrics and draws glyphs where Blood says. Its headers are only for
// C++, so the few methods that are used are called by their place in the interface.
#include "grafica_win.h"
#include <math.h>

// These mirror the structs of the same name in host.blood.
typedef struct { uint32_t glyph; float advance, x, y, width, height; } GraficaGlyph;
typedef struct { uint32_t font, glyph; float x, y; } GraficaPlaced;

typedef struct { UINT16 units, ascent, descent; INT16 gap; UINT16 cap, x; INT16 under; UINT16 under_size; INT16 strike; UINT16 strike_size; } FontMetrics;
typedef struct { INT32 left; UINT32 advance; INT32 right, top; UINT32 advance_height; INT32 bottom, origin; } GlyphMetrics;
typedef struct { void *face; FLOAT size; UINT32 count; const UINT16 *glyphs; const FLOAT *advances; const void *offsets; BOOL sideways; UINT32 level; } GlyphRun;

static const GUID IID_Factory5 = {0x958DB99A, 0xBE2A, 0x4F09, {0xAF, 0x7D, 0x65, 0x18, 0x98, 0x03, 0xD1, 0xD3}};

// The method at a place of an interface.
#define METHOD(o, i) ((*(void ***)(o))[i])
// IDWriteFactory5
#define CreateFontFileReference(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, const WCHAR *, const FILETIME *, void **))METHOD(o, 7))(o, __VA_ARGS__)
#define CreateFontFace(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, int, UINT32, void *const *, UINT32, int, void **))METHOD(o, 9))(o, __VA_ARGS__)
#define RegisterFontFileLoader(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, void *))METHOD(o, 13))(o, __VA_ARGS__)
#define UnregisterFontFileLoader(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, void *))METHOD(o, 14))(o, __VA_ARGS__)
#define CreateGlyphRunAnalysis(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, const GlyphRun *, const void *, int, int, int, int, FLOAT, FLOAT, void **))METHOD(o, 31))(o, __VA_ARGS__)
#define CreateInMemoryFontFileLoader(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, void **))METHOD(o, 44))(o, __VA_ARGS__)
// IDWriteInMemoryFontFileLoader
#define CreateInMemoryFontFileReference(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, void *, const void *, UINT32, IUnknown *, void **))METHOD(o, 4))(o, __VA_ARGS__)
// IDWriteFontFile
#define Analyze(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, BOOL *, int *, int *, UINT32 *))METHOD(o, 5))(o, __VA_ARGS__)
// IDWriteFontFace
#define GetMetrics(o, ...) ((void(STDMETHODCALLTYPE *)(void *, FontMetrics *))METHOD(o, 8))(o, __VA_ARGS__)
#define GetDesignGlyphMetrics(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, const UINT16 *, UINT32, GlyphMetrics *, BOOL))METHOD(o, 10))(o, __VA_ARGS__)
#define GetGlyphIndices(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, const UINT32 *, UINT32, UINT16 *))METHOD(o, 11))(o, __VA_ARGS__)
#define TryGetFontTable(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, UINT32, const void **, UINT32 *, void **, BOOL *))METHOD(o, 12))(o, __VA_ARGS__)
#define ReleaseFontTable(o, ...) ((void(STDMETHODCALLTYPE *)(void *, void *))METHOD(o, 13))(o, __VA_ARGS__)
// IDWriteGlyphRunAnalysis
#define GetAlphaTextureBounds(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, int, RECT *))METHOD(o, 3))(o, __VA_ARGS__)
#define CreateAlphaTexture(o, ...) ((HRESULT(STDMETHODCALLTYPE *)(void *, int, const RECT *, BYTE *, UINT32))METHOD(o, 4))(o, __VA_ARGS__)

enum { NATURAL_SYMMETRIC = 5, MEASURING_NATURAL = 0, GRID_FIT_DISABLED = 1, GRAYSCALE = 1, ALIASED_1X1 = 0 };

struct GFonts {
    HMODULE library;
    void *factory, *loader;
    uint8_t *scratch;             // the coverage of a glyph
    size_t scratch_n;
};

typedef struct { GObject o; void *face; float units; } GFont;

void grafica_font_end(void *font) {
    GFont *f = font;
    RELEASE(f->face);
    free(f);
}

void grafica_fonts_end(GGpu *g) {
    GFonts *f = g->fonts;
    if (!f) return;
    if (f->factory && f->loader) UnregisterFontFileLoader(f->factory, f->loader);
    RELEASE(f->loader);
    RELEASE(f->factory);
    if (f->library) FreeLibrary(f->library);
    free(f->scratch);
    free(f);
    g->fonts = NULL;
}

// DirectWrite, opened for the first font.
static GFonts *fonts(GGpu *g) {
    if (g->fonts) return g->fonts;
    if (!(g->fonts = calloc(1, sizeof *g->fonts))) return NULL;
    GFonts *f = g->fonts;
    f->library = LoadLibraryExW(L"dwrite.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HRESULT(WINAPI *create)(int, REFIID, void **) = f->library ? (void *)GetProcAddress(f->library, "DWriteCreateFactory") : NULL;
    if (create && SUCCEEDED(create(0, &IID_Factory5, &f->factory)) && SUCCEEDED(CreateInMemoryFontFileLoader(f->factory, &f->loader)) &&
        SUCCEEDED(RegisterFontFileLoader(f->factory, f->loader))) return f;
    grafica_fonts_end(g);
    return NULL;
}

// Takes the file.
static uint32_t add_font(GGpu *g, void *file) {
    BOOL supported = FALSE;
    int kind = 0, face_kind = 0;
    UINT32 faces = 0;
    void *face = NULL;
    HRESULT hr = file ? Analyze(file, &supported, &kind, &face_kind, &faces) : E_FAIL;
    if (SUCCEEDED(hr) && (!supported || !faces)) hr = E_FAIL;
    if (SUCCEEDED(hr)) hr = CreateFontFace(g->fonts->factory, face_kind, 1, &file, 0, 0, &face);
    RELEASE(file);
    FontMetrics m = {0};
    if (SUCCEEDED(hr)) GetMetrics(face, &m);
    GFont *f = m.units ? calloc(1, sizeof *f) : NULL;
    if (!f) {
        RELEASE(face);
        grafica_failed(g, "Windows cannot read this font");
        return 0;
    }
    f->face = face;
    f->units = m.units;
    return grafica_add(g, f, K_FONT);
}

uint32_t grafica_font(uint64_t host, const uint8_t *bytes, size_t n) {
    GGpu *g = G(host);
    void *file = NULL;
    if (!n || n > UINT32_MAX || !fonts(g)) { grafica_failed(g, "Windows cannot read this font"); return 0; }
    // Without an owner it copies the bytes.
    CreateInMemoryFontFileReference(g->fonts->loader, g->fonts->factory, bytes, (UINT32)n, NULL, &file);
    return add_font(g, file);
}

// Blood asks for fonts where macOS has them. The name of the file is what counts here: a font that both
// systems have is in the folder of Windows, and the ones that only macOS has are others there.
static const WCHAR *const OTHERS[][2] = {{L"Geneva.ttf", L"segoeui.ttf"}, {L"Hiragino Sans GB.ttc", L"msyh.ttc"}, {L"STHeiti Medium.ttc", L"YuGothM.ttc"},
    {L"AppleSDGothicNeo.ttc", L"malgun.ttf"}, {L"Arial Unicode.ttf", L"msgothic.ttc"}, {L"Songti.ttc", L"seguisym.ttf"}};

uint32_t grafica_font_file(uint64_t host, const uint8_t *path, size_t n) {
    GGpu *g = G(host);
    WCHAR name[1024], full[1400];
    int len = n && n < 1024 ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)path, (int)n, name, 1023) : 0;
    if (len <= 0) { grafica_failed(g, "no such font"); return 0; }
    name[len] = 0;
    const WCHAR *file_name = wcsrchr(name, L'/');
    file_name = file_name ? file_name + 1 : name;
    // The same name in the other folders of macOS would be the same file.
    if (!*file_name || wcspbrk(file_name, L"\\/:") || !wcsncmp(name, L"/Library/", 9)) { grafica_failed(g, "no such font"); return 0; }
    for (size_t i = 0; i < sizeof OTHERS / sizeof *OTHERS; i++) if (!wcscmp(file_name, OTHERS[i][0])) file_name = OTHERS[i][1];
    UINT at = GetWindowsDirectoryW(full, MAX_PATH);
    swprintf(full + at, 1400 - at, L"\\Fonts\\%ls", file_name);
    DWORD kind = GetFileAttributesW(full);
    if (kind == INVALID_FILE_ATTRIBUTES || kind & FILE_ATTRIBUTE_DIRECTORY || !fonts(g)) { grafica_failed(g, "no such font"); return 0; }
    void *file = NULL;
    CreateFontFileReference(g->fonts->factory, full, NULL, &file);
    return add_font(g, file);
}

// Copies the start of a table and returns its whole length, 0 when the font has none.
uint64_t grafica_font_table(uint64_t host, uint32_t ident, uint32_t tag, uint8_t *out, size_t cap) {
    GFont *f = find(G(host), ident, K_FONT);
    const void *bytes = NULL;
    void *held = NULL;
    UINT32 n = 0;
    BOOL exists = FALSE;
    if (!f || FAILED(TryGetFontTable(f->face, __builtin_bswap32(tag), &bytes, &n, &held, &exists))) return 0;
    if (exists) memcpy(out, bytes, MIN(n, cap));
    ReleaseFontTable(f->face, held);
    return exists ? n : 0;
}

// Glyph, advance and outline box of each character, in pixels with y up.
int32_t grafica_glyphs(uint64_t host, uint32_t ident, float px, const uint32_t *chars, size_t n, GraficaGlyph *out, size_t cap) {
    GFont *f = find(G(host), ident, K_FONT);
    if (!f || cap < n) return -1;
    float k = px / f->units;
    for (size_t i = 0; i < n; i++) {
        UINT16 glyph = 0;
        GlyphMetrics m = {0};
        UINT32 c = chars[i];
        if (FAILED(GetGlyphIndices(f->face, &c, 1, &glyph)) || FAILED(GetDesignGlyphMetrics(f->face, &glyph, 1, &m, FALSE))) { out[i] = (GraficaGlyph){0}; continue; }
        float width = (float)((INT32)m.advance - m.left - m.right), height = (float)((INT32)m.advance_height - m.top - m.bottom);
        float low = (float)(m.origin - (INT32)m.advance_height + m.bottom);
        bool empty = width <= 0 || height <= 0;
        out[i] = (GraficaGlyph){glyph, m.advance * k, empty ? 0 : m.left * k, empty ? 0 : low * k, empty ? 0 : width * k, empty ? 0 : height * k};
    }
    return 0;
}

static void draw_glyph(GFonts *w, GFont *f, float px, const GraficaPlaced *p, int32_t width, int32_t height, uint8_t *out) {
    UINT16 glyph = (UINT16)p->glyph;
    FLOAT advance = 0;
    GlyphRun run = {f->face, px, 1, &glyph, &advance, NULL, FALSE, 0};
    void *seen = NULL;
    RECT r;
    // Without hints: strokes keep the weight of their outlines, and origins can be between pixels.
    if (fabsf(p->x) > 1e6f || fabsf(p->y) > 1e6f ||
        FAILED(CreateGlyphRunAnalysis(w->factory, &run, NULL, NATURAL_SYMMETRIC, MEASURING_NATURAL, GRID_FIT_DISABLED, GRAYSCALE, p->x, p->y, &seen))) return;
    if (SUCCEEDED(GetAlphaTextureBounds(seen, ALIASED_1X1, &r)) && r.right > 0 && r.bottom > 0 && r.left < width && r.top < height && r.right > r.left && r.bottom > r.top) {
        size_t row = (size_t)(r.right - r.left), n = row * (size_t)(r.bottom - r.top);
        if (n > w->scratch_n) {
            free(w->scratch);
            w->scratch = malloc(n);
            w->scratch_n = w->scratch ? n : 0;
        }
        if (n <= w->scratch_n && n <= UINT32_MAX && SUCCEEDED(CreateAlphaTexture(seen, ALIASED_1X1, &r, w->scratch, (UINT32)n))) {
            for (LONG y = MAX(r.top, 0); y < MIN(r.bottom, height); y++) for (LONG x = MAX(r.left, 0); x < MIN(r.right, width); x++) {
                uint8_t over = w->scratch[(size_t)(y - r.top) * row + (size_t)(x - r.left)], *to = &out[(size_t)y * (size_t)width + (size_t)x];
                *to = (uint8_t)(over + (*to * (255 - over) + 127) / 255);
            }
        }
    }
    RELEASE(seen);
}

// Coverage of glyphs whose origins are in pixels from the top left corner, y down.
int32_t grafica_draw_glyphs(uint64_t host, float px, const GraficaPlaced *glyphs, size_t n, uint32_t width, uint32_t height, uint8_t *out, size_t size) {
    GGpu *g = G(host);
    if (!width || !height || MAX(width, height) > MAX_SIDE || size != (size_t)width * height) return -1;
    for (size_t i = 0; i < n; i++) {
        GFont *f = find(g, glyphs[i].font, K_FONT);
        if (f) draw_glyph(g->fonts, f, px, &glyphs[i], (int32_t)width, (int32_t)height, out);
    }
    return 0;
}
