// What Blood calls: see host.blood. Handles are 0 when the call failed, and statuses are negative; `trailer_message`
// then says why. Everything runs on the main thread.
#pragma once
#import <Foundation/Foundation.h>

extern NSString *trailer_error;
static inline NSString *trailer_text(const uint8_t *s, size_t n) { return [[NSString alloc] initWithBytes:s length:n encoding:NSUTF8StringEncoding] ?: @""; }
