/* Host-side load generator for the QEMU host-artifact controls
 * (setups qemu-a53-hostthrash and qemu-a53-hostspin).
 *
 *   hostload thrash <threads> <MiB per thread>   stream over a buffer
 *                                                 (pollutes the host cache)
 *   hostload spin   <threads>                     arithmetic loop, no memory
 *                                                 traffic (contention control)
 *
 * Build: gcc -O1 -pthread -o hostload hostload.c. Runs until killed. The
 * accumulators are volatile so that the compiler keeps the loops; the stride
 * of 64 B is one host cache line.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static size_t g_bytes;

static void *thrash(void *arg) {
    (void)arg;
    volatile uint64_t sink = 0;
    unsigned char *buf = malloc(g_bytes);
    if (!buf) return NULL;
    memset(buf, 1, g_bytes);
    for (;;) {
        uint64_t s = 0;
        for (size_t i = 0; i < g_bytes; i += 64) s += buf[i];
        sink += s;
        for (size_t i = 0; i < g_bytes; i += 64) buf[i] = (unsigned char)(sink + i);
    }
    return NULL;
}

static void *spin(void *arg) {
    (void)arg;
    volatile uint64_t x = 1;
    for (;;) { x = x * 6364136223846793005ULL + 1442695040888963407ULL; }
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: hostload thrash N MiB | hostload spin N\n"); return 2; }
    int n = atoi(argv[2]);
    void *(*fn)(void *) = NULL;
    if (!strcmp(argv[1], "thrash")) {
        if (argc < 4) { fprintf(stderr, "thrash needs MiB\n"); return 2; }
        g_bytes = (size_t)atol(argv[3]) << 20;
        fn = thrash;
    } else if (!strcmp(argv[1], "spin")) {
        fn = spin;
    } else { fprintf(stderr, "unknown mode\n"); return 2; }
    pthread_t *t = calloc((size_t)n, sizeof *t);
    for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, fn, NULL);
    fprintf(stderr, "hostload %s: %d threads%s\n", argv[1], n,
            fn == thrash ? " streaming" : " spinning");
    for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
    return 0;
}
