// Video textures. Media Foundation is not here yet: opening one fails and says so.
#include "grafica_win.h"

uint32_t grafica_video(uint64_t host, const uint8_t *bytes, size_t n, uint32_t *width, uint32_t *height, double *seconds) {
    (void)bytes; (void)n; (void)width; (void)height; (void)seconds;
    grafica_failed(G(host), "videos inside of textures do not work on Windows yet");
    return 0;
}

int32_t grafica_video_start(uint64_t host, uint32_t ident, uint32_t texture, uint32_t width, uint32_t height) {
    (void)ident; (void)texture; (void)width; (void)height;
    return grafica_failed(G(host), "not a new video");
}

void grafica_video_request(uint64_t host, uint32_t ident, double seconds) { (void)host; (void)ident; (void)seconds; }
int32_t grafica_video_started(uint64_t host, uint32_t ident) { (void)host; (void)ident; return 0; }
void grafica_videos_wait(uint64_t host) { (void)host; }
void grafica_video_free(uint64_t host, uint32_t ident) { (void)host; (void)ident; }
void grafica_videos_show(GGpu *g) { (void)g; }
void grafica_videos_end(GGpu *g) { (void)g; }
