/*
 * pmustat: a small perf_event_open PMU meter for the benchmark harness.
 *
 * The guest rootfs is BusyBox-only (no perf), so a static perf_event_open
 * binary is the one uniform way to read hardware counters in the guest on
 * every platform. It wraps a child command and reports a fixed set of ARMv8
 * PMUv3 counts around it.
 *
 *   pmustat [-c CPU] [-e 0x11,0x08,...] -- <cmd> [args...]
 *   pmustat <cmd> [args...]                 (no --: all args are the command)
 *
 * Counters attach to the child with inherit=1, so threads and grandchildren
 * are included. Each event is an independent perf fd read with
 * TOTAL_TIME_ENABLED/RUNNING: when more events are requested than there are
 * hardware counters, the kernel time-multiplexes them and the count is rescaled
 * by enabled/running. That factor is printed as mult; mult > 1 marks an
 * extrapolated count. Without a PMU (QEMU TCG, gem5 atomic) the opens fail,
 * pmu_available=0 is printed and the child still runs.
 *
 * Output, printed after the child exits and parsed by the meta.toml regexes:
 *   PMU pmu_available=<0|1>
 *   PMU name=<NAME> code=0x<nn> count=<u64|NA> raw=<u64> mult=<f>   (per event)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <linux/perf_event.h>
#include "pmu_sel.h"

/* ARMv8 PMUv3 event codes. Cycles (0x11) uses the dedicated cycle counter; the
 * other seven share the programmable counters (six on a Cortex-A53), so the
 * default set multiplexes. */
struct Event {
	const char *name;
	uint64_t    code;
};

static const struct Event kDefaultEvents[] = {
	{ "CYCLES",         0x11 },   /* CPU_CYCLES            */
	{ "INSTRUCTIONS",   0x08 },   /* INST_RETIRED          */
	{ "L1D_REFILL",     0x03 },   /* L1D_CACHE_REFILL      */
	{ "L1I_REFILL",     0x01 },   /* L1I_CACHE_REFILL      */
	{ "L2D_REFILL",     0x17 },   /* L2D_CACHE_REFILL      */
	{ "BR_MIS_PRED",    0x10 },   /* BR_MIS_PRED           */
	{ "L1D_TLB_REFILL", 0x05 },   /* L1D_TLB_REFILL        */
	{ "L1I_TLB_REFILL", 0x02 },   /* L1I_TLB_REFILL        */
};
#define MAX_EVENTS 32

/* One value plus the multiplexing times (see read_format below). */
struct ReadFmt {
	uint64_t value;
	uint64_t time_enabled;
	uint64_t time_running;
};

static long PerfOpen(uint64_t code, pid_t pid)
{
	struct perf_event_attr attr;

	memset(&attr, 0, sizeof(attr));
	/* Bind the events to the PMU of the CPU this process is on; main() has
	 * already confined the process to that PMU's CPUs. */
	attr.type = PmuTypeForCpu(sched_getcpu());
	attr.size = sizeof(attr);
	attr.config = code;
	attr.disabled = 1;
	attr.inherit = 1;              /* follow threads + child processes */
	attr.exclude_kernel = 0;       /* the TEE world switch runs through EL1 */
	attr.exclude_hv = 1;
	attr.read_format = PERF_FORMAT_TOTAL_TIME_ENABLED |
			   PERF_FORMAT_TOTAL_TIME_RUNNING;

	/* pid=child, cpu=-1: count that process tree on any CPU. */
	return syscall(__NR_perf_event_open, &attr, pid, -1, -1, 0);
}

int main(int argc, char **argv)
{
	struct Event events[MAX_EVENTS];
	int nevents = 0;
	int fds[MAX_EVENTS];
	int i, argi = 1;
	char **cmd;
	int sync_pipe[2];
	pid_t pid;
	int status = 0, any_ok = 0;
	cpu_set_t pmu_cpus;

	/* -c N: pin to CPU N before resolving the PMU, so the PMU is chosen
	 * deterministically and not from whichever core the process started on.
	 * Needed on big.LITTLE when the child binds itself to one cluster: events
	 * opened on the other cluster's PMU are never scheduled. */
	if (argi < argc && strcmp(argv[argi], "-c") == 0 && argi + 1 < argc) {
		cpu_set_t one;
		int want = atoi(argv[argi + 1]);

		argi += 2;
		CPU_ZERO(&one);
		CPU_SET(want, &one);
		if (sched_setaffinity(0, sizeof(one), &one) != 0)
			perror("pmustat: -c sched_setaffinity");
	}

	/* Confine this process, and through fork the child, to the CPUs of the
	 * selected PMU so it cannot migrate to a cluster where the events do not
	 * count. A no-op on uniform SoCs and in the simulated guests. */
	if (PmuCpusForCpu(sched_getcpu(), &pmu_cpus)) {
		if (CPU_COUNT(&pmu_cpus) > 0 &&
		    sched_setaffinity(0, sizeof(pmu_cpus), &pmu_cpus) == 0)
			fprintf(stderr, "pmustat: pinned to %d CPU(s) of the selected PMU\n",
				CPU_COUNT(&pmu_cpus));
	}

	/* Optional "-e 0xNN,0xMM,..." event override. */
	if (argi < argc && strcmp(argv[argi], "-e") == 0 && argi + 1 < argc) {
		char *tok, *list = argv[argi + 1];
		argi += 2;
		for (tok = strtok(list, ","); tok && nevents < MAX_EVENTS;
		     tok = strtok(NULL, ",")) {
			events[nevents].code = strtoull(tok, NULL, 0);
			events[nevents].name = tok;   /* label = the code text */
			nevents++;
		}
	} else {
		nevents = (int)(sizeof(kDefaultEvents) / sizeof(kDefaultEvents[0]));
		memcpy(events, kDefaultEvents, sizeof(kDefaultEvents));
	}

	/* Skip an optional "--" separator, then the rest is the command. */
	if (argi < argc && strcmp(argv[argi], "--") == 0)
		argi++;
	if (argi >= argc) {
		fprintf(stderr,
			"usage: pmustat [-c CPU] [-e 0xNN,...] -- <cmd> [args...]\n"
			"  -c CPU  pin to CPU before selecting the PMU "
			"(REQUIRED on big.LITTLE if the child re-pins itself)\n");
		return 2;
	}
	cmd = &argv[argi];

	if (pipe(sync_pipe) < 0) {
		perror("pipe");
		return 1;
	}

	pid = fork();
	if (pid < 0) {
		perror("fork");
		return 1;
	}
	if (pid == 0) {
		/* Child: wait until the parent has armed the counters, then exec,
		 * so the whole command is measured. */
		char c;
		close(sync_pipe[1]);
		if (read(sync_pipe[0], &c, 1) < 0)
			_exit(127);
		close(sync_pipe[0]);
		execvp(cmd[0], cmd);
		fprintf(stderr, "pmustat: exec %s: %s\n", cmd[0], strerror(errno));
		_exit(127);
	}

	/* Parent: open one counter per event on the child, arm them, release. */
	close(sync_pipe[0]);
	for (i = 0; i < nevents; i++) {
		fds[i] = (int)PerfOpen(events[i].code, pid);
		if (fds[i] < 0) {
			fprintf(stderr, "pmustat: perf_event_open(0x%02llx): %s\n",
				(unsigned long long)events[i].code, strerror(errno));
		} else {
			any_ok = 1;
			ioctl(fds[i], PERF_EVENT_IOC_RESET, 0);
			ioctl(fds[i], PERF_EVENT_IOC_ENABLE, 0);
		}
	}

	if (write(sync_pipe[1], "g", 1) != 1) {
		/* The child would block forever on the pipe. */
		perror("pmustat: sync write");
	}
	close(sync_pipe[1]);

	if (waitpid(pid, &status, 0) < 0)
		perror("waitpid");

	printf("\nPMU pmu_available=%d\n", any_ok);
	for (i = 0; i < nevents; i++) {
		struct ReadFmt rf = { 0, 0, 0 };
		double mult = 0.0;

		if (fds[i] < 0) {
			printf("PMU name=%s code=0x%02llx count=NA raw=0 mult=0.00\n",
			       events[i].name, (unsigned long long)events[i].code);
			continue;
		}
		ioctl(fds[i], PERF_EVENT_IOC_DISABLE, 0);
		if (read(fds[i], &rf, sizeof(rf)) != (ssize_t)sizeof(rf) ||
		    rf.time_running == 0) {
			printf("PMU name=%s code=0x%02llx count=NA raw=%llu mult=0.00\n",
			       events[i].name, (unsigned long long)events[i].code,
			       (unsigned long long)rf.value);
		} else {
			uint64_t scaled = rf.value;
			mult = (double)rf.time_enabled / (double)rf.time_running;
			if (rf.time_enabled != rf.time_running)
				scaled = (uint64_t)((double)rf.value * mult);
			printf("PMU name=%s code=0x%02llx count=%llu raw=%llu mult=%.2f\n",
			       events[i].name, (unsigned long long)events[i].code,
			       (unsigned long long)scaled,
			       (unsigned long long)rf.value, mult);
		}
		close(fds[i]);
	}

	/* Propagate the child's exit status so the workload rc reflects it. */
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	return 1;
}
