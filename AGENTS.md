# AGENTS.md

Instructions for coding agents working on `mxl-talktome-bridge`.

## Start here

1. `SPECIFICATION.md` is the contract. `IMPLEMENTATION_PLAN.md` records the pins, the order of work
   and the deviations.
2. The sibling repositories (`LeeO86/mxl-webrtc-monitor`, `LeeO86/mxl-srt-gateway`) are the style
   and structure reference: same pins, same platform env, same NMOS and MXL code.
3. TalkToMe's Bridge API is undocumented. The source of truth is the TalkToMe server code
   (`src/server/serverCore.js`, `/api/v1/bridge/*`) at the tested version. Check a change there,
   not only in this repo.

## Hard rules

- Keep the pins (MXL `218ddaa`, nmos-cpp `fe30384`, the TalkToMe test images) in `docker/Dockerfile`,
  `.github/workflows/ci.yaml` and `src/version.hpp` only.
- All media-path time is TAI. The talk path's RTP timestamp is the MXL sample index (48 kHz).
- The media engine thread (`src/bridge/media.cpp`) must not block: no HTTP, no logging per packet,
  no locks held across I/O. Control work happens on the port threads; the look-up of flows and the
  opening and releasing of return flows on the engine's helper thread. The feed video return
  (`src/video/return.cpp`) has two threads of its own per channel; a decoder never runs on another one.
- Whatever parses data from the network (`src/rtp/`) checks every length and has a test with random input;
  run it with `-DTTB_SANITIZE=ON` after a change.
- Never put the API key or the bridge token into `bridge.json`, a log line, the API or an export.
- Metric names, env names, the API and `bridge.json` are public interfaces: a change needs a
  CHANGELOG entry.
- No GPL code (OpenH264 or NVENC for H.264, never libx264).
- No internal names (people, sites, hostnames) in this public repo.

## Build and test

```bash
docker build --target build -f docker/Dockerfile -t ttb-build .   # compile + unit tests
docker build -f docker/Dockerfile -t mxl-talktome-bridge:dev .     # runtime image
tests/integration/lifecycle.sh mxl-talktome-bridge:dev             # start, ready, SIGTERM, cleanup
tests/integration/nmos_state.py mxl-talktome-bridge:dev            # /readyz, IS-04/IS-05 state, senders off and on, restart
tests/integration/start_errors.sh mxl-talktome-bridge:dev          # wrong settings end the start with 78
tests/integration/liveness.sh mxl-talktome-bridge:dev              # /livez, also with an audio thread that hangs
tests/integration/feed_video_hang.sh mxl-talktome-bridge:dev       # a feed video thread that hangs
tests/integration/talktome.sh mxl-talktome-bridge:dev              # §9 against a TalkToMe container
tests/integration/feed_video_sync.py mxl-talktome-bridge:dev        # feed video return: lip sync, faults, a thread that hangs
TTM_IMAGE=<image> tests/integration/feed_video_return.py mxl-talktome-bridge:dev  # the same with TalkToMe and a browser
tests/integration/own_domain_overlap.sh mxl-talktome-bridge:dev    # two instances with the same settings
tests/integration/reopen.sh mxl-talktome-bridge:dev                # MXL source flows paused, deleted, replaced
tests/integration/tick.sh mxl-talktome-bridge:dev 16               # the 10 ms audio tick while flows are looked up
docker compose -f docker/docker-compose.demo.yaml up               # demo: TalkToMe, Prometheus, Grafana
# Parsers under ASan and UBSan, in the build image or with libopus-dev and libcurl4-openssl-dev:
cmake -S . -B /tmp/asan -DTTB_SANITIZE=ON && cmake --build /tmp/asan && TTB_FUZZ_ROUNDS=20 /tmp/asan/unit-tests
```

The web UI is `web/` (Vue 3 + Vite, one HTML file embedded at build time); it uses only the
public API, like the other media functions' UIs.

## Conventions

- English, Conventional Commits, small commits that build and pass the tests.
- Simple wording in docs; explain what the code does and why.
