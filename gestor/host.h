// Shared by the `host_*.m` files. Everything runs on the main thread unless a comment says otherwise.
#import <AppKit/AppKit.h>

// Kinds of event, as `Desktop.next` in `host.blood` reads them.
enum {
    GestorMessage = 1, GestorWanted, GestorMenu, GestorHotkey, GestorClosed, GestorDropped, GestorDragging,
    GestorActivated, GestorDisplays, GestorQuit, GestorPicked, GestorPageLost,
};

// Queues an event for `gestor_event_next`.
void gestor_post(int kind, uint64_t number, NSData *payload);
// Ends `gestor_app_wait`. Any thread.
void gestor_wake(void);
NSString *gestor_text(const uint8_t *bytes, size_t len);
// The parts of `len` bytes that each end in a zero byte.
NSArray<NSString *> *gestor_parts(const uint8_t *bytes, size_t len);
// The strings, each followed by a zero byte.
NSData *gestor_joined(NSArray<NSString *> *parts);
// Copies at most `cap` bytes of `s`; returns how many.
uint64_t gestor_copy(NSString *s, uint8_t *out, size_t cap);
