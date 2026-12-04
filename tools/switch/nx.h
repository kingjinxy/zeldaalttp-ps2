// The Switch's side of boot.c (devkitA64 + libnx; included by boot.c): a start menu for the player count (2-8; shared
// world, as the PS2 build: player 1 works the menus, each player has a view in a stage), controllers, saves and a log
// under sdmc:/switch/fourswords/. The ROM image there is portrom.py's port.gba, the user's own.
// Controller n is player n. For one person: holding ZR makes controller 1 drive player 2 instead, and holding ZL makes
// it drive every player at once (obstacles that need two Links). Quit with the HOME button.
#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>

#pragma push_macro("eeprom")  // boot.c's shorthand for the running player's; here it's each player's member
#undef eeprom
#define DIR_ "sdmc:/switch/fourswords/"

static Thread sThreads[8];
static Semaphore sGo[8], sDone;
static Framebuffer sFb;
static PadState sPads[8];
static color_t sShown[8][256 * 160];  // each player's picture (in a stage one renderer draws them all in turn)

static void nx_keep(int i) { memcpy(sShown[i], G->pixels, sizeof sShown[i]); }

// Screen output on a core of its own (core 1), so scaling and the display's conversion of the frame don't take the
// game's time: the main thread hands it a copy of the pictures when it has finished the previous one.
static Thread sPresenter;
static Semaphore sPresent, sFree;
static color_t sFront[8][256 * 160];
static int sFrontShared;
static volatile double sPresentTime;  // scaling and framebufferEnd, without the wait for the display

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
static u16 keys(u64 b)
{
    return (b & HidNpadButton_A ? 1 : 0) | (b & HidNpadButton_B ? 2 : 0) | (b & HidNpadButton_Minus ? 4 : 0) |
           (b & HidNpadButton_Plus ? 8 : 0) | (b & HidNpadButton_AnyRight ? 16 : 0) | (b & HidNpadButton_AnyLeft ? 32 : 0) |
           (b & HidNpadButton_AnyUp ? 64 : 0) | (b & HidNpadButton_AnyDown ? 128 : 0) | (b & HidNpadButton_R ? 256 : 0) |
           (b & HidNpadButton_L ? 512 : 0);
}

static void put(u32 *out, u32 stride, int i, int atX, int atY, int w, int h)  // player i's picture scaled to w x h
{
    u16 from_x[1280];
    int x, y;
    for (x = 0; x < w; x++)
        from_x[x] = x * 240 / w;
    for (y = 0; y < h; y++) {
        const color_t *from = sFront[i] + y * 160 / h * 256;
        u32 *to = out + (atY + y) * stride + atX;
        for (x = 0; x < w; x++)
            to[x] = from[from_x[x]] | 0xFF000000u;
    }
}

static void present(void *arg)
{
    int last = -1, i;
    (void)arg;
    for (;;) {
        u32 stride, *out;
        u64 t;
        semaphoreWait(&sPresent);
        out = framebufferBegin(&sFb, &stride);  // waits for the display: 60 frames a second at most
        t = armGetSystemTick();
        stride /= 4;
        if (sFrontShared != last)  // the linear buffer keeps its contents: cleared when the layout changes
            memset(out, 0, stride * 4 * 720), last = sFrontShared;
        if (!sFrontShared)  // outside a stage only player 1's game runs
            put(out, stride, 0, 160, 40, 960, 640);
        else if (sPlayers == 2)
            for (i = 0; i < 2; i++)
                put(out, stride, i, 80 + i * 640, 200, 480, 320);
        else if (sPlayers <= 4)  // 2x2
            for (i = 0; i < sPlayers; i++)
                put(out, stride, i, 80 + i % 2 * 640, 20 + i / 2 * 360, 480, 320);
        else  // 3x3 around an empty centre, 1.5x
            for (i = 0; i < sPlayers; i++) {
                int c = i < 4 ? i : i + 1;
                put(out, stride, i, 33 + c % 3 * 427, c / 3 * 240, 360, 240);
            }
        framebufferEnd(&sFb);
        sPresentTime += (double)(armGetSystemTick() - t) / armGetSystemTickFreq();
        semaphoreSignal(&sFree);
    }
}

static void nx_frame(void)  // after each frame: the screens, then the keys for the next one
{
    static u64 tick, last;
    static double game0, draw0, out0, worst;
    static int late, under0, drop0;
    int i;
    u64 b0;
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
    for (i = 0; i < sPlayers; i++)
        padUpdate(&sPads[i]);
    b0 = padGetButtons(&sPads[0]);
    if (padGetButtonsDown(&sPads[0]) & HidNpadButton_X) {  // compare the mixes while playing
        next_sound();
        fprintf(stderr, "frame %u: sound %s\n", sFrame, sound_name());
    }
    // ZL: controller 1 drives all; ZR alone: player 2 only
    sGba[0].held = (b0 & (HidNpadButton_ZL | HidNpadButton_ZR)) == HidNpadButton_ZR ? 0 : keys(b0);
    for (i = 1; i < sPlayers; i++)
        sGba[i].held = keys(padGetButtons(&sPads[i])) |
                       (b0 & HidNpadButton_ZL || (i == 1 && b0 & HidNpadButton_ZR) ? keys(b0) : 0);
    saves(0);
    if (sFrame % 600 == 599) {  // the frame cost, without the wait for the display
        double drawn = sRenderTime, shown = sPresentTime;
        u64 t = armGetSystemTick();
        fprintf(stderr, "frame %u: %d players, %s, %.1f frames a second, %d late, longest %.1f ms\n", sFrame + 1, sPlayers,
                sShared ? "in a stage" : "menus", tick ? 600.0 * armGetSystemTickFreq() / (t - tick) : 0.0, late, worst);
        fprintf(stderr, "  a frame: drawing %.2f ms, game %.2f ms, screen output %.2f ms\n", (drawn - draw0) * 1000 / 600,
                (sGameTime - game0) * 1000 / 600, (shown - out0) * 1000 / 600);
        fprintf(stderr, "  sound %s: queue ran empty %d times, %d frames dropped\n", sound_name(), sUnderruns - under0,
                sDropped - drop0);
        out0 = shown, late = 0, worst = 0, under0 = sUnderruns, drop0 = sDropped;
        tick = t, draw0 = drawn, game0 = sGameTime;
        fflush(stderr);
    }
}

// The Switch's controller screen (hidLaShowControllerSupport) crashed the program and the system on real hardware
// (2026-12-03): taken out until a crash report says why (git history has the call).

#ifdef APPLET_DIAG  // EXTRA=-DAPPLET_DIAG tools/switch/nro.sh: find out why the controller screen crashes
static int sLink = -1;  // to nxlink -s on the PC, when it sent the program

static void step(const char *fmt, ...)  // one line, out before the next step runs: over the network and onto the card
{
    char line[160];
    va_list ap;
    FILE *f;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(line, sizeof line - 1, fmt, ap);
    va_end(ap);
    n = n < 0 ? 0 : n > (int)sizeof line - 2 ? (int)sizeof line - 2 : n;
    line[n++] = '\n';
    if (sLink >= 0)
        write(sLink, line, n);
    if ((f = fopen(DIR_ "diag.txt", "a"))) {
        fwrite(line, 1, n, f);
        fclose(f);
        fsdevCommitDevice("sdmc");
    }
    svcSleepThread(300000000);  // time for the line to leave before a crash
}

static void controller_test(int libnxDefaults)
{
    HidLaControllerSupportArg arg;
    HidLaControllerSupportResultInfo info = {0};
    Result r;
    step("test %s: applet type %d, system version %08x", libnxDefaults ? "defaults" : "as crashed",
         (int)appletGetAppletType(), hosversionGet());
    consoleExit(NULL);
    step("console closed");
    hidLaCreateControllerSupportArg(&arg);
    if (!libnxDefaults) {
        arg.hdr.player_count_min = 1;
        arg.hdr.player_count_max = 8;
        arg.hdr.enable_take_over_connection = 0;
    }
    step("calling hidLaShowControllerSupport: min %d max %d take over %d", arg.hdr.player_count_min,
         arg.hdr.player_count_max, arg.hdr.enable_take_over_connection);
    r = hidLaShowControllerSupport(&info, &arg);
    step("returned 0x%x, %d players", r, info.player_count);
    consoleInit(NULL);
    step("console open again");
}
#endif

// shortcut: a text menu, until the controller screen works
static int menu(void)  // the player count, 0: quit
{
    PadState pad;
    int n = 2, chosen = 0;
    padInitializeAny(&pad);
#ifdef APPLET_DIAG
    if (R_SUCCEEDED(socketInitializeDefault()))
        sLink = nxlinkConnectToHost(false, false);
    step("diagnostic menu, nxlink %s", sLink >= 0 ? "connected" : "not connected");
#endif
    consoleInit(NULL);
    while (!chosen && appletMainLoop()) {
        u64 down;
        padUpdate(&pad);
        down = padGetButtonsDown(&pad);
        if (down & HidNpadButton_X)
            next_sound();
        if (down & (HidNpadButton_AnyUp | HidNpadButton_AnyRight))
            n = n == 8 ? 2 : n + 1;
        if (down & (HidNpadButton_AnyDown | HidNpadButton_AnyLeft))
            n = n == 2 ? 8 : n - 1;
        if (down & (HidNpadButton_A | HidNpadButton_Plus))
            chosen = n;
#ifdef APPLET_DIAG
        if (down & HidNpadButton_Minus)
            controller_test(0);
        if (down & HidNpadButton_L)
            controller_test(1);
#endif
        printf("\x1b[2J\x1b[3;3HFour Swords port - debug menu\x1b[6;3HPlayers: < %d >"
               "\x1b[8;3HSound: %s"
               "\x1b[10;3HD-pad: players    X: sound (also while playing)    A: start"
               "\x1b[12;3HOne controller: hold ZR to drive player 2, ZL to drive everyone.",
               n, sound_name());
#ifdef APPLET_DIAG
        printf("\x1b[15;3HDIAGNOSTIC: - controller screen as it crashed   L: with libnx defaults");
#endif
        consoleUpdate(NULL);
    }
    consoleExit(NULL);
    return chosen;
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
        if (!(sPlayers = menu()))
            return 0;
        sOneWorld = 1;
        fprintf(stderr, "%d players\n", sPlayers);
        padInitialize(&sPads[0], HidNpadIdType_No1, HidNpadIdType_Handheld);
        for (i = 1; i < 8; i++)
            padInitialize(&sPads[i], (HidNpadIdType)(HidNpadIdType_No1 + i));
    }
    framebufferCreate(&sFb, nwindowGetDefault(), 1280, 720, PIXEL_FORMAT_RGBA_8888, 2);
    framebufferMakeLinear(&sFb);
    audio_start();
    semaphoreInit(&sDone, 0);
    semaphoreInit(&sPresent, 0);
    semaphoreInit(&sFree, 1);
    if (R_FAILED(threadCreate(&sPresenter, present, NULL, NULL, 0x10000, 0x2C, 1)) || R_FAILED(threadStart(&sPresenter))) {
        fprintf(stderr, "can't start the screen thread\n");
        return 0;
    }
    return 1;
}
#pragma pop_macro("eeprom")
