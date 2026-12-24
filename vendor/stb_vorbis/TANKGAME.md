# stb_vorbis

Ogg Vorbis decoder by Sean Barrett and contributors, v1.25.

- Source: https://raw.githubusercontent.com/nothings/stb/master/stb_vorbis.c
- Fetched 2026-12-24; SHA-256
  `97a8febc738e6a29fafc8d8bc557c7f17ad3db7ba6544485f59395cc6008b764`.
- Licence: public domain (Unlicense) or MIT, at your choice; see `LICENSE`
  (copied from the end of the source file).
- Unmodified. The game decodes whole files at start-up
  (`stb_vorbis_decode_filename`) in `src/audio/SoundBank.cpp`, which
  includes the source directly so no separate project is needed.
