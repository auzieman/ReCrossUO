# Building ReCrossUO for AmigaOS 4

The client is cross-compiled on Linux with the adtools PowerPC toolchain
and clib4. There are two builds:

| Build | For | Toolchain file | Compiler |
|---|---|---|---|
| classic | every AmigaOS 4 PowerPC (X5000, X1000, Sam, Pegasos II, A1222) | `CMake/ppc-amigaos.cmake` | adtools GCC 13.5 |
| A1222 (SPE) | A1222 only | `CMake/ppc-amigaos-spe.cmake` | adtools GCC 6.4 with `-mspe` |

The A1222's e500v2 core has no classic FPU: every FPU instruction traps
into the kernel's emulator (about 3.5 µs each). The classic build keeps
its hot paths in integer code, so it runs well there too. The SPE build
does the remaining float work in SPE instead, but it needs the SPE
flavour of clib4.library. Only one clib4.library can be resident at a
time (both flavours share the name and version), so the SPE build forces
every clib4 program on that machine onto the SPE library.

## Classic build

The SDK must provide SDL3 (3.4) for clib4. The
`walkero/amigagccondocker:os4-gcc13-3.7.0` image has both.

```sh
docker run --rm -u $(id -u):$(id -g) -v $PWD:/src -v $PWD/build-aos4:/build \
    walkero/amigagccondocker:os4-gcc13-3.7.0 sh -c '
  cmake -S /src -B /build -G Ninja \
      -DCMAKE_TOOLCHAIN_FILE=/src/CMake/ppc-amigaos.cmake \
      -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS=-mcrt=clib4 &&
  cmake --build /build --target crossuo &&
  ppc-amigaos-strip -o /build/src/ReCrossUO /build/src/crossuo'
```

The program is `build-aos4/src/ReCrossUO`.

## SPE build (A1222)

You need adtools GCC 6.4 built with SPE, clib4 2.5's SPE SDK and SDL3 from
the `release-3.4.x-amigaos4` branch of AmigaPorts/SDL, all built with
clib4's SPE flags:

```
-D__SPE__ -msoft-float -mspe -mcpu=8540 -mtune=8540 -mabi=spe -mfloat-gprs=double
```

`-msoft-float` selects the multilib where the SPE libc and crt0 live.
`CMake/ppc-amigaos-spe.cmake` expects the compiler in `/opt/tabor-spe` and
SDL3 in `SDK/local/clib4-spe`. Use the same CMake commands as above with
that toolchain file. Release builds use `-O2`: at `-O3`, GCC 6.4 emits SPE
loads with offsets the assembler rejects.

## Making the package

`dist/amigaos4/make-package.sh` builds the LhA archive from the stripped
binaries. `CPUCheck` tells the Installer whether it runs on an A1222. Build
it with newlib, so it runs on every machine:

```sh
ppc-amigaos-gcc -mcrt=newlib -O2 -o CPUCheck dist/amigaos4/cpucheck.c
dist/amigaos4/make-package.sh --classic build-aos4/src/ReCrossUO \
    --clib4 path/to/clib4.library --cpucheck CPUCheck \
    [--spe build-spe/src/ReCrossUO --spe-clib4 path/to/spe/clib4.library] \
    --out ReCrossUO.lha
```

It needs `lha` on the host. The archive holds the `ReCrossUO` drawer, the
Installer script and the readme.

## Renderer

`src/Renderer/RenderDraw_Compositing.cpp` takes the client's render command
list. It is built on `src/Renderer/AmigaOS/amicomp.c`, a plain C
CompositeTags layer:

- The game world is rasterised on the CPU into a 15-bit buffer. Land
  (including sloped tiles, as two affine triangles each) is cached as a
  layer and scrolled while walking.
- Sprites are recorded each frame and compared with the last frame. Only
  the rectangles that changed are redrawn and uploaded to VRAM.
- Gumps and text are drawn with CompositeTags.

Hues are applied on the CPU. GL, gl4es and ogles2 are not used. ogles2 3.4
crashes on its first shader compile on the A1222.

Environment variables useful for debugging (set them with `SetEnv` before
starting):

| Variable | Effect |
|---|---|
| `XUO_COMP_STATS` | renderer and frame-time statistics in the log once a second |
| `XUO_COMP_NO_DAMAGE` | redraw and upload the whole world every frame |
| `XUO_COMP_NO_LAND_SCROLL` | rebuild the land layer instead of scrolling it |
| `XUO_COMP_FADES` | fade roofs and upper floors instead of switching them at once |
| `XUO_NO_AUDIO` | no sound output (null mixer) |
