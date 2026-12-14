/* fm4fields: the career's wider AI fields: which DLC cars and ports join which multi-make career
 * events as AI opponents, as extra EventParticipants rows. scripts\data\event_fields.py binds this through ctypes when
 * the native library fm4native is beside fzip.py (FM4ever Setup builds the rows on the player's PC, from the cars
 * installed there); its Python (plan_py) stays the reference and the fallback, and both give the same rows.
 *
 * The rule (event_fields.py's docstring has the evidence): per career event with a grid, multi-make rules and no
 * model restriction (not the opening race, a 1-on-1 or a showroom challenge), the new cars that pass its restriction
 * and sit between its slowest shipped opponent and its class cap (in a one-country / one-region field, of that
 * country / region) take the repeat slots and up to half of the others, the least used first, ties by a hash of
 * (event, car); their rows interleave with the shipped ones by fractional Priority.
 *
 * Plain portable C99: no Python headers, no platform APIs. Every number is computed as the Python computes it: doubles
 * with FP_CONTRACT off (the build passes -ffp-contract=off), Python's round(x, 4) exactly (round_4 below), SHA-1 as
 * hashlib's. */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#pragma STDC FP_CONTRACT OFF

#if defined(_WIN32)
#define FM4FIELDS_API __declspec(dllexport)
#else
#define FM4FIELDS_API __attribute__((visibility("default")))
#endif

/* The interface version: event_fields.py checks it before use. */
#define FM4FIELDS_VERSION 1

/* The inputs' layout (event_fields.py native_arrays builds them; int64 each, NULL as FM4FIELDS_NULL). */
#define FM4FIELDS_NULL INT64_MIN
#define NCOLS 14 /* event_fields.COLUMNS, in its order: Class .. Special */
#define COL_REGION 3
#define COL_COUNTRY 4
#define COL_MAKE 5
#define COL_MODEL 7
/* a car: Id, IsDrivable, on the disc, its country known to the AI driver pick, left out, Year, the 14 columns */
#define CAR_ID 0
#define CAR_DRIVABLE 1
#define CAR_DISC 2
#define CAR_COUNTRY_KNOWN 3
#define CAR_EXCLUDED 4
#define CAR_YEAR 5
#define CAR_COL 6
#define CAR_STRIDE (CAR_COL + NCOLS)
/* an event: Id, NumberOfDrivers, 1-on-1, showroom challenge, its class cap known */
#define EV_ID 0
#define EV_DRIVERS 1
#define EV_ONE_ON_ONE 2
#define EV_SHOWROOM 3
#define EV_CAP_KNOWN 4
#define EV_STRIDE 5
/* a restriction row: its event (index), then per column (present, value, compares equal), YearMin and YearMax
 * (present, value) */
#define RU_EVENT 0
#define RU_COL 1
#define RU_YEAR (RU_COL + 3 * NCOLS)
#define RU_STRIDE (RU_YEAR + 4)
/* a shipped participant row, in the event's ORDER BY Priority, ID order: its event (index), ID, Ordinal, BucketId,
 * Priority is an integer */
#define PA_EVENT 0
#define PA_ID 1
#define PA_ORDINAL 2
#define PA_BUCKET 3
#define PA_INT 4
#define PA_STRIDE 5
/* a new row out: ID, EventID, car, Priority is an integer (its value in out_prio) */
#define OUT_STRIDE 4

#define OPENING_RACE 500
#define THEME_MIN_ROWS 3
#define FLAG_IGNORE_THEME 1

#define ERR_INPUT (-1)
#define ERR_CAPACITY (-2)
#define ERR_MEMORY (-3)

FM4FIELDS_API int fm4fields_version(void) { return FM4FIELDS_VERSION; }

/* -- SHA-1 (FIPS 180-4), for event_fields.stable_hash ------------------------------------------------------------ */

static uint32_t rol32(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

static void sha1_block(uint32_t h[5], const uint8_t* p) {
  uint32_t w[80];
  for (int i = 0; i < 16; i++) {
    w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) | ((uint32_t)p[4 * i + 2] << 8) | p[4 * i + 3];
  }
  for (int i = 16; i < 80; i++) w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20) {
      f = (b & c) | (~b & d);
      k = 0x5A827999u;
    } else if (i < 40) {
      f = b ^ c ^ d;
      k = 0x6ED9EBA1u;
    } else if (i < 60) {
      f = (b & c) | (b & d) | (c & d);
      k = 0x8F1BBCDCu;
    } else {
      f = b ^ c ^ d;
      k = 0xCA62C1D6u;
    }
    const uint32_t t = rol32(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = rol32(b, 30);
    b = a;
    a = t;
  }
  h[0] += a;
  h[1] += b;
  h[2] += c;
  h[3] += d;
  h[4] += e;
}

/* The first 8 bytes of SHA-1(text), big-endian (texts here are under 56 bytes: one block). */
static uint64_t sha1_head(const char* text, size_t n) {
  uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
  uint8_t block[64];
  memset(block, 0, sizeof(block));
  memcpy(block, text, n);
  block[n] = 0x80;
  const uint64_t bits = (uint64_t)n * 8;
  for (int i = 0; i < 8; i++) block[63 - i] = (uint8_t)(bits >> (8 * i));
  sha1_block(h, block);
  return ((uint64_t)h[0] << 32) | h[1];
}

static size_t put_int(char* s, int64_t v) {
  char tmp[24];
  size_t n = 0;
  const int neg = v < 0;
  uint64_t u = neg ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
  do {
    tmp[n++] = (char)('0' + (int)(u % 10));
    u /= 10;
  } while (u);
  size_t k = 0;
  if (neg) s[k++] = '-';
  while (n) s[k++] = tmp[--n];
  return k;
}

/* event_fields.stable_hash(event, car): SHA-1 of "<event>:<car>", its first 8 bytes. */
static uint64_t stable_hash(int64_t event, int64_t car) {
  char s[56];
  size_t n = put_int(s, event);
  s[n++] = ':';
  n += put_int(s + n, car);
  return sha1_head(s, n);
}

/* -- Python's round(x, 4) ------------------------------------------------------------------------------------------ */

/* The nearest multiple of 1e-4 to x's exact value, ties to even, as the nearest double (CPython's float round: its
 * dtoa in mode 3, then strtod). x * 10000 is taken exactly as y + err (Veltkamp's split of x * 16, then x * 16 * 625
 * as two exact products and an exact sum), so the rounding decision is the exact one. */
static double round_4(double x) {
  if (!(x == x) || x == 0.0 || fabs(x) >= 4503599627370496.0 / 10000.0) return x;
  const int neg = x < 0;
  const double a = (neg ? -x : x) * 16.0;      /* exact: a power of two */
  const double c = 134217729.0 * a;            /* 2^27 + 1 */
  const double hi = c - (c - a), lo = a - hi;  /* a = hi + lo, hi 26 bits, lo 27 */
  const double p1 = hi * 625.0, p2 = lo * 625.0;  /* exact: 26 + 10 and 27 + 10 bits */
  const double y = p1 + p2;                    /* two-sum: y + err = p1 + p2 exactly */
  const double bb = y - p1;
  const double err = (p1 - (y - bb)) + (p2 - bb);
  const double n = floor(y);
  const double t = ((y - n) - 0.5) + err; /* (y - n) and its - 0.5 are exact; the sum's sign is the exact one */
  double q = n;
  if (t > 0 || (t == 0 && fmod(n, 2.0) != 0)) q = n + 1;
  const double r = q / 10000.0;
  return neg ? -r : r;
}

/* -- the plan ------------------------------------------------------------------------------------------------------ */

typedef struct {
  const int64_t* cars;
  const double* pi;
  int64_t ncars;
} Cars;

static int64_t car_index(const Cars* c, int64_t id) {
  int64_t lo = 0, hi = c->ncars - 1;
  while (lo <= hi) {
    const int64_t mid = lo + (hi - lo) / 2;
    const int64_t v = c->cars[mid * CAR_STRIDE + CAR_ID];
    if (v == id) return mid;
    if (v < id) lo = mid + 1;
    else hi = mid - 1;
  }
  return -1;
}

/* event_fields.passes: one restriction row, fields ANDed */
static int passes(const int64_t* car, const int64_t* rule) {
  for (int k = 0; k < NCOLS; k++) {
    const int64_t* f = rule + RU_COL + 3 * k;
    if (!f[0]) continue;
    const int equal = car[CAR_COL + k] == f[1];
    if (equal != (f[2] != 0)) return 0;
  }
  if (rule[RU_YEAR] && car[CAR_YEAR] < rule[RU_YEAR + 1]) return 0;
  if (rule[RU_YEAR + 2] && car[CAR_YEAR] > rule[RU_YEAR + 3]) return 0;
  return 1;
}

/* event_fields.eligible: the event's rows ORed; none = every car */
static int eligible(const int64_t* car, const int64_t* rules, const int64_t* ids, int64_t n) {
  if (n == 0) return 1;
  for (int64_t i = 0; i < n; i++) {
    if (passes(car, rules + ids[i] * RU_STRIDE)) return 1;
  }
  return 0;
}

typedef struct {
  int64_t car;  /* car index */
  int64_t used;
  uint64_t hash;
} PoolCar;

static int pool_cmp(const void* a, const void* b) {
  const PoolCar* x = (const PoolCar*)a;
  const PoolCar* y = (const PoolCar*)b;
  if (x->used != y->used) return x->used < y->used ? -1 : 1;
  if (x->hash != y->hash) return x->hash < y->hash ? -1 : 1;
  return x->car < y->car ? -1 : x->car > y->car ? 1 : 0; /* Python's sort is stable: the pool's order (car Id) */
}

/* An entry of the wanted row order: a shipped participant (index) or a new car (index). */
typedef struct {
  int is_new;
  int64_t item;
} Entry;

/* event_fields.interleave: `keep` shipped and `new_n` new entries spread evenly (Bresenham), then on at the same
 * ratio until one list runs out, then the rest of the other. */
static int64_t interleave(const int64_t* shipped, int64_t ns, const PoolCar* chosen, int64_t nn, int64_t keep,
                          int64_t new_n, Entry* out) {
  const int64_t span = keep + new_n;
  int64_t si = 0, ni = 0, t = 0, k = 0;
  while (si < ns || ni < nn) {
    const int take_new = span ? ((t + 1) * new_n / span > t * new_n / span) : 1;
    if (ni < nn && (take_new || si >= ns)) {
      out[k].is_new = 1;
      out[k++].item = chosen[ni++].car;
    } else {
      out[k].is_new = 0;
      out[k++].item = shipped[si++];
    }
    t++;
  }
  return k;
}

typedef struct {
  double value;
  int is_int;
} Num;

static int64_t emit(int64_t* out_rows, double* out_prio, int64_t capacity, int64_t n, int64_t* next_id, int64_t event,
             int64_t car, Num prio) {
  if (n >= capacity) return ERR_CAPACITY;
  out_rows[n * OUT_STRIDE] = (*next_id)++;
  out_rows[n * OUT_STRIDE + 1] = event;
  out_rows[n * OUT_STRIDE + 2] = car;
  out_rows[n * OUT_STRIDE + 3] = prio.is_int;
  out_prio[n] = prio.value;
  return n + 1;
}

/* event_fields.place: shipped rows keep their Priority; a new entry sits between the shipped values around it, only
 * where the shipped value increases (new entries inside a tie move to the tie's end); new entries after the last
 * shipped row take its value + 1, + 2, ... Returns the row count after these, or an error. */
static int64_t place(const Entry* order, int64_t no, const int64_t* parts, const double* prio, const Cars* cars,
                     int64_t event, int64_t* out_rows, double* out_prio, int64_t capacity, int64_t n,
                     int64_t* next_id, int64_t* pending) {
  int have_prev = 0;
  Num prev = {0, 1};
  int64_t np = 0;
  for (int64_t i = 0; i < no; i++) {
    if (order[i].is_new) {
      pending[np++] = cars->cars[order[i].item * CAR_STRIDE + CAR_ID];
      continue;
    }
    const int64_t* pa = parts + order[i].item * PA_STRIDE;
    const Num p = {prio[order[i].item], (int)pa[PA_INT]};
    if (np) {
      const double lo = have_prev ? prev.value : p.value - 1;
      if (p.value > lo) {
        const double step = (p.value - lo) / (double)(np + 1);
        for (int64_t j = 0; j < np; j++) {
          const Num v = {round_4(lo + step * (double)(j + 1)), 0};
          n = emit(out_rows, out_prio, capacity, n, next_id, event, pending[j], v);
          if (n < 0) return n;
        }
        np = 0;
      }
    }
    if (!have_prev || p.value > prev.value) prev = p; /* Python's max keeps the first of equals */
    have_prev = 1;
  }
  if (np) {
    const Num last = have_prev ? prev : (Num){0, 1};
    for (int64_t j = 0; j < np; j++) {
      /* last + i + 1, as Python adds it: (last + i) + 1 */
      const Num v = {(last.value + (double)j) + 1.0, last.is_int};
      n = emit(out_rows, out_prio, capacity, n, next_id, event, pending[j], v);
      if (n < 0) return n;
    }
  }
  return n;
}

/* The new rows: out_rows OUT_STRIDE int64 each (ID from first_id, EventID, car Id, Priority is an integer), out_prio
 * their Priority. Returns the number of rows, or ERR_INPUT / ERR_CAPACITY / ERR_MEMORY. */
FM4FIELDS_API int64_t fm4fields_plan(const int64_t* car_rows, const double* car_pi, int64_t ncars,
                                     const int64_t* events, const double* event_cap, int64_t nevents,
                                     const int64_t* rules, int64_t nrules, const int64_t* parts,
                                     const double* part_prio, int64_t nparts, int64_t flags, int64_t first_id,
                                     int64_t* out_rows, double* out_prio, int64_t capacity) {
  if (ncars < 0 || nevents < 0 || nrules < 0 || nparts < 0 || capacity < 0) return ERR_INPUT;
  if ((ncars && (!car_rows || !car_pi)) || (nevents && (!events || !event_cap)) || (nrules && !rules) ||
      (nparts && (!parts || !part_prio)) || (capacity && (!out_rows || !out_prio))) {
    return ERR_INPUT;
  }
  for (int64_t i = 1; i < ncars; i++) {
    if (car_rows[i * CAR_STRIDE + CAR_ID] <= car_rows[(i - 1) * CAR_STRIDE + CAR_ID]) return ERR_INPUT;
  }
  for (int64_t i = 0; i < nrules; i++) {
    if (rules[i * RU_STRIDE + RU_EVENT] < 0 || rules[i * RU_STRIDE + RU_EVENT] >= nevents) return ERR_INPUT;
  }
  for (int64_t i = 0; i < nparts; i++) {
    if (parts[i * PA_STRIDE + PA_EVENT] < 0 || parts[i * PA_STRIDE + PA_EVENT] >= nevents) return ERR_INPUT;
  }
  const Cars cars = {car_rows, car_pi, ncars};
  int64_t result = ERR_MEMORY;
  /* per event, its rules' and participants' indices (in their given order) */
  int64_t* rule_start = (int64_t*)calloc((size_t)nevents + 1, sizeof(int64_t));
  int64_t* part_start = (int64_t*)calloc((size_t)nevents + 1, sizeof(int64_t));
  int64_t* rule_ids = (int64_t*)malloc(sizeof(int64_t) * (size_t)(nrules ? nrules : 1));
  int64_t* part_ids = (int64_t*)malloc(sizeof(int64_t) * (size_t)(nparts ? nparts : 1));
  int64_t* fill = (int64_t*)calloc((size_t)nevents + 1, sizeof(int64_t));
  int64_t* used = (int64_t*)calloc((size_t)(ncars ? ncars : 1), sizeof(int64_t));
  int64_t* part_car = (int64_t*)malloc(sizeof(int64_t) * (size_t)(nparts ? nparts : 1));
  int64_t* b0 = (int64_t*)malloc(sizeof(int64_t) * (size_t)(nparts ? nparts : 1));
  int64_t* live = (int64_t*)malloc(sizeof(int64_t) * (size_t)(nparts ? nparts : 1));
  int64_t* pending = (int64_t*)malloc(sizeof(int64_t) * (size_t)(ncars + nparts + 1));
  PoolCar* pool = (PoolCar*)malloc(sizeof(PoolCar) * (size_t)(ncars ? ncars : 1));
  Entry* order = (Entry*)malloc(sizeof(Entry) * (size_t)(ncars + nparts + 1));
  if (!rule_start || !part_start || !rule_ids || !part_ids || !fill || !used || !part_car || !b0 || !live ||
      !pending || !pool || !order) {
    goto done;
  }
  for (int64_t i = 0; i < nrules; i++) rule_start[rules[i * RU_STRIDE + RU_EVENT] + 1]++;
  for (int64_t i = 0; i < nparts; i++) part_start[parts[i * PA_STRIDE + PA_EVENT] + 1]++;
  for (int64_t e = 0; e < nevents; e++) {
    rule_start[e + 1] += rule_start[e];
    part_start[e + 1] += part_start[e];
  }
  for (int64_t i = 0; i < nrules; i++) {
    const int64_t e = rules[i * RU_STRIDE + RU_EVENT];
    rule_ids[rule_start[e] + fill[e]++] = i;
  }
  memset(fill, 0, sizeof(int64_t) * ((size_t)nevents + 1));
  for (int64_t i = 0; i < nparts; i++) {
    const int64_t e = parts[i * PA_STRIDE + PA_EVENT];
    part_ids[part_start[e] + fill[e]++] = i;
    part_car[i] = car_index(&cars, parts[i * PA_STRIDE + PA_ORDINAL]);
  }
  int64_t n = 0, next_id = first_id;
  const int ignore_theme = (flags & FLAG_IGNORE_THEME) != 0;
  for (int64_t e = 0; e < nevents; e++) {
    const int64_t* ev = events + e * EV_STRIDE;
    const int64_t eid = ev[EV_ID];
    const int64_t* ps = part_ids + part_start[e];
    const int64_t nps = part_start[e + 1] - part_start[e];
    const int64_t* rs = rule_ids + rule_start[e];
    const int64_t nrs = rule_start[e + 1] - rule_start[e];
    int64_t nb0 = 0, nlive = 0;
    int multiclass = 0;
    for (int64_t i = 0; i < nps; i++) {
      const int64_t pi = ps[i];
      if (part_car[pi] < 0) continue;
      live[nlive++] = pi;
      if (parts[pi * PA_STRIDE + PA_BUCKET] == 0) b0[nb0++] = pi;
      else multiclass = 1;
    }
    if (ev[EV_DRIVERS] == 0 || nb0 == 0) continue;     /* no grid */
    if (eid == OPENING_RACE) continue;
    if (ev[EV_ONE_ON_ONE]) continue;
    if (ev[EV_SHOWROOM]) continue;
    int model = 0;
    for (int64_t i = 0; i < nrs; i++) model |= rules[rs[i] * RU_STRIDE + RU_COL + 3 * COL_MODEL] != 0;
    if (model) continue;                               /* specific cars */
    if (!ev[EV_CAP_KNOWN]) {
      result = ERR_INPUT;                              /* Python: KeyError on the class cap */
      goto done;
    }
    const double hi = event_cap[e];
    double lo = 0;
    for (int64_t i = 0; i < nb0; i++) {
      const double v = car_pi[part_car[b0[i]]];
      if (i == 0 || v < lo) lo = v;
    }
    /* at least two makes among the cars its rules admit */
    int makes = 0;
    int64_t first_make = 0;
    for (int64_t c = 0; c < ncars && makes < 2; c++) {
      const int64_t* car = car_rows + c * CAR_STRIDE;
      if (!car[CAR_DRIVABLE] || !eligible(car, rules, rs, nrs) || !(car_pi[c] <= hi)) continue;
      if (makes == 0) {
        first_make = car[CAR_COL + COL_MAKE];
        makes = 1;
      } else if (car[CAR_COL + COL_MAKE] != first_make) {
        makes = 2;
      }
    }
    if (makes < 2) continue;
    /* the pool: new cars not in the field yet, eligible, in the band */
    int64_t npool = 0;
    for (int64_t c = 0; c < ncars; c++) {
      const int64_t* car = car_rows + c * CAR_STRIDE;
      if (car[CAR_DISC] || !car[CAR_DRIVABLE] || !car[CAR_COUNTRY_KNOWN] || car[CAR_EXCLUDED]) continue;
      int have = 0;
      for (int64_t i = 0; i < nb0 && !have; i++) have = part_car[b0[i]] == c;
      if (have || !eligible(car, rules, rs, nrs) || !(lo <= car_pi[c] && car_pi[c] <= hi)) continue;
      pool[npool].car = c;
      npool++;
    }
    /* a field of one country, else one region (theme_of) */
    if (!ignore_theme && nb0 >= THEME_MIN_ROWS) {
      const int cols[2] = {COL_COUNTRY, COL_REGION};
      for (int k = 0; k < 2; k++) {
        const int64_t v = car_rows[part_car[b0[0]] * CAR_STRIDE + CAR_COL + cols[k]];
        int same = 1;
        for (int64_t i = 1; i < nb0 && same; i++) same = car_rows[part_car[b0[i]] * CAR_STRIDE + CAR_COL + cols[k]] == v;
        if (!same) continue;
        int64_t kept = 0;
        for (int64_t i = 0; i < npool; i++) {
          if (car_rows[pool[i].car * CAR_STRIDE + CAR_COL + cols[k]] == v) pool[kept++] = pool[i];
        }
        npool = kept;
        break;
      }
    }
    if (npool == 0) continue;
    const int64_t slots = ev[EV_DRIVERS];
    for (int64_t i = 0; i < npool; i++) {
      pool[i].used = used[pool[i].car];
      pool[i].hash = stable_hash(eid, car_rows[pool[i].car * CAR_STRIDE + CAR_ID]);
    }
    qsort(pool, (size_t)npool, sizeof(PoolCar), pool_cmp);
    int64_t want, no = 0;
    if (multiclass) {
      /* only the repeat slots, after every shipped row: a new bucket-0 row never pushes the second class out */
      want = slots - nlive > 0 ? slots - nlive : 0;
      if (npool < want) want = npool;
      if (!want) continue;
      for (int64_t i = 0; i < nlive; i++) {
        order[no].is_new = 0;
        order[no++].item = live[i];
      }
      for (int64_t i = 0; i < want; i++) {
        order[no].is_new = 1;
        order[no++].item = pool[i].car;
      }
    } else {
      const int64_t repeat = slots - nb0, half = slots / 2; /* slots > 0: Python's // */
      want = repeat > half ? repeat : half;
      if (npool < want) want = npool;
      no = interleave(b0, nb0, pool, want, slots - want > 0 ? slots - want : 0, want, order);
    }
    for (int64_t i = 0; i < want; i++) used[pool[i].car]++;
    n = place(order, no, parts, part_prio, &cars, eid, out_rows, out_prio, capacity, n, &next_id, pending);
    if (n < 0) {
      result = n;
      goto done;
    }
  }
  result = n;
done:
  free(rule_start);
  free(part_start);
  free(rule_ids);
  free(part_ids);
  free(fill);
  free(used);
  free(part_car);
  free(b0);
  free(live);
  free(pending);
  free(pool);
  free(order);
  return result;
}

/* The two exact helpers alone, for event_fields.py selftest (against hashlib and Python's round on many values). */
FM4FIELDS_API uint64_t fm4fields_hash(int64_t event, int64_t car) { return stable_hash(event, car); }
FM4FIELDS_API double fm4fields_round4(double x) { return round_4(x); }
