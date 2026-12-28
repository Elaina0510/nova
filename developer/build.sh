#!/bin/sh
# Build NOVA for the camera.   ./build.sh [base]   (default 0x80c000: right after the SD monitor; _end must stay below 0x910000)
#
# Two flavours, both built every time (slim, phase 1):
#   release  out/NOVA.BIN, out/nova.sym, out/GX80LDR_nova.BIN (SD-boot payload), out/nova_payload.sym
#            no emulator test hooks, no developer tools (screenshot)
#   test     out/test/NOVA.BIN, out/test/nova.sym, out/test/GX80LDR_nova.BIN, out/test/nova_payload.sym
#            -DNOVA_TEST: the test entry points emu.py calls are kept (-u below) and the screenshot tool is in the menu.
#            emu.py and the test/ scripts run this flavour by default (NOVA_OUT=out/test).
#   FLAVOUR=release / FLAVOUR=test builds only one of them.
#
# Firmware version (port13): FW=12 (default) builds for v1.2 as above. FW=13 ./build.sh builds for v1.3 into out/v13/
# (release) and out/v13/test (test flavour), same file names; the default v1.2 outputs are not touched. It runs
# tools/port13/mkv13.py, which writes a rewritten copy of this tree to out/v13/tree (every firmware address relocated and
# verified, original-byte checks re-taken from the v1.3 image) and STOPS THE BUILD on any unverified address or
# unclassified literal. The card dispatcher (out/card/: GX80LDR.BIN + NOVA12.BIN + NOVA13.BIN) is made by CARD=1 (both).
set -e
cd "$(dirname "$0")"; BASE=${1:-0x80c000}; SDK=${SDK:-sdk}
FW=${FW:-12}
if [ "$FW" = 13 ] && [ -z "$NOVA_GEN13" ]; then
  PY=${PY:-python3}
  $PY tools/mksites.py . > src/unhook_tab.inc.new 2>/dev/null && mv src/unhook_tab.inc.new src/unhook_tab.inc || { echo "mksites refused"; rm -f src/unhook_tab.inc.new; exit 2; }
  mkdir -p out/v13 out/v13/test
  $PY tools/port13/mkv13.py "$PWD" "$PWD/out/v13/tree" || { echo "FW=13: mkv13 refused (unverified address / literal): NO v1.3 BUILD"; exit 2; }
  ( cd out/v13/tree && NOVA_GEN13=1 FW=13 SDK=sdk13 sh build.sh "$@" )
  for f in NOVA.BIN GX80LDR_nova.BIN nova.sym nova_payload.sym nova.elf novap.elf; do
    [ -f out/v13/tree/out/$f ] && cp out/v13/tree/out/$f out/v13/; [ -f out/v13/tree/out/test/$f ] && cp out/v13/tree/out/test/$f out/v13/test/; done
  cp out/v13/tree/V13_REWRITE.tsv out/v13/
  echo "FW=13: out/v13/ (release) and out/v13/test (test flavour); rewrite log out/v13/V13_REWRITE.tsv"
  exit 0
fi
# warm-restart unhook table (both firmware versions) generated from the sources when decrypted firmware images are present
if [ -z "$NOVA_GEN13" ] && [ -f "${GX80_ROOT:-..}/decrypted_v12/program.plaintext.bin" ] && [ -f "${GX80_ROOT:-..}/decrypted_v13/program.plaintext.bin" ]; then
  PY=${PY:-python3}
  $PY tools/mksites.py . > src/unhook_tab.inc.new 2>/dev/null || { echo "mksites refused: see $PY tools/mksites.py ."; rm -f src/unhook_tab.inc.new; exit 2; }
  mv src/unhook_tab.inc.new src/unhook_tab.inc; fi
FWDEF="-DNOVA_FW=$FW"; mkdir -p out out/test
CF="--target=armv7a-none-eabi -mthumb -mcpu=cortex-a7 -mfloat-abi=soft -Os -ffreestanding -fno-builtin -nostdlib -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-pic -mno-unaligned-access -ffunction-sections -fdata-sections -I$SDK -Isrc -Wall -Wno-misleading-indentation -Wno-parentheses -Wno-unused-function $FWDEF"
# S9 (build 3): the S9-style menu (s9menu + natmenu, built -Os) is always in; theme2 keeps its full 120 KiB pool in FAR.
# S9=0 builds without it (+ -DNOVA_NO_S9 no-op stubs), for comparison only.
S9=${S9:-1}; LIST="fw gfx menu pages feat looks assets lut3d native theme2 opengate cube ui can filmdb pstyle hud disp ovl lutc grain g9grain monograin expo usbcam g9menu g9_ae g9_night g9_camset g9_afscope g9_fnx g9_rating g9_folder i18n snap"
if [ "$S9" = 1 ]; then LIST="$LIST s9menu natmenu"; fi
# emulator entry points (test flavour only): kept although nothing in NOVA calls them
TESTSYMS="menu_test_screen menu_test_sel menu_test_select menu_test_row_y s9_test_find s9_test_find_nat s9_test_force_state s9_test_label s9_test_value s9_test_misc s9_state s9_goto menu_goto_tab hud_get_stats hud_set_sync hud_remove hud_rect_free cinelike_current_style hud_menu_frame_copies theme2_patched_words theme2_font_state hud_hidden_reason feat_sscan_text feat_webcam_text feat_film_table nova_look_size"
one() {   # $1 = flavour (release|test), $2 = output dir
  T=$(mktemp -d -p .); FX=""; LU=""
  if [ "$1" = test ]; then FX="-DNOVA_TEST"; for s in $TESTSYMS; do LU="$LU -u $s"; done; fi
  for f in $LIST; do X=""; if [ "$S9" = 1 ]; then case $f in gfx|lut3d|lutc|grain|g9grain|monograin) X="-O3";; esac; else case $f in fw|menu|pages|feat) X="-DNOVA_NO_S9";; gfx|lut3d|lutc|grain|g9grain|monograin) X="-O3";; esac; fi
    [ -f src/$f.c ] && clang $CF $FX $X -c src/$f.c -o $T/$f.o & done; wait
  clang $CF $FX -c src/tramp.S -o $T/tramp.o
  ld.lld -T nova.ld --defsym=NOVA_BASE=$BASE --gc-sections $LU $T/*.o -o $T/nova.elf
  llvm-objcopy -O binary $T/nova.elf $2/NOVA.BIN; llvm-nm $T/nova.elf | sort > $2/nova.sym
  if llvm-nm -u $T/nova.elf | grep -q .; then echo "UNDEFINED SYMBOLS ($1):"; llvm-nm -u $T/nova.elf; exit 1; fi
  # standalone variant: NOVA as the loader payload itself (GXLD header, linked at 0x800000), with the USB mailbox built in
  FWX=""; if [ "$S9" != 1 ]; then FWX="-DNOVA_NO_S9"; fi   # S9:
  clang $CF $FX $FWX -DNOVA_PAYLOAD -c src/fw.c -o $T/fw.o
  ld.lld -T nova_payload.ld --gc-sections $LU $T/*.o -o $T/novap.elf
  llvm-objcopy -O binary $T/novap.elf $2/GX80LDR_nova.BIN; llvm-nm $T/novap.elf | sort > $2/nova_payload.sym
  [ -n "$KEEP" ] && cp $T/nova.elf $T/novap.elf $2/; rm -rf $T
  echo "$1: $(stat -c %s $2/NOVA.BIN) B NOVA.BIN, $(stat -c %s $2/GX80LDR_nova.BIN) B payload; _end $(grep ' _end$' $2/nova.sym | cut -c1-8) / payload $(grep ' _end$' $2/nova_payload.sym | cut -c1-8) (limit 00910000)"
}
FLAVOUR=${FLAVOUR:-both}
[ "$FLAVOUR" = test ] || one release out
[ "$FLAVOUR" = release ] || one test out/test
# card dispatcher (port13): CARD=1 ./build.sh -> out/card/GX80LDR.BIN (dispatcher) + NOVA12.BIN + NOVA13.BIN (both builds)
if [ -n "$CARD" ]; then
  T=$(mktemp -d -p .); mkdir -p out/card
  clang $CF -Oz -c src/fwdisp.c -o $T/fwdisp.o && ld.lld -T fwdisp.ld $T/fwdisp.o -o $T/fwdisp.elf
  llvm-objcopy -O binary $T/fwdisp.elf out/card/GX80LDR.BIN; llvm-nm $T/fwdisp.elf | sort > out/card/fwdisp.sym; rm -rf $T
  [ -f out/v13/GX80LDR_nova.BIN ] || FW=13 sh build.sh "$@"
  cp out/GX80LDR_nova.BIN out/card/NOVA12.BIN; cp out/v13/GX80LDR_nova.BIN out/card/NOVA13.BIN
  echo "card: out/card/GX80LDR.BIN ($(stat -c %s out/card/GX80LDR.BIN) B dispatcher) + NOVA12.BIN + NOVA13.BIN"
fi
