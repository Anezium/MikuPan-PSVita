#pragma once

/// Off-core execution for one short skinning or cloth task per frame.
///
/// One producer thread owns Submit(), Wait() and Shutdown(). Submitting a new
/// task is valid only after the previous task has completed; Wait() normally
/// costs no kernel call because rendering gives the worker enough time
/// to finish first. When no worker can be started the API reports inactive and
/// the caller keeps its existing in-line path.

namespace MikuPanSkinPool
{
using TaskFn = void (*)(void *ctx);

/// Lazily start the persistent worker. Idempotent; false means unavailable.
bool Start();

/// True after Start() created its worker and before Shutdown() joins it.
bool IsActive();

/// Run fn(ctx) on the worker. Returns false when the pool is inactive, fn is
/// null, or the previous task is still busy.
bool Submit(TaskFn fn, void *ctx);

/// Wait until the submitted task, if any, has completed and the worker is
/// ready for another Submit(). Safe when idle.
void Wait();

/// Finish any outstanding task, join the worker and release its resources.
/// Safe when inactive or already shut down; Start() may be called again.
void Shutdown();
} // namespace MikuPanSkinPool
