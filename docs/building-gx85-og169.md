# Building the GX85 16:9 full-width Open Gate patch (v1.3, GK)

This note documents the Open Gate `16:9 wide` mode added for the GX85 (retail body, region GK, firmware 1.3) and how to
rebuild it. It is the same Open Gate machinery that already carries the 4:3 mode; what changes is the geometry and how the
mode is selected.

## What it is

* `16:9 wide` records 4K 16:9 (3840x2160, 23.98p) from the **full sensor width** instead of the camera's 1.1x crop: the
  sensor reads the same 4K-Photo row (`first 0x23` .. `last 0xde3`, N `0xdce` = 3521 rows of the full-height readout) that
  the 4:3 mode uses, and the capture request is `4592x2584` instead of `4592x3448`.
* 4592x2584 at 24p is about 285 Mpx/s - inside the ~307 Mpx/s clean line found earlier, which is why this one records
  without dropped rows while the 4:3 full-width attempt (4592x3448, 380 Mpx/s) does not.
* The capture key is **left at the camera's own 4K 24p key** (`qid 0x28 -> key 0x79`, i.e. no GC entry is written for this
  kind). That is what makes the file 16:9; pointing qid 0x28 at key 0x94 (the 4:3 24.00p key) gives a wide preview but a
  4:3 file.
* Because this path writes its own sensor window and request and keeps the camera's key, it does **not** depend on the
  still Aspect Ratio. Photographs keep whatever aspect the user has set.

## Three-way menu

`Open gate` became a three-way choice: `Off` / `4:3 24p` / `16:9 wide`. `config.open_gate` (0/1/2) drives `og24_allow`
(6 = 4:3 line, 8 = 16:9) through one helper, so every consumer - `og_set`'s aspect check, `feat.c`'s precondition, the
paused/resume text - reads the same source. Switching between the two kinds is handled by comparing the running kind with
the wanted one and taking the gate down once before applying the other.

## Surviving a mode-dial sweep

The 16:9 mode is not torn down when the dial leaves Creative Video. Instead, the six driver case-5 window instructions are
written back to the camera's own bytes (`FH_ORIG`) for as long as the dial is not Creative Video, and written again on the
way back. Everything else Open Gate patches stays applied, so no re-apply and no two-tick wait.

"Are we in Creative Video?" is answered by the Creative-Video record flag, `p_peek8(0x01f56a58 + 2) == 1`. `D_MODE`
(`0x01f5d410`) must **not** be used for this: it carries the exposure mode (0x0b P / 0x10 A / 0x11 S / 0x12 M), so the stills
S dial and a Creative Video dial in its S sub-mode both read 0x11, while Video in Auto/A/M does not.

## Addresses

The sites this patch uses are the ones the 4:3 mode already uses, plus the display-size tramp branch:

| what | v1.3 (GX85, fw 1.3) | v1.2 |
|:--|:--|:--|
| driver case-5 window (first / last / N-1 / N) | `0x001091f2 / 0x001091f8 / 0x00109202 / 0x0010920e` | `0x001091fa / 0x00109200 / 0x0010920a / 0x00109216` |
| capture request (width / height) | `0x000f97a4 / 0x000f98dc` | same |
| display-size tramp site | `0x000f97d4` | same |
| rec-aspect fallback | `0x00263a3a` | `0x002639b6` |
| rec-aspect chain (fallback body) | `0x002812f6` | `0x0028124a` |
| capture key of qid 0x28 | `0x0032b5e8` | `0x0032b508` |
| mode byte of the full-width timing row | `0x006b5d50 / 0x006ba9d8` | same |

The v1.2 column is what `developer/src` carries; it is included so the two source trees stay in step, but it has not been
exercised on a v1.2 body.

## Verified on

DMC-GX85, firmware 1.3, region GK, retail body:

* 16:9 wide: standby preview full width, recorded files 3840x2160 / 24000/1001 fps / ~90 Mbps, no dropped rows
  (ffprobe on the card).
* Every Creative Video sub-mode (Auto / M / Av / S) keeps the wide window; every stills dial (P / A / S / M) returns to
  the camera's own window, with the stills live view, photographs (4592x3448) and playback untouched.
* 4:3 24p still works and still asks for Aspect Ratio 4:3.

## Not verified

* The v1.2 address set (no v1.2 body here).
* Whether other bodies (GX80, GX7 Mark II) behave the same; the sites exist there but the numbers above are GX85
  measurements.