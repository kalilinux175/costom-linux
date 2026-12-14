/*
 * HELM -- a spaceship-console Wayland desktop.
 *
 * Windows are bulkhead panels with neon-framed title strips, the dock is a
 * hangar bay, the background is a starfield with a helm dial, and the top
 * bar is the bridge HUD (radar, stardate, power).
 *
 * Built on wlroots' scene graph (0.17 and 0.18). MIT licensed.
 */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#define WLR_USE_UNSTABLE

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cairo.h>
#include <drm_fourcc.h>
#include <linux/input-event-codes.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/session.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/edges.h>
#include <wlr/util/log.h>
#include <wlr/version.h>
#include <xkbcommon/xkbcommon.h>

#define HELM_VERSION "0.1.0"

/* ------------------------------------------------------------------ */
/* Look & feel constants                                               */
/* ------------------------------------------------------------------ */

#define HUD_H      30
#define TITLE_H    28
#define BORDER     3
#define BTN_W      26
#define RESIZE_ZONE 6
#define MIN_W      160
#define MIN_H      100

#define DOCK_BW    118
#define DOCK_BH    40
#define DOCK_GAP   8
#define DOCK_PAD   10
#define MAX_DOCK   16

/* ------------------------------------------------------------------ */
/* Config                                                              */
/* ------------------------------------------------------------------ */

struct dock_entry {
	char label[48];
	char cmd[256];
};

struct config {
	char terminal[256];
	char launcher[256];
	char font[64];
	float accent[4];   /* primary neon */
	float alert[4];    /* close / warnings */
	float panel[4];    /* dark panel fill */
	struct dock_entry dock[MAX_DOCK];
	int dock_n;
};

static void parse_color(const char *s, float out[4]) {
	if (*s == '#') s++;
	size_t n = strlen(s);
	unsigned v = 0;
	if ((n == 6 || n == 8) && sscanf(s, "%x", &v) == 1) {
		if (n == 6) v = (v << 8) | 0xff;
		out[0] = ((v >> 24) & 0xff) / 255.f;
		out[1] = ((v >> 16) & 0xff) / 255.f;
		out[2] = ((v >> 8) & 0xff) / 255.f;
		out[3] = (v & 0xff) / 255.f;
	}
}

static char *trim(char *s) {
	while (isspace((unsigned char)*s)) s++;
	char *e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
	return s;
}

static void config_defaults(struct config *c) {
	memset(c, 0, sizeof(*c));
	snprintf(c->terminal, sizeof(c->terminal), "foot");
	c->launcher[0] = 0; /* launchers need layer-shell, not implemented yet */
	snprintf(c->font, sizeof(c->font), "monospace");
	parse_color("#19e6ff", c->accent);
	parse_color("#ff3b6b", c->alert);
	parse_color("#050b16", c->panel);
}

static void config_default_dock(struct config *c) {
	static const char *defs[][2] = {
		{"TERMINAL", "foot"},
		{"BROWSER", "firefox"},
		{"FILES", "thunar"},
		{"EDITOR", "mousepad"},
		{"SETTINGS", "foot -e htop"},
	};
	for (size_t i = 0; i < sizeof(defs) / sizeof(defs[0]) && c->dock_n < MAX_DOCK; i++) {
		struct dock_entry *d = &c->dock[c->dock_n++];
		snprintf(d->label, sizeof(d->label), "%s", defs[i][0]);
		snprintf(d->cmd, sizeof(d->cmd), "%s", defs[i][1]);
	}
}

static bool config_load_file(struct config *c, const char *path) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	char line[512];
	bool dock_reset = false;
	while (fgets(line, sizeof(line), f)) {
		char *l = trim(line);
		if (!*l || *l == '#') continue;
		char *eq = strchr(l, '=');
		if (!eq) continue;
		*eq = 0;
		char *k = trim(l), *v = trim(eq + 1);
		if (!strcmp(k, "terminal")) snprintf(c->terminal, sizeof(c->terminal), "%s", v);
		else if (!strcmp(k, "launcher")) snprintf(c->launcher, sizeof(c->launcher), "%s", v);
		else if (!strcmp(k, "font")) snprintf(c->font, sizeof(c->font), "%s", v);
		else if (!strcmp(k, "accent")) parse_color(v, c->accent);
		else if (!strcmp(k, "alert")) parse_color(v, c->alert);
		else if (!strcmp(k, "panel")) parse_color(v, c->panel);
		else if (!strcmp(k, "dock")) {
			char *bar = strchr(v, '|');
			if (!bar) continue;
			*bar = 0;
			if (!dock_reset) { c->dock_n = 0; dock_reset = true; }
			if (c->dock_n >= MAX_DOCK) continue;
			struct dock_entry *d = &c->dock[c->dock_n++];
			snprintf(d->label, sizeof(d->label), "%s", trim(v));
			snprintf(d->cmd, sizeof(d->cmd), "%s", trim(bar + 1));
		}
	}
	fclose(f);
	return true;
}

static void config_load(struct config *c, const char *override) {
	config_defaults(c);
	config_default_dock(c);
	if (override) {
		if (!config_load_file(c, override))
			wlr_log(WLR_ERROR, "cannot read config %s", override);
		return;
	}
	char path[512];
	if (config_load_file(c, "/etc/helm/helm.conf"))
		wlr_log(WLR_INFO, "config: /etc/helm/helm.conf");
	const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
	if (xdg && *xdg) snprintf(path, sizeof(path), "%s/helm/helm.conf", xdg);
	else if (home) snprintf(path, sizeof(path), "%s/.config/helm/helm.conf", home);
	else return;
	if (config_load_file(c, path)) wlr_log(WLR_INFO, "config: %s", path);
}

/* ------------------------------------------------------------------ */
/* Types                                                               */
/* ------------------------------------------------------------------ */

enum cursor_mode { CURSOR_PASSTHROUGH, CURSOR_MOVE, CURSOR_RESIZE };
enum ui_kind { UI_NONE, UI_HUD, UI_DOCK };
enum region { R_NONE, R_CLIENT, R_TITLE, R_CLOSE, R_MAX, R_EDGE };

struct helm_view;
struct helm_output;

struct helm_server {
	struct wl_display *display;
	struct wlr_backend *backend;
	struct wlr_session *session;
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;
	struct wlr_scene *scene;
	struct wlr_scene_output_layout *scene_layout;
	struct wlr_scene_tree *layer_bg, *layer_windows, *layer_ui, *layer_full;

	struct wlr_xdg_shell *xdg_shell;
	struct wl_listener new_xdg_surface; /* 0.17: new_surface, 0.18: new_toplevel */
	struct wl_listener new_xdg_popup;   /* 0.18 only */
	struct wl_list views; /* front = most recently focused */
	struct helm_view *focused;

	struct wlr_xdg_decoration_manager_v1 *deco_mgr;
	struct wl_listener new_deco;
	struct wlr_server_decoration_manager *ssd_mgr;

	struct wlr_cursor *cursor;
	struct wlr_xcursor_manager *xcursor_mgr;
	struct wl_listener cursor_motion, cursor_motion_abs, cursor_button,
		cursor_axis, cursor_frame;

	struct wlr_seat *seat;
	struct wl_listener new_input, request_cursor, request_set_selection;
	struct wl_list keyboards;

	enum cursor_mode cursor_mode;
	struct helm_view *grabbed;
	double grab_x, grab_y;
	struct wlr_box grab_box;
	uint32_t resize_edges;

	struct wlr_output_layout *output_layout;
	struct wl_list outputs;
	struct wl_listener new_output;

	struct wl_event_source *tick;
	bool dock_visible;
	struct helm_output *hover_out;
	int hover_idx;

	struct config cfg;
};

struct helm_output {
	struct wl_list link;
	struct helm_server *server;
	struct wlr_output *wlr_output;
	struct wl_listener frame, request_state, destroy, commit;
	struct wlr_scene_buffer *bg, *hud, *dock;
	struct wlr_box box; /* layout box */
	int dock_x, dock_y, dock_w, dock_h; /* output-local */
};

struct helm_view {
	struct wl_list link;
	struct helm_server *server;
	struct wlr_xdg_toplevel *xdg_toplevel;
	struct wlr_scene_tree *tree;     /* frame + content, positioned at x,y */
	struct wlr_scene_tree *xdg_tree; /* the client surface */
	struct wlr_scene_buffer *titlebar;
	struct wlr_scene_rect *left, *right, *bottom;
	int x, y;
	int geo_w, geo_h;
	bool maximized, fullscreen, mapped, focused;
	struct wlr_box saved; /* content box before maximize/fullscreen */

	struct wl_listener map, unmap, commit, destroy, request_move,
		request_resize, request_maximize, request_fullscreen, set_title;
};

struct helm_popup {
	struct wlr_xdg_popup *popup;
	struct wl_listener commit, destroy;
};

struct helm_keyboard {
	struct wl_list link;
	struct helm_server *server;
	struct wlr_keyboard *wlr_keyboard;
	struct wl_listener modifiers, key, destroy;
};

struct helm_deco {
	struct wlr_xdg_toplevel_decoration_v1 *deco;
	struct wl_listener request_mode, destroy;
};

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static void spawn(const char *cmd) {
	if (!cmd || !*cmd) return;
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		signal(SIGCHLD, SIG_DFL);
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
}

static float ui_scale(struct helm_server *s) {
	float m = 1.f;
	struct helm_output *o;
	wl_list_for_each(o, &s->outputs, link)
		if (o->wlr_output->scale > m) m = o->wlr_output->scale;
	return m;
}

static struct helm_output *output_from_wlr(struct helm_server *s, struct wlr_output *w) {
	struct helm_output *o;
	wl_list_for_each(o, &s->outputs, link)
		if (o->wlr_output == w) return o;
	return NULL;
}

static struct helm_output *first_output(struct helm_server *s) {
	if (wl_list_empty(&s->outputs)) return NULL;
	return wl_container_of(s->outputs.next, (struct helm_output *)NULL, link);
}

static void dim_color(const float in[4], float k, float out[4]) {
	out[0] = in[0] * k; out[1] = in[1] * k; out[2] = in[2] * k; out[3] = 1.f;
}

/* ------------------------------------------------------------------ */
/* Cairo-backed wlr_buffer                                             */
/* ------------------------------------------------------------------ */

struct helm_buffer {
	struct wlr_buffer base;
	cairo_surface_t *surf;
};

static void hb_destroy(struct wlr_buffer *b) {
	struct helm_buffer *hb = wl_container_of(b, hb, base);
	cairo_surface_destroy(hb->surf);
	free(hb);
}

static bool hb_begin(struct wlr_buffer *b, uint32_t flags, void **data,
		uint32_t *format, size_t *stride) {
	struct helm_buffer *hb = wl_container_of(b, hb, base);
	if (flags & WLR_BUFFER_DATA_PTR_ACCESS_WRITE) return false;
	*data = cairo_image_surface_get_data(hb->surf);
	*format = DRM_FORMAT_ARGB8888;
	*stride = cairo_image_surface_get_stride(hb->surf);
	return true;
}

static void hb_end(struct wlr_buffer *b) { (void)b; }

static const struct wlr_buffer_impl hb_impl = {
	.destroy = hb_destroy,
	.begin_data_ptr_access = hb_begin,
	.end_data_ptr_access = hb_end,
};

static struct helm_buffer *hb_new(int w, int h) {
	if (w < 1) w = 1;
	if (h < 1) h = 1;
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(s);
		return NULL;
	}
	struct helm_buffer *hb = calloc(1, sizeof(*hb));
	if (!hb) { cairo_surface_destroy(s); return NULL; }
	wlr_buffer_init(&hb->base, &hb_impl, w, h);
	hb->surf = s;
	return hb;
}

/* Hand the finished buffer to a scene node; logical size lw x lh. */
static void hb_show(struct wlr_scene_buffer *sb, struct helm_buffer *hb, int lw, int lh) {
	cairo_surface_flush(hb->surf);
	wlr_scene_buffer_set_buffer(sb, &hb->base);
	wlr_scene_buffer_set_dest_size(sb, lw, lh);
	wlr_buffer_drop(&hb->base);
}

static void set_rgba(cairo_t *cr, const float c[4], double a) {
	cairo_set_source_rgba(cr, c[0], c[1], c[2], a);
}

static void font_set(cairo_t *cr, const char *face, double size, bool bold) {
	cairo_select_font_face(cr, face, CAIRO_FONT_SLANT_NORMAL,
		bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
	cairo_set_font_size(cr, size);
}

static double text_w(cairo_t *cr, const char *s) {
	cairo_text_extents_t e;
	cairo_text_extents(cr, s, &e);
	return e.x_advance;
}

static void nebula(cairo_t *cr, double x, double y, double r,
		double R, double G, double B, double a) {
	cairo_pattern_t *p = cairo_pattern_create_radial(x, y, 0, x, y, r);
	cairo_pattern_add_color_stop_rgba(p, 0, R, G, B, a);
	cairo_pattern_add_color_stop_rgba(p, 1, R, G, B, 0);
	cairo_set_source(cr, p);
	cairo_paint(cr);
	cairo_pattern_destroy(p);
}

static uint32_t rng_next(uint32_t *s) {
	uint32_t x = *s;
	x ^= x << 13; x ^= x >> 17; x ^= x << 5;
	return *s = x;
}

/* ------------------------------------------------------------------ */
/* Background: starfield, nebulae and a helm dial                      */
/* ------------------------------------------------------------------ */

static void draw_background(struct helm_server *s, cairo_t *cr, int w, int h) {
	const float *ac = s->cfg.accent, *al = s->cfg.alert;

	cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, h);
	cairo_pattern_add_color_stop_rgb(g, 0.0, 0.008, 0.012, 0.035);
	cairo_pattern_add_color_stop_rgb(g, 0.55, 0.020, 0.018, 0.070);
	cairo_pattern_add_color_stop_rgb(g, 1.0, 0.004, 0.008, 0.025);
	cairo_set_source(cr, g);
	cairo_paint(cr);
	cairo_pattern_destroy(g);

	nebula(cr, w * 0.22, h * 0.30, w * 0.45, 0.30, 0.12, 0.65, 0.30);
	nebula(cr, w * 0.78, h * 0.68, w * 0.50, ac[0] * 0.5, ac[1] * 0.6, ac[2] * 0.9, 0.20);
	nebula(cr, w * 0.55, h * 0.12, w * 0.30, al[0], al[1] * 0.4, al[2], 0.07);

	/* helm dial: faint rings and ticks around the centre */
	double cx = w * 0.5, cy = h * 0.52, r = fmin(w, h) * 0.40;
	cairo_set_line_width(cr, 1.0);
	set_rgba(cr, ac, 0.16);
	cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
	cairo_stroke(cr);
	double dash[2] = {6, 10};
	cairo_set_dash(cr, dash, 2, 0);
	cairo_arc(cr, cx, cy, r * 0.88, 0, 2 * M_PI);
	cairo_stroke(cr);
	cairo_set_dash(cr, NULL, 0, 0);
	for (int d = 0; d < 360; d += 5) {
		double a = d * M_PI / 180.0;
		double len = (d % 30 == 0) ? 14 : 6;
		set_rgba(cr, ac, (d % 30 == 0) ? 0.30 : 0.14);
		cairo_move_to(cr, cx + cos(a) * r, cy + sin(a) * r);
		cairo_line_to(cr, cx + cos(a) * (r - len), cy + sin(a) * (r - len));
		cairo_stroke(cr);
	}
	set_rgba(cr, ac, 0.12);
	cairo_move_to(cr, cx - r * 0.25, cy); cairo_line_to(cr, cx + r * 0.25, cy);
	cairo_move_to(cr, cx, cy - r * 0.25); cairo_line_to(cr, cx, cy + r * 0.25);
	cairo_stroke(cr);

	/* stars (deterministic so the sky is stable between runs) */
	uint32_t seed = 0x9e3779b9u;
	int n = (int)((double)w * h / 2000.0);
	for (int i = 0; i < n; i++) {
		double x = rng_next(&seed) % (uint32_t)w;
		double y = rng_next(&seed) % (uint32_t)h;
		double u = (rng_next(&seed) % 1000) / 1000.0;
		double v = (rng_next(&seed) % 1000) / 1000.0;
		double size = 0.35 + pow(u, 4.0) * 1.5;
		double alpha = 0.30 + 0.70 * v;
		uint32_t tint = rng_next(&seed) % 6;
		if (tint == 0) cairo_set_source_rgba(cr, 0.7, 0.85, 1.0, alpha);
		else if (tint == 1) cairo_set_source_rgba(cr, 1.0, 0.85, 0.7, alpha);
		else cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, alpha);
		cairo_arc(cr, x, y, size, 0, 2 * M_PI);
		cairo_fill(cr);
		if (size > 1.45) {
			cairo_set_line_width(cr, 0.6);
			cairo_move_to(cr, x - 5, y); cairo_line_to(cr, x + 5, y);
			cairo_move_to(cr, x, y - 5); cairo_line_to(cr, x, y + 5);
			cairo_stroke(cr);
		}
	}
}

/* ------------------------------------------------------------------ */
/* HUD (top bar)                                                       */
/* ------------------------------------------------------------------ */

static int battery_percent(bool *charging) {
	static const char *names[] = {"BAT0", "BAT1", "BAT"};
	*charging = false;
	for (size_t i = 0; i < 3; i++) {
		char p[128], buf[32];
		snprintf(p, sizeof(p), "/sys/class/power_supply/%s/capacity", names[i]);
		FILE *f = fopen(p, "r");
		if (!f) continue;
		int pct = -1;
		if (fscanf(f, "%d", &pct) != 1) pct = -1;
		fclose(f);
		snprintf(p, sizeof(p), "/sys/class/power_supply/%s/status", names[i]);
		f = fopen(p, "r");
		if (f) {
			if (fgets(buf, sizeof(buf), f) && !strncmp(buf, "Charging", 8))
				*charging = true;
			fclose(f);
		}
		return pct;
	}
	return -1;
}

static void hud_draw(struct helm_output *o) {
	struct helm_server *s = o->server;
	if (o->box.width <= 0) return;
	float scale = o->wlr_output->scale;
	int lw = o->box.width;
	struct helm_buffer *hb = hb_new((int)ceilf(lw * scale), (int)ceilf(HUD_H * scale));
	if (!hb) return;
	cairo_t *cr = cairo_create(hb->surf);
	cairo_scale(cr, scale, scale);
	const float *ac = s->cfg.accent, *pn = s->cfg.panel;
	const char *face = s->cfg.font;

	/* chamfered panel */
	cairo_move_to(cr, 0, 0);
	cairo_line_to(cr, lw, 0);
	cairo_line_to(cr, lw, HUD_H - 8);
	cairo_line_to(cr, lw - 22, HUD_H);
	cairo_line_to(cr, 22, HUD_H);
	cairo_line_to(cr, 0, HUD_H - 8);
	cairo_close_path(cr);
	set_rgba(cr, pn, 0.86);
	cairo_fill_preserve(cr);
	cairo_new_path(cr);

	set_rgba(cr, ac, 0.85);
	cairo_set_line_width(cr, 1.5);
	cairo_move_to(cr, 0, HUD_H - 8);
	cairo_line_to(cr, 22, HUD_H - 0.75);
	cairo_line_to(cr, lw - 22, HUD_H - 0.75);
	cairo_line_to(cr, lw, HUD_H - 8);
	cairo_stroke(cr);

	/* radar */
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	double t = ts.tv_sec + ts.tv_nsec / 1e9;
	double ang = fmod(t, 3.0) / 3.0 * 2 * M_PI;
	double rx = 20, ry = 14, rr = 9;
	set_rgba(cr, ac, 0.9);
	cairo_set_line_width(cr, 1.0);
	cairo_arc(cr, rx, ry, rr, 0, 2 * M_PI);
	cairo_stroke(cr);
	cairo_arc(cr, rx, ry, rr * 0.5, 0, 2 * M_PI);
	set_rgba(cr, ac, 0.35);
	cairo_stroke(cr);
	for (int k = 0; k < 6; k++) { /* fading sweep trail */
		double a = ang - k * 0.18;
		set_rgba(cr, ac, 0.8 - k * 0.14);
		cairo_move_to(cr, rx, ry);
		cairo_line_to(cr, rx + cos(a) * rr, ry + sin(a) * rr);
		cairo_stroke(cr);
	}

	/* left: name and contacts */
	int contacts = wl_list_length(&s->views);
	char buf[128];
	font_set(cr, face, 13, true);
	set_rgba(cr, ac, 1.0);
	cairo_move_to(cr, 38, 19);
	cairo_show_text(cr, "HELM // BRIDGE");
	double lx = 38 + text_w(cr, "HELM // BRIDGE") + 18;
	font_set(cr, face, 11, false);
	snprintf(buf, sizeof(buf), "CONTACTS %02d", contacts);
	cairo_set_source_rgba(cr, 0.65, 0.8, 0.9, 0.9);
	cairo_move_to(cr, lx, 19);
	cairo_show_text(cr, buf);

	/* centre: stardate */
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	snprintf(buf, sizeof(buf), "SD %04d.%03d  %02d:%02d:%02d",
		tm.tm_year + 1900, tm.tm_yday + 1, tm.tm_hour, tm.tm_min, tm.tm_sec);
	font_set(cr, face, 13, true);
	double tw = text_w(cr, buf);
	cairo_set_source_rgba(cr, 0.92, 0.97, 1.0, 1.0);
	cairo_move_to(cr, (lw - tw) / 2, 19);
	cairo_show_text(cr, buf);

	/* right: power */
	bool charging;
	int pct = battery_percent(&charging);
	double rxr = lw - 24;
	if (pct >= 0) {
		snprintf(buf, sizeof(buf), "PWR %d%%%s", pct, charging ? " +" : "");
		font_set(cr, face, 11, true);
		double pw = text_w(cr, buf);
		const float *col = pct < 20 ? s->cfg.alert : ac;
		set_rgba(cr, col, 1.0);
		cairo_move_to(cr, rxr - pw, 19);
		cairo_show_text(cr, buf);
		/* cell */
		double bx = rxr - pw - 46, by = 9, bw = 36, bh = 12;
		set_rgba(cr, col, 0.9);
		cairo_set_line_width(cr, 1.0);
		cairo_rectangle(cr, bx + 0.5, by + 0.5, bw, bh);
		cairo_stroke(cr);
		cairo_rectangle(cr, bx + bw + 1.5, by + 3.5, 2, bh - 6);
		cairo_fill(cr);
		cairo_rectangle(cr, bx + 2, by + 2, (bw - 3) * pct / 100.0, bh - 3);
		set_rgba(cr, col, 0.8);
		cairo_fill(cr);
	} else {
		font_set(cr, face, 11, true);
		const char *txt = "PWR: REACTOR NOMINAL";
		double pw = text_w(cr, txt);
		set_rgba(cr, ac, 1.0);
		cairo_move_to(cr, rxr - pw, 19);
		cairo_show_text(cr, txt);
		cairo_arc(cr, rxr - pw - 10, 15, 3, 0, 2 * M_PI);
		cairo_fill(cr);
	}

	cairo_destroy(cr);
	hb_show(o->hud, hb, lw, HUD_H);
}

/* ------------------------------------------------------------------ */
/* Dock (hangar bay)                                                   */
/* ------------------------------------------------------------------ */

static void dock_metrics(struct helm_server *s, int *w, int *h) {
	int n = s->cfg.dock_n;
	*w = n * DOCK_BW + (n > 0 ? (n - 1) * DOCK_GAP : 0) + 2 * DOCK_PAD;
	*h = DOCK_BH + 2 * DOCK_PAD;
}

static void dock_draw(struct helm_output *o) {
	struct helm_server *s = o->server;
	if (o->box.width <= 0 || s->cfg.dock_n == 0) return;
	int dw, dh;
	dock_metrics(s, &dw, &dh);
	float scale = o->wlr_output->scale;
	struct helm_buffer *hb = hb_new((int)ceilf(dw * scale), (int)ceilf(dh * scale));
	if (!hb) return;
	cairo_t *cr = cairo_create(hb->surf);
	cairo_scale(cr, scale, scale);
	const float *ac = s->cfg.accent, *pn = s->cfg.panel;
	const char *face = s->cfg.font;

	/* hangar frame: chamfered on all four corners */
	double c = 12;
	cairo_move_to(cr, c, 0.75);
	cairo_line_to(cr, dw - c, 0.75);
	cairo_line_to(cr, dw - 0.75, c);
	cairo_line_to(cr, dw - 0.75, dh - c);
	cairo_line_to(cr, dw - c, dh - 0.75);
	cairo_line_to(cr, c, dh - 0.75);
	cairo_line_to(cr, 0.75, dh - c);
	cairo_line_to(cr, 0.75, c);
	cairo_close_path(cr);
	set_rgba(cr, pn, 0.88);
	cairo_fill_preserve(cr);
	set_rgba(cr, ac, 0.9);
	cairo_set_line_width(cr, 1.5);
	cairo_stroke(cr);

	for (int i = 0; i < s->cfg.dock_n; i++) {
		double bx = DOCK_PAD + i * (DOCK_BW + DOCK_GAP), by = DOCK_PAD;
		bool hov = (s->hover_out == o && s->hover_idx == i);
		double k = 7; /* bay chamfer */
		cairo_move_to(cr, bx + k, by);
		cairo_line_to(cr, bx + DOCK_BW, by);
		cairo_line_to(cr, bx + DOCK_BW, by + DOCK_BH - k);
		cairo_line_to(cr, bx + DOCK_BW - k, by + DOCK_BH);
		cairo_line_to(cr, bx, by + DOCK_BH);
		cairo_line_to(cr, bx, by + k);
		cairo_close_path(cr);
		set_rgba(cr, ac, hov ? 0.32 : 0.08);
		cairo_fill_preserve(cr);
		set_rgba(cr, ac, hov ? 1.0 : 0.45);
		cairo_set_line_width(cr, hov ? 1.6 : 1.0);
		cairo_stroke(cr);

		char num[16];
		snprintf(num, sizeof(num), "%d", i + 1);
		font_set(cr, face, 9, true);
		set_rgba(cr, ac, 0.85);
		cairo_move_to(cr, bx + 12, by + 12);
		cairo_show_text(cr, num);

		font_set(cr, face, 12, true);
		const char *label = s->cfg.dock[i].label;
		double tw = text_w(cr, label);
		cairo_set_source_rgba(cr, 0.92, 0.97, 1.0, hov ? 1.0 : 0.85);
		cairo_move_to(cr, bx + (DOCK_BW - tw) / 2, by + DOCK_BH / 2 + 5);
		cairo_show_text(cr, label);
	}
	cairo_destroy(cr);
	hb_show(o->dock, hb, dw, dh);
}

static void set_dock_hover(struct helm_server *s, struct helm_output *o, int idx) {
	if (s->hover_out == o && s->hover_idx == idx) return;
	struct helm_output *old = s->hover_out;
	s->hover_out = o;
	s->hover_idx = idx;
	if (old && old != o) dock_draw(old);
	if (o) dock_draw(o);
	else if (old) dock_draw(old);
}

static void output_update_ui(struct helm_output *o) {
	struct helm_server *s = o->server;
	struct wlr_box box;
	wlr_output_layout_get_box(s->output_layout, o->wlr_output, &box);
	o->box = box;
	if (box.width <= 0 || box.height <= 0) return;

	/* background, drawn at the output's physical resolution */
	int pw = o->wlr_output->width, ph = o->wlr_output->height;
	struct helm_buffer *hb = hb_new(pw, ph);
	if (hb) {
		cairo_t *cr = cairo_create(hb->surf);
		draw_background(s, cr, pw, ph);
		cairo_destroy(cr);
		wlr_scene_node_set_position(&o->bg->node, box.x, box.y);
		hb_show(o->bg, hb, box.width, box.height);
	}

	wlr_scene_node_set_position(&o->hud->node, box.x, box.y);
	hud_draw(o);

	int dw, dh;
	dock_metrics(s, &dw, &dh);
	o->dock_w = dw; o->dock_h = dh;
	o->dock_x = (box.width - dw) / 2;
	o->dock_y = box.height - dh - 12;
	wlr_scene_node_set_position(&o->dock->node, box.x + o->dock_x, box.y + o->dock_y);
	wlr_scene_node_set_enabled(&o->dock->node, s->dock_visible);
	dock_draw(o);
}

static void toggle_dock(struct helm_server *s) {
	s->dock_visible = !s->dock_visible;
	struct helm_output *o;
	wl_list_for_each(o, &s->outputs, link)
		wlr_scene_node_set_enabled(&o->dock->node, s->dock_visible);
	if (!s->dock_visible) set_dock_hover(s, NULL, -1);
}

static enum ui_kind ui_at(struct helm_server *s, double x, double y,
		struct helm_output **out, int *idx) {
	struct helm_output *o;
	*out = NULL;
	*idx = -1;
	wl_list_for_each(o, &s->outputs, link) {
		double lx = x - o->box.x, ly = y - o->box.y;
		if (lx < 0 || ly < 0 || lx >= o->box.width || ly >= o->box.height) continue;
		if (ly < HUD_H) return UI_HUD;
		if (s->dock_visible && s->cfg.dock_n > 0 &&
				lx >= o->dock_x && lx < o->dock_x + o->dock_w &&
				ly >= o->dock_y && ly < o->dock_y + o->dock_h) {
			*out = o;
			double px = lx - o->dock_x - DOCK_PAD;
			double py = ly - o->dock_y - DOCK_PAD;
			if (px >= 0 && py >= 0 && py < DOCK_BH) {
				int i = (int)(px / (DOCK_BW + DOCK_GAP));
				if (i < s->cfg.dock_n && px - i * (DOCK_BW + DOCK_GAP) <= DOCK_BW)
					*idx = i;
			}
			return UI_DOCK;
		}
	}
	return UI_NONE;
}

static int tick_cb(void *data) {
	struct helm_server *s = data;
	struct helm_output *o;
	wl_list_for_each(o, &s->outputs, link) hud_draw(o);
	wl_event_source_timer_update(s->tick, 250);
	return 0;
}

/* ------------------------------------------------------------------ */
/* Views                                                               */
/* ------------------------------------------------------------------ */

static struct wlr_box view_content_box(struct helm_view *v) {
	struct wlr_box b = {
		.x = v->x + (v->fullscreen ? 0 : BORDER),
		.y = v->y + (v->fullscreen ? 0 : TITLE_H),
		.width = v->geo_w, .height = v->geo_h,
	};
	return b;
}

static struct helm_output *view_output(struct helm_view *v) {
	struct helm_server *s = v->server;
	struct wlr_output *wo = wlr_output_layout_output_at(s->output_layout,
		v->x + v->geo_w / 2.0, v->y + v->geo_h / 2.0);
	struct helm_output *o = wo ? output_from_wlr(s, wo) : NULL;
	if (!o) {
		wo = wlr_output_layout_output_at(s->output_layout, s->cursor->x, s->cursor->y);
		o = wo ? output_from_wlr(s, wo) : NULL;
	}
	return o ? o : first_output(s);
}

static void view_set_colors(struct helm_view *v) {
	struct helm_server *s = v->server;
	float c[4];
	if (v->focused) memcpy(c, s->cfg.accent, sizeof(c));
	else dim_color(s->cfg.accent, 0.30f, c);
	c[3] = 1.f;
	wlr_scene_rect_set_color(v->left, c);
	wlr_scene_rect_set_color(v->right, c);
	wlr_scene_rect_set_color(v->bottom, c);
}

static void view_draw_titlebar(struct helm_view *v) {
	struct helm_server *s = v->server;
	int w = v->geo_w + 2 * BORDER, h = TITLE_H;
	if (w < 40) return;
	float scale = ui_scale(s);
	struct helm_buffer *hb = hb_new((int)ceilf(w * scale), (int)ceilf(h * scale));
	if (!hb) return;
	cairo_t *cr = cairo_create(hb->surf);
	cairo_scale(cr, scale, scale);
	const float *ac = s->cfg.accent, *al = s->cfg.alert, *pn = s->cfg.panel;
	float line[4];
	if (v->focused) memcpy(line, ac, sizeof(line));
	else dim_color(ac, 0.30f, line);
	line[3] = 1.f;
	const char *face = s->cfg.font;
	double k = 9; /* corner chamfer */

	cairo_move_to(cr, 0, h);
	cairo_line_to(cr, 0, k);
	cairo_line_to(cr, k, 0);
	cairo_line_to(cr, w - k, 0);
	cairo_line_to(cr, w, k);
	cairo_line_to(cr, w, h);
	cairo_close_path(cr);
	if (v->focused) cairo_set_source_rgba(cr, pn[0] + 0.02, pn[1] + 0.05, pn[2] + 0.10, 0.96);
	else set_rgba(cr, pn, 0.92);
	cairo_fill(cr);

	set_rgba(cr, line, 1.0);
	cairo_set_line_width(cr, BORDER);
	cairo_move_to(cr, BORDER / 2.0, h);
	cairo_line_to(cr, BORDER / 2.0, k + 0.5);
	cairo_line_to(cr, k + 1, BORDER / 2.0);
	cairo_line_to(cr, w - k - 1, BORDER / 2.0);
	cairo_line_to(cr, w - BORDER / 2.0, k + 0.5);
	cairo_line_to(cr, w - BORDER / 2.0, h);
	cairo_stroke(cr);

	/* divider under the title strip */
	cairo_set_line_width(cr, 1.0);
	set_rgba(cr, line, 0.55);
	cairo_move_to(cr, BORDER, h - 0.5);
	cairo_line_to(cr, w - BORDER, h - 0.5);
	cairo_stroke(cr);

	/* status diamond */
	set_rgba(cr, line, 1.0);
	cairo_move_to(cr, 17, 9); cairo_line_to(cr, 22, 14);
	cairo_line_to(cr, 17, 19); cairo_line_to(cr, 12, 14);
	cairo_close_path(cr);
	if (v->focused) cairo_fill(cr); else cairo_stroke(cr);

	/* title, uppercase and trimmed to fit */
	const char *title = v->xdg_toplevel->title ? v->xdg_toplevel->title : "UNNAMED CONTACT";
	char tb[256];
	size_t n = 0;
	for (const char *p = title; *p && n < sizeof(tb) - 4; p++)
		tb[n++] = ((unsigned char)*p < 128) ? (char)toupper((unsigned char)*p) : *p;
	tb[n] = 0;
	font_set(cr, face, 12, true);
	double avail = w - 30 - 2 * BTN_W - 2 * BORDER - 14;
	if (avail < 0) avail = 0;
	if (text_w(cr, tb) > avail) {
		while (n > 0 && text_w(cr, tb) + text_w(cr, "...") > avail) {
			n--;
			while (n > 0 && ((unsigned char)tb[n] & 0xC0) == 0x80) n--;
			tb[n] = 0;
		}
		strncat(tb, "...", sizeof(tb) - strlen(tb) - 1);
	}
	if (v->focused) cairo_set_source_rgba(cr, 0.92, 0.98, 1.0, 1.0);
	else cairo_set_source_rgba(cr, 0.55, 0.65, 0.75, 1.0);
	cairo_move_to(cr, 30, 18);
	cairo_show_text(cr, tb);

	/* buttons */
	double bx_close = w - BORDER - BTN_W, bx_max = bx_close - BTN_W;
	cairo_set_line_width(cr, 1.5);
	set_rgba(cr, al, v->focused ? 1.0 : 0.55);
	cairo_move_to(cr, bx_close + 8, 9); cairo_line_to(cr, bx_close + BTN_W - 8, h - 9);
	cairo_move_to(cr, bx_close + BTN_W - 8, 9); cairo_line_to(cr, bx_close + 8, h - 9);
	cairo_stroke(cr);
	set_rgba(cr, line, 1.0);
	cairo_rectangle(cr, bx_max + 8, 9, BTN_W - 16, h - 18);
	cairo_stroke(cr);
	set_rgba(cr, line, 0.4);
	cairo_move_to(cr, bx_max + 0.5, 6); cairo_line_to(cr, bx_max + 0.5, h - 6);
	cairo_stroke(cr);

	cairo_destroy(cr);
	hb_show(v->titlebar, hb, w, h);
}

static void view_update_decor(struct helm_view *v, bool force) {
	struct wlr_box geo;
	wlr_xdg_surface_get_geometry(v->xdg_toplevel->base, &geo);
	bool changed = geo.width != v->geo_w || geo.height != v->geo_h;
	v->geo_w = geo.width;
	v->geo_h = geo.height;

	bool deco = !v->fullscreen;
	wlr_scene_node_set_enabled(&v->titlebar->node, deco);
	wlr_scene_node_set_enabled(&v->left->node, deco);
	wlr_scene_node_set_enabled(&v->right->node, deco);
	wlr_scene_node_set_enabled(&v->bottom->node, deco);
	if (!deco) {
		wlr_scene_node_set_position(&v->xdg_tree->node, 0, 0);
		return;
	}
	wlr_scene_node_set_position(&v->xdg_tree->node, BORDER, TITLE_H);
	if (!changed && !force) return;

	wlr_scene_rect_set_size(v->left, BORDER, v->geo_h);
	wlr_scene_node_set_position(&v->left->node, 0, TITLE_H);
	wlr_scene_rect_set_size(v->right, BORDER, v->geo_h);
	wlr_scene_node_set_position(&v->right->node, BORDER + v->geo_w, TITLE_H);
	wlr_scene_rect_set_size(v->bottom, v->geo_w + 2 * BORDER, BORDER);
	wlr_scene_node_set_position(&v->bottom->node, 0, TITLE_H + v->geo_h);
	view_set_colors(v);
	view_draw_titlebar(v);
}

static void view_set_pos(struct helm_view *v, int x, int y) {
	v->x = x;
	v->y = y;
	wlr_scene_node_set_position(&v->tree->node, x, y);
}

static void view_place_content(struct helm_view *v, int cx, int cy, int cw, int ch) {
	if (v->fullscreen) view_set_pos(v, cx, cy);
	else view_set_pos(v, cx - BORDER, cy - TITLE_H);
	wlr_xdg_toplevel_set_size(v->xdg_toplevel, cw, ch);
}

/* Apply maximized / fullscreen / normal geometry according to the flags. */
static void view_refresh(struct helm_view *v) {
	struct helm_server *s = v->server;
	struct helm_output *o = view_output(v);
	wlr_scene_node_reparent(&v->tree->node, v->fullscreen ? s->layer_full : s->layer_windows);
	if (v->fullscreen && o) {
		view_place_content(v, o->box.x, o->box.y, o->box.width, o->box.height);
	} else if (v->maximized && o) {
		int cx = o->box.x + BORDER, cy = o->box.y + HUD_H + TITLE_H;
		int cw = o->box.width - 2 * BORDER;
		int ch = o->box.height - HUD_H - TITLE_H - BORDER;
		view_place_content(v, cx, cy, cw, ch);
	} else if (!v->fullscreen && !v->maximized) {
		view_place_content(v, v->saved.x, v->saved.y, v->saved.width, v->saved.height);
	}
	view_update_decor(v, true);
}

static void view_enter_special(struct helm_view *v) {
	if (!v->maximized && !v->fullscreen && v->geo_w > 0)
		v->saved = view_content_box(v);
}

static void view_set_maximized(struct helm_view *v, bool m) {
	if (m == v->maximized) return;
	if (m) view_enter_special(v);
	v->maximized = m;
	wlr_xdg_toplevel_set_maximized(v->xdg_toplevel, m);
	if (v->mapped) view_refresh(v);
}

static void view_set_fullscreen(struct helm_view *v, bool f) {
	if (f == v->fullscreen) return;
	if (f) view_enter_special(v);
	v->fullscreen = f;
	wlr_xdg_toplevel_set_fullscreen(v->xdg_toplevel, f);
	if (v->mapped) view_refresh(v);
}

static void focus_view(struct helm_view *v) {
	if (!v) return;
	struct helm_server *s = v->server;
	struct helm_view *prev = s->focused;
	if (prev == v) return;
	if (prev) {
		prev->focused = false;
		wlr_xdg_toplevel_set_activated(prev->xdg_toplevel, false);
		if (prev->mapped) view_update_decor(prev, true);
	}
	s->focused = v;
	v->focused = true;
	wlr_scene_node_raise_to_top(&v->tree->node);
	wl_list_remove(&v->link);
	wl_list_insert(&s->views, &v->link);
	wlr_xdg_toplevel_set_activated(v->xdg_toplevel, true);
	view_update_decor(v, true);

	struct wlr_keyboard *kb = wlr_seat_get_keyboard(s->seat);
	if (kb)
		wlr_seat_keyboard_notify_enter(s->seat, v->xdg_toplevel->base->surface,
			kb->keycodes, kb->num_keycodes, &kb->modifiers);
}

static void focus_next_after_loss(struct helm_server *s) {
	struct helm_view *v;
	wl_list_for_each(v, &s->views, link) {
		if (v->mapped) { focus_view(v); return; }
	}
	wlr_seat_keyboard_notify_clear_focus(s->seat);
}

static void reset_cursor_mode(struct helm_server *s) {
	s->cursor_mode = CURSOR_PASSTHROUGH;
	s->grabbed = NULL;
}

/* ---- view hit testing ---- */

static struct helm_view *view_at(struct helm_server *s, double lx, double ly,
		struct wlr_surface **surface, double *sx, double *sy) {
	*surface = NULL;
	struct wlr_scene_node *node = wlr_scene_node_at(&s->scene->tree.node, lx, ly, sx, sy);
	if (!node) return NULL;
	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *sb = wlr_scene_buffer_from_node(node);
		struct wlr_scene_surface *ss = wlr_scene_surface_try_from_buffer(sb);
		if (ss) *surface = ss->surface;
	}
	struct wlr_scene_tree *tree = node->parent;
	while (tree && !tree->node.data) tree = tree->node.parent;
	return tree ? tree->node.data : NULL;
}

static enum region view_region(struct helm_view *v, double cx, double cy, uint32_t *edges) {
	*edges = 0;
	if (v->fullscreen) return R_CLIENT;
	double lx = cx - v->x, ly = cy - v->y;
	double tw = v->geo_w + 2 * BORDER, th = TITLE_H + v->geo_h + BORDER;
	if (!v->maximized) {
		if (lx < RESIZE_ZONE) *edges |= WLR_EDGE_LEFT;
		if (lx >= tw - RESIZE_ZONE) *edges |= WLR_EDGE_RIGHT;
		if (ly < 3) *edges |= WLR_EDGE_TOP;
		if (ly >= th - RESIZE_ZONE) *edges |= WLR_EDGE_BOTTOM;
		if (*edges) return R_EDGE;
	}
	if (ly < TITLE_H) {
		if (lx >= tw - BORDER - BTN_W) return R_CLOSE;
		if (lx >= tw - BORDER - 2 * BTN_W) return R_MAX;
		return R_TITLE;
	}
	return R_CLIENT;
}

static const char *edge_cursor(uint32_t e) {
	switch (e) {
	case WLR_EDGE_TOP: return "n-resize";
	case WLR_EDGE_BOTTOM: return "s-resize";
	case WLR_EDGE_LEFT: return "w-resize";
	case WLR_EDGE_RIGHT: return "e-resize";
	case WLR_EDGE_TOP | WLR_EDGE_LEFT: return "nw-resize";
	case WLR_EDGE_TOP | WLR_EDGE_RIGHT: return "ne-resize";
	case WLR_EDGE_BOTTOM | WLR_EDGE_LEFT: return "sw-resize";
	case WLR_EDGE_BOTTOM | WLR_EDGE_RIGHT: return "se-resize";
	}
	return "default";
}

/* ---- view lifecycle ---- */

static void view_map(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_view *v = wl_container_of(l, v, map);
	struct helm_server *s = v->server;
	v->mapped = true;
	wl_list_insert(&s->views, &v->link);

	struct wlr_output *wo = wlr_output_layout_output_at(s->output_layout,
		s->cursor->x, s->cursor->y);
	struct helm_output *o = wo ? output_from_wlr(s, wo) : first_output(s);
	int n = wl_list_length(&s->views) - 1;
	int px = (o ? o->box.x : 0) + 70 + (n % 8) * 34;
	int py = (o ? o->box.y : 0) + HUD_H + 24 + (n % 8) * 34;
	view_update_decor(v, true);
	view_set_pos(v, px, py);
	v->saved = (struct wlr_box){px + BORDER, py + TITLE_H, v->geo_w, v->geo_h};
	wlr_scene_node_set_enabled(&v->tree->node, true);

	focus_view(v);
	if (v->maximized || v->fullscreen) view_refresh(v);
}

static void view_unmap(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_view *v = wl_container_of(l, v, unmap);
	struct helm_server *s = v->server;
	v->mapped = false;
	if (s->grabbed == v) reset_cursor_mode(s);
	wlr_scene_node_set_enabled(&v->tree->node, false);
	wl_list_remove(&v->link);
	wl_list_init(&v->link);
	bool had = (s->focused == v);
	if (had) { s->focused = NULL; v->focused = false; }
	if (had) focus_next_after_loss(s);
}

static void view_commit(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_view *v = wl_container_of(l, v, commit);
	struct wlr_xdg_toplevel *tl = v->xdg_toplevel;
	if (tl->base->initial_commit) {
		wlr_xdg_toplevel_set_size(tl, 0, 0); /* schedules the first configure */
		return;
	}
	if (v->mapped) view_update_decor(v, false);
}

static void view_destroy(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_view *v = wl_container_of(l, v, destroy);
	struct helm_server *s = v->server;
	if (s->grabbed == v) reset_cursor_mode(s);
	if (s->focused == v) s->focused = NULL;
	wl_list_remove(&v->map.link);
	wl_list_remove(&v->unmap.link);
	wl_list_remove(&v->commit.link);
	wl_list_remove(&v->destroy.link);
	wl_list_remove(&v->request_move.link);
	wl_list_remove(&v->request_resize.link);
	wl_list_remove(&v->request_maximize.link);
	wl_list_remove(&v->request_fullscreen.link);
	wl_list_remove(&v->set_title.link);
	wlr_scene_node_destroy(&v->tree->node);
	free(v);
}

static void begin_move(struct helm_server *s, struct helm_view *v) {
	if (v->maximized || v->fullscreen) return;
	s->grabbed = v;
	s->cursor_mode = CURSOR_MOVE;
	s->grab_x = s->cursor->x - v->x;
	s->grab_y = s->cursor->y - v->y;
	wlr_cursor_set_xcursor(s->cursor, s->xcursor_mgr, "grabbing");
}

static void begin_resize(struct helm_server *s, struct helm_view *v, uint32_t edges) {
	if (v->maximized || v->fullscreen || !edges) return;
	s->grabbed = v;
	s->cursor_mode = CURSOR_RESIZE;
	s->resize_edges = edges;
	s->grab_box = view_content_box(v);
	s->grab_x = s->cursor->x;
	s->grab_y = s->cursor->y;
	wlr_cursor_set_xcursor(s->cursor, s->xcursor_mgr, edge_cursor(edges));
}

static void view_request_move(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_view *v = wl_container_of(l, v, request_move);
	if (v->server->focused == v) begin_move(v->server, v);
}

static void view_request_resize(struct wl_listener *l, void *data) {
	struct wlr_xdg_toplevel_resize_event *e = data;
	struct helm_view *v = wl_container_of(l, v, request_resize);
	if (v->server->focused == v) begin_resize(v->server, v, e->edges);
}

static void view_request_maximize(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_view *v = wl_container_of(l, v, request_maximize);
	view_set_maximized(v, v->xdg_toplevel->requested.maximized);
	if (v->xdg_toplevel->base->initialized)
		wlr_xdg_surface_schedule_configure(v->xdg_toplevel->base);
}

static void view_request_fullscreen(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_view *v = wl_container_of(l, v, request_fullscreen);
	view_set_fullscreen(v, v->xdg_toplevel->requested.fullscreen);
	if (v->xdg_toplevel->base->initialized)
		wlr_xdg_surface_schedule_configure(v->xdg_toplevel->base);
}

static void view_set_title(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_view *v = wl_container_of(l, v, set_title);
	if (v->mapped && !v->fullscreen) view_draw_titlebar(v);
}

static void new_toplevel(struct helm_server *s, struct wlr_xdg_toplevel *tl) {
	struct helm_view *v = calloc(1, sizeof(*v));
	if (!v) return;
	v->server = s;
	v->xdg_toplevel = tl;
	wl_list_init(&v->link);

	v->tree = wlr_scene_tree_create(s->layer_windows);
	v->tree->node.data = v;
	wlr_scene_node_set_enabled(&v->tree->node, false);

	float c[4] = {0.1f, 0.9f, 1.f, 1.f};
	v->left = wlr_scene_rect_create(v->tree, 1, 1, c);
	v->right = wlr_scene_rect_create(v->tree, 1, 1, c);
	v->bottom = wlr_scene_rect_create(v->tree, 1, 1, c);
	v->titlebar = wlr_scene_buffer_create(v->tree, NULL);

	v->xdg_tree = wlr_scene_xdg_surface_create(v->tree, tl->base);
	tl->base->data = v->xdg_tree;

	struct wlr_surface *surf = tl->base->surface;
	v->map.notify = view_map;
	wl_signal_add(&surf->events.map, &v->map);
	v->unmap.notify = view_unmap;
	wl_signal_add(&surf->events.unmap, &v->unmap);
	v->commit.notify = view_commit;
	wl_signal_add(&surf->events.commit, &v->commit);
	v->destroy.notify = view_destroy;
	wl_signal_add(&tl->base->events.destroy, &v->destroy);
	v->request_move.notify = view_request_move;
	wl_signal_add(&tl->events.request_move, &v->request_move);
	v->request_resize.notify = view_request_resize;
	wl_signal_add(&tl->events.request_resize, &v->request_resize);
	v->request_maximize.notify = view_request_maximize;
	wl_signal_add(&tl->events.request_maximize, &v->request_maximize);
	v->request_fullscreen.notify = view_request_fullscreen;
	wl_signal_add(&tl->events.request_fullscreen, &v->request_fullscreen);
	v->set_title.notify = view_set_title;
	wl_signal_add(&tl->events.set_title, &v->set_title);
}

/* ---- popups ---- */

static void popup_commit(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_popup *p = wl_container_of(l, p, commit);
	if (p->popup->base->initial_commit)
		wlr_xdg_surface_schedule_configure(p->popup->base);
}

static void popup_destroy(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_popup *p = wl_container_of(l, p, destroy);
	wl_list_remove(&p->commit.link);
	wl_list_remove(&p->destroy.link);
	free(p);
}

static void new_popup(struct helm_server *s, struct wlr_xdg_popup *popup) {
	(void)s;
	struct wlr_xdg_surface *parent = wlr_xdg_surface_try_from_wlr_surface(popup->parent);
	if (!parent) return;
	struct wlr_scene_tree *parent_tree = parent->data;
	if (!parent_tree) return;
	struct helm_popup *p = calloc(1, sizeof(*p));
	if (!p) return;
	p->popup = popup;
	popup->base->data = wlr_scene_xdg_surface_create(parent_tree, popup->base);
	p->commit.notify = popup_commit;
	wl_signal_add(&popup->base->surface->events.commit, &p->commit);
	p->destroy.notify = popup_destroy;
	wl_signal_add(&popup->base->events.destroy, &p->destroy);
}

/* xdg_shell API differs between wlroots 0.17 and 0.18 */
#if WLR_VERSION_MINOR >= 18
static void server_new_toplevel_ev(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, new_xdg_surface);
	new_toplevel(s, data);
}
static void server_new_popup_ev(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, new_xdg_popup);
	new_popup(s, data);
}
#else
static void server_new_xdg_surface(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, new_xdg_surface);
	struct wlr_xdg_surface *xs = data;
	if (xs->role == WLR_XDG_SURFACE_ROLE_TOPLEVEL) new_toplevel(s, xs->toplevel);
	else if (xs->role == WLR_XDG_SURFACE_ROLE_POPUP) new_popup(s, xs->popup);
}
#endif

/* ---- decoration negotiation: always server-side ---- */

static void deco_request_mode(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_deco *d = wl_container_of(l, d, request_mode);
	if (d->deco->toplevel->base->initialized)
		wlr_xdg_toplevel_decoration_v1_set_mode(d->deco,
			WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static void deco_destroy(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_deco *d = wl_container_of(l, d, destroy);
	wl_list_remove(&d->request_mode.link);
	wl_list_remove(&d->destroy.link);
	free(d);
}

static void server_new_deco(struct wl_listener *l, void *data) {
	(void)l;
	struct wlr_xdg_toplevel_decoration_v1 *deco = data;
	struct helm_deco *d = calloc(1, sizeof(*d));
	if (!d) return;
	d->deco = deco;
	d->request_mode.notify = deco_request_mode;
	wl_signal_add(&deco->events.request_mode, &d->request_mode);
	d->destroy.notify = deco_destroy;
	wl_signal_add(&deco->events.destroy, &d->destroy);
	if (deco->toplevel->base->initialized)
		wlr_xdg_toplevel_decoration_v1_set_mode(deco,
			WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

/* ------------------------------------------------------------------ */
/* Keyboard                                                            */
/* ------------------------------------------------------------------ */

static void close_focused(struct helm_server *s) {
	if (s->focused) wlr_xdg_toplevel_send_close(s->focused->xdg_toplevel);
}

static void cycle_windows(struct helm_server *s) {
	if (wl_list_length(&s->views) < 2) return;
	struct helm_view *last = wl_container_of(s->views.prev, last, link);
	focus_view(last);
}

static bool handle_keybinding(struct helm_server *s, xkb_keysym_t sym, uint32_t mods) {
	if (sym >= XKB_KEY_XF86Switch_VT_1 && sym <= XKB_KEY_XF86Switch_VT_12) {
		if (s->session) wlr_session_change_vt(s->session, sym - XKB_KEY_XF86Switch_VT_1 + 1);
		return true;
	}
	if (!(mods & WLR_MODIFIER_LOGO)) return false;
	sym = xkb_keysym_to_lower(sym);
	if (sym >= XKB_KEY_1 && sym <= XKB_KEY_9) {
		int i = sym - XKB_KEY_1;
		if (i < s->cfg.dock_n) spawn(s->cfg.dock[i].cmd);
		return true;
	}
	switch (sym) {
	case XKB_KEY_Return: spawn(s->cfg.terminal); break;
	case XKB_KEY_space: spawn(s->cfg.launcher); break;
	case XKB_KEY_q: close_focused(s); break;
	case XKB_KEY_d: toggle_dock(s); break;
	case XKB_KEY_Tab: cycle_windows(s); break;
	case XKB_KEY_m:
		if (s->focused) view_set_maximized(s->focused, !s->focused->maximized);
		break;
	case XKB_KEY_f:
		if (s->focused) view_set_fullscreen(s->focused, !s->focused->fullscreen);
		break;
	case XKB_KEY_Escape: wl_display_terminate(s->display); break;
	default: return false;
	}
	return true;
}

static void keyboard_modifiers(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_keyboard *kb = wl_container_of(l, kb, modifiers);
	wlr_seat_set_keyboard(kb->server->seat, kb->wlr_keyboard);
	wlr_seat_keyboard_notify_modifiers(kb->server->seat, &kb->wlr_keyboard->modifiers);
}

static void keyboard_key(struct wl_listener *l, void *data) {
	struct helm_keyboard *kb = wl_container_of(l, kb, key);
	struct helm_server *s = kb->server;
	struct wlr_keyboard_key_event *ev = data;
	const xkb_keysym_t *syms;
	int n = xkb_state_key_get_syms(kb->wlr_keyboard->xkb_state, ev->keycode + 8, &syms);
	bool handled = false;
	uint32_t mods = wlr_keyboard_get_modifiers(kb->wlr_keyboard);
	if (ev->state == WL_KEYBOARD_KEY_STATE_PRESSED)
		for (int i = 0; i < n; i++) handled |= handle_keybinding(s, syms[i], mods);
	if (!handled) {
		wlr_seat_set_keyboard(s->seat, kb->wlr_keyboard);
		wlr_seat_keyboard_notify_key(s->seat, ev->time_msec, ev->keycode, ev->state);
	}
}

static void keyboard_destroy(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_keyboard *kb = wl_container_of(l, kb, destroy);
	wl_list_remove(&kb->modifiers.link);
	wl_list_remove(&kb->key.link);
	wl_list_remove(&kb->destroy.link);
	wl_list_remove(&kb->link);
	free(kb);
}

static void new_keyboard(struct helm_server *s, struct wlr_input_device *dev) {
	struct wlr_keyboard *wk = wlr_keyboard_from_input_device(dev);
	struct helm_keyboard *kb = calloc(1, sizeof(*kb));
	if (!kb) return;
	kb->server = s;
	kb->wlr_keyboard = wk;
	struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_keymap *km = xkb_keymap_new_from_names(ctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
	wlr_keyboard_set_keymap(wk, km);
	xkb_keymap_unref(km);
	xkb_context_unref(ctx);
	wlr_keyboard_set_repeat_info(wk, 25, 600);
	kb->modifiers.notify = keyboard_modifiers;
	wl_signal_add(&wk->events.modifiers, &kb->modifiers);
	kb->key.notify = keyboard_key;
	wl_signal_add(&wk->events.key, &kb->key);
	kb->destroy.notify = keyboard_destroy;
	wl_signal_add(&dev->events.destroy, &kb->destroy);
	wlr_seat_set_keyboard(s->seat, wk);
	wl_list_insert(&s->keyboards, &kb->link);
}

static void server_new_input(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, new_input);
	struct wlr_input_device *dev = data;
	switch (dev->type) {
	case WLR_INPUT_DEVICE_KEYBOARD: new_keyboard(s, dev); break;
	case WLR_INPUT_DEVICE_POINTER: wlr_cursor_attach_input_device(s->cursor, dev); break;
	default: break;
	}
	uint32_t caps = WL_SEAT_CAPABILITY_POINTER;
	if (!wl_list_empty(&s->keyboards)) caps |= WL_SEAT_CAPABILITY_KEYBOARD;
	wlr_seat_set_capabilities(s->seat, caps);
}

static void seat_request_cursor(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, request_cursor);
	struct wlr_seat_pointer_request_set_cursor_event *ev = data;
	struct wlr_seat_client *focused = s->seat->pointer_state.focused_client;
	if (focused == ev->seat_client && s->cursor_mode == CURSOR_PASSTHROUGH)
		wlr_cursor_set_surface(s->cursor, ev->surface, ev->hotspot_x, ev->hotspot_y);
}

static void seat_request_set_selection(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, request_set_selection);
	struct wlr_seat_request_set_selection_event *ev = data;
	wlr_seat_set_selection(s->seat, ev->source, ev->serial);
}

/* ------------------------------------------------------------------ */
/* Pointer                                                             */
/* ------------------------------------------------------------------ */

static void process_motion(struct helm_server *s, uint32_t time) {
	struct wlr_cursor *cur = s->cursor;

	if (s->cursor_mode == CURSOR_MOVE) {
		struct helm_view *v = s->grabbed;
		if (!v) { reset_cursor_mode(s); return; }
		int nx = (int)(cur->x - s->grab_x), ny = (int)(cur->y - s->grab_y);
		struct wlr_output *wo = wlr_output_layout_output_at(s->output_layout, cur->x, cur->y);
		struct helm_output *o = wo ? output_from_wlr(s, wo) : NULL;
		int min_y = (o ? o->box.y : 0) + HUD_H;
		if (ny < min_y) ny = min_y;
		view_set_pos(v, nx, ny);
		return;
	}
	if (s->cursor_mode == CURSOR_RESIZE) {
		struct helm_view *v = s->grabbed;
		if (!v) { reset_cursor_mode(s); return; }
		int dx = (int)(cur->x - s->grab_x), dy = (int)(cur->y - s->grab_y);
		int nx = s->grab_box.x, ny = s->grab_box.y;
		int nw = s->grab_box.width, nh = s->grab_box.height;
		uint32_t e = s->resize_edges;
		if (e & WLR_EDGE_LEFT) { nx += dx; nw -= dx; }
		if (e & WLR_EDGE_RIGHT) nw += dx;
		if (e & WLR_EDGE_TOP) { ny += dy; nh -= dy; }
		if (e & WLR_EDGE_BOTTOM) nh += dy;
		if (nw < MIN_W) { if (e & WLR_EDGE_LEFT) nx -= MIN_W - nw; nw = MIN_W; }
		if (nh < MIN_H) { if (e & WLR_EDGE_TOP) ny -= MIN_H - nh; nh = MIN_H; }
		view_set_pos(v, nx - BORDER, ny - TITLE_H);
		wlr_xdg_toplevel_set_size(v->xdg_toplevel, nw, nh);
		return;
	}

	/* bridge furniture: HUD and dock swallow pointer input */
	struct helm_output *uo;
	int idx;
	enum ui_kind ui = ui_at(s, cur->x, cur->y, &uo, &idx);
	if (ui != UI_NONE) {
		set_dock_hover(s, ui == UI_DOCK && idx >= 0 ? uo : NULL, ui == UI_DOCK ? idx : -1);
		wlr_cursor_set_xcursor(cur, s->xcursor_mgr, ui == UI_DOCK && idx >= 0 ? "pointer" : "default");
		wlr_seat_pointer_clear_focus(s->seat);
		return;
	}
	set_dock_hover(s, NULL, -1);

	double sx, sy;
	struct wlr_surface *surface = NULL;
	struct helm_view *v = view_at(s, cur->x, cur->y, &surface, &sx, &sy);
	if (v && !surface) {
		uint32_t edges;
		enum region r = view_region(v, cur->x, cur->y, &edges);
		wlr_cursor_set_xcursor(cur, s->xcursor_mgr,
			r == R_EDGE ? edge_cursor(edges) : (r == R_CLOSE || r == R_MAX) ? "pointer" : "default");
		wlr_seat_pointer_clear_focus(s->seat);
		return;
	}
	if (!v) wlr_cursor_set_xcursor(cur, s->xcursor_mgr, "default");
	if (surface) {
		wlr_seat_pointer_notify_enter(s->seat, surface, sx, sy);
		wlr_seat_pointer_notify_motion(s->seat, time, sx, sy);
	} else {
		wlr_seat_pointer_clear_focus(s->seat);
	}
}

static void cursor_motion(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, cursor_motion);
	struct wlr_pointer_motion_event *ev = data;
	wlr_cursor_move(s->cursor, &ev->pointer->base, ev->delta_x, ev->delta_y);
	process_motion(s, ev->time_msec);
}

static void cursor_motion_abs(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, cursor_motion_abs);
	struct wlr_pointer_motion_absolute_event *ev = data;
	wlr_cursor_warp_absolute(s->cursor, &ev->pointer->base, ev->x, ev->y);
	process_motion(s, ev->time_msec);
}

static void cursor_button(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, cursor_button);
	struct wlr_pointer_button_event *ev = data;

	if ((int)ev->state == WL_POINTER_BUTTON_STATE_RELEASED) {
		if (s->cursor_mode != CURSOR_PASSTHROUGH) {
			reset_cursor_mode(s);
			process_motion(s, ev->time_msec);
			return;
		}
		wlr_seat_pointer_notify_button(s->seat, ev->time_msec, ev->button, ev->state);
		return;
	}

	struct helm_output *uo;
	int idx;
	enum ui_kind ui = ui_at(s, s->cursor->x, s->cursor->y, &uo, &idx);
	if (ui != UI_NONE) {
		if (ui == UI_DOCK && idx >= 0 && ev->button == BTN_LEFT)
			spawn(s->cfg.dock[idx].cmd);
		return;
	}

	double sx, sy;
	struct wlr_surface *surface = NULL;
	struct helm_view *v = view_at(s, s->cursor->x, s->cursor->y, &surface, &sx, &sy);
	struct wlr_keyboard *kb = wlr_seat_get_keyboard(s->seat);
	uint32_t mods = kb ? wlr_keyboard_get_modifiers(kb) : 0;

	if (!v) {
		wlr_seat_pointer_notify_button(s->seat, ev->time_msec, ev->button, ev->state);
		return;
	}
	focus_view(v);

	/* Super + drag: move (left) or resize (right) from anywhere on the panel */
	if ((mods & WLR_MODIFIER_LOGO) && (ev->button == BTN_LEFT || ev->button == BTN_RIGHT)) {
		if (ev->button == BTN_LEFT) begin_move(s, v);
		else {
			uint32_t edges = 0;
			double mx = v->x + (v->geo_w + 2 * BORDER) / 2.0, my = v->y + (TITLE_H + v->geo_h) / 2.0;
			edges |= (s->cursor->x < mx) ? WLR_EDGE_LEFT : WLR_EDGE_RIGHT;
			edges |= (s->cursor->y < my) ? WLR_EDGE_TOP : WLR_EDGE_BOTTOM;
			begin_resize(s, v, edges);
		}
		return;
	}

	/* the frame wins over the client on the outermost pixels */
	uint32_t edges = 0;
	enum region r = view_region(v, s->cursor->x, s->cursor->y, &edges);
	if (surface && r != R_EDGE) r = R_CLIENT;
	switch (r) {
	case R_CLOSE: wlr_xdg_toplevel_send_close(v->xdg_toplevel); return;
	case R_MAX: if (ev->button == BTN_LEFT) view_set_maximized(v, !v->maximized); return;
	case R_TITLE: if (ev->button == BTN_LEFT) begin_move(s, v); return;
	case R_EDGE: if (ev->button == BTN_LEFT) begin_resize(s, v, edges); return;
	default: break;
	}
	wlr_seat_pointer_notify_button(s->seat, ev->time_msec, ev->button, ev->state);
}

static void cursor_axis(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, cursor_axis);
	struct wlr_pointer_axis_event *ev = data;
#if WLR_VERSION_MINOR >= 18
	wlr_seat_pointer_notify_axis(s->seat, ev->time_msec, ev->orientation, ev->delta,
		ev->delta_discrete, ev->source, ev->relative_direction);
#else
	wlr_seat_pointer_notify_axis(s->seat, ev->time_msec, ev->orientation, ev->delta,
		ev->delta_discrete, ev->source);
#endif
}

static void cursor_frame(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_server *s = wl_container_of(l, s, cursor_frame);
	wlr_seat_pointer_notify_frame(s->seat);
}

/* ------------------------------------------------------------------ */
/* Outputs                                                             */
/* ------------------------------------------------------------------ */

static void output_frame(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_output *o = wl_container_of(l, o, frame);
	struct wlr_scene_output *so = wlr_scene_get_scene_output(o->server->scene, o->wlr_output);
	if (!so) return;
	wlr_scene_output_commit(so, NULL);
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(so, &now);
}

static void output_request_state(struct wl_listener *l, void *data) {
	struct helm_output *o = wl_container_of(l, o, request_state);
	const struct wlr_output_event_request_state *ev = data;
	wlr_output_commit_state(o->wlr_output, ev->state);
}

static void output_commit(struct wl_listener *l, void *data) {
	struct helm_output *o = wl_container_of(l, o, commit);
	const struct wlr_output_event_commit *ev = data;
	uint32_t mask = WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_SCALE | WLR_OUTPUT_STATE_TRANSFORM;
	if (ev->state->committed & mask) output_update_ui(o);
}

static void output_destroy(struct wl_listener *l, void *data) {
	(void)data;
	struct helm_output *o = wl_container_of(l, o, destroy);
	struct helm_server *s = o->server;
	if (s->hover_out == o) { s->hover_out = NULL; s->hover_idx = -1; }
	wl_list_remove(&o->frame.link);
	wl_list_remove(&o->request_state.link);
	wl_list_remove(&o->commit.link);
	wl_list_remove(&o->destroy.link);
	wl_list_remove(&o->link);
	wlr_scene_node_destroy(&o->bg->node);
	wlr_scene_node_destroy(&o->hud->node);
	wlr_scene_node_destroy(&o->dock->node);
	free(o);
}

static void server_new_output(struct wl_listener *l, void *data) {
	struct helm_server *s = wl_container_of(l, s, new_output);
	struct wlr_output *wo = data;
	wlr_output_init_render(wo, s->allocator, s->renderer);

	struct wlr_output_state st;
	wlr_output_state_init(&st);
	wlr_output_state_set_enabled(&st, true);
	struct wlr_output_mode *mode = wlr_output_preferred_mode(wo);
	if (mode) wlr_output_state_set_mode(&st, mode);
	wlr_output_commit_state(wo, &st);
	wlr_output_state_finish(&st);

	struct helm_output *o = calloc(1, sizeof(*o));
	if (!o) return;
	o->server = s;
	o->wlr_output = wo;
	o->frame.notify = output_frame;
	wl_signal_add(&wo->events.frame, &o->frame);
	o->request_state.notify = output_request_state;
	wl_signal_add(&wo->events.request_state, &o->request_state);
	o->destroy.notify = output_destroy;
	wl_signal_add(&wo->events.destroy, &o->destroy);
	wl_list_insert(&s->outputs, &o->link);

	o->bg = wlr_scene_buffer_create(s->layer_bg, NULL);
	o->hud = wlr_scene_buffer_create(s->layer_ui, NULL);
	o->dock = wlr_scene_buffer_create(s->layer_ui, NULL);

	struct wlr_output_layout_output *lo = wlr_output_layout_add_auto(s->output_layout, wo);
	struct wlr_scene_output *so = wlr_scene_output_create(s->scene, wo);
	wlr_scene_output_layout_add_output(s->scene_layout, lo, so);

	/* our commit listener goes after the layout's so the box is current */
	o->commit.notify = output_commit;
	wl_signal_add(&wo->events.commit, &o->commit);

	output_update_ui(o);
}

/* ------------------------------------------------------------------ */
/* Main                                                                */
/* ------------------------------------------------------------------ */

static int on_signal(int sig, void *data) {
	(void)sig;
	wl_display_terminate(data);
	return 0;
}

int main(int argc, char **argv) {
	enum wlr_log_importance level = WLR_ERROR;
	const char *startup = NULL, *cfgpath = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-s") && i + 1 < argc) startup = argv[++i];
		else if (!strcmp(argv[i], "-c") && i + 1 < argc) cfgpath = argv[++i];
		else if (!strcmp(argv[i], "-d")) level = WLR_DEBUG;
		else if (!strcmp(argv[i], "-v")) level = WLR_INFO;
		else if (!strcmp(argv[i], "--version")) { printf("helm %s\n", HELM_VERSION); return 0; }
		else {
			printf("usage: helm [-s startup-cmd] [-c config] [-v|-d] [--version]\n");
			return strcmp(argv[i], "-h") ? 1 : 0;
		}
	}
	wlr_log_init(level, NULL);
	signal(SIGCHLD, SIG_IGN);
	signal(SIGPIPE, SIG_IGN);

	struct helm_server server = {0};
	server.hover_idx = -1;
	server.dock_visible = true;
	config_load(&server.cfg, cfgpath);

	server.display = wl_display_create();
	struct wl_event_loop *loop = wl_display_get_event_loop(server.display);
#if WLR_VERSION_MINOR >= 18
	server.backend = wlr_backend_autocreate(loop, &server.session);
#else
	(void)loop;
	server.backend = wlr_backend_autocreate(server.display, &server.session);
#endif
	if (!server.backend) {
		wlr_log(WLR_ERROR, "cannot create a backend");
		return 1;
	}
	server.renderer = wlr_renderer_autocreate(server.backend);
	if (!server.renderer) { wlr_log(WLR_ERROR, "cannot create a renderer"); return 1; }
	wlr_renderer_init_wl_display(server.renderer, server.display);
	server.allocator = wlr_allocator_autocreate(server.backend, server.renderer);
	if (!server.allocator) { wlr_log(WLR_ERROR, "cannot create an allocator"); return 1; }

	wlr_compositor_create(server.display, 5, server.renderer);
	wlr_subcompositor_create(server.display);
	wlr_data_device_manager_create(server.display);
	wlr_viewporter_create(server.display);
	wlr_primary_selection_v1_device_manager_create(server.display);
	wlr_data_control_manager_v1_create(server.display);
	wlr_screencopy_manager_v1_create(server.display);

#if WLR_VERSION_MINOR >= 18
	server.output_layout = wlr_output_layout_create(server.display);
#else
	server.output_layout = wlr_output_layout_create();
#endif
	wlr_xdg_output_manager_v1_create(server.display, server.output_layout);

	wl_list_init(&server.outputs);
	server.new_output.notify = server_new_output;
	wl_signal_add(&server.backend->events.new_output, &server.new_output);

	server.scene = wlr_scene_create();
	server.layer_bg = wlr_scene_tree_create(&server.scene->tree);
	server.layer_windows = wlr_scene_tree_create(&server.scene->tree);
	server.layer_ui = wlr_scene_tree_create(&server.scene->tree);
	server.layer_full = wlr_scene_tree_create(&server.scene->tree);
	server.scene_layout = wlr_scene_attach_output_layout(server.scene, server.output_layout);

	wl_list_init(&server.views);
	server.xdg_shell = wlr_xdg_shell_create(server.display, 3);
#if WLR_VERSION_MINOR >= 18
	server.new_xdg_surface.notify = server_new_toplevel_ev;
	wl_signal_add(&server.xdg_shell->events.new_toplevel, &server.new_xdg_surface);
	server.new_xdg_popup.notify = server_new_popup_ev;
	wl_signal_add(&server.xdg_shell->events.new_popup, &server.new_xdg_popup);
#else
	server.new_xdg_surface.notify = server_new_xdg_surface;
	wl_signal_add(&server.xdg_shell->events.new_surface, &server.new_xdg_surface);
#endif

	server.deco_mgr = wlr_xdg_decoration_manager_v1_create(server.display);
	server.new_deco.notify = server_new_deco;
	wl_signal_add(&server.deco_mgr->events.new_toplevel_decoration, &server.new_deco);
	server.ssd_mgr = wlr_server_decoration_manager_create(server.display);
	wlr_server_decoration_manager_set_default_mode(server.ssd_mgr,
		WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);

	server.cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(server.cursor, server.output_layout);
	server.xcursor_mgr = wlr_xcursor_manager_create(NULL, 24);
	server.cursor_mode = CURSOR_PASSTHROUGH;
	server.cursor_motion.notify = cursor_motion;
	wl_signal_add(&server.cursor->events.motion, &server.cursor_motion);
	server.cursor_motion_abs.notify = cursor_motion_abs;
	wl_signal_add(&server.cursor->events.motion_absolute, &server.cursor_motion_abs);
	server.cursor_button.notify = cursor_button;
	wl_signal_add(&server.cursor->events.button, &server.cursor_button);
	server.cursor_axis.notify = cursor_axis;
	wl_signal_add(&server.cursor->events.axis, &server.cursor_axis);
	server.cursor_frame.notify = cursor_frame;
	wl_signal_add(&server.cursor->events.frame, &server.cursor_frame);

	wl_list_init(&server.keyboards);
	server.new_input.notify = server_new_input;
	wl_signal_add(&server.backend->events.new_input, &server.new_input);
	server.seat = wlr_seat_create(server.display, "seat0");
	server.request_cursor.notify = seat_request_cursor;
	wl_signal_add(&server.seat->events.request_set_cursor, &server.request_cursor);
	server.request_set_selection.notify = seat_request_set_selection;
	wl_signal_add(&server.seat->events.request_set_selection, &server.request_set_selection);

	const char *socket = wl_display_add_socket_auto(server.display);
	if (!socket) {
		wlr_backend_destroy(server.backend);
		return 1;
	}
	if (!wlr_backend_start(server.backend)) {
		wlr_backend_destroy(server.backend);
		wl_display_destroy(server.display);
		return 1;
	}
	setenv("WAYLAND_DISPLAY", socket, true);
	setenv("XDG_SESSION_TYPE", "wayland", false);
	setenv("XDG_CURRENT_DESKTOP", "Helm", false);
	wlr_log(WLR_INFO, "helm %s on WAYLAND_DISPLAY=%s", HELM_VERSION, socket);

	struct wl_event_source *sig_term = wl_event_loop_add_signal(loop, SIGTERM, on_signal, server.display);
	struct wl_event_source *sig_int = wl_event_loop_add_signal(loop, SIGINT, on_signal, server.display);
	server.tick = wl_event_loop_add_timer(loop, tick_cb, &server);
	wl_event_source_timer_update(server.tick, 250);

	/* ~/.config/helm/autostart (any executable) runs at login */
	{
		const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
		char p[600];
		if (xdg && *xdg) snprintf(p, sizeof(p), "%s/helm/autostart", xdg);
		else if (home) snprintf(p, sizeof(p), "%s/.config/helm/autostart", home);
		else p[0] = 0;
		if (p[0] && access(p, X_OK) == 0) spawn(p);
	}
	if (startup) spawn(startup);

	wl_display_run(server.display);

	wl_display_destroy_clients(server.display);
	wl_event_source_remove(server.tick);
	wl_event_source_remove(sig_term);
	wl_event_source_remove(sig_int);
	wl_list_remove(&server.new_xdg_surface.link);
#if WLR_VERSION_MINOR >= 18
	wl_list_remove(&server.new_xdg_popup.link);
#endif
	wl_list_remove(&server.new_deco.link);
	wl_list_remove(&server.cursor_motion.link);
	wl_list_remove(&server.cursor_motion_abs.link);
	wl_list_remove(&server.cursor_button.link);
	wl_list_remove(&server.cursor_axis.link);
	wl_list_remove(&server.cursor_frame.link);
	wl_list_remove(&server.new_input.link);
	wl_list_remove(&server.request_cursor.link);
	wl_list_remove(&server.request_set_selection.link);
	wl_list_remove(&server.new_output.link);
	wlr_scene_node_destroy(&server.scene->tree.node);
	wlr_xcursor_manager_destroy(server.xcursor_mgr);
	wlr_cursor_destroy(server.cursor);
	wlr_allocator_destroy(server.allocator);
	wlr_renderer_destroy(server.renderer);
	wlr_backend_destroy(server.backend);
	wl_display_destroy(server.display);
	return 0;
}
