// SPDX-License-Identifier: GPL-2.0-only
/* OS4.0.2 Vermeer. Use the vendor NDK sensor bridge, without polling lux. */
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

enum { LIGHT = 5, PROXIMITY = 8 };
/* N11's seven-byte 0x51 accepts the AOD DBV in its last two bytes.
 * Keep the existing covered token outside the visible DBV range.
 */
enum { COVERED = 3, MIN_DBV = 0x155, MAX_DBV = 0xfff, WINDOW_MS = 250 };

enum { COVER_MS = 500, RETRY_MS = 250, MAX_RETRIES = 3 };
enum { REFERENCE_MS = 1500, UNCOVER_MS = 350 };
enum { FALL_MIN_MS = 60, FALL_MAX_MS = 650, SHADE_MS = 800 };
enum { PALM_MIN_MS = 100, PALM_MAX_MS = 1100, PALM_GAP_MS = 250 };
/* On-change ALS must be able to resolve the intermediate samples. */
enum { LIGHT_PERIOD_US = 20000 };

struct ambient {
	unsigned int session, sent, dbv;
	bool near;
	float sum;
	unsigned int count;
	int64_t deadline, cover_at, retry_at;
	unsigned int retries;
	float reference, minimum, last_lux;
	int64_t reference_at, uncover_at, fall_at, light_at;
	int64_t prox_timestamp;
	unsigned int steps, middle, tail;
	int64_t palm_at;
	float palm_low;
	unsigned int palm_steps, bands;
	bool steep;
	enum { NO_OPTICAL, DARK, PALM } optical;
};

/* Board tuning, not a stock lux table. Keep the two DTBO endpoints. */
static unsigned int light_dbv(float lux)
{
	static const struct { unsigned int lux, dbv; } curve[] = {
		{ 0, MIN_DBV }, { 5, 900 }, { 20, 1800 }, { 70, 3000 },
		{ 150, 3700 }, { 300, MAX_DBV },
	};

	for (unsigned int i = 1; i < sizeof(curve) / sizeof(curve[0]); i++) {
		if (lux <= curve[i].lux) {
			float t = (lux - curve[i - 1].lux) / (curve[i].lux - curve[i - 1].lux);

			return curve[i - 1].dbv +
			       (unsigned int)(t * (curve[i].dbv - curve[i - 1].dbv) + 0.5f);
		}
	}
	return MAX_DBV;
}

static unsigned int target(const struct ambient *a)
{
	unsigned int level = a->near ? COVERED : (a->dbv ? a->dbv : MIN_DBV);

	if (level == a->sent)
		return 0;
	if (level > MIN_DBV && level < MAX_DBV &&
	    level + 48 > a->sent && level < a->sent + 48)
		return 0;
	return level;
}

/* Do not depend on a further on-change event to finish a window. */
static unsigned int flush_light(struct ambient *a, int64_t now)
{
	if (!a->count || now < a->deadline)
		return 0;
	/* An on-change sensor need not repeat the last sample. A window
	 * spanning a large transition must settle at its final brightness.
	 */
	float mean = a->sum / a->count;

	if (a->last_lux > mean * 2 || a->last_lux * 2 < mean)
		mean = a->last_lux;
	a->dbv = light_dbv(mean);
	a->count = 0;
	a->sum = 0;
	return target(a);
}

/* A fast crossing can skip the second middle sample. Still require a
 * longer sequence of falling samples, including the tail near zero.
 */
static bool falling_edge(const struct ambient *a)
{
	return (a->steps >= 4 && a->middle >= 2) ||
	       (a->steps >= 5 && a->middle == 1 && a->tail >= 3);
}

/*
 * OS4 sometimes reports far throughout a palm cover. The TCS3720 then
 * records a short ramp through several intermediate levels to near zero.
 * A single drop (including lights out), slow fades and partial shadows
 * are insufficient. Use sensor time, since suspend can batch the ramp.
 */
static void check_fall(struct ambient *a, float lux, int64_t now)
{
	/* Near the sensor floor a palm can produce a small upward fluctuation.
	 * Do not count it as a step or extend the original time window.
	 */
	if (falling_edge(a) && lux * 8 <= a->reference &&
	    lux >= a->last_lux && lux <= a->last_lux + 0.75f)
		return;
	if (a->reference < 12 || lux >= a->last_lux ||
	    lux > a->reference * 0.95f ||
	    (a->steps && now <= a->light_at)) {
		a->steps = 0;
		return;
	}
	if (!a->steps) {
		if (a->last_lux < a->reference * 0.85f)
			return;
		a->fall_at = now;
		a->middle = 0;
		a->tail = 0;
	}
	if (a->middle == 1 && a->last_lux >= a->reference * 0.25f &&
	    lux <= a->reference * 0.1f && now - a->light_at <= 60)
		a->tail = 1;
	else if (a->tail)
		a->tail++;
	a->steps++;
	if (lux > a->reference * 0.1f && lux < a->reference * 0.85f)
		a->middle++;
	if (falling_edge(a) && now - a->fall_at >= FALL_MIN_MS &&
	    lux <= 1.5f && lux * 12 <= a->reference &&
	    (lux > 0 || a->last_lux * 8 <= a->reference)) {
		a->optical = DARK;
		a->cover_at = now + SHADE_MS;
		a->steps = 0;
	}
}

/* Light can leak around a palm. Require a dense sweep through three
 * brightness ranges before accepting a higher floor. Count only new
 * lows, so noise around a stationary shadow cannot complete the sweep.
 */
static bool palm_sweep(struct ambient *a, float lux, int64_t now)
{
	enum { HIGH = 1, MID = 2, LOW = 4 };
	float ref = a->reference;

	if (ref < 20 || lux > ref * 0.85f ||
	    (a->palm_steps && (now <= a->light_at ||
			       now - a->light_at > PALM_GAP_MS ||
			       now - a->palm_at > PALM_MAX_MS ||
			       lux > a->palm_low + ref * 0.08f))) {
		a->palm_steps = 0;
		return false;
	}
	if (!a->palm_steps) {
		if (a->last_lux < ref * 0.85f)
			return false;
		a->palm_at = now;
		a->bands = 0;
		a->steep = false;
	} else if (lux >= a->palm_low) {
		return false;
	} else if (now - a->light_at <= 50 && a->palm_low - lux >= ref * 0.05f) {
		a->steep = true;
	}
	a->palm_low = lux;
	a->palm_steps++;
	/* Allow a half-lux fluctuation at the endpoint, still capped at 12 lux. */
	if (lux > ref * 0.60f)
		a->bands |= HIGH;
	else if (lux > ref * 0.40f)
		a->bands |= MID;
	else if (lux > ref * 0.20f + 0.5f)
		a->bands |= LOW;
	else
		return a->bands == (HIGH | MID | LOW) && a->steep && a->palm_steps >= 7 &&
		       now - a->palm_at >= PALM_MIN_MS &&
		       lux > 0 && lux <= 12;
	return false;
}

static void check_light(struct ambient *a, float lux, int64_t now)
{
	float limit = a->reference * (a->optical == PALM ? 0.30f : 0.125f);

	if (a->optical && a->cover_at && lux > limit) {
		a->optical = NO_OPTICAL;
		a->cover_at = 0;
	}
	if (!a->near && !a->cover_at) {
		if (a->steps && now - a->fall_at > FALL_MAX_MS)
			a->steps = 0;
		if (!a->steps && !a->palm_steps && now - a->reference_at >= REFERENCE_MS) {
			a->reference = a->last_lux;
			a->reference_at = now;
		}
		if (lux >= a->reference) {
			a->reference = lux;
			a->reference_at = now;
		}
		check_fall(a, lux, now);
		if (!a->cover_at && palm_sweep(a, lux, now)) {
			a->optical = PALM;
			a->cover_at = now + SHADE_MS;
			a->steps = 0;
		}
		if (a->cover_at)
			a->palm_steps = 0;
		a->minimum = lux;
		return;
	}

	/* A missing far event must not latch Display Off. Require a sustained
	 * rebound from the covered minimum back towards the pre-cover light.
	 */
	if (!a->dbv || lux < a->minimum)
		a->minimum = lux;
	if (lux >= a->minimum + 2 && lux >= a->minimum * 2 &&
	    lux >= a->reference * (a->optical ? 0.3f : 0.6f)) {
		if (!a->uncover_at)
			a->uncover_at = now + UNCOVER_MS;
	} else {
		a->uncover_at = 0;
	}
}

static unsigned int update(struct ambient *a, int type, float value, int64_t now)
{
	if (!(value >= 0))
		return 0;
	if (type == PROXIMITY) {
		a->steps = 0;
		a->palm_steps = 0;
		a->uncover_at = 0;
		/* Proximity is on-change. A repeated near must not restart the timer. */
		if (value < 1) {
			if (!a->near && (!a->cover_at || a->cover_at > now + COVER_MS))
				a->cover_at = now + COVER_MS;
			a->optical = NO_OPTICAL;
			return 0;
		}
		a->cover_at = 0;
		a->optical = NO_OPTICAL;
		a->near = false;
		return target(a);
	}
	if (type != LIGHT || now < a->light_at)
		return 0;
	/* Don't wait for another event (or an awake CPU) after a sparse
	 * light/dark transition. A single step changes DBV only.
	 */
	bool jump = (value <= 1.5f && a->last_lux >= 12) ||
		    (value >= 12 && a->last_lux <= 1.5f);

	check_light(a, value, now);
	a->light_at = now;
	a->last_lux = value;
	if (a->near || !a->dbv || jump) {
		a->dbv = light_dbv(value);
		a->count = 0;
		a->sum = 0;
		return target(a);
	}
	if (!a->count)
		a->deadline = now + WINDOW_MS;
	a->sum += value > 300 ? 300 : value;
	a->count++;
	return flush_light(a, now);
}

/* A failed Display On or Off can leave the wrong frame indefinitely
 * when both sensors are stable. Retry the current target, never a saved DBV.
 */
static void write_result(struct ambient *a, unsigned int level, bool ok, int64_t now)
{
	a->sent = ok ? level : 0;
	a->retry_at = 0;
	if (ok)
		a->retries = 0;
	else if (a->retries < MAX_RETRIES) {
		a->retries++;
		a->retry_at = now + RETRY_MS;
	}
}

static unsigned int expire(struct ambient *a, int64_t now)
{
	unsigned int level = flush_light(a, now);

	if (a->uncover_at && now >= a->uncover_at) {
		a->reference = a->last_lux;
		a->reference_at = now;
		a->uncover_at = 0;
		a->cover_at = 0;
		a->optical = NO_OPTICAL;
		a->near = false;
		level = target(a);
	}
	if (a->cover_at && now >= a->cover_at && !a->uncover_at) {
		a->cover_at = 0;
		a->near = true;
		level = target(a);
	}
	if (a->retry_at && now >= a->retry_at) {
		a->retry_at = 0;
		level = target(a);
	}
	return level;
}

static int hold_ms(const struct ambient *a, int64_t now)
{
	int64_t next = 0;

	if (a->cover_at && !a->uncover_at)
		next = a->cover_at;
	if (a->uncover_at && (!next || a->uncover_at < next))
		next = a->uncover_at;
	if (a->retry_at && (!next || a->retry_at < next))
		next = a->retry_at;
	/* Only keep the AP awake across a large pending brightness change,
	 * never for steady-state indoor flicker averaging.
	 */
	if (a->count) {
		int target_dbv = (int)light_dbv(a->last_lux);
		int base_dbv = (int)(a->sent > COVERED ? a->sent : a->dbv);

		if (target_dbv - base_dbv >= 256 || base_dbv - target_dbv >= 256) {
			if (!next || a->deadline < next)
				next = a->deadline;
		}
	}
	if (!next)
		return 0;
	int64_t ms = (next > now ? next - now : 0) + 150;

	return ms > 1500 ? 1500 : (int)ms;
}

static int next_timeout(const struct ambient *a, int64_t now)
{
	int64_t next = a->count ? a->deadline : 0;

	if (a->cover_at && !a->uncover_at && (!next || a->cover_at < next))
		next = a->cover_at;
	if (a->uncover_at && (!next || a->uncover_at < next))
		next = a->uncover_at;
	if (a->retry_at && (!next || a->retry_at < next))
		next = a->retry_at;
	return !next ? -1 : next > now ? next - now : 0;
}

/* Ignore stale or replayed proximity samples. */
static bool fresh_proximity(struct ambient *a, int64_t timestamp)
{
	if (timestamp <= 0)
		return true;
	if (timestamp <= a->prox_timestamp)
		return false;
	a->prox_timestamp = timestamp;
	return true;
}

#ifndef HOST_TEST
/* arm64 ASensorEvent and the subset of the Bionic/NDK ABI used here. */
struct event {
	int version, sensor, type, reserved;
	int64_t timestamp;
	float data[16];
	uint32_t flags, padding[3];
};
_Static_assert(sizeof(struct event) == 104, "ASensorEvent");
struct pollfd { int fd; short events, revents; };
extern int open(const char *, int, ...);
extern int close(int);
extern long pread(int, void *, size_t, long);
extern long write(int, const void *, size_t);
extern int poll(struct pollfd *, unsigned int, int);
extern int strcmp(const char *, const char *);
extern char *strstr(const char *, const char *);
extern int sscanf(const char *, const char *, ...);
extern int snprintf(char *, size_t, const char *, ...);
extern int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
extern void _exit(int) __attribute__((noreturn));
extern void configure(size_t, bool) __asm__("_ZN7android8hardware22configureRpcThreadpoolEmb");
extern void join(void) __asm__("_ZN7android8hardware17joinRpcThreadpoolEv");
extern void *ALooper_prepare(int);
extern int ALooper_pollOnce(int, int *, int *, void **);
extern void ALooper_wake(void *);
extern void *ASensorManager_getInstance(void);
extern int ASensorManager_getSensorList(void *, const void *const **);
extern const char *ASensor_getName(const void *);
extern int ASensor_getType(const void *);
extern const void *ASensorManager_getDefaultSensor(void *, int);
extern void *ASensorManager_createEventQueue(void *, void *, int, int (*)(int, int, void *), void *);
extern int ASensorManager_destroyEventQueue(void *, void *);
extern int ASensorEventQueue_registerSensor(void *, const void *, int, int);
extern int ASensorEventQueue_disableSensor(void *, const void *);
extern long ASensorEventQueue_getEvents(void *, struct event *, size_t);

#define PANEL "/sys/class/mi_display/disp-DSI-0/"
static _Atomic unsigned int generation;
static _Atomic bool stopping;
static struct ambient state;
static void *queue;
static void *light_queue;
static int64_t held_until;
static unsigned int held_session;

static void *watch_panel(void *looper)
{
	struct pollfd p = { .fd = open(PANEL "doze_state", 0), .events = 2 /* POLLPRI */ };

	for (;;) {
		char buf[256];
		long n = pread(p.fd, buf, sizeof(buf) - 1, 0);
		unsigned int session;

		if (n <= 0)
			break;
		buf[n] = 0;
		char *field = strstr(buf, "session=");
		if (!field || sscanf(field, "session=%u", &session) != 1)
			break;
		generation = session;
		ALooper_wake(looper);
		if (poll(&p, 1, -1) < 1 || !(p.revents & 2))
			break;
	}
	stopping = true;
	ALooper_wake(looper);
	return NULL;
}

struct timespec { long sec, nsec; };
extern int clock_gettime(int, struct timespec *);

static int64_t now_ms(void)
{
	struct timespec t;

	/* Android sensor timestamps use CLOCK_BOOTTIME, including suspend. */
	if (clock_gettime(7 /* CLOCK_BOOTTIME */, &t)) {
		stopping = true;
		return 0;
	}
	return t.sec * 1000 + t.nsec / 1000000;
}

static void apply_level(unsigned int level)
{
	char buf[48];

	if (!level || generation != state.session)
		return;
	int len = snprintf(buf, sizeof(buf), "ambient %u %u\n", state.session, level);
	int out = open(PANEL "doze_brightness", 1);
	if (out < 0) {
		stopping = true;
		return;
	}
	long written = write(out, buf, len);
	close(out);
	write_result(&state, level, written == len, now_ms());
}

static void update_hold(const struct ambient *a, int64_t now)
{
	int ms = hold_ms(a, now);

	if (!(a->session & 1) || generation != a->session) {
		held_until = 0;
		held_session = 0;
		return;
	}
	if (!ms) {
		if (!held_until)
			return;
	} else if (held_session == a->session && held_until >= now + ms - 100) {
		return;
	}
	char buf[48];
	int len = snprintf(buf, sizeof(buf), "hold %u %d\n", a->session, ms);
	int out = open(PANEL "doze_brightness", 1);

	if (out < 0)
		return;
	long written = write(out, buf, len);

	close(out);
	if (written == len) {
		held_until = ms ? now + ms : 0;
		held_session = ms ? a->session : 0;
	}
}

static bool drain_events(void *events, bool accept_light)
{
	struct event ev;
	bool changed = false;

	while (!stopping && events && ASensorEventQueue_getEvents(events, &ev, 1) == 1) {
		if (ev.type == LIGHT && !accept_light)
			continue;
		if (ev.type == PROXIMITY && !fresh_proximity(&state, ev.timestamp))
			continue;
		int64_t now = now_ms();
		int64_t sample = ev.timestamp / 1000000;

		if (sample <= 0 || sample > now)
			sample = now;
		if (update(&state, ev.type, ev.data[0], sample))
			changed = true;
	}
	return changed;
}

static int samples(int fd, int events, void *data)
{
	/* Drain the buffered non-wakeup light FIFO before processing wake-up
	 * proximity events so a queued cover ramp is seen in order.
	 */
	bool changed = drain_events(light_queue, true);

	if (drain_events(queue, !light_queue))
		changed = true;
	/* Never replay obsolete dimming writes from a suspended interval. */
	if (changed)
		apply_level(target(&state));
	return 1;
}

/* A dead HIDL client can leave a framework subscription behind. */
static void unsubscribe(void *manager, const void *wake_light,
			const void *nonwake, const void *prox)
{
	if (light_queue) {
		if (nonwake)
			ASensorEventQueue_disableSensor(light_queue, nonwake);
		ASensorManager_destroyEventQueue(manager, light_queue);
		light_queue = NULL;
	}
	if (!queue)
		return;
	if (wake_light)
		ASensorEventQueue_disableSensor(queue, wake_light);
	ASensorEventQueue_disableSensor(queue, prox);
	ASensorManager_destroyEventQueue(manager, queue);
	queue = NULL;
}

/* The non-wakeup light stream keeps the full 20-25 ms FIFO across s2idle
 * while the wakeup variant triggers smp2p-adsp without dense history.
 */
static const void *find_light_by_name(void *manager, const char *target_name)
{
	const void *const *list = NULL;
	int count = ASensorManager_getSensorList(manager, &list);

	for (int i = 0; list && i < count; i++) {
		if (ASensor_getType(list[i]) != LIGHT)
			continue;
		const char *name = ASensor_getName(list[i]);

		if (name && !strcmp(name, target_name))
			return list[i];
	}
	return NULL;
}

static const void *subscribe_nonwake_light(void *manager, void *looper,
					   const void *wake_light)
{
	const void *nonwake = find_light_by_name(manager,
			"TCS3720ALSPRX Ambient Light Sensor Non-wakeup");

	if (!nonwake) {
		const void *fallback = ASensorManager_getDefaultSensor(manager, LIGHT);

		if (fallback && fallback != wake_light)
			nonwake = fallback;
	}
	if (!nonwake || nonwake == wake_light)
		return NULL;
	light_queue = ASensorManager_createEventQueue(manager, looper, 0, samples, NULL);
	if (!light_queue)
		return NULL;
	if (ASensorEventQueue_registerSensor(light_queue, nonwake, LIGHT_PERIOD_US, 0)) {
		ASensorManager_destroyEventQueue(manager, light_queue);
		light_queue = NULL;
		return NULL;
	}
	return nonwake;
}

/* The OS4 vendor bridge lacks getDefaultSensorEx. Match the wake-up
 * variant by type and exact name, never by its runtime handle.
 */
static const void *wakeup_light(void *manager)
{
	const void *const *list = NULL;
	int count = ASensorManager_getSensorList(manager, &list);

	for (int i = 0; list && i < count; i++) {
		if (ASensor_getType(list[i]) != LIGHT)
			continue;
		const char *name = ASensor_getName(list[i]);

		if (name && !strcmp(name, "TCS3720ALSPRX Ambient Light Sensor Wakeup"))
			return list[i];
	}
	return NULL;
}

static const void *subscribe_light(void *manager, void *events)
{
	const void *light = wakeup_light(manager);

	if (light && !ASensorEventQueue_registerSensor(events, light, LIGHT_PERIOD_US, 0))
		return light;

	const void *fallback = ASensorManager_getDefaultSensor(manager, LIGHT);

	if (fallback && fallback != light &&
	    !ASensorEventQueue_registerSensor(events, fallback, LIGHT_PERIOD_US, 0))
		return fallback;
	return NULL;
}

/* Prefer non-wakeup ALS to avoid steady-light wakeup storms (~33 Hz indoor
 * flicker wakes SensorsHAL_WAKEUP and triggers userspace-abort during s2idle).
 * Keep wakeup ALS only as a fallback when non-wakeup ALS cannot be registered.
 */
static bool subscribe_aod_lights(void *manager, void *looper, void *events,
				 const void **light, const void **nonwake)
{
	const void *wake_ref = wakeup_light(manager);

	*nonwake = subscribe_nonwake_light(manager, looper, wake_ref);
	if (*nonwake) {
		*light = NULL;
		return true;
	}
	*light = subscribe_light(manager, events);
	return *light != NULL;
}

static void *control(void *unused)
{
	void *looper = ALooper_prepare(0);
	void *manager = ASensorManager_getInstance();
	unsigned long thread;

	if (!manager || !looper)
		_exit(1);
	const void *light = NULL;
	const void *nonwake = NULL;
	const void *prox = ASensorManager_getDefaultSensor(manager, PROXIMITY);
	if (!prox || pthread_create(&thread, NULL, watch_panel, looper))
		_exit(1);
	while (!stopping) {
		unsigned int session = generation;

		if (state.session != session) {
			unsubscribe(manager, light, nonwake, prox);
			light = NULL;
			nonwake = NULL;
			held_until = 0;
			held_session = 0;
			state = (struct ambient){ .session = session };
			if (session & 1) {
				queue = ASensorManager_createEventQueue(manager, looper, 0, samples, NULL);
				if (!queue || ASensorEventQueue_registerSensor(queue, prox, 200000, 0))
					break;
				if (!subscribe_aod_lights(manager, looper, queue, &light, &nonwake))
					break;
			}
		}
		/* Keep proximity registered for the whole session. Restarting
		 * it on a falling light edge can discard the approaching hand.
		 * Expire after draining so a batched uncover cancels a stale cover.
		 * Hold a bounded kernel wakeup source across pending transitions
		 * so s2idle cannot freeze cover/uncover timers.
		 */
		int64_t now = now_ms();

		apply_level(expire(&state, now));
		now = now_ms();
		update_hold(&state, now);
		int timeout = next_timeout(&state, now);

		if (stopping || ALooper_pollOnce(timeout, NULL, NULL, NULL) == -4)
			break;
	}
	unsubscribe(manager, light, nonwake, prox);
	_exit(1);
}

static int run(int argc, char **argv, char **env)
{
	unsigned long thread;

	configure(2, true);
	if (pthread_create(&thread, NULL, control, NULL))
		return 1;
	join();
	return 1;
}

/* No constructors or destructors. Let Bionic initialize the main thread. */
extern void __libc_init(void *, void *, typeof(run) *, const void *);
static void start(void *args) __attribute__((used));
static void start(void *args)
{
	static void *const arrays[4];

	__libc_init(args, NULL, run, arrays);
}
__asm__(".text\n.global _start\n_start:\nmov x0, sp\nb start");
#endif
