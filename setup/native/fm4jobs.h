/* fm4jobs: how many jobs run at once. The one copy of
 * the rule: FM4ever Setup compiles this file into its core (fm4setup/jobs.h: InstallJobs, InstallJobMemory;
 * fm4setup/gamebuild.h: GameBuildJobs), and the C library fm4native exports it for the scripts
 * (scripts\data\jobcount.py with ctypes; the development scripts through jobcount.py). jobcount.py keeps a
 * Python twin for a tree without the library; the table scripts\data\jobcount_cases.json pins all of them
 * (setup's core tests, `jobcount.py selftest`).
 *
 * Plain portable C99: no platform APIs. The callers measure the cores and the free memory themselves. */
#ifndef FM4JOBS_H
#define FM4JOBS_H

#include <stdint.h>

#if defined(FM4JOBS_SHARED) && defined(_WIN32)
#define FM4JOBS_API __declspec(dllexport)
#elif defined(FM4JOBS_SHARED)
#define FM4JOBS_API __attribute__((visibility("default")))
#else
#define FM4JOBS_API
#endif

/* The interface version: jobcount.py checks it before use. A change of the rule changes it too. */
#define FM4JOBS_VERSION 1

/* The memory kept free for the rest of the PC: 1 GB. */
#define FM4JOBS_KEEP_BYTES (1ull << 30)
/* The least memory setup's job budget counts on, however little is free: 512 MB. */
#define FM4JOBS_LEAST_BUDGET_BYTES (512ull << 20)

#ifdef __cplusplus
extern "C" {
#endif

FM4JOBS_API int fm4jobs_version(void);
FM4JOBS_API uint64_t fm4jobs_keep_bytes(void);

/* Jobs at once: one per logical core (`cores`, at least 1); when `per_job` > 0, fewer when the free memory
 * `avail` less `keep` does not hold `per_job` bytes for each (at least 1; `avail` at or below `keep`: 1); never
 * more than `limit` when `limit` > 0. Memory the caller can't measure is passed as UINT64_MAX (no cap). */
FM4JOBS_API int fm4jobs_count(int cores, uint64_t avail, uint64_t per_job, uint64_t keep, int limit);

/* The memory a budget of jobs may hold together (setup's JobBudget): `avail` less FM4JOBS_KEEP_BYTES, at least
 * FM4JOBS_LEAST_BUDGET_BYTES. */
FM4JOBS_API uint64_t fm4jobs_budget_memory(uint64_t avail);

#ifdef __cplusplus
}
#endif

#endif /* FM4JOBS_H */
