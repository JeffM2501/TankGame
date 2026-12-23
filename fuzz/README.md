# Fuzzing

libFuzzer targets for everything that reads untrusted bytes, built with
clang's address and undefined-behaviour sanitizers (every library too, so a
bug anywhere under a parser is caught). Linux only.

| Target | Reads |
|---|---|
| `fuzz_messages` | Every game message decoder; what decodes must re-encode and decode to the same bytes |
| `fuzz_server` | A game server's whole packet handling: a connection's Hello, then any packets, through the rooms |
| `fuzz_handshake` | Address-check datagrams, the address proof, both sides of the key exchange, sealed packets |
| `fuzz_snapshot` | World snapshots, full and delta |
| `fuzz_ticket` | Join tickets, parsed and checked |
| `fuzz_map` | Compiled maps (what clients download) and map JSON |
| `fuzz_model` | glTF / glb models' collider nodes |

## Running

```sh
sudo apt-get install clang      # once
tools/fuzz.sh                   # every target, 60 seconds each
tools/fuzz.sh 3600 fuzz_server  # one target, an hour
```

The script generates `build/fuzz` with `premake5 --fuzz gmake`, builds the
targets into `bin/fuzz-Release/`, and runs them. What each one has found so
far is kept in `build/fuzz/corpus/TARGET`, so later runs carry on from
there. The map and model targets start from `data/maps` and `data/models`.

A crash, sanitizer report or failed round-trip stops the run and writes the
input to `build/fuzz/crash-TARGET-*`. Run it again on its own with
`bin/fuzz-Release/TARGET FILE`, fix the bug, and add a test for it in
`tests/`.

CI (`.github/workflows/ci.yml`, job `fuzz`) runs every target for a minute
on each push and keeps crashing inputs as an artifact.
