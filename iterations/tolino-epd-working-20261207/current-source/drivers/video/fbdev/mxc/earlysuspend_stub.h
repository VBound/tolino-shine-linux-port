#ifndef _EARLYSUSPEND_STUB_H
#define _EARLYSUSPEND_STUB_H
#define EARLY_SUSPEND_MODE_NORMAL 0
#define EARLY_SUSPEND_MODE_BLANK_SCREEN 1
#define EARLY_SUSPEND_LEVEL_DISABLE_FB 50
struct early_suspend {
    void (*suspend)(struct early_suspend *h);
    void (*resume)(struct early_suspend *h);
    int level;
    int pm_mode;
};
static inline void register_early_suspend(struct early_suspend *h) { }
static inline void unregister_early_suspend(struct early_suspend *h) { }
#endif
