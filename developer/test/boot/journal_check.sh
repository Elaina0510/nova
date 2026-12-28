#!/bin/sh
# Host check of the warm-restart journal (nj_note in src/fw.c, layout in src/unhook.h): rewriting the same firmware
# bytes must not add entries, and replaying the journal must give the firmware its original bytes back.
# A film change rewrites the five style family records (5 x 0x13e bytes, byte by byte). Each one used to add ~290
# entries, so the journal was full at the fourth and later writes were no longer undone.   sh test/boot/journal_check.sh
set -e
cd "$(dirname "$0")/../.."; T=$(mktemp -d)
{ cat <<'C'
#include <stdio.h>
typedef unsigned int u32; typedef unsigned char u8;
#define BASE 0x59a254u
#define LEN  (5 * 0x13e)
static u8 mem[LEN], rom[LEN]; static u32 jbuf[8 + 927 * 6];
#define NJ_AT ((unsigned long)jbuf)
#define NJ_CAP 926u
static u32 irq_lock(void) { return 0; } static void irq_restore(u32 s) { (void)s; }
C
  grep -E '^typedef struct .* nj_(ent|hdr);' src/unhook.h
  awk '/^static inline int uh_persistent/,/^}/' src/unhook.h; awk '/^static inline int uh_nova_ptr_site/,/^}/' src/unhook.h
  echo 'static int nj_on = 1;'
  # the function as it is in fw.c; only its reads of camera memory are pointed at the test's copy
  awk '/^static void nj_note/,/^}/' src/fw.c | sed 's/((volatile u8 \*)a)\[/(\&mem[a - BASE])[/g'
  cat <<'C'
static void poke8(u32 a, u8 v) { nj_note(a, &v, 1, 0); mem[a - BASE] = v; }
int main(void)
{
    nj_hdr *j = (nj_hdr *)jbuf; u32 n1 = 0; int bad = 0;
    for (u32 i = 0; i < LEN; i++) mem[i] = rom[i] = (u8)(i * 7 + (i >> 3));
    for (u32 round = 1; round <= 6; round++) {                       /* six film changes */
        for (u32 i = 0; i < LEN; i++) poke8(BASE + i, (u8)(i * round + 3 * round));
        if (round == 1) n1 = j->n;
    }
    if (j->n != n1 || j->overflow) { printf("FAIL journal grew: %u entries after one change, %u after six, %u writes dropped\n", n1, j->n, j->overflow); bad = 1; }
    for (u32 i = j->n; i-- > 0; ) {                                  /* replay as uh_replay does: newest first, only NOVA's bytes */
        nj_ent *e = &j->e[i]; u32 k;
        for (k = 0; k < e->len && mem[e->addr - BASE + k] == e->mine[k]; k++) ;
        if (k == e->len) for (k = 0; k < e->len; k++) mem[e->addr - BASE + k] = e->orig[k];
    }
    for (u32 i = 0; i < LEN; i++) if (mem[i] != rom[i]) { printf("FAIL replay left byte %u changed\n", i); bad = 1; break; }
    if (!bad) printf("journal: %u entries after one film change and after six, replay restores every byte\n", n1);
    return bad;
}
C
} > "$T/t.c"
grep -q '&mem\[a - BASE\]' "$T/t.c" || { echo "journal_check: nj_note was not found in src/fw.c as expected"; rm -rf "$T"; exit 2; }
${CC:-cc} -O2 -w -o "$T/t" "$T/t.c" && "$T/t"; r=$?; rm -rf "$T"; exit $r
