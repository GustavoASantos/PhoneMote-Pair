// PhoneMote Pair: a one-time Wii homebrew app that SYNC-pairs a phone running PhoneMote.
//
// Why this exists: the Wii searches for remotes using only the Limited Inquiry Access Code
// (LIAC). Stock Android can only be *generally* discoverable (GIAC), so the System Menu never
// sees the phone. This app reuses libogc's own SYNC pairing code, which does what the System
// Menu does: it pairs with PIN = Wii address, stores the link key in the Bluetooth module and
// registers the remote in SYSCONF BT.DINF. Two things change:
//   1. hci_inquiry is wrapped (linker --wrap) so the search uses GIAC instead of LIAC.
//   2. Every device the search finds gets its name read, not only the first one: with GIAC,
//      phones, TVs and laptops nearby answer too.
// Once paired, the System Menu and games accept the phone like any synced remote. Pressing a
// button in PhoneMote makes the phone page the Wii.
#include <gccore.h>
#include <wiiuse/wpad.h>
#include <bte/bte.h>
#include <ogc/conf.h>
#include <ogc/lwp_watchdog.h>
#include <ogc/machine/processor.h>
#include <stdio.h>
#include "ui.h"
#include <stdlib.h>
#include <string.h>

#define LIAC 0x009E8B00
#define GIAC 0x009E8B33
#define MAX_DEVS 32
#define NAME_PREFIX "Nintendo RVL-CNT-"

// --- 1. LIAC -> GIAC ---------------------------------------------------------------------------
extern s8 __real_hci_inquiry(u32 lap, u8 inq_len, u8 num_resp, void *cb);
s8 __wrap_hci_inquiry(u32 lap, u8 inq_len, u8 num_resp, void *cb) {
    if (lap == LIAC) lap = GIAC;
    return __real_hci_inquiry(lap, inq_len, num_resp, cb);
}

// libogc's own "name read" handler: connects, pairs (PIN = Wii address) and registers the remote.
extern s32 __wpad_read_remote_name_finished(s32 result, void *userdata);

// lwBT internals (exported from libbte, not in the public headers).
extern s8 hci_read_remote_name(struct bd_addr *bdaddr);
extern void hci_remote_name_req_complete(s8 (*cb)(void *arg, struct bd_addr *bdaddr, u8 *name, u8 result));

// --- state shared with Bluetooth callbacks ------------------------------------------------------
// Name reads go through our own HCI handler instead of BTE_ReadRemoteName. That helper keeps its
// callback in one global slot that other commands complete into, which handed us stale data
// (a matching name with address 00:00:00:00:00:00). Here a reply only counts if its address is
// the one we asked about.
typedef struct { struct bd_addr addr; u8 cod[3]; } Found;
static Found found[MAX_DEVS];
static volatile int foundCount = 0;
static volatile int inquiryDone = 0;

static struct bd_addr nameReqAddr;
static volatile int nameDone = 0;
static volatile u8 nameStatus = 0;
static char nameBuf[249];

static volatile int quit = 0;

static void fmtAddr(const struct bd_addr *a, char *out) {
    sprintf(out, "%02X:%02X:%02X:%02X:%02X:%02X",
            a->addr[5], a->addr[4], a->addr[3], a->addr[2], a->addr[1], a->addr[0]);
}

static int majorClass(const u8 *cod) { return cod[1] & 0x1F; }

static s32 onInquiry(s32 result, void *userdata) {
    struct bte_inquiry_res *res = (struct bte_inquiry_res *)userdata;
    int n = 0;
    if (result == ERR_OK && res != NULL) {
        for (int i = 0; i < res->count && n < MAX_DEVS; i++) {
            struct inquiry_info_ex *in = &res->info[i];
            if (bd_addr_cmp(&in->bdaddr, BD_ADDR_ANY)) continue;
            int dup = 0;
            for (int j = 0; j < n; j++) if (bd_addr_cmp(&found[j].addr, &in->bdaddr)) { dup = 1; break; }
            if (dup) continue;
            bd_addr_set(&found[n].addr, &in->bdaddr);
            memcpy(found[n].cod, in->cod, 3);
            n++;
        }
    }
    foundCount = n;
    inquiryDone = 1;
    return ERR_OK;
}

static s8 onRemoteName(void *arg, struct bd_addr *bdaddr, u8 *name, u8 result) {
    if (bdaddr == NULL || !bd_addr_cmp(bdaddr, &nameReqAddr)) return ERR_OK; // late reply for another device
    nameStatus = result;
    if (result == 0 && name != NULL) {
        memcpy(nameBuf, name, 248);
        nameBuf[248] = 0;
    } else {
        nameBuf[0] = 0;
    }
    nameDone = 1;
    return ERR_OK;
}

static void requestName(const struct bd_addr *a) {
    u32 level;
    _CPU_ISR_Disable(level);
    bd_addr_set(&nameReqAddr, a);
    nameDone = 0;
    nameBuf[0] = 0;
    hci_remote_name_req_complete(onRemoteName);
    hci_read_remote_name(&nameReqAddr);
    _CPU_ISR_Restore(level);
}

// Names already read (so later rounds don't re-read the TV, the laptop...).
typedef struct { struct bd_addr addr; int match; char name[64]; } Seen;
static Seen seen[64];
static int seenCount = 0;
static Seen *seenEntry(const struct bd_addr *a) {
    for (int i = 0; i < seenCount; i++) if (bd_addr_cmp(&seen[i].addr, a)) return &seen[i];
    return NULL;
}
static void remember(const struct bd_addr *a, int match, const char *name) {
    Seen *entry = seenEntry(a);
    if (!entry && seenCount < 64) entry = &seen[seenCount++];
    if (!entry) return;
    bd_addr_set(&entry->addr, a);
    entry->match = match;
    if (name) { strncpy(entry->name, name, sizeof(entry->name) - 1); entry->name[sizeof(entry->name) - 1] = 0; }
}

static int isRegistered(const struct bd_addr *a) {
    conf_pads pads;
    u8 bytes[6];
    BYTES_FROM_BD_ADDR(bytes, a);
    if (CONF_GetPadDevices(&pads) < 0) return 0;
    for (int i = 0; i < pads.num_registered && i < CONF_PAD_MAX_REGISTERED; i++) {
        if (!memcmp(pads.registered[i].bdaddr, bytes, 6)) return 1;
    }
    return 0;
}

static void onReset(u32 irq, void *ctx) { quit = 1; }
static void onPower(void) { quit = 1; }
static void onSyncButton(u32 held) { /* ignored: we search continuously; holding it would wipe pairings */ }

// --- video: the screen is drawn in software (ui.c) and converted to the TV's YUV ---------------
static GXRModeObj *mode;
static void *xfb[2];
static int xfbIndex = 0;
static uint32_t *pixels;

static void initVideo(void) {
    VIDEO_Init();
    mode = VIDEO_GetPreferredMode(NULL);
    for (int i = 0; i < 2; i++) xfb[i] = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
    VIDEO_Configure(mode);
    VIDEO_SetNextFramebuffer(xfb[0]);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (mode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
    pixels = malloc(sizeof(uint32_t) * mode->fbWidth * mode->xfbHeight);
    uiInit(mode->fbWidth, mode->xfbHeight, CONF_GetAspectRatio() == CONF_ASPECT_16_9);
}

// Two pixels share one Cb/Cr pair (YUY2, BT.601 studio range).
static void present(void) {
    u32 *out = xfb[xfbIndex];
    int count = mode->fbWidth * mode->xfbHeight;
    for (int i = 0; i < count; i += 2) {
        uint32_t a = pixels[i], b = pixels[i + 1];
        int r1 = a >> 16 & 255, g1 = a >> 8 & 255, b1 = a & 255;
        int r2 = b >> 16 & 255, g2 = b >> 8 & 255, b2 = b & 255;
        int y1 = (66 * r1 + 129 * g1 + 25 * b1 + 128) / 256 + 16;
        int y2 = (66 * r2 + 129 * g2 + 25 * b2 + 128) / 256 + 16;
        int r = r1 + r2, g = g1 + g2, blue = b1 + b2;
        int cb = (-38 * r - 74 * g + 112 * blue + 256) / 512 + 128;
        int cr = (112 * r - 94 * g - 18 * blue + 256) / 512 + 128;
        out[i / 2] = (y1 << 24) | (cb << 16) | (y2 << 8) | cr;
    }
    VIDEO_SetNextFramebuffer(xfb[xfbIndex]);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    xfbIndex ^= 1;
}

// --- input --------------------------------------------------------------------------------------
static int homePressed, anyPressed;

static void readInput(void) {
    WPAD_ScanPads();
    PAD_ScanPads();
    homePressed = anyPressed = 0;
    for (int c = 0; c < 4; c++) {
        u32 wpad = WPAD_ButtonsDown(c);
        u32 pad = PAD_ButtonsDown(c);
        if (wpad & (WPAD_BUTTON_HOME | WPAD_CLASSIC_BUTTON_HOME) || pad & PAD_BUTTON_START) homePressed = 1;
        if (wpad || pad) anyPressed = 1;
    }
}

// --- pairing, one step per frame ----------------------------------------------------------------
typedef enum { STARTING, SEARCHING, READING_NAMES, CONNECTING, SAVING, DONE, FAILED } Step;

static Step step = STARTING;
static u64 stepStart;
static int searchRound = 0;
static int order[MAX_DEVS], orderCount = 0, orderIndex = 0, nameRequested = 0;
static struct bd_addr target;

// The devices the last finished search found, for the screen.
static struct bd_addr shown[MAX_DEVS];
static int shownCount = 0;
static char shownLabels[UI_MAX_DEVICES][64];

static float secondsSince(u64 start) { return ticks_to_millisecs(diff_ticks(start, gettime())) / 1000.0f; }
static void goTo(Step next) { step = next; stepStart = gettime(); }

static void startSearch(void) {
    searchRound++;
    if (searchRound % 5 == 0) seenCount = 0; // now and then re-read everything (names can change)
    inquiryDone = 0;
    foundCount = 0;
    BTE_Inquiry(BD_MAX_INQUIRY_DEVS, TRUE, onInquiry);
    goTo(SEARCHING);
}

static void startConnecting(const struct bd_addr *a, const char *name) {
    bd_addr_set(&target, a);
    struct pad_name_info *info = malloc(sizeof(struct pad_name_info));
    if (info) {
        memset(info, 0, sizeof(*info));
        bd_addr_set(&info->bdaddr, &target);
        strncpy((char *)info->name, name, BD_NAME_LEN - 1);
        // libogc's own handler: picks a slot, connects, pairs (PIN = Wii address) and
        // registers the remote in SYSCONF. It frees info.
        __wpad_read_remote_name_finished(ERR_OK, info);
    }
    goTo(CONNECTING);
}

static void advance(void) {
    switch (step) {
    case STARTING:
        // WPAD brings up the Bluetooth stack (it loads the stored link keys first).
        if (WPAD_GetStatus() == WPAD_STATE_ENABLED) startSearch();
        else if (secondsSince(stepStart) > 15) goTo(FAILED);
        break;
    case SEARCHING:
        // A GIAC inquiry lasts 3.84 s. If nothing answers, BTE retries on its own.
        if (!inquiryDone) {
            if (secondsSince(stepStart) > 20) startSearch();
            break;
        }
        for (int i = 0; i < foundCount; i++) bd_addr_set(&shown[i], &found[i].addr);
        shownCount = foundCount;
        // Phones (major class 2) and peripherals (5) first.
        orderCount = 0;
        for (int pass = 0; pass < 2; pass++)
            for (int i = 0; i < foundCount; i++) {
                int mc = majorClass(found[i].cod);
                if ((pass == 0) == (mc == 2 || mc == 5)) order[orderCount++] = i;
            }
        orderIndex = 0;
        nameRequested = 0;
        goTo(READING_NAMES);
        break;
    case READING_NAMES: {
        if (!nameRequested) {
            while (orderIndex < orderCount) {
                Seen *known = seenEntry(&found[order[orderIndex]].addr);
                if (!known || known->match != 0) break;
                orderIndex++;
            }
            if (orderIndex >= orderCount) { startSearch(); break; }
            requestName(&found[order[orderIndex]].addr);
            nameRequested = 1;
            stepStart = gettime();
            break;
        }
        const struct bd_addr *a = &found[order[orderIndex]].addr;
        if (nameDone) {
            if (nameStatus == 0) {
                int match = !strncmp(NAME_PREFIX, nameBuf, strlen(NAME_PREFIX));
                remember(a, match, nameBuf);
                if (match) { startConnecting(a, nameBuf); break; }
            }
        } else if (secondsSince(stepStart) < 8) {
            break;
        }
        orderIndex++;
        nameRequested = 0;
        break;
    }
    case CONNECTING:
        if (isRegistered(&target)) goTo(SAVING);
        else if (secondsSince(stepStart) > 30) {
            remember(&target, -1, NULL);
            startSearch();
        }
        break;
    case SAVING:
        // libogc's save thread writes SYSCONF after registering; save once more to be sure.
        if (secondsSince(stepStart) > 1.5f) {
            CONF_SaveChanges();
            goTo(DONE);
        }
        break;
    case DONE:
    case FAILED:
        break;
    }
}

static UiPhase phaseOf(Step s) {
    switch (s) {
    case STARTING: return UI_STARTING;
    case SEARCHING: case READING_NAMES: return UI_SEARCHING;
    case CONNECTING: return UI_PAIRING;
    case SAVING: case DONE: return UI_PAIRED;
    case FAILED: return UI_FAILED;
    }
    return UI_STARTING;
}

static void describeDevices(UiState *ui) {
    ui->deviceCount = shownCount;
    for (int i = 0; i < UI_MAX_DEVICES && i < shownCount; i++) {
        Seen *known = seenEntry(&shown[i]);
        if (known && known->name[0]) strcpy(shownLabels[i], known->name);
        else fmtAddr(&shown[i], shownLabels[i]);
        ui->devices[i] = shownLabels[i];
    }
}

int main(int argc, char **argv) {
    CONF_Init();
    initVideo();
    PAD_Init();
    WPAD_Init();
    WPAD_SetHostSyncButtonCallback(onSyncButton);
    SYS_SetResetCallback(onReset);
    SYS_SetPowerCallback(onPower);

    u64 start = gettime(), phaseStart = start;
    UiState ui = {UI_STARTING};
    goTo(STARTING);
    while (!quit) {
        readInput();
        if (homePressed) break;
        if (step == FAILED && anyPressed) break;
        // Let the check mark settle before taking "any button".
        if (step == DONE && anyPressed && secondsSince(phaseStart) > 2.2f) break;
        advance();

        UiPhase phase = phaseOf(step);
        if (phase != ui.phase) { ui.phase = phase; phaseStart = gettime(); }
        ui.phaseTime = secondsSince(phaseStart);
        ui.time = secondsSince(start);
        describeDevices(&ui);
        uiRender(pixels, &ui);
        present();
    }

    WPAD_Shutdown();
    // Skip the Homebrew Channel (it doesn't let the phone back in) and go to the System Menu,
    // where the phone reconnects like any synced remote.
    SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
    return 0;
}
