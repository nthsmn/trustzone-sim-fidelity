/*
 * Shared-line (shared-memref residency) receiver.
 *
 * Prime+Count measures occupancy; this probe measures residency: whether the
 * secure world read a given line of the shared memref. It is an Evict+Reload
 * on shared memory against the unmodified Prime+Count sender TA, which reads
 * ~64 KiB of the buffer for bit 0 and ~1 KiB for bit 1. The buffer is
 * non-secure memory allocated by this receiver, so the TA's reads land in
 * lines the normal world can probe. Per trial: thrash a buffer several times
 * the L2 size (capacity eviction, no DC CIVAC), invoke the TA, then time a
 * dependent chase over the probe window and count L1D/L2D refills. Bit 0
 * leaves a window at 32 KiB resident (fast); bit 1 leaves it absent. The sign
 * is the opposite of Prime+Count's.
 *
 * The threat model is weaker than Prime+Count's (a buffer must be shared).
 * SL_NS_SENDER=1 replaces the TA by a normal-world sender, as a control for
 * what the world switch contributes.
 *
 * Modes (argv[1]):
 *   a1  per offset in SL_OFFS: probe cost cold, warm, after bit 0, after bit 1
 *   a2  raw alternating-bit trials at SL_OFF, every number printed
 *   a3  random bits at SL_OFF: Cohen's d and held-out accuracy
 *
 * Environment:
 *   SL_SHM_KIB    shared-memref allocation, KiB          (default 256)
 *   SL_OFF        probe window offset in bytes           (default 32768)
 *   SL_OFFS       a1 only: comma list of offsets         (default 0,8192,32768,61440,200704)
 *   SL_NPROBE     probe lines per window                 (default 64)
 *   SL_STRIDE     bytes between probe lines              (default 64)
 *   SL_THRASH_KIB eviction buffer, KiB                   (default 2048)
 *   SL_TRIALS     trials (a2 default 8, a3 default 200)
 *   SL_CONTROL    0 normal, 2 never invoke the TA
 *   SL_SEED       RNG seed
 *   SL_WARMUP     warm-up trials before measuring        (default 4)
 *   SL_VERBOSE    1: print every trial
 *   COVERT_CPU    CPU to pin to                          (default 2)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <linux/tee.h>
#include <linux/perf_event.h>

#define LINE 64

/* 9b31f7aa-32c2-4d27-a271-551100223344 in RFC4122 octet order */
static const uint8_t kTaUuid[TEE_IOCTL_UUID_LEN] = {
	0x9b, 0x31, 0xf7, 0xaa, 0x32, 0xc2, 0x4d, 0x27,
	0xa2, 0x71, 0x55, 0x11, 0x00, 0x22, 0x33, 0x44
};

#define TA_WAYS      4u
#define TA_WAY_SIZE  8192u
#define TA_LINE_SIZE 64u
#define TA_CMD_INIT   0
#define TA_CMD_ATTACK 2

#define MAX_OFFS 16

static int tee_fd = -1, shm_fd = -1;
static int pmu_l2 = -1, pmu_l1 = -1;
static int g_bound_cpu = 2;
static int shm_id;
static uint32_t session;
static uint8_t *shm_buf;
static size_t shm_size;
static volatile uint64_t sink;

/* ---------------------------------------------------------------- timing */
/* The same fenced CNTVCT_EL0 reader as evictreload.c, so tick counts from the
 * two probes are comparable. */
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

/* ------------------------------------------------------------------- PMU */
/* Opened with PERF_TYPE_RAW, without the per-cluster selection of pmu_sel.h.
 * Only two events, which stays within the programmable counters every
 * platform here implements (gem5's A53 model has six). */
static int PmuOpen(uint64_t raw)
{
	struct perf_event_attr attr;
	int fd;

	memset(&attr, 0, sizeof(attr));
	attr.type = PERF_TYPE_RAW;
	attr.size = sizeof(attr);
	attr.config = raw;
	attr.disabled = 1;
	attr.exclude_kernel = 0;   /* the world switch runs through the kernel */
	attr.exclude_hv = 1;

	fd = syscall(__NR_perf_event_open, &attr, 0, -1, -1, 0);
	if (fd < 0)
		fprintf(stderr, "perf_event_open(raw=0x%llx): %s\n",
			(unsigned long long)raw, strerror(errno));
	return fd;
}

static inline void PmuStart(void)
{
	if (pmu_l2 >= 0) {
		ioctl(pmu_l2, PERF_EVENT_IOC_RESET, 0);
		ioctl(pmu_l2, PERF_EVENT_IOC_ENABLE, 0);
	}
	if (pmu_l1 >= 0) {
		ioctl(pmu_l1, PERF_EVENT_IOC_RESET, 0);
		ioctl(pmu_l1, PERF_EVENT_IOC_ENABLE, 0);
	}
}

static inline uint64_t PmuRead(int fd)
{
	uint64_t v = 0;

	if (fd < 0)
		return 0;
	ioctl(fd, PERF_EVENT_IOC_DISABLE, 0);
	if (read(fd, &v, sizeof(v)) != sizeof(v))
		v = 0;
	return v;
}

/* ------------------------------------------------------------------- TEE */
static int TeeOpen(void)
{
	struct tee_ioctl_version_data ver;

	tee_fd = open("/dev/tee0", O_RDWR);
	if (tee_fd < 0) { perror("open /dev/tee0"); return -1; }
	if (ioctl(tee_fd, TEE_IOC_VERSION, &ver)) {
		perror("TEE_IOC_VERSION");
		return -1;
	}
	printf("TEE impl_id=%u gen_caps=0x%x\n", ver.impl_id, ver.gen_caps);
	return 0;
}

static int ShmAlloc(size_t size)
{
	struct tee_ioctl_shm_alloc_data data;

	memset(&data, 0, sizeof(data));
	data.size = size;
	shm_fd = ioctl(tee_fd, TEE_IOC_SHM_ALLOC, &data);
	if (shm_fd < 0) { perror("TEE_IOC_SHM_ALLOC"); return -1; }
	shm_id = data.id;
	/* The driver may round the size up; trust what it returns. */
	shm_size = data.size ? data.size : size;
	shm_buf = mmap(NULL, shm_size, PROT_READ | PROT_WRITE, MAP_SHARED,
		       shm_fd, 0);
	if (shm_buf == MAP_FAILED) { perror("mmap shm"); return -1; }
	memset(shm_buf, 0x41, shm_size);
	printf("shm: id=%d size=%zu va=%p\n", shm_id, shm_size, (void *)shm_buf);
	return 0;
}

static int OpenSession(void)
{
	union {
		struct tee_ioctl_open_session_arg arg;
		uint8_t raw[sizeof(struct tee_ioctl_open_session_arg) +
			    sizeof(struct tee_ioctl_param)];
	} u;
	struct tee_ioctl_buf_data bd;

	memset(&u, 0, sizeof(u));
	memcpy(u.arg.uuid, kTaUuid, TEE_IOCTL_UUID_LEN);
	u.arg.clnt_login = TEE_IOCTL_LOGIN_PUBLIC;
	u.arg.num_params = 0;
	bd.buf_ptr = (uintptr_t)&u;
	bd.buf_len = sizeof(struct tee_ioctl_open_session_arg);
	if (ioctl(tee_fd, TEE_IOC_OPEN_SESSION, &bd)) {
		perror("TEE_IOC_OPEN_SESSION");
		return -1;
	}
	if (u.arg.ret) {
		printf("open session failed: ret=0x%x origin=%u\n",
		       u.arg.ret, u.arg.ret_origin);
		return -1;
	}
	session = u.arg.session;
	printf("session=%u\n", session);
	return 0;
}

struct InvokeBuf {
	struct tee_ioctl_invoke_arg arg;
	struct tee_ioctl_param params[4];
};

static void InvokePrepare(struct InvokeBuf *ib, uint32_t func, uint32_t v0a,
			  uint32_t v0b, uint32_t v1a, int with_values)
{
	memset(ib, 0, sizeof(*ib));
	ib->arg.func = func;
	ib->arg.session = session;
	ib->arg.num_params = 4;
	ib->params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT;
	ib->params[0].a = v0a;
	ib->params[0].b = v0b;
	ib->params[1].attr = with_values
		? TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT
		: TEE_IOCTL_PARAM_ATTR_TYPE_NONE;
	ib->params[1].a = v1a;
	/* The whole allocation is passed as the memref. The TA's read loops
	 * cover 64 KiB or 1 KiB whatever the memref size, so an offset past
	 * 64 KiB is in the same mapping but outside both footprints: the
	 * "outside" control. */
	ib->params[2].attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT;
	ib->params[2].a = 0;
	ib->params[2].b = shm_size;
	ib->params[2].c = shm_id;
	ib->params[3].attr = TEE_IOCTL_PARAM_ATTR_TYPE_NONE;
}

static inline int InvokeRun(struct InvokeBuf *ib)
{
	struct tee_ioctl_buf_data bd;

	bd.buf_ptr = (uintptr_t)ib;
	bd.buf_len = sizeof(*ib);
	if (ioctl(tee_fd, TEE_IOC_INVOKE, &bd)) {
		perror("TEE_IOC_INVOKE");
		return -1;
	}
	if (ib->arg.ret) {
		printf("invoke failed: ret=0x%x origin=%u\n",
		       ib->arg.ret, ib->arg.ret_origin);
		return -1;
	}
	return 0;
}

/* Normal-world sender (SL_NS_SENDER=1): the TA's Attack() reproduced at EL0,
 * with the same counts, stride and read-only access but no SMC and no world
 * switch. Eviction, probe and statistics are unchanged, so the two arms differ
 * only in the sender's world. If this arm gives the same channel, TrustZone
 * contributes nothing to it. */
static void NsSenderAttack(uint32_t bit)
{
	volatile uint32_t dummy = 0;
	uint32_t i;

	if (!shm_buf)
		return;
	if (bit == 0)                        /* mirrors TA Attack(4)  */
		for (i = 0; i < 4096; i++)
			dummy += ((volatile uint8_t *)shm_buf)[i * 16];
	else                                 /* mirrors TA Attack(16) */
		for (i = 0; i < 64; i++)
			dummy += ((volatile uint8_t *)shm_buf)[i * 16];
	__asm__ volatile("" : : "r"(dummy) : "memory");
}

static int g_ns_sender;   /* SL_NS_SENDER=1: normal-world sender */

static int Invoke(uint32_t bit)
{
	struct InvokeBuf ib;

	if (g_ns_sender) {
		NsSenderAttack(bit);
		return 0;
	}
	InvokePrepare(&ib, TA_CMD_ATTACK, bit, 0, 0, 0);
	return InvokeRun(&ib);
}

/* ----------------------------------------------------------------- probe */
/* Eviction buffer, swept linearly at line stride as in evictreload.c: a
 * prefetcher reacting to the sweep only evicts more. The probe itself is a
 * shuffled dependent chase, where prefetch would be a confound. */
static uint8_t *g_thrash;
static size_t g_thrash_sz;

static void Thrash(void)
{
	size_t i;

	for (i = 0; i < g_thrash_sz; i += LINE)
		sink += g_thrash[i];
	Barrier();
}

/* Build a closed dependent chase of `n` lines `stride` apart, starting at
 * shm_buf+off. The pointers are stored in the shared memref itself (the TA only
 * reads it), so the probe touches exactly the bytes the TA's sweep covers. */
static void BuildWindow(size_t off, int n, size_t stride, unsigned *seed)
{
	int i, j, t;
	int *ord = malloc(sizeof(int) * n);

	for (i = 0; i < n; i++)
		ord[i] = i;
	for (i = n - 1; i > 0; i--) {
		j = rand_r(seed) % (i + 1);
		t = ord[i]; ord[i] = ord[j]; ord[j] = t;
	}
	for (i = 0; i < n; i++) {
		uint8_t *cur = shm_buf + off + (size_t)ord[i] * stride;
		uint8_t *nxt = shm_buf + off + (size_t)ord[(i + 1) % n] * stride;

		*(uint8_t **)cur = nxt;
	}
	free(ord);
	Barrier();
}

struct Probe { uint64_t ticks, l2, l1; };

/* One timed chase over the window at `off`: ticks and refill counts. */
static struct Probe ProbeWindow(size_t off, int n, size_t stride)
{
	struct Probe p;
	uint8_t *q = shm_buf + off;
	uint64_t a, z;
	int k;

	PmuStart();
	a = Cntvct();
	for (k = 0; k < n; k++)
		q = *(uint8_t **)q;
	z = Cntvct();
	sink += (uintptr_t)q;
	p.l2 = PmuRead(pmu_l2);
	p.l1 = PmuRead(pmu_l1);
	p.ticks = z - a;
	(void)stride;
	return p;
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

/* Pooled Cohen's d, the same estimator as evictreload.c and flushreload.c. */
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

static int CmpD(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;

	return (x > y) - (x < y);
}

/* Held-out decode: sweep every candidate threshold on the first half, keep the
 * best, score the second half. hi_is_zero says whether a high statistic decodes
 * to bit 0. Here it is 0: bit 0 leaves the window resident and is the low
 * class, the opposite of Prime+Count. The polarity is fixed, not learned. */
static double HeldoutAcc(const double *stat, const uint8_t *msg, int n,
			 int hi_is_zero)
{
	int split = n / 2, i, k, best = -1, testOk = 0;
	double bestThr = 0;
	double *sorted;

	if (split < 1)
		return 0;
	sorted = malloc((size_t)split * sizeof(double));
	memcpy(sorted, stat, (size_t)split * sizeof(double));
	qsort(sorted, split, sizeof(double), CmpD);

	for (i = 0; i < split; i++) {
		int ok = 0;
		double t = sorted[i];

		for (k = 0; k < split; k++) {
			int bit = hi_is_zero ? (stat[k] >= t ? 0 : 1)
					     : (stat[k] >= t ? 1 : 0);
			if (bit == msg[k])
				ok++;
		}
		if (ok > best) { best = ok; bestThr = t; }
	}
	for (k = split; k < n; k++) {
		int bit = hi_is_zero ? (stat[k] >= bestThr ? 0 : 1)
				     : (stat[k] >= bestThr ? 1 : 0);
		if (bit == msg[k])
			testOk++;
	}
	free(sorted);
	return 100.0 * testOk / (n - split);
}

/* ------------------------------------------------------------------- env */
static const char *EnvS(const char *k, const char *d)
{
	const char *s = getenv(k);

	return (s && *s) ? s : d;
}

static long EnvL(const char *k, long d)
{
	const char *s = getenv(k);

	return (s && *s) ? strtol(s, NULL, 0) : d;
}

int main(int argc, char **argv)
{
	const char *mode = (argc > 1) ? argv[1] : "a1";
	size_t shm_kib   = (size_t)EnvL("SL_SHM_KIB", 256);
	size_t off       = (size_t)EnvL("SL_OFF", 32768);
	int nprobe       = (int)EnvL("SL_NPROBE", 64);
	size_t stride    = (size_t)EnvL("SL_STRIDE", 64);
	size_t thrash_kib = (size_t)EnvL("SL_THRASH_KIB", 2048);
	int control      = (int)EnvL("SL_CONTROL", 0);
	g_ns_sender      = (int)EnvL("SL_NS_SENDER", 0);
	int verbose      = (int)EnvL("SL_VERBOSE", 0);
	int warmup       = (int)EnvL("SL_WARMUP", 4);
	unsigned seed    = (unsigned)EnvL("SL_SEED", 12345);
	int cpu          = (int)EnvL("COVERT_CPU", 2);
	int trials;
	cpu_set_t cs;
	struct InvokeBuf ib;
	long ncpu;
	uint64_t frq;

	if (!strcmp(mode, "a3"))
		trials = (int)EnvL("SL_TRIALS", 200);
	else
		trials = (int)EnvL("SL_TRIALS", 8);

	/* Pin: a migration mid-run would compare timings from different L1s. */
	ncpu = sysconf(_SC_NPROCESSORS_ONLN);
	if (ncpu > 0 && cpu >= ncpu)
		cpu = (int)ncpu - 1;
	CPU_ZERO(&cs); CPU_SET(cpu, &cs);
	if (sched_setaffinity(0, sizeof(cs), &cs) != 0) {
		perror("sched_setaffinity");
		CPU_ZERO(&cs); CPU_SET(0, &cs);
		sched_setaffinity(0, sizeof(cs), &cs);
		cpu = 0;
	}
	g_bound_cpu = cpu;

	if (TeeOpen() || ShmAlloc(shm_kib * 1024) || OpenSession())
		return 1;

	pmu_l2 = PmuOpen(0x17);        /* L2D_CACHE_REFILL */
	pmu_l1 = PmuOpen(0x03);        /* L1D_CACHE_REFILL */
	frq = Cntfrq();

	InvokePrepare(&ib, TA_CMD_INIT, TA_WAYS, TA_WAY_SIZE, TA_LINE_SIZE, 1);
	if (InvokeRun(&ib))
		return 1;

	g_thrash_sz = thrash_kib * 1024;
	g_thrash = mmap(NULL, g_thrash_sz, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (g_thrash == MAP_FAILED) { perror("mmap thrash"); return 1; }
	memset(g_thrash, 1, g_thrash_sz);   /* fault in before timing */

	printf("=== PC-v2 variant A: shared-memref residency ===\n");
	printf("SL sender=%s\n", g_ns_sender ? "NORMAL-WORLD (TrustZone control)"
	                                     : "SECURE-WORLD TA");
	printf("SL mode=%s shm_kib=%zu off=%zu nprobe=%d stride=%zu "
	       "thrash_kib=%zu trials=%d control=%d seed=%u cpu=%d\n",
	       mode, shm_kib, off, nprobe, stride, thrash_kib, trials,
	       control, seed, cpu);
	printf("SL cntfrq=%llu pmu_l2=%d pmu_l1=%d window_bytes=%zu\n",
	       (unsigned long long)frq, pmu_l2 >= 0, pmu_l1 >= 0,
	       (size_t)nprobe * stride);
	printf("SL ta_bit0_span=65521 ta_bit1_span=1009 "
	       "(bytes touched by Attack(4) / Attack(16))\n");

	/* ---------------------------------------------------------- mode a1 */
	if (!strcmp(mode, "a1")) {
		const char *offs = EnvS("SL_OFFS",
					"0,8192,32768,61440,200704");
		size_t olist[MAX_OFFS];
		int nolist = 0, i;
		char *copy = strdup(offs), *tok, *save = NULL;

		for (tok = strtok_r(copy, ",", &save);
		     tok && nolist < MAX_OFFS;
		     tok = strtok_r(NULL, ",", &save))
			olist[nolist++] = (size_t)strtoul(tok, NULL, 0);
		free(copy);

		printf("\nA1 CACHEABILITY GATE\n");
		printf("For each offset: cold = thrash only; warm = thrash then "
		       "chase twice (2nd timed); b0/b1 = thrash then invoke.\n");
		printf("%-9s %-8s %8s %8s %8s\n",
		       "offset", "cond", "ticks", "l2refill", "l1refill");

		for (i = 0; i < nolist; i++) {
			size_t o = olist[i];
			struct Probe cold, warm, b0, b1;
			int touched0, touched1;

			if (o + (size_t)nprobe * stride > shm_size) {
				printf("A1 offset=%zu SKIPPED (window past "
				       "shm_size=%zu)\n", o, shm_size);
				continue;
			}
			BuildWindow(o, nprobe, stride, &seed);
			touched0 = (o + (size_t)nprobe * stride) <= 65536;
			touched1 = (o + (size_t)nprobe * stride) <= 1024;

			Thrash();
			cold = ProbeWindow(o, nprobe, stride);

			Thrash();
			(void)ProbeWindow(o, nprobe, stride);
			warm = ProbeWindow(o, nprobe, stride);

			Thrash();
			if (Invoke(0)) return 1;
			b0 = ProbeWindow(o, nprobe, stride);

			Thrash();
			if (Invoke(1)) return 1;
			b1 = ProbeWindow(o, nprobe, stride);

			printf("%-9zu %-8s %8llu %8llu %8llu\n", o, "cold",
			       (unsigned long long)cold.ticks,
			       (unsigned long long)cold.l2,
			       (unsigned long long)cold.l1);
			printf("%-9zu %-8s %8llu %8llu %8llu\n", o, "warm",
			       (unsigned long long)warm.ticks,
			       (unsigned long long)warm.l2,
			       (unsigned long long)warm.l1);
			printf("%-9zu %-8s %8llu %8llu %8llu\n", o, "afterb0",
			       (unsigned long long)b0.ticks,
			       (unsigned long long)b0.l2,
			       (unsigned long long)b0.l1);
			printf("%-9zu %-8s %8llu %8llu %8llu\n", o, "afterb1",
			       (unsigned long long)b1.ticks,
			       (unsigned long long)b1.l2,
			       (unsigned long long)b1.l1);
			printf("A1ROW off=%zu in_b0=%d in_b1=%d "
			       "cold_t=%llu warm_t=%llu b0_t=%llu b1_t=%llu "
			       "cold_l2=%llu warm_l2=%llu b0_l2=%llu b1_l2=%llu\n",
			       o, touched0, touched1,
			       (unsigned long long)cold.ticks,
			       (unsigned long long)warm.ticks,
			       (unsigned long long)b0.ticks,
			       (unsigned long long)b1.ticks,
			       (unsigned long long)cold.l2,
			       (unsigned long long)warm.l2,
			       (unsigned long long)b0.l2,
			       (unsigned long long)b1.l2);
			fflush(stdout);
		}
		printf("A1 DONE\n");
		return 0;
	}

	/* ------------------------------------------------------- modes a2/a3 */
	if (off + (size_t)nprobe * stride > shm_size) {
		printf("SL FATAL: window [%zu,%zu) past shm_size=%zu\n",
		       off, off + (size_t)nprobe * stride, shm_size);
		return 1;
	}
	BuildWindow(off, nprobe, stride, &seed);

	{
		int i;
		uint8_t *msg = malloc(trials);
		double *tall = calloc(trials, sizeof(double));
		double *rall = calloc(trials, sizeof(double));
		double *qall = calloc(trials, sizeof(double));
		double *t0 = calloc(trials, sizeof(double));
		double *t1 = calloc(trials, sizeof(double));
		double *r0 = calloc(trials, sizeof(double));
		double *r1 = calloc(trials, sizeof(double));
		double *q0 = calloc(trials, sizeof(double));
		double *q1 = calloc(trials, sizeof(double));
		int n0 = 0, n1 = 0;

		if (!strcmp(mode, "a2"))
			for (i = 0; i < trials; i++)
				msg[i] = i & 1;   /* strict alternation */
		else
			for (i = 0; i < trials; i++)
				msg[i] = rand_r(&seed) & 1;

		for (i = 0; i < warmup; i++) {
			Thrash();
			if (control != 2 && Invoke(i & 1)) return 1;
			(void)ProbeWindow(off, nprobe, stride);
		}

		if (!strcmp(mode, "a2"))
			printf("\nA2 RAW DISCRIMINATION at off=%zu "
			       "(bit0 = window touched -> expect FAST/low refill)\n",
			       off);
		else
			printf("\nA3 STATISTICS at off=%zu control=%d\n",
			       off, control);

		for (i = 0; i < trials; i++) {
			struct Probe p;

			Thrash();
			if (control != 2 && Invoke(msg[i]))
				return 1;
			p = ProbeWindow(off, nprobe, stride);

			tall[i] = (double)p.ticks;
			rall[i] = (double)p.l2;
			qall[i] = (double)p.l1;   /* L1D refills */
			if (msg[i] == 0) {
				t0[n0] = tall[i]; r0[n0] = rall[i];
				q0[n0] = qall[i]; n0++;
			} else {
				t1[n1] = tall[i]; r1[n1] = rall[i];
				q1[n1] = qall[i]; n1++;
			}
			/* SL_VERBOSE=1 prints every trial, so that an outlier
			 * inflating the sd can be traced. */
			if (!strcmp(mode, "a2") || i < 8 || verbose)
				printf("TRIAL i=%d bit=%u ticks=%llu l2refill=%llu "
				       "l1refill=%llu\n", i, msg[i],
				       (unsigned long long)p.ticks,
				       (unsigned long long)p.l2,
				       (unsigned long long)p.l1);
			fflush(stdout);
		}

		{
			double mt0 = Mean(t0, n0), mt1 = Mean(t1, n1);
			double mr0 = Mean(r0, n0), mr1 = Mean(r1, n1);
			double mq0 = Mean(q0, n0), mq1 = Mean(q1, n1);
			double td = CohenD(t0, n0, t1, n1);
			double rd = CohenD(r0, n0, r1, n1);
			double qd = CohenD(q0, n0, q1, n1);
			double tacc = HeldoutAcc(tall, msg, trials, 0);
			double racc = HeldoutAcc(rall, msg, trials, 0);
			double qacc = HeldoutAcc(qall, msg, trials, 0);

			printf("\nL1D refills by transmitted bit (PRIMARY statistic):\n");
			printf("  bit0 (touched): n=%3d mean=%9.2f sd=%8.2f\n",
			       n0, mq0, Sd(q0, n0, mq0));
			printf("  bit1 (untouch): n=%3d mean=%9.2f sd=%8.2f\n",
			       n1, mq1, Sd(q1, n1, mq1));
			printf("L2 refills by transmitted bit:\n");
			printf("  bit0 (touched): n=%3d mean=%9.2f sd=%8.2f\n",
			       n0, mr0, Sd(r0, n0, mr0));
			printf("  bit1 (untouch): n=%3d mean=%9.2f sd=%8.2f\n",
			       n1, mr1, Sd(r1, n1, mr1));
			printf("probe ticks by transmitted bit (UNDER-RESOLVED, see A1):\n");
			printf("  bit0 (touched): n=%3d mean=%9.2f sd=%8.2f\n",
			       n0, mt0, Sd(t0, n0, mt0));
			printf("  bit1 (untouch): n=%3d mean=%9.2f sd=%8.2f\n",
			       n1, mt1, Sd(t1, n1, mt1));

			printf("\nSL mode=%s off=%zu nprobe=%d stride=%zu control=%d\n",
			       mode, off, nprobe, stride, control);
			printf("SL l1_mean0=%.3f l1_mean1=%.3f l1_d=%.3f l1_acc=%.1f\n",
			       mq0, mq1, qd, qacc);
			printf("SL refill_mean0=%.3f refill_mean1=%.3f refill_d=%.3f refill_acc=%.1f\n",
			       mr0, mr1, rd, racc);
			printf("SL time_mean0=%.3f time_mean1=%.3f time_d=%.3f time_acc=%.1f\n",
			       mt0, mt1, td, tacc);
		}
		printf("%s DONE\n", !strcmp(mode, "a2") ? "A2" : "A3");
	}
	return 0;
}
