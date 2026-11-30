/*
 * Secure-world timing-channel probe: the positive control.
 *
 * The victim is ta-timing (TA_CMD_TIMING_PIN): it compares a guess against a
 * secret byte by byte, exits on the first mismatch, charges `work` iterations
 * per matched byte and always returns TEE_SUCCESS. Only the duration of the
 * invoke depends on the length of the correct prefix. The leak is
 * architectural, so a platform with no cache model should still reproduce it.
 *
 * The per-byte work is swept, because a bare compare is lost in world-switch
 * noise everywhere. The result is min_work_90, the smallest work at which a
 * matching and a non-matching guess are told apart at >= 90 % held-out
 * accuracy. Gates: tee_available (the TA loaded) and tee_time_works (secure
 * work shows in normal-world time; measured with TA_CMD_TIMING_SPIN, which is
 * not secret-dependent and also gives the slope in ticks per iteration).
 *
 * Trials are paired back to back, which cancels slow drift, in alternating
 * order, which cancels the bias between the first and second invoke. The
 * binary embeds the secret to build the matching guess; it measures whether
 * the prefix length is distinguishable and does not search for the secret.
 *
 *   ./teetiming [trials] [maxwork]
 *     trials   paired trials per work level          (default 20)
 *     maxwork  largest per-byte work to sweep to     (default 65536)
 *   env COVERT_CPU  CPU to pin to (default 2)
 *   env TT_WORKS    comma-separated work sweep, overrides the default ladder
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

#define SHM_SIZE 4096
#define MAXWORKS 16

/* 7c9d1e55-4b3a-4f27-9e11-aa0099887766 in RFC4122 octet order */
static const uint8_t kTaUuid[TEE_IOCTL_UUID_LEN] = {
	0x7c, 0x9d, 0x1e, 0x55, 0x4b, 0x3a, 0x4f, 0x27,
	0x9e, 0x11, 0xaa, 0x00, 0x99, 0x88, 0x77, 0x66
};

/* Used to build the matching guess. Must match ta-timing/timing_ta.c. */
static const uint8_t kSecretForCalibration[] = { 0x5a, 0x17, 0xc3, 0x2e,
						 0x9b, 0x40, 0xd8, 0x61 };

#define TA_CMD_TIMING_SPIN 0
#define TA_CMD_TIMING_PIN  1
#define TA_CMD_TIMING_INFO 2

static int tee_fd = -1, shm_fd = -1, perf_fd = -1;
static int shm_id;
static uint8_t *shm_buf;
static uint32_t session;
static int g_bound_cpu = 2;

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

/* ------------------------------------------------------------------- TEE */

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
	memset(shm_buf, 0, size);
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
		       "(is 7c9d1e55-...ta in /lib/optee_armtz and tee-supplicant up?)\n",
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
			  uint32_t v0b)
{
	memset(ib, 0, sizeof(*ib));
	ib->arg.func = func;
	ib->arg.session = session;
	ib->arg.num_params = 4;

	ib->params[0].attr = TEE_IOCTL_PARAM_ATTR_TYPE_VALUE_INOUT;
	ib->params[0].a = v0a;
	ib->params[0].b = v0b;

	ib->params[1].attr = TEE_IOCTL_PARAM_ATTR_TYPE_NONE;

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

/* Time one invoke of the PIN command, with the guess already in the shm. */
static uint64_t TimedPin(uint32_t work, uint32_t len, uint64_t *cycles)
{
	struct InvokeBuf ib;
	uint64_t a, z, cy;

	InvokePrepare(&ib, TA_CMD_TIMING_PIN, work, len);
	PmuStart();
	a = Cntvct();
	if (InvokeRun(&ib) != 0) {
		PmuStop();
		return 0;
	}
	z = Cntvct();
	cy = PmuStop();
	if (cycles)
		*cycles = cy;
	return z - a;
}

static uint64_t TimedSpin(uint32_t iters)
{
	struct InvokeBuf ib;
	uint64_t a, z;

	InvokePrepare(&ib, TA_CMD_TIMING_SPIN, iters, 0);
	a = Cntvct();
	if (InvokeRun(&ib) != 0)
		return 0;
	z = Cntvct();
	return z - a;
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

/* Threshold and polarity are learned on the first half and scored on the
 * second, as in the other probes. The message alternates by construction, so
 * both classes are present in both halves. */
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

static int CovertCpuEnv(void)
{
	const char *s = getenv("COVERT_CPU");

	return (s && *s) ? atoi(s) : 2;
}

/* ------------------------------------------------------------------ main */

int main(int argc, char **argv)
{
	int trials   = (argc > 1) ? atoi(argv[1]) : 20;
	uint32_t maxwork = (argc > 2) ? (uint32_t)strtoul(argv[2], NULL, 0) : 65536;
	uint32_t works[MAXWORKS];
	int nworks = 0;
	uint32_t secret_len = 0;
	int i, w, pmu_ok;
	uint64_t frq;
	cpu_set_t cs;
	struct InvokeBuf ib;
	double spin_t[6];
	const uint32_t spin_iters[6] = { 0, 1000, 4000, 16000, 64000, 256000 };
	int tee_time_works = 0;
	double slope = 0.0;
	uint32_t min_work_90 = 0;

	if (trials < 4) trials = 4;

	g_bound_cpu = CovertCpuEnv();
	CPU_ZERO(&cs); CPU_SET(g_bound_cpu, &cs);
	if (sched_setaffinity(0, sizeof(cs), &cs) != 0) {
		CPU_ZERO(&cs); CPU_SET(0, &cs);
		sched_setaffinity(0, sizeof(cs), &cs);
		g_bound_cpu = 0;
	}

	/* Work ladder: powers of four up to maxwork, or TT_WORKS if given. */
	{
		const char *env = getenv("TT_WORKS");

		if (env && *env) {
			char *copy = strdup(env), *tok, *save = NULL;

			for (tok = strtok_r(copy, ",", &save);
			     tok && nworks < MAXWORKS;
			     tok = strtok_r(NULL, ",", &save))
				works[nworks++] = (uint32_t)strtoul(tok, NULL, 0);
			free(copy);
		} else {
			uint32_t v = 64;

			while (v <= maxwork && nworks < MAXWORKS) {
				works[nworks++] = v;
				v *= 4;
			}
		}
	}

	pmu_ok = (PmuOpen(0x11) >= 0);
	frq = Cntfrq();

	printf("=== Secure-world TIMING channel (architectural, not cache) ===\n");
	printf("cpu=%d cntfrq=%llu Hz pmu_available=%d trials=%d\n",
	       g_bound_cpu, (unsigned long long)frq, pmu_ok, trials);

	if (TeeOpen() != 0 || ShmAlloc(SHM_SIZE) != 0 || OpenSession() != 0) {
		printf("TT tee_available=0 — no TEE, no row\n");
		return 1;
	}

	/* Secret length from the TA (never the value). */
	InvokePrepare(&ib, TA_CMD_TIMING_INFO, 0, 0);
	if (InvokeRun(&ib) == 0)
		secret_len = ib.params[0].a;
	if (!secret_len || secret_len > sizeof(kSecretForCalibration))
		secret_len = (uint32_t)sizeof(kSecretForCalibration);
	printf("secret_len=%u\n", secret_len);

	/* Gate: does secure-world work show up in normal-world time?
	 * TA_CMD_TIMING_SPIN is not secret-dependent, so this separates a dead
	 * clock from a dead channel. Median of 3 per point against outliers. */
	printf("\nspin calibration (not secret-dependent):\n");
	for (i = 0; i < 6; i++) {
		double s[3];
		int k;

		for (k = 0; k < 3; k++)
			s[k] = (double)TimedSpin(spin_iters[i]);
		/* median of 3 */
		if (s[0] > s[1]) { double t = s[0]; s[0] = s[1]; s[1] = t; }
		if (s[1] > s[2]) { double t = s[1]; s[1] = s[2]; s[2] = t; }
		if (s[0] > s[1]) { double t = s[0]; s[0] = s[1]; s[1] = t; }
		spin_t[i] = s[1];
		printf("  iters=%7u  invoke=%8.0f ticks\n", spin_iters[i], spin_t[i]);
	}
	if (spin_iters[5] > spin_iters[0])
		slope = (spin_t[5] - spin_t[0]) /
			(double)(spin_iters[5] - spin_iters[0]);
	/* The largest spin must be clearly above the empty invoke. */
	tee_time_works = (spin_t[5] > spin_t[0] * 1.15) &&
			 (spin_t[5] - spin_t[0]) >= 2.0;
	printf("TT slope_ticks_per_iter=%.6f spin_empty=%.0f spin_max=%.0f "
	       "tee_time_works=%d\n", slope, spin_t[0], spin_t[5], tee_time_works);
	if (!tee_time_works)
		printf("NOTE: secure-world work does not show up in normal-world time —\n"
		       "      the channel result below is not interpretable.\n");

	/* The channel: paired trials in alternating order. A pair is one bad
	 * guess (wrong first byte, no spin) and one good guess (full correct
	 * prefix, secret_len spins), timed back to back. */
	printf("\nchannel sweep (paired, order-alternated):\n");
	printf("  %10s %12s %12s %10s %8s %10s\n",
	       "work", "mean_bad", "mean_good", "d", "acc%", "delta");
	for (w = 0; w < nworks; w++) {
		double *bad  = malloc(sizeof(double) * trials);
		double *good = malloc(sizeof(double) * trials);
		double *all  = malloc(sizeof(double) * trials * 2);
		uint8_t *msg = malloc(trials * 2);
		int nall = 0;
		double mb, mg, d, acc;

		for (i = 0; i < trials; i++) {
			uint64_t tb, tg;
			int good_first = (i & 1);

			/* Good guess: the full correct prefix. */
			memcpy(shm_buf, kSecretForCalibration, secret_len);
			if (good_first)
				tg = TimedPin(works[w], secret_len, NULL);

			/* Bad guess: first byte wrong, so the TA exits before any spin. */
			memcpy(shm_buf, kSecretForCalibration, secret_len);
			shm_buf[0] = (uint8_t)(kSecretForCalibration[0] ^ 0xff);
			tb = TimedPin(works[w], secret_len, NULL);

			if (!good_first) {
				memcpy(shm_buf, kSecretForCalibration, secret_len);
				tg = TimedPin(works[w], secret_len, NULL);
			}

			bad[i]  = (double)tb;
			good[i] = (double)tg;
			/* msg=1 is the correct prefix (expected slower). */
			all[nall] = (double)tb; msg[nall] = 0; nall++;
			all[nall] = (double)tg; msg[nall] = 1; nall++;
		}

		mb  = Mean(bad, trials);
		mg  = Mean(good, trials);
		d   = CohenD(good, trials, bad, trials);
		acc = HeldoutAcc(all, msg, nall);

		printf("  %10u %12.1f %12.1f %10.3f %8.1f %10.1f\n",
		       works[w], mb, mg, d, acc, mg - mb);
		printf("TT work=%u mean_bad=%.1f mean_good=%.1f d=%.3f acc=%.1f delta=%.1f\n",
		       works[w], mb, mg, d, acc, mg - mb);

		if (!min_work_90 && acc >= 90.0)
			min_work_90 = works[w];

		free(bad); free(good); free(all); free(msg);
	}

	printf("\nTT tee_available=1 pmu_available=%d tee_time_works=%d secret_len=%u cntfrq=%llu\n",
	       pmu_ok, tee_time_works, secret_len, (unsigned long long)frq);
	printf("TT slope_ticks_per_iter=%.6f\n", slope);
	printf("TT min_work_90=%u\n", min_work_90);
	return 0;
}
