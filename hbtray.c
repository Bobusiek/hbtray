// hbtray - a very lightweight tray icon showing headphone battery level.
// SPDX-License-Identifier: MIT
// BlueZ (org.bluez.Battery1) -> StatusNotifierItem (KDE/Plasma tray).
// No polling for Bluetooth: everything is driven by D-Bus signals (sd-bus from libsystemd).
//
// Also supports SteelSeries Arctis Nova 5 / 5X on the 2.4 GHz USB dongle (hidraw).
// Options: --any  also show other battery devices (gamepads, mice...)
// Env:     HBTRAY_BLUEZ_BUS=session  (testing only, with a fake BlueZ)

#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <systemd/sd-device.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>

#define SNI_PATH  "/StatusNotifierItem"
#define SNI_IFACE "org.kde.StatusNotifierItem"
#define WATCHER   "org.kde.StatusNotifierWatcher"

static sd_bus *sys, *ses;
static char sni_name[64];
static int opt_any;

// Current state
static int cur_pct = -1;          // -1 = none/disconnected
static int cur_chg = 0;           // charging
static char cur_alias[1024] = "";
static int bt_pct = -1;  static char bt_alias[1024] = "";      // from BlueZ
static int hid_pct = -1; static int hid_chg = 0;              // from the 2.4 GHz dongle

// ---------- render digits into a pixmap (ARGB32, big-endian) ----------
static const uint8_t FONT[11][5] = { // 3x5, bits: 0b100 = left column
	{7,5,5,5,7},{2,6,2,2,7},{7,1,7,4,7},{7,1,7,1,7},{5,5,7,1,1},
	{7,4,7,1,7},{7,4,7,5,7},{7,1,1,1,1},{7,5,7,5,7},{7,5,7,1,7},
	{0,0,0,0,0},
};
static const int SIZES[] = {22, 32, 64};
#define NSIZES 3
static uint8_t *pix[NSIZES];

static void put(uint8_t *buf, int size, int x, int y, uint32_t argb) {
	if (x < 0 || y < 0 || x >= size || y >= size) return;
	uint8_t *p = buf + 4 * (y * size + x);
	p[0] = argb >> 24; p[1] = argb >> 16; p[2] = argb >> 8; p[3] = argb;
}

static void render(uint8_t *buf, int size, int pct) {
	memset(buf, 0, 4 * size * size);
	char txt[4];
	int n = snprintf(txt, sizeof txt, "%d", pct > 100 ? 100 : pct);
	int s = size / (4 * n - 1);
	if (5 * s > size) s = size / 5;
	if (s < 1) s = 1;
	int w = s * (4 * n - 1), h = 5 * s;
	int ox = (size - w) / 2, oy = (size - h) / 2;
	uint32_t col = cur_chg ? 0xFF40C0FF : pct <= 15 ? 0xFFFF4040 : pct <= 35 ? 0xFFFFC020 : 0xFF40E060;
	int ol = s >= 3 ? 2 : 1; // outline, so it is readable on light and dark panels
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < n; i++) {
			const uint8_t *g = FONT[txt[i] - '0'];
			for (int r = 0; r < 5; r++)
				for (int c = 0; c < 3; c++) {
					if (!(g[r] & (4 >> c))) continue;
					int x0 = ox + i * 4 * s + c * s, y0 = oy + r * s;
					for (int y = 0; y < s; y++)
						for (int x = 0; x < s; x++) {
							if (pass == 0) {
								for (int dy = -ol; dy <= ol; dy++)
									for (int dx = -ol; dx <= ol; dx++)
										put(buf, size, x0 + x + dx, y0 + y + dy, 0xC0000000);
							} else
								put(buf, size, x0 + x, y0 + y, col);
						}
				}
		}
}

// ---------- StatusNotifierItem ----------
static int append_pixmaps(sd_bus_message *m) {
	int r = sd_bus_message_open_container(m, 'a', "(iiay)");
	if (r < 0) return r;
	if (cur_pct >= 0)
		for (int i = 0; i < NSIZES; i++) {
			if ((r = sd_bus_message_open_container(m, 'r', "iiay")) < 0) return r;
			if ((r = sd_bus_message_append(m, "ii", SIZES[i], SIZES[i])) < 0) return r;
			if ((r = sd_bus_message_append_array(m, 'y', pix[i], 4 * SIZES[i] * SIZES[i])) < 0) return r;
			if ((r = sd_bus_message_close_container(m)) < 0) return r;
		}
	return sd_bus_message_close_container(m);
}

static void tip_text(char *buf, size_t len) {
	if (cur_pct >= 0) snprintf(buf, len, "🎧 %d%%%s", cur_pct, cur_chg ? " ⚡ charging" : "");
	else snprintf(buf, len, "🎧 disconnected");
}

static int prop_get(sd_bus *bus, const char *path, const char *iface, const char *prop,
                    sd_bus_message *reply, void *ud, sd_bus_error *err) {
	(void)bus; (void)path; (void)iface; (void)ud; (void)err;
	char tip[160];
	if (!strcmp(prop, "Category")) return sd_bus_message_append(reply, "s", "Hardware");
	if (!strcmp(prop, "Id")) return sd_bus_message_append(reply, "s", "hbtray");
	if (!strcmp(prop, "Title")) { tip_text(tip, sizeof tip); return sd_bus_message_append(reply, "s", tip); }
	if (!strcmp(prop, "Status")) return sd_bus_message_append(reply, "s",
		cur_pct >= 0 && cur_pct <= 15 ? "NeedsAttention" : "Active");
	if (!strcmp(prop, "IconName")) return sd_bus_message_append(reply, "s",
		cur_pct >= 0 ? "" : "audio-headphones");
	if (!strcmp(prop, "AttentionIconName")) return sd_bus_message_append(reply, "s", "");
	if (!strcmp(prop, "OverlayIconName")) return sd_bus_message_append(reply, "s", "");
	if (!strcmp(prop, "IconThemePath")) return sd_bus_message_append(reply, "s", "");
	if (!strcmp(prop, "Menu")) return sd_bus_message_append(reply, "o", "/NO_DBUSMENU");
	if (!strcmp(prop, "ItemIsMenu")) return sd_bus_message_append(reply, "b", 0);
	if (!strcmp(prop, "WindowId")) return sd_bus_message_append(reply, "i", 0);
	if (!strcmp(prop, "IconPixmap") || !strcmp(prop, "AttentionIconPixmap")) return append_pixmaps(reply);
	if (!strcmp(prop, "OverlayIconPixmap")) return sd_bus_message_append(reply, "a(iiay)", 0);
	if (!strcmp(prop, "ToolTip")) {
		int r;
		tip_text(tip, sizeof tip);
		const char *sub = cur_pct >= 0 ? cur_alias : "No connected headphones reporting battery";
		if ((r = sd_bus_message_open_container(reply, 'r', "sa(iiay)ss")) < 0) return r;
		if ((r = sd_bus_message_append(reply, "s", cur_pct >= 0 ? "" : "audio-headphones")) < 0) return r;
		if ((r = append_pixmaps(reply)) < 0) return r;
		if ((r = sd_bus_message_append(reply, "ss", tip, sub)) < 0) return r;
		return sd_bus_message_close_container(reply);
	}
	return -ENOENT;
}

static int m_noop(sd_bus_message *m, void *ud, sd_bus_error *e) {
	(void)ud; (void)e; return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable sni_vtable[] = {
	SD_BUS_VTABLE_START(0),
	SD_BUS_PROPERTY("Category", "s", prop_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("Id", "s", prop_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("Title", "s", prop_get, 0, 0),
	SD_BUS_PROPERTY("Status", "s", prop_get, 0, 0),
	SD_BUS_PROPERTY("WindowId", "i", prop_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("IconName", "s", prop_get, 0, 0),
	SD_BUS_PROPERTY("IconPixmap", "a(iiay)", prop_get, 0, 0),
	SD_BUS_PROPERTY("OverlayIconName", "s", prop_get, 0, 0),
	SD_BUS_PROPERTY("OverlayIconPixmap", "a(iiay)", prop_get, 0, 0),
	SD_BUS_PROPERTY("AttentionIconName", "s", prop_get, 0, 0),
	SD_BUS_PROPERTY("AttentionIconPixmap", "a(iiay)", prop_get, 0, 0),
	SD_BUS_PROPERTY("IconThemePath", "s", prop_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", prop_get, 0, 0),
	SD_BUS_PROPERTY("ItemIsMenu", "b", prop_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_PROPERTY("Menu", "o", prop_get, 0, SD_BUS_VTABLE_PROPERTY_CONST),
	SD_BUS_METHOD("Activate", "ii", "", m_noop, 0),
	SD_BUS_METHOD("SecondaryActivate", "ii", "", m_noop, 0),
	SD_BUS_METHOD("ContextMenu", "ii", "", m_noop, 0),
	SD_BUS_METHOD("Scroll", "is", "", m_noop, 0),
	SD_BUS_SIGNAL("NewTitle", "", 0),
	SD_BUS_SIGNAL("NewIcon", "", 0),
	SD_BUS_SIGNAL("NewAttentionIcon", "", 0),
	SD_BUS_SIGNAL("NewToolTip", "", 0),
	SD_BUS_SIGNAL("NewStatus", "s", 0),
	SD_BUS_VTABLE_END
};

static void sni_register(void) {
	sd_bus_call_method_async(ses, NULL, WATCHER, "/StatusNotifierWatcher", WATCHER,
		"RegisterStatusNotifierItem", NULL, NULL, "s", sni_name);
}

static void sni_changed(void) {
	sd_bus_emit_signal(ses, SNI_PATH, SNI_IFACE, "NewIcon", "");
	sd_bus_emit_signal(ses, SNI_PATH, SNI_IFACE, "NewToolTip", "");
	sd_bus_emit_signal(ses, SNI_PATH, SNI_IFACE, "NewTitle", "");
	sd_bus_emit_signal(ses, SNI_PATH, SNI_IFACE, "NewStatus", "s",
		cur_pct >= 0 && cur_pct <= 15 ? "NeedsAttention" : "Active");
}

static void update(void);

// The BT device name is untrusted (anyone can name their device anything) and
// Plasma renders tooltips as rich text. Escape <>&"', drop control characters
// and never cut a UTF-8 sequence in half (sd-bus rejects invalid UTF-8).
static void sanitize(char *dst, size_t len, const char *src) {
	size_t o = 0;
	for (const unsigned char *p = (const unsigned char *)src; *p; ) {
		const char *rep = NULL;
		size_t clen = 1;
		if (*p == '<') rep = "&lt;";
		else if (*p == '>') rep = "&gt;";
		else if (*p == '&') rep = "&amp;";
		else if (*p == '"') rep = "&quot;";
		else if (*p == '\'') rep = "&#39;";
		else if (*p < 0x20 || *p == 0x7f) { p++; continue; }
		else if (*p >= 0xF0) clen = 4;
		else if (*p >= 0xE0) clen = 3;
		else if (*p >= 0xC0) clen = 2;
		const char *chunk = rep ? rep : (const char *)p;
		size_t cl = rep ? strlen(rep) : clen;
		if (!rep) for (size_t i = 1; i < clen; i++) if (!p[i]) { dst[o] = 0; return; }
		if (o + cl >= len) break;
		memcpy(dst + o, chunk, cl);
		o += cl;
		p += clen;
	}
	dst[o] = 0;
}

// ---------- BlueZ ----------
// Walks GetManagedObjects and picks a connected audio device with Battery1.
static void rescan(void) {
	sd_bus_message *rep = NULL;
	sd_bus_error err = SD_BUS_ERROR_NULL;
	int best_pct = -1;
	char best_alias[1024] = "";

	if (sd_bus_call_method(sys, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager",
	                       "GetManagedObjects", &err, &rep, "") < 0)
		goto done;

	if (sd_bus_message_enter_container(rep, 'a', "{oa{sa{sv}}}") <= 0) goto done;
	while (sd_bus_message_enter_container(rep, 'e', "oa{sa{sv}}") > 0) {
		const char *path;
		int connected = 0, has_batt = 0, pct = -1, audio = 0;
		char alias[1024] = "";
		sd_bus_message_read(rep, "o", &path);
		sd_bus_message_enter_container(rep, 'a', "{sa{sv}}");
		while (sd_bus_message_enter_container(rep, 'e', "sa{sv}") > 0) {
			const char *iface;
			sd_bus_message_read(rep, "s", &iface);
			int is_dev = !strcmp(iface, "org.bluez.Device1");
			int is_bat = !strcmp(iface, "org.bluez.Battery1");
			if (is_bat) has_batt = 1;
			sd_bus_message_enter_container(rep, 'a', "{sv}");
			while (sd_bus_message_enter_container(rep, 'e', "sv") > 0) {
				const char *k, *sig;
				sd_bus_message_read(rep, "s", &k);
				sd_bus_message_peek_type(rep, NULL, &sig);
				if (is_dev && !strcmp(k, "Connected") && !strcmp(sig, "b")) {
					int b; sd_bus_message_read(rep, "v", "b", &b); connected = b;
				} else if (is_dev && !strcmp(k, "Alias") && !strcmp(sig, "s")) {
					const char *s; sd_bus_message_read(rep, "v", "s", &s);
					sanitize(alias, sizeof alias, s);
				} else if (is_dev && !strcmp(k, "Icon") && !strcmp(sig, "s")) {
					const char *s; sd_bus_message_read(rep, "v", "s", &s);
					audio = !strncmp(s, "audio-", 6);
				} else if (is_dev && !strcmp(k, "Class") && !strcmp(sig, "u")) {
					uint32_t c; sd_bus_message_read(rep, "v", "u", &c);
					if (((c >> 8) & 0x1f) == 4) audio = 1; // major class Audio/Video
				} else if (is_bat && !strcmp(k, "Percentage") && !strcmp(sig, "y")) {
					uint8_t y; sd_bus_message_read(rep, "v", "y", &y); pct = y > 100 ? 100 : y;
				} else
					sd_bus_message_skip(rep, "v");
				sd_bus_message_exit_container(rep);
			}
			sd_bus_message_exit_container(rep);
			sd_bus_message_exit_container(rep);
		}
		sd_bus_message_exit_container(rep);
		sd_bus_message_exit_container(rep);
		(void)path;
		if (connected && has_batt && pct >= 0 && (audio || opt_any)) {
			// audio devices win over others (with --any)
			if (best_pct < 0 || audio) {
				best_pct = pct;
				snprintf(best_alias, sizeof best_alias, "%s", alias);
				if (audio) break;
			}
		}
	}
done:
	sd_bus_error_free(&err);
	sd_bus_message_unref(rep);

	bt_pct = best_pct;
	snprintf(bt_alias, sizeof bt_alias, "%s", best_alias);
	update();
}

// Merges dongle and BlueZ state (dongle wins) and refreshes the icon.
static void update(void) {
	int pct = hid_pct >= 0 ? hid_pct : bt_pct;
	int chg = hid_pct >= 0 ? hid_chg : 0;
	const char *alias = hid_pct >= 0 ? "SteelSeries Arctis Nova 5" : bt_alias;
	if (pct != cur_pct || chg != cur_chg || strcmp(alias, cur_alias)) {
		cur_pct = pct;
		cur_chg = chg;
		snprintf(cur_alias, sizeof cur_alias, "%s", alias);
		if (cur_pct >= 0)
			for (int i = 0; i < NSIZES; i++) render(pix[i], SIZES[i], cur_pct);
		fprintf(stderr, "hbtray: %s %d%s\n", cur_alias[0] ? cur_alias : "-", cur_pct, cur_chg ? " (charging)" : "");
		sni_changed();
	}
}

static int on_bluez(sd_bus_message *m, void *ud, sd_bus_error *e) {
	(void)m; (void)ud; (void)e; rescan(); return 0;
}
static int on_watcher(sd_bus_message *m, void *ud, sd_bus_error *e) {
	(void)ud; (void)e;
	const char *name, *old, *new_;
	if (sd_bus_message_read(m, "sss", &name, &old, &new_) >= 0 && new_[0]) sni_register();
	return 0;
}

// ---------- SteelSeries Arctis Nova 5 / 5X (USB dongle, hidraw) ----------
// Protocol as in HeadsetControl: interface 3 (usage page 0xFFC0), request
// 00 B0, reply: [0]=B0, [1]=2 -> headset off, [3]=%, [4]=1 -> charging.
#ifndef HID_POLL_SEC
#define HID_POLL_SEC 30
#endif
#define HID_POLL_USEC (HID_POLL_SEC * 1000000ULL)
static int hid_fd = -1;
static sd_event *ev;
static sd_event_source *hid_io;
static int hid_warned;

static void hid_close(void) {
	hid_io = sd_event_source_disable_unref(hid_io);
	if (hid_fd >= 0) close(hid_fd);
	hid_fd = -1;
	if (hid_pct != -1) { hid_pct = -1; update(); }
}

static void hid_request(void) {
	static const uint8_t req[2] = {0x00, 0xB0};
	if (hid_fd >= 0 && write(hid_fd, req, sizeof req) < 0 && errno == ENODEV) hid_close();
}

static int on_hid(sd_event_source *s, int fd, uint32_t revents, void *ud) {
	(void)s; (void)ud; (void)revents;
	uint8_t buf[128];
	ssize_t n;
	while ((n = read(fd, buf, sizeof buf)) > 0) {
		if (n < 5 || buf[0] != 0xB0) continue;
		if (buf[1] == 0x02) hid_pct = -1;
		else { hid_pct = buf[3] > 100 ? 100 : buf[3]; hid_chg = buf[4] == 0x01; }
		update();
	}
	if (n < 0 && errno != EAGAIN) hid_close();
	return 0;
}

// Finds the dongle hidraw node: VID 1038, PID 2232/2253, descriptor with usage page 0xFFC0.
static void hid_open(void) {
	if (hid_fd >= 0) return;
	DIR *d = opendir("/sys/class/hidraw");
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (strncmp(e->d_name, "hidraw", 6)) continue;
		char p[300], line[256];
		int match = 0;
		snprintf(p, sizeof p, "/sys/class/hidraw/%s/device/uevent", e->d_name);
		FILE *f = fopen(p, "r");
		if (!f) continue;
		while (fgets(line, sizeof line, f))
			if (!strncmp(line, "HID_ID=", 7) &&
			    (strstr(line, ":00001038:00002232") || strstr(line, ":00001038:00002253")))
				match = 1;
		fclose(f);
		if (!match) continue;
		uint8_t rd[3] = {0};
		snprintf(p, sizeof p, "/sys/class/hidraw/%s/device/report_descriptor", e->d_name);
		if (!(f = fopen(p, "rb"))) continue;
		size_t got = fread(rd, 1, 3, f);
		fclose(f);
		if (got < 3 || rd[0] != 0x06 || rd[1] != 0xC0 || rd[2] != 0xFF) continue;
		snprintf(p, sizeof p, "/dev/%s", e->d_name);
		hid_fd = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC);
		if (hid_fd < 0) {
			if (!hid_warned++)
				fprintf(stderr, "hbtray: no access to %s (%s) - install the udev rule: make install-udev\n",
				        p, strerror(errno));
			continue;
		}
		fprintf(stderr, "hbtray: Arctis Nova 5 dongle on %s\n", p);
		sd_event_add_io(ev, &hid_io, hid_fd, EPOLLIN, on_hid, NULL);
		hid_request();
		break;
	}
	closedir(d);
}

// The dongle does not always push status by itself, so ask every 30 s (2 bytes, negligible cost).
static int on_hid_timer(sd_event_source *s, uint64_t usec, void *ud) {
	(void)ud;
	hid_open();
	hid_request();
	sd_event_source_set_time(s, usec + HID_POLL_USEC);
	sd_event_source_set_enabled(s, SD_EVENT_ON); // timers are one-shot by default
	return 0;
}

// Dongle plugged/unplugged or permissions changed -> try to open it right away.
static int on_udev(sd_device_monitor *m, sd_device *dev, void *ud) {
	(void)m; (void)ud;
	sd_device_action_t a;
	if (sd_device_get_action(dev, &a) >= 0 && a == SD_DEVICE_REMOVE) {
		const char *dn;
		if (sd_device_get_devname(dev, &dn) >= 0 && hid_fd >= 0) {
			char p[64];
			snprintf(p, sizeof p, "/proc/self/fd/%d", hid_fd);
			char tgt[64] = "";
			ssize_t l = readlink(p, tgt, sizeof tgt - 1);
			if (l > 0) tgt[l] = 0;
			if (!strcmp(tgt, dn)) hid_close();
		}
		return 0;
	}
	hid_open();
	return 0;
}

int main(int argc, char **argv) {
	for (int i = 1; i < argc; i++) if (!strcmp(argv[i], "--any")) opt_any = 1;
	for (int i = 0; i < NSIZES; i++)
		if (!(pix[i] = calloc(4, SIZES[i] * SIZES[i]))) { fprintf(stderr, "hbtray: out of memory\n"); return 1; }

	const char *bb = getenv("HBTRAY_BLUEZ_BUS");
	int r = (bb && !strcmp(bb, "session")) ? sd_bus_open_user(&sys) : sd_bus_open_system(&sys);
	if (r < 0) { fprintf(stderr, "hbtray: system bus: %s\n", strerror(-r)); return 1; }
	if ((r = sd_bus_open_user(&ses)) < 0) { fprintf(stderr, "hbtray: session bus: %s\n", strerror(-r)); return 1; }

	snprintf(sni_name, sizeof sni_name, "org.kde.StatusNotifierItem-%d-1", getpid());
	sd_bus_add_object_vtable(ses, NULL, SNI_PATH, SNI_IFACE, sni_vtable, NULL);
	if ((r = sd_bus_request_name(ses, sni_name, 0)) < 0) {
		fprintf(stderr, "hbtray: request name: %s\n", strerror(-r)); return 1;
	}

	// BlueZ signals: property changes, interfaces added/removed, bluetoothd restart
	sd_bus_add_match(sys, NULL, "type='signal',sender='org.bluez',"
		"interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',"
		"path_namespace='/org/bluez'", on_bluez, NULL);
	sd_bus_add_match(sys, NULL, "type='signal',sender='org.bluez',"
		"interface='org.freedesktop.DBus.ObjectManager'", on_bluez, NULL);
	sd_bus_add_match(sys, NULL, "type='signal',sender='org.freedesktop.DBus',"
		"member='NameOwnerChanged',arg0='org.bluez'", on_bluez, NULL);
	// plasmashell/kded restart -> register with the tray again
	sd_bus_add_match(ses, NULL, "type='signal',sender='org.freedesktop.DBus',"
		"member='NameOwnerChanged',arg0='" WATCHER "'", on_watcher, NULL);

	sd_event_default(&ev);
	sd_bus_attach_event(sys, ev, 0);
	sd_bus_attach_event(ses, ev, 0);

	sd_device_monitor *mon;
	if (sd_device_monitor_new(&mon) >= 0) {
		sd_device_monitor_filter_add_match_subsystem_devtype(mon, "hidraw", NULL);
		sd_device_monitor_attach_event(mon, ev);
		sd_device_monitor_start(mon, on_udev, NULL);
	}
	uint64_t now;
	sd_event_now(ev, CLOCK_MONOTONIC, &now);
	sd_event_add_time(ev, NULL, CLOCK_MONOTONIC, now + HID_POLL_USEC, 1000000, on_hid_timer, NULL);
	hid_open();

	rescan();
	sni_changed();
	sni_register();
	return sd_event_loop(ev) < 0;
}
