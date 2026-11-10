# XiaoZhi foreground client

Protocol references are the official `78/xiaozhi-esp32` sources, not an unofficial proxy:

- Version tag `v2.5.2`, advertised commit `49b4380b3faa0ceadd28a3e78aaf0f311c46c57e`.
- Also inspected current main `a78ca19d5bc9a12ee0853b9f509530276d36aa03`.
- [v2.5.2 OTA](https://github.com/78/xiaozhi-esp32/blob/v2.5.2/main/ota.cc): lines 59–74 set Activation-Version/Device-Id/Client-Id; 125–144 parse binding code/challenge; 431–434 return `{}` for activation v1 without a hardware serial/HMAC; 464–499 POST to `ota/activate`, treating HTTP 202 as pending and 200 as activated.
- [v2.5.2 board config](https://github.com/78/xiaozhi-esp32/blob/v2.5.2/main/boards/waveshare/esp32-s3-epaper-3.97/config.json): manufacturer `waveshare`, type `esp32-s3-epaper-3.97`. CMake lines 895–921 read that type and lines 1138–1142 default BOARD_NAME to it. The board source's `waveshare_epaper_3_97` is its log TAG, not the OTA type.
- [WebSocket protocol](https://github.com/78/xiaozhi-esp32/blob/v2.5.2/main/protocols/websocket_protocol.cc): authenticated upgrade headers, hello, Opus framing versions 1/2/3.
- [MQTT/UDP protocol](https://github.com/78/xiaozhi-esp32/blob/v2.5.2/main/protocols/mqtt_protocol.cc): TLS MQTT hello v3, 16-byte network-order audio header, AES-128-CTR UDP, monotonically increasing receive sequence.

The user-supplied original board firmware `v2.5.2_waveshare-esp32-s3-epaper-3.97.zip` was only inspected by the parent task. Its application contains `esp32-s3-epaper-3.97` as the standalone board identity, as well as its User-Agent prefix. Its merged image has an incompatible partition layout and is never installed or downloaded by this client.

## Implemented boundary

Only the device's foreground XiaoZhi Activity invokes this client. The setup page guides the user to `xiaozhi.me` for device binding and character and voice settings. An official activation code or challenge blocks voice until the service clears it. After binding, Confirm checks the status again. It uses activation v1 with the actual station MAC and a stable namespaced client UUID derived from that MAC. No account password is collected. Session credentials are held in memory, are not logged or saved to SD, and are cleared on close.

The official OTA response selects the session transport: use WSS when provided, otherwise TLS MQTT plus AES-CTR UDP. Only authenticated official DNS names are accepted for TLS session endpoints. The UDP address/key is accepted only through the authenticated MQTT hello; numeric UDP endpoints are allowed. Audio is fixed to 16 kHz mono PCM16 at the HAL boundary. Input is encoded in 60 ms frames; Opus internally resamples server 24/48 kHz output to the 16 kHz decoder rate. Maximum Opus packet is 1,275 bytes, JSON/frame payload 4,096 bytes, JSON nesting eight, transient JSON allocation 24 KiB. Old/duplicate or malformed UDP packets are dropped. The TLS client verifies the certificate chain and hostname; redirects and insecure fallback are not supported.

The protocol does not advertise MCP, wake words, background recording, device control or an OTA firmware updater. In particular, the OTA response's firmware URL and force-update fields are ignored, preserving the RickyOS OS and partition contract.

## Memory and execution

The owning Activity serializes the client on one cancellable foreground worker. It passes only bounded snapshots to its render thread. TLS I/O has bounded windows and cancellation checks. Opus uses the unmodified upstream fixed-point codec and a single preallocated 120,000-byte PSRAM pseudostack plus 64 guard bytes, released together with fallible encoder/decoder state on exit. The pseudostack only replaces upstream ALLOC arrays; SILK fixed local structures still consume real task stack. In 1.1.9-dev the foreground worker reserves 32 KiB of internal stack: the 1.1.8 Xtensa ELF's worker → Opus → SILK path already totals at least 17,072 bytes before deeper callees. Periodic encoded-frame and exit logs retain the actual stack low-water mark. The codec owner flag rejects a second concurrent instance.

The input ADC/RX is enabled only during manual Listening by the Activity/HAL. Client::sendPcm also rejects PCM outside Listening. A long Confirm press opens a fresh audio channel. Lifting the key disables input and sends the final padded Opus frame before listen/stop. The client waits for speech, drains the MQTT UDP audio tail after tts.stop or goodbye, then closes the audio channel. The MQTT control connection can serve subsequent turns.

## Trust review (2026-11-04)

- DigiCert Global Root G2, SHA-256 `cb3ccbb76031e5e0138f8dd39a23f9de47ffc35e43c1144cea27d46a5ab1cb5f`.
- USERTrust RSA Certification Authority, SHA-256 `e793c9b02fd8aa13e21c31228accb08119643b749c898964b1746d46c3d4cbd2`.
- A normal system-verified TLS connection to `api.tenclass.net:443` and `mqtt.tenclass.net:8883` passed. This verifies the public server chain/hostname, not an ESP32 session or account activation.
- The old `mqtt.xiaozhi.me:8883` alias currently fails hostname verification. The implementation does not bypass that failure or silently substitute a different broker.

### Cross-signed chain compatibility (1.1.8-dev)

The 1.1.7 device returned `ASN_NO_SIGNER_E (-188)` in both automatic and TLS 1.2 handshakes. The current `api.tenclass.net` / `mqtt.tenclass.net` chain contains RapidSSL TLS RSA CA G1 followed by a DigiCert Global Root G2 certificate cross-signed by DigiCert Global Root CA. The firmware trusts the self-signed G2 root. wolfSSL 5.7.2 defaults to validating every certificate the peer sends, so its top-down pass rejects the extra cross-signed certificate before reaching the valid path to the locally trusted G2.

Only the Waveshare product environment enables `WOLFSSL_ALT_CERT_CHAINS`. The [upstream implementation](https://github.com/wolfSSL/wolfssl/blob/v5.7.2-stable/src/internal.c) documents this behavior near the top of the file and handles the alternate path in `ProcessPeerCerts`: unanchored CA certificates are not added to the trust store, and the leaf must still validate to a trusted issuer. The existing hostname and date checks remain enabled. No legacy root or insecure callback is added.

A native build of the exact Arduino-wolfSSL 5.7.2 sources reproduced `-188` against the official API and the actual MQTT port 8883 without this flag. With it, both endpoints succeeded in automatic and TLS 1.2 modes using the unchanged G2/USERTrust bundle. Negative controls still reject a wrong hostname (`-322`) and an unrelated USERTrust-only root bundle (`-188`). Sixteen recorded cases also include the MQTT hostname on port 443. Native verification is separate from the ESP32 account/voice acceptance.

## Repeatable host checks

```sh
cmake -S test/xiaozhi -B build/xiaozhi-host -G Ninja
cmake --build build/xiaozhi-host
ctest --test-dir build/xiaozhi-host --output-on-failure
```

The tests exercise the actual fixed-point Opus library for 180 round-trip frames at 16/24/48 kHz, 20/60/120 ms, decode to 16 kHz, and 256 malformed packets with intact scratch canaries. Portable production helpers test activation-v1 payload/status, correct board identity/body bounds, official-host boundaries, hex keys, UDP lengths/byte order and replay rejection.

Account binding, MQTT/WSS interoperability on the device, microphone gain, speaker output, interrupted Wi-Fi and long-running conversations still require a device with an activated official account. Compilation and these host tests do not claim that a live conversation succeeded.
