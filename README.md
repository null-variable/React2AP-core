# React2AP-core

The C++ audio engine of React2AP (React to Audio Plugin), an SDK for building audio plugins with
TypeScript and React. The engine runs the audio graph that a plugin describes in `graph.json`.

> Early development. The engine, its first blocks and the CLAP, VST3, AUv2 and AUv3 plugins exist.
> They run on macOS and Windows. On Linux the CLAP and VST3 plugins run when built from source.

## Development

Needs CMake 3.25 or later, Ninja and a C++20 compiler.

```sh
cmake --preset debug
cmake --build --preset debug
./build/debug/tests/react2ap_tests
```

On Linux it also needs ALSA, GTK 3 and WebKitGTK, and the tests need an X server:

```sh
sudo apt-get install libasound2-dev libgtk-3-dev libwebkit2gtk-4.1-dev libxtst-dev xvfb dbus
xvfb-run -a -s "-screen 0 1600x1200x24 -noreset" dbus-run-session -- ./build/debug/tests/react2ap_tests
```

There the program `react2ap_screen` shows the screen of a plugin, which looks for it in its `Resources` folder.
Without it the plugin makes sound but has no window.

Presets: `debug`, `asan` (address and undefined behaviour sanitizers), `tsan` (thread
sanitizer), `rtsan` (stops when the audio thread allocates, locks or waits), `fuzz` and `release`.

`rtsan` and `fuzz` need Clang 20 or later from LLVM, because Apple's Clang has neither tool:

```sh
llvm=$(brew --prefix llvm)
cmake --preset fuzz -DCMAKE_C_COMPILER=$llvm/bin/clang -DCMAKE_CXX_COMPILER=$llvm/bin/clang++
cmake --build --preset fuzz
mkdir -p build/corpus/state
./build/fuzz/tests/react2ap_fuzz_state -max_total_time=60 build/corpus/state tests/fuzz/inputs/state
```

There is a fuzz target for each kind of data from outside: `graph`, `message` (from the screen), `sound` and
`state`. When one crashes, add the input it writes to `tests/fuzz/inputs/`, which the ordinary tests run too.

| Target | Use |
| --- | --- |
| `update-contracts` | Writes `contracts/blocks.json` and `contracts/versions.json` again after a change to the block specs or a version |
| `update-golden` | Writes the reference sounds in `tests/golden/` again. Only for sounds that are meant to change |
| `react2ap_bench` | Measures each block against its performance budget. Use the `release` preset |

## The engine package

The SDK installs the engine ready built. This makes the contents of that package in `build/package/package`: on macOS
for Apple silicon and Intel, from macOS 13.3 on, on Windows for x64, and on Linux for the architecture of the
computer. The Linux package runs on systems with the glibc of the build system or a newer one, so CI builds it on
Ubuntu 22.04 (glibc 2.35). It needs GTK 3 and WebKitGTK 4.1 for screens:

```sh
cmake --preset package
cmake --build --preset package
```

It has the programs in `bin/`, the plugins without a `graph.json` in `plugins/`, `contracts/`, the
headers for own blocks in `include/`, `LICENSE`, and `NOTICE` with the licences of all software in the binaries. A new dependency needs an entry in
`cmake/package.cmake`. The version of the package is `engine` in `contracts/versions.json`.

## Rendering without a DAW

`react2ap_runner job.json` runs a plugin's `graph.json` with the same engine as the plugins, writes the
sound as a 32-bit float WAV file, and prints its latency, tail and levels as JSON. The tail is `null` when
the sound may never end.

```json
{
  "graph": "graph.json",
  "output": "out.wav",
  "input": { "signal": "sine", "frequency": 1000, "seconds": 2, "level": -12 },
  "sampleRate": 48000,
  "blockSize": 512,
  "parameters": { "frequency": 800 },
  "automation": { "output": [[0, -12], [2, 0]] },
  "midi": [[0, 144, 60, 100]],
  "resources": { "room": "room.wav" }
}
```

Only `graph`, `output` and `input` are required. The input is a WAV, AIFF or FLAC file, or a signal:
`sine`, `noise`, `impulse` or `silence`. Paths are relative to the job file, and default resources are
looked for next to `graph.json` unless `bundle` names another folder. A library with own blocks is always next to
`graph.json`. The output is not moved by the latency.

`saveState` names a file that gets the plugin's state as the rendering starts. `state` names such a file to
load, also from an earlier version of the plugin, before `resources` and `parameters` are set.

Exit codes: 0 done, 1 the graph or the job cannot be used, 2 wrong usage, 3 internal error.

## Blocks of a plugin's own

A plugin can bring blocks that the engine does not have, in a library next to its `graph.json`: `blocks.dylib`,
`blocks.dll` or `blocks.so`. The engine stays as it is. Write the blocks in C++20 with `include/react2ap/block.h`,
or in any language with the C interface in `include/react2ap/block_library.h`:

```cpp
#include <cmath>
#include "react2ap/block.h"

struct Boost : react2ap::own::Block {
    static constexpr const char* name = "boost";
    static constexpr react2ap_setting settings[] = {react2ap::own::number("amount", "dB", 0, 24, 6)};

    void process(const react2ap_process_info& info) override {
        const react2ap::own::Value amount(info, 0);
        for (int c = 0; c < info.output_channels; ++c)
            for (int i = 0; i < info.frames; ++i)
                info.output[c][i] = static_cast<float>(info.input[c][i] * std::pow(10, amount[i] / 20));
    }
};
REACT2AP_BLOCKS(Boost)
```

Parameters and modulation drive the settings, and the engine takes care of `bypass`. A block reports its latency
and tail, and must not allocate, lock or wait in `process`. It cannot have the name of a block of the engine. A
library that does not fit gives the error `E_BLOCK_LIBRARY`, and the plugin stays silent.

`react2ap_runner --blocks <library>` prints the blocks of a library in the form of `contracts/blocks.json`.

## Running a plugin in a window

`react2ap_devhost MyPlugin.clap` shows a plugin's screen in a window and plays it through the default audio
output. It runs the `graph.json` and the screen in the bundle on its own engine, and loads
them again when they change. Parameters with the same name keep their values.

The plugin gets silence, a sine, noise, a repeating audio file or the audio input. The bar above the screen
also has a transport and turns on a MIDI keyboard on the keys A to ;, with Z and X to change the octave.
MIDI devices play the plugin too.

It prints a line of JSON for each load: `{"loaded":"<plugin id>"}`, or `{"errors":[...]}` with the plugin
before still running.

### As an app

The same window makes a plugin a program of its own. On macOS that is `React2AP.app`, the app around the AUv3
extension, which it runs with the files of the extension. On Windows it is `React2AP.exe` and on Linux
`React2AP`, with the files in the folder `Resources` next to it. The app does not watch the files. It keeps the
plugin's state, the input, the tempo and whether the keyboard is on until the next start, in a folder with the
plugin's id in `~/Library/Application Support`, `%USERPROFILE%\AppData\Roaming` or `~/.local/share`.

## License

[Apache-2.0](LICENSE)
