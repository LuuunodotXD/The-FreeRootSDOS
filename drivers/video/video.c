// drivers/video/video.c
// HAL de vídeo — detecção automática por prioridade:
//   1. Framebuffer VBE  (init lê VbeInfo de 0x7E00; falha se loader não setou VBE)
//   2. VGA modo 12h     (640×480, 16 cores — sempre disponível como fallback)
#include "video.h"

static VideoDriver *active   = 0;
static VideoDriver *drivers[4];
static int          ndrv     = 0;

void video_register(VideoDriver *d) {
    if (ndrv < 4) drivers[ndrv++] = d;
}

void video_init(void) {
    for (int i = 0; i < ndrv; i++) {
        if (!drivers[i]->init || drivers[i]->init() == 0) {
            active = drivers[i];
            return;
        }
    }
}

void video_set_mode(VideoMode m) {
    if (active && active->set_mode) active->set_mode(m);
}

const char *video_driver_name(void) {
    return active ? active->name : "nenhum";
}
