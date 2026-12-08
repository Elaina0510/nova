# Building the GX85 Open Gate 4:3 patch (fork notes)

These notes describe the four commits this fork adds on top of upstream v1.0.0 and
how to rebuild them. They are fork-local, not part of the pull request.

## What the commits change

1. `fw.c` — `p_psave_poke()`: reset the firmware power-save timer while a NOVA
   key is consumed, so the NOVA panel no longer blanks on idle.
2. `feat.c` — `og_suspended` / `og_resume_cnt`: take Open Gate down when the mode
   dial leaves the supported state and bring it back when it returns.
3. `opengate.c` / `tramp.S` — Open Gate 4:3 on the GX85 (region GK, firmware 1.3):
   - the aspect-fallback entry (v1.2 `0x002639b6`, v1.3 `0x00263a3a`) becomes a
     trampoline returning `0x123` only in standby, not recording, and
     `[0x02070870+0x12c]==0`; otherwise the original chain runs. An
     unconditional `0x123` freezes live view on the record key.
   - the display-size helper (`0x000f97d4`) becomes a trampoline that writes
     `r1=4128`, `r0=3096` in the same standby state (else `r0=fp`) and
     continues at `0x000f97da`, so preview and the recorded 4:3 readout agree.
4. `feat.c` / `feat.h` / `menu.c` — loading or unloading a film from the NOVA menu
   no longer runs `feat_apply_look()` inside the key handler. It sets `cfg.look`
   and arms `feat_look_defer()`; `feat_tick()` applies it once the menu has let go
   of the screen. Running it under the key collided with the display hand-back on
   the GX85: the menu dropped back to the camera screen, the key hook quit, and
   one attempt went black. `cfg_serialize()` also stops persisting the companion
   LUT that NOVA auto-attaches for a V-Log look (that is where a `lut=` id the
   user never picked kept coming from).
5. `feat.c` — Open Gate mode gating uses one `OG_DM_VIDEO` constant, `0x11` on the
   GX85 (the GX80 value the upstream code assumed is `0x0d`; `0x12` is M/stills).
   The dial code is part of the precondition, and the unload refresh, the paused
   toast and the resume counter read the same constant. Without it the stills
   preview stays cropped (the Rec Format / Rec Quality preconditions are archived
   settings and still read true in a photo mode), and gating only the
   precondition makes Open Gate suspend and never resume.

## Rebuilding

The tracked source is `developer/src/` (v1.2 address literals). The official
`FW=13 ./build.sh` pipeline relocates it with `tools/port13/mkv13.py` +
`tools/port13/fwreloc.py` and needs the decrypted firmware images that those
tools verify against:

- `decrypted_v13/{program,postboot1,postboot2,postboot5}.plaintext.bin`
  — can be regenerated in-process from the official `GX80_V13.bin` with
  `gx80inst.rebuild.records()` + `rebuild._decrypt_cached()`;
- `decrypted_v12/{program,postboot1,postboot2,postboot5}` and
  `decrypted_v12loader/program.plaintext.bin`
  — these come from the official `GX80_V12.bin`. Panasonic has withdrawn
  version 1.2 from its download page, so this fork could not run the full
  selftest locally.

Toolchain: clang/lld/llvm-objcopy from LLVM (tested with clang 23.1.7). Put the
`bin` directory on `PATH` before running `build.sh`.

A tree-direct rebuild (used for testing this fork) compiles the already-relocated
`developer/out/v13/tree/src` with `NOVA_GEN13=1 FW=13 SDK=sdk13 sh build.sh`.
The resulting `GX80LDR_nova.BIN` payload is 638,476 bytes with SHA-256:

```
71decff01388407c692f80ce721b393b53a52a3657e2607563133180001a270d
```

That is the payload tested on a retail GX85 (region GK 0x107, firmware 1.3,
Windows 11): standby preview true 4:3, recorded video true 4:3, 4K photo follows
the camera's aspect-ratio setting, no freeze on the record key.

Commit 4 rebuilt: 638,356 bytes,
`c41d211d52acccbdb2e50cd8c3c6829f9e1cc46c79b251b8040e21ee952a3e6d` — film unload
keeps the NOVA menu and returns the camera's own look.
Commit 5 rebuilt: 638,324 bytes,
`67858ef4ad014909d6fc9db457ebd697325e4700e137ab514e81d187c57ccf1e` — dialling to
stills drops the Open Gate window patches (full-width preview), dialling back
re-applies within two ticks.

### What does not work: full-sensor 4:3

Widening the capture request (with either the camera's own row window or a
re-pointed one) fills the standby preview correctly but drops rows while
recording: 4128x3096 is 12.8 MP = 307 Mpx/s at 24p and clean, 4592x3444 is
15.8 MP = 380 Mpx/s and corrupts. 4128x3096 (~89.9 % of the sensor width) is the
maximum usable 4:3 window on this body. The recorded file is always 3328x2496 —
that is the encoded size of Rec Quality key `0x94` and does not follow the
readout window, so it is not a way to judge the window by.

## Rollback

The payload only lives in camera RAM. To roll back, replace `NOVA13.BIN` on the
SD card with the previous release build (`NOVA-1.0.0.zip`) or your own backup;
no body flash is touched by this patch.