# FlowPool provenance

- Upstream: https://github.com/29thnight/FlowPool
- Pinned commit: `568d74f8694aa2b80e2ffa9c025619b53ccd1a04`
  (2026-09-14, "feat: take work that does not fit a range, and room for work that blocks")
- Retrieved: 2026-09-14
- License: first-party. Same author as this engine; no third-party terms apply.
- Source: upstream `include/` and `src/`, copied byte for byte. No local edits.

## What is vendored

FlowPool has no MSBuild project. It is three files, so the consuming project
compiles them directly -- the same arrangement as fastgltf. The wiring lives in
`Engine/SceneRuntime/SceneRuntime.vcxproj`.

| File | SHA-256 |
| --- | --- |
| `include/flowpool/flowpool.hpp` | `91bffb97d286e569561a1e197a5474ef37ac29ae48febef6f76a64fee91b179c` |
| `include/flowpool/runtime.hpp` | `a346753d738a351f5def30b3387e572503a8bbeacfc01f41ffca92a94aa08781` |
| `src/runtime.cpp` | `fd180bb0b7a683273e32f5d27d591eab47491b3fce758e3a4696c33e5d0f8e17` |

Verify against upstream at the pinned commit:

```
git -C <flowpool> checkout 568d74f8694a
sha256sum include/flowpool/flowpool.hpp include/flowpool/runtime.hpp src/runtime.cpp
```

## Execution backend

FlowPool runs on oneTBB, which vcpkg supplies through this repository's
`vcpkg.json`. **vcpkg resolves oneTBB 2023.1.0; upstream FlowPool verifies its
contracts against 2022.3.0.** The two are not the same build, and FlowPool's own
test suite has not been run against 2023.1.0. Treat behaviour that depends on
oneTBB internals as unverified here until it has been.

## Adoption status

**Adopted as the engine's only way to run parallel work.** Four mechanisms are
gone: the animation pass's private eight-thread pool, the shared `WorkerPool`,
a sixteen-thread `AssetLoadJob` nothing ever constructed, and every `std::async`.
`Core.ThreadPool.h`, `Core.Thread.hpp` and `WorkerPool.h` are deleted.

Two runtimes remain, both in `Engine/Utility_Framework/CpuRuntime.h`:

| | Width | Carries |
| --- | --- | --- |
| `CpuRuntime()` | logical processors | animation tick, foliage culling, AI tick |
| `IoRuntime()` | 12, `may_block` | scene loading, asset bundles, shader compilation |

The split is not a preference. oneTBB sizes its worker pool for compute, where a
thread that stops running has nothing left to give; a worker blocked on a file
read instead holds a slot nobody can steal from. Blocking work on the frame's
arena would take the frame's threads away from it.

### What is deliberately not here

Threads that run a loop for the life of the process are not parallel work and do
not belong in an arena, where each would permanently occupy a worker: the render
thread, the RHI submission thread, the sound loader, the command service, and the
console's stdin reader. The last one also needs a real thread handle, because it
cancels a blocking console read with `CancelSynchronousIo`, and it waits on its
own `std::promise` with a deadline for the same reason -- a request has no
bounded wait, and a shutdown that hangs is worse than one that gives up.

### Measured cost

Honest numbers, because adopting this was a decision and not a win:

- **Animation: 1.24x slower**, +0.31 ms per frame on a 32-animator scene, against
  the dedicated eight-thread pool it replaced. Six explanations were tested --
  worker wake-up, arena width, thread priority, the partitioner, the shape of the
  per-element body, and per-call cost -- and all six were rejected. The cause is
  not identified.
- **Foliage: about 18% faster** than the `std::async` path, on 65,536 instances.
- Everything else moved for the contract rather than for speed. `std::async`
  could not be cancelled, which meant a scene unload had no way to stop a load it
  had started; that is now `cancel()` plus `drain()`.

An empty `parallel_for` call costs 8 µs and the range machinery returns 5.5x to
7.4x on twelve threads for uniform work, so the animation gap is not the library
being slow. Records, pre-registered thresholds and raw frame samples are in the
upstream repository under `docs/n01-decision.md`, `docs/n02-contract.md` and
`docs/results/creatorengine-adoption-2026-09-14/`.
