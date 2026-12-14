#include <stdbool.h>
#include <vips/vips.h>

#include "async.h"
#include "cleanup.h"
#include "utils.h"

/*
 * A streaming save waits while its reader is slow. On a dirty scheduler that
 * wait can deadlock, since the reader may need a dirty scheduler too (file
 * writes do). So the save runs on a thread, and the caller waits for a
 * message.
 *
 * Each job runs on a worker thread and needs a slot to run. New jobs queue in
 * `pending` until a slot is free. A job gives up its slot while it waits on
 * its reader, so slow readers never keep other jobs from running, and gets a
 * slot back before any pending job.
 *
 * Idle worker threads are cached up to max_idle_threads (with an idle timeout)
 * to avoid per-stream OS thread creation/join overhead. When no idle worker is
 * available (e.g. existing threads are parked in vix_async_wait), a new worker
 * thread is spawned elastically so stalled readers never block other streams.
 */

#define MAX_ARGC 3

// the default number of dirty IO schedulers, which saves ran on before
#define DEFAULT_MAX_RUNNING_JOBS 10
#define MAX_RUNNING_JOBS_LIMIT 1024
#define DEFAULT_IDLE_TIMEOUT_MS 5000
#define MAX_IDLE_TIMEOUT_MS 86400000

typedef struct {
  ErlNifEnv *env;
  ErlNifPid caller;
  ERL_NIF_TERM reply_ref;

  VixNif nif;
  int argc;
  ERL_NIF_TERM argv[MAX_ARGC];
} Job;

typedef struct {
  Job *initial_job;
  GThread *thread;
} Worker;

static GMutex lock;
static GCond slot_free;
static GCond worker_wake;
static GCond no_workers;
static GQueue pending = G_QUEUE_INIT;
static GQueue ready_jobs = G_QUEUE_INIT;
static int max_running_jobs = DEFAULT_MAX_RUNNING_JOBS;
static int max_idle_threads = DEFAULT_MAX_RUNNING_JOBS;
static gint64 idle_timeout_us = (gint64)DEFAULT_IDLE_TIMEOUT_MS * 1000;
static int slots = DEFAULT_MAX_RUNNING_JOBS;
static int resuming;     // jobs that want their slot back
static int jobs;         // pending or running
static int worker_count; // live worker threads (running or idle)
static int idle_workers; // worker threads waiting on worker_wake
static bool stopping;

static ERL_NIF_TERM ATOM_VIX_RAISE;

static gpointer worker_main(gpointer data);

static Worker *new_worker(Job *initial_job) {
  Worker *worker = g_atomic_rc_box_new0(Worker);
  worker->initial_job = initial_job;
  return worker;
}

static Worker *worker_ref(Worker *worker) {
  return g_atomic_rc_box_acquire(worker);
}

// A worker can exit before vips_g_thread_new returns. The creator's reference
// prevents a premature join until worker->thread is ready.
static void worker_clear(gpointer data) {
  Worker *worker = data;

  if (worker->thread)
    vix_cleanup_thread(worker->thread);

  g_mutex_lock(&lock);
  if (--worker_count == 0 && jobs == 0)
    g_cond_broadcast(&no_workers);
  g_mutex_unlock(&lock);
}

static void worker_unref(Worker *worker) {
  g_atomic_rc_box_release_full(worker, worker_clear);
}

/* Call with the lock held */
static G_GNUC_WARN_UNUSED_RESULT Job *take_pending_job(void) {
  if (slots > resuming && !g_queue_is_empty(&pending)) {
    slots--;
    return g_queue_pop_head(&pending);
  }
  return NULL;
}

static void send_and_free_job(ErlNifEnv *caller_env, Job *job,
                              ERL_NIF_TERM result) {
  enif_send(caller_env, &job->caller, job->env,
            enif_make_tuple2(job->env, job->reply_ref, result));
  enif_free_env(job->env);
  g_free(job);
}

/* Call with `lock` held; releases `lock` before returning.
 * `caller_env` is the NIF env on a scheduler thread, NULL on our threads. */
static void dispatch_locked(ErlNifEnv *caller_env, Job *job) {
  while (job) {
    if (idle_workers > (int)g_queue_get_length(&ready_jobs)) {
      g_queue_push_tail(&ready_jobs, job);
      g_cond_signal(&worker_wake);
      g_mutex_unlock(&lock);
      return;
    }

    worker_count++;
    g_mutex_unlock(&lock);

    Worker *worker = new_worker(job);
    worker->thread = vips_g_thread_new("vix", worker_main, worker_ref(worker));
    if (worker->thread) {
      worker_unref(worker);
      return;
    }

    vips_error_clear();
    // No worker started, so release its reference as well as the creator's.
    worker_unref(worker);
    worker_unref(worker);

    send_and_free_job(caller_env, job,
                      make_error(job->env, "Failed to start a thread"));

    g_mutex_lock(&lock);
    jobs--;
    slots++;
    g_cond_signal(&slot_free);
    if (jobs == 0 && worker_count == 0)
      g_cond_broadcast(&no_workers);
    job = take_pending_job();
  }

  g_mutex_unlock(&lock);
}

static void release_slot(ErlNifEnv *caller_env) {
  Job *job;

  g_mutex_lock(&lock);
  slots++;
  g_cond_signal(&slot_free);
  job = take_pending_job();
  if (job) {
    dispatch_locked(caller_env, job);
    return;
  }
  g_mutex_unlock(&lock);
}

static void acquire_slot(void) {
  g_mutex_lock(&lock);
  resuming++;
  while (slots == 0)
    g_cond_wait(&slot_free, &lock);
  slots--;
  resuming--;
  g_mutex_unlock(&lock);
}

void vix_async_wait(GCond *cond, GMutex *mutex) {
  release_slot(NULL);
  g_cond_wait(cond, mutex);

  // do not hold the caller's lock while waiting for a slot
  g_mutex_unlock(mutex);
  acquire_slot();
  g_mutex_lock(mutex);
}

static gpointer worker_main(gpointer data) {
  Worker *worker = data;
  Job *job = worker->initial_job;

  for (;;) {
    ERL_NIF_TERM result, reason;

    result = job->nif(job->env, job->argc, job->argv);
    if (enif_has_pending_exception(job->env, &reason))
      result = enif_make_tuple2(job->env, ATOM_VIX_RAISE, reason);
    vips_error_clear();

    send_and_free_job(NULL, job, result);

    g_mutex_lock(&lock);
    jobs--;
    slots++;
    g_cond_signal(&slot_free);

    // Take a pending job directly (using the slot we just freed) if eligible
    job = take_pending_job();
    if (job) {
      g_mutex_unlock(&lock);
      continue;
    }

    // Or pick up a ready job already assigned a slot
    if (!g_queue_is_empty(&ready_jobs)) {
      job = g_queue_pop_head(&ready_jobs);
      g_mutex_unlock(&lock);
      continue;
    }

    if (stopping || idle_timeout_us == 0 || idle_workers >= max_idle_threads) {
      g_mutex_unlock(&lock);
      break;
    }

    idle_workers++;
    gint64 end_time = g_get_monotonic_time() + idle_timeout_us;
    job = NULL;
    while (!stopping) {
      if (!g_queue_is_empty(&ready_jobs)) {
        job = g_queue_pop_head(&ready_jobs);
        break;
      }
      if (!g_cond_wait_until(&worker_wake, &lock, end_time)) {
        if (!g_queue_is_empty(&ready_jobs))
          job = g_queue_pop_head(&ready_jobs);
        break;
      }
    }
    if (!job && !g_queue_is_empty(&ready_jobs))
      job = g_queue_pop_head(&ready_jobs);
    idle_workers--;
    g_mutex_unlock(&lock);

    if (!job)
      break;
  }

  worker_unref(worker);
  return NULL;
}

static Job *new_job(ErlNifEnv *env, VixNif nif, int argc,
                    const ERL_NIF_TERM argv[]) {
  Job *job = g_new(Job, 1);

  job->env = enif_alloc_env();
  job->nif = nif;
  job->reply_ref = enif_make_copy(job->env, argv[0]);
  job->argc = argc - 1;
  for (int i = 0; i < job->argc; i++)
    job->argv[i] = enif_make_copy(job->env, argv[i + 1]);
  enif_self(env, &job->caller);
  return job;
}

ERL_NIF_TERM vix_async(ErlNifEnv *env, VixNif nif, int argc,
                       const ERL_NIF_TERM argv[]) {
  Job *job;

  if (argc < 1 || argc > MAX_ARGC + 1)
    return enif_make_badarg(env);

  job = new_job(env, nif, argc, argv);

  g_mutex_lock(&lock);
  jobs++;
  g_queue_push_tail(&pending, job);
  job = take_pending_job();
  if (job) {
    dispatch_locked(env, job);
    return ATOM_OK;
  }
  g_mutex_unlock(&lock);

  return ATOM_OK;
}

// Keep cleanup running until every worker's join has been queued.
void vix_async_stop(void) {
  g_mutex_lock(&lock);
  stopping = true;
  g_cond_broadcast(&worker_wake);
  while (jobs > 0 || worker_count > 0)
    g_cond_wait(&no_workers, &lock);
  g_mutex_unlock(&lock);
}

int vix_async_init(ErlNifEnv *env, const VixAsyncConfig *config) {
  int running = config ? config->max_running_jobs : DEFAULT_MAX_RUNNING_JOBS;
  int idle = config ? config->max_idle_threads : -1;
  gint64 timeout_ms = config ? config->idle_timeout_ms : -1;

  if (running < 1) {
    running = DEFAULT_MAX_RUNNING_JOBS;
  } else if (running > MAX_RUNNING_JOBS_LIMIT) {
    running = MAX_RUNNING_JOBS_LIMIT;
  }

  if (idle < 0) {
    idle = running;
  } else if (idle > running) {
    idle = running;
  }

  if (timeout_ms < 0) {
    timeout_ms = DEFAULT_IDLE_TIMEOUT_MS;
  } else if (timeout_ms > MAX_IDLE_TIMEOUT_MS) {
    timeout_ms = MAX_IDLE_TIMEOUT_MS;
  }

  max_running_jobs = running;
  max_idle_threads = idle;
  idle_timeout_us = timeout_ms * 1000;
  slots = max_running_jobs;
  resuming = 0;
  jobs = 0;
  worker_count = 0;
  idle_workers = 0;
  stopping = false;
  ATOM_VIX_RAISE = make_atom(env, "vix_raise");
  return 0;
}
