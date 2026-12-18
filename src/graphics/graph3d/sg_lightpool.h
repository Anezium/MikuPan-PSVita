#pragma once

/// Off-core execution for the SG light prepass.
///
/// SgResetPreRender() re-bakes every vertex colour of a model when the
/// palette flips between colour and monochrome, and ScenePrerender() and
/// SceneScenePrerender() do that for every visible model in one game tick.
/// The per-vertex colour arithmetic of one mesh depends only on that mesh's
/// packets and on a small snapshot of the current material lighting, so the
/// meshes of one prepass can be shaded on the Vita's other two cores while
/// the main thread keeps walking primitive chains.
///
/// Protocol: one producer, N consumers, no lock inside an item. The producer
/// fills the caller-owned item array slot by slot and publishes each slot as
/// it becomes complete; worker w handles the indices congruent to w modulo N.
/// A slot is written by exactly one worker and always in full before it is
/// published, so no two threads touch the same bytes and no ordering between
/// slots is observable. Close() is the only place the producer can block.
///
/// When no worker thread could be started the same API runs every item in
/// order on the caller's thread, which is bit-identical and keeps a single
/// code path in the shading code.

namespace MikuPanLightPool
{
/// Two worker threads: the Vita has three user cores and one is the main
/// thread for the whole frame.
constexpr int kMaxWorkers = 2;

/// Called as run(ctx, worker, index) for an index published by the caller.
/// `worker` is 0..Workers()-1, and 0 when Close() runs the item in order.
using RunFn = void (*)(void *ctx, int worker, int index);

/// Start `workers` threads (0..2 on Vita). Idempotent. Returns the number of
/// worker threads now available, which may be lower than requested when a
/// thread could not be created.
int Start(int workers);

/// Join every worker. Safe to call when Start() was never called and safe to
/// call twice; Start() after Stop() creates the threads again.
void Stop();

/// Number of live worker threads. 0 means Close() runs items in order.
int Workers();

/// Begin a batch that can hold up to `capacity` items. `fn` and `ctx` are
/// reused for every item of the batch.
void Open(RunFn fn, void *ctx, int capacity);

/// Reserve the next slot of the open batch, or -1 when it is full. The caller
/// must fill that slot before Publish().
int Alloc();

/// Make slot `index` visible to the workers. Slots must be published in the
/// order Alloc() returned them.
void Publish(int index);

/// No more items. Blocks until every published slot has been handled and
/// returns the number of items in the batch. With no workers this runs the
/// items in order before returning.
int Close();

/// True when Close() may hand items to other threads. The shading code uses
/// this to keep the sub-microsecond path in line when the pool is idle.
bool Offcore();
} // namespace MikuPanLightPool
