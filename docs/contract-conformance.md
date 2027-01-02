# Media function contract: conformance

`mxl-talktome-bridge` against the media function contract, version 1.0, requirement by requirement.

**Status:** *met* = with the evidence named; *gap* = not met, only partly met, or not proven; *n/a* = cannot apply, with the
reason. A SHOULD that is not followed is named in its row. The scripts are in `tests/integration/`, the unit tests in
`tests/unit/`. The runs used the software encoder (OpenH264) and the test registry of this repository, not a GPU and not a
full NMOS registry, unless a row says otherwise.

Class: **gateway** (intercom to and from MXL), per production.

## Open gaps in short

| Id | Gap |
| --- | --- |
| MF-HLT-4 | 1200 idle connections on the NMOS port, with a limit of 1024 open files, take `/livez` away and use 220 % CPU (measured). The limits of the web server cover only `WEB_PORT` |
| MF-RES-4 | The image needs a CPU with AVX2 because of the build default of MXL |
| MF-GPU-1, MF-GPU-3 | GPU memory is not measured; a lack of GPU memory or encoder sessions is not tested |

## 1 About this document

| Id | Status | Evidence |
| --- | --- | --- |
| MF-CON-1 | gap | see the list above |
| MF-CON-2 | met | this table |
| MF-CON-3 | met | the deviations are named in their row |
| MF-CON-4 | met | this file, linked from the README |

## 2 Configuration

| Id | Status | Evidence |
| --- | --- | --- |
| MF-CFG-1 | met | `src/config/config.cpp`; labels, audio picks and tally mappings are operator state |
| MF-CFG-2 | met | environment, then default; there is no configuration file for these settings |
| MF-CFG-3 | met | only known names are read |
| MF-CFG-4 | met | exit 78, the message names the setting: `start_errors.sh` (also `VIDEO_RETURN_CHANNELS` and `VIDEO_RETURN_FORMAT`), unit tests |
| MF-CFG-5 | met | README, Settings (every one needs a restart) |
| MF-CFG-6 | met | the names of Annex A that apply; `MXL_HISTORY_DURATION` and `CONFIG_DIR` are older names of two of them |
| MF-CFG-7 | met | the API key and the token are never returned or logged (README, Secrets); seen in the code, no test |
| MF-CFG-8 | met | starts without network and without TalkToMe; `NO_PROXY` is honoured and documented |
| MF-CFG-9 | met | identity, node label, addresses and ports are not in the state |

## 3 MXL domains and flows

| Id | Status | Evidence |
| --- | --- | --- |
| MF-MXL-1 | met | `findFlowDomain`; `reopen.sh`: domains that appear later, and two domains with one id (origin and mirror): the live flow is taken |
| MF-MXL-2 | met | `ensureDomain`; `lifecycle.sh` |
| MF-MXL-3 | met | `mxl_domain_id_mismatch`, exit 78, nothing written there: `start_errors.sh` |
| MF-MXL-4 | met | only the return flows are written, all into the own domain; a directory with another id ends the start with 78 |
| MF-MXL-5 | met | `domain_def.json` and `options.json` are written only when they are missing |
| MF-MXL-6 | met | no hostIPC in the examples; the integration tests run without it |
| MF-MXL-7 | met | `audio/float32` out; `audio/float32` and `video/v210` in; `video/v210` out with a feed video return |
| MF-MXL-8 | met | a return flow is always stereo, 48 kHz. The format of a feed video return is fixed at the start and a part of the key of its flow id (unit test); the camera's own size never reaches the flow (`feed_video_return.py`) |
| MF-MXL-9 | met | `MXL_HISTORY_DURATION_NS`, default 200 ms; unit test |
| MF-MXL-10 | met | README, Resources |
| MF-MXL-11 | met | 480 samples, the size of every commit (`src/mxl/domain.cpp`); video whole grains |
| MF-MXL-12 | met | `reopen.sh`, 22 cases: paused, killed, deleted, replaced (other channel count, raster, rate), moved to another domain |
| MF-MXL-13 | met | silence or slate, black in a feed video return (every grain is written: `feed_video_return.py`, `feed_video_sync.py`); `feed_video_missed_grains_total`, `input_missing` per port |
| MF-MXL-14 | met | audio: `TALK_READ_OFFSET_MS`. Deviation: the feed video reads a fixed 2 grains behind |
| MF-MXL-15 | met | commit in `docker/Dockerfile` |
| MF-MXL-16 | n/a | decided by the platform; the commit is in the image label |
| MF-MXL-17 | met | no change of the MXL commit since 1.0.0 |
| MF-MXL-18 | met | no garbage collection is called |

## 4 Time

| Id | Status | Evidence |
| --- | --- | --- |
| MF-TIM-1 | met | the 10 ms tick and all indices come from `CLOCK_TAI` |
| MF-TIM-2 | met | no other media clock |
| MF-TIM-3 | met | `timing_untrusted` in the log, `timing_trusted` in `/readyz` and as metric. The wrong case is not tested |
| MF-TIM-4 | met | the feed video return and its sound in the return audio: `feed_video_sync.py` measures them within 5 ms, also with 150 ms more delay of one of them. The other outputs are independent |
| MF-TIM-5 | met | README, How it works (55–65 ms through TalkToMe). Deviation: no metric for the audio; the feed video return has `video_return_delay_seconds` |

## 5 NMOS

| Id | Status | Evidence |
| --- | --- | --- |
| MF-NMOS-1 | met | IS-04 v1.3, IS-05 v1.2 |
| MF-NMOS-2 | met | `urn:x-nmos:transport:mxl` |
| MF-NMOS-3 | met | `src/nmos/ids.cpp`; same ids after a kill in `nmos_state.py`. A move to another host is not tested |
| MF-NMOS-4 | met | the key is the fixed channel number, not the label |
| MF-NMOS-5 | met | the seed is part of every id |
| MF-NMOS-6 | met | `NMOS_LABEL` |
| MF-NMOS-7 | met | `nmos_state.py`: tags on node and device |
| MF-NMOS-8 | met | `<label>:Return`, `<label>:Talk`, `<label>:Feed video`, `<label>:Feed video return` |
| MF-NMOS-9 | met | README, Resources (labels) |
| MF-NMOS-10 | met | `nmos_state.py`: a channel name that another channel has is refused. Deviation: a `bridge.json` or an import that has a name twice is taken over, with a warning |
| MF-NMOS-11 | met | `nmos_state.py`: node and registry. Deviation: the web UI does not warn |
| MF-NMOS-12 | met | the ports follow from `CHANNELS` and `VIDEO_RETURN_CHANNELS` |
| MF-NMOS-13 | met | README, Settings |
| MF-NMOS-14 | met | default `false`; `src/nmos/node.cpp` switches browsing and mDNS off |
| MF-NMOS-15 | met | `nmos_state.py`: registry gone, back and empty: registered again without a restart |
| MF-NMOS-16 | met | `NMOS_HOST_ADDRESS` takes only an IPv4 literal; `lifecycle.sh` checks the href |
| MF-NMOS-17 | met | as MF-NMOS-16 |
| MF-NMOS-18 | n/a | no public browser URL is announced |
| MF-NMOS-19 | met | `nmos_state.py`, also after a PATCH with `auto`; the format never changes |
| MF-NMOS-20 | met | `sr-ctrl/v1.2`; `nmos_state.py` with and without `sender_id` |
| MF-NMOS-21 | met | `reopen.sh`: off and on again, also with unchanged parameters |
| MF-NMOS-22 | met | `nmos_state.py`: receivers, and return senders on, off, after a restart and without a signal |
| MF-NMOS-23 | met | accepted, the reader starts when the flow appears (`reopen.sh`) |
| MF-NMOS-24 | met | `bridge.json`; `nmos_state.py` with SIGKILL |
| MF-NMOS-25 | met | no client for other nodes |
| MF-NMOS-26 | met | `nmos_state.py`: `master_enable` of a return sender stops and starts the writing; IS-05, IS-04, disk, status and metric are compared. The same for a feed video return in `feed_video_return.py`; `feed_video_sync.py`: while it is off nothing is received, and the sound does not wait for it |
| MF-NMOS-27 | met | answers within 5 s in all tests. Deviation: it is not measured under full load |

## 6 Network and ports

| Id | Status | Evidence |
| --- | --- | --- |
| MF-NET-1 | met | README, Ports; the NMOS WebSocket is `NMOS_PORT + 1` |
| MF-NET-2 | met | every port has a setting. Two instances in one network namespace are not tested |
| MF-NET-3 | met | run with a used web port: exit 75 |
| MF-NET-4 | met | the tests run on an isolated bridge network |
| MF-NET-5 | met | TSL input is off by default |
| MF-NET-6 | n/a | no listener is only for inside the container |
| MF-NET-7 | met | same host, WebSocket on the page's origin. Deviation: absolute paths, so not under a sub-path. Not tested behind a proxy |
| MF-NET-8 | n/a | no large uploads |

## 7 Health and exit codes

| Id | Status | Evidence |
| --- | --- | --- |
| MF-HLT-1 | met | `liveness.sh`: 200 without TalkToMe, inputs and registry, 503 when the audio thread is held. `feed_video_hang.sh`: the same for a feed video thread; `feed_video_sync.py`: for the write thread of a feed video return |
| MF-HLT-2 | met | `nmos_state.py`: 503 with reason, 200 after the registration, 200 with the registry lost. After an unclean stop an old entry in the registry also counts as registered |
| MF-HLT-3 | met | `nmos_state.py` runs without TalkToMe |
| MF-HLT-4 | gap | idle connections on the NMOS port: see above. On `WEB_PORT` it holds, `http_flood.py`: both answer within 3 s with 1100 idle connections and an open web UI page; at most 64 requests are open, the oldest makes room; slow WebSocket clients are closed. Not measured with a fully loaded CPU |
| MF-HLT-5 | n/a | the start takes about a second |
| MF-HLT-6 | met | README, Exit codes; 75, 78 and 143 seen in runs |

## 8 Shutdown

| Id | Status | Evidence |
| --- | --- | --- |
| MF-SHD-1 | met | `lifecycle.sh`: exit 143, node and domain gone in time, also with a TalkToMe that does not answer; the feed video is released before the NMOS DELETE. `feed_video_hang.sh`: the node goes also when media threads hang |
| MF-SHD-2 | met | `removeOwnDomain` reads the id again and refuses when another domain is inside or another process writes a flow; unit test, `own_domain_overlap.sh` |
| MF-SHD-3 | met | no child processes; the TalkToMe calls end with the time limit |
| MF-SHD-4 | met | the time limit ends the process. A registry that hangs is not tested |
| MF-SHD-5 | met | `nmos_state.py`: SIGKILL and start |
| MF-SHD-6 | met | the example uses the strategy Recreate |

## 9 State, library and runtime data

| Id | Status | Evidence |
| --- | --- | --- |
| MF-STA-1 | met | `STATE_DIR` or the older name `CONFIG_DIR` |
| MF-STA-2 | n/a | there is only operator state |
| MF-STA-3 | met | README: `bridge.json`; `bridge-token` and `talktome-api-key` are secrets |
| MF-STA-4 | met | read once at the start |
| MF-STA-5 | met | write, sync, rename (`src/config/store.cpp`) |
| MF-STA-6 | met | `bridge.json` holds ids, labels and picks only |
| MF-STA-7 | met | missing keys get defaults, unknown keys are ignored; a file that cannot be read or parsed ends the start with 78 and is not changed |
| MF-STA-8 | n/a | no library |
| MF-STA-9 | n/a | no library |
| MF-STA-10 | n/a | no uploads |
| MF-STA-11 | met | unit test "a failed save keeps the good file"; run with a full `/config` |
| MF-STA-12 | met | a port talks after a restart only when its TalkToMe trigger or a feed says so; that is configured in TalkToMe |
| MF-STA-13 | met | separate files, mode 0600 |

## 10 Configuration export and import

| Id | Status | Evidence |
| --- | --- | --- |
| MF-EXP-1 | met | the whole `bridge.json` |
| MF-EXP-2 | met | settings; the IS-05 connections and the bridge id in the document are not taken over (README, API) |
| MF-EXP-3 | met | README, API: keys left out stay, not refused while on air |
| MF-EXP-4 | met | `secrets_included: false`, no option to include them |
| MF-EXP-5 | n/a | no media files |

## 11 API and user interface

| Id | Status | Evidence |
| --- | --- | --- |
| MF-API-1 | met | README, API. Deviation: no OpenAPI document |
| MF-API-2 | met | `/api/v1/events`; a slow client is closed |
| MF-API-3 | met | the page shows only the state of the server |
| MF-API-4 | n/a | no API token is supported |
| MF-API-5 | met | `/api/v1/info`, `build_info` |

## 12 Observability

| Id | Status | Evidence |
| --- | --- | --- |
| MF-OBS-1 | met | `/metrics` on `WEB_PORT` |
| MF-OBS-2 | met | `mxl_talktome_bridge_`, checked on a running instance |
| MF-OBS-3 | met | only additions since 1.0.0 |
| MF-OBS-4 | met | labels are port ids, channels and versions |
| MF-OBS-5 | met | `build_info` |
| MF-OBS-6 | met | `timing_trusted` |
| MF-OBS-7 | n/a | no real-time scheduling |
| MF-OBS-8 | met | late ticks, missing input (`mxl_late_total`, blocks of 480 samples), lost and concealed RTP, missed grains, `video_return_grains_total`, `video_return_pictures_total` |
| MF-OBS-9 | met | counters only; no media work is done for it |
| MF-OBS-10 | met | JSON lines with a level; repeats are limited by the retry pause (1–30 s) |
| MF-OBS-11 | met | every metric of an instance without ports was checked |

## 13 Previews, 14 Widgets

| Id | Status | Evidence |
| --- | --- | --- |
| MF-PRV-1 to MF-PRV-8 | n/a | the UI shows no video and plays no audio |
| MF-WID-1 to MF-WID-12 | n/a | no widgets are offered |

## 15 Tally

| Id | Status | Evidence |
| --- | --- | --- |
| MF-TAL-1 | met | TSL 5.0 over UDP, and TCP with DLE/STX |
| MF-TAL-2 to MF-TAL-5 | n/a | not a vision mixer |
| MF-TAL-6 | met | `TSL_UDP_PORT`, `TSL_TCP_PORT`; README, `bridge.json` (mappings) |
| MF-TAL-7 | n/a | no signal is passed through from a receiver to a sender |

## 16 Resources, real time and security

| Id | Status | Evidence |
| --- | --- | --- |
| MF-SEC-1 | met | uid 1000; also run with uid 4321 |
| MF-SEC-2 | met | run with all capabilities dropped and `no-new-privileges` |
| MF-SEC-3 | met | run with a read-only root and no temporary directory |
| MF-SEC-4 | n/a | the bridge writes flows |
| MF-SEC-5 | met | no files are uploaded; a request body has a limit of 1 MiB, JSON one of 64 levels |
| MF-RES-1 | met | README, Resources |
| MF-RES-2 | met | no CPU numbers are used |
| MF-RES-3 | n/a | no memory checks |
| MF-RES-4 | gap | OpenH264 and FFmpeg detect the CPU themselves and the bridge is built without CPU-specific options, but MXL's own build default is x86-64-v3: without AVX2 the process ends at the start with an illegal instruction (exit 132). README, Build and test names it and the build argument for other CPUs |
| MF-RES-5 | met | nothing speaks against exclusive CPUs; not tested |
| MF-RES-6 | met | README, Resources |
| MF-RT-1 to MF-RT-5 | n/a | no real-time scheduling |
| MF-GPU-1 | gap | optional (README, `VIDEO_ENCODER`); the GPU memory is not measured |
| MF-GPU-2 | met | `auto` falls back to OpenH264, `/api/v1/status` shows the encoder |
| MF-GPU-3 | gap | not tested |
| MF-CLS-1 | met | needs no host network, device or capability |
| MF-CLS-2 | met | same ids after a restart |
| MF-CLS-3 | n/a | no external NMOS side |
| MF-CLS-4 | met | the channel number is the key; labels are operator state |
| MF-CLS-5 | met | the jitter buffer and the 10 ms TAI tick (`src/bridge/media.cpp`) |
| MF-CLS-6 | n/a | not a replication agent |

## 17 Image, repository and release

| Id | Status | Evidence |
| --- | --- | --- |
| MF-REL-1 | met | the workflow refuses to replace `X.Y.Z`, stops when it cannot tell whether it exists, and refuses other tag names; tried by hand, not on a tag yet; there is no moving `X.Y`, `X` or `latest` |
| MF-REL-2 | met | CHANGELOG |
| MF-REL-3 | met | `docker/Dockerfile`; `.version` comes from the release workflow |
| MF-REL-4 | met | `container.yaml` builds the image of a tag after all tests of `ci.yaml`, also in a run started by hand. This part has not run on a tag yet |
| MF-REL-5 | met | `lifecycle.sh`, `nmos_state.py` |
| MF-REL-6 | met | README, CHANGELOG, LICENSE, THIRD_PARTY_NOTICES.md, THIRD_PARTY_LICENSES.md (texts in the image), `deploy/` |
| MF-REL-7 | met | searched by hand |
| MF-REL-8 | met | CHANGELOG section, digest, MXL commit, what was tested. Not run on a tag yet |
| MF-REL-9 | met | changes for the platform are marked in the CHANGELOG |

Section 18 (MF-PLT-1 to MF-PLT-11) is about the platform and does not apply to a function.
