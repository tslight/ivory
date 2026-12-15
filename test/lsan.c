/* Linked into the test build only. ivory ignores SIGCHLD so that its
 * children are reaped for it; LeakSanitizer needs to wait for a child of its
 * own at exit, so the default comes back just before it runs. */
#include <signal.h>
#include <stdlib.h>

static void
dfl(void)
{
	signal(SIGCHLD, SIG_DFL);
}

__attribute__((constructor)) static void
init(void)
{
	atexit(dfl);
}
