/*
 * Set-resolved Prime+Count receiver (paired, constant duration).
 *
 * The capacity receiver contrasts a 64 KiB against a 1 KiB secure-world
 * footprint. This one invokes the same TA command (same bit, same duration) at
 * two memref offsets and images L2 refills per set. The OP-TEE world switch
 * has the same footprint in both invokes and cancels; only the physical lines
 * of the TA's buffer move. If the per-set eviction follows the offset, the
 * platform reproduces set placement.
 *
 * Needs a guest PMU (event 0x17, L2D_CACHE_REFILL) and /proc/self/pagemap to
 * bucket lines into L2 sets by physical address. The L2 geometry is read from
 * sysfs cacheinfo (see L2GeomFor).
 *
 *   ./covert_setrecv [trials] [depth] [bit] [offA] [offB] [arena_mb]
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sched.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <linux/tee.h>
#include <linux/perf_event.h>
#include "pmu_sel.h"

/* CPU the process is pinned to; selects the PMU on big.LITTLE. */
static int g_bound_cpu = 2;

#define PAGE 4096
#define LINE 64
#define MAXGROUPS 64

static const uint8_t kTaUuid[TEE_IOCTL_UUID_LEN] = {
	0x9b, 0x31, 0xf7, 0xaa, 0x32, 0xc2, 0x4d, 0x27,
	0xa2, 0x71, 0x55, 0x11, 0x00, 0x22, 0x33, 0x44
};
#define TA_WAYS 4u
#define TA_WAY_SIZE 8192u
#define TA_LINE_SIZE 64u
#define SHM_SIZE (TA_WAYS * TA_WAY_SIZE * 2u)
#define TA_CMD_INIT 0
#define TA_CMD_ATTACK 2

static int tee_fd = -1, shm_fd = -1, pmu_fd = -1, shm_id;
static uint32_t mref_off, session;
static uint8_t *shm_buf;
static volatile uint64_t sink;

static int PmuOpen(uint64_t raw)
{
	struct perf_event_attr a;
	memset(&a, 0, sizeof(a));
	a.type = PmuTypeForCpu(g_bound_cpu); a.size = sizeof(a); a.config = raw;
	a.disabled = 1; a.exclude_kernel = 0; a.exclude_hv = 1;
	pmu_fd = syscall(__NR_perf_event_open, &a, 0, -1, -1, 0);
	if (pmu_fd < 0)
		fprintf(stderr, "perf_event_open(0x%llx): %s\n",
			(unsigned long long)raw, strerror(errno));
	return pmu_fd;
}
static inline void PmuStart(void)
{
	ioctl(pmu_fd, PERF_EVENT_IOC_RESET, 0);
	ioctl(pmu_fd, PERF_EVENT_IOC_ENABLE, 0);
}
static inline uint64_t PmuStop(void)
{
	uint64_t v = 0;
	ioctl(pmu_fd, PERF_EVENT_IOC_DISABLE, 0);
	if (read(pmu_fd, &v, sizeof(v)) != sizeof(v)) v = 0;
	return v;
}
/* CPU to pin to (default 2). On big.LITTLE the cluster under test has to be
 * chosen explicitly, e.g. COVERT_CPU=6 for an RK3588 A76; give pmustat -c the
 * same CPU so the meter uses the matching PMU. */
static int CovertCpuEnv(void)
{
	const char *s = getenv("COVERT_CPU");

	return (s && *s) ? atoi(s) : 2;
}

static int BindCPU(int c)
{
	cpu_set_t set;
	long n = sysconf(_SC_NPROCESSORS_ONLN);
	if (n > 0 && c >= n) c = (int)n - 1;
	g_bound_cpu = c;
	CPU_ZERO(&set); CPU_SET(c, &set);
	if (sched_setaffinity(0, sizeof(set), &set) < 0) perror("sched_setaffinity");
	return c;
}
static uint64_t PfnOf(int fd, const void *va)
{
	uint64_t e;
	off_t off = ((uintptr_t)va / PAGE) * sizeof(uint64_t);
	if (pread(fd, &e, sizeof(e), off) != sizeof(e)) return 0;
	return (e & (1ULL << 63)) ? (e & ((1ULL << 55) - 1)) : 0;
}
static inline void Access(volatile uint8_t *p)
{
	sink += *p;
	asm volatile("dsb sy" ::: "memory");
}

static int TeeInit(void)
{
	struct tee_ioctl_version_data ver;
	struct tee_ioctl_shm_alloc_data sd;
	union {
		struct tee_ioctl_open_session_arg arg;
		uint8_t raw[sizeof(struct tee_ioctl_open_session_arg) + 64];
	} u;
	struct tee_ioctl_buf_data bd;

	tee_fd = open("/dev/tee0", O_RDWR);
	if (tee_fd < 0) { perror("open /dev/tee0"); return -1; }
	if (ioctl(tee_fd, TEE_IOC_VERSION, &ver)) { perror("VERSION"); return -1; }
	memset(&sd, 0, sizeof(sd));
	sd.size = SHM_SIZE;
	shm_fd = ioctl(tee_fd, TEE_IOC_SHM_ALLOC, &sd);
	if (shm_fd < 0) { perror("SHM_ALLOC"); return -1; }
	shm_id = sd.id;
	shm_buf = mmap(NULL, SHM_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, shm_fd, 0);
	if (shm_buf == MAP_FAILED) { perror("mmap shm"); return -1; }
	memset(shm_buf, 0x41, SHM_SIZE);
	memset(&u, 0, sizeof(u));
	memcpy(u.arg.uuid, kTaUuid, TEE_IOCTL_UUID_LEN);
	u.arg.clnt_login = TEE_IOCTL_LOGIN_PUBLIC;
	u.arg.num_params = 0;
	bd.buf_ptr = (uintptr_t)&u;
	bd.buf_len = sizeof(struct tee_ioctl_open_session_arg);
	if (ioctl(tee_fd, TEE_IOC_OPEN_SESSION, &bd)) { perror("OPEN_SESSION"); return -1; }
	if (u.arg.ret) { printf("open session ret=0x%x\n", u.arg.ret); return -1; }
	session = u.arg.session;
	return 0;
}

struct InvokeBuf {
	struct tee_ioctl_invoke_arg arg;
	struct tee_ioctl_param params[4];
};
static void Prep(struct InvokeBuf *ib, uint32_t func, uint32_t a, uint32_t b,
		 uint32_t c, int vals)
{
	memset(ib, 0, sizeof(*ib));
	ib->arg.func = func; ib->arg.session = session; ib->arg.num_params = 4;
	ib->params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT;
	ib->params[0].a = a; ib->params[0].b = b;
	ib->params[1].attr = vals ? TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INPUT
				  : TEE_IOCTL_PARAM_ATTR_TYPE_NONE;
	ib->params[1].a = c;
	ib->params[2].attr = TEE_IOCTL_PARAM_ATTR_TYPE_MEMREF_INOUT;
	ib->params[2].a = mref_off;
	ib->params[2].b = SHM_SIZE - mref_off;
	ib->params[2].c = shm_id;
	ib->params[3].attr = TEE_IOCTL_PARAM_ATTR_TYPE_NONE;
}
static int Run(struct InvokeBuf *ib)
{
	struct tee_ioctl_buf_data bd;
	bd.buf_ptr = (uintptr_t)ib; bd.buf_len = sizeof(*ib);
	if (ioctl(tee_fd, TEE_IOC_INVOKE, &bd)) { perror("INVOKE"); return -1; }
	if (ib->arg.ret) { printf("invoke ret=0x%x\n", ib->arg.ret); return -1; }
	return 0;
}


/*
 * L2 geometry from sysfs cacheinfo.
 *
 * The set index of a physical address is PA[log2(sets)+5 : 6]. With 4 KiB
 * pages, PA[11:6] is the offset within the page (64 values) and the bits above
 * come from the PFN, so there are sets/64 "page groups" and a page belongs to
 * group PFN & (groups-1). Sets and ways differ between cores (512 x 16 on a
 * Cortex-A53 with a 512 KiB L2, 1024 x 8 on an RK3588 A76), so they are read
 * and not assumed. Without cacheinfo the fallback is 512 sets x 16 ways.
 */
struct L2Geom { int sets; int ways; int groups; };

static struct L2Geom L2GeomFor(int cpu)
{
	struct L2Geom g = { 512, 16, 8 };     /* fallback: 512 KiB, 16-way */
	char path[256], buf[64];
	int idx;

	for (idx = 0; idx < 10; idx++) {
		FILE *f;
		int level = 0, sets = 0, ways = 0;

		snprintf(path, sizeof(path),
			 "/sys/devices/system/cpu/cpu%d/cache/index%d/level", cpu, idx);
		f = fopen(path, "r");
		if (!f)
			continue;
		if (fscanf(f, "%d", &level) != 1) { fclose(f); continue; }
		fclose(f);
		if (level != 2)
			continue;
		snprintf(path, sizeof(path),
			 "/sys/devices/system/cpu/cpu%d/cache/index%d/type", cpu, idx);
		f = fopen(path, "r");
		if (f) { if (!fgets(buf, sizeof(buf), f)) buf[0] = 0; fclose(f); }
		snprintf(path, sizeof(path),
			 "/sys/devices/system/cpu/cpu%d/cache/index%d/number_of_sets", cpu, idx);
		f = fopen(path, "r");
		if (!f) continue;
		if (fscanf(f, "%d", &sets) != 1) { fclose(f); continue; }
		fclose(f);
		snprintf(path, sizeof(path),
			 "/sys/devices/system/cpu/cpu%d/cache/index%d/ways_of_associativity",
			 cpu, idx);
		f = fopen(path, "r");
		if (!f) continue;
		if (fscanf(f, "%d", &ways) != 1) { fclose(f); continue; }
		fclose(f);
		if (sets > 0 && ways > 0) {
			g.sets = sets;
			g.ways = ways;
			g.groups = sets / (PAGE / LINE);
			if (g.groups < 1) g.groups = 1;
			if (g.groups > MAXGROUPS) g.groups = MAXGROUPS;
		}
		break;
	}
	return g;
}

int main(int argc, char **argv)
{
	int trials = (argc > 1) ? atoi(argv[1]) : 20;
	int depth  = (argc > 2) ? atoi(argv[2]) : 0;   /* 0: use the associativity */
	int bit    = (argc > 3) ? atoi(argv[3]) : 1;
	uint32_t offA = (argc > 4) ? (uint32_t)atoi(argv[4]) : 0;
	uint32_t offB = (argc > 5) ? (uint32_t)atoi(argv[5]) : 2048;
	int arena_mb = (argc > 6) ? atoi(argv[6]) : 32;
	size_t arena = (size_t)arena_mb * 1024 * 1024;
	int npages = (int)(arena / PAGE);
	uint8_t *buf;
	uint64_t *pfn;
	int pmfd, i, s, t, k, g, bound;
	struct L2Geom geom;
	int NGROUPS;
	struct rlimit rl = { RLIM_INFINITY, RLIM_INFINITY };
	int *cand, ncand;
	double *prof, *base;
	struct InvokeBuf ib;
	/* Window: which quarter of the page (16 line offsets) each offset falls in. */
	int winA = (int)((offA / 1024) % 4), winB = (int)((offB / 1024) % 4);

	bound = BindCPU(CovertCpuEnv());
	setrlimit(RLIMIT_MEMLOCK, &rl);
	if (TeeInit()) return 1;

	pmfd = open("/proc/self/pagemap", O_RDONLY);
	if (pmfd < 0) { perror("pagemap"); return 1; }

	buf = mmap(NULL, arena, PROT_READ | PROT_WRITE,
		   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (buf == MAP_FAILED) { perror("mmap arena"); return 1; }
	memset(buf, 1, arena);
	if (mlock(buf, arena))
		fprintf(stderr, "warning: mlock failed: %s\n", strerror(errno));

	pfn = calloc(npages, sizeof(uint64_t));
	for (i = 0; i < npages; i++)
		pfn[i] = PfnOf(pmfd, buf + (size_t)i * PAGE);

	printf("=== set-resolved Prime+Count (paired constant-duration) ===\n");
	/* Geometry of the cluster actually bound to, so the set index and the
	 * prime depth match this cache. */
	geom = L2GeomFor(bound);
	NGROUPS = geom.groups;
	if (depth <= 0)
		depth = geom.ways;
	printf("L2 geometry (cpu %d): %d sets, %d ways -> %d page groups, depth %d\n",
	       bound, geom.sets, geom.ways, NGROUPS, depth);
	printf("COVERT l2_sets=%d l2_ways=%d groups=%d depth=%d\n",
	       geom.sets, geom.ways, NGROUPS, depth);
	printf("bound to cpu %d, arena %d MiB (%d pages), depth %d, trials %d\n",
	       bound, arena_mb, npages, depth, trials);
	if (!pfn[0]) {
		printf("PAGEMAP-FAIL: no PFNs (pagemap hidden) -> set-resolved probe impossible\n");
		printf("COVERT setresolved=unavailable reason=no_pfn\n");
		return 1;
	}
	printf("pagemap OK (page0 PFN=0x%" PRIx64 ")\n", pfn[0]);
	if (PmuOpen(0x17) < 0) {
		printf("COVERT setresolved=unavailable reason=no_pmu\n");
		return 1;
	}
	printf("bit=%d, offA=%u (line %u, win %d), offB=%u (line %u, win %d)\n",
	       bit, offA, offA / 64, winA, offB, offB / 64, winB);
	printf("footprint follows offset => excess peaks at winA, dips at winB\n\n");

	Prep(&ib, TA_CMD_INIT, TA_WAYS, TA_WAY_SIZE, TA_LINE_SIZE, 1);
	if (Run(&ib)) return 1;

	cand = malloc((size_t)npages * sizeof(int));
	prof = calloc((size_t)NGROUPS * 64, sizeof(double));   /* invoke at offA */
	base = calloc((size_t)NGROUPS * 64, sizeof(double));   /* invoke at offB */

	for (g = 0; g < NGROUPS; g++) {
		ncand = 0;
		for (i = 0; i < npages && ncand < depth; i++)
			if (pfn[i] && ((int)(pfn[i] & (NGROUPS - 1))) == g)
				cand[ncand++] = i;
		if (ncand < depth) { fprintf(stderr, "group %d: only %d pages\n", g, ncand); continue; }

		for (t = 0; t < trials; t++) {
			/* reference slot: invoke at offB */
			for (s = 0; s < 64; s++)
				for (k = 0; k < depth; k++)
					Access(buf + (size_t)cand[k] * PAGE + (size_t)s * LINE);
			mref_off = offB;
			Prep(&ib, TA_CMD_ATTACK, (uint32_t)bit, 0, 0, 0);
			if (Run(&ib)) return 1;
			for (s = 0; s < 64; s++) {
				PmuStart();
				for (k = 0; k < depth; k++)
					Access(buf + (size_t)cand[k] * PAGE + (size_t)s * LINE);
				base[g * 64 + s] += (double)PmuStop();
			}
			/* measured slot: invoke at offA */
			for (s = 0; s < 64; s++)
				for (k = 0; k < depth; k++)
					Access(buf + (size_t)cand[k] * PAGE + (size_t)s * LINE);
			mref_off = offA;
			Prep(&ib, TA_CMD_ATTACK, (uint32_t)bit, 0, 0, 0);
			if (Run(&ib)) return 1;
			for (s = 0; s < 64; s++) {
				PmuStart();
				for (k = 0; k < depth; k++)
					Access(buf + (size_t)cand[k] * PAGE + (size_t)s * LINE);
				prof[g * 64 + s] += (double)PmuStop();
			}
		}
	}

	/* diff[set] = refills after the offA invoke minus after the offB invoke;
	 * the common mode cancels. */
	{
		/* Sized for the largest supported group count (MAXGROUPS). */
		double diff[MAXGROUPS * 64], m = 0, sd = 0;
		int n = NGROUPS * 64;
		double bestFollow = -1e9; int bestG = -1;
		double gwin_all[MAXGROUPS][4];

		for (i = 0; i < n; i++) {
			prof[i] /= trials; base[i] /= trials;
			diff[i] = prof[i] - base[i];
			m += diff[i];
		}
		m /= n;
		for (i = 0; i < n; i++) sd += (diff[i] - m) * (diff[i] - m);
		sd = sqrt(sd / n);

		printf("per-group mean excess (offA - offB) per 16-offset window:\n");
		printf("%6s %9s %9s %9s %9s %10s\n", "group", "w0", "w1", "w2", "w3", "follow");
		for (g = 0; g < NGROUPS; g++) {
			double q[4] = {0,0,0,0};
			int w, j;
			double follow;
			for (w = 0; w < 4; w++) {
				for (j = 0; j < 16; j++) q[w] += diff[g * 64 + w * 16 + j];
				q[w] /= 16;
				gwin_all[g][w] = q[w];
			}
			/* follow = excess in winA minus excess in winB: large and positive
			   when the eviction tracks the buffer offset. */
			follow = q[winA] - q[winB];
			printf("%6d %9.2f %9.2f %9.2f %9.2f %10.2f%s\n",
			       g, q[0], q[1], q[2], q[3], follow,
			       follow > 2 * sd ? "  <- follows" : "");
			if (follow > bestFollow) { bestFollow = follow; bestG = g; }
		}

		/* z-score of the best group's follow value against the other groups. */
		{
			double mo = 0, so = 0; int q, cnt = 0;
			for (q = 0; q < NGROUPS; q++) if (q != bestG) {
				double f = gwin_all[q][winA] - gwin_all[q][winB];
				mo += f; cnt++;
			}
			mo /= cnt;
			for (q = 0; q < NGROUPS; q++) if (q != bestG) {
				double f = gwin_all[q][winA] - gwin_all[q][winB];
				so += (f - mo) * (f - mo);
			}
			so = sqrt(so / cnt);
			printf("\nglobal mean excess %+.3f sd %.3f (should be ~0: durations match)\n", m, sd);
			printf("best-follow group=%d follow=%+.2f  z-vs-other-groups=%+.2f\n",
			       bestG, bestFollow, so > 0 ? (bestFollow - mo) / so : 0);
			printf("COVERT setresolved=ok bit=%d offA=%u offB=%u winA=%d winB=%d\n",
			       bit, offA, offB, winA, winB);
			printf("COVERT follow_delta=%.3f follow_z=%.3f global_sd=%.3f hot_group=%d\n",
			       bestFollow, so > 0 ? (bestFollow - mo) / so : 0, sd, bestG);
		}
	}
	return 0;
}
