/*
 * Select the perf PMU that serves a given CPU.
 *
 * attr.type = PERF_TYPE_RAW names an event code but not the PMU that should
 * count it. A big.LITTLE SoC has one PMU per cluster (on an RK3588,
 * armv8_cortex_a55 for cpus 0-3 and armv8_cortex_a76 for cpus 4-7), and a RAW
 * event can open successfully there yet never be scheduled: every read returns
 * 0 although the open succeeded.
 *
 * PmuTypeForCpu() resolves the dynamic PMU type whose `cpus` mask contains the
 * CPU. It falls back to PERF_TYPE_RAW when none matches, which covers
 * single-PMU systems and the simulated guests.
 */
#ifndef ASILOMAR_PMU_SEL_H
#define ASILOMAR_PMU_SEL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <linux/perf_event.h>

#define PMU_SEL_SYSFS "/sys/bus/event_source/devices"

/* Does a sysfs cpumask string ("0-3", "2", "0-1,4-7") contain `cpu`? */
static int PmuSelMaskHas(const char *s, int cpu)
{
	while (*s) {
		char *end;
		long a = strtol(s, &end, 10), b;

		if (end == s)
			break;
		b = a;
		if (*end == '-') {
			s = end + 1;
			b = strtol(s, &end, 10);
		}
		if (cpu >= a && cpu <= b)
			return 1;
		if (*end != ',')
			break;
		s = end + 1;
	}
	return 0;
}

static int PmuSelReadInt(const char *path, long *out)
{
	FILE *f = fopen(path, "r");
	int ok;

	if (!f)
		return 0;
	ok = (fscanf(f, "%ld", out) == 1);
	fclose(f);
	return ok;
}

/* The perf `type` to count core events on `cpu`; PERF_TYPE_RAW if unresolved. */
static uint32_t PmuTypeForCpu(int cpu)
{
	DIR *d = opendir(PMU_SEL_SYSFS);
	struct dirent *e;
	uint32_t type = PERF_TYPE_RAW;

	if (!d)
		return type;
	while ((e = readdir(d))) {
		char path[512], mask[256] = "";
		long t;
		FILE *f;

		if (e->d_name[0] == '.')
			continue;
		/* Only CPU PMUs carry a cpus mask; skip software/breakpoint/uncore. */
		snprintf(path, sizeof(path), "%s/%s/cpus", PMU_SEL_SYSFS, e->d_name);
		f = fopen(path, "r");
		if (!f)
			continue;
		if (!fgets(mask, sizeof(mask), f)) {
			fclose(f);
			continue;
		}
		fclose(f);
		if (!PmuSelMaskHas(mask, cpu))
			continue;
		snprintf(path, sizeof(path), "%s/%s/type", PMU_SEL_SYSFS, e->d_name);
		if (PmuSelReadInt(path, &t)) {
			type = (uint32_t)t;
			break;
		}
	}
	closedir(d);
	return type;
}

/* Fill `set` with the CPUs served by the PMU that covers `cpu`; returns 1 on
 * success. The measured process should be pinned to this set: an event opened
 * on one cluster's PMU is not schedulable on the other, so a task free to
 * migrate is counted only part of the time and perf's enabled/running rescale
 * extrapolates from that fraction. */
static int PmuCpusForCpu(int cpu, cpu_set_t *set)
{
	DIR *d = opendir(PMU_SEL_SYSFS);
	struct dirent *e;
	int found = 0;

	if (!d)
		return 0;
	CPU_ZERO(set);
	while ((e = readdir(d)) && !found) {
		char path[512], mask[256] = "";
		FILE *f;
		const char *s;

		if (e->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "%s/%s/cpus", PMU_SEL_SYSFS, e->d_name);
		f = fopen(path, "r");
		if (!f)
			continue;
		if (!fgets(mask, sizeof(mask), f)) {
			fclose(f);
			continue;
		}
		fclose(f);
		if (!PmuSelMaskHas(mask, cpu))
			continue;
		/* Expand the mask into the cpu_set_t. */
		s = mask;
		while (*s) {
			char *end;
			long a = strtol(s, &end, 10), b;

			if (end == s)
				break;
			b = a;
			if (*end == '-') {
				s = end + 1;
				b = strtol(s, &end, 10);
			}
			for (; a <= b; a++)
				CPU_SET((int)a, set);
			found = 1;
			if (*end != ',')
				break;
			s = end + 1;
		}
	}
	closedir(d);
	return found;
}

#endif /* ASILOMAR_PMU_SEL_H */
