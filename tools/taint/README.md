# spv2wgsl

Translates one compiled shader from SPIR-V to WGSL for the browser build
(`tools/compile_shaders.py --wgsl`), with
[Taint](https://github.com/taisei-project/taint), a cut-down Tint. The built tools are in
`tools/bin/windows/taint` and `tools/bin/linux/taint`, with Taint's license.

- Taint commit: `f8aa8972bbcc18a1911a2201c24e6fa9d5f64f26`. Its CMake build
  downloads SPIRV-Tools and SPIRV-Headers.
- `spv2wgsl.c` is ours. Taint's own tool of that name reads standard input in
  text mode, which can damage SPIR-V on Windows.

To rebuild, build Taint (`-DCMAKE_BUILD_TYPE=Release`, with Ninja), then compile
`spv2wgsl.c` with its `include` folder and link these from its build folder, in
this order: `Taint-static`, `taint_tint`, `SPIRV-Tools-opt`, `SPIRV-Tools` (on Linux the
first is `libtaint.a`; add `-s -static-libstdc++ -static-libgcc`).
