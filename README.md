# Adaptive Radix Tree

[![Ubuntu 26.04](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_26.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_26.yaml) [![Ubuntu 24.04](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_24.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_24.yaml) [![Ubuntu 22.04](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_22.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/ubuntu_22.yaml) [![macOS](https://github.com/dbgroup-nagoya-u/art/actions/workflows/mac.yaml/badge.svg?branch=main)](https://github.com/dbgroup-nagoya-u/art/actions/workflows/mac.yaml)

This repository contains open source implementations of an adaptive radix tree (ART)[^1] for research use. The purpose of this implementation is to reproduce an ART and measure its performance.

## Build

**Note**: this is a header only library. You can use this without pre-build.

### Prerequisites

```bash
sudo apt update && sudo apt install -y build-essential cmake
```

### Build Options

#### Tuning Parameters

- `ART_USE_SIMD_IF_POSSIBLE`: Use SSE2 instructions if possible (default `ON`).
- `ART_MAX_VARLEN_DATA_SIZE`: The expected maximum size of a variable-length data (default `128`).

#### Build Options for Unit Testing

- `ART_BUILD_TESTS`: Building unit tests for this library if `ON` (default `OFF`).
- `ART_TEST_BUILD_MULTI_THREAD_TESTS`: Building multi-threading tests if `ON` (default `ON`).
- `ART_TEST_THREAD_NUM`: The maximum number of threads to perform unit tests (default `8`).
- `ART_TEST_RANDOM_SEED`: A fixed seed value to reproduce unit tests (default `0`).
- `ART_TEST_EXEC_NUM`: The number of executions per a thread (default `1E5`).
- `ART_TEST_OVERRIDE_MIMALLOC`: Override entire memory allocation with mimalloc (default `OFF`).
    - NOTE: we use `find_package(mimalloc 1.7 REQUIRED)` to link mimalloc.

### Build and Run Unit Tests

```bash
mkdir build && cd build
cmake -DCMAKE_BUILD_TYPE=Release -DART_BUILD_TESTS=ON ..
make -j
ctest -C Release
```

## Usage

### Linking by CMake

1. Download the files in any way you prefer (e.g., `git submodule`).

    ```bash
    cd <your_project_workspace>
    mkdir external
    git submodule add https://github.com/dbgroup-nagoya-u/art.git external/art
    ```

1. Add this library to your build in `CMakeLists.txt`.

    ```cmake
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/external/art")

    add_executable(
      <target_bin_name>
      [<source> ...]
    )
    target_link_libraries(
      <target_bin_name> PRIVATE
      art::art
    )
    ```

### Read/Write APIs

We provide the same read/write APIs for the reproduced indexes. See [here](https://github.com/dbgroup-nagoya-u/index-benchmark/wiki/Common-APIs-for-Index-Implementations) for common APIs and usage examples.

[^1]: [V. Leis, A. Kemper, and T. Neumann, "The adaptive radix tree: ARTful indexing for main-memory databases," In Proc. ICDE, pp.38-49, 2013.](https://db.in.tum.de/~leis/papers/ART.pdf)
