# GT4-GXM:

Gran Turismo 4 (American disc, SCUS-97328 v1.01) running natively on the PS Vita. Made by Karlo. State: **test 71, 19 Dec 2026**.
It is a port by static recompilation: the game's own program is translated ahead of time into C++ and compiled for the Vita.
The PS2's graphics chip is replaced by **VitaGS**, Karlo's own engine on sceGxm (`core/runtime/src/gs/`, `vita/fast_gxm.cpp`).

Read this file, then `docs/HISTORY.md` (every test with what was changed and why). The code has no comments on purpose. If something in it is unclear, ask Karlo.

## 1. What works, and what it is like

- Everything playable: menus, arcade, GT mode, licences, races, films, sound, saving (memory card file in `ux0:data/gt4vita`).
- 60 real pictures a second nearly always.
- It needs a kernel plugin for 500 MHz, and opens the fourth CPU core with its own plugin (`vita/plugin`).
- On the console: the VPK, plus `ux0:data/gt4vita/` with the ISO and the save, plus `libshacccg.suprx` (shader compiler).
- L + R + triangle shows the numbers (speed, fps, cpu/vu/gs ms) and writes reports into `ux0:data/gt4vita/log.txt`. Off by default.

Last things done (tests 68 to 71): dust, smoke and light rays are hidden by cars and walls; the sun does not blink any more behind fences.

## 2. Where things are

| | |
|---|---|
| `core/recomp/` | the translators. `eefast.cpp`: the PS2's main program to C++ (the one in use). `vurecomp_vita.cpp`: vector-unit programs to NEON |
| `core/runtime/src/` | the PS2 around it: `kernel.cpp`, `dmac.cpp`, `vif.cpp`, `vu_micro.cpp`, `quick.cpp` (game functions written anew), `beside.cpp` (picture put together beside the game), `side.cpp` (cars of a race side by side) |
| `core/runtime/src/gs/` | VitaGS: `fast.cpp` (GS state to draws), `planner.cpp` (collects, reorders and simplifies draws per target), `models.cpp` (batches kept on the GPU), `strips.cpp`, `queue.cpp`, `between.cpp` (pictures in between), `gs.cpp` (exact software GS, the reference) |
| `core/runtime/src/iop/`, `ipu/` | sound chip and second processor; films |
| `vita/` | the app: `game.cpp` (threads, pacing, screen, log), `fast_gxm.cpp` (the sceGxm side of VitaGS), `console.cpp`, `plugin/`, `package/` (VPK, pictures) |
| `gt4/` | all that is about this game: `hooks.sh` (what is replaced, by address), `native/native.cpp`, `gen_*.sh`, `Makefile.*`, `link_vita.sh`, `order.ld`, `seen.txt` (which code runs, how often) |
| `gt4/measure/` | scripts for comparing pictures and measuring cost |
| `tools/live/live.cpp` | the PC program: the same port with OpenGL, for developing |
| `tools/cost/` | instructions per thread and picture, counted under QEMU |

## 3. Building the VPK

Ubuntu 24.04 (WSL2 is fine), about 8 GB of memory. The scripts use the paths `/opt/gt4gxm/gt4vita` (this repository) and `/opt/gt4gxm/gt4` (the game's parts and everything generated). `setup.sh` puts both there.

```bash
sudo apt install clang g++ make cmake git python3 python3-numpy python3-pil zip unzip libegl-dev libgles-dev
git clone https://github.com/vitasdk/vdpm && cd vdpm && ./bootstrap-vitasdk.sh && ./install-all.sh   # into /usr/local/vitasdk (GCC 15.2 was used)
cd GT4-GXM && ./setup.sh /path/to/GT4-GXM-private.zip [/path/to/gt4.iso]
gt4/measure/build_vita.sh 71        # the number has to be the one in vita/game.cpp: "GT4-GXM, test 71"
```

Result: `/opt/gt4gxm/gt4/out/GT4-GXM-test71.vpk`. With the compiled parts from the private zip it takes a few minutes; from nothing (`rm -r obj_hot`) about an hour on two cores.

For a new version: change the code, raise the number in `vita/game.cpp`, run `build_vita.sh N`.

- `gt4/hooks.sh`, `native/` or `eefast.cpp` changed: first `cd /opt/gt4gxm/gt4 && ./gen_hot.sh /opt/gt4gxm/gt4/gen_hot` (and `tools/build_eefast.sh` if the translator itself changed). Only files that differ are touched and compiled again. setup.sh copies `gt4/` to `/opt/gt4gxm/gt4`, so edit there and copy back, or run setup.sh again.
- A vector program or its translator changed: `vu_regen.sh`.
- Pictures of the bubble: `vita/package/make.py`, run from `/opt/gt4gxm/gt4/out/live_gxm` (needs `pip install imagequant fonttools cairocffi opencv-python-headless brotli`). Its source pictures are in the private zip.

## 4. How a picture comes about

Game (core 0) -> the picture is put together beside it (core 3, `beside.cpp`) -> PS2 display lists -> vector thread V (core 1: `dmac`, `vif`, `models`, `strips`) -> drawing thread D (core 2: `fast.cpp`, `planner.cpp`, writes orders) -> T "telling the GPU" (any core, `gxm::execute`) -> GPU -> display queue.

Others: a helper for the cars (`side.cpp`, core 1 or 3, see `place_cars()`), IOP, sound chip (they choose a core at each wake-up), disc, film, log (core 3).

The cost grows with the number of draws. Night start, per real picture: V 18 ms + cars 3, D 18 to 21, T 7 to 11, beside 12, game 7.6, IOP 3.6, sound 2; about 1,190 pieces and 720 draws. `choose_rate()` in `game.cpp` decides how many pictures are real; `g_less` draws a little less while there is too much to do.

In translated code on the Vita `RAM` and `CPU` are fixed registers, `LD32` takes a host pointer (`RAM + address`), `CPU.f[]` holds raw bits (use `std::bit_cast<float>`).

## 5. Developing on the PC

```bash
cd /opt/gt4gxm/gt4 && ./gen_all.sh gen_ef && make -j -f Makefile.ef GEN=gen_ef OUT=ef_pc2 && ./live_ef.sh live_side ef_pc2
../gt4vita/out/live_side core.elf gt4.iso STATE|- FRAMES PREFIX EVERY gl|exact|none [frame:button[:frames] ...]
```

`gl` is VitaGS on OpenGL, `exact` is the software GS: **the reference for how the PS2 looks**. STATE is a saved moment (`title`, `race2`, `lamps` = night start, `tracks/world6` = Motegi Super Speedway with the sun) or `-` from the beginning. After changes in the runtime only: `make -j -f build_x86/live_side/Makefile` in the repository.

Switches (environment): `PS2_PICTURE_EVERY=1|2`, `PS2_BETWEEN=1` (pictures in between), `PS2_BESIDE=1`, `PS2_SIDE=1`, `PS2_SAVE_AT=frame:file` (frame counted from the start of the game), `PS2_DUMP_FROM`, `PS2_LESS=1`, `PS2_PLAN_TRACE=frame`, `PS2_PROBE_PIXELS=picture:x,y` (which draws change a pixel), `PS2_PROBE_WINDOW`, `PS2_SAVE_TEXTURES=picture:prefix`, `PS2_SMALL_TELL=1` (how much of each lamp and the sun the game believes to be visible), `PS2_READS_WAIT=1` (true values in `exact`), `PS2_NO_GLIMPSE=1`, `PS2_SUN_AT_ONCE=1`.

Before a change goes out: `gt4/measure/cmp64.sh OLD NEW 40 4 STATE...` compares two programs in `out/` picture by picture. Compare from race states; scenes from the title differ from run to run. `allthreads.sh STATE` and `count3.sh THREAD STATE` give the cost per thread under a QEMU with the counting plugin (`gt4/measure/count.c`).

## 6. What is known about GT4

- Depths of the world (GS block 0x8C0, PSMZ24, 640x224) are copied to a changing address; dust, smoke and rays are drawn over the copied picture and tested against that copy. The copy is twice as bright as the world. `Planner::sink()` puts those draws into the world's own list.
- Lamps and the sun: for each, a square of the alpha is wiped, what nothing hides is filled in, the piece is shrunk to one pixel, and the program reads that row of pixels (64x8) back. Only the red byte is used; red = visible part x colour/64 (lamps 64, the sun 32). `Planner::glimpse()` does it in one draw with 13 samples. Answers arrive 2 to 3 pictures late, and the row moves in GS memory now and then (`hand_out()` drops answers whose place has moved). By day `follow_slowly()` in `gs.cpp` smooths the sun.
- Car detail: function 0x4539A8 (car+0x8C forced detail, car+0x90 measure: 200 for opponents, 100 for the driver). Model command interpreter 0x455708, LOD command 0x455D78. Cars are drawn in 0x340950 (39 % of building a picture), the world in 0x396F00.
- Title and menus draw into interlaced halves; each is shown over the whole screen (`g_field` in `game.cpp`).
- `CORE.GT4` on the disc is the packed main program. `gt4/unpack_core.py gt4.iso core.elf` unpacks it (identical to the one in use).
- The vector programs in `vu1/` were recorded while playing (`PS2_VU_RECORD=dir`); the IOP code in `gen_iop` likewise (`-DPS2_IOP_SEEN`, `tools/iop/translate.py`). They cannot be made again without playing through everything.

## 7. Facts about the bubble's page (LiveArea), found the hard way

- The Vita keeps its first impression: test 1 had no page, so later ones never showed up until the bubble was deleted. Raise `content-rev` in `vita/package/template.xml` and delete the bubble before installing. ISO and save are in `ux0:data`, they stay.
- PNGs must have 8-bit palettes, not interlaced: bg 840x500, icon 128x128, pic0 960x544 (exactly 256 colours).
- `style="ad0"` has no gate and no white frame. Its one frame is 840x414, middle at (420, 293) on the page; `x` counts to the right, `y` upwards from there. The button is a `liveitem` with `<target>psla:eboot</target>`. Measured on a screenshot of Gun Bros for the Vita, which uses the same. The system's own buttons cover x 273 to 566, down to y 64.

## 8. Traps

- Pictures left out must not be posted as drawn (test 64). EXIT in the pause menu once froze everything (60).
- Draws can only be joined after the planner has simplified them, in `plan()`.
- Never let a change depend on the emulator: Vita3K ignores rounding modes and timing. Vita-only code is checked by reading it and by Karlo.
- Do not run Python inside `/opt/gt4gxm/gt4` without `-I`: there is a `bisect.py`.
- The warnings about `copy_words`, array bounds and `offsetof` are harmless.
- Running the shaders' text through other people's compilers was not done; they are compiled on the console with `libshacccg.suprx` and kept in `ux0:data/gt4vita/shaders`.