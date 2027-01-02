# mxl-talktome-bridge: specification

Status: **1.0, released 2026-12-05**, with the additions marked
*(repo addition)*. This file is the contract for the code; changes go
through pull requests in this repo. The decisions are in §10, the platform
contract details in §11.

## 1 Purpose

A media function that connects an MXL platform with TalkToMe, an
open-source intercom (`thepoison606/talktome`, Apache-2.0):

- **TalkToMe → MXL (audio):** what a bridge port hears in TalkToMe (its
  users and conferences talking to it) becomes an MXL audio flow that any
  production function (vision mixer, audio mixer, multiviewer, replay) can use.
- **MXL → TalkToMe (audio, optionally video):** MXL audio (programme, IFB,
  mix-minus) is talked into TalkToMe; MXL video can be sent as a TalkToMe
  feed (programme return for remote contributors).
- **TalkToMe → MXL (video, optional)** *(repo addition)*: the video of a
  TalkToMe feed, for example the camera of a remote commentator ("comm
  cam"), becomes an MXL video flow, in step with the feed's audio.

Typical use: small remote productions where contributors and crew are on
TalkToMe and the production runs on an MXL platform.

The bridge behaves towards TalkToMe like its other bridges (the official
bridge client, the baresip-based bridge in `andyweiss/baresipui`): it uses
TalkToMe's Bridge API and plain RTP, not WebRTC.

## 2 Terms

| Term | Meaning |
| --- | --- |
| TalkToMe | The intercom: a Node.js server with a mediasoup SFU (one router, no mixing on the server), web and iOS clients |
| Bridge | A device announced to TalkToMe through the Bridge API; here one instance of this function |
| Port | One channel of a bridge, assigned in TalkToMe to one **user** (talk and listen) or one **feed** (send only) |
| Conference | A TalkToMe party line; users talk to users and conferences (talk targets) |
| Talk state | Whether a port's producer is live (PTT on), with its targets; latched or momentary |
| Comedia | The bridge sends first; the server sends back to the address it receives from |
| Mix-minus | A return feed without the listener's own audio |

## 3 TalkToMe as found (tested against 1.6.8–1.6.10)

*(repo addition: the release said 1.6.9. The Bridge API, `/cut-camera`, the
plain transports and the codecs are identical in 1.6.8, 1.6.9 and 1.6.10;
the differences are admin pages, mDNS and dependency updates.)*

**Bridge API** (REST + server-sent events under `/api/v1/bridge/`):

- Instance: `announce` (bridge id, name, platform, client version, an
  inventory of virtual devices) returns the bridge record, a per-bridge
  token and the configuration; `config` (port assignments, polled every
  2 s); `status` every 3 s (stale after 15 s); `disconnect`; per-port
  levels and test tone.
- Port: create and delete a session, heartbeat every 10 s; an event stream
  (`new-producer`, `producer-closed`, `consumer-closed`,
  `incoming-talk-state`, `api-talk-command`, `session-kicked`, …) with
  polling as the fallback; active producers; a plain send transport;
  produce, pause and resume; talk state; consume with RTP handshake;
  video send transport and video producer for feed ports.

**Authentication:** the first announce needs TalkToMe's companion API key;
it returns a per-bridge token, valid only for that bridge id, used from
then on.

**Media:** plain RTP over mediasoup PlainTransports, no ICE, DTLS or SRTP.

- Send: the plain send transport gives an address, payload type 100 (Opus,
  48 kHz, stereo) and the SSRC; comedia with RTCP multiplexed: the bridge
  sends and the server learns the address.
- Receive: one PlainTransport per consumed producer; with the RTP handshake
  the bridge first sends RTCP receiver reports from its local receive port,
  then the server sends there.
- Video: only from feed ports, H.264 Constrained Baseline (42e01f), up to
  1280×720, 30 fps, about 2.4 Mbit/s, payload type 102, its own transport.
  Up to 1.6.14 a bridge **cannot receive video** (the server refuses video
  consumers for bridges).
- Video for bridges *(repo addition)*: a newer server gives a user port the
  video of its feeds when the session asks for it (`feedVideo: true` in the
  request; the same field in the answer says that the server can). The
  producer events and the list of active producers then have entries with
  `kind: "video"`, with the feed id in `appData`; the feed's audio is another
  producer with the same feed id. The consumer is made as for audio. Its codec
  is the sender's (VP8 from most browsers, H.264 from others and from
  bridges): mediasoup does not transcode. Lost packets are sent again on a
  NACK with their own SSRC and payload type (RFC 4588); bandwidth probes with
  other SSRCs and RTCP come to the same port. 403 on a consumer: the feed is
  not assigned to the bridge user, or feed video is not allowed. The sender
  reports of both streams carry the time of the capture as the server
  estimates it. TalkToMe's web client sends at most 1280×720 at 15 fps and
  1.2 Mbit/s.

**Model:** users, conferences, feeds, productions; talk targets are users
and conferences with per-target volume and mute; a talk producer reaches the
speaker's active targets; every recipient, bridges included, receives one
stream per speaker and mixes itself. PTT is pause/resume of the producer
plus a talk state. IFB, interrupt and dim are client-side only.

**Event stream and session lifetime** *(repo addition)*: the server sends a
heartbeat comment on the event stream every 25 s. When the **last** event
stream of a session closes, the server closes the whole session (producer
and consumers). Polling the events does not have that rule; a polled
session lives on its 10 s heartbeat.

**Existing bridges** (design reference): the official bridge client (Rust,
FFmpeg for Opus, OpenH264 for video, no jitter buffer, no drift handling),
the headless client (a WebRTC client, adaptive jitter buffer, drift by
sample slip) and baresipui's bridge (a baresip module: one lane per port,
jitter buffer per source, mix-minus, re-announce and session recreation,
event-stream reconnect with reconcile). baresipui's robustness patterns are
the model for this bridge.

There is no protocol version check; the Bridge API is a working contract
that can change with TalkToMe releases (see §9, CI against a pinned
TalkToMe).

## 4 Functional requirements

| # | Requirement |
| --- | --- |
| F1 | **One instance = one TalkToMe bridge** with a stable bridge id kept in the state directory. It announces an inventory of virtual devices, one per configured channel (`mxl:<n>:in`, `mxl:<n>:out`, stereo, 48 kHz) |
| F2 | **Ports and provisioning:** TalkToMe's admin assigns ports to users or feeds (v1). Each user port needs a **dedicated** TalkToMe user (a new session of a user ends its other logins) |
| F3 | **User port, MXL → TalkToMe:** an NMOS IS-05 audio receiver; reads an MXL audio flow (float32 48 kHz; mono, or a stereo pair picked by channel index from a multichannel flow) and talks it into TalkToMe as Opus |
| F4 | **User port, TalkToMe → MXL:** an NMOS IS-04/IS-05 audio sender with its own MXL flow: the **mixed return** of everything the port hears (stereo, 48 kHz). The flow is always written (silence when nobody talks) while its sender is on; IS-05 `master_enable: false` stops the writing and releases the flow, `true` starts it again with the same id (BCP-007-03), kept over a restart |
| F5 | **Feed port:** an audio receiver and an optional video receiver; MXL video (e.g. 1080p50 or 1080i25 v210) becomes TalkToMe feed video (scaled to 1280×720, H.264 Constrained Baseline, 25 fps from 50p, about 2.4 Mbit/s, GOP about 1 s) |
| F6 | **Mix-minus:** the server never sends a port its own producer; an option excludes the bridge's other ports from a port's return. The mix: sum × target volume × gain, then a soft clip |
| F7 | **Talk control:** TalkToMe's trigger mode per port (always on, audio level, external via the companion API) and, in addition, the bridge's own REST call `POST /api/v1/ports/{n}/talk` (on, off, latch), OR-ed; talk-on is confirmed (unmute, resume, talk state; rolled back on failure) |
| F8 | **Levels and tone:** TalkToMe's per-port gain (−40 … +40 dB), mute and test tone are applied as the other bridges do |
| F9 | **Status:** per port the session state, talk state, who talks to it, consumers, jitter-buffer depth, late and lost packets, concealment, RTP counters, encoder errors; per instance the announce state and TalkToMe's version with a "newer than tested" flag. In the API, the web UI and as metrics |
| F10 | **Robustness:** re-announce with backoff (1–30 s) on 404/410; recreate a session on 404 or `session-kicked`; event-stream reconnect with polling fallback, de-duplication and a regular reconcile against the active producers; on 401/403 a fresh announce with the API key. MXL keeps running throughout. **Event mode** *(repo addition)*: `TALKTOME_EVENTS` = `auto` (default), `sse` or `poll`; `TALKTOME_POLL_MS` (default 250). `auto` starts with the event stream and switches the instance to polling until restart when the stream's first bytes do not arrive within 5 s (a buffering proxy) or the stream drops more than twice in 10 minutes (a cutting proxy: every drop closes the sessions, §3; drops of several ports within 5 s, as after a TalkToMe restart, count as one); the switch is logged (`events_mode_fallback` with the reason). Polling reads the events every `TALKTOME_POLL_MS`, sends the 10 s heartbeat and reconciles against the active producers every 30 s. Metrics `..._events_mode{mode}`, `..._sse_disconnects_total`, `..._session_recreated_total{reason}` |
| F11 | **No input from MXL:** talk sends silence (or pauses the producer, configurable); feed video sends a slate or black at 1 fps |
| F12 | **Tally from the platform:** the bridge is a tally consumer (TSL 5.0 over UDP and TCP, index-based, as the platform's other functions). Its configuration maps tally indices to TalkToMe user **login names** and holds one numeric TalkToMe production id for the instance. It sets TalkToMe's programme (PGM) and preview (PRV) user through TalkToMe's tally call (`POST /cut-camera` with `user`, `bus` pgm or prv, `productionId`; one call per bus; an empty user clears the bus), sending only on a change per bus and both buses again after every announce or reconnect (TalkToMe keeps tally in memory only). TalkToMe shows one PGM and one PRV user per production: when several mapped indices are on air, the first in the configured order wins; PRV skips a user who is already PGM. The bridge must be the only tally source for its TalkToMe production (the last writer wins). It sends its API key header although the call needs none today, and counts refused calls by reason (unknown user, user not in the production, unknown production). Tally state per mapping in the API, UI and metrics |
| F13 | **Feed video return** *(repo addition)*, off by default, per channel (`VIDEO_RETURN_CHANNELS`): one more NMOS sender with its own MXL flow (`video/v210`, one fixed progressive format for all, `VIDEO_RETURN_FORMAT`, 720 or 1080 lines; another format is another flow id). It shows the video of a feed that the channel's user port gets: the first active one until it ends, or the feed id chosen in the settings. VP8 and H.264; scaled without distortion (black bars), BT.709 limited range. The flow is written on every grain of the TAI grid: black without video and 1.5 s after the last picture. A picture that is known to be incomplete is never shown: the last good one stays while packets (NACK) or a key frame (PLI) are asked for. The wait for lost packets is 100 ms in all, not per gap. When decoding is too slow, pictures are left out and the queue of frames has a limit; some pictures are still shown and the audio is not touched. `master_enable` works as for the return audio (F4); while it is false no video is taken from TalkToMe and nothing is delayed for it. The feed's audio in the channel's return is delayed to the video, or the video to the audio, by 400 ms at most (§5); other talkers are never delayed. Without server support the status, the web UI and the log say so and everything else works |

Video in v1 goes from MXL to TalkToMe as feed video (F5); the other direction
(F13) came later. Not in v1: per-speaker MXL flows (one return per port instead); writing the port
assignments from the platform configuration.

## 5 Timing, latency and sync

- **MXL → TalkToMe:** read 20 ms blocks (960 samples) at the TAI index minus
  the read offset (one block plus a margin); Opus 20 ms frames (10 ms as an
  option); RTP timestamp = MXL sample index modulo 2^32 (both 48 kHz, no
  drift handling needed); sending paced by the TAI clock, never in bursts.
- **TalkToMe → MXL:** an adaptive jitter buffer per consumed producer
  (target = arrival spread plus one frame, clamped to 20–200 ms), Opus decode
  with packet-loss concealment (at most 5 frames, then silence); a mixer on a
  TAI tick (10 ms blocks) writes the return at TAI now plus the output delay.
  Clock drift of each source against TAI is absorbed by dropping or
  inserting samples in quiet passages (at most 1 in 100, crossfaded), no
  resampler.
- **Target:** about 60–100 ms for a round trip through the bridge in both
  directions, as good as a browser client or better.
- **Video:** feed video carries the RTP time of its MXL grain; lip sync with
  the port's audio within one video frame.
- **Feed video return (F13)** *(repo addition)*: a picture is shown on the
  grain nearest to its capture time plus one playout delay for the stream. The
  delay is what 98 % of the pictures of the last 10 s needed (network, decoding,
  scaling); it goes up at once and down after 5 s. The RTCP sender reports of
  the feed's video and audio give the capture times on one clock. The later of
  both sets the common delay and the other waits, at most 400 ms. The audio
  gets there at once in the first 3 s of a talker, later by dropping or
  inserting samples as for the clock drift, so that nobody hears it. Target: the
  sound within 40 ms of the picture.

## 6 Platform requirements

The function runs as a container on a Kubernetes-based MXL platform and
follows the platform's conventions for media functions:

- configuration from environment variables with the platform's standard
  names; every port from env;
- its own MXL output domain and domain id from env, removed on exit;
- NMOS: seeded ids (`NMOS_SEED`), NMOS tags from env, a static registry with
  DNS-SD fully off, the Query API address from env, IP addresses (never names)
  in every href;
- `/livez`, `/readyz` (ready when the return flows exist and the node was
  registered; the state of TalkToMe is only shown) and Prometheus `/metrics`;
- clean shutdown within the grace period: stop media, NMOS DELETE, remove the
  own domain, and disconnect from TalkToMe at the same time;
- IS-05 per BCP-007-03 (MXL transport);
- configuration export and import over the API, secrets left out;
- secrets (the companion API key, the per-bridge token) only from env, a
  mounted secret or the state directory, write-only in the UI, never in the
  exported configuration;
- immutable image tags from CI on ghcr.io; a Kubernetes example,
  documentation and tests in the repo.

**Networking:** the bridge always sends first (comedia, RTP handshake), so
it needs no address reachable from TalkToMe: the pod network with SNAT works
when the node reaches TalkToMe's media address on its UDP port range, and a
keepalive (RTCP every second) holds the NAT entries. A pool of local UDP
receive ports (one per consumed producer) is configurable. RTP is
unencrypted, as TalkToMe's Bridge API is: for a studio network.

**HTTP proxy** *(repo addition)*: the REST and event traffic honours
`HTTPS_PROXY`, `HTTP_PROXY` and `NO_PROXY`; `TALKTOME_CA_FILE` adds a CA
bundle (for a TLS-intercepting proxy) to the system CAs; `TALKTOME_TLS_VERIFY`
(default true) can be switched off for a self-signed TalkToMe, with a
warning at start. RTP never goes through the proxy.

**Metrics** (prefix `mxl_talktome_bridge_`), labelled by port:
`mxl_talktome_bridge_port_session_state`, `..._talk_state`,
`..._consumers`, `..._jitter_buffer_seconds`, `..._packets_lost_total`,
`..._concealed_frames_total`, `..._rtp_packets_total{direction}`,
`..._mxl_late_total{direction}`, `..._encoder_errors_total`; per instance
`..._announced`, `..._talktome_info{version}`, `..._talktome_untested`.
The final list is in the README.

## 7 Implementation

C++20 like the platform's other MXL functions: MXL SDK, nmos-cpp, libopus;
an HTTP client and a small SSE parser; its own small RTP/RTCP code (Opus;
H.264 FU-A packetiser; VP8 and H.264 depacketiser); FFmpeg with NVENC (and a
CPU fallback) for video, and its own VP8 and H.264 decoders for F13.
Capacity target: 32 user ports per instance (one Opus encoder per port, one
decoder per heard talker); one NVENC session per feed port.

## 8 Licensing

Open source under a licence compatible with Apache-2.0 (this repo: MIT).
Design taken from baresipui (BSD-3) is credited; code taken from it goes
into `THIRD_PARTY_NOTICES` with its licence. Codecs: Opus (BSD); for H.264
NVENC or OpenH264 rather than libx264 (GPL); decoding with FFmpeg's own `vp8`
and `h264` decoders (LGPL).

## 9 Acceptance tests

CI starts a pinned TalkToMe image (1.6.9; 1.6.8 and 1.6.10 as extra jobs
*(repo addition)*) with a fixed API key and a seeded user and conference,
connects this bridge and a second bridge, and checks:

1. Audio both ways: a tone into port A comes out of port B's return and back,
   with a timing check against §5.
2. Mix-minus: a port does not hear itself; the option to exclude the
   bridge's other ports works.
3. Talk control: REST talk on/off/latch, and TalkToMe's external trigger.
4. Robustness: TalkToMe restarted; the bridge re-announces, recreates its
   sessions; NMOS ids unchanged; the MXL return kept running (silence).
5. Loss and jitter (2 %, 50 ms) on the RTP path: no stalled MXL writer,
   audio continuous with concealment.
6. Feed video: MXL 1080p50 arrives in a TalkToMe client as 720p25.
7. Tally: TSL 5.0 for a mapped index sets that user as PGM or PRV in
   TalkToMe; clearing it clears the bus; a user on PGM is not also shown on
   PRV; after a TalkToMe restart both buses are set again.
8. The platform requirements in §6; start and stop leave nothing behind.
9. Feed video return *(repo addition)*, against a TalkToMe that has it: a
   browser (VP8) and a second bridge (H.264) as the camera; the picture's
   geometry and colours in the MXL flow, lip sync with a white field and a tone
   of the same moment, camera and bridge in any order, camera off and on, feed
   unassigned, restarts, packet loss. Against the pinned versions: the reason is
   shown and black is written.

A newer TalkToMe release is tested by the same CI before the pinned version
moves. The event mode the bridge settles on is in its log *(repo addition)*.

## 10 Decisions

1. Video: MXL → TalkToMe as feed video is in v1 (F5). TalkToMe → MXL video
   was not needed for v1; it is there since the comm cam use case, switched on
   per channel so that existing installations keep their NMOS resources, ids,
   CPU load and shared memory (F13) *(repo addition)*.
2. Port provisioning: TalkToMe's admin assigns the ports.
3. Return: one mixed return per port; per-speaker flows later.
4. The bridge's own talk REST call in addition to TalkToMe's trigger modes:
   yes.
5. Tally from the platform to TalkToMe users: yes (F12).
6. One instance per production.
7. Feed video return *(repo addition)*: one fixed output format per instance,
   not the format of the camera, because browsers change their size at any time
   and an MXL flow must not. No frame rate conversion: pictures are repeated or
   left out.

## 11 Platform contract details

*(repo addition: the platform's code-shaping items, given with the 1.0
release.)*

**11.1 Standard environment** (exact names):

| Variable | Meaning |
| --- | --- |
| `WEB_PORT` | Web UI, API, `/livez`, `/readyz`, `/metrics` |
| `NMOS_PORT` | Node and Connection API; the NMOS WebSocket at `NMOS_PORT + 1` |
| `NMOS_HOST_ADDRESS` | An IP literal (the pod IP); announced in every href, never a name |
| `NMOS_SEED` | UUIDv5 seed for every id: node, device, sources, flows, senders, receivers, the default output domain id |
| `NMOS_LABEL`, `NMOS_TAGS` | Node label; tags as JSON (tag → array of strings) |
| `NMOS_REGISTRY_ADDRESS`, `NMOS_REGISTRY_PORT` | Static registry |
| `NMOS_QUERY_ADDRESS`, `NMOS_QUERY_PORT` | Query API (not assumed to be the registration port + 1) |
| `NMOS_DNS_SD` | `false` switches off browsing and mDNS |
| `MXL_DOMAIN_SCAN_PATH` | Default `/Volumes/mxl`; inputs and mirrors below it |
| `MXL_OUTPUT_DOMAIN_DIR`, `MXL_OUTPUT_DOMAIN_ID` | Own output domain, created if missing; an existing `domain_def.json` with another id is an error and is never overwritten |
| `MXL_HISTORY_DURATION`, `MXL_HISTORY_DURATION_NS` | MXL history of the own flows (ms; ns): one setting with two names |
| `MXL_CLEANUP_ON_EXIT` | Remove the own output domain on exit (the platform sets true) |
| `SHUTDOWN_TIMEOUT_S` | Default 10 |
| `TSL_ENABLE`, `TSL_UDP_PORT`, `TSL_TCP_PORT` | Tally consumer (F12); TSL 5.0, index-based, 0-based (`first_index: 0`) |

**11.2 TalkToMe environment:** `TALKTOME_URL`, `TALKTOME_API_KEY` or
`TALKTOME_API_KEY_FILE` (the file wins; never logged, write-only in the UI,
never exported), the proxy settings of §6, `TALKTOME_EVENTS`,
`TALKTOME_POLL_MS`, the local RTP receive port pool (`RTP_PORT_MIN`,
`RTP_PORT_MAX`) and the bridge name. The README has the full settings table.

**11.3 State:** one state directory `CONFIG_DIR` (or `STATE_DIR`, the same setting;
default `/config`), nothing
written elsewhere except the own MXL domain.

- `bridge.json`: bridge id, settings, port options, tally mappings, the IS-05
  state of the receivers and return senders. The
  platform's state store saves and restores it, so it never holds the token
  or the API key.
- `bridge-token`: the per-bridge token, mode 0600, never exported. A lost
  token means a fresh announce with the API key.
- `GET /api/v1/config/export` returns one JSON document;
  `POST /api/v1/config/import` restores it; secrets are left out.

**11.4 Process:**

- Exit codes: 0; 75 (a TCP or UDP port cannot be bound); 78 (invalid
  configuration, with a clear message); 143 (after SIGTERM).
- SIGTERM, within `SHUTDOWN_TIMEOUT_S`, in this order: stop media and release
  the MXL readers and writers; NMOS DELETE; remove only the own output domain
  (with `MXL_CLEANUP_ON_EXIT`); exit 143. The disconnect from TalkToMe runs in
  parallel: a TalkToMe that does not answer must not stop the other steps.
  Nor must a media thread that hangs: the NMOS DELETE waits for it 3 s at most.
- `/livez`: 200 while the process and its media threads run, 503 when one has not
  moved for 10 s. `/readyz`: 200 when the return flows (of the senders that are on)
  exist and the node was registered once since the start (checked through the
  Query API); 503 with a reason before that. The state of TalkToMe, the ports
  and a registry lost later are in the body and in `/metrics` only.
- Runtime image as uid 1000, no root, unprivileged ports; NVENC through the
  NVIDIA runtime.
- OCI labels `org.opencontainers.image.source`, `.revision`, `.licenses` and
  `io.dmf.mxl.revision`.
- Image tags: `git-<sha7>` and `nightly-dev` from main; `X.Y.Z`
  from a `vX.Y.Z` tag, built after all tests passed; never moved. A tag also creates the GitHub release
  with the CHANGELOG section and the image digest.
- `deploy/` example: pod network, the standard env, probes on `/livez` and
  `/readyz`, `terminationGracePeriodSeconds` greater than
  `SHUTDOWN_TIMEOUT_S`, the MXL root as hostPath, a writable `/config`, no
  hostIPC, minimal capabilities.

**11.5 Docs and tests:** README with the settings table, ports, exit codes
and the API list; CHANGELOG starting at 1.0.0; unit tests for the
configuration; an integration test start → ready → SIGTERM → node
deregistered and own domain removed; the TalkToMe acceptance tests of §9.
