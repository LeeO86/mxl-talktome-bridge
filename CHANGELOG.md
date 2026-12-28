# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses semantic versioning.

## [Unreleased]

### Changed

- `/readyz` is 200 as soon as the MXL return flows exist and the node was registered once since the
  start (with a registry); before that 503 with `reason`. It no longer waits for TalkToMe, and a
  registry lost later keeps the 200: both are in the body (`announced`, `talktome_reachable`,
  `ports_ready`, `nmos_registered`) and in the metrics. **For a platform:** probes can use
  `/readyz` now; whoever used it to see the state of TalkToMe has to read the body or the metrics.
- The label of the own MXL domain is `mxl-talktome-bridge` (it was `mxl-srt-gateway` by mistake). An
  existing `domain_def.json` is not rewritten.
- The MXL writer option `maxCommitBatchSizeHint` is 480, the real commit size (was 2000).

### Fixed

- Feed video: when the source stood still (its writer paused, or was killed and left its files), the
  feed kept showing the last picture as if it were live. Now the black slate comes after 1 s, and
  the picture comes back by itself.
- Feed video: a new IS-05 connection to the same flow id in another MXL domain was ignored; the feed
  stayed on the old domain.
- When two MXL domains have the same id (a mirror can carry the id of its origin), the bridge looked
  only into one of them and could miss the flow. Now it takes the one with the live
  flow (newest data younger than 500 ms), and looks again once per second while an input has no
  signal: a source can move between the two, and the files of the dead flow stay on disk.
- The look-up of a talk input's flow no longer runs on the 10 ms audio thread. With many channels whose
  source was off it delayed the audio (1.1.0: up to 20 ms with 16 channels).
- One wrong HTTP request ended the whole bridge (exit 139): a `Content-Length` that is not a number,
  or a very long port number in `POST /api/v1/ports/{n}/talk`. Now they get 400 and 404. Request
  bodies above 1 MiB are refused with 400.
- Deeply nested JSON (100 kB of `[`) ended the bridge too. More than 64 levels are refused now, in
  requests and in everything else the bridge reads as JSON.
- About 1000 idle connections took `/livez` and `/readyz` away, or ended the bridge when the container
  had a process limit. Now at most 64 requests are open: a new one closes the oldest, and a client
  that sends nothing for 5 s is closed. At most 64 web UI pages can be open at the same time.
- Shutdown with a TalkToMe that does not answer: the bridge waited for it until the time limit, and
  the node stayed in the registry and the own MXL domain on the disk. Now both are removed first.
- Shutdown could end with exit 139 instead of 143, very rarely: a race in WebSocket++ (part of the
  NMOS node) when the listener is stopped from another thread (as nmos-cpp does). The image build
  changes the order of two lines in that library, which makes it much less likely.
- After SIGTERM the web API refuses changes with 503; reading still works until the end.
- IS-04 and IS-05 agree: the return sender is active in both, a PATCH with `auto` on a sender keeps
  its flow id, and after a restart the receivers have their IS-04 subscription, sender id and staged
  parameters again (new keys `audio_sender_id`, `video_sender_id` in `bridge.json`; an older version
  ignores them).
- A new channel label reaches the NMOS node and the registry at once, not only after a restart.
- `bridge.json`: a failed sync (full volume) keeps the old file, a start with an existing file does
  not write, and a file that cannot be read is an error instead of a new bridge id.
- `MXL_CLEANUP_ON_EXIT` does not remove a directory that has no `domain_def.json` with the own id, or
  that contains another MXL domain (for example an output domain set to the MXL root by mistake).
- Two instances with the same settings that overlap for a moment (old and new pod): with
  `MXL_CLEANUP_ON_EXIT` the one that stopped removed the MXL domain of the running one. Now the
  domain stays while another process writes a flow in it (log `domain_cleanup_skipped`), and a
  missing domain is made again before a flow is made.
- `process_cpu_seconds_total` is no longer rounded to six digits.

### Added

- Metric `feed_video_missed_grains_total` (and `missed_grains` in `/api/v1/status`): grains of the
  feed's MXL video that were not there in time or marked invalid.
- Integration test `tick.sh`: the return flow stays in time while flows are looked up.
- Integration test `reopen.sh`: 22 cases of paused, deleted, replaced and moved source flows.
- Metrics `nmos_registered`, `talktome_reachable` and `timing_trusted` (the host's TAI offset is
  37 s; a wrong one is also logged at the start).
- `docs/contract-conformance.md`: the bridge against the media function contract.
- CI: integration test `nmos_state.py`, and a shutdown with a silent TalkToMe in `lifecycle.sh`. The
  release checks that the attached deploy file names the version of the tag.

## [1.1.0] - 2026-12-06

### Added

- Web UI, Tally tab: the TalkToMe production and each mapping's user are drop-downs filled from
  TalkToMe (users: members of the chosen production). They need the companion API key; without it
  the fields stay free text. New route `GET /api/v1/talktome/directory?production_id=N`.

### Fixed

- THIRD_PARTY_NOTICES.md now lists FFmpeg (LGPL-2.1-or-later), OpenH264 and nv-codec-headers, which
  the image has contained since 1.0.0. The README has a Licence section.

## [Unreleased]

### Fixed

- One wrong HTTP request ended the whole bridge (exit 139): a `Content-Length` that is not a number,
  or a very long port number in `POST /api/v1/ports/{n}/talk`. Now they get 400 and 404. Request
  bodies above 1 MiB are refused with 400.
- Deeply nested JSON (100 kB of `[`) ended the bridge too. More than 64 levels are refused now, in
  requests and in everything else the bridge reads as JSON.
- About 1000 idle connections took `/livez` and `/readyz` away, or ended the bridge when the container
  had a process limit. Now at most 64 requests are open: a new one closes the oldest, and a client
  that sends nothing for 5 s is closed. At most 64 web UI pages can be open at the same time.

## [1.0.1] - 2026-12-05

### Fixed

- A port whose input or output device changed in TalkToMe (for example a feed from "None" to
  `MXL 1`) sent no audio: the old port, when removed, also removed the new port from the media
  engine. Now the engine removes only the port that is still registered under that id.
- A feed's video source or "Allow Feed-Video" changed during a session was ignored until the next
  session. Now the bridge stops the video and starts it again with the new settings.
- No RTP at all (audio and video) when TalkToMe announces its media address as a DNS name (its
  `PUBLIC_IP` set to a host name): the UDP sockets took only IPv4 literals and every send failed
  silently. The bridge now resolves the name once per transport (warning
  `talktome_media_address_unresolved` when it cannot).

### Changed

- Compose demo: the bridge's `/config` is a tmpfs; the root helper container that set its owner is
  gone.

## [1.0.0] - 2026-12-05

First release (SPECIFICATION.md 1.0 with the repo additions).

### Added

- TalkToMe bridge over TalkToMe's Bridge API (REST, server-sent events, plain RTP/Opus), tested
  against TalkToMe 1.6.8, 1.6.9 and 1.6.10: announce with an inventory of virtual channels
  (`mxl:<n>:in`, `mxl:<n>:out`, a video source each), per-bridge token kept in
  `CONFIG_DIR/bridge-token`, config poll, status, one session per assigned port.
- Talk path (MXL → TalkToMe): an NMOS IS-05 audio receiver per channel; Opus 20 ms (or 10 ms),
  RTP timestamps from the MXL sample index, sent on the TAI clock.
- Return (TalkToMe → MXL): an IS-04/IS-05 audio sender and MXL flow per channel, always written;
  an adaptive jitter buffer per talker (1st–99th percentile spread + one frame, 20–200 ms), Opus
  packet-loss concealment, drift by sample slips in quiet passages, mix with soft clip;
  mix-minus option `exclude_own_ports`.
- Volume as TalkToMe's own bridge client applies it: the conference's (or feed's) volume for talk
  through a conference, else the talker's user volume; default 0.9, range 0–1; volume and mute
  commands with the new state in the result; the remote panel's member levels, listen exclusions
  and stopped feeds; `via` and `gain` per talker in `/api/v1/status`.
- Talk control: TalkToMe's trigger modes (always on, audio level, external) and
  `POST /api/v1/ports/{n}/talk` (on, off, latch); confirmed talk-on with rollback.
- Feed video (MXL → TalkToMe): v210 to 1280×720, 25 fps, H.264 Constrained Baseline with NVENC or
  OpenH264, RTP packetization-mode 1, keyframe on PLI, black slate at 1 fps without input.
- Tally: TSL 5.0 (UDP and TCP) to TalkToMe's PGM/PRV user per production, with priority order,
  PRV skipping the PGM user, resend after announce, retry of refused calls.
- Robustness: re-announce with backoff, session re-creation, event stream with polling fallback
  (`TALKTOME_EVENTS`, `TALKTOME_POLL_MS`), de-duplication, reconcile against the active producers.
- HTTP proxy support (`HTTPS_PROXY`, `NO_PROXY`), `TALKTOME_CA_FILE`, `TALKTOME_TLS_VERIFY`.
- Platform contract: standard environment, seeded NMOS ids, static registry with DNS-SD off,
  `/livez`, `/readyz`, `/metrics`, export and import, exit codes 75/78/143, ordered shutdown.
- Web UI (Vue 3, the same structure and look as the other MXL media functions): tabs Ports,
  Channels, Tally, NMOS, Status and Settings, live over the WebSocket `/api/v1/events`.
- Monitoring: process CPU, memory and thread metrics; a Grafana dashboard; a ServiceMonitor and a
  Service in the Kubernetes example; a Docker Compose demo with TalkToMe, Prometheus and Grafana.
- Kubernetes example, unit tests, lifecycle and TalkToMe acceptance tests, CI and a
  release workflow (a `vX.Y.Z` tag publishes the image and creates the GitHub release).
