/* Measurement and test helper for fork/tools, loaded with LD_PRELOAD; no game code is changed.
 *
 * OTTD_BENCH_PROF_OUT=<file>  sample the call stack on CPU time (SIGPROF, 1 kHz) and write it at exit.
 *                        perf cannot run in the container (perf_event_paranoid 4, seccomp).
 * OTTD_BENCH_PACE_MS=<n>      let select() return at most once per n ms. The game client calls it once per
 *                        game loop, so the unthrottled null video driver reads the network at the pace
 *                        of a real client.
 * OTTD_BENCH_CREATOR_SLEEP_MS=<n>  a thread that has started another one sleeps n ms at its next mutex unlock,
 *                        which is where StartNewThread returns, and says so on stderr. The new thread then
 *                        runs first, as it may at any time, so an order that relies on the creator fails.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define DEPTH 48
#define MAX_SAMPLES 400000

struct sample { int n; void *pc[DEPTH]; };
static struct sample *samples;
static int used;
static const char *prof_out;
static long pace_ns;
static long creator_sleep_ms;
static __thread int has_created;

static void on_prof(int sig)
{
	(void)sig;
	int i = __atomic_fetch_add(&used, 1, __ATOMIC_RELAXED);
	if (i >= MAX_SAMPLES) return;
	samples[i].n = backtrace(samples[i].pc, DEPTH);
}

__attribute__((constructor)) static void start(void)
{
	const char *pace = getenv("OTTD_BENCH_PACE_MS");
	if (pace != NULL) pace_ns = atol(pace) * 1000000L;
	const char *creator_sleep = getenv("OTTD_BENCH_CREATOR_SLEEP_MS");
	if (creator_sleep != NULL) creator_sleep_ms = atol(creator_sleep);

	prof_out = getenv("OTTD_BENCH_PROF_OUT");
	if (prof_out == NULL) return;
	void *warm[4];
	backtrace(warm, 4); /* Loads libgcc now, as that is not safe in a signal handler. */
	samples = mmap(NULL, sizeof(*samples) * MAX_SAMPLES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
	if (samples == MAP_FAILED) abort();
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_prof;
	sa.sa_flags = SA_RESTART;
	sigaction(SIGPROF, &sa, NULL);
	struct itimerval it = { { 0, 1000 }, { 0, 1000 } };
	setitimer(ITIMER_PROF, &it, NULL);
}

__attribute__((destructor)) static void stop(void)
{
	if (prof_out == NULL) return;
	struct itimerval off;
	memset(&off, 0, sizeof(off));
	setitimer(ITIMER_PROF, &off, NULL);
	signal(SIGPROF, SIG_IGN);

	FILE *f = fopen(prof_out, "w");
	if (f == NULL) return;
	/* The first mapping of the executable gives the load address. */
	char exe[4096], line[8192];
	ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	exe[len > 0 ? len : 0] = '\0';
	unsigned long base = 0;
	FILE *maps = fopen("/proc/self/maps", "r");
	while (maps != NULL && fgets(line, sizeof(line), maps) != NULL) {
		if (strstr(line, exe) != NULL) { base = strtoul(line, NULL, 16); break; }
	}
	if (maps != NULL) fclose(maps);
	int n = used < MAX_SAMPLES ? used : MAX_SAMPLES;
	fprintf(f, "base %lx samples %d dropped %d\n", base, n, used - n);
	for (int i = 0; i < n; i++) {
		for (int j = 0; j < samples[i].n; j++) fprintf(f, "%lx ", (unsigned long)samples[i].pc[j]);
		fputc('\n', f);
	}
	fclose(f);
}

int select(int nfds, fd_set *r, fd_set *w, fd_set *e, struct timeval *tv)
{
	static int (*real)(int, fd_set *, fd_set *, fd_set *, struct timeval *);
	if (real == NULL) real = dlsym(RTLD_NEXT, "select");
	/* Only the poll of the game socket: it asks for reading and writing without waiting. */
	if (pace_ns > 0 && r != NULL && w != NULL && tv != NULL && tv->tv_sec == 0 && tv->tv_usec == 0) {
		static struct timespec next;
		struct timespec now;
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (next.tv_sec > now.tv_sec || (next.tv_sec == now.tv_sec && next.tv_nsec > now.tv_nsec)) {
			clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
			now = next;
		}
		next = now;
		next.tv_nsec += pace_ns;
		while (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
	}
	return real(nfds, r, w, e, tv);
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*function)(void *), void *arg)
{
	static int (*real)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
	if (real == NULL) real = dlsym(RTLD_NEXT, "pthread_create");
	has_created = creator_sleep_ms > 0;
	return real(thread, attr, function, arg);
}

int pthread_mutex_unlock(pthread_mutex_t *mutex)
{
	static int (*real)(pthread_mutex_t *);
	if (real == NULL) real = dlsym(RTLD_NEXT, "pthread_mutex_unlock");
	int result = real(mutex);
	if (has_created) {
		has_created = 0;
		usleep(creator_sleep_ms * 1000);
		fputs("preload: the creator of a thread slept\n", stderr);
	}
	return result;
}
