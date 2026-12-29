// SPDX-License-Identifier: GPL-2.0-only
/*
 * omnia-ng-lcd: Lightweight 240x240 Chinese LCD dashboard & RGB rate LED daemon
 * for Turris Omnia NG (/dev/fb0 + FreeType2 + /dev/input/event0 + WS2812B LEDs).
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <getopt.h>
#include <ifaddrs.h>
#include <arpa/inet.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <math.h>
#include <net/if.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SCREEN_W	240
#define SCREEN_H	240
#define FONT_PATH	"/usr/share/omnia-ng-lcd/ui_font.otf"
#define FB_DEV		"/dev/fb0"
#define FB_BLANK_PATH	"/sys/class/graphics/fb0/blank"
#define INPUT_DEV	"/dev/input/event0"
#define BACKLIGHT_PATH	"/sys/class/backlight/backlight/brightness"
#define LED_GLOBAL_BR	"/sys/bus/spi/devices/spi1.1/brightness"

#define MAX_IFACES	24
#define NET_VISIBLE	6
#define NUM_PAGES	4
#define NUM_ACTIONS	5

/* RGB888 -> RGB565 */
static inline uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
	return ((uint16_t)(r & 0xF8) << 8) |
	       ((uint16_t)(g & 0xFC) << 3) |
	       ((uint16_t)(b >> 3));
}

/* Dark modern color palette */
#define COL_BG		rgb565(12, 16, 24)
#define COL_CARD	rgb565(22, 30, 44)
#define COL_CARD_SEL	rgb565(34, 52, 82)
#define COL_BORDER	rgb565(42, 56, 78)
#define COL_HEADER	rgb565(18, 25, 38)
#define COL_TEXT	rgb565(235, 242, 252)
#define COL_MUTED	rgb565(140, 158, 182)
#define COL_CYAN	rgb565(56, 198, 244)
#define COL_GREEN	rgb565(52, 211, 128)
#define COL_YELLOW	rgb565(250, 204, 60)
#define COL_ORANGE	rgb565(251, 146, 60)
#define COL_RED		rgb565(248, 92, 92)
#define COL_PURPLE	rgb565(180, 130, 250)
#define COL_BAR_BG	rgb565(36, 46, 64)

struct iface_stat {
	char name[32];
	char ip[32];
	uint64_t rx_bytes;
	uint64_t tx_bytes;
	double rx_bps;
	double tx_bps;
	bool up;
	bool is_wan;
	bool is_vpn;
	bool is_lan;
};

struct ppe_stat {
	bool available;
	uint32_t live_entries;
	uint32_t offloaded;
	uint32_t reinstalled;
	uint64_t hw_packets;
	uint64_t hw_bytes;
	double hw_bps;
};

struct sys_state {
	double cpu_pct;
	int cpu_temp_c;
	uint64_t mem_used_mb;
	uint64_t mem_total_mb;
	long uptime_sec;
	int conntrack_cnt;
	char slot[8];
	char serial[32];

	double wan_rx_bps;
	double wan_tx_bps;
	double lan_rx_bps;
	double lan_tx_bps;
	double vpn_rx_bps;
	double vpn_tx_bps;
	double led_bps[3];

	int n_ifaces;
	struct iface_stat ifaces[MAX_IFACES];
	struct ppe_stat ppe;
};

static volatile sig_atomic_t g_running = 1;
static uint16_t g_buf[SCREEN_W * SCREEN_H];
static uint16_t g_prev_buf[SCREEN_W * SCREEN_H];
static bool g_prev_buf_valid = false;
static uint16_t *g_fb = NULL;
static int g_fb_fd = -1;
static size_t g_fb_size = 0;

static FT_Library g_ft;
static FT_Face g_face;

/* Runtime config */
static int g_sleep_timeout = 300;
static int g_auto_cycle = 0;
static int g_led_enabled = 1;
static int g_led_brightness = 8; /* 1..100 global WS2812B brightness */
static int g_led_interval = 70;  /* netdev blink interval in ms */
static uint8_t g_white_r = 160, g_white_g = 85, g_white_b = 50;
static char g_led_dev[3][32] = { "lan.2", "macvlan1", "lan.4" };
static double g_wan_max_mbps = 500.0;
static double g_lan_max_mbps = 1000.0;
static double g_vpn_max_mbps = 200.0;

struct rgb_led_state {
	const char *sysfs_name;
	uint8_t last_r, last_g, last_b;
	int idle_ticks;
	bool is_netdev;
	bool initialized;
};

static struct rgb_led_state g_led_wan   = { .sysfs_name = "rgb:wan",       .is_netdev = true };
static struct rgb_led_state g_led_lan   = { .sysfs_name = "rgb:wlan",      .is_netdev = true };
static struct rgb_led_state g_led_vpn   = { .sysfs_name = "rgb:indicator", .is_netdev = true };
static struct rgb_led_state g_led_power = { .sysfs_name = "rgb:power",     .is_netdev = false };

/* UI state */
static int g_page = 0;
static int g_net_scroll = 0;
static int g_action_sel = 0;
static int g_confirm_idx = -1;
static time_t g_confirm_ts = 0;
static char g_toast[64] = "";
static time_t g_toast_ts = 0;
static bool g_screen_on = true;
static time_t g_last_input = 0;

static uint64_t g_prev_cpu_idle = 0, g_prev_cpu_total = 0;
static uint64_t g_prev_ppe_bytes = 0;
static struct timespec g_prev_ts = {0, 0};

struct prev_if {
	char name[32];
	uint64_t rx;
	uint64_t tx;
};
static struct prev_if g_prev_ifs[64];
static int g_n_prev_ifs = 0;

static void sig_handler(int sig)
{
	(void)sig;
	g_running = 0;
}

static void write_sysfs(const char *path, const char *val)
{
	int fd = open(path, O_WRONLY);
	if (fd < 0)
		return;
	(void)write(fd, val, strlen(val));
	close(fd);
}

static void set_backlight(bool on)
{
	g_screen_on = on;
	if (on) {
		g_prev_buf_valid = false;
		if (g_fb_fd >= 0)
			(void)ioctl(g_fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);
		write_sysfs(FB_BLANK_PATH, "0");
		write_sysfs(BACKLIGHT_PATH, "1");
	} else {
		write_sysfs(BACKLIGHT_PATH, "0");
		if (g_fb_fd >= 0)
			(void)ioctl(g_fb_fd, FBIOBLANK, FB_BLANK_POWERDOWN);
		write_sysfs(FB_BLANK_PATH, "4");
	}
}

/* ==================== Framebuffer & Drawing Primitives ==================== */

static int fb_init(void)
{
	struct fb_var_screeninfo vinfo;
	struct fb_fix_screeninfo finfo;

	g_fb_fd = open(FB_DEV, O_RDWR);
	if (g_fb_fd < 0) {
		perror("open /dev/fb0");
		return -1;
	}
	if (ioctl(g_fb_fd, FBIOGET_FSCREENINFO, &finfo) < 0 ||
	    ioctl(g_fb_fd, FBIOGET_VSCREENINFO, &vinfo) < 0) {
		perror("fb ioctl");
		close(g_fb_fd);
		return -1;
	}
	g_fb_size = finfo.smem_len;
	g_fb = mmap(NULL, g_fb_size, PROT_READ | PROT_WRITE, MAP_SHARED, g_fb_fd, 0);
	if (g_fb == MAP_FAILED) {
		perror("mmap /dev/fb0");
		close(g_fb_fd);
		g_fb = NULL;
		return -1;
	}
	return 0;
}

static void fb_flush(void)
{
	int min_y = 0, max_y = SCREEN_H - 1;
	if (g_prev_buf_valid) {
		min_y = SCREEN_H;
		max_y = -1;
		for (int y = 0; y < SCREEN_H; y++) {
			if (memcmp(&g_buf[y * SCREEN_W], &g_prev_buf[y * SCREEN_W],
				   SCREEN_W * sizeof(uint16_t)) != 0) {
				if (y < min_y) min_y = y;
				max_y = y;
			}
		}
		if (max_y < min_y)
			return; /* Identical frame: skip SPI1 transfer completely */
	}

	memcpy(g_prev_buf, g_buf, sizeof(g_buf));
	g_prev_buf_valid = true;

	size_t off = (size_t)min_y * SCREEN_W * sizeof(uint16_t);
	size_t len = (size_t)(max_y - min_y + 1) * SCREEN_W * sizeof(uint16_t);

	if (g_fb_fd >= 0) {
		/* pwrite() only the dirty scanlines to minimize SPI1 contention with WS2812B LEDs */
		ssize_t n = pwrite(g_fb_fd, ((const uint8_t *)g_buf) + off, len, (off_t)off);
		if (n == (ssize_t)len)
			return;
	}
	if (g_fb)
		memcpy(((uint8_t *)g_fb) + off, ((const uint8_t *)g_buf) + off, len);
}

static inline void put_px(int x, int y, uint16_t col)
{
	if ((unsigned)x < SCREEN_W && (unsigned)y < SCREEN_H)
		g_buf[y * SCREEN_W + x] = col;
}

static inline void blend_px(int x, int y, uint16_t fg, uint8_t alpha)
{
	if ((unsigned)x >= SCREEN_W || (unsigned)y >= SCREEN_H || alpha == 0)
		return;
	if (alpha == 255) {
		g_buf[y * SCREEN_W + x] = fg;
		return;
	}
	uint16_t bg = g_buf[y * SCREEN_W + x];
	uint32_t fg_r = (fg >> 11) & 0x1F, fg_g = (fg >> 5) & 0x3F, fg_b = fg & 0x1F;
	uint32_t bg_r = (bg >> 11) & 0x1F, bg_g = (bg >> 5) & 0x3F, bg_b = bg & 0x1F;
	uint32_t inv = 255 - alpha;
	uint32_t r = (fg_r * alpha + bg_r * inv) / 255;
	uint32_t g = (fg_g * alpha + bg_g * inv) / 255;
	uint32_t b = (fg_b * alpha + bg_b * inv) / 255;
	g_buf[y * SCREEN_W + x] = (uint16_t)((r << 11) | (g << 5) | b);
}

static void fill_rect(int x, int y, int w, int h, uint16_t col)
{
	for (int j = y; j < y + h; j++) {
		if ((unsigned)j >= SCREEN_H)
			continue;
		for (int i = x; i < x + w; i++)
			if ((unsigned)i < SCREEN_W)
				g_buf[j * SCREEN_W + i] = col;
	}
}

static void fill_round_rect(int x, int y, int w, int h, int r, uint16_t col, uint16_t border)
{
	for (int j = 0; j < h; j++) {
		for (int i = 0; i < w; i++) {
			int dx = 0, dy = 0;
			if (i < r) dx = r - i;
			else if (i >= w - r) dx = i - (w - r - 1);
			if (j < r) dy = r - j;
			else if (j >= h - r) dy = j - (h - r - 1);
			int d2 = dx * dx + dy * dy;
			if (d2 > r * r)
				continue;
			bool is_edge = (i == 0 || j == 0 || i == w - 1 || j == h - 1 ||
					(dx > 0 && dy > 0 && d2 >= (r - 1) * (r - 1)));
			put_px(x + i, y + j, (border && is_edge) ? border : col);
		}
	}
}

static void fill_circle(int cx, int cy, int r, uint16_t col)
{
	for (int dy = -r; dy <= r; dy++)
		for (int dx = -r; dx <= r; dx++)
			if (dx * dx + dy * dy <= r * r)
				put_px(cx + dx, cy + dy, col);
}

static void draw_bar(int x, int y, int w, int h, double pct, uint16_t fill_col)
{
	if (pct < 0) pct = 0;
	if (pct > 100) pct = 100;
	fill_round_rect(x, y, w, h, h / 2, COL_BAR_BG, 0);
	int fw = (int)(w * pct / 100.0 + 0.5);
	if (fw >= 2)
		fill_round_rect(x, y, fw, h, h / 2, fill_col, 0);
}

/* UTF-8 decoder */
static uint32_t utf8_next(const char **p)
{
	const unsigned char *s = (const unsigned char *)*p;
	if (!*s)
		return 0;
	uint32_t cp;
	if (*s < 0x80) {
		cp = *s;
		*p += 1;
	} else if ((*s & 0xE0) == 0xC0) {
		cp = ((*s & 0x1F) << 6) | (s[1] & 0x3F);
		*p += 2;
	} else if ((*s & 0xF0) == 0xE0) {
		cp = ((*s & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
		*p += 3;
	} else if ((*s & 0xF8) == 0xF0) {
		cp = ((*s & 0x07) << 18) | ((s[1] & 0x3F) << 12) |
		     ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
		*p += 4;
	} else {
		cp = '?';
		*p += 1;
	}
	return cp;
}

static int draw_text(int x, int y, int px_size, uint16_t col, const char *text)
{
	if (!g_face || !text)
		return x;
	FT_Set_Pixel_Sizes(g_face, 0, px_size);
	int pen_x = x;
	int baseline = y + px_size - 2;
	const char *p = text;

	while (*p) {
		uint32_t cp = utf8_next(&p);
		if (!cp)
			break;
		if (FT_Load_Char(g_face, cp, FT_LOAD_RENDER))
			continue;
		FT_GlyphSlot g = g_face->glyph;
		int gx = pen_x + g->bitmap_left;
		int gy = baseline - g->bitmap_top;

		for (unsigned row = 0; row < g->bitmap.rows; row++) {
			for (unsigned col_i = 0; col_i < g->bitmap.width; col_i++) {
				uint8_t a = g->bitmap.buffer[row * g->bitmap.pitch + col_i];
				if (a)
					blend_px(gx + col_i, gy + row, col, a);
			}
		}
		pen_x += g->advance.x >> 6;
		if (pen_x >= SCREEN_W)
			break;
	}
	return pen_x;
}

static int measure_text(int px_size, const char *text)
{
	if (!g_face || !text)
		return 0;
	FT_Set_Pixel_Sizes(g_face, 0, px_size);
	int w = 0;
	const char *p = text;
	while (*p) {
		uint32_t cp = utf8_next(&p);
		if (!cp)
			break;
		if (FT_Load_Char(g_face, cp, FT_LOAD_DEFAULT))
			continue;
		w += g_face->glyph->advance.x >> 6;
	}
	return w;
}

static void draw_text_right(int rx, int y, int px_size, uint16_t col, const char *text)
{
	int w = measure_text(px_size, text);
	draw_text(rx - w, y, px_size, col, text);
}

/* ==================== Data Collectors ==================== */

static void format_rate(double bps, char *buf, size_t len)
{
	double Bps = bps / 8.0;
	if (Bps >= 1024.0 * 1024.0 * 100.0)
		snprintf(buf, len, "%.0fM/s", Bps / (1024.0 * 1024.0));
	else if (Bps >= 1024.0 * 1024.0)
		snprintf(buf, len, "%.1fM/s", Bps / (1024.0 * 1024.0));
	else if (Bps >= 1024.0)
		snprintf(buf, len, "%.0fK/s", Bps / 1024.0);
	else
		snprintf(buf, len, "%.0fB/s", Bps);
}

static void format_bytes(uint64_t b, char *buf, size_t len)
{
	if (b >= (1ULL << 30))
		snprintf(buf, len, "%.2f GB", (double)b / (double)(1ULL << 30));
	else if (b >= (1ULL << 20))
		snprintf(buf, len, "%.1f MB", (double)b / (double)(1ULL << 20));
	else if (b >= (1ULL << 10))
		snprintf(buf, len, "%.0f KB", (double)b / (double)(1ULL << 10));
	else
		snprintf(buf, len, "%llu B", (unsigned long long)b);
}

static void read_static_info(struct sys_state *st)
{
	strcpy(st->slot, "A");
	FILE *f = fopen("/proc/cmdline", "r");
	if (f) {
		char line[512] = "";
		if (fgets(line, sizeof(line), f)) {
			char *p = strstr(line, "ab_slot=");
			if (p && p[8] == 'b')
				strcpy(st->slot, "B");
		}
		fclose(f);
	}

	strcpy(st->serial, "-");
	f = fopen("/sys/firmware/devicetree/base/serial-number", "r");
	if (f) {
		char sn[64] = "";
		size_t n = fread(sn, 1, sizeof(sn) - 1, f);
		sn[n] = '\0';
		while (n > 0 && (sn[n - 1] == '\0' || isspace((unsigned char)sn[n - 1])))
			sn[--n] = '\0';
		if (n > 0)
			snprintf(st->serial, sizeof(st->serial), "%.24s", sn);
		fclose(f);
	}
}

static void collect_cpu_mem(struct sys_state *st)
{
	FILE *f = fopen("/proc/stat", "r");
	if (f) {
		unsigned long long u, n, s, id, io, irq, sirq, st_t;
		if (fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
			   &u, &n, &s, &id, &io, &irq, &sirq, &st_t) >= 4) {
			uint64_t idle = id + io;
			uint64_t total = u + n + s + id + io + irq + sirq + st_t;
			if (g_prev_cpu_total > 0 && total > g_prev_cpu_total) {
				uint64_t dt = total - g_prev_cpu_total;
				uint64_t di = idle - g_prev_cpu_idle;
				st->cpu_pct = 100.0 * (double)(dt - di) / (double)dt;
			}
			g_prev_cpu_idle = idle;
			g_prev_cpu_total = total;
		}
		fclose(f);
	}

	int max_temp = 0;
	for (int i = 0; i < 16; i++) {
		char path[64];
		snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/temp", i);
		f = fopen(path, "r");
		if (!f)
			continue;
		int t = 0;
		if (fscanf(f, "%d", &t) == 1 && t > max_temp)
			max_temp = t;
		fclose(f);
	}
	st->cpu_temp_c = max_temp / 1000;

	f = fopen("/proc/meminfo", "r");
	if (f) {
		char line[128];
		unsigned long mem_total = 0, mem_avail = 0;
		while (fgets(line, sizeof(line), f)) {
			if (sscanf(line, "MemTotal: %lu kB", &mem_total) == 1) continue;
			if (sscanf(line, "MemAvailable: %lu kB", &mem_avail) == 1) continue;
		}
		fclose(f);
		st->mem_total_mb = mem_total / 1024;
		st->mem_used_mb = (mem_total > mem_avail) ? (mem_total - mem_avail) / 1024 : 0;
	}

	f = fopen("/proc/uptime", "r");
	if (f) {
		double up = 0;
		if (fscanf(f, "%lf", &up) == 1)
			st->uptime_sec = (long)up;
		fclose(f);
	}

	f = fopen("/proc/sys/net/netfilter/nf_conntrack_count", "r");
	if (f) {
		(void)fscanf(f, "%d", &st->conntrack_cnt);
		fclose(f);
	}
}

static void find_prev_if(const char *name, uint64_t *rx, uint64_t *tx, bool *found)
{
	*found = false;
	for (int i = 0; i < g_n_prev_ifs; i++) {
		if (strcmp(g_prev_ifs[i].name, name) == 0) {
			*rx = g_prev_ifs[i].rx;
			*tx = g_prev_ifs[i].tx;
			*found = true;
			return;
		}
	}
}

static void update_prev_if(const char *name, uint64_t rx, uint64_t tx)
{
	for (int i = 0; i < g_n_prev_ifs; i++) {
		if (strcmp(g_prev_ifs[i].name, name) == 0) {
			g_prev_ifs[i].rx = rx;
			g_prev_ifs[i].tx = tx;
			return;
		}
	}
	if (g_n_prev_ifs < 64) {
		snprintf(g_prev_ifs[g_n_prev_ifs].name, sizeof(g_prev_ifs[0].name), "%.31s", name);
		g_prev_ifs[g_n_prev_ifs].rx = rx;
		g_prev_ifs[g_n_prev_ifs].tx = tx;
		g_n_prev_ifs++;
	}
}

static bool is_tracked_wan(const char *name)
{
	return strncmp(name, "pppoe-", 6) == 0 ||
	       strncmp(name, "wwan", 4) == 0 ||
	       strncmp(name, "rmnet", 5) == 0 ||
	       strncmp(name, "mhi_", 4) == 0 ||
	       strcmp(name, "wan") == 0;
}

static bool is_tracked_vpn(const char *name)
{
	return strncmp(name, "vpn", 3) == 0 ||
	       strncmp(name, "wg", 2) == 0 ||
	       strncmp(name, "tun", 3) == 0 ||
	       strcmp(name, "wana") == 0 ||
	       strcmp(name, "wanb") == 0 ||
	       strcmp(name, "wanc") == 0;
}

static bool is_lan_phys(const char *name)
{
	return strcmp(name, "lan0") == 0 ||
	       strcmp(name, "lan1") == 0 ||
	       strcmp(name, "lan2") == 0 ||
	       strcmp(name, "lan3") == 0 ||
	       strcmp(name, "lan4") == 0;
}

static int iface_group(const struct iface_stat *a)
{
	if (strncmp(a->name, "pppoe-", 6) == 0)
		return 0;
	if (!a->is_vpn)
		return 1; /* wwan0, rmnet*, mhi_* */
	if (strncmp(a->name, "wan", 3) == 0)
		return 2; /* wana, wanb, wanc */
	return 3; /* vpn0, vpn1, wg*, tun0 */
}

static int natcmp(const char *a, const char *b)
{
	while (*a && *b) {
		if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
			unsigned long na = strtoul(a, (char **)&a, 10);
			unsigned long nb = strtoul(b, (char **)&b, 10);
			if (na != nb)
				return (na < nb) ? -1 : 1;
		} else {
			if (*a != *b)
				return (unsigned char)*a - (unsigned char)*b;
			a++;
			b++;
		}
	}
	return (unsigned char)*a - (unsigned char)*b;
}

static int cmp_iface_stat(const void *pa, const void *pb)
{
	const struct iface_stat *a = (const struct iface_stat *)pa;
	const struct iface_stat *b = (const struct iface_stat *)pb;
	int ga = iface_group(a);
	int gb = iface_group(b);
	if (ga != gb)
		return ga - gb;
	const char *na = (strncmp(a->name, "pppoe-", 6) == 0) ? a->name + 6 : a->name;
	const char *nb = (strncmp(b->name, "pppoe-", 6) == 0) ? b->name + 6 : b->name;
	return natcmp(na, nb);
}

static void collect_network(struct sys_state *st, double dt)
{
	st->wan_rx_bps = st->wan_tx_bps = 0;
	st->lan_rx_bps = st->lan_tx_bps = 0;
	st->vpn_rx_bps = st->vpn_tx_bps = 0;
	st->led_bps[0] = st->led_bps[1] = st->led_bps[2] = 0;
	st->n_ifaces = 0;

	/* Gather IPv4 addresses via getifaddrs */
	struct ifaddrs *ifa_list = NULL;
	(void)getifaddrs(&ifa_list);

	FILE *f = fopen("/proc/net/dev", "r");
	if (f) {
		char line[512];
		(void)fgets(line, sizeof(line), f);
		(void)fgets(line, sizeof(line), f);

		double raw_wan_rx = 0, raw_wan_tx = 0;
		double phys_lan_rx = 0, phys_lan_tx = 0;

		while (fgets(line, sizeof(line), f)) {
			char *colon = strchr(line, ':');
			if (!colon)
				continue;
			*colon = '\0';
			char *name = line;
			while (*name == ' ') name++;

			unsigned long long rx_b, tx_b, d;
			if (sscanf(colon + 1,
				   "%llu %llu %llu %llu %llu %llu %llu %llu %llu",
				   &rx_b, &d, &d, &d, &d, &d, &d, &d, &tx_b) < 9)
				continue;

			uint64_t prx = 0, ptx = 0;
			bool found = false;
			find_prev_if(name, &prx, &ptx, &found);
			update_prev_if(name, rx_b, tx_b);

			double rx_bps = (found && dt > 0.05 && rx_b >= prx) ? (double)(rx_b - prx) * 8.0 / dt : 0.0;
			double tx_bps = (found && dt > 0.05 && tx_b >= ptx) ? (double)(tx_b - ptx) * 8.0 / dt : 0.0;

			for (int k = 0; k < 3; k++) {
				if (strcmp(name, g_led_dev[k]) == 0)
					st->led_bps[k] = rx_bps + tx_bps;
			}

			if (strncmp(name, "pppoe-", 6) == 0) {
				st->wan_rx_bps += rx_bps;
				st->wan_tx_bps += tx_bps;
			} else if (strncmp(name, "wwan", 4) == 0 || strncmp(name, "rmnet", 5) == 0 || strncmp(name, "mhi_", 4) == 0) {
				st->wan_rx_bps += rx_bps;
				st->wan_tx_bps += tx_bps;
			} else if (strcmp(name, "wan") == 0) {
				raw_wan_rx = rx_bps;
				raw_wan_tx = tx_bps;
			} else if (strcmp(name, "br-lan") == 0 || strcmp(name, "lan") == 0) {
				st->lan_rx_bps += rx_bps;
				st->lan_tx_bps += tx_bps;
			} else if (is_lan_phys(name)) {
				phys_lan_rx += rx_bps;
				phys_lan_tx += tx_bps;
			} else if (is_tracked_vpn(name)) {
				st->vpn_rx_bps += rx_bps;
				st->vpn_tx_bps += tx_bps;
			}

			bool want = is_tracked_wan(name) || is_tracked_vpn(name);
			if (want && strcmp(name, "wan") != 0 && st->n_ifaces < MAX_IFACES) {
				struct iface_stat *ifs = &st->ifaces[st->n_ifaces++];
				memset(ifs, 0, sizeof(*ifs));
				snprintf(ifs->name, sizeof(ifs->name), "%.31s", name);
				ifs->rx_bytes = rx_b;
				ifs->tx_bytes = tx_b;
				ifs->rx_bps = rx_bps;
				ifs->tx_bps = tx_bps;
				ifs->is_vpn = is_tracked_vpn(name);
				ifs->is_wan = !ifs->is_vpn;

				/* Check operstate/flags & IPv4 */
				for (struct ifaddrs *ifa = ifa_list; ifa; ifa = ifa->ifa_next) {
					if (!ifa->ifa_name || strcmp(ifa->ifa_name, name) != 0)
						continue;
					if (ifa->ifa_flags & IFF_UP)
						ifs->up = true;
					if (ifa->ifa_addr && ifa->ifa_addr->sa_family == AF_INET) {
						struct sockaddr_in *sin = (struct sockaddr_in *)ifa->ifa_addr;
						inet_ntop(AF_INET, &sin->sin_addr, ifs->ip, sizeof(ifs->ip));
					}
				}
			}
		}
		fclose(f);

		/* PPE hardware-offloaded packets are accounted on physical MACs (wan/lan0..4) */
		if (raw_wan_rx > st->wan_rx_bps)
			st->wan_rx_bps = raw_wan_rx;
		if (raw_wan_tx > st->wan_tx_bps)
			st->wan_tx_bps = raw_wan_tx;
		if (phys_lan_rx > st->lan_rx_bps)
			st->lan_rx_bps = phys_lan_rx;
		if (phys_lan_tx > st->lan_tx_bps)
			st->lan_tx_bps = phys_lan_tx;
	}

	if (st->n_ifaces > 1)
		qsort(st->ifaces, (size_t)st->n_ifaces, sizeof(st->ifaces[0]), cmp_iface_stat);

	if (ifa_list)
		freeifaddrs(ifa_list);
}

static void collect_ppe(struct sys_state *st, double dt)
{
	memset(&st->ppe, 0, sizeof(st->ppe));

	FILE *f = fopen("/sys/kernel/debug/ppe/offload", "r");
	if (!f)
		return;
	st->ppe.available = true;
	char key[64];
	unsigned int val;
	while (fscanf(f, "%63s %u", key, &val) == 2) {
		if (strcmp(key, "offloaded") == 0) st->ppe.offloaded = val;
		else if (strcmp(key, "reinstalled") == 0) st->ppe.reinstalled = val;
		else if (strcmp(key, "live_entries") == 0) st->ppe.live_entries = val;
	}
	fclose(f);

	f = fopen("/sys/kernel/debug/ppe/flows", "r");
	if (f) {
		char line[256];
		(void)fgets(line, sizeof(line), f); /* header */
		uint64_t pkts = 0, bytes = 0;
		while (fgets(line, sizeof(line), f)) {
			unsigned int idx, proto, fwd, age, host;
			char fam[16];
			unsigned long long p, b;
			if (sscanf(line, "%u %15s %u %u %u %u %llu %llu",
				   &idx, fam, &proto, &fwd, &age, &host, &p, &b) == 8) {
				pkts += p;
				bytes += b;
			}
		}
		fclose(f);
		st->ppe.hw_packets = pkts;
		st->ppe.hw_bytes = bytes;
		if (g_prev_ppe_bytes > 0 && bytes >= g_prev_ppe_bytes && dt > 0.05)
			st->ppe.hw_bps = (double)(bytes - g_prev_ppe_bytes) * 8.0 / dt;
		g_prev_ppe_bytes = bytes;
	}
}

/* ==================== RGB LED Throughput Coloring (Kernel netdev Trigger) ==================== */

static int read_sysfs_int(const char *path)
{
	char buf[32] = "";
	int fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	return atoi(buf);
}

static bool netdev_exists(const char *dev)
{
	char path[128];
	snprintf(path, sizeof(path), "/sys/class/net/%s", dev);
	struct stat st;
	return stat(path, &st) == 0;
}

static void setup_netdev_trigger(const char *led, const char *dev)
{
	char path[128], val[32];
	snprintf(path, sizeof(path), "/sys/class/leds/%s/multi_intensity", led);
	snprintf(val, sizeof(val), "%u %u %u", g_white_r, g_white_g, g_white_b);
	write_sysfs(path, val);

	snprintf(path, sizeof(path), "/sys/class/leds/%s/trigger", led);
	write_sysfs(path, "netdev");

	snprintf(path, sizeof(path), "/sys/class/leds/%s/device_name", led);
	write_sysfs(path, dev);

	snprintf(path, sizeof(path), "/sys/class/leds/%s/link", led);
	write_sysfs(path, "1");

	snprintf(path, sizeof(path), "/sys/class/leds/%s/rx", led);
	write_sysfs(path, "1");

	snprintf(path, sizeof(path), "/sys/class/leds/%s/tx", led);
	write_sysfs(path, "1");

	snprintf(path, sizeof(path), "/sys/class/leds/%s/interval", led);
	snprintf(val, sizeof(val), "%d", g_led_interval);
	write_sysfs(path, val);
}

static void set_led_color(struct rgb_led_state *ls, uint8_t r, uint8_t g, uint8_t b, bool active)
{
	if (active)
		ls->idle_ticks = 0;
	else if (ls->idle_ticks < 10)
		ls->idle_ticks++;

	if (ls->initialized && ls->last_r == r && ls->last_g == g && ls->last_b == b)
		return;

	char path[128], val[32];
	snprintf(path, sizeof(path), "/sys/class/leds/%s/multi_intensity", ls->sysfs_name);
	snprintf(val, sizeof(val), "%u %u %u", r, g, b);
	write_sysfs(path, val);

	/* NEVER write brightness on an actively blinking netdev LED because kernel
	 * brightness_store() calls led_stop_software_blink() and interrupts the blink!
	 * Only refresh brightness for non-netdev LEDs or truly idle netdev LEDs. */
	if (!ls->is_netdev || ls->idle_ticks >= 2) {
		snprintf(path, sizeof(path), "/sys/class/leds/%s/brightness", ls->sysfs_name);
		int cur_br = read_sysfs_int(path);
		if (cur_br > 0) {
			snprintf(val, sizeof(val), "%d", cur_br);
			write_sysfs(path, val);
		}
	}

	ls->last_r = r;
	ls->last_g = g;
	ls->last_b = b;
	ls->initialized = true;
}

static void init_rgb_leds(void)
{
	if (!g_led_enabled)
		return;
	if (g_led_brightness < 1) g_led_brightness = 1;
	if (g_led_brightness > 100) g_led_brightness = 100;
	if (g_led_interval < 30) g_led_interval = 30;

	char val[32];
	snprintf(val, sizeof(val), "%d", g_led_brightness);
	write_sysfs(LED_GLOBAL_BR, val);

	/* Power LED: steady calibrated white by default */
	snprintf(val, sizeof(val), "%u %u %u", g_white_r, g_white_g, g_white_b);
	write_sysfs("/sys/class/leds/rgb:power/multi_intensity", val);
	write_sysfs("/sys/class/leds/rgb:power/trigger", "default-on");
	write_sysfs("/sys/class/leds/rgb:power/brightness", "255");
	g_led_power.last_r = g_white_r;
	g_led_power.last_g = g_white_g;
	g_led_power.last_b = g_white_b;
	g_led_power.initialized = true;

	/* Resolve fallbacks if configured devices do not exist */
	if (!netdev_exists(g_led_dev[0]))
		snprintf(g_led_dev[0], sizeof(g_led_dev[0]), "%s", "wan");
	if (!netdev_exists(g_led_dev[1]))
		snprintf(g_led_dev[1], sizeof(g_led_dev[1]), "%s", netdev_exists("lan0") ? "lan0" : "lan");
	if (!netdev_exists(g_led_dev[2]))
		snprintf(g_led_dev[2], sizeof(g_led_dev[2]), "%s", netdev_exists("wana") ? "wana" : "lan");

	setup_netdev_trigger("rgb:wan", g_led_dev[0]);
	setup_netdev_trigger("rgb:wlan", g_led_dev[1]);
	setup_netdev_trigger("rgb:indicator", g_led_dev[2]);
}

/* Map load ratio [0..1] to smooth white-balanced RGB gradient:
 * 0.00..0.02 -> calibrated neutral white (g_white_r, g_white_g, g_white_b)
 * 0.02..0.35 -> white -> balanced green
 * 0.35..0.70 -> green -> warm yellow/orange
 * 0.70..1.00 -> yellow/orange -> red
 */
static void rate_to_rgb(double mbps, double max_mbps, uint8_t *r, uint8_t *g, uint8_t *b)
{
	double ratio = (max_mbps > 0.1) ? (mbps / max_mbps) : 0.0;
	if (ratio < 0.0) ratio = 0.0;
	if (ratio > 1.0) ratio = 1.0;

	double wr = g_white_r, wg = g_white_g, wb = g_white_b;
	double g_peak = wg * 1.6;
	if (g_peak > 255.0) g_peak = 255.0;
	double r_peak = wr * 1.4;
	if (r_peak > 255.0) r_peak = 255.0;

	if (ratio < 0.02) {
		*r = g_white_r; *g = g_white_g; *b = g_white_b;
	} else if (ratio < 0.35) {
		double t = (ratio - 0.02) / 0.33;
		*r = (uint8_t)(wr * (1.0 - t));
		*g = (uint8_t)(wg + (g_peak - wg) * t);
		*b = (uint8_t)(wb * (1.0 - t));
	} else if (ratio < 0.70) {
		double t = (ratio - 0.35) / 0.35;
		*r = (uint8_t)(r_peak * t);
		*g = (uint8_t)(g_peak * (1.0 - 0.35 * t));
		*b = 0;
	} else {
		double t = (ratio - 0.70) / 0.30;
		*r = (uint8_t)(r_peak + (255.0 - r_peak) * t);
		*g = (uint8_t)(g_peak * 0.65 * (1.0 - t));
		*b = 0;
	}
}

static void update_rgb_leds(const struct sys_state *st)
{
	if (!g_led_enabled)
		return;
	uint8_t r, g, b;

	rate_to_rgb(st->led_bps[0] / 1e6, g_wan_max_mbps, &r, &g, &b);
	set_led_color(&g_led_wan, r, g, b, st->led_bps[0] > 0.0);

	rate_to_rgb(st->led_bps[1] / 1e6, g_wan_max_mbps, &r, &g, &b);
	set_led_color(&g_led_lan, r, g, b, st->led_bps[1] > 0.0);

	rate_to_rgb(st->led_bps[2] / 1e6, g_wan_max_mbps, &r, &g, &b);
	set_led_color(&g_led_vpn, r, g, b, st->led_bps[2] > 0.0);

	/* Power LED: red warning if CPU temp >= 80C, amber on Slot B, calibrated white on Slot A */
	if (st->cpu_temp_c >= 80)
		set_led_color(&g_led_power, 255, 15, 10, false);
	else if (st->slot[0] == 'B')
		set_led_color(&g_led_power, 220, 95, 10, false);
	else
		set_led_color(&g_led_power, g_white_r, g_white_g, g_white_b, false);
}

/* ==================== UI Page Renderers ==================== */

static void draw_header(const char *title, const struct sys_state *st)
{
	fill_rect(0, 0, SCREEN_W, 30, COL_HEADER);
	fill_rect(0, 30, SCREEN_W, 1, COL_BORDER);

	draw_text(8, 6, 16, COL_TEXT, title);

	/* Slot badge */
	uint16_t scol = (st->slot[0] == 'B') ? COL_ORANGE : COL_CYAN;
	fill_round_rect(142, 6, 20, 18, 4, scol, 0);
	draw_text(147, 7, 13, COL_BG, st->slot);

	/* Clock HH:MM */
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	char clk[16];
	snprintf(clk, sizeof(clk), "%02d:%02d", tm.tm_hour, tm.tm_min);
	draw_text_right(SCREEN_W - 8, 7, 15, COL_MUTED, clk);

	/* Page indicator dots at bottom */
	int dot_y = SCREEN_H - 9;
	int start_x = SCREEN_W / 2 - (NUM_PAGES * 12) / 2 + 6;
	for (int i = 0; i < NUM_PAGES; i++)
		fill_circle(start_x + i * 12, dot_y, (i == g_page) ? 3 : 2,
			    (i == g_page) ? COL_CYAN : COL_BORDER);
}

static void render_overview(const struct sys_state *st)
{
	draw_header("系统总览", st);
	char buf[64];

	/* Card 1: CPU */
	fill_round_rect(6, 36, 111, 66, 8, COL_CARD, COL_BORDER);
	draw_text(14, 42, 13, COL_MUTED, "CPU 负载");
	snprintf(buf, sizeof(buf), "%.0f%%", st->cpu_pct);
	uint16_t ccol = st->cpu_pct > 80 ? COL_RED : (st->cpu_pct > 50 ? COL_YELLOW : COL_GREEN);
	draw_text(14, 59, 20, ccol, buf);
	snprintf(buf, sizeof(buf), "%d℃", st->cpu_temp_c);
	draw_text_right(110, 64, 14, st->cpu_temp_c >= 75 ? COL_RED : COL_ORANGE, buf);
	draw_bar(14, 88, 95, 6, st->cpu_pct, ccol);

	/* Card 2: Memory */
	fill_round_rect(123, 36, 111, 66, 8, COL_CARD, COL_BORDER);
	draw_text(131, 42, 13, COL_MUTED, "内存占用");
	double mpct = st->mem_total_mb ? (100.0 * st->mem_used_mb / st->mem_total_mb) : 0;
	snprintf(buf, sizeof(buf), "%lluM", (unsigned long long)st->mem_used_mb);
	draw_text(131, 59, 20, COL_CYAN, buf);
	snprintf(buf, sizeof(buf), "/%lluM", (unsigned long long)st->mem_total_mb);
	draw_text_right(227, 65, 12, COL_MUTED, buf);
	draw_bar(131, 88, 95, 6, mpct, COL_CYAN);

	/* Card 3: Download */
	fill_round_rect(6, 108, 111, 56, 8, COL_CARD, COL_BORDER);
	draw_text(14, 114, 13, COL_MUTED, "总下载 ↓");
	format_rate(st->wan_rx_bps, buf, sizeof(buf));
	draw_text(14, 133, 19, COL_GREEN, buf);

	/* Card 4: Upload */
	fill_round_rect(123, 108, 111, 56, 8, COL_CARD, COL_BORDER);
	draw_text(131, 114, 13, COL_MUTED, "总上传 ↑");
	format_rate(st->wan_tx_bps, buf, sizeof(buf));
	draw_text(131, 133, 19, COL_PURPLE, buf);

	/* Bottom info card */
	fill_round_rect(6, 170, 228, 52, 8, COL_CARD, COL_BORDER);
	long d = st->uptime_sec / 86400;
	long h = (st->uptime_sec % 86400) / 3600;
	long m = (st->uptime_sec % 3600) / 60;
	snprintf(buf, sizeof(buf), "运行 %ld天 %ld时%ld分", d, h, m);
	draw_text(14, 176, 13, COL_TEXT, buf);
	snprintf(buf, sizeof(buf), "连接 %d", st->conntrack_cnt);
	draw_text_right(226, 176, 13, COL_YELLOW, buf);

	snprintf(buf, sizeof(buf), "SN: %s", st->serial);
	draw_text(14, 198, 12, COL_MUTED, buf);
}

static void render_multiwan(const struct sys_state *st)
{
	draw_header("多拨与网络", st);

	if (st->n_ifaces == 0) {
		fill_round_rect(12, 80, 216, 60, 8, COL_CARD, COL_BORDER);
		draw_text(58, 102, 16, COL_MUTED, "无活跃网络接口");
		return;
	}

	int max_scroll = st->n_ifaces > NET_VISIBLE ? (st->n_ifaces - NET_VISIBLE) : 0;
	if (g_net_scroll > max_scroll)
		g_net_scroll = max_scroll;
	if (g_net_scroll < 0)
		g_net_scroll = 0;

	int count = st->n_ifaces - g_net_scroll;
	if (count > NET_VISIBLE)
		count = NET_VISIBLE;

	bool has_bar = (st->n_ifaces > NET_VISIBLE);
	int card_w = has_bar ? 221 : 228;
	int rate_rx = has_bar ? 222 : 228;

	for (int i = 0; i < count; i++) {
		const struct iface_stat *ifs = &st->ifaces[g_net_scroll + i];
		int y = 36 + i * 31;
		fill_round_rect(6, y, card_w, 27, 6, COL_CARD, COL_BORDER);

		/* Online dot */
		fill_circle(16, y + 13, 4, ifs->up ? COL_GREEN : COL_RED);

		/* Short display name */
		const char *disp = ifs->name;
		if (strncmp(disp, "pppoe-", 6) == 0)
			disp += 6;
		draw_text(26, y + 6, 14, ifs->is_vpn ? COL_PURPLE : COL_TEXT, disp);

		/* Rates */
		char rx[24], tx[24], rate[56];
		format_rate(ifs->rx_bps, rx, sizeof(rx));
		format_rate(ifs->tx_bps, tx, sizeof(tx));
		snprintf(rate, sizeof(rate), "↓%s ↑%s", rx, tx);
		draw_text_right(rate_rx, y + 7, 12, COL_CYAN, rate);
	}

	/* Vertical scrollbar when more than 6 interfaces exist */
	if (has_bar) {
		int track_y = 36, track_h = 182;
		fill_round_rect(232, track_y, 4, track_h, 2, COL_BAR_BG, 0);
		int thumb_h = (track_h * NET_VISIBLE) / st->n_ifaces;
		if (thumb_h < 20)
			thumb_h = 20;
		int thumb_y = track_y + ((track_h - thumb_h) * g_net_scroll) / max_scroll;
		fill_round_rect(232, thumb_y, 4, thumb_h, 2, COL_CYAN, 0);
	}
}

static void render_ppe(const struct sys_state *st)
{
	draw_header("PPE 硬件卸载", st);
	char buf[64];

	if (!st->ppe.available) {
		fill_round_rect(10, 64, 220, 96, 8, COL_CARD, COL_BORDER);
		draw_text(38, 86, 16, COL_YELLOW, "未检测到 PPE 节点");
		draw_text(24, 116, 12, COL_MUTED, "/sys/kernel/debug/ppe/offload");
		draw_text(52, 136, 12, COL_MUTED, "请确认已启用硬件卸载");
		return;
	}

	/* Top 2 cards: live flows & hw rate */
	fill_round_rect(6, 36, 111, 68, 8, COL_CARD, COL_BORDER);
	draw_text(14, 42, 13, COL_MUTED, "活跃硬件流");
	snprintf(buf, sizeof(buf), "%u", st->ppe.live_entries);
	draw_text(14, 62, 24, COL_GREEN, buf);

	fill_round_rect(123, 36, 111, 68, 8, COL_CARD, COL_BORDER);
	draw_text(131, 42, 13, COL_MUTED, "卸载速率");
	format_rate(st->ppe.hw_bps, buf, sizeof(buf));
	draw_text(131, 64, 19, COL_CYAN, buf);

	/* Details card */
	fill_round_rect(6, 110, 228, 110, 8, COL_CARD, COL_BORDER);

	draw_text(16, 120, 14, COL_MUTED, "累计卸载流");
	snprintf(buf, sizeof(buf), "%u", st->ppe.offloaded);
	draw_text_right(224, 120, 14, COL_TEXT, buf);

	draw_text(16, 144, 14, COL_MUTED, "重装次数");
	snprintf(buf, sizeof(buf), "%u", st->ppe.reinstalled);
	draw_text_right(224, 144, 14, COL_YELLOW, buf);

	draw_text(16, 168, 14, COL_MUTED, "硬件转发流量");
	format_bytes(st->ppe.hw_bytes, buf, sizeof(buf));
	draw_text_right(224, 168, 14, COL_GREEN, buf);

	draw_text(16, 192, 14, COL_MUTED, "硬件转发包数");
	snprintf(buf, sizeof(buf), "%llu", (unsigned long long)st->ppe.hw_packets);
	draw_text_right(224, 192, 14, COL_CYAN, buf);
}

static const char *g_actions[NUM_ACTIONS] = {
	"切换 A/B 分区重启",
	"重拨全部 WAN 口",
	"重启网络服务",
	"重启路由器",
	"立即息屏",
};

static void execute_action(int idx)
{
	switch (idx) {
	case 0:
		snprintf(g_toast, sizeof(g_toast), "正在切换 A/B 分区...");
		g_toast_ts = time(NULL);
		(void)system("/usr/sbin/ab-ctl switch -r >/dev/null 2>&1 &");
		break;
	case 1:
		snprintf(g_toast, sizeof(g_toast), "正在重拨全部 WAN 口...");
		g_toast_ts = time(NULL);
		(void)system("for i in wan wan1 wan2 wan3 wan4 wan5; do ifup $i 2>/dev/null; done &");
		break;
	case 2:
		snprintf(g_toast, sizeof(g_toast), "正在重启网络服务...");
		g_toast_ts = time(NULL);
		(void)system("/etc/init.d/network restart >/dev/null 2>&1 &");
		break;
	case 3:
		snprintf(g_toast, sizeof(g_toast), "正在重启路由器...");
		g_toast_ts = time(NULL);
		(void)system("reboot &");
		break;
	case 4:
		set_backlight(false);
		break;
	}
}

static void render_actions(const struct sys_state *st)
{
	draw_header("快捷操作", st);
	time_t now = time(NULL);
	if (g_confirm_idx >= 0 && now - g_confirm_ts > 4)
		g_confirm_idx = -1;

	for (int i = 0; i < NUM_ACTIONS; i++) {
		int y = 36 + i * 36;
		bool sel = (i == g_action_sel);
		bool conf = (i == g_confirm_idx);
		uint16_t bg = conf ? rgb565(90, 28, 28) : (sel ? COL_CARD_SEL : COL_CARD);
		uint16_t bd = conf ? COL_RED : (sel ? COL_CYAN : COL_BORDER);
		fill_round_rect(8, y, 224, 31, 7, bg, bd);

		if (conf) {
			draw_text(18, y + 7, 14, COL_YELLOW, "再按确认执行!");
		} else {
			draw_text(18, y + 7, 14, sel ? COL_TEXT : COL_MUTED, g_actions[i]);
		}
	}

	if (g_toast[0] && now - g_toast_ts <= 3) {
		fill_round_rect(12, 200, 216, 24, 6, COL_CYAN, 0);
		draw_text(22, 204, 13, COL_BG, g_toast);
	}
}

static void render_frame(const struct sys_state *st)
{
	if (!g_screen_on)
		return;
	fill_rect(0, 0, SCREEN_W, SCREEN_H, COL_BG);
	switch (g_page) {
	case 0: render_overview(st); break;
	case 1: render_multiwan(st); break;
	case 2: render_ppe(st); break;
	case 3: render_actions(st); break;
	}
	fb_flush();
}

/* ==================== Input Handling ==================== */

static void handle_key(uint16_t code, const struct sys_state *st)
{
	g_last_input = time(NULL);
	if (!g_screen_on) {
		set_backlight(true);
		render_frame(st);
		return;
	}

	switch (code) {
	case KEY_LEFT:
		g_page = (g_page + NUM_PAGES - 1) % NUM_PAGES;
		g_confirm_idx = -1;
		break;
	case KEY_RIGHT:
		g_page = (g_page + 1) % NUM_PAGES;
		g_confirm_idx = -1;
		break;
	case KEY_UP:
		if (g_page == 1 && g_net_scroll > 0) {
			g_net_scroll--;
		} else if (g_page == 3) {
			g_action_sel = (g_action_sel + NUM_ACTIONS - 1) % NUM_ACTIONS;
			g_confirm_idx = -1;
		}
		break;
	case KEY_DOWN:
		if (g_page == 1 && st->n_ifaces > NET_VISIBLE &&
		    g_net_scroll < st->n_ifaces - NET_VISIBLE) {
			g_net_scroll++;
		} else if (g_page == 3) {
			g_action_sel = (g_action_sel + 1) % NUM_ACTIONS;
			g_confirm_idx = -1;
		}
		break;
	case KEY_ENTER:
		if (g_page == 3) {
			if (g_action_sel == 4) {
				execute_action(4);
				return;
			}
			if (g_confirm_idx == g_action_sel) {
				g_confirm_idx = -1;
				execute_action(g_action_sel);
			} else {
				g_confirm_idx = g_action_sel;
				g_confirm_ts = time(NULL);
			}
		} else {
			g_page = (g_page + 1) % NUM_PAGES;
		}
		break;
	}
	render_frame(st);
}

int main(int argc, char **argv)
{
	int opt;
	while ((opt = getopt(argc, argv, "s:c:L:B:C:I:1:2:3:W:N:V:")) != -1) {
		switch (opt) {
		case 's': g_sleep_timeout = atoi(optarg); break;
		case 'c': g_auto_cycle = atoi(optarg); break;
		case 'L': g_led_enabled = atoi(optarg); break;
		case 'B': g_led_brightness = atoi(optarg); break;
		case 'C': {
			unsigned int wr, wg, wb;
			if (sscanf(optarg, "%u %u %u", &wr, &wg, &wb) == 3) {
				g_white_r = wr > 255 ? 255 : (uint8_t)wr;
				g_white_g = wg > 255 ? 255 : (uint8_t)wg;
				g_white_b = wb > 255 ? 255 : (uint8_t)wb;
			}
			break;
		}
		case 'I': g_led_interval = atoi(optarg); break;
		case '1': snprintf(g_led_dev[0], sizeof(g_led_dev[0]), "%.31s", optarg); break;
		case '2': snprintf(g_led_dev[1], sizeof(g_led_dev[1]), "%.31s", optarg); break;
		case '3': snprintf(g_led_dev[2], sizeof(g_led_dev[2]), "%.31s", optarg); break;
		case 'W': g_wan_max_mbps = atof(optarg); break;
		case 'N': g_lan_max_mbps = atof(optarg); break;
		case 'V': g_vpn_max_mbps = atof(optarg); break;
		}
	}

	signal(SIGINT, sig_handler);
	signal(SIGTERM, sig_handler);

	if (fb_init() < 0)
		return 1;

	if (FT_Init_FreeType(&g_ft) || FT_New_Face(g_ft, FONT_PATH, 0, &g_face)) {
		fprintf(stderr, "Failed to load font %s\n", FONT_PATH);
		return 1;
	}

	int in_fd = open(INPUT_DEV, O_RDONLY | O_NONBLOCK);
	set_backlight(true);
	init_rgb_leds();

	struct sys_state st;
	memset(&st, 0, sizeof(st));
	read_static_info(&st);
	clock_gettime(CLOCK_MONOTONIC, &g_prev_ts);
	g_last_input = time(NULL);
	time_t last_cycle = g_last_input;

	collect_cpu_mem(&st);
	collect_network(&st, 1.0);
	collect_ppe(&st, 1.0);
	update_rgb_leds(&st);
	render_frame(&st);

	while (g_running) {
		struct pollfd pfd = { .fd = in_fd, .events = POLLIN };
		int ret = (in_fd >= 0) ? poll(&pfd, 1, 1000) : (sleep(1), 0);

		if (ret > 0 && (pfd.revents & POLLIN)) {
			struct input_event ev;
			while (read(in_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
				if (ev.type == EV_KEY && ev.value == 1)
					handle_key(ev.code, &st);
			}
			continue;
		}

		struct timespec now_ts;
		clock_gettime(CLOCK_MONOTONIC, &now_ts);
		double dt = (now_ts.tv_sec - g_prev_ts.tv_sec) +
			    (now_ts.tv_nsec - g_prev_ts.tv_nsec) / 1e9;
		if (dt >= 0.9) {
			g_prev_ts = now_ts;
			collect_cpu_mem(&st);
			collect_network(&st, dt);
			collect_ppe(&st, dt);
			update_rgb_leds(&st);

			time_t now = time(NULL);
			if (g_sleep_timeout > 0 && g_screen_on &&
			    now - g_last_input >= g_sleep_timeout)
				set_backlight(false);

			if (g_auto_cycle > 0 && g_screen_on && g_page != 3 &&
			    now - last_cycle >= g_auto_cycle) {
				g_page = (g_page + 1) % 3;
				last_cycle = now;
			}

			render_frame(&st);
		}
	}

	if (in_fd >= 0) close(in_fd);
	FT_Done_Face(g_face);
	FT_Done_FreeType(g_ft);
	if (g_fb) munmap(g_fb, g_fb_size);
	if (g_fb_fd >= 0) close(g_fb_fd);
	return 0;
}
