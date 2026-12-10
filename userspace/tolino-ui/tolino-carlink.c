// SPDX-License-Identifier: GPL-2.0
/*
 * tolino-carlink - metadata client for a Carlinkit CPC200-CCPA dongle
 *
 * The dongle does the phone side (wireless CarPlay / Android Auto, MFi,
 * Bluetooth, Wi-Fi) and talks a simple framed protocol over USB bulk:
 *   16-byte header: magic 0x55aa55aa, length, type, ~type (all LE u32)
 * Video (0x06) and audio (0x07) are skipped without being stored (only the
 * 13-byte audio commands are read: they start/stop the microphone); only
 * MediaData (0x2a) is kept:
 *   subtype   1  media JSON (title, artist, album, app, play state)
 *   subtype 2/3  album cover (JPEG/PNG; 2 on newer firmware)
 *   subtype 100  call status JSON
 *   subtype 200  navigation JSON (NaviJSON, needs DashboardInfo bit 2)
 *   subtype 201  Android Auto manoeuvre icon (PNG)
 *
 * State goes to /run/tolino-carlink/state (key=value lines, replaced
 * atomically), images next to it; every change sends a datagram to
 * /run/tolino-ui.sock so tolino-ui redraws.
 *
 * Audio: by default (--audio phone) sound and microphone stay with the
 * phone, so a Bluetooth headset connected to it is used. --audio host
 * asks for the host's microphone.
 *
 * Microphone (voice assistant, calls): when the dongle asks for it
 * (command 1 / audio command 4 or 8) the -m command is started and its
 * output - raw s16le mono at the rate given for %d (16 kHz, 8 kHz for
 * narrowband calls) - is sent to the dongle as AudioData in 20 ms frames
 * until it asks to stop. The state's mic=1 lights the indicator in tolino-ui.
 *
 * Protocol notes: lvalen91/CPC200-CCPA_resources, lvalen91/carlink,
 * rhysmorgan134/node-CarPlay.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "lang.h"
#include "hostpath.h"

#define MAGIC		0x55aa55aa
/* bulk endpoints: read from sysfs, they differ between dongle models */
static unsigned ep_out = 0x01, ep_in = 0x81;
#define RUN_DIR		"/run/tolino-carlink"
#define UI_SOCK		"/run/tolino-ui.sock"
#define CMD_SOCK	RUN_DIR "/cmd.sock"	/* commands from tolino-ui */
#define DEV_FILE	RUN_DIR "/devices"	/* paired phones: addr TAB type TAB name */
#define ROLE		"/sys/class/usb_role/ci_hdrc.0-role-switch/role"
#define MAX_KEEP	(2 * 1024 * 1024)	/* largest non-video payload kept */

enum {
	T_OPEN = 0x01, T_PLUGGED = 0x02, T_PHASE = 0x03, T_UNPLUGGED = 0x04,
	T_VIDEO = 0x06, T_AUDIO = 0x07, T_COMMAND = 0x08,
	T_BT_NAME = 0x0d,		/* from the dongle: its Bluetooth name */
	T_BT_PAIRED_LIST = 0x12,	/* from the dongle: address+name, ... */
	T_FORGET_BT_ADDR = 0x22,	/* to the dongle: remove a paired phone */
	T_BOX_SETTINGS = 0x19,		/* from the dongle: JSON incl. DevList */
	T_BT_CONNECT_START = 0x23, T_BT_CONNECTED = 0x24, T_BT_DISCONNECT = 0x25,
	T_PAIR_PIN = 0x2b,		/* from the dongle: PIN while pairing */
	T_DISCONNECT_PHONE = 0x0f,	/* to the dongle: drop the phone */
	T_MEDIA = 0x2a, T_SEND_FILE = 0x99,
	T_HEARTBEAT = 0xaa, T_VERSION = 0xcc,
};

static volatile sig_atomic_t quit;
static int verbose;

static void logf_(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}
#define LOG(...) logf_(__VA_ARGS__)
#define DBG(...) do { if (verbose) logf_(__VA_ARGS__); } while (0)

static long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000L + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ */
/* state                                                               */

#define S 192
static struct {
	char conn[16];			/* none / carplay / androidauto / phone */
	int  dongle;			/* dongle opened */
	char fw[48];			/* its firmware */
	char bt_addr[18];		/* phone connected over Bluetooth */
	char bt_connecting[18];		/* phone the dongle is trying */
	char bt_name[48];		/* the dongle's Bluetooth name */
	int  dev_ver;			/* bumped when DEV_FILE changes */
	int  nav_active;
	char road[S], maneuver[64], arrow[16], dest[S], app[64];
	int  exit_no, dist_m, turn_s, dest_m, dest_s;
	int  icon_ver;			/* bumped on every new AA icon */
	char title[S], artist[S], album[S], media_app[64];
	int  playing, cover_ver;
	int  play_status_seen;		/* phone sends MediaPlayStatus (CarPlay) */
	int  call_state;		/* 0 idle 1 dialing 2 ringing 3/4 active */
	int  call_dir;
	char call_name[S], call_number[64];
	int  mic;			/* the dongle wants microphone audio */
	int  nav_speak;			/* navigation announcement playing */
	char phone_model[64];		/* e.g. "Example Phone" (BoxSettings) */
	char phone_name[64];		/* the phone's Bluetooth name */
	char pin[16];			/* pairing PIN, while pairing */
	long pin_at;			/* when it came (monotonic ms) */
	int  song_ms, pos_ms;		/* track length, position at pos_at */
	long long pos_at;		/* wall clock ms (tolino-ui extrapolates) */
	int  call_status_seen;		/* phone sends CallStatus (CarPlay) */
} st;

/* ------------------------------------------------------------------ */
/* microphone source                                                   */

static const char *mic_cmd =
#ifdef TOLINO_HOST
	"parec --raw --format=s16le --channels=1 --rate=%d --latency-msec=20";
#else
	"";			/* -m: e.g. a Bluetooth headset via arecord */
#endif
static int phone_audio = 1;			/* --audio phone (default) | host */
static pid_t mic_pid = -1;
static int mic_fd = -1, mic_decode = 5;		/* 5: 16 kHz mono, 3: 8 kHz */
static size_t mic_have;
static uint8_t mic_buf[12 + 4096];		/* AudioData header + PCM */

static int mic_rate(void)
{
	return mic_decode == 3 ? 8000 : 16000;
}

/* stop the source; the caller writes the state */
static void mic_off(void)
{
	if (mic_pid > 0) {
		kill(mic_pid, SIGTERM);
		waitpid(mic_pid, NULL, 0);
	}
	if (mic_fd >= 0)
		close(mic_fd);
	mic_pid = mic_fd = -1;
	mic_have = 0;
}

static void state_reset(void)
{
	mic_off();
	memset(&st, 0, sizeof(st));
	strcpy(st.conn, "none");
	st.exit_no = st.dist_m = st.turn_s = st.dest_m = st.dest_s = -1;
}

/* phone gone, dongle still there: keep what is known about the dongle */
static void phone_reset(void)
{
	int dongle = st.dongle, dev_ver = st.dev_ver;
	char fw[sizeof(st.fw)], bt_name[sizeof(st.bt_name)];

	memcpy(fw, st.fw, sizeof(fw));
	memcpy(bt_name, st.bt_name, sizeof(bt_name));
	state_reset();
	st.dongle = dongle;
	st.dev_ver = dev_ver;
	memcpy(st.fw, fw, sizeof(fw));
	memcpy(st.bt_name, bt_name, sizeof(bt_name));
}

static void nav_clear(void)
{
	st.nav_active = 0;
	st.road[0] = st.maneuver[0] = st.arrow[0] = st.dest[0] = st.app[0] = 0;
	st.exit_no = st.dist_m = st.turn_s = st.dest_m = st.dest_s = -1;
}

static void notify_ui(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	int s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	if (s < 0)
		return;
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", HP(UI_SOCK));
	sendto(s, "u", 1, MSG_DONTWAIT, (struct sockaddr *)&a, sizeof(a));
	close(s);
}

static void put_s(FILE *f, const char *k, const char *v)
{
	fprintf(f, "%s=", k);
	for (; *v; v++)		/* one value per line */
		fputc(*v == '\n' || *v == '\r' ? ' ' : *v, f);
	fputc('\n', f);
}

static void state_write(void)
{
	FILE *f = fopen(HP(RUN_DIR "/state.tmp"), "w");

	if (!f)
		return;
	put_s(f, "conn", st.conn);
	fprintf(f, "dongle=%d\n", st.dongle);
	put_s(f, "fw", st.fw);
	put_s(f, "bt_addr", st.bt_addr);
	put_s(f, "bt_connecting", st.bt_connecting);
	put_s(f, "bt_name", st.bt_name);
	fprintf(f, "dev_ver=%d\n", st.dev_ver);
	fprintf(f, "nav_active=%d\n", st.nav_active);
	put_s(f, "maneuver", st.maneuver);
	put_s(f, "arrow", st.arrow);
	put_s(f, "road", st.road);
	fprintf(f, "exit=%d\ndist_m=%d\nturn_s=%d\n", st.exit_no, st.dist_m, st.turn_s);
	put_s(f, "dest", st.dest);
	fprintf(f, "dest_m=%d\ndest_s=%d\n", st.dest_m, st.dest_s);
	put_s(f, "nav_app", st.app);
	fprintf(f, "icon_ver=%d\n", st.icon_ver);
	put_s(f, "title", st.title);
	put_s(f, "artist", st.artist);
	put_s(f, "album", st.album);
	put_s(f, "media_app", st.media_app);
	fprintf(f, "playing=%d\ncover_ver=%d\n", st.playing, st.cover_ver);
	fprintf(f, "call_state=%d\ncall_dir=%d\n", st.call_state, st.call_dir);
	put_s(f, "call_name", st.call_name);
	put_s(f, "call_number", st.call_number);
	fprintf(f, "mic=%d\nnav_speak=%d\n", st.mic, st.nav_speak);
	put_s(f, "phone_model", st.phone_model);
	put_s(f, "phone_name", st.phone_name);
	put_s(f, "pin", st.pin);
	fprintf(f, "song_ms=%d\npos_ms=%d\npos_at=%lld\n", st.song_ms, st.pos_ms, st.pos_at);
	fclose(f);
	rename(HP(RUN_DIR "/state.tmp"), HP(RUN_DIR "/state"));
	notify_ui();
}

static void save_file(const char *name, const uint8_t *d, size_t n)
{
	char tmp[512], path[512];
	FILE *f;

	snprintf(tmp, sizeof(tmp), "%s/%s.tmp", HP(RUN_DIR), name);
	snprintf(path, sizeof(path), "%s/%s", HP(RUN_DIR), name);
	f = fopen(tmp, "wb");
	if (!f)
		return;
	fwrite(d, 1, n, f);
	fclose(f);
	rename(tmp, path);
}

/* ------------------------------------------------------------------ */
/* manoeuvre names                                                     */

/* CarPlay: CPManeuverType 0..53 (NaviManeuverType) */
static void cp_maneuver(int t, char *txt, char *arrow)
{
	static const struct { const char *t, *a; } m[] = {
		{ "Continue", "straight" },		/* 0 no turn */
		{ "Turn left", "left" }, { "Turn right", "right" },
		{ "Straight ahead", "straight" }, { "U-turn", "uturn" },
		{ "Follow the road", "straight" },
		{ "Enter roundabout", "roundabout" },
		{ "Exit roundabout", "roundabout" },
		{ "Take the exit", "right" }, { "Take the ramp", "right" },
		{ "Arriving", "arrive" }, { "Start route", "straight" },
		{ "Arrive at destination", "arrive" },
		{ "Keep left", "slightleft" }, { "Keep right", "slightright" },
		{ "Board the ferry", "ferry" }, { "Leave the ferry", "ferry" },
		{ "Change ferry", "ferry" },
		{ "Start with a U-turn", "uturn" },
		{ "U-turn at roundabout", "roundabout" },
		{ "Turn left at the end", "left" },
		{ "Turn right at the end", "right" },
		{ "Exit left", "slightleft" }, { "Exit right", "slightright" },
		{ "Destination on the left", "arrive" },
		{ "Destination on the right", "arrive" },
		{ "U-turn when possible", "uturn" },
		{ "End of directions", "arrive" },
	};

	if (t >= 0 && t < (int)(sizeof(m) / sizeof(m[0]))) {
		strcpy(txt, m[t].t);
		strcpy(arrow, m[t].a);
	} else if (t >= 28 && t <= 46) {
		sprintf(txt, tr("Roundabout: exit %d"), t - 27);
		strcpy(arrow, "roundabout");
	} else {
		static const struct { const char *t, *a; } h[] = {
			{ "Sharp left", "sharpleft" }, { "Sharp right", "sharpright" },
			{ "Slight left", "slightleft" }, { "Slight right", "slightright" },
			{ "Change highway", "straight" },
			{ "Change highway left", "slightleft" },
			{ "Change highway right", "slightright" },
		};

		if (t >= 47 && t <= 53) {
			strcpy(txt, h[t - 47].t);
			strcpy(arrow, h[t - 47].a);
		} else {
			strcpy(txt, "Continue");
			strcpy(arrow, "straight");
		}
	}
}

/* Android Auto: NaviOrderType after the dongle's lookup table, plus
 * NaviTurnAngle (severity) and NaviTurnSide (1 left, 2 right) */
static void aa_maneuver(int order, int angle, int side, int exit_no,
			char *txt, char *arrow)
{
	const char *lr = side == 1 ? "left" : side == 2 ? "right" : "";

	switch (order) {
	case 1:  strcpy(txt, "Start route"); strcpy(arrow, "straight"); return;
	case 4:  strcpy(txt, "Continue"); strcpy(arrow, "straight"); return;
	case 6:
		switch (angle) {
		/*
		 * NaviTurnAngle: 2 = normal turn (seen together with Android
		 * Auto's own right-turn icon); 1 slight and 3 sharp assumed.
		 */
		case 1: sprintf(txt, "Slight %s", lr); sprintf(arrow, "slight%s", lr); break;
		case 3: sprintf(txt, "Sharp %s", lr); sprintf(arrow, "sharp%s", lr); break;
		default: sprintf(txt, *lr ? "Turn %s" : "Continue", lr); strcpy(arrow, *lr ? lr : "straight");
		}
		return;
	case 10: strcpy(txt, "Take the exit"); sprintf(arrow, "slight%s", *lr ? lr : "right"); return;
	case 11: sprintf(txt, "Keep %s", *lr ? lr : "at the fork"); sprintf(arrow, "slight%s", *lr ? lr : "right"); return;
	case 14: case 15:
		if (exit_no > 0)
			sprintf(txt, tr("Roundabout: exit %d"), exit_no);
		else
			strcpy(txt, "Roundabout");
		strcpy(arrow, "roundabout");
		return;
	case 16: strcpy(txt, "Straight ahead"); strcpy(arrow, "straight"); return;
	case 18: strcpy(txt, "Ferry"); strcpy(arrow, "ferry"); return;
	case 21: strcpy(txt, "Arrive at destination"); strcpy(arrow, "arrive"); return;
	default: strcpy(txt, "Continue"); strcpy(arrow, "straight");
	}
}

/* ------------------------------------------------------------------ */
/* flat JSON: {"key": "string" | number | true/false, ...}             */

typedef void (*json_cb)(const char *key, const char *sval, long ival, int is_str);

static const char *json_str(const char *p, char *out, size_t n)
{
	size_t o = 0;

	for (p++; *p && *p != '"'; p++) {
		unsigned int c = (unsigned char)*p;

		if (c == '\\' && p[1]) {
			p++;
			switch (*p) {
			case 'n': c = ' '; break;
			case 't': c = ' '; break;
			case 'u': {
				unsigned int u = 0;

				for (int i = 1; i <= 4 && p[i]; i++) {
					char h = p[i];

					u = u << 4 | (h <= '9' ? h - '0' : (h | 0x20) - 'a' + 10);
				}
				p += 4;
				/* to UTF-8 (BMP only) */
				if (u < 0x80) {
					c = u;
				} else if (u < 0x800) {
					if (o + 2 < n) {
						out[o++] = 0xc0 | u >> 6;
						out[o++] = 0x80 | (u & 0x3f);
					}
					continue;
				} else {
					if (o + 3 < n) {
						out[o++] = 0xe0 | u >> 12;
						out[o++] = 0x80 | (u >> 6 & 0x3f);
						out[o++] = 0x80 | (u & 0x3f);
					}
					continue;
				}
				break;
			}
			default: c = (unsigned char)*p;
			}
		}
		if (o + 1 < n)
			out[o++] = c;
	}
	out[o] = 0;
	return *p ? p + 1 : p;
}

static void json_parse(const char *p, json_cb cb)
{
	char key[64], sval[512];

	while (*p) {
		while (*p && *p != '"')
			p++;
		if (!*p)
			return;
		p = json_str(p, key, sizeof(key));
		while (*p == ' ' || *p == ':')
			p++;
		if (*p == '"') {
			p = json_str(p, sval, sizeof(sval));
			cb(key, sval, 0, 1);
		} else if (*p == '-' || (*p >= '0' && *p <= '9')) {
			cb(key, "", strtol(p, (char **)&p, 10), 0);
			while (*p == '.' || (*p >= '0' && *p <= '9'))	/* skip fraction */
				p++;
		} else if (!strncmp(p, "true", 4)) {
			cb(key, "", 1, 0);
		} else if (!strncmp(p, "false", 5)) {
			cb(key, "", 0, 0);
		}
		while (*p && *p != ',' && *p != '}')
			p++;
	}
}

static void cpy(char *d, size_t n, const char *s)
{
	snprintf(d, n, "%s", s);
}

/* --- paired phones --- */

static int valid_mac(const char *m)
{
	if (strlen(m) != 17)
		return 0;
	for (int i = 0; i < 17; i++)
		if (i % 3 == 2 ? m[i] != ':' : !strchr("0123456789abcdefABCDEF", m[i]))
			return 0;
	return 1;
}

/* "key":"value" inside one DevList object [p, e) */
static void dev_field(const char *p, const char *e, const char *key, char *out, size_t n)
{
	char k[32];
	const char *q;
	size_t o = 0;

	out[0] = 0;
	snprintf(k, sizeof(k), "\"%s\"", key);
	q = strstr(p, k);
	if (!q || q >= e || !(q = strchr(q + strlen(k), '"')) || q >= e)
		return;
	for (q++; q < e && *q != '"' && o + 1 < n; q++)
		out[o++] = *q == '\t' ? ' ' : *q;
	out[o] = 0;
}

/* phone types seen in DevList (the short paired list has none) */
static struct { char mac[18], type[24]; } known[16];

static const char *known_type(const char *mac)
{
	for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++)
		if (!strcasecmp(known[i].mac, mac))
			return known[i].type;
	return "";
}

static void known_add(const char *mac, const char *type)
{
	unsigned i, n = sizeof(known) / sizeof(known[0]);

	for (i = 0; i < n && *known[i].mac && strcasecmp(known[i].mac, mac); i++)
		;
	if (i == n)
		i = n - 1;
	snprintf(known[i].mac, sizeof(known[i].mac), "%s", mac);
	snprintf(known[i].type, sizeof(known[i].type), "%s", type);
}

/*
 * BluetoothPairedList (0x12): "AA:BB:CC:DD:EE:FF<name>" entries, each ended
 * by a control byte - sent again after a new pairing, when the full
 * DevList is not.
 */
static void parse_paired_list(const uint8_t *p, uint32_t n)
{
	char tmp[300];
	FILE *f;
	uint32_t i = 0;

	snprintf(tmp, sizeof(tmp), "%s.tmp", HP(DEV_FILE));
	f = fopen(tmp, "w");
	if (!f)
		return;
	while (i + 17 <= n) {
		char mac[18], name[96];
		size_t o = 0;

		memcpy(mac, p + i, 17);
		mac[17] = 0;
		i += 17;
		while (i < n && p[i] >= 32) {
			if (o + 1 < sizeof(name))
				name[o++] = p[i] == '\t' ? ' ' : p[i];
			i++;
		}
		name[o] = 0;
		while (i < n && p[i] < 32)
			i++;
		if (valid_mac(mac))
			fprintf(f, "%s\t%s\t%s\n", mac, known_type(mac), name);
	}
	fclose(f);
	rename(tmp, HP(DEV_FILE));
	st.dev_ver++;
}

/* "key":"value" from a JSON text */
static int json_get(const char *js, const char *key, char *out, size_t n)
{
	char pat[48];
	const char *p;

	snprintf(pat, sizeof(pat), "\"%s\":\"", key);
	p = strstr(js, pat);
	if (!p)
		return 0;
	json_str(p + strlen(pat) - 1, out, n);	/* from the opening quote */
	return 1;
}

/* BoxSettings after a phone connected: model and Bluetooth name */
static void parse_phone_info(const char *js)
{
	if (!strstr(js, "\"MDModel\""))
		return;
	char v[64];

	/* the first message may still have empty fields */
	if (json_get(js, "MDModel", v, sizeof(v)) && *v)
		snprintf(st.phone_model, sizeof(st.phone_model), "%s", v);
	if (json_get(js, "btName", v, sizeof(v)) && *v)
		snprintf(st.phone_name, sizeof(st.phone_name), "%s", v);
	DBG("phone: %s (%s)", st.phone_model, st.phone_name);
}

/* BoxSettings JSON: "DevList":[{"id":"AA:..","type":"AndroidAuto","name":".."},..] */
static void parse_devlist(const char *js)
{
	const char *p = strstr(js, "\"DevList\""), *end;
	char tmp[300], id[32], type[32], name[96];
	FILE *f;

	if (!p || !(p = strchr(p, '[')) || !(end = strchr(p, ']')))
		return;
	snprintf(tmp, sizeof(tmp), "%s.tmp", HP(DEV_FILE));
	f = fopen(tmp, "w");
	if (!f)
		return;
	while ((p = strchr(p, '{')) && p < end) {
		const char *e = strchr(p, '}');

		if (!e)
			break;
		dev_field(p, e, "id", id, sizeof(id));
		dev_field(p, e, "type", type, sizeof(type));
		dev_field(p, e, "name", name, sizeof(name));
		if (valid_mac(id)) {
			fprintf(f, "%s\t%s\t%s\n", id, type, name);
			known_add(id, type);
		}
		p = e + 1;
	}
	fclose(f);
	rename(tmp, HP(DEV_FILE));
	st.dev_ver++;
}

/* drop a phone from DEV_FILE (after "forget"; the dongle's list follows) */
static void devlist_drop(const char *mac)
{
	char tmp[300], line[256];
	FILE *in = fopen(HP(DEV_FILE), "r"), *out;

	if (!in)
		return;
	snprintf(tmp, sizeof(tmp), "%s.tmp", HP(DEV_FILE));
	out = fopen(tmp, "w");
	if (!out) {
		fclose(in);
		return;
	}
	while (fgets(line, sizeof(line), in))
		if (strncasecmp(line, mac, 17))
			fputs(line, out);
	fclose(in);
	fclose(out);
	rename(tmp, HP(DEV_FILE));
	st.dev_ver++;
}

/* --- navigation --- */
static int nv_mtype, nv_order, nv_angle, nv_side, nv_has_mtype, nv_has_order;

static void navi_cb(const char *k, const char *s, long v, int str)
{
	if (!strcmp(k, "NaviStatus")) {
		if (v == 1)
			st.nav_active = 1;
		else
			nav_clear();
	} else if (!strcmp(k, "NaviRoadName") && str) {
		cpy(st.road, sizeof(st.road), s);
	} else if (!strcmp(k, "NaviRemainDistance")) {
		st.dist_m = v;
	} else if (!strcmp(k, "NaviNextTurnTimeSeconds")) {
		st.turn_s = v;
	} else if (!strcmp(k, "NaviManeuverType")) {
		nv_mtype = v; nv_has_mtype = 1;
	} else if (!strcmp(k, "NaviOrderType")) {
		nv_order = v; nv_has_order = 1;
	} else if (!strcmp(k, "NaviTurnAngle")) {
		nv_angle = v;
	} else if (!strcmp(k, "NaviTurnSide")) {
		nv_side = v;
	} else if (!strcmp(k, "NaviRoundaboutExit")) {
		st.exit_no = v;
	} else if (!strcmp(k, "NaviDestinationName") && str) {
		cpy(st.dest, sizeof(st.dest), s);
	} else if (!strcmp(k, "NaviDistanceToDestination")) {
		st.dest_m = v;
	} else if (!strcmp(k, "NaviTimeToDestination")) {
		st.dest_s = v;
	} else if (!strcmp(k, "NaviAPPName") && str) {
		cpy(st.app, sizeof(st.app), s);
	}
}

/* manoeuvre texts are built in English, then looked up as a whole */
static void translate(char *txt, size_t n)
{
	char en[128];

	snprintf(en, sizeof(en), "%s", txt);
	snprintf(txt, n, "%s", tr(en));
}

static void handle_navi(const char *json)
{
	nv_has_mtype = nv_has_order = 0;
	nv_angle = nv_side = 0;
	json_parse(json, navi_cb);
	if (nv_has_mtype) {			/* CarPlay */
		cp_maneuver(nv_mtype, st.maneuver, st.arrow);
		translate(st.maneuver, sizeof(st.maneuver));
		st.nav_active = 1;
	} else if (nv_has_order) {		/* Android Auto */
		aa_maneuver(nv_order, nv_angle, nv_side, st.exit_no,
			    st.maneuver, st.arrow);
		translate(st.maneuver, sizeof(st.maneuver));
		st.nav_active = 1;
	}
}

/* --- media --- */
/*
 * Android Auto sends no play state, and the position (MediaSongPlayTime)
 * only on events - pause, resume, seek, a call - never while simply
 * playing. So a report marks a change: if the position moved on as much
 * as the time since the last report, the track played through and has
 * now stopped; if it moved much less, it was stopped and plays again.
 * For a moment after the UI's play/pause the guess from the button is
 * kept.
 */
static long pt_last = -1, pt_last_at, play_toggled_at = -100000;

static long long wall_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

/* position now, extrapolated while playing */
static int drive_pos_now(void)
{
	long long p = st.pos_ms;

	if (st.playing && st.pos_at > 0)
		p += wall_ms() - st.pos_at;
	return st.song_ms > 0 && p > st.song_ms ? st.song_ms : (int)p;
}

static void play_time(long v)
{
	long t = now_ms();

	st.pos_ms = v;
	st.pos_at = wall_ms();
	if (!st.play_status_seen && pt_last >= 0 && t - play_toggled_at > 2500 &&
	    t - pt_last_at >= 1500) {
		long played = v - pt_last, elapsed = t - pt_last_at;

		if (played < 0 || played > elapsed + 3000)
			st.playing = 1;		/* jumped: seek, plays on */
		else
			st.playing = played < elapsed - 3000;
	}
	pt_last = v;
	pt_last_at = t;
}

static void media_cb(const char *k, const char *s, long v, int str)
{
	if (!strcmp(k, "MediaSongName") && str) {
		/*
		 * Android Auto sends no play state: a new track means it plays;
		 * the play/pause button of tolino-ui toggles it (cmd_handle).
		 */
		if (!st.play_status_seen && strcmp(st.title, s)) {
			st.playing = 1;		/* a new track starts playing */
			pt_last = 0;
			pt_last_at = now_ms();
			st.pos_ms = 0;
			st.pos_at = wall_ms();
		}
		cpy(st.title, sizeof(st.title), s);
	}
	else if (!strcmp(k, "MediaArtistName") && str)
		cpy(st.artist, sizeof(st.artist), s);
	else if (!strcmp(k, "MediaAlbumName") && str)
		cpy(st.album, sizeof(st.album), s);
	else if (!strcmp(k, "MediaAPPName") && str)
		cpy(st.media_app, sizeof(st.media_app), s);
	else if (!strcmp(k, "MediaSongPlayTime") && !str)
		play_time(v);
	else if (!strcmp(k, "MediaSongDuration") && !str)
		st.song_ms = v;
	else if (!strcmp(k, "MediaPlayStatus")) {
		st.play_status_seen = 1;
		st.playing = v == 1;
	}
}

/* --- calls --- */
static void call_cb(const char *k, const char *s, long v, int str)
{
	if (!strcmp(k, "CallStatus")) {
		st.call_status_seen = 1;
		st.call_state = v;
		if (!v) {
			st.call_name[0] = st.call_number[0] = 0;
			st.call_dir = 0;
		}
	} else if (!strcmp(k, "CallDirection")) {
		st.call_dir = v;
	} else if (!strcmp(k, "CallName") && str) {
		cpy(st.call_name, sizeof(st.call_name), s);
	} else if (!strcmp(k, "CallNumber") && str) {
		cpy(st.call_number, sizeof(st.call_number), s);
	}
}

/* ------------------------------------------------------------------ */
/* USB                                                                 */

static int usb_fd = -1;

static int read_sys_int(const char *dir, const char *name, int base)
{
	char p[300], b[32];
	FILE *f;
	int v = -1;

	snprintf(p, sizeof(p), "%s/%s", dir, name);
	f = fopen(p, "r");
	if (!f)
		return -1;
	if (fgets(b, sizeof(b), f))
		v = (int)strtol(b, NULL, base);
	fclose(f);
	return v;
}

/* the bulk endpoints of interface 0 (ep_XX directories in sysfs) */
static void find_endpoints(const char *dir, const char *name)
{
	char ifdir[600], f[900], type[16];
	DIR *d;
	struct dirent *e;

	snprintf(ifdir, sizeof(ifdir), "%s/%s:1.0", dir, name);
	d = opendir(ifdir);
	if (!d)
		return;
	while ((e = readdir(d))) {
		unsigned ep;
		FILE *fp;

		if (sscanf(e->d_name, "ep_%x", &ep) != 1)
			continue;
		snprintf(f, sizeof(f), "%s/%s/type", ifdir, e->d_name);
		fp = fopen(f, "r");
		if (!fp)
			continue;
		if (fgets(type, sizeof(type), fp) && !strncmp(type, "Bulk", 4)) {
			if (ep & 0x80)
				ep_in = ep;
			else
				ep_out = ep;
		}
		fclose(fp);
	}
	closedir(d);
}

/* find the dongle: returns 0 and the usbfs path */
static int find_dongle(char *path, size_t n)
{
	static const int ids[][2] = { { 0x1314, 0x1520 }, { 0x1314, 0x1521 },
				      { 0x08e4, 0x01c0 } };
	DIR *d = opendir("/sys/bus/usb/devices");
	struct dirent *e;
	int found = -1;

	if (!d)
		return -1;
	while (found < 0 && (e = readdir(d))) {
		char dir[300];
		int vid, pid;

		if (e->d_name[0] == '.' || strchr(e->d_name, ':'))
			continue;
		snprintf(dir, sizeof(dir), "/sys/bus/usb/devices/%s", e->d_name);
		vid = read_sys_int(dir, "idVendor", 16);
		pid = read_sys_int(dir, "idProduct", 16);
		for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
			if (vid == ids[i][0] && pid == ids[i][1]) {
				snprintf(path, n, "/dev/bus/usb/%03d/%03d",
					 read_sys_int(dir, "busnum", 10),
					 read_sys_int(dir, "devnum", 10));
				find_endpoints(dir, e->d_name);
				found = 0;
			}
	}
	closedir(d);
	return found;
}

static int usb_send(uint32_t type, const void *payload, uint32_t len)
{
	uint8_t *buf = malloc(16 + len);
	uint32_t h[4] = { MAGIC, len, type, ~type };
	struct usbdevfs_bulktransfer bt;
	int r;

	if (!buf)
		return -1;
	memcpy(buf, h, 16);		/* ARM: little endian */
	if (len)
		memcpy(buf + 16, payload, len);
	bt = (struct usbdevfs_bulktransfer){ ep_out, 16 + len, 1000, buf };
	r = ioctl(usb_fd, USBDEVFS_BULK, &bt);
	free(buf);
	if (r < 0)
		DBG("send 0x%x: %s", type, strerror(errno));
	return r < 0 ? -1 : 0;
}

static void send_u32(uint32_t type, uint32_t v)
{
	usb_send(type, &v, 4);
}

static void send_file(const char *name, const void *data, uint32_t n)
{
	uint32_t nl = strlen(name) + 1, len = 4 + nl + 4 + n;
	uint8_t *p = malloc(len);

	if (!p)
		return;
	memcpy(p, &nl, 4);
	memcpy(p + 4, name, nl);
	memcpy(p + 4 + nl, &n, 4);
	memcpy(p + 8 + nl, data, n);
	usb_send(T_SEND_FILE, p, len);
	free(p);
}

static void send_file_u32(const char *name, uint32_t v)
{
	send_file(name, &v, 4);
}

static void mic_on(void)
{
	char cmd[512];
	int pfd[2];

	if (!st.mic) {
		st.mic = 1;
		state_write();		/* indicator, even without a source */
	}
	if (mic_fd >= 0)
		return;
	if (!*mic_cmd) {
		LOG("microphone wanted, but no source (-m)");
		return;
	}
	if (pipe(pfd) < 0)
		return;
	fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
	fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
	snprintf(cmd, sizeof(cmd), mic_cmd, mic_rate());
	mic_pid = fork();
	if (mic_pid == 0) {
		int nul = open("/dev/null", O_RDWR);

		dup2(pfd[1], 1);
		if (nul >= 0)
			dup2(nul, 0);
		execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
		_exit(127);
	}
	close(pfd[1]);
	if (mic_pid < 0) {
		close(pfd[0]);
		return;
	}
	mic_fd = pfd[0];
	fcntl(mic_fd, F_SETFL, O_NONBLOCK);
	mic_have = 0;
	LOG("microphone on (%d Hz)%s: %s", mic_rate(),
	    phone_audio ? " - the phone asked despite phone mic" : "", cmd);
}

static void mic_stop(void)
{
	if (mic_fd >= 0)
		LOG("microphone off");
	mic_off();
	if (st.mic) {
		st.mic = 0;
		state_write();
	}
}

/* send what the source recorded, in 20 ms frames */
static void mic_pump(void)
{
	size_t frame = mic_rate() / 50 * 2;
	ssize_t r;

	if (mic_fd < 0)
		return;
	while ((r = read(mic_fd, mic_buf + 12 + mic_have,
			 sizeof(mic_buf) - 12 - mic_have)) > 0) {
		mic_have += r;
		while (mic_have >= frame) {
			uint32_t dt = mic_decode, at = 3;	/* audio type: mic */
			float vol = 0.0f;
			uint8_t pkt[12 + 640];

			memcpy(pkt, &dt, 4);
			memcpy(pkt + 4, &vol, 4);
			memcpy(pkt + 8, &at, 4);
			memcpy(pkt + 12, mic_buf + 12, frame);
			usb_send(T_AUDIO, pkt, 12 + frame);
			mic_have -= frame;
			memmove(mic_buf + 12, mic_buf + 12 + frame, mic_have);
		}
	}
	if (r == 0) {
		LOG("microphone source ended");
		mic_off();		/* the indicator stays: the dongle still listens */
	}
}

static void dongle_init(void)
{
	/* video is never decoded: ask for a small, slow stream */
	uint32_t open[7] = { 800, 480, 10, 5, 49152, 2, 2 };
	char box[256];
	struct timespec ts;

	clock_gettime(CLOCK_REALTIME, &ts);
	send_file_u32("/tmp/screen_dpi", 160);
	usb_send(T_OPEN, open, sizeof(open));
	send_file_u32("/tmp/night_mode", 0);
	send_file_u32("/tmp/hand_drive_mode", 0);	/* left-hand drive */
	send_file_u32("/tmp/charge_mode", 1);
	send_file("/etc/box_name", "Tolino", 6);
	/* DashboardInfo: bit0 media player, bit2 route guidance */
	snprintf(box, sizeof(box),
		 "{\"mediaDelay\":300,\"autoConn\":true,\"syncTime\":%ld,\"androidAutoSizeW\":800,"
		 "\"androidAutoSizeH\":480,\"DashboardInfo\":5,\"UseBTPhone\":0}",
		 (long)ts.tv_sec);
	usb_send(T_BOX_SETTINGS, box, strlen(box));
	send_u32(T_COMMAND, 1000);	/* wifiEnable */
	send_u32(T_COMMAND, 25);	/* 5 GHz */
	if (phone_audio) {
		/*
		 * sound and microphone stay with the phone - and so with a
		 * Bluetooth headset connected to it. (Not UseBTPhone: calls
		 * would then bypass the dongle and not be reported at all.)
		 * Android Auto may still ask for a microphone: then the -m
		 * source is used, if any.
		 */
		send_u32(T_COMMAND, 21);	/* UsePhoneMic */
		send_u32(T_COMMAND, 22);	/* UseBluetoothAudio */
	} else {
		send_u32(T_COMMAND, 7);		/* UseCarMic: the -m source */
		send_u32(T_COMMAND, 22);	/* sound stays on the phone / BT */
	}
	send_file_u32("/etc/android_work_mode", 1);
}

/* ------------------------------------------------------------------ */
/* stream parser                                                       */

static uint8_t hdr[16];
static size_t hdr_n;
static uint32_t cur_type, cur_len, cur_got;
static uint8_t *payload;
static int skipping;

static void handle_message(uint32_t type, const uint8_t *p, uint32_t n)
{
	uint32_t v = n >= 4 ? (uint32_t)p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24 : 0;

	switch (type) {
	case T_PLUGGED:
		cpy(st.conn, sizeof(st.conn),
		    v == 3 ? "carplay" : v == 5 ? "androidauto" : "phone");
		LOG("phone connected: %s (type %u)", st.conn, v);
		if (*st.bt_addr && (v == 3 || v == 5))
			known_add(st.bt_addr, v == 3 ? "CarPlay" : "AndroidAuto");
		state_write();
		break;
	case T_BOX_SETTINGS:
		DBG("box settings (%u bytes)", n);
		if (verbose > 1)
			DBG("  %s", (const char *)p);
		parse_devlist((const char *)p);
		parse_phone_info((const char *)p);
		state_write();
		break;
	case T_PAIR_PIN:
		snprintf(st.pin, sizeof(st.pin), "%.*s",
			 (int)strnlen((const char *)p, n), (const char *)p);
		st.pin_at = now_ms();
		LOG("pairing PIN %s", st.pin);
		state_write();
		break;
	case T_BT_CONNECT_START:
	case T_BT_CONNECTED: {
		char mac[18];

		snprintf(mac, sizeof(mac), "%.*s", (int)(n < 17 ? n : 17), (const char *)p);
		if (!valid_mac(mac))
			break;
		if (type == T_BT_CONNECTED) {
			LOG("bluetooth connected: %s", mac);
			snprintf(st.bt_addr, sizeof(st.bt_addr), "%s", mac);
			st.bt_connecting[0] = 0;
		} else {
			DBG("bluetooth connecting: %s", mac);
			snprintf(st.bt_connecting, sizeof(st.bt_connecting), "%s", mac);
		}
		state_write();
		break;
	}
	case T_BT_PAIRED_LIST:
		DBG("paired list (%u bytes)", n);
		parse_paired_list(p, n);
		state_write();
		break;
	case T_BT_NAME:
		snprintf(st.bt_name, sizeof(st.bt_name), "%.*s",
			 (int)strnlen((const char *)p, n), (const char *)p);
		state_write();
		break;
	case T_BT_DISCONNECT:
		DBG("bluetooth disconnected");
		st.bt_addr[0] = st.bt_connecting[0] = 0;
		state_write();
		break;
	case T_UNPLUGGED:
		LOG("phone disconnected");
		phone_reset();
		state_write();
		break;
	case T_PHASE:
		DBG("phase %u", v);
		break;
	case T_COMMAND:
		DBG("command %u", v);
		if (v == 1)		/* StartRecordMic */
			mic_on();
		else if (v == 2)	/* StopRecordMic */
			mic_stop();
		else if ((v == 506 || v == 507) && st.nav_speak != (v == 506)) {
			st.nav_speak = v == 506;	/* navigation announcement */
			state_write();
		}
		break;
	case T_AUDIO:		/* only 13-byte commands get here */
		if (n == 13) {
			uint32_t dt;
			int c = p[12];

			memcpy(&dt, p, 4);
			DBG("audio command %u (decode type %u)", c, dt);
			/* mic format: 3 = 8 kHz (calls), 5 = 16 kHz (assistant) */
			if ((c == 3 || c == 4 || c == 8) && (dt == 3 || dt == 5) &&
			    dt != (uint32_t)mic_decode) {
				mic_decode = dt;
				if (mic_fd >= 0) {	/* running at the old rate */
					mic_off();
					mic_on();
				}
			}
			if ((c == 6 || c == 7) && st.nav_speak != (c == 6)) {
				st.nav_speak = c == 6;	/* navigation announcement */
				state_write();
			}
			if (c == 4 || c == 8)		/* call / Siri start */
				mic_on();
			else if (c == 5 || c == 9)
				mic_stop();
			/*
			 * Android Auto sends no CallStatus (MediaData 100):
			 * the call state comes from the audio commands then
			 * (no name or number)
			 */
			if (!st.play_status_seen && (c == 14 || c == 4) && st.playing) {
				int p = drive_pos_now();

				st.playing = 0;		/* a call pauses the music */
				st.pos_ms = p;
				st.pos_at = wall_ms();
				pt_last = p;
				pt_last_at = now_ms();
			}
			if (!st.call_status_seen && (c == 14 || c == 4 || c == 5)) {
				st.call_state = c == 14 ? 2 : c == 4 ? 3 : 0;
				if (!st.call_state)
					st.call_name[0] = st.call_number[0] = 0;
				LOG("call %s", c == 14 ? "ringing" : c == 4 ? "active" : "ended");
				state_write();
			}
		}
		break;
	case T_VERSION:
		LOG("dongle firmware %.*s", (int)n, (const char *)p);
		snprintf(st.fw, sizeof(st.fw), "%.*s", (int)strnlen((const char *)p, n),
			 (const char *)p);
		state_write();
		break;
	case T_MEDIA: {
		const char *js = (const char *)p + 4;

		if (n < 4)
			break;
		if (v == 1 || v == 100 || v == 200) {
			/* payload is NUL-terminated by feed() */
			DBG("media %u: %s", v, js);
			if (v == 1)
				json_parse(js, media_cb);
			else if (v == 100)
				json_parse(js, call_cb);
			else
				handle_navi(js);
			state_write();
		} else if (v == 2 || v == 3) {
			/* album cover: subtype 3 on older, 2 on newer dongle
			 * firmware; find the JPEG/PNG start (stb_image reads
			 * both, whatever the file name) */
			uint32_t off = 4;

			while (off + 4 <= n && off < 64 &&
			       !(p[off] == 0xff && p[off + 1] == 0xd8) &&
			       memcmp(p + off, "\x89PNG", 4))
				off++;
			if (off + 4 > n || off >= 64) {
				DBG("media subtype %u (%u bytes): no image, starts %02x %02x %02x %02x",
				    v, n, p[4], p[5], p[6], p[7]);
				break;
			}
			save_file("cover.jpg", p + off, n - off);
			st.cover_ver++;
			DBG("cover %u bytes (subtype %u)", n - off, v);
			state_write();
		} else if (v == 201) {
			save_file("turn.png", p + 4, n - 4);
			st.icon_ver++;
			state_write();
		} else {
			DBG("media subtype %u (%u bytes)", v, n);
		}
		break;
	}
	default:
		DBG("message 0x%x (%u bytes)", type, n);
		if (verbose > 1 && n) {		/* -vv: readable payloads */
			char t[1024];
			uint32_t k;

			for (k = 0; k < n && k < sizeof(t) - 1; k++)
				t[k] = p[k] >= 32 && p[k] < 127 ? p[k] : '.';
			t[k] = 0;
			DBG("  %s", t);
		}
	}
}

static void feed(const uint8_t *d, size_t n)
{
	while (n) {
		if (hdr_n < 16) {
			size_t k = 16 - hdr_n < n ? 16 - hdr_n : n;
			uint32_t h[4];

			memcpy(hdr + hdr_n, d, k);
			hdr_n += k; d += k; n -= k;
			if (hdr_n < 16)
				return;
			memcpy(h, hdr, 16);
			if (h[0] != MAGIC || h[3] != ~h[2]) {
				/* resync: drop one byte */
				memmove(hdr, hdr + 1, 15);
				hdr_n = 15;
				continue;
			}
			cur_type = h[2];
			cur_len = h[1];
			cur_got = 0;
			if (cur_type == T_AUDIO && cur_len != 13) {	/* -v: audio rate */
				static long a_bytes, a_since;
				long t = now_ms();

				if (!a_since)
					a_since = t;
				a_bytes += cur_len;
				if (t - a_since >= 5000) {
					DBG("audio stream from the dongle: %ld bytes/s (not played)",
					    a_bytes * 1000 / (t - a_since));
					a_bytes = 0;
					a_since = t;
				}
			}
			skipping = cur_type == T_VIDEO ||
				   (cur_type == T_AUDIO && cur_len != 13) ||
				   cur_len > MAX_KEEP;
			free(payload);
			payload = skipping ? NULL : malloc(cur_len + 1);
			if (!skipping && !payload)
				skipping = 1;
			if (!cur_len) {
				if (!skipping)
					handle_message(cur_type, payload, 0);
				hdr_n = 0;
			}
			continue;
		}
		{
			size_t k = cur_len - cur_got < n ? cur_len - cur_got : n;

			if (!skipping)
				memcpy(payload + cur_got, d, k);
			cur_got += k; d += k; n -= k;
			if (cur_got == cur_len) {
				if (!skipping) {
					payload[cur_len] = 0;
					handle_message(cur_type, payload, cur_len);
				}
				hdr_n = 0;
			}
		}
	}
}

/* ------------------------------------------------------------------ */

static void on_signal(int sig)
{
	(void)sig;
	quit = 1;
}

static void set_role(const char *role)
{
	FILE *f = fopen(HP(ROLE), "w");

	if (f) {
		fputs(role, f);
		fclose(f);
	}
}

static void cmd_poll(void);

/* let the dongle look for its phones (the phone side starts the link) */
static void connect_phone(void)
{
	send_u32(T_COMMAND, 1002);	/* wifiConnect */
}

static void session(const char *path)
{
	static uint8_t buf[16384];
	long next_hb, wifi_at;
	int iface = 0;

	/* reset first: the dongle may hold a half-configured session */
	usb_fd = open(path, O_RDWR | O_CLOEXEC);
	if (usb_fd < 0) {
		LOG("open %s: %s%s", path, strerror(errno), errno == EACCES ?
		    " (no access: install the udev rule, see host/README.md)" : "");
		sleep(5);
		return;
	}
	ioctl(usb_fd, USBDEVFS_RESET, 0);
	close(usb_fd);
	usb_fd = -1;
	sleep(3);
	{
		char p2[64];

		if (find_dongle(p2, sizeof(p2)))
			return;
		usb_fd = open(p2, O_RDWR | O_CLOEXEC);
	}
	if (usb_fd < 0)
		return;
	LOG("endpoints: out 0x%02x, in 0x%02x", ep_out, ep_in);
	if (ioctl(usb_fd, USBDEVFS_CLAIMINTERFACE, &iface) < 0) {
		LOG("claim interface: %s", strerror(errno));
		goto out;
	}
	LOG("dongle opened");
	st.dongle = 1;
	state_write();
	hdr_n = 0;
	next_hb = now_ms() + 2000;	/* first heartbeat after init */
	dongle_init();
	wifi_at = now_ms() + 1000;

	while (!quit) {
		/* short reads while the microphone runs: 20 ms frames */
		struct usbdevfs_bulktransfer bt = { ep_in, sizeof(buf),
						    mic_fd >= 0 ? 20 : 200, buf };
		int r = ioctl(usb_fd, USBDEVFS_BULK, &bt);
		long t = now_ms();

		if (r > 0)
			feed(buf, r);
		else if (r < 0 && errno != ETIMEDOUT) {
			LOG("usb read: %s", strerror(errno));
			break;
		}
		if (wifi_at && t >= wifi_at) {
			connect_phone();
			wifi_at = 0;
		}
		cmd_poll();
		mic_pump();
		if (*st.pin && (t - st.pin_at > 120000 || strcmp(st.conn, "none"))) {
			st.pin[0] = 0;		/* pairing over */
			state_write();
		}
		if (t >= next_hb) {
			usb_send(T_HEARTBEAT, NULL, 0);
			next_hb = t + 2000;
		}
	}
out:
	mic_stop();
	close(usb_fd);
	usb_fd = -1;
	free(payload);
	payload = NULL;
}

/* ------------------------------------------------------------------ */
/* commands from tolino-ui (music control, voice assistant)            */

static int cmd_fd = -1;

static void cmd_open(void)
{
	struct sockaddr_un a = { .sun_family = AF_UNIX };

	cmd_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (cmd_fd < 0)
		return;
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", HP(CMD_SOCK));
	unlink(a.sun_path);
	if (bind(cmd_fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
		LOG("no command socket %s: %s", a.sun_path, strerror(errno));
		close(cmd_fd);
		cmd_fd = -1;
	}
}

/* Carlinkit key commands (type 0x08) */
enum { K_SIRI = 5, K_PLAY_PAUSE = 203, K_NEXT = 204, K_PREV = 205,
       K_PHONE_ANSWER = 300, K_PHONE_HANGUP = 301 /* also rejects */ };

static void cmd_poll(void)
{
	char b[32];
	ssize_t n;

	while (cmd_fd >= 0 && (n = recv(cmd_fd, b, sizeof(b) - 1, 0)) > 0) {
		b[n] = 0;
		if (!strcmp(b, "connect")) {	/* look for the phone again */
			if (usb_fd >= 0 && !strcmp(st.conn, "none")) {
				DBG("command from the UI: connect");
				connect_phone();
			}
			continue;
		}
		if (!strncmp(b, "forget ", 7) && valid_mac(b + 7)) {
			char mac[18];

			if (usb_fd < 0)
				continue;
			snprintf(mac, sizeof(mac), "%s", b + 7);
			LOG("forgetting phone %s", mac);
			usb_send(T_FORGET_BT_ADDR, mac, 18);	/* NUL-terminated */
			devlist_drop(mac);
			state_write();
			continue;
		}
		if (!strcmp(b, "disconnect") && usb_fd >= 0) {
			LOG("disconnecting the phone (UI)");
			usb_send(T_DISCONNECT_PHONE, NULL, 0);
			continue;
		}
		if (usb_fd < 0 || !strcmp(st.conn, "none")) {
			DBG("command %s ignored: no phone", b);
			continue;
		}
		DBG("command from the UI: %s", b);
		if (!strcmp(b, "playpause")) {
			send_u32(T_COMMAND, K_PLAY_PAUSE);
			if (!st.play_status_seen) {	/* Android Auto: guess it */
				int p = drive_pos_now();	/* bar stops / goes on here */

				st.playing = !st.playing;
				st.pos_ms = p;
				st.pos_at = wall_ms();
				pt_last = p;
				pt_last_at = now_ms();
				play_toggled_at = now_ms();
				state_write();
			}
		} else if (!strcmp(b, "next") || !strcmp(b, "prev")) {
			send_u32(T_COMMAND, b[0] == 'n' ? K_NEXT : K_PREV);
			play_toggled_at = now_ms();
			if (!st.play_status_seen && !st.playing) {
				st.playing = 1;
				state_write();
			}
		} else if (!strcmp(b, "assistant")) {
			send_u32(T_COMMAND, K_SIRI);
		} else if (!strcmp(b, "answer")) {
			send_u32(T_COMMAND, K_PHONE_ANSWER);
		} else if (!strcmp(b, "hangup")) {
			send_u32(T_COMMAND, K_PHONE_HANGUP);
		}
	}
}

/* feed recorded-style messages through the normal parser (no dongle) */
static void demo_msg(uint32_t sub, const char *json)
{
	size_t n = strlen(json);
	uint8_t *p = malloc(4 + n + 1);

	memcpy(p, &sub, 4);
	memcpy(p + 4, json, n + 1);
	handle_message(T_MEDIA, p, 4 + n + 1);
	free(p);
}

static void demo(void)
{
	uint32_t cp = 3;

	handle_message(T_PLUGGED, (uint8_t *)&cp, 4);
	sleep(3);
	demo_msg(1, "{\"MediaSongName\":\"Tausend Fragen\",\"MediaArtistName\":"
		 "\"Die \u00c4rzte & Friends\",\"MediaAlbumName\":\"Stra\u00dfenmusik "
		 "Live\",\"MediaAPPName\":\"Spotify\",\"MediaPlayStatus\":1}");
	sleep(3);
	demo_msg(200, "{\"NaviStatus\":1,\"NaviDestinationName\":\"M\u00fcnchen "
		 "Marienplatz\",\"NaviDistanceToDestination\":48200,"
		 "\"NaviTimeToDestination\":2460,\"NaviAPPName\":\"Apple Maps\"}");
	demo_msg(200, "{\"NaviRoadName\":\"Leopoldstra\u00dfe\",\"NaviOrderType\":6,"
		 "\"NaviTurnAngle\":2,\"NaviTurnSide\":2,\"NaviManeuverType\":2}");
	for (int d = 450; d >= 150 && !quit; d -= 50) {
		char j[64];

		snprintf(j, sizeof(j), "{\"NaviRemainDistance\":%d}", d);
		demo_msg(200, j);
		sleep(2);
	}
	demo_msg(200, "{\"NaviRoadName\":\"Mittlerer Ring\",\"NaviOrderType\":16,"
		 "\"NaviRoundaboutExit\":2,\"NaviManeuverType\":29,"
		 "\"NaviRemainDistance\":1200}");
	sleep(6);
	demo_msg(100, "{\"CallStatus\":2,\"CallDirection\":1,\"CallName\":"
		 "\"Max Mustermann\",\"CallNumber\":\"+49 89 1234567\"}");
	sleep(6);
	demo_msg(100, "{\"CallStatus\":0}");
	sleep(4);
	demo_msg(200, "{\"NaviRoadName\":\"Rosenstra\u00dfe\",\"NaviManeuverType\":12,"
		 "\"NaviRemainDistance\":80}");
	sleep(6);
	handle_message(T_UNPLUGGED, NULL, 0);
}

int main(int argc, char **argv)
{
	struct sigaction sa = { .sa_handler = on_signal };
	char path[64];
	int waiting = 0;

	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-v"))
			verbose = 1;
		else if (!strcmp(argv[i], "-vv"))
			verbose = 2;
		else if (!strcmp(argv[i], "-m") && i + 1 < argc)
			mic_cmd = argv[++i];
		else if (!strcmp(argv[i], "--audio") && i + 1 < argc)
			phone_audio = strcmp(argv[++i], "host") != 0;
		else if (strcmp(argv[i], "--demo")) {
			fprintf(stderr, "usage: tolino-carlink [-v|-vv] [--audio phone|host]\n"
				"                      [-m 'mic command, %%d = rate'] [--demo]\n");
			return 1;
		}
	}
	if (getenv("TOLINO_CARLINK_MIC"))
		mic_cmd = getenv("TOLINO_CARLINK_MIC");
	if (argc > 1 && !strcmp(argv[argc - 1], "--demo")) {
		mkdir(HP(RUN_DIR), 0755);
		state_reset();
		demo();
		return 0;
	}
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	mkdir(HP(RUN_DIR), 0755);
	cmd_open();
	state_reset();
	state_write();
	set_role("host");

	while (!quit) {
		if (find_dongle(path, sizeof(path))) {
			if (!waiting++)
				LOG("waiting for the Carlinkit dongle");
			cmd_poll();		/* drop commands: no dongle */
			sleep(2);
			continue;
		}
		waiting = 0;
		session(path);
		state_reset();
		state_write();
		if (!quit)
			sleep(2);
	}
	state_reset();
	state_write();
	return 0;
}
