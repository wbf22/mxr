# AGENTS.md

Guidance for agents working in this repository. Read this before changing code.

## What this is

`mxr` is a digital audio workstation (DAW). The feature roadmap lives in
`features.md`: VST3 (and later CLAP) plugin hosting, MIDI recording, audio
recording, track editing (cut, fades, move, copy/paste, duplicate), transport
(play/pause, tempo, metronome), MIDI editing/quantization, and parameter
automation.

## Tech stack

- **Language:** C++20. No C. `miniaudio.h` (vendored in `third_party/`) is used
  as-is for audio I/O.
- **UI:** RmlUi (HTML/CSS, MIT) over a GLFW + OpenGL 3.3 window, pulled via
  CMake `FetchContent` along with FreeType for fonts. UI is authored as
  `.rml`/`.rcss` in `src/ui/assets` and wired to C++ through RmlUi data bindings
  and event callbacks. Keep it lightweight and bundle-friendly; avoid heavy GUI
  toolkits. Plugin editor windows are drawn natively by the plugin (VST3), so
  RmlUi governs only our own chrome.
- **Plugins:** VST3 first, behind a `PluginHost` abstraction. CLAP later. Never
  let plugin SDK types leak into `core/`.
- **Build:** CMake + Ninja.
- **Tests:** doctest, via `FetchContent`.

## Core principles (non-negotiable)

1. **Every mutation is a `Command`.** No code changes project state directly
   from the UI or anywhere else. State changes go through
   `UndoStack::perform()`, and each `Command` implements `apply()` / `revert()`.
   New features get undo/redo support in the same commit that adds them.
2. **Everything is a `Parameter`.** Any value a user can change (and therefore
   automate) lives in the `ParameterStore` as a `Param` with a stable `ParamId`.
   Automation is just a time-series attached to a `ParamId`, so anything
   automatable is a parameter by construction.
3. **Keep it simple.** Prefer a fixed graph (`sources -> insert chain ->
   fader/pan -> master`) over a general DAG until a feature truly needs more.
   Do not add abstraction that has no current caller.

## Threading model

- **Audio thread:** the miniaudio `dataCallback`. It must not allocate, lock, or
  touch non-real-time state. It reads parameters and transport state only.
- **Control/UI thread:** owns `Project` and `UndoStack`. All `Command`s run
  here.
- Cross-thread state is passed with atomics now, and lock-free queues once
  events (note on/off, param changes) need ordering. When you introduce a new
  cross-thread value, make the safe choice explicitly and document it.
- **Render plan:** the audio thread never sees `Project`. The control thread
  builds an immutable `RenderPlan` (per-track clip lists holding
  `shared_ptr<const AudioClipData>`) and publishes it through
  `Engine::plan_` (an atomic pointer). Old plans are retired and freed only
  after at least one audio callback has elapsed (`audioBlocks_` generation),
  so the callback never locks or frees. Audio files are fully decoded to
  float buffers upfront by `AssetLibrary` (`ma_decoder`), so the callback
  only copies samples.

## Layout

```
src/core/        model, parameters, commands, undo  (no UI, no audio device)
src/core/commands/  concrete Command implementations
src/engine/      miniaudio device, AudioNode graph, rendering (no UI)
src/ui/          RmlUi/GLFW application shell, .rml/.rcss assets
tests/           doctest unit tests for the headless core
third_party/     vendored single-header libraries (miniaudio.h)
```

`mxr_core` (core + engine) must stay buildable and testable without any UI
dependency. Add new domain logic to `mxr_core`, not to the app target.

## Building and testing

The UI pulls GLFW, FreeType and RmlUi via `FetchContent`, so no system packages
are strictly required, but GLFW's X11 backend needs the X randr/xi dev headers
on Linux:

```sh
sudo apt-get install libxrandr-dev libxi-dev libxinerama-dev libxcursor-dev
```

Then:

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

Run the app: `./build/mxr`

A helper script wraps the common cases:

```sh
./dev.sh build    # configure + build
./dev.sh test     # build + ctest
./dev.sh run      # build + launch
./dev.sh clean    # remove build/
```

Configure without the UI or tests if a dependency is unavailable:

```sh
cmake -S . -B build -DMXR_BUILD_UI=OFF -DMXR_BUILD_TESTS=OFF
```

## Conventions

- Namespace everything under `mxr`.
- Follow the existing file/style layout: one class per header, `#pragma once`.
- Tests live in `tests/` and cover `mxr_core` behavior (commands, undo, params,
  automation math). UI code is not unit-tested.
- Do **not** add comments unless they explain a non-obvious decision.
- **Do not build, run, or `ctest` on your own.** The user tests manually
  (they have the display/ears). Do a build only if a change is likely to have
  compile errors and you want to catch them cheaply; otherwise leave
  verification to the user. Prefer reasoning about correctness over running
  commands, to save tokens.

## Milestones

0. Skeleton: CMake + RmlUi/GLFW window + miniaudio test tone. *(done)*
1. Headless core: parameters + undo/redo + tests. *(done)*
2. Transport: play/pause/stop, tempo, position, metronome + timeline UI.
   *(in progress: play/pause, seek, tempo, position advancing, ruler + playhead)*
3. Audio tracks and clip playback.
   *(in progress: clip model + commands; decoded-buffer playback; track
   headers with a per-track volume `Param`; add-track and drag-to-new-track;
   insert chains / fader-pan still pending)*
4. Automation lanes for parameters.
5. MIDI recording, piano roll, quantization.
6. Audio recording and editing (cut, fades, move, copy, duplicate).
7. Plugin hosting (`PluginHost` abstraction, then a VST3 backend).
8. Project save/load (JSON).
