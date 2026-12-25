// What the files of the bridge share.
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

/// Why the last call failed.
extern NSString *bloqueo_error;

static inline NSString *bloqueo_text(const uint8_t *s, size_t n) {
    return [[NSString alloc] initWithBytes:s length:n encoding:NSUTF8StringEncoding] ?: @"";
}

/// Marks what the numbers of a picture mean: BT.709, or BT.709 with the curve of sRGB.
void bloqueo_tag(CVPixelBufferRef b, BOOL srgb);
