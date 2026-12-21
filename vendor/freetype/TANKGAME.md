# FreeType (vendored)

- Version: 2.15.0 (https://github.com/freetype/freetype/archive/refs/tags/VER-2-15-0.tar.gz,
  sha256 87c7f1f8699b91e89f773f7dcfa505b044e1dae67f62a55d4e29c3afdcac4fb8)
- Kept: `include/`, `src/` (without `src/tools` and makefile fragments), and
  `builds/windows/{ftsystem,ftdebug}.c`. Built by premake from the same source list
  as FreeType's own CMakeLists.txt.
- License: FreeType License (`docs/FTL.TXT`), chosen over GPLv2.
