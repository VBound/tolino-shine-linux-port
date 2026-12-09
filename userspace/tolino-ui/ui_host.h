/* PC backend for ui.c, see ui_host.c */
#ifndef TOLINO_UI_HOST_H
#define TOLINO_UI_HOST_H
#include <stdint.h>

int  host_init(int *w, int *h, int *stride, uint8_t **fb);
void host_exit(void);
void host_update(int x, int y, int w, int h, int full, int du, int wait);
int  host_fd(void);
int  host_poll_timeout(int timeout_ms);
int  host_event(int *type, int *code, int *value, int *x, int *y);
void host_flush_input(void);

#endif
