// Check of src/ps2/start_tile.h on made-up rooms:  gcc -o /tmp/t tools/switch/start_tile_test.c && /tmp/t
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned char bottom[4096], top[4096];
#define START_BYTE(a) ((a) >= 0x0201F020 + 0x2004 ? top[(a) - 0x0201F020 - 0x2004] : bottom[(a) - 0x0200B320 - 0x2004])
#include "../../src/ps2/start_tile.h"

int main(void)
{
    unsigned short taken[2] = { 10 * 64 + 10 };
    int x, y;
    start_tile(10, 10, taken, 1, &x, &y);  // open floor: the tile to the right
    assert(x == 11 && y == 10);
    for (y = 0; y < 64; y++)               // a wall right of the partner, in the top layer only
        top[y * 64 + 11] = 15;
    bottom[10 * 64 + 12] = 0;
    start_tile(10, 10, taken, 1, &x, &y);  // never across it
    assert(x == 9 && y == 10);
    taken[1] = 10 * 64 + 9;                // that one occupied: another on the same side
    start_tile(10, 10, taken, 2, &x, &y);
    assert(x < 11 && !(x == 10 && y == 10) && !(x == 9 && y == 10));
    memset(top, 15, sizeof top);           // walled in: the partner's own tile
    start_tile(10, 10, taken, 1, &x, &y);
    assert(x == 10 && y == 10);
    puts("start_tile: ok");
    return 0;
}
