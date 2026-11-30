/*
 * Flush+Reload probe: the single-line cache channel.
 *
 * Attacker and victim are the same normal-world process: no world switch, no
 * OP-TEE, runs on every setup. Two disjoint sets of target lines, one per
 * secret bit, each line on its own page (against next-line prefetch). Per
 * trial:
 *   1. flush both sets with DC CIVAC (legal at EL0: Linux sets SCTLR_EL1.UCI),
 *   2. the victim reads the set selected by the secret bit,
 *   3. the attacker times a pointer-chase reload of set 0.
 * Bit 0 leaves set 0 resident (fast probe); bit 1 leaves it flushed (slow).
 *
 * Timing uses CNTVCT_EL0, readable at EL0 everywhere. It is coarse, so the
 * probe times a chase over the whole set and not a single load. PMU cycles
 * (0x11) are recorded as a cross-check where available. The flush_works gate
 * compares a flushed chase with a resident one; if it is 0 the accuracy
 * printed beside it means nothing.
 *
 *   ./flushreload [bits] [lines] [seed]
 *     bits    number of secret bits to transmit  (default 200)
 *     lines   target lines per bit-set           (default 64)
 *     seed    RNG seed for a repeatable message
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
#include "pmu_sel.h"
#include <sys/ioctl.h>

#define PAGE 4096
#define MAXLINES 1024

static int perf_fd = -1;
/* CPU the process is pinned to; selects the PMU on big.LITTLE. */
static int g_bound_cpu = 2;
static volatile uint64_t sink;

/* ---------------------------------------------------------------- timing */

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

/* Clean and invalidate one line to the point of coherency. Legal at EL0
 * because Linux/arm64 sets SCTLR_EL1.UCI. A platform that ignores it shows up
 * as flush_works=0 in the calibration. */
static inline void FlushLine(const void *p)
{
	__asm__ __volatile__("dc civac, %0" :: "r"(p) : "memory");
}

static inline void Barrier(void)
{
	__asm__ __volatile__("dsb sy\n\tisb" ::: "memory");
}

/* ------------------------------------------------------------------- PMU */

static int PmuOpen(uint64_t raw)
{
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

/* Flush from a precomputed address table. Walking the chase to flush would
 * read each line just flushed and pull it back in. */
static void *g_addr[2][MAXLINES];

static inline void FlushSet(int b, int lines)
{
	int i;

	for (i = 0; i < lines; i++)
		FlushLine(g_addr[b][i]);
	__asm__ __volatile__("dsb sy\n\tisb" ::: "memory");
}

/* CPU to pin to (default 2). On big.LITTLE the cluster under test has to be
 * chosen explicitly, e.g. COVERT_CPU=6 for an RK3588 A76; give pmustat -c the
 * same CPU so the meter uses the matching PMU. */
static int CovertCpuEnv(void)
{
	const char *s = getenv("COVERT_CPU");

	return (s && *s) ? atoi(s) : 2;
}

int main(int argc, char **argv)
{
	int bits  = (argc > 1) ? atoi(argv[1]) : 200;
	int lines = (argc > 2) ? atoi(argv[2]) : 64;
	unsigned seed = (argc > 3) ? (unsigned)strtoul(argv[3], NULL, 0)
				   : (unsigned)time(NULL);
	struct Line *set[2] = { NULL, NULL };
	uint8_t *arena;
	size_t arena_sz;
	double *t0v, *t1v, *tall, *c0v, *c1v;
	uint8_t *msg;
	int i, b, n0 = 0, n1 = 0, pmu_ok;
	uint64_t frq;
	double t_hit = 0.0, t_miss = 0.0;
	int flush_works;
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

	/* One line per page, two sets: 2*lines pages. */
	arena_sz = (size_t)2 * lines * PAGE;
	arena = mmap(NULL, arena_sz, PROT_READ | PROT_WRITE,
		     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (arena == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	memset(arena, 1, arena_sz);          /* fault every page in */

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
				(arena + (size_t)(b * lines + ord[i]) * PAGE);
			struct Line *nxt = (struct Line *)
				(arena + (size_t)(b * lines +
						  ord[(i + 1) % lines]) * PAGE);
			cur->next = nxt;
		}
		set[b] = (struct Line *)(arena + (size_t)(b * lines + ord[0]) * PAGE);
		for (i = 0; i < lines; i++)
			g_addr[b][i] = arena + (size_t)(b * lines + i) * PAGE;
		free(ord);
	}

	pmu_ok = (PmuOpen(0x11) >= 0);       /* 0x11 = CPU_CYCLES */
	frq = Cntfrq();

	printf("=== Flush+Reload channel (single-line class) ===\n");
	printf("lines/set=%d bits=%d cntfrq=%llu Hz pmu_available=%d\n",
	       lines, bits, (unsigned long long)frq, pmu_ok);

	/* Calibration: does DC CIVAC evict on this platform? Compare a chase
	 * right after a flush (should miss) with a chase of a resident set (should
	 * hit). If the two are indistinguishable the platform models no cache or
	 * ignores the flush, and the channel cannot exist. */
	{
		const int cal = 32;
		double *mi = malloc(sizeof(double) * cal);
		double *hi = malloc(sizeof(double) * cal);

		for (i = 0; i < cal; i++) {
			struct Line *p; int k; uint64_t a, z;

			/* miss sample */
			FlushSet(0, lines);
			a = Cntvct();
			p = set[0];
			for (k = 0; k < lines; k++) { p = p->next; sink += (uint64_t)p; }
			z = Cntvct();
			mi[i] = (double)(z - a);

			/* hit sample: same chase, already resident */
			a = Cntvct();
			p = set[0];
			for (k = 0; k < lines; k++) { p = p->next; sink += (uint64_t)p; }
			z = Cntvct();
			hi[i] = (double)(z - a);
		}
		t_miss = Mean(mi, cal);
		t_hit  = Mean(hi, cal);
		free(mi); free(hi);
	}
	/* The flushed chase must be measurably slower than the resident one. */
	flush_works = (t_miss > t_hit * 1.15) && (t_miss - t_hit) >= 1.0;
	printf("calibration: t_miss=%.1f ticks  t_hit=%.1f ticks  flush_works=%d\n",
	       t_miss, t_hit, flush_works);
	if (!flush_works)
		printf("NOTE: flushed and resident probes are indistinguishable — this\n"
		       "      platform does not model the cache effect being measured.\n");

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

		/* 1. flush both sets (from the address table, never via the chase) */
		FlushSet(0, lines);
		FlushSet(1, lines);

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
		printf("  bit=1 (set0 still flushed      -> MISS): n=%3d mean=%9.2f sd=%8.2f\n",
		       n1, m1, Sd(t1v, n1, m1));

		printf("\nFR flush_works=%d pmu_available=%d lines=%d bits=%d cntfrq=%llu\n",
		       flush_works, pmu_ok, lines, bits, (unsigned long long)frq);
		printf("FR t_hit=%.2f t_miss=%.2f\n", t_hit, t_miss);
		printf("FR time_mean0=%.3f time_mean1=%.3f time_d=%.3f time_acc=%.1f\n",
		       m0, m1, d, acc);
		printf("FR cycle_mean0=%.1f cycle_mean1=%.1f cycle_d=%.3f\n",
		       cm0, cm1, cd);
	}
	return 0;
}
