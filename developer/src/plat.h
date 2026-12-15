/* Platform layer: implemented by fw.c (camera) and by host/sim.c (PC simulator). */
#pragma once
typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8; typedef int i32; typedef short i16;
#define SCR_W 720
#define SCR_H 480
void *p_memcpy(void *d, const void *s, u32 n);
void *p_memset(void *d, int c, u32 n);
u32   p_ticks(void);                         /* milliseconds */
int   p_file_read(const char *path, void *dst, u32 max);     /* bytes or <0 */
int   p_file_write(const char *path, const void *src, u32 len);
int   p_file_write_all(const char *path, const void *src, u32 len);  /* b29b: chunks it (fs_write can come back short) */
int   p_fopen(const char *path);                             /* one sequential read stream at a time: 0 = ok */
int   p_fread(void *dst, u32 len); void p_fclose(void);
int   p_fseek(u32 off);                                      /* position the open stream (from the start); 0 = ok */
int   p_fsize(void);                                         /* b25: size of the open stream, -1 unknown */
int   p_file_remove(const char *path);                       /* 0 = removed (fs_remove 0x2da8a6) */
/* memory (build 2, README "Memory"): FAR = the free tail of the firmware image below the SD monitor (0x7dd300..0x800000,
 * never referenced by the firmware, NOLOAD: not part of NOVA.BIN, contents undefined at start); p_lease = a block of
 * the firmware's variable memory pool 3 while NOVA's menu is open (refused while recording or when the pool would keep
 * less than 128 KiB free); give it back with p_unlease before the menu closes. */
#ifdef __arm__
#define FAR __attribute__((section(".far")))
#else
#define FAR
#endif
void *p_lease(u32 size); void p_unlease(void *p);
u32   p_peek32(u32 addr); u16 p_peek16(u32 addr); u8 p_peek8(u32 addr);
void  p_poke32(u32 addr, u32 v); void p_poke16(u32 addr, u16 v); void p_poke8(u32 addr, u8 v);
void  p_code_patch(u32 addr, const u8 *bytes, u32 n);        /* write to the firmware image + cache flush */
u32   p_call(u32 fn, u32 a0, u32 a1, u32 a2, u32 a3);        /* call a firmware function (bit 0 = Thumb) */
int   p_ui_call(u32 fn, u32 a0, u32 a1, u32 a2, u32 a3);     /* queue a call for the camera's UI task (setters must run there); <0 = unavailable */
int   p_cinelike(int on);                                    /* Cinelike D / V in the native Photo Style menu; returns state or <0 */
int   p_touch_enable(int on);                                /* route the touch panel to NOVA while it is open */                                 /* -1 = off; Fn slot that opens NOVA */
void  p_log(const char *s);
void  p_key_inject(u32 raw_mask);                            /* buttons the camera should see as held (0 = none) */
void  p_block_flip(int on);
/* shooting state (addresses from map/shooting-state.md): text of the current exposure etc. for NOVA's own info bar */
int   p_plain_shooting(void);                                /* 1 = the camera shows its plain recording screen (no menu, no playback) */
void  p_state_text(int what, char *dst);                     /* 0 mode, 1 shutter, 2 aperture, 3 EC, 4 shots/rec time, 5 clock */
u32   p_rtc_ymd(void);                                       /* YYYYMMDD from camera RTC */
int   p_recording(void); int p_battery_bars(void);
void *p_scratch(u32 *len);                                   /* large work buffer (the band buffer); valid only between frames, NOVA task */
int   p_arena_free(void);                                    /* 1 = the big work memory is ours to use: plain live view, not recording */
int   p_ip_hook(int on);                                     /* install / remove the image-processing push hook; returns state */
u32   p_ip_calls(void);                                  /* stop the firmware presenting its own UI frames */
/* key bits as seen by the mod (firmware raw mask, v1.2) */
enum { K_HALF = 0x01, K_UP = 0x08, K_DOWN = 0x10, K_RIGHT = 0x20, K_LEFT = 0x40, K_FN2 = 0x80, K_PLAY = 0x100,
       K_AFAE = 0x400, K_DISP = 0x800, K_MENU = 0x1000, K_MOVIE = 0x2000, K_DIAL = 0x8000, K_FN1 = 0x80000 };
