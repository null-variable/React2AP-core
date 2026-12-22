# React2AP-core

The C++ audio engine of React2AP (React to Audio Plugin), an SDK for building audio plugins with
TypeScript and React. The engine runs the audio graph that a plugin describes in `graph.json`.

> Early development. The engine and its first blocks exist; plugin formats and the WebView do not yet.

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
| `update-contracts` | Writes `contracts/blocks.json` again after a change to the block specs |
| `update-golden` | Writes the reference sounds in `tests/golden/` again. Only for sounds that are meant to change |
| `react2ap_bench` | Measures each block against its performance budget. Use the `release` preset |

## License

[Apache-2.0](LICENSE)
