# mxl-talktome-bridge

Connects an MXL media platform with [TalkToMe](https://github.com/thepoison606/talktome), an
open-source intercom.

- **TalkToMe → MXL:** what a bridge port hears in TalkToMe (users and conferences talking to it)
  becomes an MXL audio flow: the port's **return**.
- **MXL → TalkToMe:** an MXL audio flow (programme, IFB, mix-minus) is talked into TalkToMe; an MXL
  video flow can be sent as TalkToMe **feed video** (1280×720, 25 fps, H.264).
- **TalkToMe → MXL, video (optional):** the video of a TalkToMe feed, for example the camera of a remote
  commentator, becomes an MXL video flow, in step with its sound: the [feed video return](#feed-video-return).
- **Tally:** TSL 5.0 from the platform sets TalkToMe's programme (PGM) and preview (PRV) user.

To TalkToMe the bridge looks like its other bridges: it uses TalkToMe's Bridge API (REST and
server-sent events) and plain RTP with Opus, not WebRTC. `SPECIFICATION.md` is the contract.

## How it works

```
             MXL                          mxl-talktome-bridge                       TalkToMe
 ┌──────────────────────┐   IS-05    ┌──────────────────────────────┐   REST + SSE   ┌──────────┐
 │ audio flow (IFB, PGM)├──receiver──► channel n "in"  ─► Opus/RTP ─┼──────────────► │          │
 │ video flow (v210)    ├──receiver──► channel n video ─► H.264/RTP ┼──────────────► │ mediasoup│
 │ return flow (stereo) ◄──sender────┤ channel n "out" ◄─ mix ◄─────┼─ RTP per talker│   SFU    │
 │ return flow (v210) * ◄──sender────┤ channel n "out" ◄─ VP8/H.264 ┼─ RTP of a feed │          │
 └──────────────────────┘            └──────────────────────────────┘                └──────────┘
```

\* only with `VIDEO_RETURN_CHANNELS`.

- **Virtual channels.** The bridge has `CHANNELS` channels (default 4). Each channel is announced
  to TalkToMe as an input device `mxl:<n>:in`, an output device `mxl:<n>:out` and a video source.
  On the MXL side each channel has an NMOS talk audio receiver, a feed video receiver and a return
  audio sender with its own flow. These ids never change (they come from `NMOS_SEED`).
- **Ports.** In TalkToMe's admin you assign a **user** or a **feed** to this bridge and pick the
  channels. Each assignment is a *port*: the bridge opens a TalkToMe session for it, sends the
  channel's MXL audio as the port's talk audio, and mixes everything the port hears into the
  channel's return flow. A user port needs a TalkToMe user that only the bridge uses (a new session
  of a user ends its other logins).
- **Talk.** A user port talks when its TalkToMe trigger says so (always on, audio level, or
  external through TalkToMe's companion API) or when the bridge's own API says so
  (`POST /api/v1/ports/{n}/talk`). Feed ports always send.
- **Timing.** Every 10 ms (on the TAI clock) the bridge reads each channel's MXL input, encodes it
  as Opus and sends it, receives each talker's RTP into its own jitter buffer, mixes, and writes
  each return flow. The return flow is always written (silence when nobody talks), unless NMOS
  switched its sender off (see [NMOS senders](#nmos-senders)). In the
  acceptance test the delay from an MXL flow through TalkToMe into another port's return is about
  55–65 ms (median).
- **Robustness.** TalkToMe restarts, lost sessions, refused tokens and broken event streams are
  handled by re-announcing (backoff 1–30 s) and re-creating sessions; the MXL flows keep running.

## Quick start (TalkToMe side)

1. Start the bridge with `TALKTOME_URL` and the TalkToMe companion API key. It announces itself;
   TalkToMe's admin then lists it under bridges with its devices `MXL n …`.
2. For each user port: create a TalkToMe user just for the bridge, give it its talk targets
   (conferences, users), open the user's bridge settings, pick this bridge, an input device
   `MXL n (MXL to TalkToMe)` and an output device `MXL n (TalkToMe to MXL)`, and a talk trigger.
3. For a feed: create a feed, turn on "Allow Feed-Video", then under "Use this feed as bridge
   input" pick this bridge, an input device `MXL n (MXL to TalkToMe)` and, for video, a "Video
   source (optional)" `<label> video (MXL)`.
4. On the MXL side connect channel n's receivers (IS-05) and use channel n's return sender.

## Settings

All settings come from the environment. A change needs a restart. Labels, audio channel picks,
the mix-minus option and the tally mapping can also be changed in the web UI or with
`PUT /api/v1/settings`; they are kept in `CONFIG_DIR/bridge.json`.

| Variable | Default | Meaning |
| --- | --- | --- |
| `WEB_PORT` | `8210` | Web UI, API, `/livez`, `/readyz`, `/metrics` |
| `NMOS_PORT` | `3310` | NMOS Node and Connection API; the NMOS WebSocket uses `NMOS_PORT + 1` |
| `NMOS_HOST_ADDRESS` | first non-loopback IPv4 | IP address announced in every NMOS href (never a name) |
| `NMOS_SEED` | `<hostname>-talktome-bridge` | Seed for every NMOS id and the default output domain id |
| `NMOS_LABEL` | empty | Node and device label |
| `NMOS_TAGS` | `{}` | NMOS tags as JSON (tag name → array of strings) on the node and device |
| `NMOS_REGISTRY_ADDRESS`, `NMOS_REGISTRY_PORT` | empty, `0` | Static registry; empty = no registration |
| `NMOS_QUERY_ADDRESS`, `NMOS_QUERY_PORT` | registry address, registry port + 1 | Query API: asked every second whether the node is listed (`/readyz`, metric) |
| `NMOS_DNS_SD` | `false` | `false` switches DNS-SD browsing and mDNS off |
| `MXL_DOMAIN_SCAN_PATH` | `/Volumes/mxl` | MXL root; input flows are looked up below it |
| `MXL_OUTPUT_DOMAIN_ID` | from `NMOS_SEED` | Own output domain id |
| `MXL_OUTPUT_DOMAIN_DIR` | `<scan path>/<domain id>` | Own output domain; created if missing. When its `domain_def.json` has another id, the start ends with 78 and nothing is written there |
| `MXL_HISTORY_DURATION` or `MXL_HISTORY_DURATION_NS` | `200` (ms) | History of the own flows: in ms (or with an `s` suffix), or in whole nanoseconds. Written into the domain's `options.json` when that file is made |
| `MXL_CLEANUP_ON_EXIT` | `false` | Remove the own output domain on exit; it stays when another instance still writes in it |
| `SHUTDOWN_TIMEOUT_S` | `10` | Time limit for the shutdown |
| `TSL_ENABLE` | `false` | Tally consumer on |
| `TSL_UDP_PORT`, `TSL_TCP_PORT` | `8930`, `8931` | TSL 5.0 ports (TCP with DLE/STX framing) |
| `CONFIG_DIR` or `STATE_DIR` | `/config` | State directory (`bridge.json`, `bridge-token`) |
| `LOG_LEVEL` | `info` | `error`, `warn`, `info`, `debug`; another word ends the start with 78 |
| `TALKTOME_URL` | empty | TalkToMe's base URL, e.g. `https://talktome.example:8443` |
| `TALKTOME_API_KEY` | empty | TalkToMe's companion API key; only needed for the first announce |
| `TALKTOME_API_KEY_FILE` | empty | File with the API key (a mounted secret); wins over `TALKTOME_API_KEY` |
| `TALKTOME_CA_FILE` | empty | PEM file of a CA to trust in addition to the system CAs (TLS-intercepting proxy) |
| `TALKTOME_TLS_VERIFY` | `true` | `false` accepts any certificate (self-signed TalkToMe); logs a warning |
| `HTTPS_PROXY`, `HTTP_PROXY`, `NO_PROXY` | empty | Proxy for the REST and event traffic (RTP never uses it) |
| `TALKTOME_EVENTS` | `auto` | `auto`, `sse` or `poll`: how session events are read (see below) |
| `TALKTOME_POLL_MS` | `250` | Poll interval in poll mode (50–5000) |
| `RTP_PORT_MIN`, `RTP_PORT_MAX` | `41000`, `41999` | Local UDP ports for receiving, one per heard talker and one per feed video return |
| `BRIDGE_NAME` | `NMOS_LABEL`, else `mxl-talktome-bridge` | Name shown in TalkToMe |
| `CHANNELS` | `4` | Number of virtual channels (1–64) |
| `OPUS_FRAME_MS` | `20` | Opus frame length of the talk path (`10` or `20`) |
| `OPUS_BITRATE` | `96000` | Opus bit rate of the talk path (stereo) |
| `TALK_READ_OFFSET_MS` | `30` | How far behind TAI now the talk path reads its MXL input |
| `VIDEO_ENCODER` | `auto` | `auto` (NVENC, else OpenH264), `nvenc`, `cpu` (OpenH264) |
| `VIDEO_BITRATE_KBPS` | `2400` | Feed video bit rate |
| `VIDEO_RETURN_CHANNELS` | `none` | The channels with a [feed video return](#feed-video-return): `all`, `none`, or numbers and ranges like `1,3-4` |
| `VIDEO_RETURN_FORMAT` | `1080p50` | Format of all feed video return flows: `720p` or `1080p` and a rate of `23.98`, `24`, `25`, `29.97`, `30`, `50`, `59.94`, `60`. Another format gives other flow ids |

Yes/no settings take `true`/`false`, `1`/`0`, `yes`/`no` and `on`/`off` in any case; another value ends
the start with 78. Where a setting has two names, both set to different values also end it with 78.

**Secrets.** The API key is read from the environment, the key file, or (when neither is set) a
key entered in the web UI, which is kept in `CONFIG_DIR/talktome-api-key` (mode 0600). TalkToMe
answers the first announce with a per-bridge token, which the bridge keeps in
`CONFIG_DIR/bridge-token` (mode 0600) and uses from then on. Neither is ever shown by the API, the
log, `bridge.json` or an export. When TalkToMe refuses the token, the bridge announces again with
the key.

**Event mode.** TalkToMe closes a whole session when its event stream closes. A proxy that buffers
or cuts long-lived responses would therefore drop every port. With `auto` the bridge starts with
the event stream and switches to polling (until restart) when the stream's first bytes do not
arrive within 5 s or the stream drops more than twice in 10 minutes (drops of several ports
within 5 s, as after a TalkToMe restart, count as one); the log has
`events_mode_fallback` with the reason, and `/api/v1/status` shows the mode.

## Ports and networking

| Port | Protocol | Use |
| --- | --- | --- |
| `WEB_PORT` (8210) | TCP | Web UI, API, probes, metrics |
| `NMOS_PORT` (3310) | TCP | NMOS Node and Connection API |
| `NMOS_PORT + 1` (3311) | TCP | NMOS WebSocket |
| `TSL_UDP_PORT` (8930) | UDP | TSL 5.0 (with `TSL_ENABLE`) |
| `TSL_TCP_PORT` (8931) | TCP | TSL 5.0 (with `TSL_ENABLE`) |
| `RTP_PORT_MIN`–`RTP_PORT_MAX` | UDP | RTP from TalkToMe; outgoing only (see below) |

The bridge always sends first: talk audio and video go to the address TalkToMe gives it, and for
each talker it receives, it first sends RTCP receiver reports from its local port, then TalkToMe
sends there (comedia). An RTCP packet every second keeps the NAT and conntrack entries open. So
the bridge needs no address that TalkToMe can reach: the pod network with SNAT works when the
pod reaches TalkToMe's media address on its UDP port range. RTP is not encrypted (TalkToMe's
Bridge API has no SRTP). TalkToMe's media address (its `PUBLIC_IP`) may be an IP or a DNS name; the
bridge looks a name up once per transport.

## Exit codes

| Code | Meaning |
| --- | --- |
| 0 | Normal end |
| 75 | A port cannot be bound (web, NMOS, TSL) |
| 78 | Invalid configuration (environment, `bridge.json`, or an output domain that belongs to another id) |
| 143 | Ended by SIGTERM |

On SIGTERM, within `SHUTDOWN_TIMEOUT_S`: the media stops and the MXL readers and writers are
released (talk audio, returns and feed video), the NMOS node is deregistered, the own output domain is removed (with
`MXL_CLEANUP_ON_EXIT`), and the process ends with 143. The TalkToMe sessions are closed at the same
time, so a TalkToMe that does not answer cannot leave the node or the domain behind. A media thread
that hangs is waited for at most 3 s before the node is deregistered; the own domain can then stay.

## API

| Method and path | Meaning |
| --- | --- |
| `GET /livez` | 200 while the process and its media threads run. 503 with the name of the thread when the audio thread or a thread of the feed video or the feed video return has not moved for 10 s (also in the log: `media_thread_stalled`): only a restart helps then. A missing TalkToMe, registry or input never causes it |
| `GET /readyz` | 200 when the MXL return flows exist and the node was registered once since the start (with a registry); before that 503 with `reason`. It does not wait for TalkToMe or for inputs, and a registry lost later keeps the 200. The body always shows `announced`, `talktome_reachable`, `ports_ready`, `nmos_registered`, `mxl` and `timing_trusted` |
| `GET /metrics` | Prometheus metrics |
| `GET /` | Web UI |
| `GET /api/v1/info` | Version and tested TalkToMe versions |
| `GET /api/v1/status` | Bridge, ports (session, talk state, levels, who it hears with `via` and `gain`, jitter buffers, feed video), channels (`return_enabled`: the return sender is on; `return_blocks`: 10 ms blocks written; `video_return`: see [Feed video return](#feed-video-return)), tally |
| `GET /api/v1/nmos` | NMOS node, device, domain and resource ids |
| `POST /api/v1/ports/{n}/talk` | Body `{"action":"on"\|"off"\|"latch"}`. `{n}` is a port id (`user-12`) or the channel number of the port's input. 404 unknown port, 409 feed port |
| `GET /api/v1/settings` | The settings (`bridge.json` without secrets) |
| `PUT /api/v1/settings` | Changes labels, `audio_channels`, `no_input`, `video_return_feed_id`, `exclude_own_ports` and `tally` (keys left out stay as they are). Only the channels in the request change. 400 for a label that another channel has or that is longer than 256 bytes, 500 when it cannot be saved; nothing changes then |
| `GET /api/v1/config/export` | One JSON document with the settings, `secrets_included: false` |
| `POST /api/v1/config/import` | Restores an export (settings only; IS-05 state and secrets are not taken from it). Keys left out stay as they are. It is not refused while ports talk and takes effect at once |
| `PUT /api/v1/talktome/api-key` | Body `{"api_key":"…"}`: sets the key when it does not come from the environment (write-only) |
| `GET /api/v1/talktome/directory?production_id=N` | TalkToMe's productions and the users of production N (0 = primary), read live with the companion API key: `{"available", "productions": [{id, name}], "users": [{id, name}]}`, or `available: false` with `reason` and `error` |

Limits: a request body of 1 MiB, 64 levels of nested JSON, 64 requests open at once (a new one closes the
oldest), 5 s without data before a request is complete, 64 web UI pages. After SIGTERM changes get 503.

The NMOS node serves IS-04 v1.3 and IS-05 v1.2 only (the MXL transport needs IS-05 v1.2); the
device advertises one `urn:x-nmos:control:sr-ctrl/v1.2` control.

### NMOS senders

IS-05 `master_enable` on a return sender, of the audio or of the feed video, does what BCP-007-03 says:

- `false`: the bridge stops writing this return flow and releases it, so the flow goes from the disk and
  its readers lose it. The TalkToMe port, the other channels and the receivers go on. The source, flow
  and sender stay in NMOS.
- `true`: the same flow id is written again, the first block within a second.

IS-05, the IS-04 `subscription.active`, the disk and `/readyz` (a sender that is off is not missing)
agree; whether there is a signal does not matter. The state is kept in `bridge.json`
(`return_enabled`, `video_return_enabled`) over a restart; a version before it ignores the key and writes all returns,
and with the next update the sender is off again. When the file cannot be written (log
`connection_not_saved`) the change holds only until the restart. Only an IS-05 activation changes it, not the settings API and not an import. The log has
`sender_disabled` and `sender_enabled` with the sender, the channel and the address of the client; the
web UI shows "off by NMOS".

Metrics to watch besides the media counters (all start with `mxl_talktome_bridge_`): `nmos_registered`
(the registry lists the node), `talktome_reachable` (TalkToMe answers), `announced`, and
`timing_trusted` (the host's TAI offset is 37 s; when it is not, every MXL time is wrong and the log
has `timing_untrusted`).

[docs/contract-conformance.md](docs/contract-conformance.md) lists which requirements of the media
function contract the bridge meets, and which it does not yet.

## Web UI

`http://<node>:<WEB_PORT>/` uses only this API (live values over the WebSocket `/api/v1/events`,
four times a second). The tabs keep their place in the URL (`#ports`); the page follows the
browser's light or dark theme.

- **Ports**: every TalkToMe port with its session, talk state and Talk / Latch / Off buttons, input
  and return levels, trigger and targets, who addresses it, and the talkers it hears (via which
  conference or user, volume, jitter buffer, loss, concealment); feed ports with their video.
- **Channels**: per channel the label, the input channels that feed TalkToMe and what happens
  without input (edited here, applied with Apply), the IS-05 connections and the return flow. Below, the
  feed video returns: which feed (a choice), state, picture, delay, lip sync and losses.
- **Tally**: what TalkToMe shows on PGM and PRV, refused calls, and the mappings (priority order,
  TSL index, TalkToMe user) and the production. With the companion API key the production and the
  users are drop-downs filled from TalkToMe (only the members of the chosen production); without it
  they are free text.
- **NMOS**: node, registration, ids, and every sender and receiver with its connection.
- **Status**: the parts of `/readyz`, the TalkToMe connection (version, credentials, event mode, RTP
  ports), versions, and the counters per port.
- **Settings**: the mix-minus option, the write-only API key, export and import, and every
  environment setting with its origin (read-only).

`bridge.json`:

```json
{
  "bridge_id": "…",
  "exclude_own_ports": false,
  "channels": [{ "number": 1, "label": "IFB 1", "audio_channels": [1, 2], "no_input": "silence",
                 "audio_domain_id": "…", "audio_flow_id": "…", "audio_sender_id": "…",
                 "video_domain_id": "", "video_flow_id": "", "video_sender_id": "", "return_enabled": true,
                 "video_return_enabled": true, "video_return_feed_id": 0 }],
  "tally": { "production_id": 0, "mappings": [{ "index": 0, "user": "cam1" }] }
}
```

- `audio_channels`: one (mono, sent on both sides) or two channel indices of the receiver's flow.
- `video_return_feed_id`: the TalkToMe feed whose video the channel takes; 0 is the first one that comes.
- `exclude_own_ports`: a port's return leaves out the other ports of this bridge.
- `tally`: TSL index (0-based) → TalkToMe user login name, in priority order; `production_id` 0 is
  TalkToMe's primary production. The bridge sets TalkToMe's PGM user to the first mapping on
  programme (red or amber) and the PRV user to the first mapping on preview (green or amber) that
  is not the PGM user, and clears a bus when no mapping is on it. It sends only on a change, both
  buses again after every announce, and retries a refused call after 10 s. It must be the only
  tally source of its TalkToMe production. Without mappings it leaves TalkToMe's tally alone.
  A user must be a member of the production, else TalkToMe refuses (`not_in_production`). The
  production ids are in the web UI's drop-down, `GET /api/v1/talktome/directory`, or TalkToMe's
  `GET /api/v1/companion/config` (`productions`; empty = a single production, use 0).

## Metrics

All names start with `mxl_talktome_bridge_`.

| Metric | Labels | Meaning |
| --- | --- | --- |
| `announced` | | 1 while announced to TalkToMe |
| `talktome_info` | `version`, `tested` | TalkToMe's version |
| `talktome_untested` | | 1 when TalkToMe is newer than the tested version |
| `events_mode` | `mode` | 1 for the event mode in force (`sse`, `poll`) |
| `sse_disconnects_total` | | Event streams that ended |
| `announces_total`, `announce_failures_total` | | Announce attempts and failures |
| `session_recreated_total` | `reason` | Sessions created again (`not_found`, `kicked`, `stream_closed`, `auth`, `reannounce`, `events_mode`, `setup`) |
| `rtp_ports_in_use` | | Local receive ports in use |
| `media_ticks_late_total` | | Media ticks that fell more than 40 ms behind |
| `port_session_state` | `port`, `state` | 1 when the port has its session and media |
| `port_talk_state` | `port` | 1 while the port talks |
| `port_consumers` | `port` | Talkers the port receives |
| `port_jitter_buffer_seconds` | `port` | Deepest jitter buffer of the port's active talkers |
| `port_packets_lost_total`, `port_packets_late_total` | `port` | Missing and late RTP packets (current talkers) |
| `port_concealed_frames_total` | `port` | Opus frames of packet-loss concealment (current talkers) |
| `port_rtp_packets_total` | `port`, `direction` | RTP packets `sent` and `received` |
| `port_encoder_errors_total` | `port` | Opus and video encoder errors |
| `feed_video_frames_total` | `port`, `kind` | Feed video frames: `picture` and `slate` |
| `feed_video_missed_grains_total` | `port` | Grains of the feed's MXL video not there in time or marked invalid |
| `mxl_late_total` | `channel`, `direction` | MXL blocks of 10 ms (480 samples) not read (`in`) or not written (`out`) in time. `in` counts the missing audio of a talk input whose flow is open |
| `sender_enabled` | `channel`, `sender` | 0 when IS-05 switched the sender (`return`, `video_return`) off, else 1 |
| `video_return_up` | `channel` | 1 while the pictures of a feed are written |
| `video_return_grains_total` | `channel`, `kind` | Grains of the feed video return: `picture`, `black`, `missed` (not written in time) |
| `video_return_pictures_total` | `channel`, `kind` | Pictures from TalkToMe: `converted`, `late` for their grain, `skipped` (the CPU is too slow), `dropped` (incomplete, or waiting for a key frame) |
| `video_return_packets_total` | `channel`, `kind` | RTP packets: `received`, `lost`, `malformed`, `retransmitted` (came again on request) |
| `video_return_keyframe_requests_total` | `channel` | Key frames asked for |
| `video_return_decoder_errors_total` | `channel` | Frames that the decoder refused |
| `video_return_overflows_total` | `channel` | Times that all waiting frames were dropped because the CPU is too slow |
| `video_return_delay_seconds` | `channel` | From the last packet of a picture to its MXL time (mean) |
| `video_return_audio_delay_seconds` | `channel` | How much later the feed's sound plays so that it fits the picture |
| `video_return_sync_error_seconds` | `channel` | Sound minus picture on the MXL time line; above 0 the sound is late |
| `tally_refused_total` | `reason` | Refused tally calls (`unknown_user`, `not_in_production`, `unknown_production`, `unreachable`, `http_<status>`) |
| `tally_on_air` | `index`, `user`, `bus` | 1 for the mapping TalkToMe shows on `pgm` or `prv` |
| `process_cpu_seconds_total` | | CPU time of the process |
| `process_resident_memory_bytes` | | Resident memory |
| `process_threads` | | Threads |
| `build_info` | `version` | Build |

`deploy/grafana/mxl-talktome-bridge.json` graphs them (bridge, ports, MXL, tally, process);
`deploy/monitoring/servicemonitor.yaml` scrapes `/metrics` through the Service in the Kubernetes
example.

## Feed video

A feed port with one of the bridge's video sources sends that channel's IS-05 video: 1080p50 (or
another progressive rate) loses every second frame above 30 fps; 1080i25 sends the first field of
each frame. The picture is scaled to 1280×720 and encoded as H.264 Constrained Baseline, level
3.1, about 2.4 Mbit/s, a keyframe every second (and when TalkToMe asks for one). The encoder is
NVENC when the container has an NVIDIA GPU (`runtimeClassName: nvidia`, `nvidia.com/gpu: 1`), else
OpenH264 on the CPU. Without input, or when no new
picture came for 1 s, the feed sends a black slate at 1 fps. A new video source or
a change of "Allow Feed-Video" applies at once: the bridge stops the video and starts it again. TalkToMe shows feed
video only to users and guests that have the feed assigned.

## Feed video return

The other direction: the video of a TalkToMe feed as an MXL flow, for example the camera of a remote
commentator who works with TalkToMe in a browser. It needs a TalkToMe that gives feed video to bridges. No
release does yet (the last one is 1.6.14); to try it, build TalkToMe from the branch
[`commentary`](https://github.com/thepoison606/talktome/tree/commentary), which has the server part. With an older one the status and the log say so, the flow is black and everything
else works.

1. Set `VIDEO_RETURN_CHANNELS` (for example `1`) and `VIDEO_RETURN_FORMAT`. Each of these channels gets one
   more NMOS sender `L TalkToMe feed video return` with its own `video/v210` flow.
2. In TalkToMe assign a user to the channel's output (as for the return audio), and give this user the
   feed as a target. "Allow Feed-Video" of the feed must be on.
3. Several feeds: the first one with video stays until it ends. To fix one, choose it in the web UI
   (Channels) or set `video_return_feed_id`. When several user ports play into one channel, the one whose
   session came first gives the picture.

- **Picture.** VP8 and H.264, decoded on the CPU. It is scaled into the format of the flow without distortion
  (black bars) and turned upright when a phone sends it on its side. Colours come out as BT.709 limited range;
  VP8 counts as BT.601, H.264 as its stream says (without that, BT.709 from 720 lines on, else BT.601).
  The size may change at any time. TalkToMe's web client sends 1280×720 at 15 fps at most.
- **Always there.** Every grain is written: black without a feed and 1.5 s after the last picture. The frame rate
  is matched by repeating or leaving out pictures.
- **Losses.** The bridge asks for a lost packet again (RTCP NACK) and waits 100 ms for it, also with many gaps at the
  same time. Then it asks for a key frame (PLI, at most two per second) and keeps the last good picture until then.
  A picture that is known to be incomplete is never shown.
- **Too slow.** When the CPU cannot decode the feed, pictures are left out, at least five per second are still shown, and
  above 30 waiting frames (or 16 MB) the bridge starts again at a key frame: `overflows`, log `feed_video_return_too_slow`.
- **Switched off.** While IS-05 has the sender off, the bridge takes no video from TalkToMe, decodes nothing and does not
  delay the sound. Switched on again, the flow is there at once, black at first; the picture follows within a second.
- **Lip sync.** The feed's sound is in the channel's return audio. The bridge compares both by the RTCP sender
  reports and delays the earlier one, normally the sound, by 400 ms at most. Other talkers are not delayed.
  `sync.limited` shows that 400 ms are not enough. When the camera starts while the sound already runs, the sound
  moves in quiet passages or by 1 % of speed, so 100 ms can take 10 s.
- **Delay.** As short as the network allows: what 98 % of the last 10 s of pictures needed.

`video_return` of a channel in `/api/v1/status`:

| Field | Meaning |
| --- | --- |
| `state` | `off` (IS-05 switched the sender off), `no_port` (no user port plays into the channel), `unsupported` (TalkToMe is too old), `waiting` (no feed with video), `refused` (403: not assigned or not allowed), `error`, `connecting` (no picture yet), `running`, `no_picture` (they stopped); `reason` explains it |
| `enabled`, `flow_id`, `format` | The NMOS sender and its flow |
| `feed_id`, `feed`, `feeds`, `wanted_feed_id` | The feed that is taken, all feeds with video, and the choice of the settings (0 = none) |
| `codec`, `source`, `rotation`, `fps`, `local_port` | What comes in |
| `delay_ms`, `decode_ms` | From the last packet of a picture to its MXL time; decoding, scaling and colours of one picture (means) |
| `sync` | `active`, `limited`, `audio_delay_ms`, `video_delay_ms` (what one waits for the other), `error_ms` (sound minus picture; above 0 the sound is late) |
| `pictures`, `pictures_late`, `pictures_skipped`, `frames_dropped`, `overflows`, `grains_picture`, `grains_black`, `grains_missed`, `packets`, `packets_lost`, `packets_recovered`, `packets_retransmitted`, `packets_malformed`, `keyframe_requests`, `decoder_errors` | Counters since the start |

A consumer in the status of the port has `sync_delay_ms`: how much later than necessary this talker plays.

## Platform

The bridge runs on the pod network: it needs no address that TalkToMe can reach (see "Ports and
networking"), only a route to TalkToMe's web port and its UDP media range. Set `NMOS_HOST_ADDRESS` to
the pod IP (`status.podIP`). Set `NMOS_SEED` to `<production>-<function>`, `NMOS_LABEL`, and
`NMOS_TAGS` for the production and function. Point `NMOS_REGISTRY_ADDRESS` and `NMOS_QUERY_ADDRESS`
at the platform registry and leave DNS-SD off. Mount the MXL root at `MXL_DOMAIN_SCAN_PATH` (read and
write: the bridge writes its return flows into its own output domain) and a writable `/config` (an
RWO volume; `bridge.json` is the item the platform's state store saves, `bridge-token` stays out of
it). Give the TalkToMe API key as a mounted secret (`TALKTOME_API_KEY_FILE`). Behind a proxy set
`HTTPS_PROXY` and `NO_PROXY` (keep the registry and the MXL hosts out of the proxy) and, for a
TLS-intercepting proxy, `TALKTOME_CA_FILE`. For tally set `TSL_ENABLE=true` and give `TSL_UDP_PORT` and
`TSL_TCP_PORT` per instance. `terminationGracePeriodSeconds` must be greater than
`SHUTDOWN_TIMEOUT_S`. The process runs as uid 1000 and needs no extra capabilities or `hostIPC`. For
feed video on NVENC add `runtimeClassName: nvidia` and `nvidia.com/gpu: 1`; without a GPU it encodes
with OpenH264 on the CPU. One instance per production.

A feed video return needs CPU and shared memory, see [Resources](#resources).

On the TalkToMe side: one TalkToMe user per user port, used only by the bridge (a new session of a
user ends its other logins), with its talk targets; feed video needs a feed with feed video allowed.

## Run a demo

```bash
docker compose -f docker/docker-compose.demo.yaml up
```

The demo starts a registration stand-in, TalkToMe 1.6.9, a tone writer (a burst at the start of
every second), the bridge with two channels, Prometheus (`:9090`) and Grafana (`:3000`, dashboard
"MXL TalkToMe Bridge"). Nothing runs as root; the bridge keeps no state between runs (`/config` is a
tmpfs). Then:

1. Open TalkToMe's admin at `http://127.0.0.1:8443/` (user `admin`, password `talktom3`, change it
   when asked). Create two users, for example `alpha` and `bravo`, and a conference `crew`; make both
   members of `crew` and give both `crew` as a talk target.
2. In each user's bridge settings pick the bridge "TalkToMe bridge (demo)": `alpha` with input
   `MXL 1 (MXL to TalkToMe)`, output `MXL 1 (TalkToMe to MXL)` and trigger "always on" to `crew`;
   `bravo` with `MXL 2 …` and trigger "external".
3. Route the tone to channel 1 with IS-05:

```bash
RX=$(curl -sf http://127.0.0.1:8210/api/v1/nmos | python3 -c 'import json,sys; print(next(r["id"] for r in json.load(sys.stdin)["resources"] if r["channel"]==1 and r["what"]=="talk audio"))')
curl -sf -X PATCH "http://127.0.0.1:3310/x-nmos/connection/v1.2/single/receivers/${RX}/staged" \
  -H 'Content-Type: application/json' \
  -d '{"master_enable": true, "activation": {"mode": "activate_immediate"},
       "transport_params": [{"mxl_domain_id": "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa",
                             "mxl_flow_id": "bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb"}]}'
```

The web UI at `http://127.0.0.1:8210/` then shows `bravo` hearing `alpha` via `conference …`, and
channel 2's return flow carries the tone bursts. Log in to TalkToMe's web client as a third user in
`crew` to hear it in a browser (the browser needs HTTPS or `localhost` for the microphone).

`docker/docker-compose.host.yaml` is the bridge against `/Volumes/mxl`, a facility registry and a
TalkToMe server.

## Kubernetes

`deploy/mxl-talktome-bridge.yaml` is a one-replica Deployment (strategy Recreate) on the pod
network with a Service for the web port, the platform's standard environment, the MXL root as
hostPath, an RWO volume at `/config`, the API key from a Secret, probes on `/livez` and `/readyz`,
uid 1000 with all capabilities dropped. `deploy/monitoring/servicemonitor.yaml` scrapes `/metrics`;
`deploy/grafana/mxl-talktome-bridge.json` is the dashboard.

## Build and test

```bash
docker build --target build -f docker/Dockerfile -t ttb-build .   # compile + unit tests
docker build -f docker/Dockerfile -t mxl-talktome-bridge:dev .     # runtime image
tests/integration/lifecycle.sh mxl-talktome-bridge:dev             # §9 test 8
tests/integration/nmos_state.py mxl-talktome-bridge:dev            # readiness, IS-04/IS-05 state, senders off and on, restart
tests/integration/start_errors.sh mxl-talktome-bridge:dev          # wrong settings end the start with 78
tests/integration/liveness.sh mxl-talktome-bridge:dev              # /livez, also with an audio thread that hangs
tests/integration/feed_video_hang.sh mxl-talktome-bridge:dev       # a feed video thread that hangs
tests/integration/talktome.sh mxl-talktome-bridge:dev              # §9 tests 1–4, 6, 7 (5 with NETEM=1)
tests/integration/own_domain_overlap.sh mxl-talktome-bridge:dev    # two instances with the same settings
tests/integration/reopen.sh mxl-talktome-bridge:dev                # source flows paused, deleted, replaced
tests/integration/tick.sh mxl-talktome-bridge:dev 16               # the 10 ms audio tick while flows are looked up
tests/integration/feed_video_sync.py mxl-talktome-bridge:dev         # §9 test 9: lip sync, faults and turned pictures with a stand-in for TalkToMe
TTM_IMAGE=<TalkToMe> tests/integration/feed_video_return.py mxl-talktome-bridge:dev  # §9 test 9 with a browser as the camera; "old" for a TalkToMe without it
TTM_PUBLIC_IP=ttb-it-talktome tests/integration/talktome.sh mxl-talktome-bridge:dev  # same, TalkToMe announces a DNS name
```

The image builds the web UI (Vue 3, Vite, `web/`) in a Node stage, MXL, nmos-cpp and a small LGPL
FFmpeg (NVENC and OpenH264 encoders, VP8 and H.264 decoders). `--build-arg BUILD_JOBS=4` compiles with fewer
jobs and less memory. MXL needs a CPU with AVX2 (x86-64-v3); on another one the process ends with 132, and
`--build-arg MXL_TARGET_ARCH=x86-64-v2` builds an image for it. For UI work: `cd web && npm ci && npm run dev` with a
bridge on `WEB_PORT` (the dev server serves the page; point it at the API with a proxy). The
integration tests start TalkToMe's own image (pinned by digest), seed users, a conference and a
feed through TalkToMe's admin API, and use `ttb-flow-tool` (in the image) to write tone bursts and
v210 into MXL and measure the return. CI runs them against TalkToMe 1.6.8, 1.6.9 and 1.6.10.

Lab results (TalkToMe 1.6.9, for the feed video return a build with the server side of it; one host):

| Check | Result |
| --- | --- |
| Tone into channel 1 → TalkToMe conference → channel 2 return | 20 of 20 bursts, median 55–64 ms, no gap in the return |
| Return while TalkToMe restarts | written without a gap (silence) |
| Feed video return, 1080p50, from Chromium 131 (VP8, 15 fps) | 40 ms from the canvas to the MXL time of the grain, sound and picture 1 to 9 ms apart (medians of several runs). In the first 15 s the delay is up to 200 ms, because the jitter buffer of the sound starts deep |
| Feed video return, 1080p50, MXL → bridge (H.264, 25 fps) → TalkToMe → bridge → MXL | 60 ms (80 ms at 720p25), sound and picture 7 ms apart |
| The same with 2 % and 10 % packet loss | no picture lost at 2 %; at 10 % about three quarters arrive: the last one stays in between, once it went to black for half a second |
| Feed video, 1080p50 in | 25 fps; `h264_nvenc` on an NVIDIA A16, `libopenh264` without GPU; TalkToMe receives the video RTP |

## Resources

One MXL flow is written per channel (`CHANNELS`, default 4): the return, `audio/float32`, 48 kHz,
stereo, with `MXL_HISTORY_DURATION` of history (200 ms). With 4 channels the own domain takes 0.7 MB
of shared memory. A return flow never changes its format, so no setting changes a flow id except
`NMOS_SEED`.

Each channel of `VIDEO_RETURN_CHANNELS` adds a `video/v210` flow: 5.5 MB per grain at 1080 lines, 2.5 MB at 720 lines. With
200 ms of history that makes 55 MB of shared memory at 1080p50 (10 grains) and 13 MB at 720p25 (5 grains).
`VIDEO_RETURN_FORMAT` is a part of its id.

The pictures that wait for their time are in the normal memory of the process, each as big as a grain: 2 to 5 as a rule,
and at most 30 when the lip sync makes the picture wait 400 ms at 60 pictures per second. That is up to 166 MB at 1080 lines
and 75 MB at 720 lines per channel. They are only allocated when they are needed.

Labels, for a channel with the label `L` (changing the label changes them, planned connections use
them): sender `L TalkToMe return`, receivers `L to TalkToMe (audio)` and
`L to TalkToMe (feed video)`, with a feed video return the sender `L TalkToMe feed video return`; group hints
`L:Return`, `L:Talk`, `L:Feed video`, `L:Feed video return`. Give every channel its
own label, otherwise these are not unique: the settings API refuses a name that another channel has (an empty
label counts as `Channel N`). A `bridge.json` or an import that has a name twice is taken over, with the
warning `channel_name_duplicate` in the log and a mark in the web UI.

Measured with `docker stats` on an Intel Xeon Gold 6136 (3.0 GHz), 100 % = one thread; the writers of
the test ran in the same container, so the bridge itself needs less:

| Load | CPU | Memory |
| --- | --- | --- |
| No TalkToMe, 4 channels | 2 % | 11 MB |
| 2 user ports with sessions, no video | 3–8 % | 13 MB |
| 1 user port and 1 feed, 1080p50 in, OpenH264 | 27–71 % | 30–150 MB |

A feed video return, measured from `/metrics` on 8 virtual CPUs without AVX2 (so a normal server needs less);
the memory includes the shared memory of the flow:

| Load, one channel | CPU | Memory | Shared memory |
| --- | --- | --- | --- |
| no feed video return | 1 % | 35 MB | 1 MB |
| 1080p50, black | 3 % | 96 MB | 55 MB |
| 1080p50 from a browser (VP8, 1280×720, 15 fps) | 16 % | 135 MB | 55 MB |
| 1080p50 from a bridge (H.264, 1280×720, 25 fps) | 21 % | 147 MB | 55 MB |
| 720p25, black | 2 % | 50 MB | 13 MB |
| 720p25 from a browser (VP8, 1280×720, 15 fps) | 8 % | 72 MB | 13 MB |
| 720p25 from a bridge (H.264, 1280×720, 25 fps) | 12 % | 78 MB | 13 MB |

A GPU is optional (`VIDEO_ENCODER`). Its memory need is not measured.

## Volume

The return mix applies TalkToMe's volumes the same way TalkToMe's own bridge client does:

- A talker who reaches the port **through a conference** (or a feed) gets that conference's (or
  feed's) volume; a talker who talks to the port's user directly gets the volume of that talker's
  user. `/api/v1/status` shows this per talker as `via` (`conference 3`, `user 12`) and `gain`.
- Without a stored volume the gain is 0.9; volumes stay within 0–1. TalkToMe's volume-up,
  volume-down (step 0.01–1, default 0.1) and mute commands (companion API, Stream Deck) change them
  at once, and the command result carries the new volume and mute.
- From the bridge user's remote panel settings: a conference member's level (0–1) scales that
  member, a member on the listen exclusion list is muted, and a stopped feed is muted.
- Then the port's output gain and mute (TalkToMe admin, −40 … +40 dB) and a soft limiter (TalkToMe's
  client cuts hard at ±1).

## Limitations

- TalkToMe's remote panel cannot change devices or productions of a bridge port (answered as not
  available, as TalkToMe's own bridge client does).
- One mixed return per port; no per-talker flows.

## Licence

MIT, see [LICENSE](LICENSE). The image also contains third-party software (MXL, nmos-cpp, FFmpeg
LGPL, Opus, OpenH264 and others): [THIRD_PARTY_LICENSES.md](THIRD_PARTY_LICENSES.md) lists all of it, and
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) says how it is used.
The bridge is linked with no GPL library (FFmpeg is built as LGPL, without x264). The Ubuntu base of the
image has separate programs under the GPL, for example bash.
