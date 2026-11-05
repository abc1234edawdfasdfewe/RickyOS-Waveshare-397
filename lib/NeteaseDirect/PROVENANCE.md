Protocol sources from PhoenixZHC/FoloToy-wyy-musicplayer at f369b3b5f46fa325bca5c81952bd547bb68aec23, gated for the Waveshare experiment. Upstream notice retained. Original networking uses ESP-IDF verified certificate bundle. No account credentials bundled.

Local integration changes: target capability guard; cooperative cancellation callback; session/connection/cache RAM cleanup on activity exit. Transport and crypto follow upstream. Activities use RickyOS HAL storage, mapped buttons, system renderer and existing MP3 decoder. No LVGL or upstream whole firmware imported.

1.1.12 adds a USB logging callback for API path/result/HTTP status/TLS codes only. No response body, QR token, Cookie or account identity is logged.

1.1.13: worker-scoped linker wrapper for esp_mbedtls_mem_calloc. Requests >=1 KiB prefer PSRAM, falling back to the original SDK allocator. Other tasks and certificate verification are unchanged. esp_mbedtls_mem_free remains the SDK heap_caps_free implementation, verified against the installed archive; final ELF allocator pointer routing is audited.

## Available upstream license notice

`LICENSE.upstream` preserves the MIT notice from `firmware/ai-passport/LICENSE` at the pinned source commit. The copied `firmware/components/netease_direct_client/` directory has no separate license file. This records the available upstream notice and its exact location, rather than asserting an independent component-wide license grant.
