# Implementation plan

## Pins

| Component | Pin | Where |
| --- | --- | --- |
| MXL | `218ddaa0a08c12ffe75fc475ae65aa3d9eef16d7` | `docker/Dockerfile`, `src/version.hpp` |
| nmos-cpp | `fe303849527394b03bdedc8f161f377fe458bb62` | `docker/Dockerfile`, `src/version.hpp` |
| FFmpeg | `n7.1.5` (LGPL build, encoders `h264_nvenc`, `libopenh264`) | `docker/Dockerfile` |
| nv-codec-headers | `n12.2.72.0` | `docker/Dockerfile` |
| TalkToMe test images | v1.6.8, v1.6.9 (main), v1.6.10, by digest | `.github/workflows/ci.yaml`, `tests/integration/lib.sh` |

The MXL and nmos-cpp pins are the same as in mxl-webrtc-monitor and mxl-srt-gateway.

## Order of work (done for 1.0.0)

1. Skeleton: spec, CMake, Dockerfile, unit tests, CI and release workflows.
2. TalkToMe client: HTTP (libcurl), SSE parser, Bridge API types, announce, config, status.
3. Ports: session, event stream or polling, plain send transport and producer, consumers with
   the RTP handshake, talk control, reconcile, recovery.
4. Media engine: the 10 ms TAI tick, MXL input and return flows, Opus, jitter buffer, mixer.
5. NMOS node (receivers, return senders), API, web UI, metrics, tally.
6. Feed video (FFmpeg, NVENC/OpenH264, H.264 RTP).
7. Acceptance tests against TalkToMe containers, lifecycle test.

## Decisions and deviations

- **Video source ids.** TalkToMe accepts bridge video sources only with ids of the form
  `ndi|omt|webcam:recv:<16 hex>`. The bridge announces `webcam:recv:<16 hex>`, the hex digits a
  hash of the bridge id and the channel number. TalkToMe's admin shows them with the bridge's
  names (`MXL n video (MXL)`).
- **IS-05 version.** The MXL transport is defined in the IS-05 v1.2 schemas of nmos-cpp; a v1.1
  activation with MXL transport parameters fails schema validation. The node therefore serves and
  advertises only IS-04 v1.3 and IS-05 v1.2 (one `sr-ctrl/v1.2` control), so a controller that
  picks the device's highest version cannot pick a failing one.
- **Jitter buffer target.** The 1st to 99th percentile of the transit times over 10 s plus one
  frame (spec: "arrival spread plus one frame"), so one late packet right after a consumer is
  created does not raise the target for 10 s. More than 40 ms too deep, whole blocks of silence
  (below −60 dBFS) are dropped to catch up quickly; the "1 in 100" limit applies to audible audio.
- **Loss counting.** Lost packets are counted from gaps in the RTP sequence (a reordered packet
  that arrives later is taken off again).
- **Tally retries.** A refused `/cut-camera` call is sent again after 10 s (1 s when TalkToMe was
  unreachable), so a user created after the bridge's resend (for example after a TalkToMe restart)
  still gets its tally.
- **External talk target.** TalkToMe's external talk command may name its own target; while it
  talks, the bridge uses that target instead of the port's trigger targets.
- **Talk path while not talking.** The talk path keeps sending (silence) while the producer is
  paused: the RTP keeps the NAT entry of the send transport open.
- **Feed video frame rate.** The encoder runs at 25 fps; 59.94p and 60p sources give 29.97 and 30
  frames per second through it (bit rate control assumes 25).
- **Volume.** The rules of TalkToMe's bridge client (bridge-client/src/app.js,
  getManagedOutputAudioState and getManagedPanelOutputState) are taken over in `src/bridge/volume.*`:
  conference/feed volume by the producer's appData, else the user volume; default 0.9; 0–1; the
  panel's member levels, listen exclusions and stopped feeds. Kept from this repo: the soft limiter
  instead of a hard cut at ±1.
- **Web UI.** One embedded HTML page without a build step (the siblings use Vue); it only shows
  status and the editable settings.

## Open

- Test 6 checks that TalkToMe receives the feed video RTP and that the bridge sends 25 fps; a
  check that a browser client decodes 720p25 is not automated.
- Test 5 (netem) runs only in CI (it needs a root helper container with NET_ADMIN).
