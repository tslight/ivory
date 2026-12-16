static const int barwidth          = 48; /* logical px */
static const int barpad            = 8; /* logical px */
static const int hoverdelay        = 300; /* ms resting on an app before moonchild previews it */
static const char *fonts[]         = { "monospace:size=11:weight=bold" };
static const uint32_t barbg        = 0x000000ff;
static const uint32_t barfg        = 0xbbbbbbff;
static const uint32_t statusfg     = 0xffffffff; /* clock, battery, workspace names */
static const uint32_t selbg        = 0x7c3aedff; /* current workspace and app, caffeine */
static const uint32_t selfg        = 0xffffffff;
static const char *clockfmt[]      = { "%H:%M", "%d/%m" }; /* one line each */
static const char *battery         = "BAT0"; /* /sys/class/power_supply/ */
static const char *batcharging     = "+"; /* after the % when not discharging */
static const int batmins           = 5; /* read the battery every so many minutes */
static const BatColor batcolors[]  = {
	/* below %, fg, bg. first match wins, else statusfg on barbg */
	{ 25, 0xffffffff, 0x8b0000ff },
	{ 51, 0xffff00ff, 0x000000ff },
};
static const double scrollstep     = 60; /* scroll distance per step; a wheel notch is one */

/* menus open beside the bar at the pointer: ivory-menu reads where, and how much fits */
static const int menucell[] = { 9, 20 }; /* the font's character width, row height in fuzzel */
static const char *menucmd[] = { "ivory-menu", "launcher", NULL };  /* left click on the current */
static const char *clipcmd[] = { "ivory-menu", "clipboard", NULL }; /* workspace; right */
static const char *mutecmd[] = { "wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle", NULL }; /* left on the clock */
/* left, right click on empty bar: moonchild's split beside, below */
static const char *splitbeside[] = { "pkill", "-RTMIN+21", "-x", "moonchild", NULL };
static const char *splitbelow[]  = { "pkill", "-RTMIN+22", "-x", "moonchild", NULL };
/* right click on another workspace moves the focused window there and follows it, middle only
 * moves it; $WS is the workspace's place on the bar, from 1 (sway: swaymsg move to workspace) */
static const char *wsfollow[] = { "/bin/sh", "-c", "pkill -RTMIN+$WS -x moonchild", NULL };
static const char *wsmove[]   = { "/bin/sh", "-c", "pkill -RTMIN+$((WS + 10)) -x moonchild", NULL };
/* dragging an app under the compositor XDG_CURRENT_DESKTOP calls orderedby, which keeps the
 * apps' order and announces them again in it, asks it to move the app a place earlier, later;
 * elsewhere ivory keeps its own order */
static const char *orderedby = "moonchild";
static const char *taskearlier[] = { "pkill", "-RTMIN+23", "-x", "moonchild", NULL };
static const char *tasklater[]   = { "pkill", "-RTMIN+24", "-x", "moonchild", NULL };
/* scrolling up, down on the battery, the clock */
static const char *brightup[]   = { "brightnessctl", "-q", "set", "5%+", NULL };
static const char *brightdown[] = { "brightnessctl", "-q", "set", "5%-", NULL };
static const char *volup[]      = { "wpctl", "set-volume", "-l", "1", "@DEFAULT_AUDIO_SINK@", "5%+", NULL };
static const char *voldown[]    = { "wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@", "5%-", NULL };
static const char *const *scrollcmds[][2] = { { brightup, brightdown }, { volup, voldown } };

/* always on the bar, dulled while not open: the app_id to match, then argv */
static const char *termcmd[] = { "foot",      "foot",      NULL };
static const char *editcmd[] = { "emacs",     "emacs",     NULL };
static const char *wwwcmd[]  = { "librewolf", "librewolf", NULL };
static const char *const *pinned[] = { termcmd, editcmd, wwwcmd };
static const int pinalpha         = 0xa0; /* of 0xff */
