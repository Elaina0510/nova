#!/bin/sh
# Host check of spring_step (src/ui.c): a list jump of any length must glide to its target without overshooting.
# Long jumps used to overflow the 16.16 speed (limit 32767 px/s) and the list bounced up and down for ever
# (Live LUT list: wrap from the last row to the first, ~28000 px).   sh test/ui/spring_check.sh
set -e
cd "$(dirname "$0")/../.."; T=$(mktemp -d)
{ echo 'typedef struct { int x, v; } spring;'; awk '/^int spring_step/,/^}/' src/ui.c; cat <<'C'
#include <stdio.h>
int main(void)
{
    static const int from[] = { 28000, 0, 300, 2049, 32000 }, to[] = { 0, 28000, 0, 0, 0 }, hz[] = { 300, 360 }, zeta[] = { 95, 82 };
    int bad = 0;
    for (int k = 0; k < 2; k++) for (unsigned c = 0; c < sizeof from / sizeof from[0]; c++) {
        spring s = { from[c] << 16, 0 }; int target = to[c] << 16, lo = from[c] < to[c] ? from[c] : to[c], hi = from[c] + to[c] - lo, moving = 1, t = 0;
        for (; moving && t < 3000; t += 16) {
            moving = spring_step(&s, target, 16, hz[k], zeta[k]);
            int px = s.x >> 16;
            if (px < lo - 60 || px > hi + 60) { printf("FAIL %d -> %d (%d Hz/100): at %d ms the position is %d px\n", from[c], to[c], hz[k], t, px); bad++; break; }
        }
        if (moving && t >= 3000) { printf("FAIL %d -> %d (%d Hz/100): still moving after 3 s (at %d px)\n", from[c], to[c], hz[k], s.x >> 16); bad++; }
    }
    if (!bad) printf("spring_step: all jumps settle\n");
    return bad != 0;
}
C
} > "$T/t.c"
${CC:-cc} -O2 -w -o "$T/t" "$T/t.c" && "$T/t"; r=$?; rm -rf "$T"; exit $r
