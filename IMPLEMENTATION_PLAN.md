# Implementation plan

## Pins

| Component | Pin | Where |
| --- | --- | --- |
| MXL | `218ddaa0a08c12ffe75fc475ae65aa3d9eef16d7` | `docker/Dockerfile`, `src/version.hpp` |
| nmos-cpp | `fe303849527394b03bdedc8f161f377fe458bb62` | `docker/Dockerfile`, `src/version.hpp` |
| FFmpeg | `n7.1.5` (LGPL build, encoders `h264_nvenc`, `libopenh264`, decoders `vp8`, `h264`) | `docker/Dockerfile` |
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

- **Feed video return, codec facts.** FFmpeg reports the clamping bit of a VP8 frame as full range; the
  bridge ignores it and takes VP8 as BT.601 limited range, which is what Chromium sends (checked with a
  camera file whose colours are known). swscale only scales; matrix and range are converted on the way
  into v210 (`src/video/picture.cpp`), because swscale would go through 8-bit RGB.
- **Feed video return, losses.** Besides PLI the bridge uses the NACK with RTX that TalkToMe's
  consumers offer: at 2 % loss no picture is lost, with PLI alone the picture would stand most of the time.
- **Feed video return, lip sync.** Both streams' sender reports from TalkToMe carry the capture time as mediasoup
  estimates it. The offset is the middle one of the last 9 reports. The look-ahead of Opus (6.5 ms) is counted, and
  the sound follows the grains that the pictures really got, not their computed time. What a browser
  does to sound or picture before it gives them a time cannot be seen: TalkToMe's commentary mode sends a
  processed copy of the microphone, which is about 25 ms late against the camera.
- **Feed video return, too much to do.** At most 30 whole frames (16 MB) wait for the decoder, then it starts again at a
  key frame. At most 30 pictures wait for their grain, which is 400 ms of lip sync and 100 ms of network at 60 fps; when
  more would wait, every second one goes. Dropping the oldest instead would push out each picture before its time.
- **Feed video return, output.** Progressive 720 and 1080 lines with the rates of the other functions. No
  interlaced output, no frame rate conversion.

## Open

- Test 9 with a real TalkToMe and a browser is not in CI: no released TalkToMe image has the server side
  yet (it is in TalkToMe's branch `commentary`). CI runs `feed_video_sync.py` with a stand-in, and the check that the pinned versions are told apart.
- A phone and Safari (H.264 from a browser, turned pictures) were not tested; turned pictures and H.264
  are tested with a second bridge as the sender.
- Test 6 checks that TalkToMe receives the feed video RTP and that the bridge sends 25 fps; a
  check that a browser client decodes 720p25 is not automated.
- Test 5 (netem) runs only in CI (it needs a root helper container with NET_ADMIN).
