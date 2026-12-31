# Vendored LZ4 1.12.0

Source: <https://github.com/lz4/lz4/tree/v1.12.0/lib> (tag commit
`36f36d0f3e59668936da3d2b3a48e85cd1613062`), retrieved 2026-12-31.
The implementation and header are byte for byte unmodified. The
BSD-2-Clause terms are retained in [LICENSE](LICENSE) and the source headers.
These third-party files are not relicensed under the repository's CC BY license.

| File | SHA-256 of vendored bytes |
| --- | --- |
| lz4.c | 65cbd7c7c6f5a5748ddd11696e3951c5b0552bea1487d716e330b04e3f9d55cd |
| lz4.h | b91d321af29c09be42637a36eaecd84b23b29f7228ba063b88ef6bf1c1937e06 |
| LICENSE | 8b58c446121a109ccf32edc094bba3010a3d85e4ee3702950db55e4d3e87736c |

`firmware/common/src/lz4_codec.cpp` compiles this implementation with `LZ4_MEMORY_USAGE=12`.
The adapter uses `LZ4_compress_fast_extState` with caller-owned, aligned state;
no codec heap allocation is used. Raw blocks map to Parquet enum 7 (`LZ4_RAW`),
not LZ4 Frame or deprecated enum 5. Default acceleration is 1.

Vendored source is excluded from formatting and project lint diagnostics; the
adapter/writer are linted and the actual linked codec runs in ASan/UBSan tests.
Recheck upstream and update this pin/hash record deliberately before upgrades.
