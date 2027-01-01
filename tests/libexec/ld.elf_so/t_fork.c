/*	$NetBSD: t_fork.c,v 1.1 2027/01/01 22:07:52 riastradh Exp $	*/

/*-
 * Copyright (c) 2026 The NetBSD Foundation, Inc.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE NETBSD FOUNDATION, INC. AND CONTRIBUTORS
 * ``AS IS'' AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED
 * TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR
 * PURPOSE ARE DISCLAIMED.  IN NO EVENT SHALL THE FOUNDATION OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
 * CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE)
 * ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
 * POSSIBILITY OF SUCH DAMAGE.
 */

#include <sys/cdefs.h>
__RCSID("$NetBSD: t_fork.c,v 1.1 2027/01/01 22:07:52 riastradh Exp $");

#include <sys/event.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <atf-c.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#include "h_macros.h"

int symbol = 123;
pthread_barrier_t bar;
atomic_bool stop;
atomic_uint hog_epoch;
int sigchldfd[2] = {-1, -1};
pthread_mutex_t childlock = PTHREAD_MUTEX_INITIALIZER;
atomic_long childpid = -1;

const char childcorename[] = "childcore";

/*
 * debug(msg, ...)
 *
 *	Like fprintf(stderr, msg, ...) but signal-safe.
 */
static void
debug(const char *msg, ...)
{
	va_list va;
	char buf[256 + 1024];
	int n;

	va_start(va, msg);
	if ((n = vsnprintf_ss(buf, 256, msg, va)) < 0)
		abort();
	va_end(va);

	(void)write(STDERR_FILENO, buf, (size_t)n);
}

/*
 * setchild(pid)
 *
 *	Set the child process id for waitchild and killchild.
 *
 *	May be called in any thread; allowed in a signal handler.
 *
 *	Only one child process can be active at a time.  Must not be
 *	used again until after waitchild.
 */
static void
setchild(pid_t pid)
{
	sigset_t mask, omask;

	RL(sigfillset(&mask));
	RL(pthread_sigmask(SIG_BLOCK, &mask, &omask));
	RZ(pthread_mutex_lock(&childlock));
	ATF_REQUIRE(childpid == -1);
	childpid = pid;
	RZ(pthread_mutex_unlock(&childlock));
	RL(pthread_sigmask(SIG_SETMASK, &omask, NULL));
}

/*
 * waitchild()
 *
 *	Wait for the child process whose id was set with setchild and
 *	return the wait status.  Deactivates the child process id.
 *	Must not be used again until after setchild.
 *
 *	May be called in any thread; allowed in a signal handler.
 */
static int
waitchild(void)
{
	sigset_t mask, omask;
	int status;

	RL(sigfillset(&mask));
	RL(pthread_sigmask(SIG_BLOCK, &mask, &omask));
	RZ(pthread_mutex_lock(&childlock));
	ATF_REQUIRE(childpid != -1);
	RL(waitpid(childpid, &status, WNOHANG));
	childpid = -1;
	RZ(pthread_mutex_unlock(&childlock));
	RL(pthread_sigmask(SIG_SETMASK, &omask, NULL));

	return status;
}

/*
 * killchild()
 *
 *	Send SIGKIKLL to the child process whose id was set with
 *	setchild.  May be called between setchild and waitchild.
 *
 *	May be called in any thread; allowed in a signal handler.
 */
static void
killchild(void)
{
	sigset_t mask, omask;

	if (childpid == -1)
		return;
	RL(sigfillset(&mask));
	RL(pthread_sigmask(SIG_BLOCK, &mask, &omask));
	RZ(pthread_mutex_lock(&childlock));
	if (childpid != -1 && kill(childpid, SIGKILL) == -1)
		debug("kill child: %d\n", errno);
	RZ(pthread_mutex_unlock(&childlock));
	RL(pthread_sigmask(SIG_SETMASK, &omask, NULL));
}

static void
atexit_killchild(void)
{

	killchild();
}

/*
 * starttimer1(&t, thread)
 *
 *	Create a timer t that delivers SIGALRM to the given thread
 *	after 5sec.  Must be stopped with stoptimer(t) to avoid
 *	SIGALRM, in order to pass the test.
 */
static void
starttimer1(timer_t *tp, pthread_t thread)
{
	struct sigevent ev = {
		.sigev_notify = SIGEV_SIGNAL,
		.sigev_signo = SIGALRM,
		.sigev_value = { .sival_ptr = thread },
	};
	struct itimerspec it = {
		.it_value = { .tv_sec = 5, .tv_nsec = 0 },
	};

	RL(timer_create(CLOCK_MONOTONIC, &ev, tp));
	RL(timer_settime(*tp, TIMER_RELTIME, &it, NULL));
}

/*
 * starttimer(t)
 *
 *	Create a timer t that delivers SIGALRM to the current thread
 *	after 5sec.  Must be stopped with stoptimer(t) to avoid
 *	SIGALRM, in order to pass the test.
 */
static void
starttimer(timer_t *tp)
{

	starttimer1(tp, pthread_self());
}

/*
 * stoptimer(t)
 *
 *	Stop a timer t started with starttimer1 or starttimer.
 */
static void
stoptimer(timer_t t)
{

	RL(timer_delete(t));
}

/*
 * hog_rtld_shared_lock()
 *
 *	Spend some time holding the rtld shared lock so we can try
 *	delivering a signal hwose signal handler calls fork while the
 *	rtld shared lock is held.
 */
static void
hog_rtld_shared_lock(void)
{
	unsigned i;

	for (i = 0; i < 100; i++)
		(void)dlsym(RTLD_SELF, "symbol");
}

/*
 * check_rtld_shared_lock()
 *
 *	Test whether we can take the rtld shared lock.  For use with
 *	fork_check: exit with nonzero code if anything goes wrong.
 */
static void
check_rtld_shared_lock(void)
{
	int *symbolp = dlsym(RTLD_SELF, "symbol");

	if (symbolp != &symbol) {
		debug("[%ld] dlsym returned %p, expected %p\n",
		    (long)getpid(), symbolp, &symbol);
		_exit(1);
	}
}

/*
 * check_rtld_shared_lock()
 *
 *	Test whether we can take the rtld exclusive lock.  For use with
 *	fork_check: exit with nonzero code if anything goes wrong.
 */
static void
check_rtld_exclusive_lock(void)
{
	void *handle = dlopen(NULL, RTLD_LOCAL);

	if (handle == NULL) {
		debug("[%ld] dlopen: %s\n",
		    (long)getpid(), dlerror());
		_exit(1);
	}
	if (dlclose(handle) != 0) {
		debug("[%ld] dlclose: %s\n",
		    (long)getpid(), dlerror());
		_exit(2);
	}
}

/*
 * fork_check(checkfn)
 *
 *	Fork a child to call checkfn to verify the rtld shared or
 *	exclusive lock can be taken.
 */
#include <sys/ptrace.h>
static void
fork_check(void (*checkfn)(void))
{
	timer_t t;
	pid_t pid;
	fd_set rfd;
	struct timeval timeout;
	int ch;
	int status;

	/*
	 * Fork a child to call checkfn, with a timer running in the
	 * parent to ensure fork completes within reasonable time.
	 *
	 * On success, set childpid with setchild so that killchild and
	 * waitchild work for it.
	 */
	starttimer(&t);
	RL(pid = fork());
	if (pid == 0) {		/* child */
		/* timer is not inherited by fork */
		(void)close(sigchldfd[0]);
		(void)close(sigchldfd[1]);
		(*checkfn)();
		_exit(0);
	}
	/* XXX potential race with SIGALRM handler here might leave orphan */
	setchild(pid);
	stoptimer(t);

	ATF_REQUIRE_MSG(sigchldfd[0] < FD_SETSIZE, "sigchldfd[0]=%d",
	    sigchldfd[0]);
	timeout = (struct timeval) {.tv_sec = 1, .tv_usec = 0};
	for (;;) {
		int error;

		FD_ZERO(&rfd);
		FD_SET(sigchldfd[0], &rfd);
		if (select(sigchld[0] + 1, &rfd, NULL, NULL, &timeout) != -1)
			break;
		error = errno;

		if (error == EINTR)
			continue;
		killchild();

		/*
		 * We might be in a signal handler with the rtld shared
		 * lock held, so use atf_tc_fail_nonfatal instead of
		 * atf_tc_fail to avoid trying to run atexit handlers
		 * (requires rtld exclusive lock), and then hit the big
		 * red button and return to the caller.
		 *
		 * Same deal below if the child times out.
		 */
		atf_tc_fail_nonfatal("select: %s", strerror(error));
		stop = true;
		return;
	}

	/*
	 * If the child process hasn't exited, take a core dump for
	 * diagnostics; then fail.
	 */
	if (!FD_ISSET(sigchldfd[0], &rfd)) {
		debug("child %ld timed out, taking core dump\n", (long)pid);

		/*
		 * Force a core dump with ptrace(2) PT_DUMPCORE:
		 *
		 * 1. Attach with PT_ATTACH so we can do ptrace stuff.
		 * 2. Stop the child with PT_STOP so we can dump core.
		 * 3. Wait for child to stop; can't dump core earlier.
		 * 4. Dump core with PT_DUMPCORE.
		 * 5. Detach and kill child with PT_DETACH.
		 *
		 * Make sure this doesn't take too long by setting a
		 * timer going.
		 */
		starttimer(&t);
		if (ptrace(PT_ATTACH, pid, NULL, 0) == -1) {
			debug("ptrace(PT_ATTACH) failed: %d\n", errno);
		} else {
			if (ptrace(PT_STOP, pid, NULL, 0) == -1) {
				debug("ptrace(PT_STOP) failed: %d\n",
				    errno);
			} else if (waitpid(pid, &status, WUNTRACED) == -1) {
				debug("waitpid failed: %d\n", errno);
			} else if (!WIFSTOPPED(status)) {
				debug("child failed to stop\n");
			} else if (ptrace(PT_DUMPCORE, pid,
				__UNCONST(childcorename),
				strlen(childcorename)) == -1) {
				debug("ptrace(PT_DUMPCORE) failed: %d\n",
				    errno);
			}
			if (ptrace(PT_DETACH, pid, (void *)1, SIGKILL) == -1)
				debug("ptrace(PT_DETACH) failed: %d\n", errno);
		}
		stoptimer(t);

		/*
		 * Earlier version: send SIGTRAP to provoke kernel core
		 * dump.
		 */
		if (kill(pid, SIGTRAP) == -1)
			debug("kill(SIGTRAP) failed: %d\n", errno);

		/*
		 * Wait up to 1sec for child to report termination;
		 * then give up, make sure to send SIGKILL, reap any
		 * zombie (don't care about exit status at this point,
		 * just want to clean up after ourselves and avoid
		 * leaving orphans around), and fail.
		 */
		timeout = (struct timeval) {.tv_sec = 1, .tv_usec = 0};
		do {
			FD_ZERO(&rfd);
			FD_SET(sigchldfd[0], &rfd);

			if (select(sigchldfd[0] + 1, &rfd, NULL, NULL,
				&timeout) != -1)
				break;
		} while (errno == EINTR);
		killchild();
		(void)waitchild();

		/*
		 * As above: fail nonfatally to avoid deadlock in
		 * atexit, then hit the big red button to stop the rest
		 * of the test.
		 */
		atf_tc_fail_nonfatal("child timed out");
		stop = true;
		return;
	}

	/*
	 * Make sure the child process has terminated no matter what.
	 */
	killchild();

	/*
	 * If the child completed within the timeout, we will have
	 * received SIGCHLD by now.  Clear the sigchld pipe.
	 */
	ATF_REQUIRE_MSG(FD_ISSET(sigchldfd[0], &rfd), "child timed out");
	RL(read(sigchldfd[0], &ch, 1));
	while (read(sigchldfd[0], &ch, 1) == 1)
		continue;

	/*
	 * Get the child process's termination status and verify it
	 * exited normally with status 0.
	 */
	status = waitchild();
	ATF_REQUIRE_MSG(!WIFSIGNALED(status),
	    "child terminated on signal %d (%s)",
	    WTERMSIG(status), strsignal(WTERMSIG(status)));
	ATF_REQUIRE_MSG(WIFEXITED(status),
	    "child exited mysteriously: 0x%x", status);
	ATF_REQUIRE_MSG(WEXITSTATUS(status) == 0,
	    "child exited with status %d", WEXITSTATUS(status));
}

/*
 * onsigchld(signo)
 *
 *	Signal handler for SIGCHLD.  Wake select(2) by writing to the
 *	SIGCHLD pipe.
 */
static void
onsigchld(int signo)
{
	const int saved_errno = errno;
	char ch = 0;

	__USE(signo);
	(void)write(sigchldfd[1], &ch, 1);

	errno = saved_errno;
}

/*
 * onsigusr1_excl(signo), onsigusr1_shared(signo)
 *
 *	Signal handler for SIGUSR1.  Fork a child (fork is supposed to
 *	be async-signal-safe -- at least, if the pthread_atfork
 *	handlers are) to check that the rtld exclusive lock or rtld
 *	shared lock works in a child process.
 */
static void
onsigusr1_excl(int signo)
{
	const int saved_errno = errno;

	__USE(signo);
	fork_check(check_rtld_exclusive_lock);

	errno = saved_errno;
}

static void
onsigusr1_shared(int signo)
{
	const int saved_errno = errno;

	__USE(signo);
	fork_check(check_rtld_shared_lock);

	errno = saved_errno;
}

/*
 * onsigalrm(signo)
 *
 *	Signal action for timeout.  Send any child SIGKILL to avoid
 *	leaving orphans around, and send SIGTRAP to whatever thread is
 *	apparently stuck.
 */
static void
onsigalrm(int signo, siginfo_t *si, void *ctx)
{
	const int saved_errno = errno;
	pthread_t t = si->si_value.sival_ptr;
	char name[128];

	__USE(signo);
	__USE(ctx);

	killchild();

	RZ(pthread_getname_np(t, name, sizeof(name)));
	debug("%s: timed out, sending SIGTRAP\n", name);
	RZ(pthread_kill(t, SIGTRAP));

	errno = saved_errno;
}

/*
 * onintr(signo)
 *
 *	Signal handler for general interruption (SIGHUP, SIGINT,
 *	SIGPIPE, SIGTERM).  Send any child SIGKILL to avoid leaving
 *	orphans around, and take the default signal action.
 */
static void
onintr(int signo)
{
	const int saved_errno = errno;

	debug("interrupted by signal %d (%s)\n", signo, strsignal(signo));
	killchild();
	(void)signal(signo, SIG_DFL);
	raise(signo);

	errno = saved_errno;
}

/*
 * setup()
 *
 *	Set up tests of fork vs rtld locking:
 *
 *	1. Set up an atexit handler to send SIGKILL the child if it's
 *	   still.
 *
 *	2. Set the thread name to `main' to distinguish it from others.
 *
 *	3. Set up a pipe for SIGCHLD notifications in select(2).
 *
 *	4. Set a SIGALRM handler to dump diagnostics and abort.
 *
 *	5. Set up a SIGCHLD handler to wake select(2).
 *
 *	6. Set up SIGHUP, SIGINT, SIGPIPE, and SIGTERM handlers to kill
 *	   any child process and then take the default signal action.
 */
static void
setup(void)
{
	struct sigaction sa;

	atexit(atexit_killchild);
	RZ(pthread_setname_np(pthread_self(), "%s", __UNCONST("main")));
	RL(pipe2(sigchldfd, O_NONBLOCK));

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = &onsigalrm;
	RL(sigemptyset(&sa.sa_mask));
	sa.sa_flags = SA_SIGINFO;
	RL(sigaction(SIGALRM, &sa, NULL));
	REQUIRE_LIBC(signal(SIGCHLD, onsigchld), SIG_ERR);
	REQUIRE_LIBC(signal(SIGHUP, onintr), SIG_ERR);
	REQUIRE_LIBC(signal(SIGINT, onintr), SIG_ERR);
	REQUIRE_LIBC(signal(SIGPIPE, onintr), SIG_ERR);
	REQUIRE_LIBC(signal(SIGTERM, onintr), SIG_ERR);
}

/*
 * hogger(cookie)
 *
 *	Thread to try to hog the rtld shared lock.
 */
static void *
hogger(void *cookie)
{
	unsigned long long niter;

	RZ(pthread_setname_np(pthread_self(), "%s", __UNCONST(__func__)));
	(void)pthread_barrier_wait(&bar);

	for (niter = 0; !stop; niter++) {
		timer_t t;

		starttimer(&t);
		hog_rtld_shared_lock();
		stoptimer(t);
	}

	debug("%s: %llu iterations\n", __func__, niter);
	return NULL;
}

/*
 * sighogger(cookie)
 *
 *	Thread to try to hog the rtld shared lock, and be interrupted
 *	in so doing by SIGUSR1, whose handler will try forking and
 *	doing rtld stuff in the child.
 */
static void *
sighogger(void *cookie)
{
	unsigned long long niter;

	RZ(pthread_setname_np(pthread_self(), "%s", __UNCONST(__func__)));
	(void)pthread_barrier_wait(&bar);

	for (niter = 0; !stop; niter++) {
		timer_t t;

		starttimer(&t);
		/*
		 * Set hog_epoch to be odd (have the low bit set) while
		 * we are hogging the shared lock.  Then advance
		 * hog_epoch to notify the signaller thread that it's
		 * no longer in use and should wait for the next
		 * iteration.
		 */
		hog_epoch |= 1;
		hog_rtld_shared_lock();
		hog_epoch++;
		stoptimer(t);
	}

	debug("%s: %llu iterations\n", __func__, niter);
	return NULL;
}

/*
 * signaller(cookie)
 *
 *	Thread to try to send SIGUSR1 to another thread while the other
 *	thread holds the rtld shared lock.
 */
static void *
signaller(void *cookie)
{
	pthread_t t_sighogger = cookie;
	unsigned long long niter;

	RZ(pthread_setname_np(pthread_self(), "%s", __UNCONST(__func__)));
	(void)pthread_barrier_wait(&bar);

	for (niter = 0; !stop; niter++) {
		unsigned epoch;

		/*
		 * Wait until the hogger thread is probably holding the
		 * rtld shared lock; then send it SIGUSR1, and wait
		 * until it has released the lock this time around.
		 */
		while (((epoch = hog_epoch) & 1) == 0 && !stop)
			continue;
		if (stop)
			break;
		(void)pthread_kill(t_sighogger, SIGUSR1);
		while (hog_epoch == epoch && !stop)
			continue;
	}

	debug("%s: %llu iterations\n", __func__, niter);
	return NULL;
}

/*
 * forker(cookie)
 *
 *	Thread to try forking and taking the rtld exclusive or shared
 *	lock in the child.  cookie is a checkfn (check_rtld_*_lock).
 */
static void *
forker(void *cookie)
{
	void (*checkfn)(void) = cookie;
	unsigned long long niter;

	RZ(pthread_setname_np(pthread_self(), "%s", __UNCONST(__func__)));
	(void)pthread_barrier_wait(&bar);

	for (niter = 0; !stop; niter++)
		fork_check(checkfn);

	debug("%s: %llu iterations\n", __func__, niter);
	return NULL;
}

/*
 * showchildcoredump()
 *
 *	If a child fork of this program left a core dump, run gdb to
 *	get a stack trace from it.
 */
static void
showchildcoredump(void)
{
	char progname[PATH_MAX];
	char *const argv[] = {
		__UNCONST("gdb"),
		__UNCONST("-batch"),
		__UNCONST("-ex"), __UNCONST("bt"),
		progname, __UNCONST(childcorename),
		NULL,
	};
	AuxInfo *aux;
	struct stat st;
	pid_t pid;
	int status;

	if (stat(childcorename, &st) == -1) {
		debug("no core dump\n");
		return;
	}
	for (aux = _dlauxinfo(); aux->a_type != AT_NULL; aux++) {
		if (aux->a_type == AT_SUN_EXECNAME) {
			strlcpy(progname, (const void *)aux->a_v,
			    sizeof(progname));
			break;
		}
	}
	if (aux->a_type == AT_NULL) {
		debug("missing execname to examine core dump\n");
		return;
	}
	debug("examining child core dump\n");
	pid = fork();
	if (pid == -1) {
		debug("fork: %s\n", strerror(errno));
		return;
	}
	if (pid == 0) {		/* child */
		execvp("gdb", argv);
		_exit(1);
	}
	if (waitpid(pid, &status, 0) == -1) {
		debug("waitpid: %s\n", strerror(errno));
		return;
	}
	if (WIFSIGNALED(status)) {
		debug("gdb terminated on signal %d\n", WTERMSIG(status));
		return;
	}
	if (!WIFEXITED(status)) {
		debug("gdb exited mysteriously on status 0x%x\n", status);
		return;
	}
	if (WEXITSTATUS(status) != 0){
		debug("gdb exited with status %d\n", WEXITSTATUS(status));
		return;
	}
}

static void
test_fork_in_sighand(void (*onsigusr1)(int))
{
	pthread_t t_sighogger, t_signaller;
	timer_t t;

	setup();

	REQUIRE_LIBC(signal(SIGUSR1, onsigusr1), SIG_ERR);

	RZ(pthread_barrier_init(&bar, NULL, 2));
	RZ(pthread_create(&t_sighogger, NULL, &sighogger, NULL));
	RZ(pthread_create(&t_signaller, NULL, &signaller, t_sighogger));

	sleep(5);
	debug("stop\n");
	stop = true;

	starttimer1(&t, t_sighogger);
	RZ(pthread_join(t_sighogger, NULL));
	stoptimer(t);
	starttimer1(&t, t_signaller);
	RZ(pthread_join(t_signaller, NULL));
	stoptimer(t);
}

ATF_TC_WITH_CLEANUP(fork_excl_in_sighand);
ATF_TC_HEAD(fork_excl_in_sighand, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Test dlopen/dlclose work in a child forked from a signal handler"
	    " interrupting dlsym");
}
ATF_TC_BODY(fork_excl_in_sighand, tc)
{

	atf_tc_expect_fail("PR lib/49816: rtld internal lock vs fork");
	test_fork_in_sighand(onsigusr1_excl);
}
ATF_TC_CLEANUP(fork_excl_in_sighand, tc)
{

	showchildcoredump();
}

ATF_TC_WITH_CLEANUP(fork_shared_in_sighand);
ATF_TC_HEAD(fork_shared_in_sighand, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Test dlsym works in a child forked from a signal handler"
	    " interrupting dlsym");
}
ATF_TC_BODY(fork_shared_in_sighand, tc)
{

	test_fork_in_sighand(onsigusr1_shared);
}
ATF_TC_CLEANUP(fork_shared_in_sighand, tc)
{

	showchildcoredump();
}

static void
test_fork_vs_thread(void (*checkfn)(void))
{
	pthread_t t_hogger, t_forker;
	timer_t t;

	setup();

	RZ(pthread_barrier_init(&bar, NULL, 2));
	RZ(pthread_create(&t_hogger, NULL, &hogger, NULL));
	RZ(pthread_create(&t_forker, NULL, &forker, checkfn));

	sleep(5);
	debug("stop\n");
	stop = true;

	starttimer1(&t, t_hogger);
	RZ(pthread_join(t_hogger, NULL));
	stoptimer(t);
	starttimer1(&t, t_forker);
	RZ(pthread_join(t_forker, NULL));
	stoptimer(t);
}

ATF_TC_WITH_CLEANUP(fork_excl_vs_thread);
ATF_TC_HEAD(fork_excl_vs_thread, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Test dlopen/dlclose work in a child forked concurrently with"
	    " threads calling dlsym");
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(fork_excl_vs_thread, tc)
{

	atf_tc_expect_fail("PR lib/49816: rtld internal lock vs fork");
	test_fork_vs_thread(check_rtld_exclusive_lock);
}
ATF_TC_CLEANUP(fork_excl_vs_thread, tc)
{

	showchildcoredump();
}

ATF_TC_WITH_CLEANUP(fork_shared_vs_thread);
ATF_TC_HEAD(fork_shared_vs_thread, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Test dlopen/dlclose work in a child forked concurrently with"
	    " threads calling dlsym");
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(fork_shared_vs_thread, tc)
{

	test_fork_vs_thread(check_rtld_shared_lock);
}
ATF_TC_CLEANUP(fork_shared_vs_thread, tc)
{

	showchildcoredump();
}

static void
test_fork_in_threadsighand(void (*onsigusr1)(int))
{
	pthread_t t_hogger, t_sighogger, t_signaller;
	timer_t t;

	setup();

	REQUIRE_LIBC(signal(SIGUSR1, onsigusr1), SIG_ERR);

	RZ(pthread_barrier_init(&bar, NULL, 3));
	RZ(pthread_create(&t_hogger, NULL, &hogger, NULL));
	RZ(pthread_create(&t_sighogger, NULL, &sighogger, NULL));
	RZ(pthread_create(&t_signaller, NULL, &signaller, t_sighogger));

	sleep(5);
	debug("stop\n");
	stop = true;

	starttimer1(&t, t_hogger);
	RZ(pthread_join(t_hogger, NULL));
	stoptimer(t);
	starttimer1(&t, t_sighogger);
	RZ(pthread_join(t_sighogger, NULL));
	stoptimer(t);
	starttimer1(&t, t_signaller);
	RZ(pthread_join(t_signaller, NULL));
	stoptimer(t);
}

ATF_TC_WITH_CLEANUP(fork_excl_in_threadsighand);
ATF_TC_HEAD(fork_excl_in_threadsighand, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Test dlopen/dlclose work in a child forked from a signal handler"
	    " interrupting dlsym concurrently with threads calling dlsym");
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(fork_excl_in_threadsighand, tc)
{

	atf_tc_expect_fail("PR lib/49816: rtld internal lock vs fork");
	test_fork_in_threadsighand(onsigusr1_excl);
}
ATF_TC_CLEANUP(fork_excl_in_threadsighand, tc)
{

	showchildcoredump();
}

ATF_TC_WITH_CLEANUP(fork_shared_in_threadsighand);
ATF_TC_HEAD(fork_shared_in_threadsighand, tc)
{
	atf_tc_set_md_var(tc, "descr",
	    "Test dlsym works in a child forked from a signal handler"
	    " interrupting dlsym concurrently with threads calling dlsym");
	atf_tc_set_md_var(tc, "timeout", "10");
}
ATF_TC_BODY(fork_shared_in_threadsighand, tc)
{

	test_fork_in_threadsighand(onsigusr1_shared);
}
ATF_TC_CLEANUP(fork_shared_in_threadsighand, tc)
{

	showchildcoredump();
}

ATF_TP_ADD_TCS(tp)
{

	ATF_TP_ADD_TC(tp, fork_excl_in_sighand);
	ATF_TP_ADD_TC(tp, fork_excl_in_threadsighand);
	ATF_TP_ADD_TC(tp, fork_excl_vs_thread);
	ATF_TP_ADD_TC(tp, fork_shared_in_sighand);
	ATF_TP_ADD_TC(tp, fork_shared_in_threadsighand);
	ATF_TP_ADD_TC(tp, fork_shared_vs_thread);
	return atf_no_error();
}
