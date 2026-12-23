# React2AP-core

The C++ audio engine of React2AP (React to Audio Plugin), an SDK for building audio plugins with
TypeScript and React. The engine runs the audio graph that a plugin describes in `graph.json`.

> Early development. The engine, its first blocks and the CLAP, VST3, AUv2 and AUv3 plugins exist.
> The screen in a web view works on macOS only so far.

## Development

Needs CMake 3.25 or later, Ninja and a C++20 compiler.

```sh
cmake --preset debug
cmake --build --preset debug
./build/debug/tests/react2ap_tests
```

Presets: `debug`, `asan` (address and undefined behaviour sanitizers), `tsan` (thread
sanitizer) and `release`.

| Target | Use |
| --- | --- |
| `update-contracts` | Writes `contracts/blocks.json` and `contracts/versions.json` again after a change to the block specs or a version |
| `update-golden` | Writes the reference sounds in `tests/golden/` again. Only for sounds that are meant to change |
| `react2ap_bench` | Measures each block against its performance budget. Use the `release` preset |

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
looked for next to `graph.json` unless `bundle` names another folder. The output is not moved by the latency.

`saveState` names a file that gets the plugin's state as the rendering starts. `state` names such a file to
load, also from an earlier version of the plugin, before `resources` and `parameters` are set.

Exit codes: 0 done, 1 the graph or the job cannot be used, 2 wrong usage, 3 internal error.

## License

[Apache-2.0](LICENSE)
