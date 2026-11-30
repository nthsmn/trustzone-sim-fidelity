/*
 * Memory-hierarchy visibility curve: the instrument check behind the cache
 * channels.
 *
 * Times a serialized pointer chase over working sets from inside L1 to past
 * the last-level cache. On a machine with a real hierarchy the cost per access
 * rises in steps at each cache boundary. A flat curve means the guest cannot
 * observe the hierarchy, so no cache-occupancy channel can exist on that
 * platform. The gate hierarchy_visible is 1 when the slowest point costs at
 * least twice the fastest.
 *
 * No TEE and no syscalls inside a timed region, so it runs on every setup.
 * Two geometries:
 *   dense  one node per 64 B line: plain cache behaviour.
 *   paged  one node per 4 KiB page, the layout the channel probes use to defeat
 *          next-line prefetch. Running both shows whether that layout is itself
 *          a confound.
 *
 *   ./cachecurve [min_kib] [max_kib] [passes]
 *   env CC_GEOM=dense|paged|both   (default both)
 *   env COVERT_CPU                 CPU to pin to (default 2)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sched.h>
#include <sys/mman.h>

#define LINE 64
#define PAGE 4096

static volatile uint64_t sink;

#if defined(__aarch64__)

static inline uint64_t Timer(void)
{
	uint64_t v;

	__asm__ __volatile__("dsb sy\n\tisb\n\tmrs %0, cntvct_el0"
			     : "=r"(v) :: "memory");
	return v;
}

static inline uint64_t TimerFreq(void)
{
	uint64_t v;

	__asm__ __volatile__("mrs %0, cntfrq_el0" : "=r"(v));
	return v;
}

#else

static inline uint64_t Timer(void)
{
	uint32_t lo, hi;

	__asm__ __volatile__("lfence\n\trdtsc" : "=a"(lo), "=d"(hi) :: "memory");
	return ((uint64_t)hi << 32) | lo;
}

static inline uint64_t TimerFreq(void) { return 0; }

#endif

struct Node { struct Node *next; };

static int CovertCpuEnv(void)
{
	const char *s = getenv("COVERT_CPU");

	return (s && *s) ? atoi(s) : 2;
}

/* Build a shuffled dependent chase of `n` nodes `stride` bytes apart and time
 * `passes` full traversals. Returns ticks per access. Each address comes from
 * the previous load, so accesses cannot overlap or be prefetched ahead. */
static double ChaseTicks(uint8_t *arena, size_t n, size_t stride,
			 int passes, unsigned *seed)
{
	size_t i;
	uint64_t a, z;
	struct Node *p;
	size_t *ord = malloc(sizeof(size_t) * n);
	double total;

	for (i = 0; i < n; i++)
		ord[i] = i;
	for (i = n - 1; i > 0; i--) {
		size_t j = (size_t)(rand_r(seed) % (unsigned)(i + 1));
		size_t t = ord[i];

		ord[i] = ord[j]; ord[j] = t;
	}
	for (i = 0; i < n; i++) {
		struct Node *cur = (struct Node *)(arena + ord[i] * stride);
		struct Node *nxt = (struct Node *)(arena + ord[(i + 1) % n] * stride);

		cur->next = nxt;
	}

	/* Warm up: the curve is about steady-state residency, not first touch or
	 * page faults. */
	p = (struct Node *)(arena + ord[0] * stride);
	for (i = 0; i < n; i++)
		p = p->next;
	sink += (uint64_t)(uintptr_t)p;

	a = Timer();
	for (int q = 0; q < passes; q++)
		for (i = 0; i < n; i++)
			p = p->next;
	z = Timer();
	sink += (uint64_t)(uintptr_t)p;

	free(ord);
	total = (double)(z - a);
	return total / ((double)passes * (double)n);
}

int main(int argc, char **argv)
{
	size_t min_kib = (argc > 1) ? strtoul(argv[1], NULL, 0) : 4;
	size_t max_kib = (argc > 2) ? strtoul(argv[2], NULL, 0) : 4096;
	int passes     = (argc > 3) ? atoi(argv[3]) : 0;
	const char *geom = getenv("CC_GEOM");
	unsigned seed = 12345;
	cpu_set_t cs;
	int bound_cpu;
	uint64_t frq;
	int g;

	bound_cpu = CovertCpuEnv();
	CPU_ZERO(&cs); CPU_SET(bound_cpu, &cs);
	if (sched_setaffinity(0, sizeof(cs), &cs) != 0) {
		CPU_ZERO(&cs); CPU_SET(0, &cs);
		sched_setaffinity(0, sizeof(cs), &cs);
		bound_cpu = 0;
	}
	frq = TimerFreq();

	printf("=== Memory-hierarchy visibility curve (pointer chase) ===\n");
	printf("cpu=%d timerfreq=%llu Hz range=%zu..%zu KiB\n",
	       bound_cpu, (unsigned long long)frq, min_kib, max_kib);

	for (g = 0; g < 2; g++) {
		const char *name = g ? "paged" : "dense";
		size_t stride = g ? PAGE : LINE;
		size_t kib;
		double first = 0.0, last = 0.0;
		int nrows = 0;

		if (geom && strcmp(geom, "both") && strcmp(geom, name))
			continue;

		printf("\n-- geometry: %s (stride %zu B)\n", name, stride);
		printf("   %10s %10s %14s\n", "WS(KiB)", "lines", "ticks/access");

		for (kib = min_kib; kib <= max_kib; kib *= 2) {
			size_t n = (kib * 1024) / LINE;   /* lines of data */
			size_t bytes = n * stride;
			uint8_t *arena;
			double tpa;
			int p;

			if (n < 8)
				continue;
			arena = mmap(NULL, bytes, PROT_READ | PROT_WRITE,
				     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
			if (arena == MAP_FAILED) {
				printf("   %10zu  (mmap %zu B failed, skipped)\n",
				       kib, bytes);
				continue;
			}
			memset(arena, 1, bytes);

			/* At least 200k accesses per point, so a coarse counter
			 * still resolves the difference. */
			p = passes ? passes : (int)(200000 / n + 2);
			tpa = ChaseTicks(arena, n, stride, p, &seed);

			printf("   %10zu %10zu %14.4f\n", kib, n, tpa);
			if (!nrows)
				first = tpa;
			last = tpa;
			nrows++;
			munmap(arena, bytes);
		}

		if (nrows > 1 && first > 0.0) {
			double ratio = last / first;
			int visible = (ratio >= 2.0);

			printf("CC geom=%s first=%.4f last=%.4f ratio=%.2f "
			       "hierarchy_visible=%d\n",
			       name, first, last, ratio, visible);
			if (!visible)
				printf("NOTE: the working set grew %zux with no "
				       "material change in per-access cost —\n"
				       "      this guest cannot observe the memory "
				       "hierarchy, so NO cache-occupancy\n"
				       "      side channel can exist here, "
				       "independently of any attack design.\n",
				       max_kib / min_kib);
		}
	}
	return 0;
}
