/* SPDX-License-Identifier: GPL-3.0-or-later
 * PS5 GTA VI (PPSA38500 v01.002.001) Direct 1:1 DualSense Gyro Aim + touchpad click zones.
 * - Camera hook: 0x04b97483 -> cave 0x08f6a000, RawAimState 0x0e7c2100 (48B)
 * - Pad hook:    0x084123fd -> cave 0x08f6a200, GyroPadState 0x0e7c2130 (48B),
 *                TouchMap 0x09ec8f00 (24B, unused rodata tail: readable by the game, written by this payload)
 * - Web UI:      http://<PS5-IP>:8098
 * - Stop combo:  Hold L1 + R1 + Options for 1.5s (or click Stop in Web UI)
 */
#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <time.h>
#include <unistd.h>
#include <ps5/kernel.h>
#include <ps5/klog.h>

#define GTA6_TITLE_ID       "PPSA38500"
#define GTA6_CAM_HOOK_RVA   0x04b97483ull
#define GTA6_CAM_CAVE_RVA   0x08f6a000ull
#define GTA6_CAM_STATE_RVA  0x0e7c2100ull
#define GTA6_PAD_HOOK_RVA   0x084123fdull
#define GTA6_PAD_CAVE_RVA   0x08f6a200ull
#define GTA6_PAD_STATE_RVA  0x0e7c2130ull
#define GTA6_PAD_TABLE_RVA  0x09ec8f00ull   /* rodata tail (R-- for the game); NOT .text: .text is execute-only */
/* CPad::Update's "call scePadGetTriggerEffectState" (PLT 0x08f67410; state[0]=L2, state[1]=R2).
 * The game reads the DualSense adaptive-trigger state here; hip-fire from a lowered gun waits for
 * the R2 trigger to be pushed through the resistance "wall", which an injected R2 alone never does. */
#define GTA6_TRIG_HOOK_RVA  0x08412893ull
#define GTA6_TRIG_CAVE_RVA  0x08f6a340ull
/* R2 trigger-effect state that means "pushed through the resistance wall". Measured on console
 * (player 1 CPad 0x0e063630 + 0x8c while holding the real R2 through the wall): 5. */
#define TP_R2_THROUGH_STATE 5
#define GTA6_CAM_DIR_RVA    0x0adb8a30ull
#define GTA6_DIR_INVEH_OFF  0x0c1cull
/* Found statically in camGameplayDirector update (0x1dcbd6c..0x1dcc31c): the director
 * caches the followed ped's selected weapon (weapon-info ptr + its name hash).
 * Only refreshed while on foot. Weapon-info: +0x1c name hash, +0x2c group hash. */
#define GTA6_DIR_WINFO_OFF  0x0930ull
#define GTA6_DIR_WHASH_OFF  0x0940ull
#define GTA6_WINFO_HASH_OFF 0x1cull
#define GTA6_WINFO_GROUP_OFF 0x2cull
#define HASH_WEAPON_UNARMED    0xA2719263u
#define HASH_WEAPON_FLASHLIGHT 0x8BB05FD7u
#define HASH_GROUP_MELEE       0xD49321D4u
#define HASH_GROUP_UNARMED     0xA00FC1E4u
#define GTA6_MAGIC          0x52415736u
#define GYRO_HTTP_PORT      8098
#define GYRO_CFG_PATH       "/data/ps5-gta6-gyro.ini"

#define BTN_L3              0x00000002u
#define BTN_R3              0x00000004u
#define BTN_OPTIONS         0x00000008u
#define BTN_UP              0x00000010u
#define BTN_RIGHT           0x00000020u
#define BTN_DOWN            0x00000040u
#define BTN_LEFT            0x00000080u
#define BTN_L2              0x00000100u
#define BTN_R2              0x00000200u
#define BTN_L1              0x00000400u
#define BTN_R1              0x00000800u
#define BTN_TRIANGLE        0x00001000u
#define BTN_CIRCLE          0x00002000u
#define BTN_CROSS           0x00004000u
#define BTN_SQUARE          0x00008000u
#define BTN_TOUCH           0x00100000u
/* Buttons a touchpad zone may send (Create/PS are system buttons and are excluded). */
#define TP_ALLOWED_MASK (BTN_L3 | BTN_R3 | BTN_OPTIONS | BTN_UP | BTN_RIGHT | BTN_DOWN | BTN_LEFT | \
                         BTN_L2 | BTN_R2 | BTN_L1 | BTN_R1 | BTN_TRIANGLE | BTN_CIRCLE | BTN_CROSS | \
                         BTN_SQUARE | BTN_TOUCH)
/* Special zone action (not a button): "One button shoot". Resolved by the payload when it
 * builds the zone table: R2 on foot, R1 in vehicles (GTA VI Default scheme: fire = R2,
 * vehicle/bike/aircraft fire = R1). Only allowed in a zone's first slot; the second slot
 * is forced to None. */
#define TP_ACT_SHOOT        0x40000000u

typedef struct { char pad[45]; char msg[3075]; } notify_t;
int sceKernelSendNotificationRequest(int, notify_t *, size_t, int);
int sceKernelGetAppInfo(pid_t pid, void *info);

typedef struct {
    uint32_t magic;
    uint32_t enabled;
    float    total_yaw;
    float    total_pitch;
    float    last_yaw;
    float    last_pitch;
    uint32_t frame_hits;
    uint32_t reset_req;
    uint32_t last_reset;
    uint32_t last_time;
    float    frame_dyaw;
    float    frame_dpitch;
} RawAimState;

/* Pad state shared with the pad cave: the v1.2 44-byte layout. It sits inside a 0xD4-byte game
 * fallback record (0x0e7c20a8..0x0e7c217b, see HANDOFF.md), so it must not grow. With touchpad
 * zones OFF the cave writes exactly what v1.2 wrote. With zones ON two slots change meaning:
 *   +0x0a l2 -> click-zone latch (zone + 1, 0 = not pressed); +0x0b r2 is then not updated
 *   +0x14 gravity z -> touch[0] x (u16) / y (u16) */
typedef struct __attribute__((packed)) {
    uint32_t hits;         /* +0x00 */
    uint32_t buttons;      /* +0x04: after touchpad zone remap */
    uint8_t  orig_lx;      /* +0x08 */
    uint8_t  orig_ly;      /* +0x09 */
    uint8_t  l2_or_zone;   /* +0x0a: zones off = L2 analog, zones on = latched zone + 1 */
    uint8_t  r2;           /* +0x0b */
    float    gravity[2];   /* +0x0c: ScePadData +0x1c x,y (tilt; [0] = steering) */
    union {                /* +0x14 */
        float gravity_z;                              /* zones off: ScePadData +0x24 */
        struct { uint16_t touch_x, touch_y; } touch;  /* zones on:  ScePadData +0x3c / +0x3e */
    } s14;
    float    gyro[3];      /* +0x18: ScePadData +0x28 (rad/s angular velocity) */
    uint32_t steer_active; /* +0x24 */
    uint8_t  steer_lx;     /* +0x28 */
    uint8_t  touch_fingers;/* +0x29: ScePadData +0x34 (touchData.fingers, 0..2) */
    uint8_t  _pad[2];      /* +0x2a: never written by the cave */
} GyroPadState;
/* The pad cave hard-codes these offsets. */
_Static_assert(sizeof(GyroPadState) == 0x2c, "GyroPadState size (must stay 44 bytes)");
_Static_assert(offsetof(GyroPadState, l2_or_zone) == 0x0a, "l2_or_zone offset");
_Static_assert(offsetof(GyroPadState, s14) == 0x14, "s14 offset");
_Static_assert(offsetof(GyroPadState, gyro) == 0x18, "gyro offset");
_Static_assert(offsetof(GyroPadState, steer_active) == 0x24, "steer_active offset");
_Static_assert(offsetof(GyroPadState, steer_lx) == 0x28, "steer_lx offset");
_Static_assert(offsetof(GyroPadState, touch_fingers) == 0x29, "touch_fingers offset");

/* Touchpad click-zone table at 0x09ec8f00: the unused tail of the last rodata page (rodata ends
 * at 0x09ec8ec0; no code or stored pointer references the tail). Readable by the game, written
 * only by this payload via physical memory. It must NOT live in .text: GTA VI's .text is
 * execute-only, so a data read there faults. Zones: 0 UL, 1 UR, 2 LL, 3 LR. */
typedef struct __attribute__((packed)) {
    uint32_t enabled;      /* +0x00 */
    uint16_t mid_x;        /* +0x04: x >= mid_x -> right half */
    uint16_t mid_y;        /* +0x06: y >= mid_y -> lower half */
    uint32_t map[4];       /* +0x08: buttons sent instead of the touchpad click, per zone */
    int32_t  r2_state;     /* +0x18: R2 trigger-effect state reported while a zone sends R2 (-1 = off) */
} TouchMap;
_Static_assert(sizeof(TouchMap) == 0x1c, "TouchMap size");
_Static_assert(offsetof(TouchMap, r2_state) == 0x18, "r2_state offset");

static const uint8_t CAM_ORIG[13] = {
    0xc5, 0xf8, 0x10, 0x43, 0x30,
    0xc5, 0xf8, 0x59, 0x03,
    0xc5, 0xf8, 0x11, 0x03
};
static const uint8_t CAM_CAVE[178] = {
    0xc5, 0xf8, 0x10, 0x43, 0x30, 0xc5, 0xf8, 0x59, 0x03, 0xc5, 0xf8, 0x11,
    0x03, 0x50, 0x48, 0x8d, 0x05, 0xeb, 0x80, 0x85, 0x05, 0xff, 0x40, 0x18,
    0x81, 0x38, 0x36, 0x57, 0x41, 0x52, 0x0f, 0x85, 0x88, 0x00, 0x00, 0x00,
    0x83, 0x78, 0x04, 0x00, 0x74, 0x22, 0x51, 0x8b, 0x48, 0x1c, 0x3b, 0x48,
    0x20, 0x74, 0x2e, 0x89, 0x48, 0x20, 0xc5, 0xfa, 0x7e, 0x40, 0x08, 0xc5,
    0xf9, 0xd6, 0x40, 0x10, 0xc5, 0xf8, 0x57, 0xc0, 0xc5, 0xf9, 0xd6, 0x40,
    0x28, 0x59, 0xeb, 0x60, 0xc5, 0xfa, 0x7e, 0x40, 0x08, 0xc5, 0xf9, 0xd6,
    0x40, 0x10, 0xc5, 0xf8, 0x57, 0xc0, 0xc5, 0xf9, 0xd6, 0x40, 0x28, 0xeb,
    0x4b, 0x8b, 0x0d, 0xa9, 0xf5, 0x82, 0x05, 0x3b, 0x48, 0x24, 0x74, 0x1d,
    0x89, 0x48, 0x24, 0xc5, 0xfa, 0x7e, 0x40, 0x08, 0xc5, 0xfa, 0x7e, 0x48,
    0x10, 0xc5, 0xf8, 0x5c, 0xd1, 0xc5, 0xf9, 0xd6, 0x40, 0x10, 0xc5, 0xf9,
    0xd6, 0x50, 0x28, 0xeb, 0x05, 0xc5, 0xfa, 0x7e, 0x50, 0x28, 0xc5, 0xf8,
    0x10, 0x03, 0xc5, 0xf8, 0x58, 0xc2, 0xc5, 0xf8, 0x11, 0x03, 0xc4, 0xe2,
    0x79, 0x17, 0xd2, 0x74, 0x0a, 0xc7, 0x83, 0xc0, 0x03, 0x00, 0x00, 0x00,
    0x00, 0x80, 0x3f, 0x59, 0x58, 0xe9, 0xde, 0xd3, 0xc2, 0xfb
};

static const uint8_t PAD_ORIG[5] = { 0xe8, 0x8e, 0x4f, 0xb5, 0x00 };
/* Pad cave (309 bytes, 0x08f6a200..0x08f6a334), assembled with Iced. A tool check confirms that
 * (1) no data address points into .text (GTA VI .text is EXECUTE-ONLY, flags --X: reading the
 * zone table from the code page crashed the game at the first pad read) and (2) every write
 * through the state pointer hits only bytes the v1.2 build wrote. Flow:
 *   call scePadReadState (stack kept 16-aligned); on success + connected:
 *   - touchpad zone remap, only if TouchMap.enabled (else no state writes at all): on a touchpad
 *     click, latch the zone from touch[0] x/y vs mid_x/mid_y into +0x0a for the whole press
 *     (a latch outside 1..4 is ignored), clear the touchpad bit and OR in map[zone] (L2/R2
 *     also force the analog trigger to 0xff; zones that do not send the touchpad click also hide
 *     the finger from the game, touchData.fingers = 0, so the press looks like a real button
 *     press; a zone that sends R2 also sets GyroPadState+0x0b for the trigger-state cave); a
 *     click with no finger data is dropped for that
 *     frame; releasing clears the latch.
 *   - snapshot: buttons (after remap), sticks, gravity x/y, then zones off: L2/R2 + gravity z
 *     (v1.2) / zones on: touch x/y at +0x14; gyro, finger count
 *   - tilt steering override of leftStick.x (dormant: the payload no longer enables steering,
 *     steer_active stays 0; kept so the verified cave bytes do not change)
 *   Saves/restores rcx, rdx, rax, r8. */
static const uint8_t PAD_CAVE[309] = {
    0x56, 0x57, 0x48, 0x83, 0xec, 0x08, 0xe8, 0x85, 0xd1, 0xff, 0xff, 0x48,
    0x83, 0xc4, 0x08, 0x5f, 0x5e, 0x85, 0xc0, 0x0f, 0x85, 0x1b, 0x01, 0x00,
    0x00, 0x80, 0x7e, 0x4c, 0x00, 0x0f, 0x84, 0x11, 0x01, 0x00, 0x00, 0x51,
    0x52, 0x50, 0x41, 0x50, 0x48, 0x8d, 0x15, 0x01, 0x7f, 0x85, 0x05, 0x4c,
    0x8d, 0x05, 0xca, 0xec, 0xf5, 0x00, 0xff, 0x02, 0x41, 0x83, 0x38, 0x00,
    0x0f, 0x84, 0x8b, 0x00, 0x00, 0x00, 0xc6, 0x42, 0x0b, 0x00, 0xf7, 0x06,
    0x00, 0x00, 0x10, 0x00, 0x74, 0x7b, 0x0f, 0xb6, 0x42, 0x0a, 0x8d, 0x48,
    0xff, 0x83, 0xf9, 0x03, 0x76, 0x2d, 0x31, 0xc0, 0x80, 0x7e, 0x34, 0x00,
    0x74, 0x5f, 0x0f, 0xb7, 0x4e, 0x3c, 0x66, 0x41, 0x3b, 0x48, 0x04, 0x72,
    0x05, 0x0d, 0x01, 0x00, 0x00, 0x00, 0x0f, 0xb7, 0x4e, 0x3e, 0x66, 0x41,
    0x3b, 0x48, 0x06, 0x72, 0x05, 0x0d, 0x02, 0x00, 0x00, 0x00, 0xff, 0xc0,
    0x88, 0x42, 0x0a, 0x41, 0x8b, 0x4c, 0x80, 0x04, 0x8b, 0x06, 0x25, 0xff,
    0xff, 0xef, 0xff, 0x09, 0xc8, 0x89, 0x06, 0xf7, 0xc1, 0x00, 0x00, 0x10,
    0x00, 0x75, 0x04, 0xc6, 0x46, 0x34, 0x00, 0xf7, 0xc1, 0x00, 0x01, 0x00,
    0x00, 0x74, 0x04, 0xc6, 0x46, 0x08, 0xff, 0xf7, 0xc1, 0x00, 0x02, 0x00,
    0x00, 0x74, 0x16, 0xc6, 0x46, 0x09, 0xff, 0xc6, 0x42, 0x0b, 0x01, 0xeb,
    0x0c, 0x81, 0x26, 0xff, 0xff, 0xef, 0xff, 0xeb, 0x04, 0xc6, 0x42, 0x0a,
    0x00, 0x8b, 0x0e, 0x89, 0x4a, 0x04, 0x66, 0x8b, 0x4e, 0x04, 0x66, 0x89,
    0x4a, 0x08, 0x48, 0x8b, 0x4e, 0x1c, 0x48, 0x89, 0x4a, 0x0c, 0x41, 0x83,
    0x38, 0x00, 0x75, 0x10, 0x66, 0x8b, 0x4e, 0x08, 0x66, 0x89, 0x4a, 0x0a,
    0x8b, 0x4e, 0x24, 0x89, 0x4a, 0x14, 0xeb, 0x06, 0x8b, 0x4e, 0x3c, 0x89,
    0x4a, 0x14, 0x48, 0x8b, 0x4e, 0x28, 0x48, 0x89, 0x4a, 0x18, 0x8b, 0x4e,
    0x30, 0x89, 0x4a, 0x20, 0x8a, 0x4e, 0x34, 0x88, 0x4a, 0x29, 0x83, 0x7a,
    0x24, 0x00, 0x74, 0x17, 0x0f, 0xb6, 0x4e, 0x04, 0x83, 0xf9, 0x68, 0x72,
    0x0e, 0x81, 0xf9, 0x98, 0x00, 0x00, 0x00, 0x77, 0x06, 0x8a, 0x4a, 0x28,
    0x88, 0x4e, 0x04, 0x41, 0x58, 0x58, 0x5a, 0x59, 0xc3
};

/* Trigger-state cave (62 bytes, 0x08f6a340..0x08f6a37d), assembled with Iced, same tool checks.
 * Replaces "call scePadGetTriggerEffectState" at 0x08412893: calls the real function, then if
 * TouchMap.enabled, a zone sent R2 this frame (GyroPadState+0x0b, set by the pad cave) and
 * TouchMap.r2_state != -1, writes r2_state into state[1] (R2). Reads our state, never writes it. */
static const uint8_t TRIG_ORIG[5] = { 0xe8, 0x78, 0x4b, 0xb5, 0x00 };
static const uint8_t TRIG_CAVE[62] = {
    0x56, 0x57, 0x48, 0x83, 0xec, 0x08, 0xe8, 0xc5, 0xd0, 0xff, 0xff, 0x48,
    0x83, 0xc4, 0x08, 0x5f, 0x5e, 0x85, 0xc0, 0x75, 0x28, 0x52, 0x51, 0x48,
    0x8d, 0x15, 0xd2, 0x7d, 0x85, 0x05, 0x48, 0x8d, 0x0d, 0x9b, 0xeb, 0xf5,
    0x00, 0x83, 0x39, 0x00, 0x74, 0x11, 0x80, 0x7a, 0x0b, 0x00, 0x74, 0x0b,
    0x8b, 0x49, 0x18, 0x83, 0xf9, 0xff, 0x74, 0x03, 0x89, 0x4e, 0x04, 0x59,
    0x5a, 0xc3
};

typedef struct {
    int gyro_aim;     /* 0/1 */
    int ads_only;     /* 0 = always on, 1 = only while L2 held */
    int yaw_mode;     /* 0 = yaw (Y), 1 = roll (Z), 2 = combined (Y+Z) */
    int gyro_sens;    /* 1..50 (10 = 1.0x) */
    int gyro_yratio;  /* 25..200 % */
    int gyro_dz;      /* 0..50 (*0.01 rad/s) */
    int invert_x;     /* 0/1 */
    int invert_y;     /* 0/1 */
    int touch_aim;    /* 0/1: finger on touchpad also enables gyro aim */
    int r2_aim;       /* 0/1: holding R2 on foot also enables gyro aim (hip-fire) */
    int l2_no_vehicle;/* 0/1: L2 never enables gyro in vehicles (touchpad only) */
    int l2_no_melee;  /* 0/1: L2 only enables gyro with a gun/flashlight out (experimental) */
    int tp_remap;     /* 0/1: touchpad click zones */
    int tp_mid_x;     /* zone split, touch x units */
    int tp_mid_y;     /* zone split, touch y units */
    int tp_btn[8];    /* [zone*2 + slot]: one button bit or 0; zones UL, UR, LL, LR */
    int tp_keep[4];   /* 0/1 per zone: keep touch-aim gyro running while that zone is clicked */
} GyroConfig;

/* ini / API names for tp_btn[] */
static const char *const TP_BTN_KEYS[8] = {
    "tp_ul_a", "tp_ul_b", "tp_ur_a", "tp_ur_b", "tp_ll_a", "tp_ll_b", "tp_lr_a", "tp_lr_b"
};
/* ini / API names for tp_keep[] (same zone order) */
static const char *const TP_KEEP_KEYS[4] = { "tp_ul_keep", "tp_ur_keep", "tp_ll_keep", "tp_lr_keep" };

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_stop = 0;
static GyroConfig g_cfg = {
    .gyro_aim = 1, .ads_only = 1, .yaw_mode = 2,
    .gyro_sens = 15, .gyro_yratio = 100, .gyro_dz = 2,
    .invert_x = 0, .invert_y = 0,
    .touch_aim = 1, .r2_aim = 0, .l2_no_vehicle = 1, .l2_no_melee = 0,
    /* Off by default; every zone starts as a plain touchpad click (= stock behaviour). */
    .tp_remap = 0, .tp_mid_x = 960, .tp_mid_y = 540,
    .tp_btn = { BTN_TOUCH, 0, BTN_TOUCH, 0, BTN_TOUCH, 0, BTN_TOUCH, 0 }
};
static TouchMap g_tp_written;          /* last TouchMap written to the game */
static int      g_tp_written_valid = 0;

static pid_t    g_pid = -1;
static uint64_t g_base = 0, g_dmap = 0, g_cr3 = 0;
static int      g_attached = 0, g_hook_live = 0, g_aim_active = 0, g_in_vehicle = 0;
static uint32_t g_last_cam_hits = 0, g_reset_seq = 1;
static uint64_t g_last_cam_change_ns = 0;
static double   g_acc_yaw = 0.0, g_acc_pitch = 0.0;
static float    g_live_gyro[3] = {0};
static uint8_t  g_live_touch = 0, g_live_tp_zone = 0;
static uint16_t g_live_tx = 0, g_live_ty = 0;
static int      g_aim_src_r2 = 0;
/* Cached weapon state (refreshed every 100 ms while on foot) */
static uint32_t g_weapon_hash = 0, g_weapon_group = 0;
static int      g_weapon_group_valid = 0, g_weapon_aimable = 0;
static int      g_aim_src_l2 = 0, g_aim_src_touch = 0;

static void notify(const char *fmt, ...) {
    notify_t n;
    va_list ap;
    memset(&n, 0, sizeof n);
    va_start(ap, fmt);
    vsnprintf(n.msg, 2000, fmt, ap);
    va_end(ap);
    klog_printf("[gta6-gyro] %s\n", n.msg);
    sceKernelSendNotificationRequest(0, &n, sizeof n, 0);
}

static uint64_t mono_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static int phys_rw(uint64_t va, void *buf, size_t len, int wr);

static void cfg_clamp(GyroConfig *c) {
    c->gyro_aim     = c->gyro_aim ? 1 : 0;
    c->ads_only     = c->ads_only ? 1 : 0;
    c->yaw_mode     = clampi(c->yaw_mode, 0, 2);
    c->gyro_sens    = clampi(c->gyro_sens, 1, 50);
    c->gyro_yratio  = clampi(c->gyro_yratio, 25, 200);
    c->gyro_dz      = clampi(c->gyro_dz, 0, 50);
    c->invert_x     = c->invert_x ? 1 : 0;
    c->invert_y     = c->invert_y ? 1 : 0;
    c->touch_aim     = c->touch_aim ? 1 : 0;
    c->r2_aim        = c->r2_aim ? 1 : 0;
    c->l2_no_vehicle = c->l2_no_vehicle ? 1 : 0;
    c->l2_no_melee   = c->l2_no_melee ? 1 : 0;
    c->tp_remap      = c->tp_remap ? 1 : 0;
    c->tp_mid_x      = clampi(c->tp_mid_x, 1, 4000);
    c->tp_mid_y      = clampi(c->tp_mid_y, 1, 4000);
    for (int z = 0; z < 4; z++) c->tp_keep[z] = c->tp_keep[z] ? 1 : 0;
    for (int i = 0; i < 8; i++) {
        uint32_t b = (uint32_t)c->tp_btn[i];
        /* exactly one allowed button bit, the shoot action, or 0 (none) */
        if (b != TP_ACT_SHOOT && (b & ~TP_ALLOWED_MASK || (b & (b - 1)))) b = 0;
        c->tp_btn[i] = (int)b;
    }
    /* "One button shoot" owns its whole zone: first slot = shoot, second slot = none. */
    for (int z = 0; z < 4; z++) {
        if ((uint32_t)c->tp_btn[z * 2] == TP_ACT_SHOOT || (uint32_t)c->tp_btn[z * 2 + 1] == TP_ACT_SHOOT) {
            c->tp_btn[z * 2] = (int)TP_ACT_SHOOT;
            c->tp_btn[z * 2 + 1] = 0;
        }
    }
}

static void tp_build(TouchMap *t) {
    memset(t, 0, sizeof *t);
    t->enabled = g_cfg.tp_remap ? 1u : 0u;
    t->mid_x = (uint16_t)g_cfg.tp_mid_x;
    t->mid_y = (uint16_t)g_cfg.tp_mid_y;
    t->r2_state = TP_R2_THROUGH_STATE;   /* reported while a zone sends R2: "pushed through the wall" */
    for (int z = 0; z < 4; z++) {
        if ((uint32_t)g_cfg.tp_btn[z * 2] == TP_ACT_SHOOT)
            t->map[z] = g_in_vehicle ? BTN_R1 : BTN_R2;   /* re-synced when the vehicle flag flips */
        else
            t->map[z] = (uint32_t)g_cfg.tp_btn[z * 2] | (uint32_t)g_cfg.tp_btn[z * 2 + 1];
    }
}

/* Push the zone table to the game when it changed (or when forced on attach). */
static int tp_sync_locked(int force) {
    TouchMap t;
    tp_build(&t);
    if (!force && g_tp_written_valid && !memcmp(&t, &g_tp_written, sizeof t)) return 0;
    /* May fail while the game has not faulted that page in yet; the cave then reads zeros
     * (zones off) and we retry on the next loop pass. */
    if (phys_rw(g_base + GTA6_PAD_TABLE_RVA, &t, sizeof t, 1) != 0) { g_tp_written_valid = 0; return -1; }
    g_tp_written = t;
    g_tp_written_valid = 1;
    return 0;
}

/* True when the game is running with zones on, i.e. state +0x0a / +0x14 hold latch / touch x,y. */
static int tp_active(void) { return g_tp_written_valid && g_tp_written.enabled; }

static void cfg_load(void) {
    FILE *f = fopen(GYRO_CFG_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        char k[64];
        int v = 0;
        if (sscanf(line, "%63[^=]=%d", k, &v) == 2) {
            if (!strcmp(k, "gyro_aim")) g_cfg.gyro_aim = v;
            else if (!strcmp(k, "ads_only")) g_cfg.ads_only = v;
            else if (!strcmp(k, "yaw_mode")) g_cfg.yaw_mode = v;
            else if (!strcmp(k, "gyro_sens")) g_cfg.gyro_sens = v;
            else if (!strcmp(k, "gyro_yratio")) g_cfg.gyro_yratio = v;
            else if (!strcmp(k, "gyro_dz")) g_cfg.gyro_dz = v;
            else if (!strcmp(k, "invert_x")) g_cfg.invert_x = v;
            else if (!strcmp(k, "invert_y")) g_cfg.invert_y = v;
            else if (!strcmp(k, "touch_aim")) g_cfg.touch_aim = v;
            else if (!strcmp(k, "r2_aim")) g_cfg.r2_aim = v;
            else if (!strcmp(k, "l2_no_vehicle")) g_cfg.l2_no_vehicle = v;
            else if (!strcmp(k, "l2_no_melee")) g_cfg.l2_no_melee = v;
            else if (!strcmp(k, "tp_remap")) g_cfg.tp_remap = v;
            else if (!strcmp(k, "tp_mid_x")) g_cfg.tp_mid_x = v;
            else if (!strcmp(k, "tp_mid_y")) g_cfg.tp_mid_y = v;
            else {
                for (int i = 0; i < 8; i++)
                    if (!strcmp(k, TP_BTN_KEYS[i])) { g_cfg.tp_btn[i] = v; break; }
                for (int z = 0; z < 4; z++)
                    if (!strcmp(k, TP_KEEP_KEYS[z])) { g_cfg.tp_keep[z] = v; break; }
            }
        }
    }
    fclose(f);
    cfg_clamp(&g_cfg);
}

static void cfg_save_locked(void) {
    FILE *f = fopen(GYRO_CFG_PATH, "w");
    if (!f) return;
    fprintf(f,
        "gyro_aim=%d\nads_only=%d\nyaw_mode=%d\ngyro_sens=%d\ngyro_yratio=%d\n"
        "gyro_dz=%d\ninvert_x=%d\ninvert_y=%d\n"
        "touch_aim=%d\nr2_aim=%d\nl2_no_vehicle=%d\nl2_no_melee=%d\n",
        g_cfg.gyro_aim, g_cfg.ads_only, g_cfg.yaw_mode, g_cfg.gyro_sens, g_cfg.gyro_yratio,
        g_cfg.gyro_dz, g_cfg.invert_x, g_cfg.invert_y,
        g_cfg.touch_aim, g_cfg.r2_aim, g_cfg.l2_no_vehicle, g_cfg.l2_no_melee);
    fprintf(f, "tp_remap=%d\ntp_mid_x=%d\ntp_mid_y=%d\n", g_cfg.tp_remap, g_cfg.tp_mid_x, g_cfg.tp_mid_y);
    for (int i = 0; i < 8; i++)
        fprintf(f, "%s=%d\n", TP_BTN_KEYS[i], g_cfg.tp_btn[i]);
    for (int z = 0; z < 4; z++)
        fprintf(f, "%s=%d\n", TP_KEEP_KEYS[z], g_cfg.tp_keep[z]);
    fclose(f);
}

static int title_of(pid_t pid, char out[16]) {
    uint8_t info[0x100];
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info)) return -1;
    for (size_t i = 0; i + 9 <= sizeof info; i++) {
        size_t k;
        for (k = 0; k < 9; k++) {
            uint8_t c = info[i + k];
            if (k < 4 ? (c < 'A' || c > 'Z') : (c < '0' || c > '9')) break;
        }
        if (k == 9) { memcpy(out, info + i, 9); out[9] = 0; return 0; }
    }
    return -1;
}

static pid_t find_gta(void) {
    int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
    size_t sz = 0;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) || !sz) return -1;
    uint8_t *buf = malloc(sz);
    if (!buf) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0)) { free(buf); return -1; }
    pid_t found = -1;
    char tid[16];
    for (uint8_t *p = buf; p < buf + sz;) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0) break;
        p += ki->ki_structsize;
        if (ki->ki_pid <= 0 || strncmp(ki->ki_comm, "eboot.bin", 9)) continue;
        if (!title_of(ki->ki_pid, tid) && !strcmp(tid, GTA6_TITLE_ID)) { found = ki->ki_pid; break; }
    }
    free(buf);
    return found;
}

static uint64_t eboot_base(pid_t pid) {
    uint32_t h = 0;
    if (kernel_dynlib_handle(pid, "eboot.bin", &h)) return 0;
    intptr_t b = kernel_dynlib_mapbase_addr(pid, h);
    return b > 0 ? (uint64_t)b : 0;
}

static uint64_t proc_cr3(pid_t pid) {
    intptr_t proc = kernel_get_proc(pid);
    if (!proc || !KERNEL_OFFSET_VMSPACE_VM_PMAP) return 0;
    uint64_t vms = (uint64_t)kernel_getlong(proc + KERNEL_OFFSET_PROC_P_VMSPACE);
    uint64_t d[2];
    if (!vms || kernel_copyout((intptr_t)(vms + KERNEL_OFFSET_VMSPACE_VM_PMAP + 32), d, sizeof d)) return 0;
    g_dmap = d[0] - d[1];
    return d[1];
}

static uint64_t v2p(uint64_t va, uint64_t *lim) {
    uint64_t e = g_cr3 & 0x000ffffffffff000ull;
    for (int sh = 39; sh >= 12; sh -= 9) {
        e = (uint64_t)kernel_getlong((intptr_t)(g_dmap + e + ((va >> sh) & 0x1ff) * 8));
        if (!(e & 1)) return (uint64_t)-1;
        if ((e & 0x80) || sh == 12) {
            e &= (1ull << 52) - (1ull << sh);
            e |= va & ((1ull << sh) - 1);
            if (lim) *lim = (e | ((1ull << sh) - 1)) + 1;
            return e;
        }
        e &= 0x000ffffffffff000ull;
    }
    return (uint64_t)-1;
}

static int phys_rw(uint64_t va, void *buf, size_t len, int wr) {
    uint8_t *p = buf;
    while (len) {
        uint64_t lim = 0, pa = v2p(va, &lim);
        if (pa == (uint64_t)-1) return -1;
        size_t c = (size_t)(lim - pa);
        if (c > len) c = len;
        int r = wr ? kernel_copyin(p, (intptr_t)(g_dmap + pa), c)
                   : kernel_copyout((intptr_t)(g_dmap + pa), p, c);
        if (r) return -1;
        va += c; p += c; len -= c;
    }
    return 0;
}

static void detach_locked(void) {
    g_attached = 0; g_hook_live = 0; g_aim_active = 0; g_in_vehicle = 0;
    g_pid = -1; g_base = 0; g_cr3 = 0;
    g_weapon_hash = 0; g_weapon_group = 0; g_weapon_group_valid = 0; g_weapon_aimable = 0;
    g_aim_src_l2 = 0; g_aim_src_r2 = 0; g_aim_src_touch = 0; g_live_touch = 0;
    g_live_tp_zone = 0; g_live_tx = 0; g_live_ty = 0;
    g_tp_written_valid = 0;
}

/* Read the director's cached weapon. Group is trusted only if the info's own name hash
 * matches the cached hash (one director lookup path may store a wrapper entry instead). */
static void read_weapon_locked(uint64_t dir) {
    uint64_t info = 0;
    uint32_t hash = 0, ihash = 0, group = 0;
    int gvalid = 0;
    if (phys_rw(dir + GTA6_DIR_WINFO_OFF, &info, sizeof info, 0) != 0 ||
        phys_rw(dir + GTA6_DIR_WHASH_OFF, &hash, sizeof hash, 0) != 0)
        return;
    if (info >= 0x400000ull && info < 0x0000800000000000ull && (info & 3) == 0 &&
        phys_rw(info + GTA6_WINFO_HASH_OFF, &ihash, sizeof ihash, 0) == 0 && ihash == hash &&
        phys_rw(info + GTA6_WINFO_GROUP_OFF, &group, sizeof group, 0) == 0)
        gvalid = 1;
    g_weapon_hash = hash;
    g_weapon_group = gvalid ? group : 0;
    g_weapon_group_valid = gvalid;
    if (hash == HASH_WEAPON_FLASHLIGHT)
        g_weapon_aimable = 1;
    else if (hash == 0 || hash == HASH_WEAPON_UNARMED)
        g_weapon_aimable = 0;
    else
        g_weapon_aimable = !(gvalid && (group == HASH_GROUP_MELEE || group == HASH_GROUP_UNARMED));
}

static void try_attach_locked(void) {
    pid_t pid = find_gta();
    if (pid <= 0) return;
    uint64_t base = eboot_base(pid);
    uint64_t cr3 = proc_cr3(pid);
    if (!base || !cr3) return;
    g_pid = pid; g_base = base; g_cr3 = cr3;

    uint8_t cam_cur[13], pad_cur[5], trig_cur[5], cam_patch[13], pad_patch[5], trig_patch[5];
    if (phys_rw(base + GTA6_CAM_HOOK_RVA, cam_cur, sizeof cam_cur, 0) != 0 ||
        phys_rw(base + GTA6_PAD_HOOK_RVA, pad_cur, sizeof pad_cur, 0) != 0 ||
        phys_rw(base + GTA6_TRIG_HOOK_RVA, trig_cur, sizeof trig_cur, 0) != 0) {
        detach_locked();
        return;
    }

    int32_t cam_rel = (int32_t)((int64_t)GTA6_CAM_CAVE_RVA - ((int64_t)GTA6_CAM_HOOK_RVA + 5));
    cam_patch[0] = 0xe9; memcpy(cam_patch + 1, &cam_rel, 4); memset(cam_patch + 5, 0x90, 8);

    int32_t pad_rel = (int32_t)((int64_t)GTA6_PAD_CAVE_RVA - ((int64_t)GTA6_PAD_HOOK_RVA + 5));
    pad_patch[0] = 0xe8; memcpy(pad_patch + 1, &pad_rel, 4);

    int32_t trig_rel = (int32_t)((int64_t)GTA6_TRIG_CAVE_RVA - ((int64_t)GTA6_TRIG_HOOK_RVA + 5));
    trig_patch[0] = 0xe8; memcpy(trig_patch + 1, &trig_rel, 4);

    int cam_patched = (memcmp(cam_cur, cam_patch, sizeof cam_patch) == 0);
    int pad_patched = (memcmp(pad_cur, pad_patch, sizeof pad_patch) == 0);
    int trig_patched = (memcmp(trig_cur, trig_patch, sizeof trig_patch) == 0);
    if ((!cam_patched && memcmp(cam_cur, CAM_ORIG, sizeof CAM_ORIG) != 0) ||
        (!pad_patched && memcmp(pad_cur, PAD_ORIG, sizeof PAD_ORIG) != 0) ||
        (!trig_patched && memcmp(trig_cur, TRIG_ORIG, sizeof TRIG_ORIG) != 0)) {
        klog_printf("[gta6-gyro] Hook signature mismatch (wrong GTA6 version?)\n");
        detach_locked();
        return;
    }

    RawAimState st;
    memset(&st, 0, sizeof st);
    st.magic = GTA6_MAGIC; st.enabled = 0; st.reset_req = 1;
    GyroPadState ps;
    memset(&ps, 0, sizeof ps);
    ps.orig_lx = 128; ps.orig_ly = 128; ps.steer_lx = 128;

    g_reset_seq = 1; g_acc_yaw = 0.0; g_acc_pitch = 0.0;

    /* Zone table first, so the pad cave never runs against a stale table. A failure here is not
     * fatal (page not faulted in yet): the main loop retries, and until then zones stay off. */
    tp_sync_locked(1);
    if (phys_rw(base + GTA6_CAM_CAVE_RVA, (void *)CAM_CAVE, sizeof CAM_CAVE, 1) != 0 ||
        phys_rw(base + GTA6_CAM_STATE_RVA, &st, sizeof st, 1) != 0 ||
        phys_rw(base + GTA6_PAD_CAVE_RVA, (void *)PAD_CAVE, sizeof PAD_CAVE, 1) != 0 ||
        phys_rw(base + GTA6_TRIG_CAVE_RVA, (void *)TRIG_CAVE, sizeof TRIG_CAVE, 1) != 0 ||
        phys_rw(base + GTA6_PAD_STATE_RVA, &ps, sizeof ps, 1) != 0) {
        detach_locked();
        return;
    }

    if ((!cam_patched && phys_rw(base + GTA6_CAM_HOOK_RVA, cam_patch, sizeof cam_patch, 1) != 0) ||
        (!pad_patched && phys_rw(base + GTA6_PAD_HOOK_RVA, pad_patch, sizeof pad_patch, 1) != 0) ||
        (!trig_patched && phys_rw(base + GTA6_TRIG_HOOK_RVA, trig_patch, sizeof trig_patch, 1) != 0)) {
        phys_rw(base + GTA6_CAM_HOOK_RVA, (void *)CAM_ORIG, sizeof CAM_ORIG, 1);
        phys_rw(base + GTA6_PAD_HOOK_RVA, (void *)PAD_ORIG, sizeof PAD_ORIG, 1);
        phys_rw(base + GTA6_TRIG_HOOK_RVA, (void *)TRIG_ORIG, sizeof TRIG_ORIG, 1);
        detach_locked();
        return;
    }

    g_attached = 1; g_hook_live = 0; g_aim_active = 0; g_in_vehicle = 0;
    g_last_cam_hits = 0; g_last_cam_change_ns = 0;
    notify("GTA VI Gyro attached! Web UI on port %d", GYRO_HTTP_PORT);
}

static void unhook_locked(void) {
    if (!g_attached) return;
    uint32_t zero = 0;
    phys_rw(g_base + GTA6_CAM_STATE_RVA + 0x04, &zero, sizeof zero, 1);
    phys_rw(g_base + GTA6_PAD_STATE_RVA + 0x24, &zero, sizeof zero, 1);
    phys_rw(g_base + GTA6_PAD_TABLE_RVA, &zero, sizeof zero, 1);   /* TouchMap.enabled = 0 */
    usleep(30000);
    phys_rw(g_base + GTA6_CAM_HOOK_RVA, (void *)CAM_ORIG, sizeof CAM_ORIG, 1);
    phys_rw(g_base + GTA6_PAD_HOOK_RVA, (void *)PAD_ORIG, sizeof PAD_ORIG, 1);
    phys_rw(g_base + GTA6_TRIG_HOOK_RVA, (void *)TRIG_ORIG, sizeof TRIG_ORIG, 1);
    detach_locked();
    notify("GTA VI Gyro: Unhooked cleanly");
}

/* ---------------------------------------------------------------- Web UI */
static const char HTML_PAGE[] =
"<!doctype html><html><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
"<title>GTA VI Gyro Aim</title>"
"<style>body{font-family:system-ui,sans-serif;background:#0f172a;color:#e2e8f0;max-width:680px;margin:20px auto;padding:0 14px}"
".card{background:#1e293b;border:1px solid #334155;border-radius:10px;padding:14px;margin-bottom:14px}"
"h1{font-size:1.25rem;margin:0 0 8px}h2{font-size:1rem;margin:0 0 10px;color:#93c5fd}"
".row{display:flex;justify-content:space-between;align-items:center;margin:8px 0;gap:10px}"
".grid{display:grid;grid-template-columns:repeat(auto-fit,minmax(140px,1fr));gap:8px}"
".stat{background:#0f172a;border-radius:6px;padding:8px;font-size:.85rem}.stat b{display:block;color:#94a3b8;font-size:.75rem}"
"input[type=range]{width:180px}select,button{background:#334155;color:#f8fafc;border:1px solid #475569;border-radius:6px;padding:6px 10px;cursor:pointer}"
"button.danger{background:#991b1b;border-color:#dc2626}.badge{padding:3px 8px;border-radius:99px;font-size:.8rem;background:#334155}"
".tp{display:grid;grid-template-columns:1fr 1fr;gap:8px;margin:10px 0}"
".zone{background:#0f172a;border:2px solid #334155;border-radius:8px;padding:8px}.zone.on{border-color:#4ade80}"
".zone b{display:block;font-size:.8rem;color:#94a3b8;margin-bottom:6px}.zone select{width:100%;margin:2px 0}.keep{display:flex;align-items:center;gap:6px;font-size:.8rem;margin-top:6px;color:#cbd5e1}"
"input[type=number]{width:64px;background:#0f172a;color:#f8fafc;border:1px solid #475569;border-radius:6px;padding:5px}"
".hdr{display:flex;justify-content:space-between;align-items:center;gap:10px}.hdr h2{margin:0}.card:not(.collapsed) .hdr{margin-bottom:10px}"
".col{padding:3px 10px;font-size:.8rem}.card.collapsed>*:not(.hdr){display:none}</style></head><body>"
"<div class='card'><div class='row'><h1>GTA VI DualSense Gyro</h1><span id='st' class='badge'>...</span></div>"
"<div class='grid' id='stats'></div></div>"
"<div class='card'><h2>Gyro Aim (1:1 Direct Camera)</h2>"
"<div class='row'><label>Enable Gyro Aim</label><input type='checkbox' id='gyro_aim'></div>"
"<div class='row'><label>ADS Only (L2 held)</label><input type='checkbox' id='ads_only'></div>"
"<div class='row'><label>Enable on Touchpad touch</label><input type='checkbox' id='touch_aim'></div>"
"<div class='row'><label>Enable on R2 <small>(hold R2 on foot, for hip-fire)</small></label><input type='checkbox' id='r2_aim'></div>"
"<div class='row'><label>Disable L2 gyro aim when driving <small>(touchpad only in vehicles)</small></label><input type='checkbox' id='l2_no_vehicle'></div>"
"<div class='row'><label>Disable L2 gyro aim when unarmed / melee <small>(experimental)</small></label><input type='checkbox' id='l2_no_melee'></div>"
"<div class='row'><label>Yaw Axis</label><select id='yaw_mode'><option value='0'>Yaw (Y)</option><option value='1'>Roll (Z)</option><option value='2'>Combined (Y+Z)</option></select></div>"
"<div class='row'><label>Sensitivity (<span id='v_sens'></span>)</label><input type='range' id='gyro_sens' min='1' max='50'></div>"
"<div class='row'><label>Vertical % (<span id='v_yr'></span>)</label><input type='range' id='gyro_yratio' min='25' max='200'></div>"
"<div class='row'><label>Deadzone (<span id='v_gdz'></span>)</label><input type='range' id='gyro_dz' min='0' max='50'></div>"
"<div class='row'><label>Invert X / Y</label><span><input type='checkbox' id='invert_x'> X &nbsp; <input type='checkbox' id='invert_y'> Y</span></div></div>"
"<div class='card'><h2>Touchpad Click Zones</h2>"
"<div class='row'><label>Enable click zones <small>(each zone sends up to 2 buttons instead of the touchpad click)</small></label><input type='checkbox' id='tp_remap'></div>"
"<div class='row'><small><b>One button shoot</b>: fires your gun with one binding everywhere: sends R2 on foot and R1 in vehicles "
"(drive-by, bikes, aircraft). It uses the whole zone, so the zone's second button is turned off.</small></div>"
"<div class='tp'>"
"<div class='zone' id='z1'><b>Upper left</b><select class='tps' id='tp_ul_a'></select><select class='tps' id='tp_ul_b'></select><label class='keep'><input type='checkbox' id='tp_ul_keep'> Keep gyro on</label></div>"
"<div class='zone' id='z2'><b>Upper right</b><select class='tps' id='tp_ur_a'></select><select class='tps' id='tp_ur_b'></select><label class='keep'><input type='checkbox' id='tp_ur_keep'> Keep gyro on</label></div>"
"<div class='zone' id='z3'><b>Lower left</b><select class='tps' id='tp_ll_a'></select><select class='tps' id='tp_ll_b'></select><label class='keep'><input type='checkbox' id='tp_ll_keep'> Keep gyro on</label></div>"
"<div class='zone' id='z4'><b>Lower right</b><select class='tps' id='tp_lr_a'></select><select class='tps' id='tp_lr_b'></select><label class='keep'><input type='checkbox' id='tp_lr_keep'> Keep gyro on</label></div>"
"</div>"
"<div class='row'><label>Left/right split X (<span id='v_tmx'></span>)</label><input type='range' id='tp_mid_x' min='100' max='1900'></div>"
"<div class='row'><label>Top/bottom split Y (<span id='v_tmy'></span>)</label><input type='range' id='tp_mid_y' min='100' max='1000'></div>"
"<div class='row'><small>Finger: <span id='v_txy'>-</span> &nbsp; Pressed zone: <span id='v_tz'>-</span></small></div></div>"
"<div class='card row'><span>Hold <b>L1+R1+Options</b> (1.5s) or click:</span><button class='danger' id='stop'>Stop &amp; Unhook</button></div>"
"<script>const $=id=>document.getElementById(id);"
"const SHOOT=1073741824;"
"const BT=[[0,'None'],[SHOOT,'One button shoot'],[1048576,'Touchpad click (Map)'],[16384,'Cross'],[8192,'Circle'],[32768,'Square'],[4096,'Triangle'],"
"[1024,'L1'],[2048,'R1'],[256,'L2'],[512,'R2'],[2,'L3'],[4,'R3'],[8,'Options'],"
"[16,'D-Pad Up'],[64,'D-Pad Down'],[128,'D-Pad Left'],[32,'D-Pad Right']];"
"document.querySelectorAll('.tps').forEach(s=>s.innerHTML=BT.map(b=>`<option value='${b[0]}'>${b[1]}</option>`).join(''));"
"const ZN=['-','Upper left','Upper right','Lower left','Lower right'];"
"const IDS=['gyro_aim','ads_only','touch_aim','l2_no_vehicle','l2_no_melee','yaw_mode','gyro_sens','gyro_yratio','gyro_dz','invert_x','invert_y','r2_aim',"
"'tp_remap','tp_mid_x','tp_mid_y','tp_ul_a','tp_ul_b','tp_ur_a','tp_ur_b','tp_ll_a','tp_ll_b','tp_lr_a','tp_lr_b','tp_ul_keep','tp_ur_keep','tp_ll_keep','tp_lr_keep'];"
"const WN={0:'none',0xA2719263:'Unarmed',0x8BB05FD7:'Flashlight'},GN={0xD49321D4:'Melee',0xA00FC1E4:'Unarmed'};"
"const hx=v=>'0x'+(v>>>0).toString(16).toUpperCase().padStart(8,'0');"
"let busy=0;async function poll(){try{const r=await(await fetch('/api/state',{cache:'no-store'})).json();"
"$('st').textContent=!r.attached?'Waiting for GTA VI':r.aim_active?'Gyro Aim ACTIVE':r.hook_live?'Attached (idle)':'Attached (menu)';"
"$('st').style.color=r.aim_active?'#4ade80':r.attached?'#facc15':'';"
"$('stats').innerHTML=`<div class='stat'><b>Mode</b>${r.in_vehicle?'In Vehicle':'On Foot'}</div>"
"<div class='stat'><b>Gyro (rad/s)</b>${r.gx.toFixed(2)}, ${r.gy.toFixed(2)}, ${r.gz.toFixed(2)}</div>"
"<div class='stat'><b>Touchpad fingers</b>${r.touch}</div>"
"<div class='stat'><b>Aim trigger</b>${[r.src_l2?'L2':'',r.src_r2?'R2':'',r.src_touch?'Touch':''].filter(Boolean).join(' + ')||'-'}</div>"
"<div class='stat'><b>Weapon</b>${WN[r.w_hash]||hx(r.w_hash)}</div>"
"<div class='stat'><b>Weapon group</b>${r.w_gvalid?(GN[r.w_group]||hx(r.w_group)):'unknown'}</div>"
"<div class='stat'><b>Gun / flashlight out</b>${r.w_aimable?'Yes':'No'}</div>`;"
"$('v_txy').textContent=!r.cfg.tp_remap?'(turn on click zones to see)':r.touch?`${r.tx}, ${r.ty}`:'-';$('v_tz').textContent=ZN[r.tp_zone]||'-';"
"for(let i=1;i<=4;i++)$('z'+i).classList.toggle('on',r.tp_zone===i);"
"if(!busy){IDS.forEach(k=>{const el=$(k);if(el.type==='number'&&el===document.activeElement)return;if(el.type==='checkbox')el.checked=!!r.cfg[k];else el.value=r.cfg[k];});lockShoot();"
"$('v_sens').textContent=(r.cfg.gyro_sens/10).toFixed(1)+'x';$('v_yr').textContent=r.cfg.gyro_yratio+'%';"
"$('v_gdz').textContent=(r.cfg.gyro_dz/100).toFixed(2);"
"$('v_tmx').textContent=r.cfg.tp_mid_x;$('v_tmy').textContent=r.cfg.tp_mid_y;}}catch(e){}}"
"IDS.forEach(k=>{const el=$(k);const fn=async()=>{busy=1;const v=el.type==='checkbox'?(el.checked?1:0):el.value;"
"await fetch(`/api/set?${k}=${v}`,{cache:'no-store'});busy=0;poll();};"
"if(el.type==='range')el.oninput=fn;else el.onchange=fn;});"
/* Zone dropdowns: send both slots together; "One button shoot" takes slot a and locks slot b. */
"function lockShoot(){['ul','ur','ll','lr'].forEach(z=>{$('tp_'+z+'_b').disabled=(+$('tp_'+z+'_a').value===SHOOT);});}"
"document.querySelectorAll('.tps').forEach(s=>{s.onchange=async()=>{busy=1;const z=s.id.slice(3,5),a=$('tp_'+z+'_a'),b=$('tp_'+z+'_b');"
"if(+s.value===SHOOT){a.value=SHOOT;b.value=0;}lockShoot();"
"await fetch(`/api/set?tp_${z}_a=${a.value}&tp_${z}_b=${b.value}`,{cache:'no-store'});busy=0;poll();};});"
/* Collapse buttons: every card with an h2 gets a header row + button; state kept in localStorage. */
"(()=>{let C={};try{C=JSON.parse(localStorage.getItem('gyroCollapsed')||'{}')}catch(e){}"
"document.querySelectorAll('.card>h2').forEach(h=>{const card=h.parentNode,k=h.textContent,hd=document.createElement('div');hd.className='hdr';"
"card.insertBefore(hd,h);hd.appendChild(h);const b=document.createElement('button');b.className='col';hd.appendChild(b);"
"const set=c=>{card.classList.toggle('collapsed',c);b.textContent=c?'Expand':'Collapse';};set(!!C[k]);"
"b.onclick=()=>{C[k]=!card.classList.contains('collapsed');set(C[k]);try{localStorage.setItem('gyroCollapsed',JSON.stringify(C))}catch(e){}};});})();"
"$('stop').onclick=()=>fetch('/api/stop',{cache:'no-store'});poll();setInterval(poll,400);</script></body></html>";

static int parse_qint(const char *qs, const char *key, int *out) {
    size_t kl = strlen(key);
    const char *p = qs;
    while (p && *p) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            *out = atoi(p + kl + 1);
            return 1;
        }
        p = strchr(p, '&');
        if (p) p++;
    }
    return 0;
}

static void handle_http(int fd) {
    char req[1024];
    ssize_t n = recv(fd, req, sizeof req - 1, 0);
    if (n <= 0) { close(fd); return; }
    req[n] = 0;

    char path[256] = "/";
    sscanf(req, "GET %255s", path);
    char *qs = strchr(path, '?');
    if (qs) *qs++ = 0;

    char body[4096];
    const char *resp = body;
    size_t rlen = 0;
    const char *ctype = "application/json";
    if (!strcmp(path, "/")) {
        ctype = "text/html; charset=utf-8";
        resp = HTML_PAGE;
        rlen = sizeof(HTML_PAGE) - 1;
    } else if (!strcmp(path, "/api/state")) {
        pthread_mutex_lock(&g_lock);
        int w = snprintf(body, sizeof body,
            "{\"attached\":%d,\"hook_live\":%d,\"aim_active\":%d,\"in_vehicle\":%d,"
            "\"gx\":%.3f,\"gy\":%.3f,\"gz\":%.3f,"
            "\"touch\":%u,\"src_l2\":%d,\"src_r2\":%d,\"src_touch\":%d,\"tx\":%u,\"ty\":%u,\"tp_zone\":%u,"
            "\"w_hash\":%u,\"w_group\":%u,\"w_gvalid\":%d,\"w_aimable\":%d,"
            "\"cfg\":{\"gyro_aim\":%d,\"ads_only\":%d,\"yaw_mode\":%d,\"gyro_sens\":%d,\"gyro_yratio\":%d,"
            "\"gyro_dz\":%d,\"invert_x\":%d,\"invert_y\":%d,"
            "\"touch_aim\":%d,\"r2_aim\":%d,\"l2_no_vehicle\":%d,\"l2_no_melee\":%d,"
            "\"tp_remap\":%d,\"tp_mid_x\":%d,\"tp_mid_y\":%d",
            g_attached, g_hook_live, g_aim_active, g_in_vehicle,
            g_live_gyro[0], g_live_gyro[1], g_live_gyro[2],
            (unsigned)g_live_touch, g_aim_src_l2, g_aim_src_r2, g_aim_src_touch,
            (unsigned)g_live_tx, (unsigned)g_live_ty, (unsigned)g_live_tp_zone,
            g_weapon_hash, g_weapon_group, g_weapon_group_valid, g_weapon_aimable,
            g_cfg.gyro_aim, g_cfg.ads_only, g_cfg.yaw_mode, g_cfg.gyro_sens, g_cfg.gyro_yratio,
            g_cfg.gyro_dz, g_cfg.invert_x, g_cfg.invert_y,
            g_cfg.touch_aim, g_cfg.r2_aim, g_cfg.l2_no_vehicle, g_cfg.l2_no_melee,
            g_cfg.tp_remap, g_cfg.tp_mid_x, g_cfg.tp_mid_y);
        for (int i = 0; i < 8 && w > 0 && (size_t)w < sizeof body; i++)
            w += snprintf(body + w, sizeof body - (size_t)w, ",\"%s\":%d", TP_BTN_KEYS[i], g_cfg.tp_btn[i]);
        for (int z = 0; z < 4 && w > 0 && (size_t)w < sizeof body; z++)
            w += snprintf(body + w, sizeof body - (size_t)w, ",\"%s\":%d", TP_KEEP_KEYS[z], g_cfg.tp_keep[z]);
        if (w > 0 && (size_t)w < sizeof body)
            w += snprintf(body + w, sizeof body - (size_t)w, "}}");
        pthread_mutex_unlock(&g_lock);
        rlen = (w > 0 && (size_t)w < sizeof body) ? (size_t)w : 0;
    } else if (!strcmp(path, "/api/set") && qs) {
        pthread_mutex_lock(&g_lock);
        parse_qint(qs, "gyro_aim", &g_cfg.gyro_aim);
        parse_qint(qs, "ads_only", &g_cfg.ads_only);
        parse_qint(qs, "yaw_mode", &g_cfg.yaw_mode);
        parse_qint(qs, "gyro_sens", &g_cfg.gyro_sens);
        parse_qint(qs, "gyro_yratio", &g_cfg.gyro_yratio);
        parse_qint(qs, "gyro_dz", &g_cfg.gyro_dz);
        parse_qint(qs, "invert_x", &g_cfg.invert_x);
        parse_qint(qs, "invert_y", &g_cfg.invert_y);
        parse_qint(qs, "r2_aim", &g_cfg.r2_aim);
        parse_qint(qs, "touch_aim", &g_cfg.touch_aim);
        parse_qint(qs, "l2_no_vehicle", &g_cfg.l2_no_vehicle);
        parse_qint(qs, "l2_no_melee", &g_cfg.l2_no_melee);
        parse_qint(qs, "tp_remap", &g_cfg.tp_remap);
        parse_qint(qs, "tp_mid_x", &g_cfg.tp_mid_x);
        parse_qint(qs, "tp_mid_y", &g_cfg.tp_mid_y);
        for (int i = 0; i < 8; i++)
            parse_qint(qs, TP_BTN_KEYS[i], &g_cfg.tp_btn[i]);
        for (int z = 0; z < 4; z++)
            parse_qint(qs, TP_KEEP_KEYS[z], &g_cfg.tp_keep[z]);
        cfg_clamp(&g_cfg);
        cfg_save_locked();
        pthread_mutex_unlock(&g_lock);
        rlen = (size_t)snprintf(body, sizeof body, "{\"ok\":true}");
    } else if (!strcmp(path, "/api/stop")) {
        g_stop = 1;
        rlen = (size_t)snprintf(body, sizeof body, "{\"ok\":true}");
    } else {
        rlen = (size_t)snprintf(body, sizeof body, "{\"ok\":false}");
    }

    char hdr[256];
    int hl = snprintf(hdr, sizeof hdr,
        "HTTP/1.1 200 OK\r\nContent-Type: %s\r\nCache-Control: no-store\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
        ctype, rlen);
    send(fd, hdr, (size_t)hl, 0);
    size_t sent = 0;
    while (sent < rlen) {
        ssize_t s = send(fd, resp + sent, rlen - sent, 0);
        if (s <= 0) break;
        sent += (size_t)s;
    }
    close(fd);
}

static void *http_thread(void *arg) {
    int srv = *(int *)arg;
    while (!g_stop) {
        struct sockaddr_in cli;
        socklen_t cl = sizeof cli;
        int c = accept(srv, (struct sockaddr *)&cli, &cl);
        if (c < 0) {
            if (errno == EINTR) continue;
            usleep(20000);
            continue;
        }
        handle_http(c);
    }
    return NULL;
}

int main(void) {
    cfg_load();

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv >= 0) {
        int yes = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof addr);
        addr.sin_family = AF_INET;
        addr.sin_port = htons(GYRO_HTTP_PORT);
        addr.sin_addr.s_addr = INADDR_ANY;
        if (bind(srv, (struct sockaddr *)&addr, sizeof addr) == 0 && listen(srv, 8) == 0) {
            pthread_t ht;
            if (pthread_create(&ht, NULL, http_thread, &srv) == 0) pthread_detach(ht);
        } else {
            close(srv); srv = -1;
        }
    }

    notify("GTA VI Gyro started! Web UI: http://<PS5-IP>:%d", GYRO_HTTP_PORT);

    uint64_t last_attach_ns = 0, last_poll_ns = 0, last_tick_ns = mono_ns(), stop_hold_ns = 0;
    while (!g_stop) {
        uint64_t now = mono_ns();
        double dt = (double)(now - last_tick_ns) / 1e9;
        last_tick_ns = now;
        if (dt < 0.001) dt = 0.001;
        if (dt > 0.05) dt = 0.05;

        pthread_mutex_lock(&g_lock);
        if (!g_attached) {
            if (now - last_attach_ns >= 2000000000ull) {
                last_attach_ns = now;
                try_attach_locked();
            }
            pthread_mutex_unlock(&g_lock);
            usleep(20000);
            continue;
        }

        if (now - last_poll_ns >= 100000000ull) {
            last_poll_ns = now;
            uint32_t hits = 0;
            if (phys_rw(g_base + GTA6_CAM_STATE_RVA + 0x18, &hits, sizeof hits, 0) != 0) {
                detach_locked();
                pthread_mutex_unlock(&g_lock);
                continue;
            }
            if (hits != g_last_cam_hits) {
                g_last_cam_hits = hits;
                g_last_cam_change_ns = now;
            }
            g_hook_live = (g_last_cam_change_ns != 0) && ((now - g_last_cam_change_ns) < 350000000ull);

            uint64_t dir = 0;
            if (phys_rw(g_base + GTA6_CAM_DIR_RVA, &dir, sizeof dir, 0) == 0 &&
                dir >= 0x400000ull && (dir & 7) == 0) {
                uint8_t iv = 0;
                if (phys_rw(dir + GTA6_DIR_INVEH_OFF, &iv, 1, 0) == 0)
                    g_in_vehicle = (iv != 0) ? 1 : 0;
                if (!g_in_vehicle)
                    read_weapon_locked(dir);
            }
        }

        GyroPadState ps;
        if (phys_rw(g_base + GTA6_PAD_STATE_RVA, &ps, sizeof ps, 0) != 0) {
            detach_locked();
            pthread_mutex_unlock(&g_lock);
            continue;
        }

        memcpy(g_live_gyro, ps.gyro, sizeof g_live_gyro);

        /* Hold L1 + R1 + Options for 1.5s to cleanly unhook and exit */
        if ((ps.buttons & (BTN_L1 | BTN_R1 | BTN_OPTIONS)) == (BTN_L1 | BTN_R1 | BTN_OPTIONS)) {
            if (!stop_hold_ns) stop_hold_ns = now;
            else if (now - stop_hold_ns >= 1500000000ull) { g_stop = 1; pthread_mutex_unlock(&g_lock); break; }
        } else {
            stop_hold_ns = 0;
        }

        int l1 = (ps.buttons & BTN_L1) != 0;
        int l2 = (ps.buttons & BTN_L2) != 0;
        g_live_touch = ps.touch_fingers;
        /* +0x0a / +0x14 only mean latch / touch x,y while zones are on in the game. */
        int tp_on = tp_active();
        uint8_t zone = (tp_on && ps.l2_or_zone >= 1 && ps.l2_or_zone <= 4) ? ps.l2_or_zone : 0;
        g_live_tp_zone = zone;
        if (zone && !g_live_touch) g_live_touch = 1;   /* finger hidden from the game, still on the pad */
        g_live_tx = tp_on ? ps.s14.touch.touch_x : 0;
        g_live_ty = tp_on ? ps.s14.touch.touch_y : 0;
        tp_sync_locked(0);   /* push zone-table edits from the Web UI (no-op if unchanged) */
        /* Pressing the touchpad down is a click, not an aim: by default don't let the press (and
         * the controller jolt it causes) drive touch-aim. A zone with "Keep gyro on" opts out,
         * so touch-aim keeps running while that zone is held. Stock clicks (zones off) always
         * pause touch-aim. */
        int zone_keep = zone ? g_cfg.tp_keep[zone - 1] : 0;
        int tp_clicking = zone ? !zone_keep : (ps.buttons & BTN_TOUCH) != 0;
        /* L1 normally pauses gyro (weapon wheel); an L1 sent by a keep-gyro zone must not. */
        if (zone_keep && (g_tp_written.map[zone - 1] & BTN_L1)) l1 = 0;
        /* Independent triggers (L2, R2, touch) feed ONE accumulator, so using several never
         * double the speed. "ADS Only" off means the L2 trigger is always considered held.
         * The no-snap reset below only fires on an off->on edge of the combined result,
         * so switching between L2 and touch while either is held keeps the camera steady. */
        int src_l2 = g_cfg.ads_only ? l2 : 1;
        if (g_in_vehicle && g_cfg.l2_no_vehicle) src_l2 = 0;          /* L2 = brake/reverse */
        if (!g_in_vehicle && g_cfg.l2_no_melee && !g_weapon_aimable) src_l2 = 0; /* fists/melee */
        /* While a zone is held the cave hides the finger from the game (fingers = 0), but a held
         * zone always means a finger is on the pad. */
        int finger_on_pad = ps.touch_fingers > 0 || zone != 0;
        int src_touch = g_cfg.touch_aim && finger_on_pad && !tp_clicking;
        /* R2 (hip-fire) is its own trigger: on foot only (R2 = throttle in vehicles), and not
         * affected by the L2 rules. ps.buttons is after the zone remap, so a zone that sends R2
         * ("One button shoot" on foot) counts too. */
        int src_r2 = g_cfg.r2_aim && !g_in_vehicle && (ps.buttons & BTN_R2) != 0;
        g_aim_src_l2 = src_l2; g_aim_src_r2 = src_r2; g_aim_src_touch = src_touch;
        int want_aim = g_cfg.gyro_aim && g_hook_live && !l1 && (src_l2 || src_r2 || src_touch);
        if (want_aim != g_aim_active) {
            g_aim_active = want_aim;
            uint32_t en = want_aim ? 1u : 0u;
            if (want_aim) {
                g_reset_seq++;
                phys_rw(g_base + GTA6_CAM_STATE_RVA + 0x1c, &g_reset_seq, sizeof g_reset_seq, 1);
            }
            phys_rw(g_base + GTA6_CAM_STATE_RVA + 0x04, &en, sizeof en, 1);
        }

        if (g_aim_active) {
            float yaw_rate = (g_cfg.yaw_mode == 0) ? ps.gyro[1]
                           : (g_cfg.yaw_mode == 1) ? ps.gyro[2]
                           : (ps.gyro[1] + ps.gyro[2]);
            float pitch_rate = ps.gyro[0];
            float dz = (float)g_cfg.gyro_dz * 0.01f;
            if (fabsf(yaw_rate) < dz) yaw_rate = 0.0f;
            else yaw_rate -= (yaw_rate > 0.0f ? dz : -dz);
            if (fabsf(pitch_rate) < dz) pitch_rate = 0.0f;
            else pitch_rate -= (pitch_rate > 0.0f ? dz : -dz);

            double sx = (double)g_cfg.gyro_sens * 0.1;
            double sy = sx * ((double)g_cfg.gyro_yratio * 0.01);
            g_acc_yaw   += (double)(g_cfg.invert_x ? -yaw_rate : yaw_rate) * sx * dt;
            g_acc_pitch += (double)(g_cfg.invert_y ? -pitch_rate : pitch_rate) * sy * dt;

            if (fabs(g_acc_yaw) > 1000.0 || fabs(g_acc_pitch) > 1000.0) {
                g_acc_yaw = 0.0; g_acc_pitch = 0.0;
                g_reset_seq++;
                phys_rw(g_base + GTA6_CAM_STATE_RVA + 0x1c, &g_reset_seq, sizeof g_reset_seq, 1);
            }
            float pair[2] = { (float)g_acc_yaw, (float)g_acc_pitch };
            phys_rw(g_base + GTA6_CAM_STATE_RVA + 0x08, pair, sizeof pair, 1);
        }

        pthread_mutex_unlock(&g_lock);
        usleep(4000);
    }

    pthread_mutex_lock(&g_lock);
    unhook_locked();
    pthread_mutex_unlock(&g_lock);
    if (srv >= 0) close(srv);
    return 0;
}
