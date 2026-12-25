# Linux toolchain for people on macOS or Windows. Works on x86-64 and arm64.
#   docker build -t latencyengine .
#   docker run --rm latencyengine            # run the tests
#   docker run --rm -it latencyengine bash   # look around, rebuild, benchmark
FROM ubuntu:24.04
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        ca-certificates clang cmake g++ gdb git libclang-rt-18-dev libgtest-dev ninja-build \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY . .
# Not tuned for this exact CPU, so the image also runs on other machines.
RUN cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DLE_NATIVE=OFF \
    && cmake --build build
CMD ["ctest", "--test-dir", "build", "--output-on-failure"]
