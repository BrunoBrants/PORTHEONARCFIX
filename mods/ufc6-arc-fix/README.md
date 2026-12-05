# PORTHEON Arc fix: UFC 6 on Intel Arc GPUs

A Vulkan layer that fixes UFC 6's image when it runs through PORTHEON (an emulator based on KytyPS5) on **Intel Arc** graphics cards. Without it, fights show vertical stripes, blocks and broken lighting on the fighters, the floor and the octagon. With it, the image is clean.

Tested on an **Intel Arc B580** (driver 32.0.101.9175), PORTHEON 7.4, UFC 6 version 01.005.

> This repository contains no game or emulator files. You need your own copy of the game, legally dumped from your own console.

## The problem

On Arc, the game's lighting came out with a fixed pattern: in every group of 4 pixel columns, 3 matched and the 4th was different. This produced vertical stripes across the whole 3D scene. On AMD and NVIDIA cards the same scene looks normal.

## The cause

The game's lighting shader stores, for each pixel, one byte saying which lights affect it. To save memory reads, it reads 4 bytes at once (the 4 neighbouring pixels), but only the 4th pixel of each group does that read. It then hands the value to the other 3 with a PS5 cross-pixel exchange instruction (DPP `quad_perm`), which the emulator translates to `subgroupShuffle` in Vulkan.

On Arc, that hand-off never reaches the 3 neighbours. Only the 4th pixel gets the right lighting, which gives one different column in every four. The pattern appears in 48 of the game's shaders.

How it was found:
1. Capturing the intermediate images of every step of the frame, to find the pass where the stripes appear (the lighting pass).
2. Clearing the temporal anti-aliasing history every frame, which proved the stripes are created within each frame and not by accumulation across frames.
3. Reading the lighting shader's SPIR-V, where the read done only by the pixel with `index & 3 == 3` matches the stripe signature exactly.

## The fix

The layer intercepts `vkCreateShaderModule` and rewrites the SPIR-V before it reaches the driver. It looks for the "only the 4th pixel reads" condition (`NOT(3 != (idx & 3))`) and replaces it with `true`, so every pixel does the read itself. All 4 pixels of a group read the same 4 bytes, so the result is identical to the original, without relying on the cross-pixel hand-off.

- Nothing in the game or the emulator is changed on disk: the rewrite happens in memory every time the game starts.
- All 48 rewritten shaders pass `spirv-val`.
- The layer only acts on processes named `UFC 6*.exe`. Other games are not affected.

## Installation

A ready-to-use package (DLL + installer) is in [`release/PORTHEON-arcfix-UFC6.zip`](release/PORTHEON-arcfix-UFC6.zip).

1. Extract the files to `C:\PORTHEON\games\UFC6\mods\arc-fix`. The files must stay together, because `arcfix.ini` is read from next to the DLL.
2. Right-click `instalar.ps1` and choose "Run with PowerShell". It only registers the Vulkan layer for your user (no administrator needed). If Windows blocks the script:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\instalar.ps1
   ```
3. Recommended: in `C:\PORTHEON\games\UFC6\UFC6.ini`, use PORTHEON's new engine with AMD FSR 3.1, which works on Arc:
   ```ini
   dlss=5
   upscaler=2
   render_scale=0
   ```
4. Start the game through PORTHEON. An `arcfix.log` appears in the folder when the layer loads.

The first fights may stutter while the card compiles shaders. This gets better in the following matches.

## Uninstall

Run `desinstalar.ps1`, or set `enabled=0` in `arcfix.ini`. You can also turn it off with the environment variable `DISABLE_PORTHEON_ARC_FIX=1`.

## Main `arcfix.ini` options

| Option | What it does |
|---|---|
| `l3fix=1` | The stripe fix described above |
| `serialize=1` | Compiles pipelines one at a time (avoids driver crashes on giant shaders) |
| `no_cache=1` | Does not use the emulator's pipeline cache |
| `skip_fnv=0a6e2ad3` | Skips a menu shader that made the menus slow |
| `enabled=0` | Turns the whole layer off |

## Limitations

- Only tested on the Arc B580. Other Arc cards (A750, A770, etc.) should benefit, since the defect is the same, but they have not been tested.
- It is still unknown whether the hand-off failure is in Intel's driver or in the emulator's translation. The fix works around it without depending on that.
- Made for game version 01.005. Other versions may have different shaders.

## Building

Requires a MinGW-w64 compiler (clang or gcc) and the Vulkan headers (Vulkan-Headers or the Vulkan SDK):

```
clang -O2 -Wall -shared -o portheon_arcfix.dll src/arcfix_layer.c src/arcfix_layer.def -I <path>/Vulkan-Headers/include -static-libgcc -Wl,--kill-at -luser32
```

## License

GPL-2.0, the same as PORTHEON (see the `LICENSE` file at the repository root).
