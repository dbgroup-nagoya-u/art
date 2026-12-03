# Adaptive Radix Trees

[![Ubuntu 26.04](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_26.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_26.yaml) [![Ubuntu 24.04](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_24.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_24.yaml) [![Ubuntu 22.04](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_22.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_22.yaml) [![macOS](https://github.com/dbgroup-nagoya-u/art/actions/workflows/mac.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/mac.yaml)

This repository contains open source implementations of an adaptive radix tree (ART)[^1] for research use. The purpose of this implementation is to reproduce an ART and measure its performance.

- [Build](#build)
    - [Prerequisites](#prerequisites)
    - [Build Options](#build-options)
    - [Build and Run Unit Tests](#build-and-run-unit-tests)
- [Usage](#usage)
    - [Linking by CMake](#linking-by-cmake)
    - [Read/Write APIs](#readwrite-apis)

## Build

**Note**: this is a header only library. You can use this without pre-build.

### Prerequisites

```bash
sudo apt update && sudo apt install -y \
  build-essential \
  cmake
```

### Build Options

#### Tuning Parameters

- `ART_USE_SIMD_IF_POSSIBLE`: Use SSE2 instructions if possible (default `ON`).
- `ART_MAX_VARLEN_KEY_SIZE`: The expected maximum size of a variable-length key (default `128`).
- `ART_MAX_VARLEN_PAYLOAD_SIZE`: The expected maximum size of a variable-length payload (default `256`).

#### Build Options for Unit Testing

Please refer to [index-fixtures](https://github.com/dbgroup-nagoya-u/index-fixtures?tab=readme-ov-file#build-options) for more build options.

- `ART_BUILD_TESTS`: Build unit tests for this library if `ON` (default `OFF`).

### Build and Run Unit Tests

```bash
mkdir build && cd build
cmake .. \
  -DCMAKE_BUILD_TYPE=Release \
  -DART_BUILD_TESTS=ON
cmake --build . --parallel --config Release
ctest -C Release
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

`ArtFixLen::Builder` provides the same setters, and its `Build` returns `std::unique_ptr<ArtFixLen>`.

- `SetGCInterval`: The interval of garbage collection in milliseconds (default: `100`).
- `SetGCThreadNum`: The number of worker threads for garbage collection (default: `1`).
- `SetGC`: A garbage collector shared with other indexes. If it is set, the ART shares it, and so the parameters of garbage collection are ignored.

### Read/Write APIs

We provide the same read/write APIs for the implemented indexes. See [here](https://github.com/dbgroup-nagoya-u/index-benchmark/wiki/Common-APIs-for-Index-Implementations) for common APIs and usage examples.

- `::dbgroup::index::art::Art` provides the standard APIs, which output payloads via `PayloadBuf`.
- `::dbgroup::index::art::ArtFixLen` provides the APIs returning `std::optional`.

All the APIs except bulkload are thread-safe with optimistic lock coupling, and bulkload must not be called concurrently with other APIs. Scans guarantee consistency per node (i.e., modifications of a node after it is copied into an iterator may not be returned). Since an iterator holds a guard for epoch-based GC, a thread holding an iterator must not call the other APIs. By default, only `std::byte *` keys and payloads are treated as variable-length data; specialize `::dbgroup::index::IsVarLenData` to treat other types (e.g., `char *`) as variable-length data. By default, pointers and fixed-length payloads shorter than eight bytes are embedded into nodes, and the other payloads are allocated separately. Since the most significant bit of each word distinguishes payloads from child nodes, specialize `::dbgroup::index::art::IsInlinable` to embed other payloads (e.g., `uint64_t`) only if they never set the most significant bit.

[^1]: [V. Leis, A. Kemper, and T. Neumann, "The adaptive radix tree: ARTful indexing for main-memory databases," In Proc. ICDE, pp.38-49, 2013.](https://db.in.tum.de/~leis/papers/ART.pdf)
