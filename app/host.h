// Shared between the bridge files.
#import <AppKit/AppKit.h>
NSString *fondo_string(const uint8_t *s, size_t n);
void fondo_wake(void);                   // ends the current wait
void fondo_signal(void);                 // the same, and the signals are read again
NSView *fondo_view(uint32_t ident);      // the page of a display
uint32_t fondo_display_of(NSView *web);  // and back
NSView *fondo_web_view(NSRect frame);    // a new page for one display
void fondo_show_web(void);               // gives every display a page
