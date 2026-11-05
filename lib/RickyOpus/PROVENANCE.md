# Xiph Opus

Source: https://github.com/xiph/opus/tree/v1.5.2
Commit: ddbe48383984d56acd9e1ab6a090c54ca6b735a6

Only portable fixed-point CELT/SILK and single-stream Opus sources are selected. No model weights, DRED, multistream, floating-point encoder, SIMD, ESP-SR or ADF. Original source/header files are unmodified. The single foreground voice worker owns the non-threadsafe pseudostack; it preallocates the upstream 120,000-byte scratch in PSRAM before entering any codec call and releases it on exit. Decoder output is fixed to 16 kHz mono.
