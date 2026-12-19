# GT4-GXM

**Gran Turismo 4, running natively on the PS Vita.** Made by Karlo.

This is not an emulator. The game's own program is translated ahead of time into C++ and compiled for the Vita's processor, and the PS2's graphics chip is replaced by **VitaGS** (short for Vita Graphics Synthesizer), an engine written for this port on top of the Vita's own graphics library (sceGxm).

> **There is no game in this repository.** No disc image (.iso). You need your own copy of the game. Please do not ask for a disc image, and do not share one.

## What works

- Menus, arcade mode, GT mode, licences, races, films, sound and saving
- 60 fps nearly everywhere. At the start of races with a full grid, some of the frames are made in between two real ones (Frame Generation)

GT mode has not been played trough fully, so expect some bugs there.

## What you need to play

| | |
|---|---|
| Console | A PS Vita with custom firmware (HENkaku or Enso) and "unsafe homebrew" allowed. Made and tested on a real Vita; PS TV is untested |
| Game | Your own disc of the **American** version: **SCUS-97328, v1.01**, as a disc image (`.iso`, about 4.9 GB). Other versions (PAL, Japan, v2.00, Online Beta, Spec II) do not work yet |
| Space | About 5.5 GB on `ux0:`. The image is larger than 4 GB, so the card has to be exFAT (a card that is set up for SD2Vita usually is) |
| Shader compiler | `libshacccg.suprx` in `ur0:data/`. It belongs to Sony and is not included; ShaRKF00D by Rinnegatamante gets it onto your Vita |
| Clock | A plugin that can set the processor to 500 MHz is strongly recommended. Without one it runs at 444 MHz, and slower |

The port brings a small kernel plugin of its own that opens the Vita's fourth processor core. It is loaded when the game starts; there is nothing to install by hand.

## Installing

1. Download the VPK from the latest build.
2. Copy your disc image to `ux0:data/gt4vita/`. Any name that ends in `.iso` will do.
3. Install the VPK with VitaShell. If you had an older version, delete its bubble first, or the Vita keeps showing the old page. Your save and disc image stay.
4. Start it. The first start takes a minute or two, because the graphics programs are made then.

**Good to know**
- The save is in `ux0:data/gt4vita/` too (card.ps2). Delete it there to start all over.
- **L + R + triangle** shows the numbers (speed, frames per second, load) and writes a report to `ux0:data/gt4vita/log.txt`. Send that file along with every bug report.

## How it works

```                                       
on the Vita:  game ──> picture is put together ──> vector unit ──> VitaGS ──> GPU ──> screen
              core 0        core 3                    core 1        core 2
```

1. **The vector units.** Most of the PS2's 3D work runs on a second processor, VU1. Its programs become NEON code, and what they do to cars and tracks is done by the Vita's GPU.
2. **VitaGS.** The PS2 draws hundreds of small steps into 4 MB of fast memory, over and over. The Vita's GPU hates that. VitaGS collects all the steps of a picture, throws out what nobody will see, puts the rest in order, and hands the GPU a few large jobs. A second, slow and exact version of the PS2's chip serves as the reference for what a picture has to look like.
3. **Four cores.** The game builds the next picture while the last one is still being drawn. Sound, disc and films run wherever there is room.
4. **Pictures in between (Frame Generation).** When there is not enough time for 60 real pictures, every second one is calculated from its two neighbours.

## Questions

**Does it work with my PAL or Japanese copy?** No, only SCUS-97328 v1.01 for now.
**Will other PS2 games work?** Not with this. VitaGS may become a project of its own for that later.
**Is it an emulator?** No. Only rare pieces of code that were never translated are interpreted.

## Licence

The code written for this port is under the [MIT licence](LICENSE). Parts of it come from others and keep their own licences; they are listed in [NOTICE.md](NOTICE.md). None of that covers the game itself.

## Thanks to

**moesuito** for the inspiration ([gt4-staticrecomp](https://github.com/moesuito/gt4-staticrecomp)), **Samir Nuri** for [ps2-web-recomp](https://github.com/snuri00/ps2-web-recomp), **xerpi** for vita2d, **Rinnegatamante** for vitaShaRK, **yifanlu** for taiHEN, the **VitaSDK team**, **Jean-Philip Desjardins** (Play!), **TellowKrinkle** and the PCSX2 team for finding out how the PS2 calculates, and **Polyphony Digital** for Gran Turismo 4.

---

An unofficial fan project. Not made, approved or supported by Sony Interactive Entertainment or Polyphony Digital. "Gran Turismo", "PlayStation" and "PS Vita" are trademarks of Sony Interactive Entertainment Inc. If you hold rights in something here and want it removed, please open an issue.
