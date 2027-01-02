# Third-party notices

Everything the image ships, with version, licence and source, is in `THIRD_PARTY_LICENSES.md`.
`docker/licenses.sh` writes that list while the image is built; each image has its own in
`/usr/share/doc/mxl-talktome-bridge/` and the licence texts in `/usr/share/doc/`. The copy in this
repository is from one build; renew it with

```bash
docker run --rm --entrypoint cat <image> /usr/share/doc/mxl-talktome-bridge/THIRD_PARTY_LICENSES.md > THIRD_PARTY_LICENSES.md
```

## Linked libraries

| Component | Licence | Use |
| --- | --- | --- |
| MXL (dmf-mxl/mxl) | Apache-2.0 | Shared-memory media flows |
| nmos-cpp (sony/nmos-cpp) | Apache-2.0 | NMOS IS-04/IS-05 node |
| WebSocket++ 0.8.2 (Debian `libwebsocketpp-dev`) | BSD-3-Clause | WebSocket server in nmos-cpp. The image is built with a changed header: two lines swapped in `transport/asio/endpoint.hpp`, see `docker/Dockerfile` |
| libopus | BSD-3-Clause | Opus encode and decode |
| libcurl | curl (MIT-style) | HTTP client for TalkToMe's Bridge API |
| FFmpeg n7.1.5 (libavcodec, libavutil, libswscale) | LGPL-2.1-or-later (built without `--enable-gpl`; source: github.com/FFmpeg/FFmpeg, tag `n7.1.5`, configure line in `docker/Dockerfile`) | Feed video and feed video return: scaling, the H.264 encoders and FFmpeg's own VP8 and H.264 decoders, shared libraries in the image |
| OpenH264 (Debian `libopenh264-7`) | BSD-2-Clause | Feed video H.264 encoder on the CPU |
| nv-codec-headers (FFmpeg/nv-codec-headers) | MIT | Build-time headers for NVENC; the NVIDIA driver library is loaded at run time and not shipped |
| picojson (third_party/picojson) | BSD-2-Clause | JSON |
| doctest (third_party/doctest) | MIT | Unit tests |

## Design references

- **TalkToMe** (`thepoison606/talktome`, Apache-2.0): the Bridge API, its payloads and its
  behaviour were taken from the server code. No TalkToMe code is copied into this repository.
- **baresipui** (`andyweiss/baresipui`, BSD-3-Clause): its TalkToMe bridge is the model for this
  bridge's robustness (re-announce, session re-creation, event-stream reconnect with polling
  fallback and reconcile, confirmed talk-on with rollback, comedia probes). Design only; no code is
  copied.
