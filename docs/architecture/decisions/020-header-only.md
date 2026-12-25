# 020: The library is header-only

## Problem

C++ compiles each `.cpp` file alone. A function that lives in another `.cpp` normally cannot be inlined (copied into the caller). For functions of a few instructions, inlining matters a lot.

## Options

| Option | Good | Bad |
|---|---|---|
| `.hpp` + `.cpp` files | Fast rebuilds, clean interfaces | No inlining across files |
| `.hpp` + `.cpp` with link-time optimisation | Inlining is possible again | Slow links; you depend on the optimiser's choice; templates still need headers |
| One big `.cpp` that includes all | Full view for the compiler | Any change rebuilds everything |
| **Header-only** | Compiler sees everything; nothing to link | Each program compiles the code again |

## Choice

Everything is under `include/le/`. In [CMakeLists.txt](../../../engine/CMakeLists.txt), `le` is an `INTERFACE` library: it has no compiled file of its own, only an include path and flags. Every `.cpp` in `apps/`, `bench/` and `labs/` becomes one program with the same name. The tests are joined into one program, `le_tests`.

Hot functions are marked `LE_INLINE`, which forces inlining. Rare paths are marked `LE_COLD`, which keeps them out of the way, so the hot code stays small and close together in the instruction cache.

## Why

The hot paths are templates already ([012](012-static-dispatch.md)), and those must be in headers. The project is small, so building it again is quick. Users add one include folder and are done.

## What it costs us

- Changing a basic header rebuilds every program.
- Private details are visible to anyone who includes the file.
- Non-template functions must be `inline`, or the linker reports duplicates.
- Forced inlining can make code bigger and slower if overused.
- `-march=native` is on by default. A program built here may not start on an older CPU. Use `-DLE_NATIVE=OFF` for builds you want to move.

## When it would be the wrong choice

In a large code base with many developers, build time wins. If you ship a library in binary form, you need a stable interface and compiled files.

## How to check it

Move one hot function to a `.cpp`, rebuild, and compare the benchmark. Then try again with link-time optimisation on.
