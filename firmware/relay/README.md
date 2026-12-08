# Camera relay client

Optional remote access: a static ARMv5 client that dials a camera relay the owner runs, over TLS 1.3 with a client
certificate, and connects the relay's streams to the camera's control port (8091), RTSP (554 on the indoor camera, 8554 on
the AV100) and clip server (8092). `ak_rtsp` sees them as local connections, which is what allows the owner's server
to use the loopback-only commands (`SET ota.start`, Wi-Fi changes). There is no built-in relay: nothing starts until
the camera has an identity and an address in `/etc/config/openlsc/relay` (`ca.pem`, `cert.pem`, `key.pem`,
`address`, optional `server-name` and `time-key`). The indoor image starts it from `sbin/openlsc_relay.sh`, the AV100
image from its `main.sh`.

- `relay.c`: the client. The header comment describes the protocol and the unset-clock path (no RTC: the time is
  taken from the relay, authenticated by the pinned SHA-256 of the relay's public key).
- `relay_mbedtls_config.h`: the Mbed TLS configuration (TLS 1.3 client, P-256, nothing else).
- `build_camera_relay.sh`: builds `dist/camera-relay/camera-relay` with the pinned Zig and Mbed TLS
  (`tools/build/deps.lock`), with `firmware/common/time32_shim.c` linked in and the time64 gate run on the result.

The relay server is a separate component, not in this repository and not published yet. The header comment of
`relay.c` documents the protocol this client speaks.
