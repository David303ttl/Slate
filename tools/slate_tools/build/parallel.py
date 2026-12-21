# SPDX-FileCopyrightText: 2026 Pawel Marczak
# SPDX-License-Identifier: GPL-3.0-only
"""One process pool per task. Workers run nested work inline and share the host build lock."""

from concurrent.futures import ProcessPoolExecutor, wait
import multiprocessing
import os

from slate_tools.build import host

WORKERS = max(1, (os.cpu_count() or 2) - 1)
_pool = None
_worker = False


def _start_worker(lock):
    global _worker
    _worker = True
    host.adopt(lock)


def submit(function, *arguments):
    global _pool
    if _pool is None:
        host.configure()
        lock = multiprocessing.get_context("spawn").Lock()
        host.use_lock(lock)
        _pool = ProcessPoolExecutor(WORKERS, multiprocessing.get_context("spawn"), _start_worker, (lock,))
    return _pool.submit(function, *arguments)


def map_ordered(function, tasks):
    """Results in task order. A single task or a worker caller runs inline."""
    tasks = list(tasks)
    if _worker or len(tasks) < 2:
        return [function(task) for task in tasks]
    futures = [submit(function, task) for task in tasks]
    try:
        return [future.result() for future in futures]
    except BaseException:
        # Callers clean up shared files once no task can still use them.
        for future in futures:
            future.cancel()
        wait(futures)
        raise


def cancel():
    """Drop queued work after a failure."""
    global _pool
    if _pool is not None:
        _pool.shutdown(wait=False, cancel_futures=True)
        _pool = None
