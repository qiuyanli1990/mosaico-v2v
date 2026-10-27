# Dependency provenance

Dependencies are fetched by `scripts/bootstrap.py` into ignored directories.

| Dependency | Commit |
| --- | --- |
| coin0/esp-webrtc-solution, dev/agora-demo | b57d626c9a885c75a216a5b2deccc6bc2fe2e045 |
| esp-mosaico/esp-mosaico-bsp | a7a93d290be28d18fbfd32361c90aa20b0cd1c67 |
| espressif/esp-idf, Mosaico pinned SDK | 7b9cc1ac79f865983f59bb8ff3ff43eb74ff1dbe |

`main/agora_auth.c`, `main/agora_auth.h`, `main/agora_signaling.c`, and
`main/agora_signaling.h` derive from the specified Agora demo. The authorization
adapter preserves the gateway's `stringuid` parameter and uses String UID
`12345`. V2V receives the same identifier in `remote_rtc_uids` with
`properties.enable_string_uid=true`.
See the upstream repository's license. WebRTC, rendering, BSP and managed
components retain their respective upstream licenses.

One integration patch changes av_render's esp_codec_dev requirement from
`^2.0.0-beta1` to `~1.6`, matching the BSP and capture package. The used I2S render
API is available in that series. The patch is explicit and reproducible in the
bootstrap script; no unrelated workspace dependency is modified.

`main/CMakeLists.txt` also namespaces the UAC component's four lifecycle callbacks
with private compiler definitions. Application callbacks call these original
handlers before updating session/USB state, retaining UAC's stream reset logic
without editing the managed component.

