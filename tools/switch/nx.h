// The Switch's side of boot.c (devkitA64 + libnx; included by boot.c): the controller screen for the players (2-8; shared
// world, as the PS2 build: player 1 works the menus, each player has a view in a stage), controllers, saves and a log
// under sdmc:/switch/fourswords/. The ROM image there is portrom.py's port.gba, the user's own.
// Controller n is player n. With only one controller connected: holding ZR makes it drive player 2 instead, and
// holding ZL makes it drive every player at once
// (obstacles that need two Links). Quit with the HOME button.
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/iosupport.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include "scale.h"

#pragma push_macro("eeprom")  // boot.c's shorthand for the running player's; here it's each player's member
#undef eeprom
#define DIR_ "sdmc:/switch/fourswords/"

static Thread sThreads[8];
static Semaphore sGo[8], sDone;
static Framebuffer sFb;
static int sScreenH;
static PadState sPads[8];
static color_t sShown[8][256 * 160];  // each player's picture (in a stage one renderer draws them all in turn)

static void nx_keep(int i) { memcpy(sShown[i], G->pixels, sizeof sShown[i]); }

// Screen output on a core of its own (core 1), so scaling and the display's conversion of the frame don't take the
// game's time: the main thread hands it a copy of the pictures when it has finished the previous one.
static Thread sPresenter, sHelper;
static Semaphore sPresent, sFree, sHalfGo, sHalfDone;
static color_t sFront[8][256 * 160];
static int sFrontShared;
static volatile double sPresentTime;  // scaling and framebufferEnd, without the wait for the display
static volatile double sScaleTime;    // the scaling alone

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

// the sound choices: the GBA's mix, high quality, and (with fsae.app) high quality with the DSi version's music
static int sHaveDsi;
static const char *sound_name(void) { return sDsi ? "DSi music" : sHQ ? "high quality" : "GBA"; }
static void next_sound(void)
{
    if (sDsi)
        sDsi = sHQ = 0, sCgbMute = 0, dsi_stop_all();
    else if (!sHQ)
        sHQ = 1;
    else if (sHaveDsi)
        sDsi = 1;  // from the game's next song change or restart
    else
        sHQ = 0;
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

// ---- sound: audout (48 kHz stereo), one buffer a frame ----
// The game makes 803.6 samples a frame (a GBA frame is 1/59.73 s) and the display runs 60 frames a second, so each
// frame's samples are fitted to a few fewer, or a few more or less again to hold about 3 buffers (50 ms) queued.
#define ABUFS 8
static AudioOutBuffer sABuf[ABUFS];
static int sAudioOk, sAFree[ABUFS], sNAFree, sUnderruns, sDropped;

static void audio_start(void)
{
    int i;
    if (R_FAILED(audoutInitialize()) || R_FAILED(audoutStartAudioOut())) {
        fprintf(stderr, "no audio output\n");
        return;
    }
    for (i = 0; i < ABUFS; i++) {
        sABuf[i].buffer = aligned_alloc(0x1000, 0x2000);
        sABuf[i].buffer_size = 0x2000;
        if (!sABuf[i].buffer)
            return;
        sAFree[sNAFree++] = i;
    }
    sAudioOk = sSound = 1;
}

static void audio_frame(void)
{
    AudioOutBuffer *done = NULL;
    u32 count = 0;
    int i, n = sFrameAudioN, queued, out, k;
    short *to;
    sFrameAudioN = 0;
    if (!sAudioOk)
        return;
    while (R_SUCCEEDED(audoutGetReleasedAudioOutBuffer(&done, &count)) && count && done) {
        sAFree[sNAFree++] = done - sABuf;
        done = NULL;
    }
    queued = ABUFS - sNAFree;
    if (!n)
        return;
    if (!queued)
        sUnderruns++;
    if (!sNAFree) {
        sDropped++;
        return;
    }
    out = (int)(n * 59.7275f / 60) + (queued > 4 ? -8 : queued < 3 ? 8 : 0);
    if (out < 1 || out > 2048)
        out = n > 2048 ? 2048 : n;
    i = sAFree[--sNAFree];
    to = sABuf[i].buffer;
    for (k = 0; k < out; k++) {
        float at = (float)k * n / out, t;
        int a = (int)at, b = a + 1 < n ? a + 1 : a;
        t = at - a;
        to[2 * k] = sFrameAudio[a][0] + (sFrameAudio[b][0] - sFrameAudio[a][0]) * t;
        to[2 * k + 1] = sFrameAudio[a][1] + (sFrameAudio[b][1] - sFrameAudio[a][1]) * t;
    }
    sABuf[i].data_size = out * 4;
    sABuf[i].data_offset = 0;
    if (R_FAILED(audoutAppendAudioOutBuffer(&sABuf[i])))
        sAFree[sNAFree++] = i;
}

// ---- controllers and screen ----
// Menus (and the pause menu) take the GBA's own buttons: X and Y are also A and B, ZL and ZR also L and R.
// In a stage the DSi edition's layout: A interacts and lifts (GBA R), B the sword, Y the item (GBA A), - the map (GBA L,
// held). X is the DSi's whistle and L/R its Link swap, neither in the game yet. A left stick click is GBA Select (hides or
// shows the arrows to other players).
static u16 keys(u64 b, int stage)
{
    u16 k = (b & HidNpadButton_Plus ? 8 : 0) | (b & HidNpadButton_AnyRight ? 16 : 0) |
            (b & HidNpadButton_AnyLeft ? 32 : 0) | (b & HidNpadButton_AnyUp ? 64 : 0) |
            (b & HidNpadButton_AnyDown ? 128 : 0);
    if (stage)
        return k | (b & HidNpadButton_A ? 256 : 0) | (b & HidNpadButton_B ? 2 : 0) | (b & HidNpadButton_Y ? 1 : 0) |
               (b & HidNpadButton_Minus ? 512 : 0) | (b & HidNpadButton_StickL ? 4 : 0);
    return k | (b & (HidNpadButton_A | HidNpadButton_X) ? 1 : 0) | (b & (HidNpadButton_B | HidNpadButton_Y) ? 2 : 0) |
           (b & HidNpadButton_Minus ? 4 : 0) | (b & (HidNpadButton_R | HidNpadButton_ZR) ? 256 : 0) |
           (b & (HidNpadButton_L | HidNpadButton_ZL) ? 512 : 0);
}

// A single Joy-Con is held sideways, SL and SR on top; the system reports its buttons as if upright.
static int single(const PadState *p)
{
    u32 style = padGetStyleSet(p);
    return style & HidNpadStyleTag_NpadJoyLeft ? 1 : style & HidNpadStyleTag_NpadJoyRight ? 2 : 0;
}

static u16 pad_keys(const PadState *p, u64 b, int stage)
{
    // per Joy-Con: A (right, top), B (bottom, left), Select (stick click), Start, then the stick as held: right,
    // left, up, down; R, L
    static const u64 map[2][10] = {
        { HidNpadButton_Down | HidNpadButton_Right, HidNpadButton_Left | HidNpadButton_Up, HidNpadButton_StickL,
          HidNpadButton_Minus, HidNpadButton_StickLDown, HidNpadButton_StickLUp, HidNpadButton_StickLRight,
          HidNpadButton_StickLLeft, HidNpadButton_LeftSR, HidNpadButton_LeftSL },
        { HidNpadButton_X | HidNpadButton_Y, HidNpadButton_A | HidNpadButton_B, HidNpadButton_StickR,
          HidNpadButton_Plus, HidNpadButton_StickRUp, HidNpadButton_StickRDown, HidNpadButton_StickRLeft,
          HidNpadButton_StickRRight, HidNpadButton_RightSR, HidNpadButton_RightSL },
    };
    // GBA key bits in the same order
    static const u16 bit[10] = { 1, 2, 4, 8, 16, 32, 64, 128, 256, 512 };
    // in a stage, by position: right interacts (GBA R), bottom the sword, left the item (GBA A), top nothing (whistle)
    static const u64 face[2][3] = {
        { HidNpadButton_Down, HidNpadButton_Left, HidNpadButton_Up },
        { HidNpadButton_X, HidNpadButton_A, HidNpadButton_B },
    };
    int side = single(p), i;
    u16 k = 0;
    if (!side)
        return keys(b, stage);
    for (i = stage ? 3 : 0; i < (stage ? 8 : 10); i++)
        if (b & map[side - 1][i])
            k |= bit[i];
    if (stage)  // the stick click is the map (GBA L)
        k |= (b & face[side - 1][0] ? 256 : 0) | (b & face[side - 1][1] ? 2 : 0) | (b & face[side - 1][2] ? 1 : 0) |
             (b & map[side - 1][2] ? 512 : 0);
    return k;
}

// The screen's size: 720p in handheld or on a 720p TV, else 1080p (a 480p TV gets the system's downscale of it).
static int screen_height(void)
{
    s32 w = 0, h = 0;
    return R_SUCCEEDED(appletGetDefaultDisplayResolution(&w, &h)) && h == 720 ? 720 : 1080;
}

static void screen_open(int h)
{
    sScreenH = h;
    // no framebufferMakeLinear: its conversion runs on one core (about 10 ms at 1080p); blocklinear() is shared by two
    if (R_FAILED(framebufferCreate(&sFb, nwindowGetDefault(), h * 16 / 9, h, PIXEL_FORMAT_RGBA_8888, 2)))
        fprintf(stderr, "can't open a %dp screen\n", h), exit(1);
    fprintf(stderr, "screen: %dp\n", h);
}

static u32 sLinear[1920 * 1088];  // the picture, row by row
static u32 *sScreenPixels, sScreenStride;
static u8 *sBlocks;               // the display's buffer
static int sConvert;              // what the two screen threads do next: 0 scale, 1 convert

static void convert_half(int k)
{
    int rows = (sScreenH + 7) / 8;
    blocklinear(sBlocks, (const u8 *)sLinear, sScreenStride * 4, rows * k / 2, rows * (k + 1) / 2);
}

// Half k of every screen's rows. The presenter (core 1) does the top halves, its helper (core 2) the bottom ones: one
// core took 27 ms for eight screens at 1080p.
static void scale_half(int k)
{
    // outside a stage only player 1's game runs
    int i, n = sFrontShared ? sPlayers : 1;
    for (i = 0; i < n; i++) {
        int x, y, w, h;
        place(n, i, sScreenH * 16 / 9, sScreenH, &x, &y, &w, &h);
        scale(sScreenPixels + y * sScreenStride + x, sScreenStride, w, h, (const u32 *)sFront[i], 256, h * k / 2, h * (k + 1) / 2);
    }
}

static void helper(void *arg)
{
    (void)arg;
    for (;;) {
        semaphoreWait(&sHalfGo);
        if (sConvert)
            convert_half(1);
        else
            scale_half(1);
        semaphoreSignal(&sHalfDone);
    }
}

static void present(void *arg)
{
    int last = -1, count = 0;
    (void)arg;
    for (;;) {
        u32 stride, *out;
        u64 t;
        semaphoreWait(&sPresent);
        if (++count % 15 == 0 && screen_height() != sScreenH) {  // docked or undocked
            framebufferClose(&sFb);
            screen_open(screen_height());
            last = -1;
        }
        out = framebufferBegin(&sFb, &stride);  // waits for the display: 60 frames a second at most
        t = armGetSystemTick();
        stride /= 4;
        sBlocks = (u8 *)out;
        // the linear picture keeps its contents: cleared when the layout changes
        if (sFrontShared != last)
            memset(sLinear, 0, stride * 4 * sScreenH), last = sFrontShared;
        sScreenPixels = sLinear, sScreenStride = stride;
        sConvert = 0;
        semaphoreSignal(&sHalfGo);
        scale_half(0);
        semaphoreWait(&sHalfDone);
        sScaleTime += (double)(armGetSystemTick() - t) / armGetSystemTickFreq();
        sConvert = 1;
        semaphoreSignal(&sHalfGo);
        convert_half(0);
        semaphoreWait(&sHalfDone);
        framebufferEnd(&sFb);  // flushes the cache and shows the buffer
        sPresentTime += (double)(armGetSystemTick() - t) / armGetSystemTickFreq();
        semaphoreSignal(&sFree);
    }
}

static void nx_frame(void)  // after each frame: the screens, then the keys for the next one
{
    static u64 tick, last;
    static double game0, draw0, out0, scale0, worst;
    static int late, under0, drop0;
    int i, stage;
    u64 b0, over;
    if (!appletMainLoop()) {
        saves(0);
        semaphoreWait(&sFree);
        framebufferClose(&sFb);
        exit(0);
    }
    semaphoreWait(&sFree);  // the previous frame is out: this paces the game at the display's rate
    memcpy(sFront, sShown, sPlayers * sizeof sShown[0]);
    sFrontShared = sShared;
    semaphoreSignal(&sPresent);
    {  // the time from one frame to the next: late if it missed the display's
        u64 t = armGetSystemTick();
        double ms = last ? (t - last) * 1000.0 / armGetSystemTickFreq() : 0;
        late += ms > 1000.0 / 60 * 1.5;
        if (ms > worst)
            worst = ms;
        last = t;
    }
    audio_frame();
    for (i = 0; i < 8; i++)  // all 8: any other connected controller turns the overrides off
        padUpdate(&sPads[i]);
    b0 = padGetButtons(&sPads[0]);
    if (!single(&sPads[0]) && padGetButtonsDown(&sPads[0]) & HidNpadButton_StickR) {  // compare the mixes while playing
        next_sound();
        fprintf(stderr, "frame %u: sound %s\n", sFrame, sound_name());
    }
    // with only one controller connected: ZL makes it drive all, ZR alone player 2 only
    for (i = 1; i < 8 && !padIsConnected(&sPads[i]); i++)
        ;
    over = i == 8 && !single(&sPads[0]) ? b0 & (HidNpadButton_ZL | HidNpadButton_ZR) : 0;
    // gUnknown_03000E20.unk11 is non-zero while the pause menu is open
    stage = sShared && !R8(0x03000E31);
    // ZL and ZR also stay L and R (in menus) on controller 1's own player (player 1, even while ZR sends the rest to player
    // 2); the players it drives don't get the L or R of the trigger held to drive them
    sGba[0].held = pad_keys(&sPads[0], over == HidNpadButton_ZR ? b0 & HidNpadButton_ZR : b0, stage);
    b0 &= ~(u64)(HidNpadButton_ZL | HidNpadButton_ZR);
    for (i = 1; i < sPlayers; i++)
        sGba[i].held = pad_keys(&sPads[i], padGetButtons(&sPads[i]), stage) |
                       (over & HidNpadButton_ZL || (i == 1 && over & HidNpadButton_ZR) ? keys(b0, stage) : 0);
    saves(0);
    if (sFrame % 600 == 599) {  // the frame cost, without the wait for the display
        double drawn = sRenderTime, shown = sPresentTime;
        u64 t = armGetSystemTick();
        fprintf(stderr, "frame %u: %d players, %s, %.1f frames a second, %d late, longest %.1f ms\n", sFrame + 1, sPlayers,
                sShared ? "in a stage" : "menus", tick ? 600.0 * armGetSystemTickFreq() / (t - tick) : 0.0, late, worst);
        fprintf(stderr, "  a frame: drawing %.2f ms, game %.2f ms, screen output %.2f ms (scaling %.2f)\n", (drawn - draw0) * 1000 / 600,
                (sGameTime - game0) * 1000 / 600, (shown - out0) * 1000 / 600,
                (sScaleTime - scale0) * 1000 / 600);
        scale0 = sScaleTime;
        fprintf(stderr, "  sound %s: queue ran empty %d times, %d frames dropped\n", sound_name(), sUnderruns - under0,
                sDropped - drop0);
        out0 = shown, late = 0, worst = 0, under0 = sUnderruns, drop0 = sDropped;
        tick = t, draw0 = drawn, game0 = sGameTime;
        fflush(stderr);
    }
}

// The Switch's own controller screen: everyone presses L+R, and the players are the controllers that joined (2 at
// least: with one, ZR and ZL drive the others). 0: cancelled. SaltyNX (a sysmodule that hooks games) makes this and
// every other system screen crash the Switch when the program runs over a game (2026-12-03).
static int choose_controllers(void)
{
    HidLaControllerSupportArg arg;
    HidLaControllerSupportResultInfo info;
    Result r;
    hidLaCreateControllerSupportArg(&arg);
    arg.hdr.player_count_min = 1;
    arg.hdr.player_count_max = 8;
    arg.hdr.enable_take_over_connection = 0;  // everyone joins afresh, so the screen always appears
    r = hidLaShowControllerSupportForSystem(&info, &arg, false);
    if (R_FAILED(r)) {
        fprintf(stderr, "controller screen: 0x%x\n", r);
        return 0;
    }
    return info.player_count < 2 ? 2 : info.player_count;
}

// shortcut: a text screen in front of it, for the sound choice and for testing with a set count (handheld too, which
// the controller screen doesn't allow for several players)
static int sStage;  // a DSi run's first stage (dsi_level.h), 0: the game's own stages

static int menu(void)  // the player count, 0: quit
{
    PadState pad;
    int n = 2, chosen = 0;
    const char *note = "";
    padInitializeAny(&pad);
    consoleInit(NULL);
    while (!chosen && appletMainLoop()) {
        u64 down;
        padUpdate(&pad);
        down = padGetButtonsDown(&pad);
        if (down & HidNpadButton_X)
            next_sound();
        if (sHaveDsi && down & (HidNpadButton_R | HidNpadButton_ZR))
            sStage = !sStage ? 123 : sStage == 125 ? 132 : sStage == 134 ? 0 : sStage + 1;
        if (sHaveDsi && down & (HidNpadButton_L | HidNpadButton_ZL))
            sStage = !sStage ? 134 : sStage == 132 ? 125 : sStage == 123 ? 0 : sStage - 1;
        if (down & (HidNpadButton_AnyUp | HidNpadButton_AnyRight))
            n = n == 8 ? 2 : n + 1;
        if (down & (HidNpadButton_AnyDown | HidNpadButton_AnyLeft))
            n = n == 2 ? 8 : n - 1;
        if (down & HidNpadButton_Y)
            chosen = n;
        if (down & (HidNpadButton_A | HidNpadButton_Plus | HidNpadButton_Minus)) {
            consoleExit(NULL);
            if (!(chosen = choose_controllers()))
                note = "The controller screen was closed or failed (see log.txt).";
            consoleInit(NULL);
        }
        char stage[32] = "off";
        if (sStage)
            snprintf(stage, sizeof stage, "%s %d", sStage < 132 ? "Realm of Memories" : "Hero's Trial",
                     sStage < 132 ? sStage - 122 : sStage - 131);
        printf("\x1b[2J\x1b[3;3HFour Swords port"
               "\x1b[6;3HA: choose controllers and start"
               "\x1b[8;3HX: sound: %s (in a game: click the right stick)"
               "\x1b[11;3HTesting: D-pad sets players < %d >, Y starts with them."
               "\x1b[12;3HOnly one controller connected: hold ZR to drive player 2, ZL to drive everyone."
               "\x1b[14;3H%s%s"
               "\x1b[16;3H%s",
               sound_name(), n, sHaveDsi ? "L/R: DSi area: " : "", sHaveDsi ? stage : "", note);
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return chosen;
}

// stderr goes to log.txt and, when started with nxlink -s, to the computer as well
static int sLogFile = -1, sLogSocket = -1;

// A card write can take tens of milliseconds, so lines are queued and a thread writes them; log_flush, also at exit,
// writes what is queued. A full queue drops the line.
static char sLogQueue[8192];
static size_t sLogQueued;
static Mutex sLogLock, sLogWriting;
static Semaphore sLogGo;
static Thread sLogger;

static void log_flush(void)
{
    static char out[sizeof sLogQueue];
    size_t n;
    mutexLock(&sLogWriting);
    mutexLock(&sLogLock);
    memcpy(out, sLogQueue, n = sLogQueued);
    sLogQueued = 0;
    mutexUnlock(&sLogLock);
    if (n && sLogFile >= 0 && (write(sLogFile, out, n) < 0 || fsync(sLogFile) < 0))
        sLogFile = -1;
    mutexUnlock(&sLogWriting);
}

static void logger(void *arg)
{
    (void)arg;
    for (;;) {
        semaphoreWait(&sLogGo);
        log_flush();
    }
}

static ssize_t log_write(struct _reent *r, void *fd, const char *p, size_t n)
{
    (void)r, (void)fd;
    mutexLock(&sLogLock);
    if (n <= sizeof sLogQueue - sLogQueued)
        memcpy(sLogQueue + sLogQueued, p, n), sLogQueued += n;
    mutexUnlock(&sLogLock);
    semaphoreSignal(&sLogGo);
    if (sLogSocket >= 0)  // never waits for the network: a full socket loses the line there, not in the file
        send(sLogSocket, p, n, MSG_DONTWAIT);
    return n;
}

static void log_open(void)
{
    static const devoptab_t dev = { .name = "log", .write_r = log_write };
    sLogFile = open(DIR_ "log.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (__nxlink_host.s_addr && R_SUCCEEDED(socketInitializeDefault()))
        sLogSocket = nxlinkConnectToHost(false, false);
    semaphoreInit(&sLogGo, 0);
    if (R_FAILED(threadCreate(&sLogger, logger, NULL, NULL, 0x4000, 0x2D, 2)) || R_FAILED(threadStart(&sLogger)))
        return;  // no log rather than a stalling one
    atexit(log_flush);
    devoptab_list[STD_ERR] = &dev;
    setvbuf(stderr, NULL, _IONBF, 0);
}

static int nx_start(void)  // the folder, log, ROM, screen and controllers; 0: no ROM
{
    FILE *f;
    mkdir("sdmc:/switch", 0777);
    mkdir("sdmc:/switch/fourswords", 0777);
    log_open();
    if (!(f = fopen(DIR_ "port.gba", "rb")) || fread(rom, 1, sizeof rom, f) < 0x800000) {
        message("Missing or short ROM image:\n  " DIR_ "port.gba\nCopy the port.gba built from your own ROM there.");
        return 0;
    }
    fclose(f);
    {  // the program holds code translated from one particular port.gba
        u32 sum = 0, i;
        for (i = 0; i < 0x800000; i += 4)
            sum += *(u32 *)(rom + i);
        if (sum != PORT_SUM) {
            message("This port.gba doesn't belong to this fourswords.nro.\nCopy both files from the same build to " DIR_);
            return 0;
        }
    }
    sHaveDsi = dsi_load(DIR_ "fsae.app");
    fprintf(stderr, "DSi music: %s\n", sHaveDsi ? "fsae.app loaded" : "no fsae.app");
    {
        int i;
        padConfigureInput(8, HidNpadStyleSet_NpadStandard);
        hidSetNpadJoyHoldType(HidNpadJoyHoldType_Horizontal);  // single Joy-Cons join with SL + SR
        if (!(sPlayers = menu()))
            return 0;
        sOneWorld = 1;
        fprintf(stderr, "%d players\n", sPlayers);
        if (sStage && !lv_run(DIR_ "fsae.app", sStage)) {
            message("Can't load the DSi stages from\n  " DIR_ "fsae.app");
            return 0;
        }
        padInitialize(&sPads[0], HidNpadIdType_No1, HidNpadIdType_Handheld);
        for (i = 1; i < 8; i++)
            padInitialize(&sPads[i], (HidNpadIdType)(HidNpadIdType_No1 + i));
    }
    screen_open(screen_height());
    audio_start();
    semaphoreInit(&sDone, 0);
    semaphoreInit(&sPresent, 0);
    semaphoreInit(&sFree, 1);
    semaphoreInit(&sHalfGo, 0);
    semaphoreInit(&sHalfDone, 0);
    if (R_FAILED(threadCreate(&sHelper, helper, NULL, NULL, 0x10000, 0x2C, 2)) || R_FAILED(threadStart(&sHelper))) {
        fprintf(stderr, "can't start the second screen thread\n");
        return 0;
    }
    if (R_FAILED(threadCreate(&sPresenter, present, NULL, NULL, 0x10000, 0x2C, 1)) || R_FAILED(threadStart(&sPresenter))) {
        fprintf(stderr, "can't start the screen thread\n");
        return 0;
    }
    return 1;
}
#pragma pop_macro("eeprom")
