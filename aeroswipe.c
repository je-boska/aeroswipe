// aeroswipe: N-finger horizontal trackpad swipes -> AeroSpace workspace switch.
//
// Reads raw contact frames from the private MultitouchSupport framework
// (the same source MiddleClick / Jitouch use) instead of an event tap on
// window-server gesture events. Frames arrive in order, per device, with
// stable finger identifiers, independent of focus or system gesture routing.
//
// Devices are re-attached on wake and when a trackpad is (re)connected.

#include <ApplicationServices/ApplicationServices.h>
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

// ---------------------------------------------------------------------------
// MultitouchSupport.framework (private)

typedef struct {
	float x, y;
} MTPoint;

typedef struct {
	MTPoint position, velocity;
} MTVector;

typedef struct {
	int frame;
	double timestamp;
	int identifier;
	int state;
	int finger_id;
	int hand_id;
	MTVector normalized; // position 0..1, origin bottom-left
	float size;
	int zero1;
	float angle, major_axis, minor_axis;
	MTVector mm;
	int zero2[2];
	float unk2;
} MTTouch;

_Static_assert(sizeof(MTTouch) == 96, "MTTouch layout");

enum { MT_STATE_MAKE_TOUCH = 3, MT_STATE_TOUCHING = 4 };

typedef void* MTDeviceRef;
typedef int (*MTContactCallback)(MTDeviceRef, MTTouch*, int, double, int);

CFMutableArrayRef MTDeviceCreateList(void);
void MTRegisterContactFrameCallback(MTDeviceRef, MTContactCallback);
void MTUnregisterContactFrameCallback(MTDeviceRef, MTContactCallback);
int MTDeviceStart(MTDeviceRef, int);
int MTDeviceStop(MTDeviceRef);

// ---------------------------------------------------------------------------
// Config

#define MAX_CMD 1024

static struct {
	int fingers;
	float distance; // centroid travel, fraction of pad width
	float ratio; // required |dx| / |dy|
	bool debug;
	bool block_scroll; // swallow scroll events while a swipe is on the pad
	char left_cmd[MAX_CMD]; // fingers move left
	char right_cmd[MAX_CMD]; // fingers move right
} cfg = {
	.fingers = 4,
	.distance = 0.10f,
	.ratio = 1.5f,
	.debug = false,
	.block_scroll = true,
	// Natural direction: fingers left -> next workspace, like the old setup.
	.left_cmd = "aerospace list-workspaces --monitor focused | aerospace workspace --wrap-around --stdin next",
	.right_cmd = "aerospace list-workspaces --monitor focused | aerospace workspace --wrap-around --stdin prev",
};

static void logmsg(const char* fmt, ...)
{
	char ts[32];
	time_t now = time(NULL);
	strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&now));
	fprintf(stderr, "%s ", ts);
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
	fflush(stderr);
}

static char* trim(char* s)
{
	while (isspace((unsigned char)*s))
		s++;
	char* e = s + strlen(s);
	while (e > s && isspace((unsigned char)e[-1]))
		*--e = 0;
	return s;
}

// ~/.config/aeroswipe/config: "key = value" lines, '#' comments.
static void load_config(void)
{
	const char* home = getenv("HOME");
	if (!home)
		return;
	char path[1024];
	snprintf(path, sizeof path, "%s/.config/aeroswipe/config", home);
	FILE* f = fopen(path, "r");
	if (!f) {
		logmsg("no config at %s, using defaults", path);
		return;
	}
	char line[MAX_CMD + 64];
	while (fgets(line, sizeof line, f)) {
		char* s = trim(line);
		if (!*s || *s == '#')
			continue;
		char* eq = strchr(s, '=');
		if (!eq)
			continue;
		*eq = 0;
		char* key = trim(s);
		char* val = trim(eq + 1);
		if (!strcmp(key, "fingers"))
			cfg.fingers = atoi(val);
		else if (!strcmp(key, "distance"))
			cfg.distance = strtof(val, NULL);
		else if (!strcmp(key, "ratio"))
			cfg.ratio = strtof(val, NULL);
		else if (!strcmp(key, "debug"))
			cfg.debug = !strcmp(val, "true") || !strcmp(val, "1");
		else if (!strcmp(key, "block_scroll"))
			cfg.block_scroll = !strcmp(val, "true") || !strcmp(val, "1");
		else if (!strcmp(key, "swipe_left"))
			snprintf(cfg.left_cmd, sizeof cfg.left_cmd, "%s", val);
		else if (!strcmp(key, "swipe_right"))
			snprintf(cfg.right_cmd, sizeof cfg.right_cmd, "%s", val);
		else
			logmsg("config: unknown key '%s'", key);
	}
	fclose(f);
	logmsg("config loaded from %s", path);
}

// ---------------------------------------------------------------------------
// Action

static void run_shell(const char* cmd)
{
	pid_t pid;
	char* argv[] = { "/bin/sh", "-c", (char*)cmd, NULL };
	int err = posix_spawn(&pid, "/bin/sh", NULL, NULL, argv, environ);
	if (err)
		logmsg("spawn failed: %s", strerror(err));
	// SIGCHLD is ignored, so children are reaped automatically.
}

// ---------------------------------------------------------------------------
// Recognizer (one per device; each device's frames arrive in order)

#define MAX_DEVICES 8

typedef struct {
	MTDeviceRef dev;
	bool tracking; // exactly cfg.fingers down, baseline set
	bool fired; // already fired during this touch sequence
	bool latched; // cfg.fingers were down at some point in this sequence
	float x0, y0; // baseline centroid
	int ids[16]; // finger identifiers forming the baseline (sorted)
} recognizer;

static recognizer g_rec[MAX_DEVICES];
static pthread_mutex_t g_rec_lock = PTHREAD_MUTEX_INITIALIZER;

// Scroll blocking state, read by the event tap on the main thread.
// g_block_scroll: number of devices with a latched (swipe-sized) touch.
// g_block_momentum: a latched touch just ended; drop its inertial scroll
// until the next real (non-momentum) scroll event.
static atomic_int g_block_scroll = 0;
static atomic_bool g_block_momentum = false;

static void set_latched(recognizer* r, bool on)
{
	if (r->latched == on)
		return;
	r->latched = on;
	if (on) {
		atomic_fetch_add(&g_block_scroll, 1);
	} else {
		atomic_fetch_sub(&g_block_scroll, 1);
		atomic_store(&g_block_momentum, true);
	}
}

static recognizer* rec_for(MTDeviceRef dev)
{
	for (int i = 0; i < MAX_DEVICES; i++)
		if (g_rec[i].dev == dev)
			return &g_rec[i];
	for (int i = 0; i < MAX_DEVICES; i++)
		if (!g_rec[i].dev) {
			memset(&g_rec[i], 0, sizeof g_rec[i]);
			g_rec[i].dev = dev;
			return &g_rec[i];
		}
	return NULL;
}

static int cmp_int(const void* a, const void* b)
{
	return *(const int*)a - *(const int*)b;
}

static int contact_frame(MTDeviceRef dev, MTTouch* t, int n, double ts, int frame)
{
	(void)ts;
	(void)frame;

	pthread_mutex_lock(&g_rec_lock);
	recognizer* r = rec_for(dev);
	if (!r)
		goto out;

	int ids[16];
	int count = 0;
	float cx = 0, cy = 0;
	for (int i = 0; i < n && count < 16; i++) {
		if (t[i].state != MT_STATE_MAKE_TOUCH && t[i].state != MT_STATE_TOUCHING)
			continue;
		ids[count++] = t[i].identifier;
		cx += t[i].normalized.position.x;
		cy += t[i].normalized.position.y;
	}

	if (count == 0) {
		// All fingers up: re-arm.
		r->tracking = false;
		r->fired = false;
		set_latched(r, false);
		goto out;
	}

	// Once a swipe-sized touch is on the pad, block scrolling until every
	// finger lifts (fingers leave one by one, so the tail looks like a
	// 2-finger scroll otherwise).
	if (count >= cfg.fingers)
		set_latched(r, true);

	if (count != cfg.fingers || r->fired) {
		r->tracking = false;
		goto out;
	}

	cx /= count;
	cy /= count;
	qsort(ids, count, sizeof ids[0], cmp_int);

	// New baseline whenever the set of fingers changes (finger added,
	// lifted, or re-identified), so a different hand position never
	// produces a phantom jump in the centroid.
	if (!r->tracking || memcmp(ids, r->ids, count * sizeof ids[0])) {
		r->tracking = true;
		r->x0 = cx;
		r->y0 = cy;
		memcpy(r->ids, ids, count * sizeof ids[0]);
		goto out;
	}

	float dx = cx - r->x0;
	float dy = cy - r->y0;

	if (cfg.debug)
		logmsg("dev=%p dx=%+.3f dy=%+.3f", dev, dx, dy);

	if (fabsf(dx) >= cfg.distance && fabsf(dx) >= cfg.ratio * fabsf(dy)) {
		r->fired = true;
		r->tracking = false;
		const char* cmd = dx < 0 ? cfg.left_cmd : cfg.right_cmd;
		if (cfg.debug)
			logmsg("swipe %s", dx < 0 ? "left" : "right");
		run_shell(cmd);
	}

out:
	pthread_mutex_unlock(&g_rec_lock);
	return 0;
}

// ---------------------------------------------------------------------------
// Device management

static CFMutableArrayRef g_devices = NULL;

static void detach_devices(void)
{
	if (!g_devices)
		return;
	for (CFIndex i = 0; i < CFArrayGetCount(g_devices); i++) {
		MTDeviceRef d = (MTDeviceRef)CFArrayGetValueAtIndex(g_devices, i);
		MTUnregisterContactFrameCallback(d, contact_frame);
		MTDeviceStop(d);
	}
	CFRelease(g_devices);
	g_devices = NULL;

	pthread_mutex_lock(&g_rec_lock);
	memset(g_rec, 0, sizeof g_rec);
	atomic_store(&g_block_scroll, 0);
	pthread_mutex_unlock(&g_rec_lock);
}

static void attach_devices(void)
{
	detach_devices();
	g_devices = MTDeviceCreateList();
	CFIndex n = g_devices ? CFArrayGetCount(g_devices) : 0;
	for (CFIndex i = 0; i < n; i++) {
		MTDeviceRef d = (MTDeviceRef)CFArrayGetValueAtIndex(g_devices, i);
		MTRegisterContactFrameCallback(d, contact_frame);
		MTDeviceStart(d, 0);
	}
	logmsg("attached %ld multitouch device(s)", (long)n);
}

// Re-attach shortly after an event, coalescing bursts (wake fires several
// device notifications at once).
static CFRunLoopTimerRef g_reattach_timer = NULL;

static void reattach_fire(CFRunLoopTimerRef timer, void* info)
{
	(void)timer;
	(void)info;
	attach_devices();
}

static void schedule_reattach(const char* why)
{
	logmsg("re-attach scheduled: %s", why);
	CFAbsoluteTime when = CFAbsoluteTimeGetCurrent() + 1.5;
	if (g_reattach_timer) {
		CFRunLoopTimerSetNextFireDate(g_reattach_timer, when);
		return;
	}
	g_reattach_timer = CFRunLoopTimerCreate(NULL, when, 1e9, 0, 0, reattach_fire, NULL);
	CFRunLoopAddTimer(CFRunLoopGetMain(), g_reattach_timer, kCFRunLoopCommonModes);
}

// Sleep / wake
static io_connect_t g_pm_port;

static void power_cb(void* refcon, io_service_t service, natural_t type, void* arg)
{
	(void)refcon;
	(void)service;
	switch (type) {
	case kIOMessageCanSystemSleep:
	case kIOMessageSystemWillSleep:
		IOAllowPowerChange(g_pm_port, (long)arg);
		break;
	case kIOMessageSystemHasPoweredOn:
		schedule_reattach("system woke");
		break;
	}
}

// Trackpad hot-plug (Magic Trackpad connect, and devices re-created on wake)
static bool g_initial_match_done = false;

static void device_added(void* refcon, io_iterator_t it)
{
	(void)refcon;
	bool any = false;
	io_object_t o;
	while ((o = IOIteratorNext(it))) {
		any = true;
		IOObjectRelease(o);
	}
	if (any && g_initial_match_done)
		schedule_reattach("multitouch device appeared");
}

static void setup_notifications(void)
{
	IONotificationPortRef pm_notify;
	io_object_t pm_notifier;
	g_pm_port = IORegisterForSystemPower(NULL, &pm_notify, power_cb, &pm_notifier);
	if (g_pm_port)
		CFRunLoopAddSource(CFRunLoopGetMain(),
			IONotificationPortGetRunLoopSource(pm_notify), kCFRunLoopCommonModes);
	else
		logmsg("warning: IORegisterForSystemPower failed");

	IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
	CFRunLoopAddSource(CFRunLoopGetMain(),
		IONotificationPortGetRunLoopSource(port), kCFRunLoopCommonModes);
	io_iterator_t it;
	kern_return_t kr = IOServiceAddMatchingNotification(port, kIOFirstMatchNotification,
		IOServiceMatching("AppleMultitouchDevice"), device_added, NULL, &it);
	if (kr == KERN_SUCCESS)
		device_added(NULL, it); // drain to arm the notification
	else
		logmsg("warning: device notification failed (%d)", kr);
	g_initial_match_done = true;
}

// ---------------------------------------------------------------------------
// Scroll suppression
//
// With "Swipe between full-screen apps" off, macOS turns a 4-finger swipe
// into ordinary scroll events. An active event tap drops them while the
// recognizer has a swipe-sized touch latched. Needs Accessibility.

static CFMachPortRef g_tap = NULL;

static CGEventRef tap_cb(CGEventTapProxy proxy, CGEventType type, CGEventRef ev, void* info)
{
	(void)proxy;
	(void)info;
	if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
		if (g_tap)
			CGEventTapEnable(g_tap, true);
		return ev;
	}
	if (type != kCGEventScrollWheel)
		return ev;

	bool momentum = CGEventGetIntegerValueField(ev, kCGScrollWheelEventMomentumPhase) != 0;
	if (atomic_load(&g_block_scroll) > 0)
		return NULL;
	if (momentum) {
		if (atomic_load(&g_block_momentum))
			return NULL;
	} else {
		atomic_store(&g_block_momentum, false);
	}
	return ev;
}

static void ensure_tap(void)
{
	if (g_tap) {
		if (!CGEventTapIsEnabled(g_tap)) {
			logmsg("event tap was disabled, re-enabling");
			CGEventTapEnable(g_tap, true);
		}
		return;
	}
	g_tap = CGEventTapCreate(kCGSessionEventTap, kCGHeadInsertEventTap,
		kCGEventTapOptionDefault, CGEventMaskBit(kCGEventScrollWheel), tap_cb, NULL);
	if (!g_tap)
		return;
	CFRunLoopSourceRef src = CFMachPortCreateRunLoopSource(NULL, g_tap, 0);
	CFRunLoopAddSource(CFRunLoopGetMain(), src, kCFRunLoopCommonModes);
	CFRelease(src);
	CGEventTapEnable(g_tap, true);
	logmsg("scroll blocking active");
}

static void tap_timer_fire(CFRunLoopTimerRef timer, void* info)
{
	(void)timer;
	(void)info;
	ensure_tap();
}

static void setup_scroll_block(void)
{
	const void* keys[] = { kAXTrustedCheckOptionPrompt };
	const void* vals[] = { kCFBooleanTrue };
	CFDictionaryRef opts = CFDictionaryCreate(NULL, keys, vals, 1,
		&kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
	bool trusted = AXIsProcessTrustedWithOptions(opts);
	CFRelease(opts);

	ensure_tap();
	if (!g_tap)
		logmsg("scroll blocking waiting for Accessibility permission (trusted=%d)", trusted);
	// Keep retrying (permission granted later) and re-enable if macOS
	// disabled the tap (e.g. across sleep).
	CFRunLoopTimerRef t = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent() + 5, 5, 0, 0,
		tap_timer_fire, NULL);
	CFRunLoopAddTimer(CFRunLoopGetMain(), t, kCFRunLoopCommonModes);
}

// ---------------------------------------------------------------------------

int main(void)
{
	signal(SIGCHLD, SIG_IGN);
	signal(SIGPIPE, SIG_IGN);

	load_config();
	logmsg("aeroswipe: fingers=%d distance=%.3f ratio=%.2f block_scroll=%d debug=%d",
		cfg.fingers, cfg.distance, cfg.ratio, cfg.block_scroll, cfg.debug);
	logmsg("left:  %s", cfg.left_cmd);
	logmsg("right: %s", cfg.right_cmd);

	if (cfg.fingers < 2 || cfg.fingers > 16) {
		logmsg("fingers must be 2..16");
		return 1;
	}

	setup_notifications();
	attach_devices();
	if (cfg.block_scroll)
		setup_scroll_block();
	CFRunLoopRun();
	return 0;
}
