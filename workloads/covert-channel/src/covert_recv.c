/*
 * Userspace Prime+Count receiver, after Cho et al., "Prime+Count: Novel
 * Cross-world Covert Channels on ARM TrustZone" (ACSAC 2018).
 *
 * Primes an L2-sized working set with a randomised pointer chase, invokes the
 * sender TA through raw /dev/tee0 ioctls (no libteec), then probes and reads
 * L2D_CACHE_REFILL. The sender's bit-0 footprint (64 KiB) evicts more primed
 * lines than its bit-1 footprint (1 KiB).
 *
 * The PMU open is not fatal: without a cache-refill PMU (QEMU TCG, gem5
 * atomic) the run continues and reports pmu_available=0. The wall time of the
 * probe chase is recorded as a second, timing-only channel. Results are
 * printed as "COVERT key=value" lines for the harness.
 *
 *   ./covert_recv [kib] [bits] [level] [control] [seed]
 *     kib      primed working-set size in KiB   (default 448, for a 512 KiB L2)
 *     bits     number of bits to transmit       (default 200)
 *     level    1 = L1D (event 0x03), 2 = L2 (event 0x17, default)
 *     control  0 = normal, 1 = TA pinned to bit 0, 2 = TA never invoked,
 *              3 = TA pinned to bit 1 (1 and 3 serve the gem5-stats oracle)
 *     seed     optional RNG seed for a repeatable random message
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
#include "pmu_sel.h"

#define LINE 64

/* 9b31f7aa-32c2-4d27-a271-551100223344 in RFC4122 octet order */
static const uint8_t kTaUuid[TEE_IOCTL_UUID_LEN] = {
	0x9b, 0x31, 0xf7, 0xaa, 0x32, 0xc2, 0x4d, 0x27,
	0xa2, 0x71, 0x55, 0x11, 0x00, 0x22, 0x33, 0x44
};

/* Must match what the sender TA expects: ways=4, way_size=8192, line=64, i.e.
 * a 64 KiB shared buffer. */
#define TA_WAYS      4u
#define TA_WAY_SIZE  8192u
#define TA_LINE_SIZE 64u
#define SHM_SIZE     (TA_WAYS * TA_WAY_SIZE * 2u)   /* 64 KiB */

#define TA_CMD_INIT   0
#define TA_CMD_ATTACK 2

static int tee_fd = -1, shm_fd = -1, pmu_fd = -1;
/* CPU the process is pinned to; selects the PMU on big.LITTLE. */
static int g_bound_cpu = 2;
static int shm_id;
static uint32_t session;
static uint8_t *shm_buf;
static volatile uint64_t sink;

/* ------------------------------------------------------------------ PMU */

/* Returns the fd, or -1 on failure. Not fatal: the caller continues with
 * pmu_available=0. */
static int PmuOpen(uint64_t raw)
{
	struct perf_event_attr attr;

	memset(&attr, 0, sizeof(attr));
	attr.type = PmuTypeForCpu(g_bound_cpu);
	attr.size = sizeof(attr);
	attr.config = raw;
	attr.disabled = 1;
	attr.exclude_kernel = 0;   /* the world switch runs through the kernel */
	attr.exclude_hv = 1;

	pmu_fd = syscall(__NR_perf_event_open, &attr, 0, -1, -1, 0);
	if (pmu_fd < 0)
		fprintf(stderr, "perf_event_open(raw=0x%llx): %s\n",
			(unsigned long long)raw, strerror(errno));
	return pmu_fd;
}

static inline void PmuStart(void)
{
	if (pmu_fd < 0)
		return;
	ioctl(pmu_fd, PERF_EVENT_IOC_RESET, 0);
	ioctl(pmu_fd, PERF_EVENT_IOC_ENABLE, 0);
}

static inline uint64_t PmuStop(void)
{
	uint64_t v = 0;

	if (pmu_fd < 0)
		return 0;
	ioctl(pmu_fd, PERF_EVENT_IOC_DISABLE, 0);
	if (read(pmu_fd, &v, sizeof(v)) != sizeof(v))
		v = 0;
	return v;
}

/* ------------------------------------------------------------------ TEE */

static int TeeOpen(void)
{
	struct tee_ioctl_version_data ver;

	tee_fd = open("/dev/tee0", O_RDWR);
	if (tee_fd < 0) {
		perror("open /dev/tee0");
		return -1;
	}
	if (ioctl(tee_fd, TEE_IOC_VERSION, &ver)) {
		perror("TEE_IOC_VERSION");
		return -1;
	}
	printf("TEE impl_id=%u impl_caps=%u gen_caps=0x%x\n",
	       ver.impl_id, ver.impl_caps, ver.gen_caps);
	return 0;
}

static int ShmAlloc(size_t size)
{
	struct tee_ioctl_shm_alloc_data data;

	memset(&data, 0, sizeof(data));
	data.size = size;

	shm_fd = ioctl(tee_fd, TEE_IOC_SHM_ALLOC, &data);
	if (shm_fd < 0) {
		perror("TEE_IOC_SHM_ALLOC");
		return -1;
	}
	shm_id = data.id;

	shm_buf = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
	if (shm_buf == MAP_FAILED) {
		perror("mmap shm");
		return -1;
	}
	memset(shm_buf, 0x41, size);
	printf("shm: id=%d size=%zu at %p\n", shm_id, size, (void *)shm_buf);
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
		printf("open session failed: ret=0x%x origin=%u "
		       "(is the TA in /lib/optee_armtz and tee-supplicant up?)\n",
		       u.arg.ret, u.arg.ret_origin);
		return -1;
	}
	session = u.arg.session;
	printf("session opened: %u\n", session);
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

	ib->params[2].attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT;
	ib->params[2].a = 0;             /* offset */
	ib->params[2].b = SHM_SIZE;      /* size   */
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

/* ---------------------------------------------------------------- probe */

/* CPU to pin to (default 2). On big.LITTLE the cluster under test has to be
 * chosen explicitly, e.g. COVERT_CPU=6 for an RK3588 A76; give pmustat -c the
 * same CPU so the meter uses the matching PMU. */
static int CovertCpuEnv(void)
{
	const char *s = getenv("COVERT_CPU");

	return (s && *s) ? atoi(s) : 2;
}

/* Pin to one core so prime and probe share the same L1/L2. The CPU id is
 * clamped to the number of online CPUs. */
static int BindCPU(int cpuid)
{
	cpu_set_t set;
	long ncpu = sysconf(_SC_NPROCESSORS_ONLN);

	if (ncpu > 0 && cpuid >= ncpu)
		cpuid = (int)ncpu - 1;
	CPU_ZERO(&set);
	CPU_SET(cpuid, &set);
	if (sched_setaffinity(0, sizeof(set), &set) < 0) {
		perror("sched_setaffinity");
		return -1;
	}
	g_bound_cpu = cpuid;
	return cpuid;
}

static void BuildChase(uint8_t *buf, int nlines)
{
	int i, j, t;
	int *perm = malloc((size_t)nlines * sizeof(int));

	for (i = 0; i < nlines; i++)
		perm[i] = i;
	for (i = nlines - 1; i > 0; i--) {
		j = rand() % (i + 1);
		t = perm[i]; perm[i] = perm[j]; perm[j] = t;
	}
	for (i = 0; i < nlines; i++)
		*(uint8_t **)(buf + (size_t)perm[i] * LINE) =
			buf + (size_t)perm[(i + 1) % nlines] * LINE;
	free(perm);
}

static inline void Chase(uint8_t *start, int nlines)
{
	uint8_t *p = start;
	int i;

	for (i = 0; i < nlines; i++)
		p = *(uint8_t **)p;
	sink += (uintptr_t)p;
	asm volatile("dsb sy" ::: "memory");
}

static inline uint64_t NowNs(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

static int CmpD(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

static double Mean(const double *v, int n)
{
	double s = 0;
	int i;
	for (i = 0; i < n; i++)
		s += v[i];
	return n ? s / n : 0;
}

static double Sd(const double *v, int n, double m)
{
	double s = 0;
	int i;
	for (i = 0; i < n; i++)
		s += (v[i] - m) * (v[i] - m);
	return n ? sqrt(s / n) : 0;
}

/* Tie-break direction for HeldoutAcc: nonzero when a high statistic is
 * expected to decode to bit 0 (bit 0's larger footprint gives more refills and
 * a slower probe). */
static inline int bestPolHint(int hi_is_zero)
{
	return hi_is_zero ? 1 : 0;
}

/* Held-out decode: learn threshold and polarity on the first half of the
 * message, score the second half.
 *
 * The polarity is learned and not assumed, so a channel whose sign is inverted
 * still decodes instead of reading as chance. It is chosen on the calibration
 * half only, so the estimate stays held out. `hi_is_zero` only breaks ties, so
 * a flat statistic reports the expected direction. The learned direction is
 * returned through `learned_hi_is_zero` (may be NULL). */
static double HeldoutAcc(const double *stat, const uint8_t *msg, int n,
			 int hi_is_zero, int *learned_hi_is_zero)
{
	int split = n / 2, i, k, best = -1, testOk = 0;
	double bestThr = 0;
	int bestPol = hi_is_zero ? 1 : 0;
	int pol;
	double *sorted;

	if (split < 1) {
		if (learned_hi_is_zero)
			*learned_hi_is_zero = bestPol;
		return 0;
	}
	sorted = malloc((size_t)split * sizeof(double));
	memcpy(sorted, stat, (size_t)split * sizeof(double));
	qsort(sorted, split, sizeof(double), CmpD);

	/* Sweep threshold x polarity on the calibration half. The hint wins
	 * ties because `>` (not `>=`) keeps the first best seen. */
	for (pol = 0; pol < 2; pol++) {
		int p = pol ? !bestPolHint(hi_is_zero) : bestPolHint(hi_is_zero);

		for (i = 0; i < split; i++) {
			int ok = 0;
			double t = sorted[i];

			for (k = 0; k < split; k++) {
				int bit = p ? (stat[k] >= t ? 0 : 1)
					    : (stat[k] >= t ? 1 : 0);
				if (bit == msg[k])
					ok++;
			}
			if (ok > best) { best = ok; bestThr = t; bestPol = p; }
		}
	}
	for (k = split; k < n; k++) {
		int bit = bestPol ? (stat[k] >= bestThr ? 0 : 1)
				  : (stat[k] >= bestThr ? 1 : 0);
		if (bit == msg[k])
			testOk++;
	}
	free(sorted);
	if (learned_hi_is_zero)
		*learned_hi_is_zero = bestPol;
	return 100.0 * testOk / (n - split);
}

static double CohenD(const double *a, int na, const double *b, int nb)
{
	double ma = Mean(a, na), mb = Mean(b, nb);
	double sa = Sd(a, na, ma), sb = Sd(b, nb, mb);
	double pooled = sqrt((sa * sa + sb * sb) / 2);
	return pooled > 0 ? (ma - mb) / pooled : 0;
}

int main(int argc, char **argv)
{
	int kib   = (argc > 1) ? atoi(argv[1]) : 448;
	int nbits = (argc > 2) ? atoi(argv[2]) : 200;
	int level = (argc > 3) ? atoi(argv[3]) : 2;
	int control = (argc > 4) ? atoi(argv[4]) : 0;
	size_t bytes = (size_t)kib * 1024;
	int nlines = (int)(bytes / LINE);
	int pmu_ok, i, n0 = 0, n1 = 0;
	uint8_t *buf, *msg;
	double *r0, *r1, *rall;   /* refills */
	double *t0, *t1, *tall;   /* probe times */
	double elapsed;
	uint64_t start_ns, end_ns;
	struct InvokeBuf ib;
	int bound;

	bound = BindCPU(CovertCpuEnv());
	printf("bound to cpu %d\n", bound);
	srand(argc > 5 ? (unsigned)atoi(argv[5])
			: (unsigned)(time(NULL) ^ (getpid() << 16)));

	if (TeeOpen() || ShmAlloc(SHM_SIZE) || OpenSession())
		return 1;

	pmu_ok = (PmuOpen(level == 1 ? 0x03 : 0x17) >= 0);

	InvokePrepare(&ib, TA_CMD_INIT, TA_WAYS, TA_WAY_SIZE, TA_LINE_SIZE, 1);
	if (InvokeRun(&ib))
		return 1;
	printf("TA initialised (ways=%u way_size=%u line=%u shm=%u bytes)\n\n",
	       TA_WAYS, TA_WAY_SIZE, TA_LINE_SIZE, SHM_SIZE);

	buf = mmap(NULL, bytes, PROT_READ | PROT_WRITE,
		   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (buf == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	memset(buf, 1, bytes);
	BuildChase(buf, nlines);

	msg  = malloc(nbits);
	r0   = calloc(nbits, sizeof(double));
	r1   = calloc(nbits, sizeof(double));
	rall = calloc(nbits, sizeof(double));
	t0   = calloc(nbits, sizeof(double));
	t1   = calloc(nbits, sizeof(double));
	tall = calloc(nbits, sizeof(double));
	for (i = 0; i < nbits; i++)
		msg[i] = rand() & 1;

	printf("=== simulation Prime+Count ===\n");
	printf("level=L%d event=0x%02x  working set=%d KiB (%d lines)  bits=%d  cpu=%d\n",
	       level, level == 1 ? 0x03 : 0x17, kib, nlines, nbits, bound);
	printf("pmu_available=%d\n", pmu_ok);
	printf("bit 0 -> TA reads 64 KiB (expect MANY refills / slower probe)\n");
	printf("bit 1 -> TA reads  1 KiB (expect FEW  refills / faster probe)\n");
	if (control == 1)
		printf("CONTROL 1: TA always sent bit 0 -- expect ~50%%\n");
	else if (control == 2)
		printf("CONTROL 2: TA never invoked -- expect ~50%%\n");
	else if (control == 3)
		printf("CONTROL 3: TA always sent bit 1 -- expect ~50%%\n");
	printf("\n");

	start_ns = NowNs();
	for (i = 0; i < nbits; i++) {
		uint64_t refills, pt0, pt1;
		/* Controls 1 and 3 pin the bit to 0 or 1, so the gem5-stats oracle
		   can compare the simulator's own L2 misses between conditions. */
		uint32_t taBit = msg[i];
		if (control == 1)
			taBit = 0;
		else if (control == 3)
			taBit = 1;

		InvokePrepare(&ib, TA_CMD_ATTACK, taBit, 0, 0, 0);

		Chase(buf, nlines);              /* prime */
		if (control != 2 && InvokeRun(&ib))
			return 1;
		PmuStart();
		pt0 = NowNs();
		Chase(buf, nlines);              /* probe */
		pt1 = NowNs();
		refills = PmuStop();

		rall[i] = (double)refills;
		tall[i] = (double)(pt1 - pt0);
		if (msg[i] == 0) {
			r0[n0] = rall[i]; t0[n0] = tall[i]; n0++;
		} else {
			r1[n1] = rall[i]; t1[n1] = tall[i]; n1++;
		}

		if (i < 8)
			printf("[%2d] bit=%u refills=%llu probe_ns=%llu\n",
			       i, msg[i], (unsigned long long)refills,
			       (unsigned long long)(pt1 - pt0));
	}
	end_ns = NowNs();
	elapsed = (end_ns - start_ns) / 1e9;

	{
		double rm0 = Mean(r0, n0), rm1 = Mean(r1, n1);
		double tm0 = Mean(t0, n0), tm1 = Mean(t1, n1);
		double rd  = CohenD(r0, n0, r1, n1);
		double td  = CohenD(t0, n0, t1, n1);
		int rpol = 1, tpol = 1;
		double racc = HeldoutAcc(rall, msg, nbits, 1, &rpol);
		double tacc = HeldoutAcc(tall, msg, nbits, 1, &tpol);

		printf("\nrefills by transmitted bit:\n");
		printf("  bit=0: n=%3d mean=%9.1f sd=%8.1f\n", n0, rm0, Sd(r0, n0, rm0));
		printf("  bit=1: n=%3d mean=%9.1f sd=%8.1f\n", n1, rm1, Sd(r1, n1, rm1));
		printf("probe time (ns) by transmitted bit:\n");
		printf("  bit=0: n=%3d mean=%9.1f sd=%8.1f\n", n0, tm0, Sd(t0, n0, tm0));
		printf("  bit=1: n=%3d mean=%9.1f sd=%8.1f\n", n1, tm1, Sd(t1, n1, tm1));

		/* Summary for the harness (parsed by the meta.toml regexes). */
		printf("\nCOVERT pmu_available=%d\n", pmu_ok);
		/* Decode polarity learned on the calibration half. 1 is the
		 * expected direction (bit 0 gives more refills and a slower
		 * probe); 0 means the channel is inverted. */
		printf("COVERT refill_polarity=%d time_polarity=%d\n", rpol, tpol);
		printf("COVERT event=0x%02x level=L%d kib=%d bits=%d control=%d\n",
		       level == 1 ? 0x03 : 0x17, level, kib, nbits, control);
		printf("COVERT refill_mean0=%.3f refill_mean1=%.3f refill_d=%.3f refill_acc=%.1f\n",
		       rm0, rm1, rd, racc);
		printf("COVERT time_mean0=%.1f time_mean1=%.1f time_d=%.3f time_acc=%.1f\n",
		       tm0, tm1, td, tacc);
		printf("COVERT throughput_bps=%.1f\n",
		       elapsed > 0 ? nbits / elapsed : 0.0);
	}

	return 0;
}
