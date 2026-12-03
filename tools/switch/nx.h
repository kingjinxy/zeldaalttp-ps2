// The Switch's side of boot.c (devkitA64 + libnx; included by boot.c): two linked players side by side, controllers,
// saves and a log under sdmc:/switch/fourswords/. The ROM image there is portrom.py's port.gba, the user's own.
// Controllers 1 and 2 are players 1 and 2. For one person: holding ZR makes controller 1 drive player 2 instead, and
// holding ZL makes it drive both at once (obstacles that need two Links). Quit with the HOME button.
#include <sys/stat.h>

#pragma push_macro("eeprom")  // boot.c's shorthand for the running player's; here it's each player's member
#undef eeprom
#define DIR_ "sdmc:/switch/fourswords/"

static Thread sThreads[2];
static Semaphore sGo[2], sDone;
static Framebuffer sFb;
static PadState sPads[2];

// ---- the games' coroutines: a thread each, only one of them (or the main thread) running at a time ----
static void game(void);
static void co_entry(void *arg)
{
    semaphoreWait(&sGo[(intptr_t)arg]);
    game();
}
static void co_create(int i)
{
    semaphoreInit(&sGo[i], 0);
    if (R_FAILED(threadCreate(&sThreads[i], co_entry, (void *)(intptr_t)i, NULL, 0x100000, 0x2C, -2)) ||
        R_FAILED(threadStart(&sThreads[i])))
        fprintf(stderr, "can't start game thread %d\n", i), exit(1);
}
static void co_run(int i)
{
    semaphoreSignal(&sGo[i]);
    semaphoreWait(&sDone);
}
static void co_yield_(int i)
{
    semaphoreSignal(&sDone);
    semaphoreWait(&sGo[i]);
}

// ---- messages, saves ----
static void message(const char *text)  // on screen until + is pressed or the app is closed
{
    PadState pad;
    consoleInit(NULL);
    padInitializeDefault(&pad);
    printf("\n%s\n\nPress + to exit.\n", text);
    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus)
            break;
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
}

static void save_path(char *p, size_t n, int i) { snprintf(p, n, DIR_ "p%d.sav", i + 1); }

static void saves(int load)  // load all, or write the changed ones
{
    char path[64];
    int i;
    for (i = 0; i < sPlayers; i++) {
        FILE *f;
        if (!load && !sGba[i].dirty)
            continue;
        save_path(path, sizeof path, i);
        f = fopen(path, load ? "rb" : "wb");
        if (f) {
            if (load)
                fread(sGba[i].eeprom, 1, 8192, f);  // none yet: stays erased
            else if (fwrite(sGba[i].eeprom, 1, 8192, f) != 8192)
                fprintf(stderr, "short write of %s\n", path);
            else
                sGba[i].dirty = 0;
            fclose(f);
        } else if (!load)
            fprintf(stderr, "can't write %s\n", path);
    }
}

// ---- controllers and screen ----
static u16 keys(u64 b)
{
    return (b & HidNpadButton_A ? 1 : 0) | (b & HidNpadButton_B ? 2 : 0) | (b & HidNpadButton_Minus ? 4 : 0) |
           (b & HidNpadButton_Plus ? 8 : 0) | (b & HidNpadButton_AnyRight ? 16 : 0) | (b & HidNpadButton_AnyLeft ? 32 : 0) |
           (b & HidNpadButton_AnyUp ? 64 : 0) | (b & HidNpadButton_AnyDown ? 128 : 0) | (b & HidNpadButton_R ? 256 : 0) |
           (b & HidNpadButton_L ? 512 : 0);
}

static void nx_frame(void)  // after each frame: both screens at 2x side by side, then the keys for the next one
{
    static u64 tick;
    static double game0, draw0;
    u32 stride, *out, x, y, i;
    u64 b0, b1;
    if (!appletMainLoop()) {
        saves(0);
        framebufferClose(&sFb);
        exit(0);
    }
    out = framebufferBegin(&sFb, &stride);  // waits for the display: 60 frames a second at most
    stride /= 4;
    memset(out, 0, stride * 4 * 720);
    for (i = 0; i < 2; i++) {
        u32 *at = out + 200 * stride + 80 + i * 640;
        for (y = 0; y < 320; y++)
            for (x = 0; x < 480; x++)
                at[y * stride + x] = sGba[i].pixels[(y / 2) * 256 + x / 2] | 0xFF000000u;
    }
    framebufferEnd(&sFb);
    padUpdate(&sPads[0]);
    padUpdate(&sPads[1]);
    b0 = padGetButtons(&sPads[0]), b1 = padGetButtons(&sPads[1]);
    // ZL: controller 1 drives both; ZR alone: player 2 only
    sGba[0].held = (b0 & (HidNpadButton_ZL | HidNpadButton_ZR)) == HidNpadButton_ZR ? 0 : keys(b0);
    sGba[1].held = keys(b1) | (b0 & (HidNpadButton_ZL | HidNpadButton_ZR) ? keys(b0) : 0);
    saves(0);
    if (sFrame % 600 == 599) {  // the frame cost, without the wait for the display
        double all = now() - sStart, drawn = sRenderTime;
        u64 t = armGetSystemTick();
        fprintf(stderr, "frame %u: %.1f frames a second, drawing %.2f ms a frame, game %.2f ms\n", sFrame + 1,
                tick ? 600.0 * armGetSystemTickFreq() / (t - tick) : 0.0, (drawn - draw0) * 1000 / 600,
                (sGameTime - game0) * 1000 / 600);
        (void)all;
        tick = t, draw0 = drawn, game0 = sGameTime;
        fflush(stderr);
    }
}

static int nx_start(void)  // the folder, log, ROM, screen and controllers; 0: no ROM
{
    FILE *f;
    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/fourswords", 0777);
    freopen(DIR_ "log.txt", "w", stderr);
    if (!(f = fopen(DIR_ "port.gba", "rb")) || fread(rom, 1, sizeof rom, f) < 0x800000) {
        message("Missing or short ROM image:\n  " DIR_ "port.gba\nCopy the port.gba built from your own ROM there.");
        return 0;
    }
    fclose(f);
    padConfigureInput(2, HidNpadStyleSet_NpadStandard);
    padInitialize(&sPads[0], HidNpadIdType_No1, HidNpadIdType_Handheld);
    padInitialize(&sPads[1], HidNpadIdType_No2);
    framebufferCreate(&sFb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2);
    framebufferMakeLinear(&sFb);
    semaphoreInit(&sDone, 0);
    return 1;
}
#pragma pop_macro("eeprom")
