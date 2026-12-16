/* wltest: a Wayland client for the tests
 *
 *   wltest state              workspaces and toplevels, as taskbars see them
 *   wltest ws NAME            activate a workspace
 *   wltest act|close|fs ID    activate, close or fullscreen a toplevel by app_id
 *   wltest window ID          map a window; print each size it's given, and closed when asked to
 *   wltest layer ZONE         map a left bar with an exclusive zone of ZONE
 *   wltest lock SECONDS       lock the session, wait, then unlock
 *   wltest move X Y           move a virtual pointer
 *   wltest click X Y BUTTON   click there (272 left, 273 right, 274 middle)
 *   wltest drag X Y X2 Y2     drag from there with the left button, in steps, to X2 Y2
 *   wltest scroll X Y STEPS   scroll there, positive is down
 */
#define _GNU_SOURCE
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include "ext-session-lock-v1-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#define MAXN 64

struct tl {
	struct zwlr_foreign_toplevel_handle_v1 *h;
	char id[64];
	int active, fullscreen, outputs, closed;
} tls[MAXN];
struct ws {
	struct ext_workspace_handle_v1 *h;
	char name[32];
	int active, removed;
} wss[MAXN];
static int ntl, nws, width, height, running = 1, locked;
static struct wl_display *dpy;
static struct wl_compositor *comp;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_output *outs[8];
static int nouts;
static struct xdg_wm_base *wm;
static struct zwlr_layer_shell_v1 *layershell;
static struct ext_session_lock_manager_v1 *lockmgr;
static struct ext_workspace_manager_v1 *wsmgr;
static struct zwlr_foreign_toplevel_manager_v1 *tlmgr;
static struct zwlr_virtual_pointer_manager_v1 *vpmgr;

static void
die(const char *msg)
{
	fprintf(stderr, "wltest: %s\n", msg);
	exit(1);
}

static struct wl_buffer *
buffer(int w, int h, uint32_t argb)
{
	int fd = memfd_create("wltest", MFD_CLOEXEC), i;
	struct wl_shm_pool *pool;
	struct wl_buffer *b;
	uint32_t *px;

	if (fd < 0 || ftruncate(fd, w * h * 4) < 0
			|| (px = mmap(NULL, w * h * 4, PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED)
		die("no buffer");
	for (i = 0; i < w * h; i++)
		px[i] = argb;
	munmap(px, w * h * 4);
	pool = wl_shm_create_pool(shm, fd, w * h * 4);
	b = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	return b;
}

/* foreign toplevels */
static void tlnop(void *d, struct zwlr_foreign_toplevel_handle_v1 *h) {}
static void tltitle(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s) {}
static void tlappid(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, const char *s)
{ snprintf(((struct tl *)d)->id, 64, "%s", s); }
static void tlenter(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o)
{ ((struct tl *)d)->outputs++; }
static void tlleave(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o)
{ ((struct tl *)d)->outputs--; }
static void tlclosed(void *d, struct zwlr_foreign_toplevel_handle_v1 *h)
{ ((struct tl *)d)->closed = 1; }
static void tlparent(void *d, struct zwlr_foreign_toplevel_handle_v1 *h,
	struct zwlr_foreign_toplevel_handle_v1 *p) {}
static void
tlstate(void *d, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *a)
{
	struct tl *t = d;
	uint32_t *e;

	t->active = t->fullscreen = 0;
	wl_array_for_each(e, a) {
		t->active |= *e == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED;
		t->fullscreen |= *e == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN;
	}
}
static const struct zwlr_foreign_toplevel_handle_v1_listener tll = {
	tltitle, tlappid, tlenter, tlleave, tlstate, tlnop, tlclosed, tlparent,
};
static void
newtl(void *d, struct zwlr_foreign_toplevel_manager_v1 *m, struct zwlr_foreign_toplevel_handle_v1 *h)
{
	if (ntl == MAXN)
		die("too many toplevels");
	tls[ntl].h = h;
	zwlr_foreign_toplevel_handle_v1_add_listener(h, &tll, &tls[ntl++]);
}
static void tlfinished(void *d, struct zwlr_foreign_toplevel_manager_v1 *m) {}
static const struct zwlr_foreign_toplevel_manager_v1_listener tlml = { newtl, tlfinished };

/* workspaces */
static void wsid(void *d, struct ext_workspace_handle_v1 *h, const char *s) {}
static void wsname(void *d, struct ext_workspace_handle_v1 *h, const char *s)
{ snprintf(((struct ws *)d)->name, 32, "%s", s); }
static void wscoords(void *d, struct ext_workspace_handle_v1 *h, struct wl_array *a) {}
static void wsstate(void *d, struct ext_workspace_handle_v1 *h, uint32_t s)
{ ((struct ws *)d)->active = s & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE; }
static void wscaps(void *d, struct ext_workspace_handle_v1 *h, uint32_t c) {}
static void wsremoved(void *d, struct ext_workspace_handle_v1 *h)
{ ((struct ws *)d)->removed = 1; }
static const struct ext_workspace_handle_v1_listener wsl = {
	wsid, wsname, wscoords, wsstate, wscaps, wsremoved,
};
static void gcaps(void *d, struct ext_workspace_group_handle_v1 *g, uint32_t c) {}
static void gout(void *d, struct ext_workspace_group_handle_v1 *g, struct wl_output *o) {}
static void gws(void *d, struct ext_workspace_group_handle_v1 *g, struct ext_workspace_handle_v1 *w) {}
static void grm(void *d, struct ext_workspace_group_handle_v1 *g) {}
static const struct ext_workspace_group_handle_v1_listener gl = { gcaps, gout, gout, gws, gws, grm };
static void
newgroup(void *d, struct ext_workspace_manager_v1 *m, struct ext_workspace_group_handle_v1 *g)
{
	ext_workspace_group_handle_v1_add_listener(g, &gl, NULL);
}
static void
newws(void *d, struct ext_workspace_manager_v1 *m, struct ext_workspace_handle_v1 *h)
{
	if (nws == MAXN)
		die("too many workspaces");
	wss[nws].h = h;
	ext_workspace_handle_v1_add_listener(h, &wsl, &wss[nws++]);
}
static void wsnop(void *d, struct ext_workspace_manager_v1 *m) {}
static const struct ext_workspace_manager_v1_listener wsml = { newgroup, newws, wsnop, wsnop };

/* windows, layer surfaces and lock surfaces */
static void
wmping(void *d, struct xdg_wm_base *b, uint32_t serial)
{
	xdg_wm_base_pong(b, serial);
}
static const struct xdg_wm_base_listener wml = { wmping };

static void
xsconfigure(void *d, struct xdg_surface *xs, uint32_t serial)
{
	struct wl_surface *s = d;

	xdg_surface_ack_configure(xs, serial);
	printf("size %d %d\n", width, height);
	fflush(stdout);
	wl_surface_attach(s, buffer(width ? width : 200, height ? height : 150, 0xff3a1f86), 0, 0);
	wl_surface_commit(s);
}
static const struct xdg_surface_listener xsl = { xsconfigure };
static void
tconfigure(void *d, struct xdg_toplevel *t, int32_t w, int32_t h, struct wl_array *s)
{
	width = w;
	height = h;
}
static void tclose(void *d, struct xdg_toplevel *t) { running = 0; }
static void tbounds(void *d, struct xdg_toplevel *t, int32_t w, int32_t h) {}
static void tcaps(void *d, struct xdg_toplevel *t, struct wl_array *c) {}
static const struct xdg_toplevel_listener tl = { tconfigure, tclose, tbounds, tcaps };

static void
lsconfigure(void *d, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h)
{
	struct wl_surface *s = d;

	zwlr_layer_surface_v1_ack_configure(ls, serial);
	wl_surface_attach(s, buffer(w, h, 0xff000000), 0, 0);
	wl_surface_commit(s);
}
static void lsclosed(void *d, struct zwlr_layer_surface_v1 *ls) { running = 0; }
static const struct zwlr_layer_surface_v1_listener lsl = { lsconfigure, lsclosed };

static void
lkconfigure(void *d, struct ext_session_lock_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h)
{
	struct wl_surface *s = d;

	ext_session_lock_surface_v1_ack_configure(ls, serial);
	wl_surface_attach(s, buffer(w, h, 0xff000000), 0, 0);
	wl_surface_commit(s);
}
static const struct ext_session_lock_surface_v1_listener lksl = { lkconfigure };
static void lklocked(void *d, struct ext_session_lock_v1 *l) { locked = 1; }
static void lkfinished(void *d, struct ext_session_lock_v1 *l) { die("lock refused"); }
static const struct ext_session_lock_v1_listener lkl = { lklocked, lkfinished };

static void
global(void *d, struct wl_registry *r, uint32_t name, const char *iface, uint32_t v)
{
#define IS(I) !strcmp(iface, I.name)
	if (IS(wl_compositor_interface))
		comp = wl_registry_bind(r, name, &wl_compositor_interface, 4);
	else if (IS(wl_shm_interface))
		shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (IS(wl_seat_interface) && !seat)
		seat = wl_registry_bind(r, name, &wl_seat_interface, 1);
	else if (IS(wl_output_interface) && nouts < 8)
		outs[nouts++] = wl_registry_bind(r, name, &wl_output_interface, 1);
	else if (IS(xdg_wm_base_interface)) {
		wm = wl_registry_bind(r, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(wm, &wml, NULL);
	} else if (IS(zwlr_layer_shell_v1_interface))
		layershell = wl_registry_bind(r, name, &zwlr_layer_shell_v1_interface, 1);
	else if (IS(ext_session_lock_manager_v1_interface))
		lockmgr = wl_registry_bind(r, name, &ext_session_lock_manager_v1_interface, 1);
	else if (IS(zwlr_virtual_pointer_manager_v1_interface))
		vpmgr = wl_registry_bind(r, name, &zwlr_virtual_pointer_manager_v1_interface, 1);
	else if (IS(ext_workspace_manager_v1_interface)) {
		wsmgr = wl_registry_bind(r, name, &ext_workspace_manager_v1_interface, 1);
		ext_workspace_manager_v1_add_listener(wsmgr, &wsml, NULL);
	} else if (IS(zwlr_foreign_toplevel_manager_v1_interface)) {
		tlmgr = wl_registry_bind(r, name, &zwlr_foreign_toplevel_manager_v1_interface, 3);
		zwlr_foreign_toplevel_manager_v1_add_listener(tlmgr, &tlml, NULL);
	}
#undef IS
}
static void globalremove(void *d, struct wl_registry *r, uint32_t name) {}
static const struct wl_registry_listener regl = { global, globalremove };

/* dispatch for ms milliseconds */
static void
pump(int ms)
{
	struct timespec t0, t;
	struct pollfd p = { .fd = wl_display_get_fd(dpy), .events = POLLIN };
	int left;

	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (;;) {
		clock_gettime(CLOCK_MONOTONIC, &t);
		left = ms - (int)((t.tv_sec - t0.tv_sec) * 1000 + (t.tv_nsec - t0.tv_nsec) / 1000000);
		if (left <= 0 || !running)
			return;
		wl_display_flush(dpy);
		if (poll(&p, 1, left) > 0 && wl_display_dispatch(dpy) < 0)
			die("display gone");
	}
}

static struct tl *
findtl(const char *id)
{
	int i;
	for (i = 0; i < ntl; i++)
		if (!tls[i].closed && !strcmp(tls[i].id, id))
			return &tls[i];
	die("no such toplevel");
	return NULL;
}

static void
state(void)
{
	int i;

	wl_display_roundtrip(dpy);
	for (i = 0; i < nws; i++)
		if (!wss[i].removed)
			printf("ws %s%s\n", wss[i].name, wss[i].active ? " active" : "");
	for (i = 0; i < ntl; i++)
		if (!tls[i].closed)
			printf("top %s%s%s%s\n", tls[i].id, tls[i].active ? " active" : "",
				tls[i].outputs > 0 ? " shown" : "", tls[i].fullscreen ? " fullscreen" : "");
}

static void
pointer(int argc, char *argv[])
{
	struct zwlr_virtual_pointer_v1 *vp;
	uint32_t x, y, b, t = 1;
	int i;

	if (!vpmgr || !seat || argc < 4)
		die("no virtual pointer");
	vp = zwlr_virtual_pointer_manager_v1_create_virtual_pointer(vpmgr, seat);
	x = atoi(argv[2]);
	y = atoi(argv[3]);
	zwlr_virtual_pointer_v1_motion_absolute(vp, t++, x, y, 1280, 720);
	zwlr_virtual_pointer_v1_frame(vp);
	wl_display_roundtrip(dpy);
	if ((!strcmp(argv[1], "click") && argc > 4) || (!strcmp(argv[1], "drag") && argc > 5)) {
		b = *argv[1] == 'c' ? atoi(argv[4]) : 272; /* drag: left, let go at argv[4], argv[5] */
		usleep(50000);
		zwlr_virtual_pointer_v1_button(vp, t++, b, WL_POINTER_BUTTON_STATE_PRESSED);
		zwlr_virtual_pointer_v1_frame(vp);
		for (i = 1; *argv[1] == 'd' && i <= 8; i++) {
			wl_display_roundtrip(dpy);
			usleep(30000);
			zwlr_virtual_pointer_v1_motion_absolute(vp, t++, x + ((int)atoi(argv[4]) - (int)x) * i / 8,
				y + ((int)atoi(argv[5]) - (int)y) * i / 8, 1280, 720);
			zwlr_virtual_pointer_v1_frame(vp);
		}
		zwlr_virtual_pointer_v1_button(vp, t++, b, WL_POINTER_BUTTON_STATE_RELEASED);
		zwlr_virtual_pointer_v1_frame(vp);
	} else if (!strcmp(argv[1], "scroll") && argc > 4) {
		usleep(50000);
		zwlr_virtual_pointer_v1_axis_source(vp, WL_POINTER_AXIS_SOURCE_WHEEL);
		zwlr_virtual_pointer_v1_axis_discrete(vp, t++, WL_POINTER_AXIS_VERTICAL_SCROLL,
			wl_fixed_from_int(15 * atoi(argv[4])), atoi(argv[4]));
		zwlr_virtual_pointer_v1_frame(vp);
	}
	wl_display_roundtrip(dpy);
	zwlr_virtual_pointer_v1_destroy(vp);
	wl_display_roundtrip(dpy);
}

int
main(int argc, char *argv[])
{
	struct wl_surface *s;
	struct xdg_surface *xs;
	struct xdg_toplevel *t;
	struct zwlr_layer_surface_v1 *ls;
	struct ext_session_lock_v1 *lk;
	struct ext_session_lock_surface_v1 *lss;
	int i;

	if (argc < 2)
		die("usage: wltest state|ws|act|close|fs|window|layer|lock|move|click|drag|scroll ...");
	if (!(dpy = wl_display_connect(NULL)))
		die("cannot connect");
	wl_registry_add_listener(wl_display_get_registry(dpy), &regl, NULL);
	wl_display_roundtrip(dpy);
	wl_display_roundtrip(dpy);
	wl_display_roundtrip(dpy);

	if (!strcmp(argv[1], "state")) {
		state();
	} else if (!strcmp(argv[1], "ws") && argc > 2) {
		for (i = 0; i < nws && strcmp(wss[i].name, argv[2]); i++)
			;
		if (i == nws || !wsmgr)
			die("no such workspace");
		ext_workspace_handle_v1_activate(wss[i].h);
		ext_workspace_manager_v1_commit(wsmgr);
		wl_display_roundtrip(dpy);
		state();
	} else if (!strcmp(argv[1], "act") && argc > 2) {
		zwlr_foreign_toplevel_handle_v1_activate(findtl(argv[2])->h, seat);
		wl_display_roundtrip(dpy);
		state();
	} else if (!strcmp(argv[1], "close") && argc > 2) {
		zwlr_foreign_toplevel_handle_v1_close(findtl(argv[2])->h);
		wl_display_roundtrip(dpy);
	} else if (!strcmp(argv[1], "fs") && argc > 2) {
		zwlr_foreign_toplevel_handle_v1_set_fullscreen(findtl(argv[2])->h, NULL);
		wl_display_roundtrip(dpy);
		state();
	} else if (!strcmp(argv[1], "window") && argc > 2) {
		s = wl_compositor_create_surface(comp);
		xs = xdg_wm_base_get_xdg_surface(wm, s);
		xdg_surface_add_listener(xs, &xsl, s);
		t = xdg_surface_get_toplevel(xs);
		xdg_toplevel_add_listener(t, &tl, NULL);
		xdg_toplevel_set_app_id(t, argv[2]);
		xdg_toplevel_set_title(t, argv[2]);
		wl_surface_commit(s);
		while (running && wl_display_dispatch(dpy) >= 0)
			;
		if (!running)
			puts("closed");
	} else if (!strcmp(argv[1], "layer") && argc > 2) {
		if (!layershell)
			die("no layer shell");
		s = wl_compositor_create_surface(comp);
		ls = zwlr_layer_shell_v1_get_layer_surface(layershell, s, NULL,
			ZWLR_LAYER_SHELL_V1_LAYER_TOP, "wltest");
		zwlr_layer_surface_v1_add_listener(ls, &lsl, s);
		zwlr_layer_surface_v1_set_anchor(ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
			| ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
		zwlr_layer_surface_v1_set_size(ls, atoi(argv[2]), 0);
		zwlr_layer_surface_v1_set_exclusive_zone(ls, atoi(argv[2]));
		wl_surface_commit(s);
		while (running && wl_display_dispatch(dpy) >= 0)
			;
	} else if (!strcmp(argv[1], "lock") && argc > 2) {
		if (!lockmgr)
			die("no session lock");
		lk = ext_session_lock_manager_v1_lock(lockmgr);
		ext_session_lock_v1_add_listener(lk, &lkl, NULL);
		for (i = 0; i < nouts; i++) {
			s = wl_compositor_create_surface(comp);
			lss = ext_session_lock_v1_get_lock_surface(lk, s, outs[i]);
			ext_session_lock_surface_v1_add_listener(lss, &lksl, s);
		}
		while (!locked && wl_display_dispatch(dpy) >= 0)
			;
		puts("locked");
		fflush(stdout);
		pump(atoi(argv[2]) * 1000);
		ext_session_lock_v1_unlock_and_destroy(lk);
		wl_display_roundtrip(dpy);
		puts("unlocked");
	} else if (!strcmp(argv[1], "move") || !strcmp(argv[1], "click") || !strcmp(argv[1], "drag")
			|| !strcmp(argv[1], "scroll")) {
		pointer(argc, argv);
	} else {
		die("unknown command");
	}
	wl_display_disconnect(dpy);
	return 0;
}
