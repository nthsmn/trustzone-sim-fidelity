/*
 * Evict+Reload probe: the single-line channel without a cache-maintenance
 * instruction.
 *
 * Companion to flushreload.c, identical except for how the target lines are
 * removed: by ordinary loads through a thrash buffer several times the size of
 * the last-level cache. If this probe separates hit from miss where
 * Flush+Reload does not, refill latency is modelled and the maintenance-op
 * path is at fault; if neither does, an absent line costs the guest nothing.
 * The eviction is cache-wide, the most favourable case for the channel.
 *
 * The source also builds on x86_64 (rdtsc, no PMU) to check the method on a
 * machine with a known-good cache; that build is not a result.
 *
 *   ./evictreload [bits] [lines] [seed]
 *     bits    number of secret bits to transmit  (default 200)
 *     lines   target lines per bit-set           (default 64)
 *     seed    RNG seed for a repeatable message
 *   env ER_THRASH_KIB  eviction buffer size, KiB (default 2048 = 4x a 512 KiB L2)
 *   env ER_STRIDE      bytes between target lines (default 4096)
 *   env COVERT_CPU     CPU to pin to (default 2)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <math.h>
#include <errno.h>
#include <sched.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#if defined(__aarch64__)
#include "pmu_sel.h"
#endif

#define PAGE 4096
#define MAXLINES 1024
#define LINE 64

static int perf_fd = -1;
/* CPU the process is pinned to; selects the PMU on big.LITTLE. */
static int g_bound_cpu = 2;
static volatile uint64_t sink;

/* ---------------------------------------------------------------- timing */

#if defined(__aarch64__)

static inline uint64_t Cntvct(void)
{
	uint64_t v;

	__asm__ __volatile__("dsb sy\n\tisb\n\tmrs %0, cntvct_el0"
			     : "=r"(v) :: "memory");
	return v;
}

static inline uint64_t Cntfrq(void)
{
	uint64_t v;

	__asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(v));
	return v;
}

static inline void Barrier(void)
{
	__asm__ __volatile__("dsb sy\n\tisb" ::: "memory");
}

#else	/* x86_64 host build, see the file header */

static inline uint64_t Cntvct(void)
{
	uint32_t lo, hi;

	__asm__ __volatile__("lfence\n\trdtsc" : "=a"(lo), "=d"(hi) :: "memory");
	return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t Cntfrq(void) { return 0; }

static inline void Barrier(void)
{
	__asm__ __volatile__("mfence\n\tlfence" ::: "memory");
}

#endif

/* ------------------------------------------------------------------- PMU */

static int PmuOpen(uint64_t raw)
{
#if !defined(__aarch64__)
	/* Host build: the raw Arm event ids mean nothing here, so report
	 * pmu_available=0. */
	(void)raw;
	return -1;
#else
	struct perf_event_attr attr;

	memset(&attr, 0, sizeof(attr));
	attr.type = PmuTypeForCpu(g_bound_cpu);
	attr.size = sizeof(attr);
	attr.config = raw;
	attr.disabled = 1;
	attr.exclude_kernel = 0;
	attr.exclude_hv = 1;
	perf_fd = syscall(__NR_perf_event_open, &attr, 0, -1, -1, 0);
	return perf_fd;
#endif
}

static inline void PmuStart(void)
{
	if (perf_fd < 0)
		return;
	ioctl(perf_fd, PERF_EVENT_IOC_RESET, 0);
	ioctl(perf_fd, PERF_EVENT_IOC_ENABLE, 0);
}

static inline uint64_t PmuStop(void)
{
	uint64_t v = 0;

	if (perf_fd < 0)
		return 0;
	ioctl(perf_fd, PERF_EVENT_IOC_DISABLE, 0);
	if (read(perf_fd, &v, sizeof(v)) != sizeof(v))
		v = 0;
	return v;
}

/* ----------------------------------------------------------------- stats */

static double Mean(const double *a, int n)
{
	double s = 0.0;
	int i;

	for (i = 0; i < n; i++)
		s += a[i];
	return n ? s / n : 0.0;
}

static double Sd(const double *a, int n, double m)
{
	double s = 0.0;
	int i;

	for (i = 0; i < n; i++)
		s += (a[i] - m) * (a[i] - m);
	return n > 1 ? sqrt(s / (n - 1)) : 0.0;
}

static double CohenD(const double *a, int na, const double *b, int nb)
{
	double ma, mb, sa, sb, sp;

	if (na < 2 || nb < 2)
		return 0.0;
	ma = Mean(a, na); mb = Mean(b, nb);
	sa = Sd(a, na, ma); sb = Sd(b, nb, mb);
	sp = sqrt(((na - 1) * sa * sa + (nb - 1) * sb * sb) / (na + nb - 2));
	return sp > 0.0 ? (ma - mb) / sp : 0.0;
}

/* Threshold and polarity are learned on the first half of the bits and scored
 * on the second, as in the other probes. */
static double HeldoutAcc(const double *v, const uint8_t *msg, int n)
{
	int half = n / 2, i, correct = 0, scored = 0, n0 = 0, n1 = 0;
	double m0 = 0.0, m1 = 0.0, thr;
	int lower_is_0;

	if (half < 2)
		return 0.0;
	for (i = 0; i < half; i++) {
		if (msg[i]) { m1 += v[i]; n1++; }
		else        { m0 += v[i]; n0++; }
	}
	if (!n0 || !n1)
		return 0.0;
	m0 /= n0; m1 /= n1;
	thr = (m0 + m1) / 2.0;
	lower_is_0 = (m0 < m1);
	for (i = half; i < n; i++) {
		int guess = lower_is_0 ? (v[i] > thr) : (v[i] < thr);

		if (guess == (int)msg[i])
			correct++;
		scored++;
	}
	return scored ? 100.0 * correct / scored : 0.0;
}

/* ------------------------------------------------------------------ main */

struct Line { struct Line *next; uint64_t pad[7]; };   /* one 64 B line */

/* The eviction buffer, swept linearly at line stride: a prefetcher reacting
 * to the sweep only evicts more. The probe itself stays a shuffled dependent
 * chase, where prefetch would be a confound. */
static uint8_t *g_thrash;
static size_t g_thrash_sz;

static void Thrash(void)
{
	size_t i;

	for (i = 0; i < g_thrash_sz; i += LINE)
		sink += g_thrash[i];
	Barrier();
}

static int CovertCpuEnv(void)
{
	const char *s = getenv("COVERT_CPU");

	return (s && *s) ? atoi(s) : 2;
}

/* Bytes between consecutive target lines. The default, one page, is the layout
 * flushreload and the covert receivers use. It is a parameter because at a
 * 4 KiB stride the L1D index bits barely vary: the targets fall into a few sets
 * and, if they outnumber sets_touched x ways, can never all be resident, which
 * reads as "no channel" on a correctly modelled cache. ER_STRIDE=256 spreads
 * them over distinct sets while still blunting a next-line prefetcher. */
static size_t StrideEnv(void)
{
	const char *s = getenv("ER_STRIDE");
	size_t v = (s && *s) ? (size_t)strtoul(s, NULL, 0) : PAGE;

	if (v < sizeof(struct Line))
		v = sizeof(struct Line);
	return v;
}

static size_t ThrashKibEnv(void)
{
	const char *s = getenv("ER_THRASH_KIB");

	return (s && *s) ? (size_t)strtoul(s, NULL, 0) : 2048;
}

int main(int argc, char **argv)
{
	int bits  = (argc > 1) ? atoi(argv[1]) : 200;
	int lines = (argc > 2) ? atoi(argv[2]) : 64;
	unsigned seed = (argc > 3) ? (unsigned)strtoul(argv[3], NULL, 0)
				   : (unsigned)time(NULL);
	struct Line *set[2] = { NULL, NULL };
	uint8_t *arena;
	size_t arena_sz, thrash_kib, stride;
	double *t0v, *t1v, *tall, *c0v, *c1v;
	uint8_t *msg;
	int i, b, n0 = 0, n1 = 0, pmu_ok;
	uint64_t frq;
	double t_hit = 0.0, t_miss = 0.0, cyc_hit = 0.0, cyc_miss = 0.0;
	int evict_works;
	cpu_set_t cs;

	if (lines < 4) lines = 4;
	if (lines > MAXLINES) lines = MAXLINES;
	if (bits < 8) bits = 8;

	/* Pin: a migration mid-run would compare timings from different L1s. */
	g_bound_cpu = CovertCpuEnv();
	CPU_ZERO(&cs); CPU_SET(g_bound_cpu, &cs);
	if (sched_setaffinity(0, sizeof(cs), &cs) != 0) {
		CPU_ZERO(&cs); CPU_SET(0, &cs);
		sched_setaffinity(0, sizeof(cs), &cs);
		g_bound_cpu = 0;
	}
	/* g_bound_cpu has to hold the CPU actually bound to: PmuOpen() uses it to
	 * choose which cluster's PMU counts the event. */

	/* Two sets of `lines` targets, `stride` bytes apart. */
	stride = StrideEnv();
	arena_sz = (size_t)2 * lines * stride;
	arena = mmap(NULL, arena_sz, PROT_READ | PROT_WRITE,
		     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (arena == MAP_FAILED) {
		perror("mmap arena");
		return 1;
	}
	memset(arena, 1, arena_sz);          /* fault every page in */

	thrash_kib = ThrashKibEnv();
	g_thrash_sz = thrash_kib * 1024;
	g_thrash = mmap(NULL, g_thrash_sz, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (g_thrash == MAP_FAILED) {
		perror("mmap thrash");
		return 1;
	}
	memset(g_thrash, 1, g_thrash_sz);    /* fault it in before timing */

	/* A shuffled dependent chase per set: each load's address comes from the
	 * previous load, so the probe cannot be parallelised. */
	for (b = 0; b < 2; b++) {
		int *ord = malloc(sizeof(int) * lines);

		for (i = 0; i < lines; i++)
			ord[i] = i;
		for (i = lines - 1; i > 0; i--) {
			int j = rand_r(&seed) % (i + 1), t = ord[i];

			ord[i] = ord[j]; ord[j] = t;
		}
		for (i = 0; i < lines; i++) {
			struct Line *cur = (struct Line *)
				(arena + (size_t)(b * lines + ord[i]) * stride);
			struct Line *nxt = (struct Line *)
				(arena + (size_t)(b * lines +
						  ord[(i + 1) % lines]) * stride);
			cur->next = nxt;
		}
		set[b] = (struct Line *)(arena + (size_t)(b * lines + ord[0]) * stride);
		free(ord);
	}

	pmu_ok = (PmuOpen(0x11) >= 0);       /* 0x11 = CPU_CYCLES */
	frq = Cntfrq();

	printf("=== Evict+Reload channel (single-line class, no cache maintenance) ===\n");
	printf("lines/set=%d bits=%d stride=%zu B thrash=%zu KiB cntfrq=%llu Hz pmu_available=%d\n",
	       lines, bits, stride, thrash_kib, (unsigned long long)frq, pmu_ok);

	/* Calibration: does capacity eviction cost anything? Compare a chase
	 * right after thrashing the cache (should miss) with a chase of a resident
	 * set (should hit). PMU cycles are recorded too, giving the refill cost
	 * per line (cal_cyc_per_line). */
	{
		const int cal = 32;
		double *mi = malloc(sizeof(double) * cal);
		double *hi = malloc(sizeof(double) * cal);
		double *mc = malloc(sizeof(double) * cal);
		double *hc = malloc(sizeof(double) * cal);

		for (i = 0; i < cal; i++) {
			struct Line *p; int k; uint64_t a, z, cy;

			/* miss sample: evict by capacity, then chase */
			Thrash();
			PmuStart();
			a = Cntvct();
			p = set[0];
			for (k = 0; k < lines; k++) { p = p->next; sink += (uint64_t)p; }
			z = Cntvct();
			cy = PmuStop();
			mi[i] = (double)(z - a);
			mc[i] = (double)cy;

			/* hit sample: same chase, now resident */
			PmuStart();
			a = Cntvct();
			p = set[0];
			for (k = 0; k < lines; k++) { p = p->next; sink += (uint64_t)p; }
			z = Cntvct();
			cy = PmuStop();
			hi[i] = (double)(z - a);
			hc[i] = (double)cy;
		}
		t_miss = Mean(mi, cal);
		t_hit  = Mean(hi, cal);
		cyc_miss = Mean(mc, cal);
		cyc_hit  = Mean(hc, cal);
		free(mi); free(hi); free(mc); free(hc);
	}
	/* Same gate as flushreload's flush_works: below it, the accuracy printed
	 * beside it means nothing. */
	evict_works = (t_miss > t_hit * 1.15) && (t_miss - t_hit) >= 1.0;
	printf("calibration: t_miss=%.1f ticks  t_hit=%.1f ticks  evict_works=%d\n",
	       t_miss, t_hit, evict_works);
	printf("calibration cycles: miss=%.1f hit=%.1f  extra=%.2f cycles/line\n",
	       cyc_miss, cyc_hit, lines ? (cyc_miss - cyc_hit) / lines : 0.0);
	if (!evict_works)
		printf("NOTE: capacity-evicted and resident probes are indistinguishable —\n"
		       "      this platform does not charge memory latency for an absent line,\n"
		       "      independently of any cache-maintenance instruction.\n");

	msg  = malloc(bits);
	tall = malloc(sizeof(double) * bits);
	t0v  = malloc(sizeof(double) * bits);
	t1v  = malloc(sizeof(double) * bits);
	c0v  = malloc(sizeof(double) * bits);
	c1v  = malloc(sizeof(double) * bits);

	for (i = 0; i < bits; i++) {
		struct Line *p;
		int k;
		uint64_t a, z, cyc = 0;
		uint8_t bit = (uint8_t)(rand_r(&seed) & 1);

		msg[i] = bit;

		/* 1. evict both sets by capacity (no maintenance instruction) */
		Thrash();

		/* 2. victim touches the set selected by the secret bit */
		p = set[bit];
		for (k = 0; k < lines; k++) { p = p->next; sink += (uint64_t)p; }
		Barrier();

		/* 3. attacker reloads set 0 and times it */
		PmuStart();
		a = Cntvct();
		p = set[0];
		for (k = 0; k < lines; k++) { p = p->next; sink += (uint64_t)p; }
		z = Cntvct();
		cyc = PmuStop();

		tall[i] = (double)(z - a);
		if (bit) { t1v[n1] = tall[i]; c1v[n1] = (double)cyc; n1++; }
		else     { t0v[n0] = tall[i]; c0v[n0] = (double)cyc; n0++; }
	}

	{
		double m0 = Mean(t0v, n0), m1 = Mean(t1v, n1);
		double d   = CohenD(t0v, n0, t1v, n1);
		double acc = HeldoutAcc(tall, msg, bits);
		double cm0 = Mean(c0v, n0), cm1 = Mean(c1v, n1);
		double cd  = CohenD(c0v, n0, c1v, n1);

		printf("\nprobe time (ticks) by secret bit:\n");
		printf("  bit=0 (victim pulled set0 back -> HIT ): n=%3d mean=%9.2f sd=%8.2f\n",
		       n0, m0, Sd(t0v, n0, m0));
		printf("  bit=1 (set0 still evicted      -> MISS): n=%3d mean=%9.2f sd=%8.2f\n",
		       n1, m1, Sd(t1v, n1, m1));

		printf("\nER evict_works=%d pmu_available=%d lines=%d bits=%d stride=%zu thrash_kib=%zu cntfrq=%llu\n",
		       evict_works, pmu_ok, lines, bits, stride, thrash_kib,
		       (unsigned long long)frq);
		printf("ER t_hit=%.2f t_miss=%.2f\n", t_hit, t_miss);
		printf("ER cal_cyc_hit=%.1f cal_cyc_miss=%.1f cal_cyc_per_line=%.2f\n",
		       cyc_hit, cyc_miss, lines ? (cyc_miss - cyc_hit) / lines : 0.0);
		printf("ER time_mean0=%.3f time_mean1=%.3f time_d=%.3f time_acc=%.1f\n",
		       m0, m1, d, acc);
		printf("ER cycle_mean0=%.1f cycle_mean1=%.1f cycle_d=%.3f\n",
		       cm0, cm1, cd);
	}
	return 0;
}
