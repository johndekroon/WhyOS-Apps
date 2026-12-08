/*
 * Shairport Sync starts about ten threads and asks for no stack size, so
 * uClibc would give each its default: 2 MB, from the badge's 14 MB for all
 * apps. Linked with -Wl,--wrap=pthread_create, this gives every thread a
 * stack of STACK bytes instead. Without an MMU nothing stops a thread at
 * the end of its stack: it writes on into other memory. Its logging takes
 * 16 KB of stack a line, so STACK leaves room for that and more.
 *
 * SPS_STACKS=1 in the environment fills each new thread's stack below
 * where it starts with a pattern, and says at exit how deep each went.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STACK (128 * 1024)
#define SPARE 4096	/* what the thread's start and the bottom keep */
#define MAX_SEEN 32
#define FILL 0xa5

int __real_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg);

struct start {
	void *(*fn)(void *);
	void *arg;
};

static unsigned char *seen[MAX_SEEN];
static int nseen;
static pthread_mutex_t seen_lock = PTHREAD_MUTEX_INITIALIZER;

static void report(void)
{
	for (int i = 0; i < nseen; i++) {
		size_t left = 0;

		while (left < STACK - 2 * SPARE && seen[i][left] == FILL)
			left++;
		fprintf(stderr, "thread %d: %zu of %d stack bytes used\n", i, (size_t)STACK - left, STACK);
	}
}

static void *measured(void *p)
{
	struct start s = *(struct start *)p;
	unsigned char *low = (unsigned char *)__builtin_frame_address(0) - STACK + SPARE;

	free(p);
	memset(low, FILL, STACK - 2 * SPARE);
	pthread_mutex_lock(&seen_lock);
	if (nseen < MAX_SEEN) {
		if (!nseen)
			atexit(report);
		seen[nseen++] = low;
	}
	pthread_mutex_unlock(&seen_lock);
	return s.fn(s.arg);
}

int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
	pthread_attr_t own;
	struct start *s;
	int r, detach = PTHREAD_CREATE_JOINABLE;

	pthread_attr_init(&own);
	if (attr)
		pthread_attr_getdetachstate(attr, &detach);
	pthread_attr_setdetachstate(&own, detach);
	pthread_attr_setstacksize(&own, STACK);
	if (getenv("SPS_STACKS") && (s = malloc(sizeof(*s)))) {
		s->fn = fn;
		s->arg = arg;
		fn = measured;
		arg = s;
	}
	r = __real_pthread_create(t, &own, fn, arg);
	pthread_attr_destroy(&own);
	return r;
}
