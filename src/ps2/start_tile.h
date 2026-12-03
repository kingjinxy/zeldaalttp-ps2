// Where players 5-8 start (shared.c; tools/switch/shared.h): the nearest free tile reachable from their partner's
// (player n - 4's) over open floor, so never behind a wall. The room has a collision byte per 16px tile in each map
// layer (bottom 0x0200B320, top 0x0201F020, +0x2004, 64 x 64; 0: open); open here means open in both. No tile within
// reach: the partner's own. shortcut: pits and water have collision 0 too; check tile types if a Link starts on one.
// START_BYTE(a) reads a byte of the game's memory.
static void start_tile(int px, int py, const unsigned short *taken, int ntaken, int *tx, int *ty)
{
    static const signed char dir[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
    unsigned short queue[64];
    int n = 1, at, d, i;
    *tx = px, *ty = py;
    queue[0] = py * 64 + px;
    for (at = 0; at < n; at++) {
        int x = queue[at] & 63, y = queue[at] >> 6;
        for (i = 0; i < ntaken && taken[i] != queue[at]; i++)
            ;
        if (at && i == ntaken) {
            *tx = x, *ty = y;
            return;
        }
        for (d = 0; d < 4; d++) {
            int nx = x + dir[d][0], ny = y + dir[d][1], k;
            if ((unsigned)nx > 63 || (unsigned)ny > 63 || START_BYTE(0x0200B320 + 0x2004 + ny * 64 + nx) ||
                START_BYTE(0x0201F020 + 0x2004 + ny * 64 + nx))
                continue;
            for (k = 0; k < n && queue[k] != ny * 64 + nx; k++)
                ;
            if (k == n && n < 64)
                queue[n++] = ny * 64 + nx;
        }
    }
}
