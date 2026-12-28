# Adaptive Radix Trees

[![Ubuntu 26.04](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_26.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_26.yaml) [![Ubuntu 24.04](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_24.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_24.yaml) [![Ubuntu 22.04](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_22.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_22.yaml) [![macOS](https://github.com/dbgroup-nagoya-u/art/actions/workflows/mac.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/mac.yaml)

This repository contains open source implementations of an adaptive radix tree (ART) [^1] [^2] for research use. The purpose of this implementation is to reproduce an ART and measure its performance.

- [Build](#build)
    - [Prerequisites](#prerequisites)
    - [Build Options](#build-options)
    - [Build and Run Unit Tests](#build-and-run-unit-tests)
- [Usage](#usage)
    - [Linking by CMake](#linking-by-cmake)
    - [Construction](#construction)
    - [Read/Write APIs](#readwrite-apis)
    - [Inlining Payloads](#inlining-payloads)
    - [Key Order](#key-order)
- [Acknowledgments](#acknowledgments)

## Build

### Prerequisites

```bash
sudo apt update && sudo apt install -y \
  build-essential \
  cmake
```

### Build Options

#### Tuning Parameters

- `ART_USE_SIMD_IF_POSSIBLE`: Use SSE2 instructions if possible (default `ON`).
- `ART_MAX_VARLEN_KEY_SIZE`: The expected maximum size of a variable-length key (default `256`).
- `ART_MAX_VARLEN_PAYLOAD_SIZE`: The expected maximum size of a variable-length payload (default `256`).

#### Build Options for Unit Testing

Please refer to [index-fixtures](https://github.com/dbgroup-nagoya-u/index-fixtures?tab=readme-ov-file#build-options) for more build options.

- `ART_BUILD_TESTS`: Build unit tests for this library if `ON` (default `OFF`).

### Build and Run Unit Tests

```bash
cmake -S . -B build/release \
  -DCMAKE_BUILD_TYPE=Release \
  -DART_BUILD_TESTS=ON
cmake --build build/release --parallel
ctest --test-dir build/release
```

## Usage

### Linking by CMake

Add this library to your build in `CMakeLists.txt`.

```cmake
FetchContent_Declare(
    art
    GIT_REPOSITORY "https://github.com/dbgroup-nagoya-u/art.git"
    GIT_TAG "<commit_tag_you_want_to_use>"
)
FetchContent_MakeAvailable(art)

add_executable(
    <target_bin_name>
    [<source> ...]
)
target_link_libraries(
    <target_bin_name> PRIVATE
    dbgroup::art
)
```

### Construction

Use `Art::Builder` to construct an ART with non-default parameters. Parameters that are not set use their default values.

```cpp
using Art_t = ::dbgroup::index::art::Art<uint64_t, uint64_t>;

auto art = Art_t::Builder{}
               .SetGCInterval(10)
               .SetGCThreadNum(1)
               .Build();  // std::unique_ptr<Art_t>
```

- `SetGCInterval`: The interval of garbage collection in milliseconds (default: `100`).
- `SetGCThreadNum`: The number of worker threads for garbage collection (default: `1`).
- `SetGC`: A garbage collector shared with other indexes. If it is set, the ART shares it, and so the parameters of garbage collection are ignored.

### Read/Write APIs

We provide the same read/write APIs for the implemented indexes. See [here](https://github.com/dbgroup-nagoya-u/index-benchmark/wiki/Common-APIs-for-Index-Implementations) for common APIs and usage examples.

### Inlining Payloads

By default, pointers and fixed-length payloads shorter than eight bytes are embedded into nodes, and the other payloads are allocated separately. Since the most significant bit of each word distinguishes payloads from child nodes, specialize `::dbgroup::index::art::IsInlinable` to embed other payloads (e.g., `uint64_t`) only if they never set the most significant bit.

### Key Order

An ART compares keys as byte sequences (i.e., using `std::memcmp`) after converting them with `::dbgroup::index::ConvertToBinaryData`, so scans return records in the following order.

- Integers (up to 64 bits) and floating point numbers are converted into big-endian representations whose byte order follows the order of their values, including negative values. Every NaN is treated as the minimum value, and `-0.0` is treated as the same key as `+0.0`.
- Variable-length keys (e.g., strings and byte arrays) are compared in lexicographical order, so a key precedes the longer keys starting with it. Each key must have from one to `ART_MAX_VARLEN_KEY_SIZE` bytes.
- The other keys (e.g., structs and arrays) are used as binary data without conversion, so their order may differ from the order of their values (e.g., arrays with multi-byte elements on little-endian machines). If you need another order, specialize `::dbgroup::index::ConvertToBinaryData` and `::dbgroup::index::ConvertFromBinaryData` for your key type before instantiating an ART.

## Acknowledgments

This work is based on results from project JPNP16007 commissioned by the New Energy and Industrial Technology Development Organization (NEDO), and it was supported partially by KAKENHI (JP20K19804, JP21H03555, JP22H03594, and JP25K21206).

We used Claude, a generative AI model developed by Anthropic, to assist with development tasks such as debugging.

<!-- cSpell:disable -->
[^1]: [V. Leis, A. Kemper, and T. Neumann, "The adaptive radix tree: ARTful indexing for main-memory databases," In Proc. ICDE, pp.38-49, 2013.](https://doi.org/10.1109/ICDE.2013.6544812)
[^2]: [V. Leis, F. Scheibner, A. Kemper, and T. Neumann, "The ART of practical synchronization," In Proc. DaMoN, article No. 3, 2016.](https://doi.org/10.1145/2933349.2933352)
