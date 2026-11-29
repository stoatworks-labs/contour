# contour

> **AI-assisted project.** This codebase was created with [Claude](https://claude.com/claude-code)
> (Anthropic), directed and reviewed by a human author. The map is measured rather than
> asserted, by an offline harness that drives the plugin's own class in a headless GL context
> and reads each claim back out of the picture, with sixteen negative controls that prove each
> check can fail and one mutation of the shipped GLSL that two of them catch. On macOS,
> **Resolume has only checked its presets**: in Arena 7.29 all six are listed and each recalls
> exactly through Arena's REST API, and each was drawn there as a still, never watched moving.
> Otherwise on macOS it's loaded by [oxbow](https://github.com/stoatworks-labs/oxbow), which is
> a proper FFGL host but isn't Resolume. On Windows, v0.1.0 passed the fleet Arena gate; v0.1.1
> on Windows: the same gate passed with this release's build (Arena 7.27.1, software rendering): it loads and draws, all 37 controls match, 28 move the picture, the four audio controls were skipped again, and all 6 presets are listed and recall exactly. The full rundown is under [Status](#status).

Your footage as a topographic map: an FFGL effect for [Resolume](https://resolume.com) Arena
and Avenue that reads the picture's brightness as ground height and draws it the way a survey
map does. Bright things become hills, dark things become valleys, and the music can flood the
lot.

![A synthetic terrain drawn as a survey map: two hills ringed by brown contours, closer together on the steep flanks, a heavier index contour every fifth line, hill-shading lit from the upper left, green-to-sand elevation tints, a pale blue sea with a dark shoreline, and a round lake in a hollow](docs/hero.png)

<sub>One frame, rendered by `cntest` (the offline harness) rather than captured from
Resolume. It's the defaults with Sea Level raised to 0.2, on the harness's moving terrain
card.</sub>

<!-- downloads:start -->

## Download

**[v0.1.1](https://github.com/stoatworks-labs/contour/releases/tag/v0.1.1)** — prebuilt for macOS and Windows. Pick your platform:

<details>
<summary><b>macOS</b> — Universal (Apple Silicon + Intel)</summary>

| Build | Download | Size |
| --- | --- | --- |
| Universal (Apple Silicon + Intel) · .dmg disk image | [`contour-0.1.1-macos-universal.dmg`](https://github.com/stoatworks-labs/contour/releases/download/v0.1.1/contour-0.1.1-macos-universal.dmg) | 255 KB |
| Universal (Apple Silicon + Intel) · .zip archive | [`contour-macos-universal.zip`](https://github.com/stoatworks-labs/contour/releases/latest/download/contour-macos-universal.zip) | 210 KB |

</details>

<details>
<summary><b>Windows</b> — x64</summary>

| Build | Download | Size |
| --- | --- | --- |
| x64 · .exe installer | [`contour-0.1.1-windows-x86_64-setup.exe`](https://github.com/stoatworks-labs/contour/releases/download/v0.1.1/contour-0.1.1-windows-x86_64-setup.exe) | 263 KB |
| x64 · .zip archive | [`contour-windows-x86_64.zip`](https://github.com/stoatworks-labs/contour/releases/latest/download/contour-windows-x86_64.zip) | 137 KB |

</details>

All builds, checksums and release notes: [github.com/stoatworks-labs/contour/releases](https://github.com/stoatworks-labs/contour/releases).

macOS builds are signed and notarised and open normally. The Windows builds are unsigned, so SmartScreen warns once.

<!-- downloads:end -->

## The one idea

Treat the picture's brightness as ground height, and draw it the way a survey map does:
**isolines at a fixed interval, heavier index contours, hill-shading from the
north-west, hypsometric tints, and a sea that the music can raise.**

It works the way a cartographer's map does, artefacts and all.

## What falls out

None of this is put there on purpose:

- **Contours crowd on steep ground and open out on gentle ground.** The spacing of the
  lines is interval / |∇h|. Nothing places them; the spacing *is* the slope.
- **Every line is one pen width, on a cliff and on a plain.** Each line is drawn from
  its distance on the page, |h − level| / |∇h|, not from |h − level| alone, which would
  make it a hairline on a cliff and a smear on a plain. The harness proves the
  difference: take the division out and the check fails by a factor of eight.
- **Noise makes an unreadable map until the height is generalised.** Survey data has to
  be smoothed before it's contoured, and so does a picture. Smooth is that step.
- **The shoreline is just the isoline at sea level**, so a flood follows the terrain:
  raise the sea and it pours into the low ground first and leaves the hills as islands.
- **Moving footage becomes a moving landscape.**

### The honest limit

Flat ground has no contour. Below a slope of one 8-bit code value over eight pixels
(less when Smooth is up), an isoline's position is decided by quantisation and noise
rather than by the picture, so contours fade out there instead of scribbling across a
sky or a wall. The flip side is that a very gentle gradient carries no lines at all
until you smooth more. And the ground is the picture's brightness: a bright shirt is a
hill whether or not it's in front of anything.

[![Contour — your footage as a topographic map, for Resolume](docs/video-thumb.png)](https://www.youtube.com/watch?v=VLTt_QBT2-M)

*[Watch it](https://www.youtube.com/watch?v=VLTt_QBT2-M) (49 seconds): footage as a moving
landscape at the defaults, Smooth generalising a busy picture, hill-shading and a turning light,
the tint modes, and the sea raised into the low ground until the hills are islands (keyed on the
cue sheet, not driven by music). It's all the plugin's own output. An FFGL plugin doesn't have a
window to film, so the footage comes from this repo's offline harness (`cntest --pipe`, driven
by a cue sheet) rather than a screen recording, and the clips are Resolume's bundled demo media.*

## Controls

| Group | |
| --- | --- |
| **Terrain** | Height Source (Luma, Red, Green, Blue, Alpha), Height Scale (0–2× the channel), Invert, Smooth (the generalising Gaussian, σ up to 16 px). |
| **Contours** | Interval (elevation between lines), Index Every (2–10), Line Width and Index Width (in pixels), Line Colour, Contours On. |
| **Relief** | Hillshade (how much), Azimuth (compass, 315° by default), Altitude (45° by default), Z Factor (vertical exaggeration, 0.1–10). |
| **Tints** | Tint Mode (Classic, Mono, Off), Tint Strength. Land is banded by elevation between contours; the sea darkens with depth. |
| **Sea** | Sea Level (a fraction of the height range), Audio Rise, Water Colour, Shore Width. |
| **Audio** | the FFT input, Audio Mode (Level: the sea breathes with the loudness; Onset: it surges on a hit and drains), Audio Band (Full Range, Bass, Mid, Treble). |
| **Output** | Paper Colour, Mix (over the clip). |

With no audio routed the sea stays where Sea Level puts it. The onset detector is primed
on the first frame and after every jump in the clock, so triggering a clip with the
music already playing doesn't flood the map.

## Presets in Resolume's preset menu

From v0.1.1, Resolume's own preset menu (the dropdown at the top of the effect's panel) has
six for SW Contour. Contour has no Preset control of its own, so all six live only in that
menu:

- **Survey Sheet**: the defaults. Brown contours, hill-shading and green-to-snow tints on cream
  paper, over a pale sea.
- **Blueprint**: white lines on blueprint blue, and nothing else: no shading, no tints, no sea.
- **Night Relief**: pale blue lines and deep shading under a low sun on dark slate, over a
  dark sea.
- **Shaded Relief**: no contours at all. The hill-shading and strong colour bands carry the
  shape.
- **Ink Contours**: fine near-black lines, about twice as many, on white paper, with no
  shading, tints or sea.
- **Nautical Chart**: a high sea with a wide shoreline over strongly tinted land. Its Audio
  Mode is Level, so the sea breathes with the loudness when audio is routed.

There's nothing to install: the first time Arena or Avenue loads the effect, it writes them
into `Documents/Resolume Arena/Presets/Video Effects/SW Contour/` (Avenue's own folder in
Avenue) before Resolume reads that folder. Loaded anywhere but Resolume, it writes nothing.
They set every other control, and leave Height Source, Invert, Audio, Audio Band, Mix and
Arena's Opacity alone: those depend on the clip, the track and how you're mixing it. Contour
only replaces a preset it wrote and you haven't changed: edit one and yours stays, delete one
and it stays gone. Delete the `SW Contour` folder to get all six back, or set
`STOATWORKS_ARENA_PRESETS=off` to stop it writing anything.

## Status

**v0.1.1, and still early days.** v0.1.0 came out on 24 September 2026. v0.1.1 adds the presets
above, and:

- Contour hands Resolume's graphics state back exactly as it found it. Before, it could leave
  Resolume's shader and texture bindings reset and the clear colour changed (on the first frame
  and on every size change), and if Resolume left blending on, the map could come out wrong.
- Creating the first Contour in a session no longer runs a shell command (about 8 ms) or touches
  the disk. If your home folder's name had an apostrophe in it, the log was never written; now
  it is. The log starts when the effect first initialises.
- A few frames after the effect starts, the sea's audio surge no longer drops to nothing or
  skips ahead by up to half a second.

### Measured offline, on macOS

`tools/verify.sh` passes on this Mac (M4 Max, macOS 26.4.1) against a fresh universal
Release build. It runs every rendered check at two rasters, 320×180 and 1280×720, and the
same checks also pass at 333×187 and 1920×1080. It runs them once more at 320×180 on
Apple's software renderer, because that's what CI's macOS runner renders on. Here's what
it shows:

| check | result |
| --- | --- |
| `--count` | five ramps (20 to 150 contours, at Height Scale ×1, ×1.5 and ×0.5) cross **exactly** the stated number of contours; the boundary rule is exercised both ways |
| `--spacing` | whole-pixel spacings (8, 12, 16 px) land **exactly** (worst 5.7e-5 px); fractional ones (7.3, 10.6, 13.9 px) within 0.064 px of the lattice's own bound of 0.067; fitted spacing within 6e-4 px |
| `--width` | on terrain whose slope spans **8:1**, every one of 40 (320×180) and 175 (1280×720) contours is 1.20 px wide on the page, or 2.40 for an index contour, each within a curvature bound derived for that stroke — 1.193–1.232 px unsmoothed at 320×180, 1.195–1.203 at the default Smooth |
| `--hillshade` | ten planes of known slope and aspect, three lights and two Z Factors shade to the cartographer's zenith/slope/aspect formula within a few ulps of the elevation — worst 3.8e-5 inside the frame and 6.4e-5 on its border at 1280×720, each under its derived tolerance |
| `--sea` | every pixel below sea level is water and none above — **0** of 57,600 and 921,600 wrong, including 14,220 / 229,680 lying exactly at sea level; the shoreline centred on its isoline within 0.041 px (spec: half a pixel) and within 2e-7 px for an integer width; the Rec. 709 luma weights and Invert read back through the shoreline within 1e-5 px |
| `--index` | every Nth contour, and only those, heavy — N = 2, 3, 5 and 10 |
| `--flat` | a plateau lying **exactly on a contour level**, with a noise floor whose smoothed slope is provably under the guard, draws **no ink at all**; without the guard it is a labyrinth covering a fifth of the plateau |
| `--audio` | a constant loud spectrum from the first frame leaves the sea still (primed); an onset raises it by the stated half-range on that frame and drains it monotonically; Level puts it at 0.2 + 0.5 √v; the band routing and a 5 s scrub, each within one column of the ramp |
| `--resize` | a resize mid-run keeps the audio drive; the elevation the first frame after it draws from matches a fresh instance's at the new size texel for texel, and the frame matches a fresh instance's to within float rounding — in every one of 4,157,044 values on this Mac's GPU, and within 2⁻²⁴ (against a derived bound of 2.4e-5) on Apple's software renderer, which doesn't repeat itself bit for bit |
| `--glstate` | from v0.1.1: a host state as far from the default as a host could make it (its own framebuffers, program, vertex array, textures on three units with a fourth active, blending, scissor, culling, odd alignments) reads back **unchanged** after InitGL, five frames that allocate and reallocate, and DeInitGL, on the GPU and the software renderer; three frames drawn under the host's blending are byte-identical to three drawn under a clean state. v0.1.0 changed 38 state items and 230,187 of 230,400 bytes |
| `--diag` | from v0.1.1: the first constructor takes tens of microseconds and touches no disk; the log folder is made without a shell, even through a quote in its path, and the log line reaches it. v0.1.0's constructor took 7.8 ms and, with a quote in the path, wrote no log |
| `--repeat 3` | from v0.1.1: 40 frames of the card, each drawn three times at one host time as Resolume does for its preview and output, are byte-identical to the same 40 drawn once |
| offline | the ten control mappings against this README's statement; the detector's gain and its releases measured from its output; a six-day millisecond clock drives the sea as a fresh one does; from v0.1.1, a millisecond clock voted in, as Resolume's is, changes over from the wall clock in one frame's step with no false jump, a quarter-second ahead and at Resolume's own ~499 million ms; names within 16 characters |
| Arena presets | from v0.1.1: the preset XML compiled into the plugin is exactly what `presets/arena.json` says |
| `--negative` | sixteen perturbed models — no division by the slope, no guard, the light from the south, Z Factor ignored, levels half a step off, the interval 3% wide, index contours off by one, the sea too low, the shoreline half a pixel uphill, an unprimed detector, a detector reset on resize, stale buffers after a resize, a float clock — each **fails** its check |
| mutation | one character of the shipped GLSL (the stroke's coverage, `d - 0.5` → `d - 0.4`) was caught by `--width` and `--sea`, then reverted |
| `tools/sweep.py` | all **30** controls measurably change the picture |
| shaders | all 4, as the plugin compiles them, through `glslc` |
| `--pipe` | 2.5 frames in, exactly 2 out; an unknown cue refused (2); a failed render and a closed stdout each exit 1 |
| the bundle | universal (`x86_64 arm64`), exports `plugMain`, ad-hoc signs; `oxbow` reports `SW Contour` / `CN01` / `effect` and renders 120 frames through `plugMain` |

Render cost at the defaults is **0.11 ms** at 720p, **0.29 ms** at 1080p and **1.28 ms**
at 4K (best of three runs of 60 frames after a warm-up, `glFinish` both sides, on a GPU
shared with other work). At the most Smooth (σ 16, 97 taps an axis) it's **0.32 ms**,
**0.73 ms** and **2.90 ms**. These are macOS figures only.

### Not established

On macOS, **Resolume has only checked the presets.** v0.1.1 was loaded in Arena 7.29 on
macOS, and every one of the six presets is listed under SW Contour and recalls exactly the
values `presets/arena.json` asks for, read back through Arena's REST API. Each was drawn there
as a still; none was watched moving. Everything else above was compiled, rendered and measured
offline against the plugin's own class in a headless CGL context, plus an `oxbow` load. I
haven't tested how it looks on real footage beyond Resolume's bundled demo clips (put through
the harness for the release video), how the 30 controls read in Arena's inspector, or what
Resolume's FFT bins actually carry.

On Windows, v0.1.0's CI build passed the fleet Arena gate 9 of 9 on win-lab (Resolume
Arena 7.27.1, Mesa llvmpipe, no GPU, 2026-09-24): it loads from Extra Effects, registers
as `SW Contour` / `CN01` / effect, all 37 host controls match the declaration, every
control but the four audio ones moves the picture, it renders and Arena's log stays
clean. The audio controls were skipped, because win-lab doesn't have a sound device.
Software rendering tells you nothing about a GPU or about speed. v0.1.1 on Windows:
the same gate passed with this release's build (Arena 7.27.1, software rendering): it loads and draws, all 37 controls match, 28 move the picture, the four audio controls were skipped again, and all 6 presets are listed and recall exactly.

There's no OpenFX port, and no Preset control of its own: the six presets are in Resolume's
own menu only.
There's a [user guide](https://stoatworks-labs.com/software/contour/guide/). The
[browser demo](https://contour-demo.stoatworks-labs.com/) runs the plugin's own shaders
with its conversions ported to JavaScript. A browser page has no Resolume audio, so the
sea never rises there and Audio Rise, Audio Mode and Audio Band do nothing (the page has
no Audio picker).

## Build

You'll need CMake 3.15+, a C++17 compiler and the FFGL SDK submodule.

```bash
git clone --recursive https://github.com/stoatworks-labs/contour
cd contour
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
cmake --install build     # into ~/Documents/Resolume Arena/Extra Effects
```

macOS builds are universal (Apple Silicon + Intel) by default; add
`-DCMAKE_OSX_ARCHITECTURES=arm64` for a faster dev build. Windows needs GLEW via vcpkg.

## Building and testing

The offline harness renders the plugin's own class headless:

```bash
./build/cntest --out /tmp/frame.png --size 1920x1080   # the moving terrain card
./build/cntest --list                                  # every control, kind and default
./build/cntest --count --spacing --width               # each claim, measured
./build/cntest --hillshade --sea --index --flat
./build/cntest --audio --resize
./build/cntest --glstate                               # the host's GL state handed back
./build/cntest --out /tmp/f.png --repeat 3             # each frame drawn three times, as Resolume does
./build/cntest --negative                              # and the checks can fail
./build/cntest --offline                               # what needs no GL (CI)
./build/cntest --diag                                  # alone: the constructor touches no disk
./build/cntest --bench                                 # 720p, 1080p and 4K
python3 tools/sweep.py                                 # no control is silently dead
tools/verify.sh                                        # all of it, on a fresh universal build
```

Every check takes `--size`, so run it at 320×180 as well as whatever raster you care
about. Footage goes through the plugin's shaders with `--pipe`, in the fleet's frame
format:

```bash
ffmpeg -i in.mov -f rawvideo -pix_fmt rgba - \
  | ./build/cntest --pipe --size 1920x1080 --script cues.txt \
  | ffmpeg -f rawvideo -pix_fmt rgba -s 1920x1080 -r 60 -i - out.mov
```

The presets in Resolume's menu are written down by hand in `presets/arena.json`.
`arena_presets.py build .`, from the fleet's preset kit (stoatworks-backend/resolume-presets),
turns that into the XML under `presets/arena/`, which is committed and compiled into the
plugin, and `tools/verify.sh` checks the XML is still what the JSON says.

See [`CLAUDE.md`](CLAUDE.md) for the full command reference and
[`AGENTS.md`](AGENTS.md) for the model and the traps.

<!-- attributions:start -->
This project is built on other people's work — see [ATTRIBUTIONS.md](ATTRIBUTIONS.md).
<!-- attributions:end -->

## Licence

MIT — see [LICENSE](LICENSE).
