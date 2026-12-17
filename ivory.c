#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <fcft/fcft.h>
#include <pixman.h>
#include <png.h>
#include <wayland-client.h>
#include "cursor-shape-v1-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "idle-inhibit-unstable-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

#define LENGTH(X)  (sizeof X / sizeof X[0])
#define MAX(A, B)  ((A) > (B) ? (A) : (B))
#define MIN(A, B)  ((A) < (B) ? (A) : (B))
#define ICONCACHE  32
#define LABELSZ    13 /* 3 UTF-8 characters */
#define MAXOUTS    8
#define MAXWS      32

typedef struct {
	int below; /* battery % */
	uint32_t fg, bg;
} BatColor;

#include "config.h"

typedef struct Task Task;
typedef struct Ws Ws;
typedef struct Group Group;

/* a protocol object's outputs */
typedef struct {
	struct wl_output *o[MAXOUTS];
	int n;
} Outs;

/* an app window, from wlr-foreign-toplevel-management */
struct Task {
	struct wl_list link; /* creation order */
	struct zwlr_foreign_toplevel_handle_v1 *h, *parent;
	char *appid;
	Outs outs;
	int active;
};

/* a workspace, from ext-workspace */
struct Ws {
	struct wl_list link;
	struct ext_workspace_handle_v1 *h;
	Group *group;
	char *name;
	uint32_t coord;
	int active;
};

struct Group {
	struct ext_workspace_group_handle_v1 *h;
	struct wl_list link;
	Outs outs;
};

enum { HitTask, HitWs, HitBat, HitClock, HitPin };

typedef struct {
	int y0, y1, kind;
	Task *t;
	Ws *w;
	const char *const *pin;
} Hit;

typedef struct {
	struct wl_list link;
	uint32_t name; /* in the registry */
	struct wl_output *out;
	struct zxdg_output_v1 *xo;
	struct wl_surface *s;
	struct zwlr_layer_surface_v1 *ls;
	struct wp_fractional_scale_v1 *fs;
	struct wp_viewport *vp;
	struct zwp_idle_inhibitor_v1 *inhibit;
	struct wl_callback *resync; /* a surface again, once any output's going is in */
	char *outname;
	int h;             /* logical, as configured */
	int ow;            /* the output's logical width */
	int scale120;      /* fractional scale, 0 until told */
	int iscale;        /* the output's integer scale otherwise */
	struct fcft_font *font;
	int fontscale;     /* 120ths the font was made for */
	uint64_t hash;
	Hit hits[MAXWS + 64];
	int nhits;
} Bar;

typedef struct {
	char *id; /* NULL: a free slot */
	int size;
	pixman_image_t *img; /* NULL: no icon found */
} Icon;

/* variables */
static struct wl_display *dpy;
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct wl_seat *seat;
static struct wl_pointer *pointer;
static struct zwlr_layer_shell_v1 *layershell;
static struct ext_workspace_manager_v1 *wsmgr;
static struct zwlr_foreign_toplevel_manager_v1 *toplevelmgr;
static struct wp_fractional_scale_manager_v1 *scalemgr;
static struct wp_viewporter *viewporter;
static struct wp_cursor_shape_manager_v1 *shapemgr;
static struct wp_cursor_shape_device_v1 *shapedev;
static struct zwp_idle_inhibit_manager_v1 *inhibitmgr;
static struct zxdg_output_manager_v1 *xoutmgr;
static struct wl_list bars;   /* Bar.link */
static struct wl_list tasks;  /* Task.link */
static struct wl_list wss;    /* Ws.link */
static struct wl_list groups; /* Group.link */
static int dirty;             /* something on the bars may have changed */
static Bar *pbar;             /* the bar under the pointer */
static double px, py;         /* where on it */
static Task *previewed;       /* the app hovered long enough, which moonchild shows */
static Task *dragged;         /* the app a left press holds; NULL once announced again, till found */
static const char *const *dragpin; /* or the pinned app it holds */
static int dragi;             /* its place in the bar's hits, or where it's asked to be */
static int drag;              /* 1: a left press on an app is held; 2: and it was moved */
static int owed;              /* orderedby hasn't announced the move asked of it yet */
static uint32_t enterserial;  /* for the cursor's shape */
static int ordered;           /* the compositor keeps the apps' order: orderedby */
static int hoverfd, clockfd, sigfd;
static double barscroll;      /* vertical scroll since the last step */
static int scrollwhat = -1;   /* the Hit kind it began on, pinned or none as HitTask; -1 till a scroll starts */
static char scrollapp[256];   /* with 0: the app whose windows it steps, else the bar's apps */
static double axisv;          /* this frame's vertical scroll */
static int axis120, axisinv;  /* its wheel 120ths, and whether natural scrolling flipped it */
static int axisfinger;        /* from a touchpad, not a wheel or trackpoint */
static int axisstop;
static int caffeine;          /* idle inhibited */
static char bat[16];
static const BatColor *batcol; /* NULL: statusfg on barbg */
static int batdue, shown;      /* a battery read is due; a bar has been drawn */
static Icon icons[ICONCACHE];  /* by app_id and pixel size, the oldest replaced */
static int iconnext;
static char *datadirs[16];     /* XDG_DATA_HOME, then XDG_DATA_DIRS */

static void
die(const char *msg)
{
	fprintf(stderr, "ivory: %s\n", msg);
	exit(1);
}

static void *
ecalloc(size_t n, size_t size)
{
	void *p = calloc(n, size);
	if (!p)
		die("out of memory");
	return p;
}

static char *
estrdup(const char *s)
{
	char *d = strdup(s);
	if (!d)
		die("out of memory");
	return d;
}

static int
hasout(Outs *os, struct wl_output *o)
{
	int i;
	for (i = 0; i < os->n; i++)
		if (os->o[i] == o)
			return 1;
	return 0;
}

static void
addout(Outs *os, struct wl_output *o)
{
	if (!hasout(os, o) && os->n < MAXOUTS)
		os->o[os->n++] = o;
	dirty = 1;
}

static void
delout(Outs *os, struct wl_output *o)
{
	int i;
	for (i = 0; i < os->n; i++)
		if (os->o[i] == o)
			os->o[i--] = os->o[--os->n];
	dirty = 1;
}

/* processes */
static void
spawn(const char *const *argv)
{
	sigset_t set;
	int fd;

	if (fork() == 0) {
		setsid();
		if (isatty(STDERR_FILENO) && (fd = open("/dev/null", O_RDWR)) >= 0) {
			dup2(fd, STDIN_FILENO);
			dup2(fd, STDOUT_FILENO);
			dup2(fd, STDERR_FILENO);
			if (fd > STDERR_FILENO)
				close(fd);
		}
		signal(SIGCHLD, SIG_DFL);
		signal(SIGPIPE, SIG_DFL);
		sigemptyset(&set); /* the signalfd blocked these */
		sigprocmask(SIG_SETMASK, &set, NULL);
		execvp(argv[0], (char *const *)argv);
		fprintf(stderr, "ivory: execvp %s failed\n", argv[0]);
		_exit(127);
	}
}

/* an app gets a scope of its own in the user manager's app.slice, so
 * systemd-oomd can kill it and not the session; without one it runs as is */
static void
launch(const char *const *cmd)
{
	const char *argv[64] = { "systemd-run", "--user", "--scope", "--slice=app.slice",
		"--collect", "--quiet", "--" };
	const char *dir = getenv("XDG_RUNTIME_DIR");
	char path[PATH_MAX];
	size_t n = 7;

	snprintf(path, sizeof(path), "%s/systemd/private", dir ? dir : "");
	if (!dir || access(path, F_OK)) {
		spawn(cmd);
		return;
	}
	while (*cmd && n < LENGTH(argv) - 1)
		argv[n++] = *cmd++;
	argv[n] = NULL;
	spawn(argv);
}

/* drawing */
static pixman_color_t
pixcolor(uint32_t c)
{
	return (pixman_color_t){
		.red = ((c >> 24) & 0xff) * 0x101,
		.green = ((c >> 16) & 0xff) * 0x101,
		.blue = ((c >> 8) & 0xff) * 0x101,
		.alpha = (c & 0xff) * 0x101,
	};
}

static void
fillrect(pixman_image_t *img, uint32_t col, int x, int y, int w, int h)
{
	pixman_color_t pc = pixcolor(col);
	pixman_image_fill_rectangles(PIXMAN_OP_SRC, img, &pc, 1,
		&(pixman_rectangle16_t){ x, y, w, h });
}

static uint32_t
utf8next(const char **s)
{
	const unsigned char *p = (const unsigned char *)*s;
	uint32_t cp;
	int n, i;

	if (p[0] < 0x80)
		cp = p[0], n = 1;
	else if ((p[0] & 0xe0) == 0xc0)
		cp = p[0] & 0x1f, n = 2;
	else if ((p[0] & 0xf0) == 0xe0)
		cp = p[0] & 0x0f, n = 3;
	else if ((p[0] & 0xf8) == 0xf0)
		cp = p[0] & 0x07, n = 4;
	else
		return *s += 1, 0xfffd;
	for (i = 1; i < n; i++) {
		if ((p[i] & 0xc0) != 0x80)
			return *s += i, 0xfffd;
		cp = cp << 6 | (p[i] & 0x3f);
	}
	*s += n;
	return cp;
}

/* returns the end x; with no img it only measures */
static int
drawtext(pixman_image_t *img, struct fcft_font *f, int x, int y, int maxx,
	const char *s, uint32_t col)
{
	pixman_color_t pc = pixcolor(col);
	pixman_image_t *fg = pixman_image_create_solid_fill(&pc);
	const struct fcft_glyph *g;

	while (*s) {
		if (!(g = fcft_rasterize_char_utf32(f, utf8next(&s), FCFT_SUBPIXEL_NONE)))
			continue;
		if (x + g->advance.x > maxx)
			break;
		if (img)
			pixman_image_composite32(PIXMAN_OP_OVER, g->is_color_glyph ? g->pix : fg,
				g->is_color_glyph ? NULL : g->pix, img, 0, 0, 0, 0,
				x + g->x, y + f->ascent - g->y, g->width, g->height);
		x += g->advance.x;
	}
	pixman_image_unref(fg);
	return x;
}

static int
drawline(pixman_image_t *img, struct fcft_font *f, int w, int y, const char *s, uint32_t col)
{
	drawtext(img, f, MAX(0, (w - drawtext(NULL, f, 0, 0, INT_MAX, s, 0)) / 2), y, w, s, col);
	return f->height;
}

/* org.qbittorrent.qBittorrent -> "qBi" */
static const char *
label(const char *id, char *buf)
{
	const char *dot = id ? strrchr(id, '.') : NULL;
	const char *s = dot && dot[1] ? dot + 1 : id ? id : "?", *e = s;
	int i;

	for (i = 0; i < 3 && *e; i++)
		utf8next(&e);
	snprintf(buf, LABELSZ, "%.*s", (int)(e - s), s);
	return buf;
}

/* icons: app_id -> .desktop Icon= -> PNG */
static void
initdatadirs(void)
{
	static char home[256], dirs[1024];
	const char *e;
	char *d;
	int n = 0;

	if ((e = getenv("XDG_DATA_HOME")) && *e)
		snprintf(home, sizeof(home), "%s", e);
	else
		snprintf(home, sizeof(home), "%s/.local/share", getenv("HOME") ? getenv("HOME") : "");
	datadirs[n++] = home;
	e = getenv("XDG_DATA_DIRS");
	snprintf(dirs, sizeof(dirs), "%s", e && *e ? e : "/usr/local/share:/usr/share");
	for (d = strtok(dirs, ":"); d && n < (int)LENGTH(datadirs) - 1; d = strtok(NULL, ":"))
		datadirs[n++] = d;
}

/* reading a FIFO named like an icon or .desktop file would hang the bar */
static int
isfile(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

/* read Icon= from a .desktop file; if wmclass is set, StartupWMClass must match */
static int
desktopicon(const char *path, const char *wmclass, char *icon, size_t n)
{
	FILE *f = isfile(path) ? fopen(path, "r") : NULL;
	char *line = NULL, *v;
	size_t cap = 0;
	int inentry = 0, matched = !wmclass;

	if (!f)
		return 0;
	*icon = '\0';
	while (getline(&line, &cap, f) > 0 && !(inentry && line[0] == '[')) {
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] == '[')
			inentry = !strcmp(line, "[Desktop Entry]");
		else if (inentry && (v = strchr(line, '='))) {
			*v++ = '\0';
			if (!strcmp(line, "Icon") && !*icon)
				snprintf(icon, n, "%s", v);
			else if (wmclass && !strcmp(line, "StartupWMClass"))
				matched = !strcasecmp(v, wmclass);
		}
	}
	free(line);
	fclose(f);
	return matched && *icon;
}

static int
iconname(const char *id, char *icon, size_t n)
{
	char path[512];
	struct dirent *e;
	size_t len;
	DIR *d;
	int i, found = 0;

	for (i = 0; datadirs[i]; i++) {
		snprintf(path, sizeof(path), "%s/applications/%s.desktop", datadirs[i], id);
		if (desktopicon(path, NULL, icon, n))
			return 1;
	}
	for (i = 0; datadirs[i] && !found; i++) {
		snprintf(path, sizeof(path), "%s/applications", datadirs[i]);
		if (!(d = opendir(path)))
			continue;
		while (!found && (e = readdir(d))) {
			len = strlen(e->d_name);
			if (len < 9 || strcmp(e->d_name + len - 8, ".desktop"))
				continue;
			snprintf(path, sizeof(path), "%s/applications/%s", datadirs[i], e->d_name);
			found = (len - 8 == strlen(id) && !strncasecmp(e->d_name, id, len - 8))
				? desktopicon(path, NULL, icon, n) : desktopicon(path, id, icon, n);
		}
		closedir(d);
	}
	return found;
}

/* the smallest hicolor PNG at least size px, else the largest, else pixmaps */
static int
iconfile(const char *name, int size, char *out, size_t n)
{
	static const int sizes[] = { 16, 22, 24, 32, 36, 48, 64, 72, 96, 128, 192, 256, 384, 512 };
	char p[768];
	int i, j, found = 0;

	if (name[0] == '/') {
		snprintf(out, n, "%s", name);
		return isfile(out);
	}
	for (j = 0; j < (int)LENGTH(sizes); j++)
		for (i = 0; datadirs[i]; i++) {
			snprintf(p, sizeof(p), "%s/icons/hicolor/%dx%d/apps/%s.png",
				datadirs[i], sizes[j], sizes[j], name);
			if (isfile(p)) {
				snprintf(out, n, "%s", p);
				found = 1;
				if (sizes[j] >= size)
					return 1;
				break;
			}
		}
	if (found)
		return 1;
	snprintf(out, n, "/usr/share/pixmaps/%s.png", name);
	return isfile(out);
}

static pixman_image_t *
loadpng(const char *path, int size)
{
	png_image pi = { .version = PNG_IMAGE_VERSION };
	pixman_image_t *src, *dst;
	pixman_transform_t t;
	pixman_fixed_t *params;
	uint32_t *px = NULL, a;
	double scale;
	int nparams, w, h;
	size_t i;

	if (!png_image_begin_read_from_file(&pi, path))
		return NULL;
	/* 0xAARRGGBB words in native byte order */
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
	pi.format = PNG_FORMAT_ARGB;
#else
	pi.format = PNG_FORMAT_BGRA;
#endif
	w = pi.width, h = pi.height;
	if (w > 1024 || h > 1024 || !(px = malloc(PNG_IMAGE_SIZE(pi)))
			|| !png_image_finish_read(&pi, NULL, px, 0, NULL)) {
		png_image_free(&pi);
		free(px);
		return NULL;
	}
	for (i = 0; i < (size_t)w * h; i++) {
		a = px[i] >> 24;
		px[i] = a << 24 | ((px[i] >> 16 & 0xff) * a / 255) << 16
			| ((px[i] >> 8 & 0xff) * a / 255) << 8 | (px[i] & 0xff) * a / 255;
	}
	if (!(src = pixman_image_create_bits(PIXMAN_a8r8g8b8, w, h, px, w * 4))
			|| !(dst = pixman_image_create_bits(PIXMAN_a8r8g8b8, size, size, NULL, size * 4)))
		die("out of memory");
	scale = (double)MAX(w, h) / size;
	pixman_transform_init_scale(&t, pixman_double_to_fixed(scale), pixman_double_to_fixed(scale));
	pixman_image_set_transform(src, &t);
	params = pixman_filter_create_separable_convolution(&nparams,
		pixman_double_to_fixed(MAX(scale, 1)), pixman_double_to_fixed(MAX(scale, 1)),
		PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, 4, 4);
	pixman_image_set_filter(src, PIXMAN_FILTER_SEPARABLE_CONVOLUTION, params, nparams);
	free(params);
	pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, dst, 0, 0, 0, 0,
		(size - (int)(w / scale)) / 2, (size - (int)(h / scale)) / 2, size, size);
	pixman_image_unref(src);
	free(px);
	return dst;
}

static void
iconfree(Icon *ic)
{
	if (ic->img)
		pixman_image_unref(ic->img);
	free(ic->id);
	*ic = (Icon){ 0 };
}

static pixman_image_t *
icon(const char *id, int size)
{
	char name[256], path[768], *p;
	const char *dot;
	Icon *ic;
	int i;

	if (!id || !*id || strchr(id, '/') || size <= 0)
		return NULL;
	for (i = 0; i < ICONCACHE; i++)
		if (icons[i].id && icons[i].size == size && !strcmp(icons[i].id, id))
			return icons[i].img;
	iconfree(ic = &icons[iconnext]);
	iconnext = (iconnext + 1) % ICONCACHE;
	ic->id = estrdup(id);
	ic->size = size;
	if (iconname(id, name, sizeof(name)) && iconfile(name, size, path, sizeof(path)))
		return ic->img = loadpng(path, size);
	snprintf(name, sizeof(name), "%s", (dot = strrchr(id, '.')) && dot[1] ? dot + 1 : id);
	for (p = name; *p; p++)
		*p = tolower((unsigned char)*p);
	if (iconfile(id, size, path, sizeof(path))
			|| (strcmp(name, id) && iconfile(name, size, path, sizeof(path))))
		ic->img = loadpng(path, size);
	return ic->img;
}

/* battery */
static FILE *
batopen(const char *file)
{
	char path[128];
	snprintf(path, sizeof(path), "/sys/class/power_supply/%s/%s", battery, file);
	return fopen(path, "r");
}

/* a number from the battery's sysfs dir, -1 if it's missing */
static long long
readbat(const char *file)
{
	FILE *f = batopen(file);
	long long v = -1;
	if (f && fscanf(f, "%lld", &v) != 1)
		v = -1;
	if (f)
		fclose(f);
	return v;
}

/* now/full rather than capacity: some drivers (sbs) report capacity
 * against the design capacity, which a worn battery never reaches */
static int
batpct(void)
{
	long long now, full, cap;
	if (((now = readbat("charge_now")) >= 0 && (full = readbat("charge_full")) > 0)
			|| ((now = readbat("energy_now")) >= 0 && (full = readbat("energy_full")) > 0))
		return MIN((now * 100 + full / 2) / full, 100);
	cap = readbat("capacity");
	return MIN(cap, 100); /* some report >100 while charging */
}

/* a wall-clock timer, so the clock is right straight after a suspend */
static void
tick(void)
{
	struct itimerspec next = { 0 };
	struct timespec now;
	static int mins;
	uint64_t n;

	while (read(clockfd, &n, sizeof(n)) > 0)
		;
	clock_gettime(CLOCK_REALTIME, &now);
	next.it_value.tv_sec = now.tv_sec / 60 * 60 + 60;
	timerfd_settime(clockfd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &next, NULL);
	dirty = 1;
	batdue |= !(mins++ % batmins);
}

/* after a frame: reading the battery stalls, e.g. 37 ms */
static void
batread(void)
{
	char was[sizeof(bat)];
	const BatColor *wascol = batcol;
	FILE *f;
	int pct, ac, i;

	batdue = 0;
	memcpy(was, bat, sizeof(bat));
	pct = batpct();
	ac = !(f = batopen("status")) || fgetc(f) != 'D'; /* only Discharging starts with D */
	if (f)
		fclose(f);
	if (pct >= 0)
		snprintf(bat, sizeof(bat), "%d%%%s", pct, ac ? batcharging : "");
	else
		bat[0] = '\0';
	for (batcol = NULL, i = LENGTH(batcolors); pct >= 0 && i-- > 0; )
		if (pct < batcolors[i].below)
			batcol = &batcolors[i];
	dirty |= strcmp(was, bat) || wascol != batcol;
}

/* FNV-1a */
static uint64_t
fnv(uint64_t h, const void *p, size_t n)
{
	const unsigned char *b = p;
	while (n--)
		h = (h ^ *b++) * 0x100000001b3ULL;
	return h;
}

static int
scale120(Bar *b)
{
	return b->scale120 ? b->scale120 : 120 * MAX(1, b->iscale);
}

static struct fcft_font *
barfont(Bar *b)
{
	char attr[32];

	if (b->font && b->fontscale == scale120(b))
		return b->font;
	fcft_destroy(b->font); /* NULL-safe */
	b->fontscale = scale120(b);
	snprintf(attr, sizeof(attr), "dpi=%d", 96 * b->fontscale / 120);
	return b->font = fcft_from_name(LENGTH(fonts), fonts, attr);
}

static void
bufrelease(void *data, struct wl_buffer *buf)
{
	wl_buffer_destroy(buf);
}

static const struct wl_buffer_listener buflistener = { .release = bufrelease };

/* the bar's apps: open windows here with no parent, then pinned apps that aren't */
static int
barapps(Bar *b, Hit *out, int max)
{
	Task *t;
	int n = 0, i, open[LENGTH(pinned)] = { 0 };

	wl_list_for_each(t, &tasks, link) {
		if (t->parent || !hasout(&t->outs, b->out))
			continue;
		if (n < max)
			out[n++] = (Hit){ .kind = HitTask, .t = t };
		for (i = 0; i < (int)LENGTH(pinned); i++)
			open[i] |= t->appid && !strcmp(t->appid, pinned[i][0]);
	}
	for (i = 0; i < (int)LENGTH(pinned); i++)
		if (!open[i] && n < max)
			out[n++] = (Hit){ .kind = HitPin, .pin = pinned[i] };
	return n;
}

/* the workspaces shown on b, by their coordinates */
static int
barws(Bar *b, Ws **out)
{
	Ws *w;
	int n = 0, i;

	wl_list_for_each(w, &wss, link) {
		if (!w->group || !hasout(&w->group->outs, b->out) || n >= MAXWS)
			continue;
		for (i = n++; i > 0 && out[i - 1]->coord > w->coord; i--)
			out[i] = out[i - 1];
		out[i] = w;
	}
	return n;
}

/* an app is current if it or one of its dialogs is */
static int
current(Task *t)
{
	Task *d;

	if (t->active)
		return 1;
	wl_list_for_each(d, &tasks, link) /* or a dialog of it, or of that */
		if (d->parent == t->h && current(d))
			return 1;
	return 0;
}

static void
drawbar(Bar *b)
{
	int s = scale120(b), bw = (barwidth * s + 119) / 120, bh = (b->h * s + 119) / 120;
	int pad = barpad * s / 120, y, bottom, i, n, nws, sel, size, fd;
	int isz = bw - 2 * pad, th = isz + pad / 2, gap = pad / 2, span;
	char clk[LENGTH(clockfmt)][32] = { { 0 } }, lb[LABELSZ];
	uint64_t hash = 0xcbf29ce484222325ULL;
	struct wl_shm_pool *pool;
	struct wl_buffer *buf;
	struct timespec now;
	struct fcft_font *f;
	pixman_image_t *img, *dim, *ic;
	Hit apps[LENGTH(b->hits)], *h;
	Ws *ws[MAXWS];
	const char *id;
	void *data;

	if (!b->ls || !b->h || bw <= 0 || bh <= 0 || !(f = barfont(b)))
		return;
	clock_gettime(CLOCK_REALTIME, &now);
	for (i = 0; i < (int)LENGTH(clockfmt); i++)
		strftime(clk[i], sizeof(clk[i]), clockfmt[i], localtime(&now.tv_sec));
	nws = barws(b, ws);
	n = barapps(b, apps, LENGTH(apps) - nws - 2);
	for (i = 0; i < n; i++) { /* hits point at them: their addresses count */
		hash = fnv(hash, &apps[i].t, sizeof(apps[i].t));
		hash = fnv(hash, &apps[i].pin, sizeof(apps[i].pin));
		if (apps[i].t) {
			sel = current(apps[i].t);
			hash = fnv(hash, &sel, sizeof(sel));
			if (apps[i].t->appid)
				hash = fnv(hash, apps[i].t->appid, strlen(apps[i].t->appid) + 1);
		}
	}
	for (i = 0; i < nws; i++) {
		hash = fnv(hash, &ws[i], sizeof(ws[i]));
		hash = fnv(hash, &ws[i]->active, sizeof(ws[i]->active));
		hash = fnv(hash, ws[i]->name, strlen(ws[i]->name) + 1);
	}
	hash = fnv(hash, &s, sizeof(s));
	hash = fnv(hash, &b->h, sizeof(b->h));
	hash = fnv(hash, bat, sizeof(bat));
	hash = fnv(hash, clk, sizeof(clk));
	hash = fnv(hash, &caffeine, sizeof(caffeine));
	if (hash == b->hash)
		return;
	b->hash = hash;

	size = bw * bh * 4;
	if ((fd = memfd_create("ivory", MFD_CLOEXEC)) < 0 || ftruncate(fd, size) < 0
			|| (data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED)
		die("cannot make a buffer");
	pool = wl_shm_create_pool(shm, fd, size);
	buf = wl_shm_pool_create_buffer(pool, 0, bw, bh, bw * 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	wl_buffer_add_listener(buf, &buflistener, NULL);
	if (!(img = pixman_image_create_bits_no_clear(PIXMAN_a8r8g8b8, bw, bh, data, bw * 4)))
		die("out of memory");
	fillrect(img, barbg, 0, 0, bw, bh);
	b->nhits = 0;

	/* bottom: battery, then the clock */
	bottom = y = bh - (int)LENGTH(clockfmt) * f->height - (*bat ? f->height + pad / 2 : 0);
	if (*bat) {
		if (batcol)
			fillrect(img, batcol->bg, pad / 2, y - pad / 4, bw - pad, f->height + pad / 2);
		y += pad / 2 + drawline(img, f, bw, y, bat, batcol ? batcol->fg : statusfg);
		b->hits[b->nhits++] = (Hit){ .y0 = bottom, .y1 = y, .kind = HitBat };
	}
	if (caffeine)
		fillrect(img, selbg, pad / 2, y - pad / 4, bw - pad, (int)LENGTH(clockfmt) * f->height + pad / 2);
	b->hits[b->nhits++] = (Hit){ .y0 = y, .y1 = bh, .kind = HitClock };
	for (i = 0; i < (int)LENGTH(clockfmt); i++)
		y += drawline(img, f, bw, y, clk[i], caffeine ? selfg : statusfg);

	/* top: the workspaces, the current one highlighted */
	y = 0;
	for (i = 0; i < nws; i++) {
		int rh = f->height + pad / 2;
		if (ws[i]->active)
			fillrect(img, selbg, pad / 2, y, bw - pad, rh);
		drawline(img, f, bw, y + pad / 4, ws[i]->name, ws[i]->active ? selfg : statusfg);
		b->hits[b->nhits++] = (Hit){ .y0 = y, .y1 = y + rh, .kind = HitWs, .w = ws[i] };
		y += rh + pad / 4;
	}

	/* apps, centred on the bar */
	span = n * (th + gap) - gap;
	y = MAX(y + 2 * pad, MIN((bh - span) / 2, bottom - pad - span));
	dim = pixman_image_create_solid_fill(&(pixman_color_t){ .alpha = pinalpha * 0x101 });
	for (i = 0; i < n && y + th <= bottom - pad && b->nhits < (int)LENGTH(b->hits); i++) {
		*(h = &b->hits[b->nhits++]) = apps[i];
		h->y0 = y;
		h->y1 = y + th;
		id = h->t ? h->t->appid : h->pin[0];
		if ((sel = h->t && current(h->t)))
			fillrect(img, selbg, pad / 4, y, bw - pad / 2, th);
		if ((ic = icon(id, isz)))
			pixman_image_composite32(PIXMAN_OP_OVER, ic, h->t ? NULL : dim, img, 0, 0, 0, 0,
				pad, y + pad / 4, isz, isz);
		else
			drawline(img, f, bw, y + (th - f->height) / 2, label(id, lb),
				sel ? selfg : h->t ? barfg : (barfg & ~0xffu) | pinalpha);
		y += th + gap;
	}
	pixman_image_unref(dim);
	pixman_image_unref(img);
	munmap(data, size);

	if (b->vp)
		wp_viewport_set_destination(b->vp, barwidth, b->h);
	else
		wl_surface_set_buffer_scale(b->s, s / 120);
	wl_surface_attach(b->s, buf, 0, 0);
	wl_surface_damage_buffer(b->s, 0, 0, bw, bh);
	wl_surface_commit(b->s);
	shown = 1;
}

static void
drawall(void)
{
	Bar *b;

	dirty = 0;
	wl_list_for_each(b, &bars, link)
		drawbar(b);
}

/* the bar entry under the pointer; with core, only an app icon's own pixels, off its edges */
static Hit *
hitat(Bar *b, int core)
{
	int s = scale120(b), x = (int)(px * s / 120), y = (int)(py * s / 120);
	int pad = barpad * s / 120, isz = (barwidth * s + 119) / 120 - 2 * pad, e = 3 * s / 120, i;
	pixman_image_t *ic;
	Hit *h;

	if (dirty) /* hits must not point at windows that just went */
		drawall();
	for (i = 0; i < b->nhits; i++) {
		if (y < (h = &b->hits[i])->y0 || y >= h->y1)
			continue;
		if (!core)
			return h;
		x -= pad; /* drawbar's icon square */
		y -= h->y0 + pad / 4;
		if (!(h->t || h->pin) || x < e || y < e || x >= isz - e || y >= isz - e)
			return NULL;
		ic = icon(h->t ? h->t->appid : h->pin[0], isz); /* a label has no pixels to test */
		return !ic || pixman_image_get_data(ic)[y * pixman_image_get_stride(ic) / 4 + x] >> 24 ? h : NULL;
	}
	return NULL;
}

static void
activate(Task *t)
{
	if (seat)
		zwlr_foreign_toplevel_handle_v1_activate(t->h, seat);
}

/* the app at h, or none: moonchild shows it beside the bar, other compositors take
 * the rectangle for a minimise hint; an empty one hides it */
static void
preview(Task *t, Hit *h)
{
	if (previewed && previewed != t && pbar)
		zwlr_foreign_toplevel_handle_v1_set_rectangle(previewed->h, pbar->s, 0, 0, 0, 0);
	if (t && t != previewed)
		zwlr_foreign_toplevel_handle_v1_set_rectangle(t->h, pbar->s, 0, h->y0 * 120 / scale120(pbar),
			barwidth, (h->y1 - h->y0) * 120 / scale120(pbar));
	previewed = t;
}

static void
shape(uint32_t s)
{
	if (shapedev)
		wp_cursor_shape_device_v1_set_shape(shapedev, enterserial, s);
}

/* hover() in ms, or never with 0 */
static void
hoverin(int ms)
{
	timerfd_settime(hoverfd, 0, &(struct itimerspec){ .it_value = { ms / 1000, ms % 1000 * 1000000 } }, NULL);
}

/* the pinned app held takes to's place, the ones between shifting over */
static void
movepin(const char *const *to)
{
	size_t i, j;

	for (i = 0; pinned[i] != dragpin; i++)
		;
	for (j = 0; pinned[j] != to; j++)
		;
	if (i < j)
		memmove(&pinned[i], &pinned[i + 1], (j - i) * sizeof(*pinned));
	else
		memmove(&pinned[j + 1], &pinned[j], (i - j) * sizeof(*pinned));
	pinned[j] = dragpin;
	dirty = 1;
}

/* the app held takes the place under the pointer, the apps between shifting over;
 * orderedby is asked to, a move at a time, each once the last is announced */
static void
dragto(Bar *b)
{
	Hit *h = hitat(b, 0), *d = &b->hits[dragi];
	char v[16];
	int k;

	if (owed)
		return;
	if (dragpin) { /* among the pinned, in ivory's order */
		if (dragi >= b->nhits || d->pin != dragpin) {
			drag = 0; /* it opened */
		} else if (h && h->kind == HitPin && h != d) {
			movepin(h->pin);
			drag = 2;
			dragi = h - b->hits;
		}
		return;
	}
	if (dragi >= b->nhits || d->kind != HitTask || (dragged && d->t != dragged)) {
		drag = 0; /* it went, or another came */
		return;
	}
	dragged = d->t;
	if (!h || h->kind != HitTask || h == d)
		return;
	drag = 2;
	if (ordered) {
		for (k = 0; b->hits[k].kind != HitTask; k++)
			;
		snprintf(v, sizeof(v), "%d", dragi - k + 1);
		setenv("FROM", v, 1);
		snprintf(v, sizeof(v), "%d", (int)(h - b->hits) - k + 1);
		setenv("TO", v, 1);
		spawn(taskmove);
		unsetenv("FROM");
		unsetenv("TO");
		owed = 1;
	} else {
		wl_list_remove(&dragged->link);
		wl_list_insert(h > d ? &h->t->link : h->t->link.prev, &dragged->link);
		dirty = 1;
	}
	dragi = h - b->hits;
}

static void
caffeinate(void)
{
	Bar *b;

	caffeine = !caffeine;
	wl_list_for_each(b, &bars, link) {
		if (caffeine && !b->inhibit && b->s && inhibitmgr)
			b->inhibit = zwp_idle_inhibit_manager_v1_create_inhibitor(inhibitmgr, b->s);
		else if (!caffeine && b->inhibit) {
			zwp_idle_inhibitor_v1_destroy(b->inhibit);
			b->inhibit = NULL;
		}
	}
	dirty = 1;
}

/* run a menu beside the bar at the pointer */
static void
menuat(Bar *b, const char *const *cmd)
{
	static const char *vars[] = { "MENUCOLS", "MENULINES", "MENUY", "MENUANCHOR", "MENUOUTPUT" };
	int below = py > b->h / 2, y = below ? b->h - (int)py : (int)py, i;
	char v[16];

	snprintf(v, sizeof(v), "%d", MAX(1, (b->ow ? b->ow - barwidth : 720) / menucell[0] - 4));
	setenv("MENUCOLS", v, 1);
	snprintf(v, sizeof(v), "%d", MAX(1, (b->h - y) / menucell[1] - 3));
	setenv("MENULINES", v, 1);
	snprintf(v, sizeof(v), "%d", y);
	setenv("MENUY", v, 1);
	setenv("MENUANCHOR", below ? "bottom-left" : "top-left", 1);
	setenv("MENUOUTPUT", b->outname ? b->outname : "", 1);
	spawn(cmd); /* the menu scopes what it starts */
	for (i = 0; i < (int)LENGTH(vars); i++)
		unsetenv(vars[i]);
}

/* an open app: left focuses it, or dragged moves it, right opens another, middle
 * closes it; a pinned app: left launches it here; another workspace: left goes there,
 * right moves the window there and follows, middle only moves it; the current one: left
 * the launcher, right the clipboard; the clock: left mutes; the battery: left toggles
 * caffeine; empty bar: left, right split; middle anywhere else does nothing */
static void
barclick(Bar *b, uint32_t button)
{
	Hit *h = hitat(b, 0);
	Ws *ws[MAXWS];
	size_t i;
	char v[16];

	if (button < BTN_LEFT || button > BTN_MIDDLE)
		return;
	preview(NULL, NULL);
	hoverin(0); /* it may be focused next */
	if (h && h->kind == HitWs && !h->w->active && button == BTN_LEFT) {
		ext_workspace_handle_v1_activate(h->w->h);
		ext_workspace_manager_v1_commit(wsmgr);
	} else if (h && h->kind == HitWs && !h->w->active) {
		for (i = 0, barws(b, ws); ws[i] != h->w; i++)
			;
		snprintf(v, sizeof(v), "%zu", i + 1);
		setenv("WS", v, 1);
		spawn(button == BTN_RIGHT ? wsfollow : wsmove);
		unsetenv("WS");
	} else if (button == BTN_MIDDLE) {
		if (h && h->kind == HitTask)
			zwlr_foreign_toplevel_handle_v1_close(h->t->h);
	} else if (!h) {
		spawn(button == BTN_LEFT ? splitbeside : splitbelow);
	} else if (h->kind == HitTask && button == BTN_RIGHT) {
		for (i = 0; i < LENGTH(pinned) && (!h->t->appid || strcmp(h->t->appid, pinned[i][0])); i++)
			;
		if (i < LENGTH(pinned)) /* other apps' commands are unknown */
			launch(pinned[i] + 1);
		else
			activate(h->t);
	} else if ((h->kind == HitTask || h->kind == HitPin) && button == BTN_LEFT) {
		dragged = h->t; /* focused or launched on release, unless dragged */
		dragpin = h->pin;
		dragi = h - b->hits;
		drag = 1;
		owed = 0;
		shape(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRABBING);
	} else if (h->kind == HitPin) {
		launch(h->pin + 1);
	} else if (h->kind == HitWs) {
		menuat(b, button == BTN_LEFT ? menucmd : clipcmd);
	} else if (button == BTN_LEFT) {
		if (h->kind == HitClock)
			spawn(mutecmd);
		else
			caffeinate();
	}
}

static void
hover(void)
{
	uint64_t n;
	Hit *h;

	if (read(hoverfd, &n, sizeof(n)) > 0 && pbar && (h = hitat(pbar, 1)) && h->t
			&& !current(h->t)) /* not the one in front */
		preview(h->t, h);
}

/* scrolling steps an app's windows (its icon), the apps (between them), the workspaces,
 * brightness (battery) or volume (clock) */
static void
barscrolled(Bar *b, double d)
{
	Hit *h;
	Task *ts[LENGTH(b->hits)], *t;
	Ws *ws[MAXWS];
	int n = 0, i, step;
	const char *app;

	if (scrollwhat < 0) { /* a new scroll steps at once */
		h = hitat(b, 0);
		app = !h ? NULL : h->t ? h->t->appid : h->pin ? h->pin[0] : NULL;
		snprintf(scrollapp, sizeof(scrollapp), "%s", app ? app : "");
		scrollwhat = h && h->kind != HitPin ? h->kind : HitTask;
		barscroll = copysign(scrollstep, d);
	} else if (fabs(barscroll += d) < scrollstep) {
		return;
	}
	step = barscroll > 0 ? +1 : -1;
	barscroll = 0;
	if (scrollwhat >= HitBat)
		spawn(scrollcmds[scrollwhat - HitBat][step > 0]);
	else if (scrollwhat == HitWs && wsmgr && (n = barws(b, ws))) {
		for (i = 0; i < n && !ws[i]->active; i++)
			;
		ext_workspace_handle_v1_activate(ws[((i < n ? i : 0) + step + n) % n]->h);
		ext_workspace_manager_v1_commit(wsmgr);
	} else if (scrollwhat == HitTask) { /* an app's windows, wherever they are, or the bar's apps */
		wl_list_for_each(t, &tasks, link)
			if (!t->parent && n < (int)LENGTH(ts) && (*scrollapp
					? t->appid && !strcmp(t->appid, scrollapp) : hasout(&t->outs, b->out)))
				ts[n++] = t;
		for (i = 0; i < n && !current(ts[i]); i++)
			;
		if (n)
			activate(ts[i < n ? (i + step + n) % n : step > 0 ? 0 : n - 1]);
	}
}

/* pointer */
static void pointermotion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y);

static void
pointerenter(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s,
	wl_fixed_t x, wl_fixed_t y)
{
	pbar = s ? wl_surface_get_user_data(s) : NULL;
	pointermotion(data, p, 0, x, y); /* resting where it came in counts as hovering */
	enterserial = serial;
	shape(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT);
}

static void
pointerleave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s)
{
	preview(NULL, NULL);
	pbar = NULL;
	drag = 0;
	hoverin(0);
}

static void
pointermotion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
	Hit *h;

	px = wl_fixed_to_double(x);
	py = wl_fixed_to_double(y);
	scrollwhat = -1;
	if (!pbar)
		return;
	if (drag) /* now: a release may come with it */
		dragto(pbar);
	else if (!drag && (!(h = hitat(pbar, 1)) || h->t != previewed)) {
		preview(NULL, NULL);
		if (h && h->t && !current(h->t))
			hoverin(hoverdelay);
	}
}

static void
pointerbutton(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time,
	uint32_t button, uint32_t state)
{
	if (pbar && state == WL_POINTER_BUTTON_STATE_PRESSED) {
		barclick(pbar, button);
		return;
	}
	if (drag == 1 && dragged)
		activate(dragged);
	else if (drag == 1 && dragpin)
		launch(dragpin + 1);
	shape(WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT); /* a drag's hand, if any */
	drag = 0;
}

static void
pointeraxis(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t v)
{
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
		axisv += wl_fixed_to_double(v);
}

static void
pointerframe(void *data, struct wl_pointer *p)
{
	if (axisstop)
		scrollwhat = -1;
	if (pbar && (axis120 || axisv))
		barscrolled(pbar, (axisfinger && !axisinv ? -1 : 1) * (axis120 ? axis120 * scrollstep / 120 : axisv));
	axisv = axis120 = axisinv = axisstop = 0;
}

static void
pointersource(void *data, struct wl_pointer *p, uint32_t source)
{
	axisfinger = source == WL_POINTER_AXIS_SOURCE_FINGER;
}

static void
pointerstop(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis)
{
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
		axisstop = 1; /* fingers lifted */
}

static void
pointerdiscrete(void *data, struct wl_pointer *p, uint32_t axis, int32_t discrete)
{
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL) /* before wl_seat 8 */
		axis120 += discrete * 120;
}

static void
pointer120(void *data, struct wl_pointer *p, uint32_t axis, int32_t v120)
{
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
		axis120 += v120;
}

static void
pointerdirection(void *data, struct wl_pointer *p, uint32_t axis, uint32_t dir)
{
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
		axisinv = dir == WL_POINTER_AXIS_RELATIVE_DIRECTION_INVERTED;
}

static const struct wl_pointer_listener pointerlistener = {
	.enter = pointerenter,
	.leave = pointerleave,
	.motion = pointermotion,
	.button = pointerbutton,
	.axis = pointeraxis,
	.frame = pointerframe,
	.axis_source = pointersource,
	.axis_stop = pointerstop,
	.axis_discrete = pointerdiscrete,
	.axis_value120 = pointer120,
	.axis_relative_direction = pointerdirection,
};

static void
seatcaps(void *data, struct wl_seat *s, uint32_t caps)
{
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !pointer) {
		pointer = wl_seat_get_pointer(s);
		wl_pointer_add_listener(pointer, &pointerlistener, NULL);
		if (shapemgr)
			shapedev = wp_cursor_shape_manager_v1_get_pointer(shapemgr, pointer);
	} else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && pointer) {
		if (shapedev)
			wp_cursor_shape_device_v1_destroy(shapedev);
		shapedev = NULL;
		wl_pointer_release(pointer);
		pointer = NULL;
		pbar = NULL;
	}
}

static void
seatname(void *data, struct wl_seat *s, const char *name)
{
}

static const struct wl_seat_listener seatlistener = { .capabilities = seatcaps, .name = seatname };

/* apps */
static void
tasktitle(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *title)
{
}

static void
taskappid(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, const char *id)
{
	Task *t = data;
	free(t->appid);
	t->appid = estrdup(id);
	dirty = 1;
}

static void
taskenter(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o)
{
	addout(&((Task *)data)->outs, o);
}

static void
taskleave(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_output *o)
{
	delout(&((Task *)data)->outs, o);
}

static void
taskstatechanged(void *data, struct zwlr_foreign_toplevel_handle_v1 *h, struct wl_array *st)
{
	Task *t = data;
	uint32_t *e;

	t->active = 0;
	wl_array_for_each(e, st)
		t->active |= *e == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED;
	dirty = 1;
}

static void
taskdone(void *data, struct zwlr_foreign_toplevel_handle_v1 *h) /* titles alone change nothing shown */
{
}

static void
taskclosed(void *data, struct zwlr_foreign_toplevel_handle_v1 *h)
{
	Task *t = data, *d;

	if (previewed == t) { /* its window, and moonchild's preview of it, gone; or announced again */
		previewed = NULL;
		hoverin(1);
	}
	if (dragged == t) { /* announced again, the move asked done; else gone */
		if (!owed)
			drag = 0;
		dragged = NULL;
		owed = 0;
	}
	wl_list_for_each(d, &tasks, link)
		if (d->parent == t->h)
			d->parent = NULL;
	wl_list_remove(&t->link);
	zwlr_foreign_toplevel_handle_v1_destroy(t->h);
	free(t->appid);
	free(t);
	dirty = 1;
}

static void
taskparent(void *data, struct zwlr_foreign_toplevel_handle_v1 *h,
	struct zwlr_foreign_toplevel_handle_v1 *parent)
{
	((Task *)data)->parent = parent;
	dirty = 1;
}

static const struct zwlr_foreign_toplevel_handle_v1_listener tasklistener = {
	.title = tasktitle,
	.app_id = taskappid,
	.output_enter = taskenter,
	.output_leave = taskleave,
	.state = taskstatechanged,
	.done = taskdone,
	.closed = taskclosed,
	.parent = taskparent,
};

static void
newtask(void *data, struct zwlr_foreign_toplevel_manager_v1 *m,
	struct zwlr_foreign_toplevel_handle_v1 *h)
{
	Task *t = ecalloc(1, sizeof(*t));

	t->h = h;
	wl_list_insert(tasks.prev, &t->link);
	zwlr_foreign_toplevel_handle_v1_add_listener(h, &tasklistener, t);
}

static void
tasksfinished(void *data, struct zwlr_foreign_toplevel_manager_v1 *m)
{
	zwlr_foreign_toplevel_manager_v1_destroy(m);
	toplevelmgr = NULL;
}

static const struct zwlr_foreign_toplevel_manager_v1_listener taskmgrlistener = {
	.toplevel = newtask,
	.finished = tasksfinished,
};

/* workspaces */
static void
groupcaps(void *data, struct ext_workspace_group_handle_v1 *h, uint32_t caps)
{
}

static void
groupenter(void *data, struct ext_workspace_group_handle_v1 *h, struct wl_output *o)
{
	addout(&((Group *)data)->outs, o);
}

static void
groupleave(void *data, struct ext_workspace_group_handle_v1 *h, struct wl_output *o)
{
	delout(&((Group *)data)->outs, o);
}

static void
groupwsenter(void *data, struct ext_workspace_group_handle_v1 *h, struct ext_workspace_handle_v1 *wh)
{
	((Ws *)ext_workspace_handle_v1_get_user_data(wh))->group = data;
	dirty = 1;
}

static void
groupwsleave(void *data, struct ext_workspace_group_handle_v1 *h, struct ext_workspace_handle_v1 *wh)
{
	Ws *w = ext_workspace_handle_v1_get_user_data(wh);
	if (w->group == data)
		w->group = NULL;
	dirty = 1;
}

static void
groupremoved(void *data, struct ext_workspace_group_handle_v1 *h)
{
	Group *g = data;
	Ws *w;

	wl_list_for_each(w, &wss, link)
		if (w->group == g)
			w->group = NULL;
	wl_list_remove(&g->link);
	ext_workspace_group_handle_v1_destroy(h);
	free(g);
	dirty = 1;
}

static const struct ext_workspace_group_handle_v1_listener grouplistener = {
	.capabilities = groupcaps,
	.output_enter = groupenter,
	.output_leave = groupleave,
	.workspace_enter = groupwsenter,
	.workspace_leave = groupwsleave,
	.removed = groupremoved,
};

static void
wsid(void *data, struct ext_workspace_handle_v1 *h, const char *id)
{
}

static void
wsname(void *data, struct ext_workspace_handle_v1 *h, const char *name)
{
	Ws *w = data;
	free(w->name);
	w->name = estrdup(name);
}

static void
wscoords(void *data, struct ext_workspace_handle_v1 *h, struct wl_array *c)
{
	if (c->size >= sizeof(uint32_t))
		((Ws *)data)->coord = *(uint32_t *)c->data;
}

static void
wsstate(void *data, struct ext_workspace_handle_v1 *h, uint32_t state)
{
	((Ws *)data)->active = !!(state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE);
}

static void
wscaps(void *data, struct ext_workspace_handle_v1 *h, uint32_t caps)
{
}

static void
wsremoved(void *data, struct ext_workspace_handle_v1 *h)
{
	Ws *w = data;
	wl_list_remove(&w->link);
	ext_workspace_handle_v1_destroy(h);
	free(w->name);
	free(w);
	dirty = 1;
}

static const struct ext_workspace_handle_v1_listener wslistener = {
	.id = wsid,
	.name = wsname,
	.coordinates = wscoords,
	.state = wsstate,
	.capabilities = wscaps,
	.removed = wsremoved,
};

static void
newgroup(void *data, struct ext_workspace_manager_v1 *m, struct ext_workspace_group_handle_v1 *h)
{
	Group *g = ecalloc(1, sizeof(*g));
	g->h = h; /* reachable till removed */
	wl_list_insert(groups.prev, &g->link);
	ext_workspace_group_handle_v1_add_listener(h, &grouplistener, g);
}

static void
newws(void *data, struct ext_workspace_manager_v1 *m, struct ext_workspace_handle_v1 *h)
{
	static uint32_t seq;
	Ws *w = ecalloc(1, sizeof(*w));

	w->h = h;
	w->name = estrdup("");
	w->coord = seq++; /* creation order, unless it has coordinates */
	wl_list_insert(wss.prev, &w->link);
	ext_workspace_handle_v1_add_listener(h, &wslistener, w);
}

static void
wsdone(void *data, struct ext_workspace_manager_v1 *m)
{
	dirty = 1;
}

static void
wsfinished(void *data, struct ext_workspace_manager_v1 *m)
{
	ext_workspace_manager_v1_destroy(m);
	wsmgr = NULL;
}

static const struct ext_workspace_manager_v1_listener wsmgrlistener = {
	.workspace_group = newgroup,
	.workspace = newws,
	.done = wsdone,
	.finished = wsfinished,
};

/* bars */
static void
lsconfigure(void *data, struct zwlr_layer_surface_v1 *ls, uint32_t serial, uint32_t w, uint32_t h)
{
	Bar *b = data;

	zwlr_layer_surface_v1_ack_configure(ls, serial);
	b->h = h;
	dirty = 1;
}

static void barsurface(Bar *b);
static void barunsurface(Bar *b);

static void
resynced(void *data, struct wl_callback *cb, uint32_t t)
{
	Bar *b = data;

	wl_callback_destroy(cb);
	b->resync = NULL;
	barsurface(b);
}
static const struct wl_callback_listener resynclistener = { resynced };

static void
lsclosed(void *data, struct zwlr_layer_surface_v1 *ls)
{
	Bar *b = data;
	barunsurface(b);
	if (!b->resync) { /* the compositor may have taken it away for a while, or for good */
		b->resync = wl_display_sync(dpy);
		wl_callback_add_listener(b->resync, &resynclistener, b);
	}
}

static const struct zwlr_layer_surface_v1_listener lslistener = {
	.configure = lsconfigure,
	.closed = lsclosed,
};

static void
preferredscale(void *data, struct wp_fractional_scale_v1 *fs, uint32_t scale)
{
	Bar *b = data;
	b->scale120 = scale;
	dirty = 1;
}

static const struct wp_fractional_scale_v1_listener fslistener = { .preferred_scale = preferredscale };

static void
barsurface(Bar *b)
{
	if (b->ls || !layershell || !compositor)
		return;
	b->s = wl_compositor_create_surface(compositor);
	wl_surface_set_user_data(b->s, b);
	if (scalemgr && viewporter) {
		b->fs = wp_fractional_scale_manager_v1_get_fractional_scale(scalemgr, b->s);
		wp_fractional_scale_v1_add_listener(b->fs, &fslistener, b);
		b->vp = wp_viewporter_get_viewport(viewporter, b->s);
	}
	b->ls = zwlr_layer_shell_v1_get_layer_surface(layershell, b->s, b->out,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP, "ivory");
	zwlr_layer_surface_v1_add_listener(b->ls, &lslistener, b);
	zwlr_layer_surface_v1_set_anchor(b->ls, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
		| ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
	zwlr_layer_surface_v1_set_size(b->ls, barwidth, 0);
	zwlr_layer_surface_v1_set_exclusive_zone(b->ls, barwidth);
	if (caffeine && inhibitmgr)
		b->inhibit = zwp_idle_inhibit_manager_v1_create_inhibitor(inhibitmgr, b->s);
	wl_surface_commit(b->s);
}

static void
barunsurface(Bar *b)
{
	if (pbar == b) /* no leave or release follows */
		pointerleave(NULL, NULL, 0, NULL);
	if (b->inhibit)
		zwp_idle_inhibitor_v1_destroy(b->inhibit);
	if (b->vp)
		wp_viewport_destroy(b->vp);
	if (b->fs)
		wp_fractional_scale_v1_destroy(b->fs);
	if (b->ls)
		zwlr_layer_surface_v1_destroy(b->ls);
	if (b->s)
		wl_surface_destroy(b->s);
	b->inhibit = NULL;
	b->vp = NULL;
	b->fs = NULL;
	b->ls = NULL;
	b->s = NULL;
	b->h = 0;
	b->hash = 0;
}

static void
outgeometry(void *data, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph,
	int32_t subpixel, const char *make, const char *model, int32_t transform)
{
}

static void
outmode(void *data, struct wl_output *o, uint32_t flags, int32_t w, int32_t h, int32_t refresh)
{
}

static void
outdone(void *data, struct wl_output *o)
{
}

static void
outscale(void *data, struct wl_output *o, int32_t scale)
{
	((Bar *)data)->iscale = scale;
	dirty = 1;
}

static void
outname(void *data, struct wl_output *o, const char *name)
{
	Bar *b = data;
	free(b->outname);
	b->outname = estrdup(name);
}

static void
outdesc(void *data, struct wl_output *o, const char *desc)
{
}

static const struct wl_output_listener outlistener = {
	.geometry = outgeometry,
	.mode = outmode,
	.done = outdone,
	.scale = outscale,
	.name = outname,
	.description = outdesc,
};

static void
xopos(void *data, struct zxdg_output_v1 *xo, int32_t x, int32_t y)
{
}

static void
xosize(void *data, struct zxdg_output_v1 *xo, int32_t w, int32_t h)
{
	((Bar *)data)->ow = w;
}

static void
xodone(void *data, struct zxdg_output_v1 *xo)
{
}

static const struct zxdg_output_v1_listener xolistener = {
	.logical_position = xopos,
	.logical_size = xosize,
	.done = xodone,
};

static void
barxdgoutput(Bar *b)
{
	if (xoutmgr && !b->xo) {
		b->xo = zxdg_output_manager_v1_get_xdg_output(xoutmgr, b->out);
		zxdg_output_v1_add_listener(b->xo, &xolistener, b);
	}
}

static void
bardestroy(Bar *b)
{
	Task *t;
	Group *g;

	barunsurface(b);
	if (b->resync)
		wl_callback_destroy(b->resync);
	wl_list_for_each(t, &tasks, link)
		delout(&t->outs, b->out);
	wl_list_for_each(g, &groups, link)
		delout(&g->outs, b->out);
	if (b->xo)
		zxdg_output_v1_destroy(b->xo);
	wl_output_release(b->out);
	fcft_destroy(b->font);
	free(b->outname);
	wl_list_remove(&b->link);
	free(b);
}

/* globals */
static void
global(void *data, struct wl_registry *r, uint32_t name, const char *iface, uint32_t version)
{
	Bar *b;

#define BIND(I, V) wl_registry_bind(r, name, &I, MIN(version, (uint32_t)(V)))
	if (!strcmp(iface, wl_compositor_interface.name))
		compositor = BIND(wl_compositor_interface, 4);
	else if (!strcmp(iface, wl_shm_interface.name))
		shm = BIND(wl_shm_interface, 1);
	else if (!strcmp(iface, wl_seat_interface.name) && !seat) {
		seat = BIND(wl_seat_interface, 9);
		wl_seat_add_listener(seat, &seatlistener, NULL);
	} else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name))
		layershell = BIND(zwlr_layer_shell_v1_interface, 4);
	else if (!strcmp(iface, zwlr_foreign_toplevel_manager_v1_interface.name)) {
		toplevelmgr = BIND(zwlr_foreign_toplevel_manager_v1_interface, 3);
		zwlr_foreign_toplevel_manager_v1_add_listener(toplevelmgr, &taskmgrlistener, NULL);
	} else if (!strcmp(iface, ext_workspace_manager_v1_interface.name)) {
		wsmgr = BIND(ext_workspace_manager_v1_interface, 1);
		ext_workspace_manager_v1_add_listener(wsmgr, &wsmgrlistener, NULL);
	} else if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name))
		scalemgr = BIND(wp_fractional_scale_manager_v1_interface, 1);
	else if (!strcmp(iface, wp_viewporter_interface.name))
		viewporter = BIND(wp_viewporter_interface, 1);
	else if (!strcmp(iface, wp_cursor_shape_manager_v1_interface.name))
		shapemgr = BIND(wp_cursor_shape_manager_v1_interface, 1);
	else if (!strcmp(iface, zwp_idle_inhibit_manager_v1_interface.name))
		inhibitmgr = BIND(zwp_idle_inhibit_manager_v1_interface, 1);
	else if (!strcmp(iface, zxdg_output_manager_v1_interface.name)) {
		xoutmgr = BIND(zxdg_output_manager_v1_interface, 1);
		wl_list_for_each(b, &bars, link)
			barxdgoutput(b);
	} else if (!strcmp(iface, wl_output_interface.name) && version >= 2) {
		b = ecalloc(1, sizeof(*b));
		b->name = name;
		b->out = BIND(wl_output_interface, 4);
		wl_output_add_listener(b->out, &outlistener, b);
		wl_list_insert(bars.prev, &b->link);
		barxdgoutput(b);
		barsurface(b);
	}
#undef BIND
}

static void
globalremove(void *data, struct wl_registry *r, uint32_t name)
{
	Bar *b;

	wl_list_for_each(b, &bars, link)
		if (b->name == name) {
			bardestroy(b);
			dirty = 1;
			return;
		}
}

static const struct wl_registry_listener reglistener = { .global = global, .global_remove = globalremove };

int
main(int argc, char *argv[])
{
	struct pollfd fds[4];
	struct signalfd_siginfo si;
	struct wl_registry *registry;
	sigset_t set;
	Bar *b, *tmp;
	int i, run = 1;
	const char *desk = getenv("XDG_CURRENT_DESKTOP");

	if (argc == 2 && !strcmp(argv[1], "-v"))
		return puts("ivory-" VERSION), 0;
	if (argc != 1) {
		fputs("usage: ivory [-v]\n", stderr);
		return 1;
	}
	ordered = desk && !strcmp(desk, orderedby);
	signal(SIGCHLD, SIG_IGN);
	signal(SIGPIPE, SIG_IGN);
	sigemptyset(&set);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGHUP);
	sigaddset(&set, SIGRTMIN);
	sigprocmask(SIG_BLOCK, &set, NULL);
	if ((sigfd = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK)) < 0
			|| (clockfd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK)) < 0
			|| (hoverfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK)) < 0)
		die("cannot create timers");
	if (!(dpy = wl_display_connect(NULL)))
		die("cannot connect to a Wayland display");
	wl_list_init(&bars);
	wl_list_init(&tasks);
	wl_list_init(&wss);
	wl_list_init(&groups);
	fcft_init(FCFT_LOG_COLORIZE_AUTO, false, FCFT_LOG_CLASS_ERROR);
	initdatadirs();
	registry = wl_display_get_registry(dpy);
	wl_registry_add_listener(registry, &reglistener, NULL);
	wl_display_roundtrip(dpy);
	if (!compositor || !shm || !layershell)
		die("the compositor lacks wlr-layer-shell");
	wl_list_for_each(b, &bars, link)
		barsurface(b);
	tick();

	fds[0] = (struct pollfd){ .fd = wl_display_get_fd(dpy), .events = POLLIN };
	fds[1] = (struct pollfd){ .fd = clockfd, .events = POLLIN };
	fds[2] = (struct pollfd){ .fd = hoverfd, .events = POLLIN };
	fds[3] = (struct pollfd){ .fd = sigfd, .events = POLLIN };
	while (run) {
		if (batdue && shown)
			batread();
		if (dirty)
			drawall();
		if (drag && pbar) /* on the bar as it is now */
			dragto(pbar);
		while (wl_display_prepare_read(dpy))
			if (wl_display_dispatch_pending(dpy) < 0)
				goto out;
		if (wl_display_flush(dpy) < 0 && errno != EAGAIN) {
			wl_display_cancel_read(dpy);
			break;
		}
		if (poll(fds, LENGTH(fds), batdue && shown ? 0 : -1) < 0) {
			wl_display_cancel_read(dpy);
			continue;
		}
		if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(dpy) < 0)
				break;
		} else {
			wl_display_cancel_read(dpy);
		}
		if (fds[0].revents & (POLLERR | POLLHUP) || wl_display_dispatch_pending(dpy) < 0)
			break;
		if (fds[1].revents & POLLIN)
			tick();
		if (fds[2].revents & POLLIN)
			hover();
		while (fds[3].revents & POLLIN && read(sigfd, &si, sizeof(si)) == sizeof(si)) {
			if ((int)si.ssi_signo == SIGRTMIN)
				caffeinate();
			else
				run = 0;
		}
	}
out:
	wl_list_for_each_safe(b, tmp, &bars, link)
		bardestroy(b);
	wl_display_roundtrip(dpy); /* the compositor releases the buffers shown */
	wl_registry_destroy(registry);
	wl_display_disconnect(dpy);
	for (i = 0; i < ICONCACHE; i++)
		iconfree(&icons[i]);
	fcft_fini();
	return 0;
}
