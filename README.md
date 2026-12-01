# SASRT Direct3D 11

Runs **Sonic & All-Stars Racing Transformed** (Steam, PC) on Direct3D 11 instead of Direct3D 9.

The mod implements the Direct3D 9 interfaces the game uses on top of Direct3D 11, so the game itself
is not changed: it still thinks it is talking to Direct3D 9. The game's shaders are translated to
Shader Model 5 the first time they are used and cached in the mod folder.

> **Work in progress.** Expect rendering bugs. If the Direct3D 11 device can't be created, the mod
> falls back to the game's normal Direct3D 9 device.

## Requirements

- Sumo Engine Mod Loader **1.2.0** or newer (it loads mod DLLs before the game creates its device).
- Windows 10 or 11 with a Direct3D 11 GPU. `d3dcompiler_47.dll` ships with Windows 10 and 11.

## Installing

Install it through Rutai Mod Manager, or copy the `mod` folder to
`<game>\mods\Direct3D 11` and enable it.

## Files written to the mod folder

| File | What it is |
| --- | --- |
| `D3D11.log` | Start-up information and any errors |
| `ShaderCache\` | Compiled shaders, so later runs don't recompile them. Safe to delete. |
| `ShaderErrors\` | Shaders that failed to translate or compile, with their disassembly. Useful for bug reports. |

## How it works

| Part | File |
| --- | --- |
| Mod entry: hooks the game's `Direct3DCreate9` import | `src/main.cpp` |
| `IDirect3D9`: adapter queries go to the system Direct3D 9; `CreateDevice` makes ours | `src/d3d9.cpp` |
| `IDirect3DDevice9`: swap chain, resources, state, state blocks | `src/device.cpp` |
| Draw calls: D3D9 state to D3D11 state objects, constants, fixed-function, clears, `StretchRect` | `src/draw.cpp` |
| Textures, surfaces, volumes, buffers, declarations, shaders, queries | `src/resources.cpp` |
| D3D9 shader bytecode to HLSL | `src/translator.cpp` |
| D3D9 formats to DXGI formats | `src/format.cpp` |

Some notes on how D3D9 behaviour is reproduced:

- **Shaders:** the D3D9 bytecode is disassembled with `D3DDisassemble`, each instruction is written
  as HLSL and compiled with `D3DCompile` for `vs_5_0` / `ps_5_0`. Vertex and pixel shaders always use
  the same list of inputs and outputs (`SV_Position`, `TEXCOORD0-15`, `COLOR0-1`), so any pair links.
  A vertex shader is compiled once for each vertex layout it is used with.
- **Constants:** float constants are in constant buffer `b0`; booleans, integers, the alpha test
  and other per-draw values are in `b1`.
- **Alpha test** is done in the pixel shader with `discard`.
- **Depth textures:** `INTZ` textures return depth in every channel, as in D3D9. `D24S8` and `D16`
  textures sampled in a shader are compared against the reference depth (hardware shadow maps).
- **Half-pixel offset:** D3D9's pixel centres are matched by offsetting vertex positions.
- **Fullscreen** is a borderless window covering the monitor.

## Building

MinGW-w64 (i686) and make:

```
make
make install GAME_DIR="C:/Program Files (x86)/Steam/steamapps/common/Sonic & All-Stars Racing Transformed"
```

## Credits

- **Skyth** – [Direct3D 11 mod for Sonic Generations](https://github.com/blueskythlikesclouds/DllMods/tree/master/Source/GenerationsD3D11)
  (GPL-3.0). This mod's design and its shader translator are based on it.
- **xxHash** by Yann Collet (BSD 2-Clause), in `deps/`.

## License

GPL-3.0, see [LICENSE](LICENSE).
