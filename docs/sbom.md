# Software Bill of Materials (SBOM)

Thetis26 third-party dependency inventory. All dependencies are vendored in `third_party/` — no external package managers (vcpkg, conan, etc.).

## Runtime Dependencies

| Library | Version | License | Type | Used In |
|---------|---------|---------|------|---------|
| Monocypher | 4.0.2 | BSD-2-Clause / CC0 | Static lib | Ed25519 signatures, AEAD encryption |
| PQClean (common) | latest | CC0 (Public Domain) | Static lib | SHA-3, SHAKE (FIPS 202) |
| PQClean (ML-KEM-768) | latest | CC0 | Static lib | Post-quantum key encapsulation (FIPS 203) |
| PQClean (ML-DSA-65) | latest | CC0 | Static lib | Post-quantum digital signatures (FIPS 204) |
| mbedTLS | 3.6.3 LTS | Apache-2.0 / GPL-2.0+ | Static lib | TLS, WebSocket, certificates |
| yyjson | 0.10.0 | MIT | Static lib | JSON parsing (CEX connectors) |
| stb_image | 2.30 | Public Domain | Header-only | JPEG decode for motion detection |
| NCNN | 20260113 | BSD-3-Clause (Tencent) | Pre-built static (ARM64) | Neural network inference (Android only) |

## Test/Build Dependencies

| Library | Version | License | Type | Used In |
|---------|---------|---------|------|---------|
| doctest | 2.4.11 | MIT | Header-only | All unit tests |
| ccache | (system) | GPL-3.0 | Build tool | Build acceleration (optional) |

## Optional System Dependencies

| Library | Platform | Used For |
|---------|----------|----------|
| liburing | Linux 5.1+ | io_uring async I/O (optional) |
| pthreads | All | Threading (required) |
| Valgrind | Linux | TIMECOP constant-time verification |

## Formal Verification Tools (CI only — 52 models)

| Tool | Version | Models | Used For |
|------|---------|--------|----------|
| TLA+ TLC | 1.8.0 | 16 | Algorithm specs, STM opacity, networking FSMs |
| CBMC | 6.5.0 | 12 | Buffer bounds (crypto, protocol, TLS, WebSocket) |
| GenMC | 0.16.1 | 12 | C11 memory model (hashmaps, EBR, STM ordering) |
| SPIN | 6.5.2 | 8 | LTL liveness (wait-freedom, TLS handshake, reconnect) |
| Nidhugg | 0.3.1 | 4 | SC/TSO memory ordering |

## AI/ML Model Assets (Android)

| Model | Source | License | Format |
|-------|--------|---------|--------|
| PP-OCRv3 det (DBNet) | PaddleOCR | Apache-2.0 | NCNN (.param/.bin) |
| PP-OCRv3 rec (CRNN) — Chinese | PaddleOCR | Apache-2.0 | NCNN (.param/.bin) |
| PP-OCRv3 rec (CRNN) — Korean | PaddleOCR | Apache-2.0 | NCNN (.param/.bin) |
| ppocr_keys_v1.txt | PaddleOCR | Apache-2.0 | Text (6623 chars) |
| korean_PP-OCRv3_keys.txt | PaddleOCR | Apache-2.0 | Text (Korean charset) |

## License Summary

All dependencies use permissive open-source licenses. No GPL restrictions apply (mbedTLS Apache-2.0 license can be chosen). No proprietary dependencies.

## Inclusion Method

All vendored in `third_party/`. No git submodules, no FetchContent, no external downloads at build time.
