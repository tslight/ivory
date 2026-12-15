static const int barwidth          = 48; /* logical px */
static const int barpad            = 8; /* logical px */
static const int hoverdelay        = 100; /* ms resting on an app before it is focused, or launched */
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
static const double scrollstep     = 90; /* scroll distance per step; a wheel notch is one */

#define LOCKCMD "waylock -fork-on-lock -init-color 0x000000 -input-color 0x7c3aed -fail-color 0xcc0000"
/* menus open beside the bar at the pointer: MENUANCHOR, MENUY and MENUOUTPUT say where,
 * MENUCOLS and MENULINES how much fits there */
#define MENUARGS "-f monospace:size=11:weight=bold --minimal-lines -x 8 -y 8 -B 2 -r 0 " \
	"-b 000000ff -t bbbbbbff -s 7c3aedff -S ffffffff -C 7c3aedff -m ffffffff " \
	"-a $MENUANCHOR --y-margin $MENUY ${MENUOUTPUT:+-o $MENUOUTPUT} --hide-prompt"
static const int menucell[] = { 9, 20 }; /* the font's character width, row height in fuzzel */
/* left click on the current workspace, clock or battery; as many lines as fuzzel will
 * have apps: those not hidden from desktop files, the first of each id */
static const char *menucmd[] = { "/bin/sh", "-c",
	"n=$(IFS=:; for p in ${XDG_DATA_HOME:-$HOME/.local/share}:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}; do "
	"find -L \"$p/applications\" -name '*.desktop' -printf '%P\\t%p\\n' 2>/dev/null; done | awk -F'\\t' "
	"'!s[$1]++ { ok = 1; e = 0; while ((getline l < $2) > 0) if (l ~ /^\\[/) e = l == \"[Desktop Entry]\"; "
	"else if (e && l ~ /^(NoDisplay|Hidden) *= *true/) ok = 0; else if (e && sub(/^TryExec *= */, \"\", l) "
	"&& system(\"command -v \\\"\" l \"\\\" >/dev/null\")) ok = 0; close($2); n += ok } END { print n + 0 }'); "
	"fuzzel -l $((n < MENULINES ? n : MENULINES)) " MENUARGS, NULL };
/* right click */
static const char *clipcmd[] = { "/bin/sh", "-c",
	"w=$(cliphist list | wc -L); w=$((w < 10 ? 10 : w < $MENUCOLS ? w + 1 : $MENUCOLS)); "
	"cliphist list | fuzzel --dmenu -l $MENULINES -w $w " MENUARGS " | cliphist decode | wl-copy", NULL };
/* middle click; SIGRTMIN toggles caffeine */
static const char *powermenu[] = { "/bin/sh", "-c",
	"c=$(printf 'lock\\ncaffeine\\nlogout\\nsuspend\\nreboot\\npoweroff' | fuzzel --dmenu -l 6 -w 9 "
	MENUARGS "); case $c in lock) " LOCKCMD ";; caffeine) pkill -RTMIN -x ivory;; "
	"logout) loginctl terminate-session \"$XDG_SESSION_ID\";; "
	"suspend|reboot|poweroff) systemctl $c;; esac", NULL };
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
