# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses semantic versioning.

## [Unreleased]

The video of a TalkToMe feed can be written into MXL, for example the camera of a remote commentator. It is off by
default: without the new settings the NMOS resources, the ids, the CPU load and the shared memory are the same as in 1.3.0.

### Added

- **Feed video return** (F13): `VIDEO_RETURN_CHANNELS` (`all`, `none`, `1,3-4`) and `VIDEO_RETURN_FORMAT` (default `1080p50`)
  give a channel one more NMOS sender, `L TalkToMe feed video return` with the group hint `L:Feed video return` and a
  `video/v210` flow. VP8 and H.264; black without a picture; `master_enable` as for the return audio, and while it is false
  nothing is received or decoded. The feed's sound in the return audio is kept in step with it (at most 400 ms). It needs a TalkToMe that gives feed video to bridges (no release up to
  1.6.14 does); with an older one the status and the log (`feed_video_return_unsupported`) say so.
- `video_return` per channel in `/api/v1/status`, `sync_delay_ms` per consumer; `feed video return` and `feed video return flow`
  in `/api/v1/nmos`; the metrics `video_return_*` and `sender_enabled{sender="video_return"}`; a table in the web UI under Channels.
- `video_return_enabled` (IS-05 state) and `video_return_feed_id` (settings API and import) per channel in `bridge.json`.
- `/livez` and `/readyz` count the threads and the flows of the feed video return.
- Build arguments `BUILD_JOBS` (fewer compile jobs) and `MXL_TARGET_ARCH` (an image for a CPU without AVX2).
- The CI runs the unit tests with ASan and UBSan and random input for the parsers.
- Integration tests `feed_video_sync.py` and `feed_video_return.py`; the CMake option `TTB_SANITIZE`.

### Changed

- FFmpeg in the image also has its own VP8 and H.264 decoders (LGPL).

## [1.3.0] - 2026-12-29

A controller can switch a return sender off and on, `/livez` sees a media thread that hangs, and a
wrong log level ends the start.

### Changes to know before the update

- **IS-05 `master_enable: false` on a return sender now stops the writing.** Its MXL flow goes from the
  disk and every reader loses it; `true` brings the same flow id back within a second. Before, the
  flow was still written. The TalkToMe port, the other channels and the receivers go on. The state is
  kept over a restart (new key `return_enabled` in `bridge.json`; an older version ignores it and
  writes all returns). After a downgrade the sender goes off again with the next update, unless the
  older version has saved its settings in between.
- **`/livez` answers 503 when the audio thread or a feed video thread has not moved for 10 s**, with the
  name of the thread in the body and in the log (`media_thread_stalled`). With a liveness probe,
  Kubernetes then restarts the pod. A missing TalkToMe, registry or input never causes it.
  It stays 503 as long as the thread hangs, also when TalkToMe switches the feed video off.
- **`MXL_HISTORY_DURATION_NS` and `STATE_DIR` now work**, as second names of `MXL_HISTORY_DURATION` (in
  nanoseconds) and `CONFIG_DIR`. A value that was set and ignored before now takes effect: with
  another state directory the bridge starts without its settings and with a new bridge id. Both names
  set to different values end the start with 78, and so does an `MXL_HISTORY_DURATION_NS` that is not a
  whole number above 0 (`200ms`, `0`).
- **A wrong `LOG_LEVEL` ends the start with 78**, for example `critical`, `notice` or `5`. Before,
  it counted as `info`. Capital letters and spaces around the word are fine.
- **Two channels can no longer get the same name.** `PUT /api/v1/settings` answers 400 for a label that
  another channel has (an empty label is `Channel N`). A `bridge.json` or an import that has a name twice
  is still taken over, with the warning `channel_name_duplicate` in the log and a mark in the web UI. A
  new label longer than 256 bytes gets 400 everywhere.
- **A settings change that cannot be saved is refused with 500 and not used.** Before, it got 400 and was
  used until the next restart. This is seen with a state directory that is full or read-only.
- **`PUT /api/v1/settings` and the import change only the channels they name.** Before, the label, the
  input channels and `no_input` of all others went back to the defaults.
- **No more image tags `X.Y`, `X` and `latest`.** Use the full version or the digest. The existing ones
  stay where they are.

### Added

- Metric `sender_enabled{channel,sender}`; `return_enabled` and `return_blocks` per channel in
  `/api/v1/status`, `enabled` for the senders in `/api/v1/nmos`. The web UI shows "off by NMOS".
- The log has `sender_disabled` and `sender_enabled` with the sender and the address of the client.
- `THIRD_PARTY_LICENSES.md` lists everything the image ships; the image has the licence texts in
  `/usr/share/doc/`.
- A release image is built only after all unit and integration tests of its commit have passed, also in
  a run started by hand. An existing version is never replaced, and other tag names are refused. The
  release notes name the MXL commit and what was tested.
- Integration tests `start_errors.sh` and `liveness.sh`; `nmos_state.py` switches senders off and on.

### Changed

- A return flow that could not be made is tried again every 5 s. Before, only a restart helped.
- Return flows are opened beside the audio thread, so opening one does not delay the others. A look-up
  that hangs in another MXL domain does not hold up a sender.
- The flow of a sender that is off, left on the disk by a killed run, is removed at the start (log
  `return_flow_left_removed`); never one that another process writes.
- Domain ids are compared as UUIDs: capital letters do not make another id.
- An IS-05 PATCH with `null` for `mxl_domain_id` or `mxl_flow_id` on a return sender means its own
  domain and flow, like `auto` (BCP-007-03). Before, `/active` showed `null`.
- On SIGTERM the feed video and its MXL reader stop before the node is deregistered. Before, they
  stopped beside it. A media thread that hangs holds up the NMOS DELETE for 3 s at most; the own MXL
  domain can then stay on the disk.

## [1.2.0] - 2026-12-28

The bridge follows sources that stop, move or come back, `/readyz` can be used as a probe, and the
shutdown is clean also when TalkToMe does not answer. No setting was added, removed or got a new
default.

**Update from 1.1.0 or older:** with `MXL_CLEANUP_ON_EXIT=true`, stop the old bridge before the new one
starts (the deploy example does). The old version removes the MXL domain when it stops, also when the
new one already writes into it.

### Changed

- `/readyz` no longer waits for TalkToMe. It is 200 as soon as the MXL return flows exist and the
  node was registered once since the start (with a registry); before that 503 with `reason`. It stays
  200 when the registry is lost later: use the metric `nmos_registered` instead. **For a platform:**
  probes can use `/readyz` now; whoever used it to see the state of TalkToMe has to read the body
  (`announced`, `talktome_reachable`, `ports_ready`) or the metrics.
- Feed video: when the source stands still, the black slate comes after 1 s, and the picture comes
  back by itself. Before, the last picture stayed as if it were live.
- The label of the own MXL domain is `mxl-talktome-bridge` (it was `mxl-srt-gateway` by mistake). An
  existing `domain_def.json` is not rewritten.
- New limits of the web API: request bodies up to 1 MiB (400 above), 64 open requests (a new one
  closes the oldest), 5 s for a client that sends nothing, and 64 open web UI pages. So idle
  connections to the web port no longer keep the probes from answering.
- After SIGTERM the web API refuses changes with 503; reading still works until the end.
- `MXL_CLEANUP_ON_EXIT` keeps the domain while another process writes a flow in it (old and new
  instance overlap; log `domain_cleanup_skipped`), when the directory has no `domain_def.json` with
  the own id, and when it contains another MXL domain.
- The MXL writer option `maxCommitBatchSizeHint` is 480, the real commit size (was 2000).

### Fixed

- Feed video: a new IS-05 connection to the same flow id in another MXL domain was ignored; the feed
  stayed on the old domain.
- When two MXL domains have the same id (origin and mirror on one host), the bridge takes the one
  with the live flow, and looks again once per second while an input has no signal. Before, it looked
  only into one of them and could miss the flow.
- The look-up of a talk input's flow no longer delays the audio when many channels have no source.
- A malformed request is refused (400 or 404).
- Shutdown with a TalkToMe that does not answer: the node is removed from the registry and the own
  MXL domain from the disk first. Before, both could stay.
- Shutdown could end with exit 139 instead of 143, very rarely (a race in the WebSocket++ library).
  The image build changes the order of two lines in that library, which makes it much less likely.
- A missing MXL domain is made again before a flow is made.
- IS-04 and IS-05 agree: the return sender is active in both, a PATCH with `auto` on a sender keeps
  its flow id, and after a restart the receivers have their IS-04 subscription, sender id and staged
  parameters again (new keys `audio_sender_id`, `video_sender_id` in `bridge.json`; an older version
  ignores them).
- A new channel label reaches the NMOS node and the registry at once, not only after a restart.
- `bridge.json`: a failed sync (full volume) keeps the old file, a start with an existing file does
  not write, and a file that cannot be read is an error instead of a new bridge id.
- `process_cpu_seconds_total` is no longer rounded to six digits.

### Added

- Metric `feed_video_missed_grains_total` (and `missed_grains` in `/api/v1/status`): grains of the
  feed's MXL video that were not there in time or marked invalid.
- Metrics `nmos_registered`, `talktome_reachable` and `timing_trusted` (the host's TAI offset is
  37 s; a wrong one is also logged at the start).
- `docs/contract-conformance.md`: the bridge against the media function contract.
- Integration tests `tick.sh` (audio timing), `reopen.sh` (paused, deleted, replaced and moved source
  flows) and `nmos_state.py`. The release checks that the attached deploy file names the version of
  the tag.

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
