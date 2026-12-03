/* fm4jobs: how many jobs run at once: the one copy of the rule, for FM4ever Setup's core and, through
 * the C library fm4native, the scripts. See fm4jobs.h. Plain portable C99. */
#include "fm4jobs.h"

FM4JOBS_API int fm4jobs_version(void) { return FM4JOBS_VERSION; }

FM4JOBS_API uint64_t fm4jobs_keep_bytes(void) { return FM4JOBS_KEEP_BYTES; }

FM4JOBS_API int fm4jobs_count(int cores, uint64_t avail, uint64_t per_job, uint64_t keep, int limit) {
  uint64_t n = cores > 1 ? (uint64_t)cores : 1u;
  if (per_job > 0) {
    uint64_t by_memory = avail > keep ? (avail - keep) / per_job : 1u;
    if (by_memory < 1) by_memory = 1;
    if (by_memory < n) n = by_memory;
  }
  if (limit > 0 && (uint64_t)limit < n) n = (uint64_t)limit;
  return (int)n;
}

FM4JOBS_API uint64_t fm4jobs_budget_memory(uint64_t avail) {
  return avail > FM4JOBS_KEEP_BYTES + FM4JOBS_LEAST_BUDGET_BYTES ? avail - FM4JOBS_KEEP_BYTES
                                                                 : FM4JOBS_LEAST_BUDGET_BYTES;
}
