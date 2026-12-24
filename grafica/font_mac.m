// Fonts: Core Text answers metrics and draws glyphs where Blood says.
#import <CoreText/CoreText.h>
#include "grafica.h"

// These mirror the structs of the same name in host.blood.
typedef struct { uint32_t glyph; float advance, x, y, width, height; } GraficaGlyph;
typedef struct { uint32_t font, glyph; float x, y; } GraficaPlaced;

@interface GFont : GObject { @public CTFontDescriptorRef face; CTFontRef sized; } @end
@implementation GFont
- (void)dealloc { if (sized) CFRelease(sized); if (face) CFRelease(face); }
@end

static uint32_t add_font(GGpu *g, CFArrayRef faces) {
    if (!faces || !CFArrayGetCount(faces)) {
        if (faces) CFRelease(faces);
        g->message = @"macOS cannot read this font";
        return 0;
    }
    GFont *f = [GFont new];
    f->face = (CTFontDescriptorRef)CFRetain(CFArrayGetValueAtIndex(faces, 0));
    CFRelease(faces);
    return grafica_add(g, f, K_FONT);
}

uint32_t grafica_font(uint64_t host, const uint8_t *bytes, size_t n) {
    @autoreleasepool { return add_font(G(host), CTFontManagerCreateFontDescriptorsFromData((__bridge CFDataRef)[NSData dataWithBytes:bytes length:n])); }
}

uint32_t grafica_font_file(uint64_t host, const uint8_t *path, size_t n) {
    @autoreleasepool {
        NSURL *url = [NSURL fileURLWithPath:text(path, n)];
        if (![NSFileManager.defaultManager isReadableFileAtPath:url.path]) { G(host)->message = @"no such font"; return 0; }
        return add_font(G(host), CTFontManagerCreateFontDescriptorsFromURL((__bridge CFURLRef)url));
    }
}

static CTFontRef sized(GFont *f, double px) {
    if (f->sized && CTFontGetSize(f->sized) == px) return f->sized;
    if (f->sized) CFRelease(f->sized);
    return f->sized = CTFontCreateWithFontDescriptor(f->face, px, NULL);
}

// Copies the start of a table and returns its whole length, 0 when the font has none.
uint64_t grafica_font_table(uint64_t host, uint32_t ident, uint32_t tag, uint8_t *out, size_t cap) {
    @autoreleasepool {
        GFont *f = find(G(host), ident, K_FONT);
        NSData *d = f ? CFBridgingRelease(CTFontCopyTable(sized(f, 16), tag, kCTFontTableOptionNoOptions)) : nil;
        memcpy(out, d.bytes, MIN(d.length, cap));
        return d.length;
    }
}

// Glyph, advance and outline box of each character, in pixels with y up.
int32_t grafica_glyphs(uint64_t host, uint32_t ident, float px, const uint32_t *chars, size_t n, GraficaGlyph *out, size_t cap) {
    @autoreleasepool {
        GFont *f = find(G(host), ident, K_FONT);
        if (!f || cap < n) return -1;
        CTFontRef font = sized(f, px);
        for (size_t i = 0; i < n; i++) {
            UniChar u[2] = {(UniChar)chars[i], 0};
            CGGlyph g[2] = {0};
            BOOL pair = chars[i] > 0xFFFF && CFStringGetSurrogatePairForLongCharacter(chars[i], u);
            CTFontGetGlyphsForCharacters(font, u, g, pair ? 2 : 1);
            CGSize advance;
            CGRect box = CTFontGetBoundingRectsForGlyphs(font, kCTFontOrientationHorizontal, g, NULL, 1);
            CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, g, &advance, 1);
            if (CGRectIsNull(box) || CGRectIsInfinite(box)) box = CGRectZero;
            out[i] = (GraficaGlyph){g[0], advance.width, box.origin.x, box.origin.y, box.size.width, box.size.height};
        }
        return 0;
    }
}

// Coverage of glyphs whose origins are in pixels from the top left corner, y down.
int32_t grafica_draw_glyphs(uint64_t host, float px, const GraficaPlaced *glyphs, size_t n, uint32_t width, uint32_t height, uint8_t *out, size_t size) {
    @autoreleasepool {
        if (!width || !height || MAX(width, height) > MAX_SIDE || size != (size_t)width * height) return -1;
        CGContextRef c = CGBitmapContextCreate(out, width, height, 8, width, NULL, (CGBitmapInfo)kCGImageAlphaOnly);
        if (!c) return -1;
        CGContextSetAllowsAntialiasing(c, true);
        CGContextSetShouldAntialias(c, true);
        // Smoothing makes strokes heavier than their outlines.
        CGContextSetAllowsFontSmoothing(c, false);
        // Tracked text has origins between pixels.
        CGContextSetAllowsFontSubpixelPositioning(c, true);
        CGContextSetShouldSubpixelPositionFonts(c, true);
        CGContextSetAllowsFontSubpixelQuantization(c, false);
        CGContextSetShouldSubpixelQuantizeFonts(c, false);
        CGContextSetGrayFillColor(c, 0, 1);
        for (size_t i = 0; i < n; i++) {
            GFont *f = find(G(host), glyphs[i].font, K_FONT);
            if (!f) continue;
            CGGlyph g = (CGGlyph)glyphs[i].glyph;
            CGPoint at = CGPointMake(glyphs[i].x, height - glyphs[i].y);
            CTFontDrawGlyphs(sized(f, px), &g, &at, 1, c);
        }
        CGContextRelease(c);
        return 0;
    }
}
