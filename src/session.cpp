// What runs while the plugin sends: the vertical picture, its one encoder, and one output per destination.
// Nothing of this exists while nothing is sent.
#include <obs-frontend-api.h>
#include <util/bmem.h>
#include <util/platform.h>
#ifdef _WIN32
// util/threading.h uses MSVC intrinsics that mingw does not have; only this one function is needed from it
extern "C" void os_set_thread_name(const char *name);
#else
#include <util/threading.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include "doctor_section.hpp"
#include "plugin.hpp"

namespace ntjv {

// For the tests: what exists right now.
std::atomic<int> g_debug_canvases{0};
std::atomic<int> g_debug_encoders{0};
std::atomic<int> g_debug_outputs{0};
std::atomic<uint64_t> g_debug_lock_failed{0};
// -1: the PC guard measures. The tests set 0 (the PC is fast enough) or 1 (OBS's own encoders skip pictures).
std::atomic<int> g_test_load{-1};
std::atomic<uint64_t> g_debug_cb_avg_ns{0}, g_debug_cb_count{0}, g_debug_cb_max_ns{0}, g_debug_compose_avg_ns{0}, g_debug_dropped{0};

namespace {

using Clock = std::chrono::steady_clock;

std::mutex g_ctl; // start, stop and events: UI thread, hotkey thread. Never held while waiting for a server.
std::mutex g_st;  // the texts that the settings window shows

class Session;
std::unique_ptr<Session> g_session;
std::thread g_teardown;
std::atomic<bool> g_teardown_running{false};
std::mutex g_down_mx;      // "a teardown runs" and "it has to become a whole one" change together
bool g_want_whole = false; // a whole stop was asked for while a teardown ran; guarded by g_down_mx
std::atomic<bool> g_pending_start{false}; // OBS's stream started while a teardown still ran
bool g_profile_announced = false; // PROFILE_CHANGING came, and PROFILE_CHANGED has not followed yet; guarded by g_ctl
std::atomic<bool> g_reset_owed{false};    // OBS could not take the video settings of a new profile: ask it again after the stop
std::atomic<bool> g_exiting{false};
std::atomic<bool> g_restart_session{false};      // the vertical session ended on purpose to start again with x264
std::atomic<bool> g_restart_needs_stream{false}; // ... and it followed OBS's stream, so that must still run
std::mutex g_restart_mx;
std::vector<std::thread> g_restarts;
obs_hotkey_id g_hotkey = OBS_INVALID_HOTKEY_ID;
bool g_signal_connected = false;

// Encoders that failed twice under the vertical outputs in this run of OBS: "Automatic" skips them until OBS closes.
std::mutex g_bad_mx;
std::vector<std::string> g_bad_encoders;
bool encoder_is_bad(const std::string &id)
{
	std::lock_guard<std::mutex> lk(g_bad_mx);
	return std::find(g_bad_encoders.begin(), g_bad_encoders.end(), id) != g_bad_encoders.end();
}
void mark_encoder_bad(const std::string &id)
{
	std::lock_guard<std::mutex> lk(g_bad_mx);
	if (std::find(g_bad_encoders.begin(), g_bad_encoders.end(), id) == g_bad_encoders.end())
		g_bad_encoders.push_back(id);
}

// What the settings window shows. Written under g_st.
SessionInfo g_info;
DestInfo g_dest[kMaxDestinations];
std::string g_stills_text;

int64_t now_ns()
{
	return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

// Lowers or restores the priority of this thread. Only threads that do pure computing are ever lowered, and
// never while they hold a lock that one of OBS's threads waits for.
void set_this_thread_low(bool low)
{
#ifdef _WIN32
	SetThreadPriority(GetCurrentThread(), low ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_NORMAL);
#else
	// raising again needs rights that a normal user does not have; then the thread simply stays low
	setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), low ? 5 : 0);
#endif
}
void lower_this_thread()
{
	set_this_thread_low(true);
}

// A thread of OBS that has given us a signal, to find out later whether it has ended.
class SignalThread {
#ifdef _WIN32
	DWORD id = GetCurrentThreadId();
	std::shared_ptr<void> handle{OpenThread(SYNCHRONIZE, FALSE, id), [](HANDLE h) {
					     if (h)
						     CloseHandle(h);
				     }};

public:
	bool is_this_thread() const { return id == GetCurrentThreadId(); }
	bool ended() const { return handle && WaitForSingleObject(handle.get(), 0) == WAIT_OBJECT_0; }
#else
	pid_t id = (pid_t)syscall(SYS_gettid);

public:
	bool is_this_thread() const { return id == (pid_t)syscall(SYS_gettid); }
	bool ended() const { return syscall(SYS_tgkill, getpid(), id, 0) != 0 && errno == ESRCH; } // signal 0: only asks
#endif
};

// When it is safe to stop, start again or release an output. OBS connects on a thread of its own that DETACHES ITSELF at its
// end, while every stop and release during a connect JOINS it (rtmp-stream.c in OBS 32 and 33: rtmp_stream_stop and
// rtmp_stream_destroy against connect_thread; the thread that sends does the same when a line breaks). With glibc the join
// then reads the memory of a thread that has freed itself: a crash. So nobody may be inside such a call when the thread ends.
// OBS does not tell whether it is connecting, but every attempt ends with a signal on that thread, just before the thread ends.
class ConnectWatch {
	std::mutex mx;
	int64_t attempt_from = 0; // from this moment on an attempt can be running; 0: none is
	int64_t last_signal = 0;
	std::vector<SignalThread> threads; // that gave a signal and may not have ended yet

	// mx is held
	bool threads_ended(int64_t now)
	{
		threads.erase(std::remove_if(threads.begin(), threads.end(),
					     [](const SignalThread &t) { return t.is_this_thread() || t.ended(); }),
			      threads.end());
		// after an encoder error the signal can come from the thread of the encoder, which goes on: that is no reason to wait
		if (now - last_signal > 2000000000LL)
			threads.clear();
		return threads.empty();
	}

public:
	void attempt_at(int64_t ns)
	{
		std::lock_guard<std::mutex> lk(mx);
		attempt_from = ns;
	}
	void no_attempt() { attempt_at(0); }
	// First of all in the handler of every signal that ends an attempt or a line. next_attempt: OBS connects again by itself then.
	void signalled(int64_t next_attempt = 0)
	{
		std::lock_guard<std::mutex> lk(mx);
		last_signal = now_ns();
		threads_ended(last_signal);
		threads.emplace_back();
		attempt_from = next_attempt;
	}
	// The threads that have said that they are done have ended. Milliseconds, 2 s at most.
	void wait_threads()
	{
		for (;;) {
			{
				std::lock_guard<std::mutex> lk(mx);
				if (threads_ended(now_ns()))
					return;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		}
	}
	// The same, and no attempt is running or about to begin. It takes as long as OBS needs for the attempt, as the join in the
	// stop always did (up to about a minute). The limit is only for an attempt that never says how it ended.
	void wait_attempt()
	{
		const int64_t limit = now_ns() + 180000000000LL;
		for (;;) {
			{
				std::lock_guard<std::mutex> lk(mx);
				const int64_t now = now_ns();
				// one that is due within 200 ms could begin while the stop is on its way
				const bool none = !attempt_from || now < attempt_from - 200000000LL;
				if ((none && threads_ended(now)) || now > limit)
					return;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
	}
};

enum Phase { P_NONE = 0, P_CONNECTING, P_LIVE, P_RECONNECT, P_ENDED };

struct Dest {
	int index = 0;
	DestConfig cfg; // what the output runs with (or last ran with)
	obs_service_t *service = nullptr;
	obs_output_t *output = nullptr;
	ConnectWatch connect;
	std::atomic<int> phase{P_NONE};
	std::atomic<bool> stop_wanted{false};
	std::atomic<bool> restarting{false};  // we stopped it to start it again
	std::atomic<bool> retry_wanted{false}; // a first connect failed or the line broke for good
	std::atomic<int> tries{0};
	std::atomic<int> refusals{0}; // answers "refused" in a row since it was last live
	std::atomic<int64_t> next_try_ns{0}, live_since_ns{0};
	std::atomic<bool> worker_done{true};
	std::atomic<bool> owned_by_teardown{false};
	std::thread worker; // the stop thread
	std::string stop_note;
	bool restart_pending = false;
	DestConfig target; // what it should become after the stop
	std::atomic<bool> counted_live{false};
	bool want_start = false;
	std::atomic<bool> was_live{false};   // it has sent in this session with this configuration
	std::atomic<bool> enc_error{false};  // the encoder failed under it; the control thread counts that once
	std::atomic<bool> enc_retry{false};  // the retry that is pending follows an encoder error
	std::atomic<int> enc_errors{0};
	std::atomic<int> last_code{0};       // how the last output ended
	bool guard_stopped = false;          // paused by the upload protection
	int guard_stops = 0;
	int64_t resume_at_ns = 0;
	const char *later_note = nullptr;    // replaces the text of a stop that is still under way when it has ended
	LostLineWatch lost_watch;
};

bool same_dest(const DestConfig &a, const DestConfig &b)
{
	return a.enabled == b.enabled && a.vertical == b.vertical && a.type == b.type && a.server == b.server &&
	       a.key == b.key;
}

const char *code_text(int code)
{
	switch (code) {
	case OBS_OUTPUT_BAD_PATH:
		return "The address is not valid";
	case OBS_OUTPUT_CONNECT_FAILED:
		return "Could not connect";
	case OBS_OUTPUT_INVALID_STREAM:
		return "The server did not accept the key or the stream";
	case OBS_OUTPUT_DISCONNECTED:
		return "Connection lost";
	case OBS_OUTPUT_UNSUPPORTED:
		return "The server does not support this stream";
	case OBS_OUTPUT_NO_SPACE:
		return "No space";
	case OBS_OUTPUT_ENCODE_ERROR:
		return "Encoder error";
	}
	return "Error";
}

const char *kPcTooSlow = "The PC is too slow for the vertical picture. Stop and start again with 720x1280 or a lower rate";
const char *kRefused = "Refused. Copy a new key from Live Producer";
const char *kNoConnection =
	"No connection. Check the internet and the server address. If the live has ended in Live Producer, copy the new server and key";

void set_dest(const Dest *d, DestState state, const std::string &error = "", bool count = false)
{
	std::lock_guard<std::mutex> lk(g_st);
	DestInfo &i = g_dest[d->index];
	i.state = state;
	i.error = error;
	if (count)
		i.attempt++;
	else if (state != DestState::Reconnecting)
		i.attempt = 0;
}

void set_dest_index(int index, DestState state, const std::string &error = "")
{
	std::lock_guard<std::mutex> lk(g_st);
	g_dest[index].state = state;
	g_dest[index].error = error;
	g_dest[index].attempt = 0;
}

// A destination that has never connected is tried a few times (a wrong server or key does not get better).
// One that was live in this session lost its line: it is tried every 15 to 30 s for as long as the session runs, as OBS's own
// stream keeps trying too.
int retry_delay_s(const Dest *d)
{
	if (d->was_live)
		return d->tries == 0 ? 15 : 30;
	return d->tries == 0 ? 5 : d->tries == 1 ? 10 : d->tries == 2 ? 20 : 30;
}
bool give_up(const Dest *d)
{
	return retries_exhausted(d->enc_retry, d->was_live, d->cfg.type == DestType::Instagram,
				 d->last_code == OBS_OUTPUT_INVALID_STREAM, d->tries, d->refusals);
}

// The signals of the outputs come from OBS's own threads.
void sig_starting(void *param, calldata_t *)
{
	Dest *d = (Dest *)param;
	if (d->stop_wanted)
		return;
	std::lock_guard<std::mutex> lk(g_st);
	if (g_dest[d->index].state != DestState::Reconnecting)
		g_dest[d->index].state = DestState::Connecting;
}
// "start" means connected. A destination that starts later waits for the next key frame (up to 2 s): it
// stays "Connecting" until the first picture has gone out (the control thread sets "Live").
void sig_start(void *param, calldata_t *)
{
	Dest *d = (Dest *)param;
	d->connect.signalled();
	if (d->stop_wanted)
		return;
	d->live_since_ns = now_ns();
	d->phase = P_LIVE;
	d->retry_wanted = false;
	d->counted_live = false;
	set_dest(d, DestState::Connecting);
}
void sig_reconnect(void *param, calldata_t *cd)
{
	Dest *d = (Dest *)param;
	d->connect.signalled(now_ns() + (int64_t)calldata_int(cd, "timeout_sec") * 1000000000LL);
	if (d->stop_wanted)
		return;
	d->phase = P_RECONNECT;
	std::lock_guard<std::mutex> lk(g_st);
	g_dest[d->index].state = DestState::Reconnecting;
	g_dest[d->index].attempt++;
}
void sig_stop(void *param, calldata_t *cd)
{
	Dest *d = (Dest *)param;
	d->connect.signalled();
	if (d->stop_wanted) { // the stop thread sets the final text
		d->phase = P_NONE;
		return;
	}
	const long long code = calldata_int(cd, "code");
	const char *err = calldata_string(cd, "last_error");
	std::string text = err && *err ? err : (code != OBS_OUTPUT_SUCCESS ? code_text((int)code) : "");
	text = redact(text, {d->cfg.key});
	if (text == code_text(OBS_OUTPUT_CONNECT_FAILED))
		text.clear();
	d->phase = P_ENDED;
	d->last_code = (int)code;
	d->refusals = next_refusals(d->refusals, code == OBS_OUTPUT_INVALID_STREAM);
	const bool restart = d->restarting.exchange(false);
	if (restart && code == OBS_OUTPUT_SUCCESS) {
		d->retry_wanted = true;
		d->next_try_ns = now_ns() + 1000000000LL;
		set_dest(d, DestState::Retrying);
		return;
	}
	// An encoder error stops every output of that encoder: libobs ends them with ENCODE_ERROR, or with a plain
	// success when the output had already left its loop. Nobody asked for it. libobs makes the encoder afresh at
	// the next start, so the destination is simply started again (the control thread counts the errors and
	// goes to x264 when it happens twice).
	if (d->cfg.vertical && (code == OBS_OUTPUT_ENCODE_ERROR || code == OBS_OUTPUT_SUCCESS)) {
		d->enc_errors++;
		d->enc_error = true;
		d->enc_retry = true;
		d->retry_wanted = true;
		d->next_try_ns = now_ns() + 1000000000LL;
		set_dest(d, DestState::Retrying, "The encoder stopped");
		return;
	}
	if (code == OBS_OUTPUT_SUCCESS) {
		set_dest(d, DestState::Stopped);
		return;
	}
	if (code == OBS_OUTPUT_INVALID_STREAM && !d->was_live) {
		d->retry_wanted = false;
		set_dest(d, DestState::Failed, d->cfg.type == DestType::Instagram ? kRefused : text);
		return;
	}
	if (code == OBS_OUTPUT_CONNECT_FAILED || code == OBS_OUTPUT_DISCONNECTED || code == OBS_OUTPUT_INVALID_STREAM) {
		d->retry_wanted = true;
		d->next_try_ns = now_ns() + (int64_t)retry_delay_s(d) * 1000000000LL;
		// a plain network failure is never shown as a refused key
		set_dest(d, DestState::Retrying,
			 d->cfg.type == DestType::Instagram && code != OBS_OUTPUT_INVALID_STREAM ? kNoConnection : text);
		return;
	}
	d->retry_wanted = false;
	set_dest(d, DestState::Failed, text);
}

std::vector<std::string> available_encoders()
{
	std::vector<std::string> out;
	const char *id;
	for (size_t i = 0; obs_enum_encoder_types(i, &id); i++)
		out.push_back(id);
	return out;
}

obs_data_t *to_data(const Settings &settings)
{
	obs_data_t *d = obs_data_create();
	for (const Setting &s : settings) {
		switch (s.type) {
		case Setting::Int:
			obs_data_set_int(d, s.key.c_str(), s.i);
			break;
		case Setting::Str:
			obs_data_set_string(d, s.key.c_str(), s.s.c_str());
			break;
		case Setting::Bool:
			obs_data_set_bool(d, s.key.c_str(), s.b);
			break;
		}
	}
	return d;
}

class Session {
public:
	uint64_t callback_time(uint64_t dts_ns, uint64_t frame_ns) const; // tests: when the callback got a picture
	Config cfg;
	Path path = Path::Compose;
	bool vertical = false;
	obs_video_info ovi = {};
	Size size;
	double fps = 30;
	int divisor = 2;
	std::string venc_id;
	std::vector<std::string> registered;
	std::atomic<Mode> mode{Mode::Starting};
	bool normal_started = false; // guarded by dmx
	StillFiles applied_stills;
	std::string end_reason;
	struct Stamp {
		int64_t mtime = -1;
		int64_t size = -1;
	};
	Stamp stills_stamp[3];
	void note_still_stamps(const StillFiles &files);
	std::atomic<bool> force_all{false}; // frames no longer come (profile change, exit): never wait for them
	std::atomic<bool> video_was_reset{false}; // OBS could reset its video since this session began, or since its list of profiles changed
	std::atomic<bool> shed{false};      // the PC is too slow: every second picture is left out (half the rate)

	~Session();
	void doctor_fill(SessionDoctorView &v) const;

	bool start(std::string &err);
	void start_normal_dests();
	void apply_now() { apply_requested = true; }
	void settings_changed();
	void refresh_stills();
	void main_stream_started();
	void teardown(bool whole);
	void stop_rest();
	void detach_raw();

	// OBS's main video must stay while an output of the normal picture exists: a connect attempt that nobody can interrupt
	// may still succeed, and then the encoder of OBS's stream takes frames from that video. libobs does not see such an
	// output (its encoder is idle) and would free the video. An attached raw callback, empty, makes libobs refuse.
	// A reset of the main video also frees the video of every canvas, so the canvas of the [V] scenes needs the same, and for
	// its whole life (HoldCanvas): any of its outputs can connect, or connect again, at any time.
	enum Hold { HoldStop = 1, HoldProfile = 2, HoldCanvas = 4, HoldAll = 7 };
	void hold_main(int why);
	void use_new_picture();
	void let_main_go(int why);
	bool has_normal_outputs() const { return normal_outputs > 0; }
	// this session is ending, and nothing of it takes frames from OBS's main video now or later (composed path)
	bool done_with_main() const { return stops_begun && !has_normal_outputs(); }

private:
	std::mutex dmx; // the destinations: control thread, teardown, start_normal_dests
	Dest ds[kMaxDestinations];

	video_t *own_video = nullptr;
	std::mutex comp_mx;
	std::shared_ptr<Composer> composer;
	std::mutex raw_mx;
	bool raw_attached = false;
	int main_held = 0;                  // Hold; guarded by raw_mx
	std::atomic<int> normal_outputs{0}; // outputs with the encoders of OBS's stream
	std::atomic<bool> stops_begun{false}; // the whole teardown runs: no output is made any more
	bool prio_connected = false;
	bool convert_to_nv12 = false;
	obs_canvas_t *canvas = nullptr;
	obs_encoder_t *venc = nullptr;
	obs_encoder_t *aenc = nullptr;
	bool aenc_own = false;
	obs_encoder_t *main_venc = nullptr, *main_aenc = nullptr;
	uint32_t main_delay = 0;
	std::string main_err;
	bool normal_closing = false; // the normal destinations are being stopped, the session goes on; guarded by dmx

	std::thread stills_thread;
	std::mutex stills_mx;
	bool stills_pending = false, stills_running = false;
	StillFiles stills_next;

	// The callback of the main output only copies the frame into one of these buffers. The composing is done
	// on a thread of our own, because it takes about 2.5 ms: the video thread of OBS has other work
	// (OBS's own encoder) and must never wait for us. At most one picture waits for the composing: a newer
	// one replaces it (the lowest delay), and the replaced picture is paid back as a repeat of the newer one,
	// so that the count of pictures (and with it the sound) stays right.
	struct FrameBuf {
		std::vector<uint8_t> plane[MAX_AV_PLANES];
		uint32_t linesize[MAX_AV_PLANES] = {};
		uint64_t timestamp = 0;
		uint64_t t_cb = 0; // when the callback got it (for the delay probe)
		int count = 1;
		int state = 0; // 0 free, 1 waiting, 2 being composed, 3 being filled
	};
	FrameBuf bufs[3]; // one being composed, one waiting, one being filled: one is always free
	std::mutex buf_mx;
	std::condition_variable buf_cv;
	bool compose_quit = false;
	std::thread compose_thread;
	std::atomic<uint64_t> dropped{0}, compose_ns{0}, compose_count{0};
	// only the callback of the main output touches these
	bool shed_flip = false;
	int shed_owed = 0;
	uint64_t shed_ts = 0;
	uint64_t pic_ns = 33333333; // one picture of the vertical rate; set before the callback is attached
	// the last pictures: when the callback got each one, to measure the delay up to the packet (tests)
	static constexpr size_t kDelaySlots = 512;
	struct DelaySlot {
		std::atomic<uint64_t> ts{0}, count{0}, t_cb{0};
	};
	DelaySlot delay_ring[kDelaySlots];
	std::atomic<uint64_t> cb_ns{0}, cb_count{0}, cb_max_ns{0};
	void compose_loop();

	// the control thread: retries, changes while live, checks, and the sleep inhibitor
	std::thread ctl_thread;
	std::mutex ctl_mx;
	std::condition_variable ctl_cv;
	bool ctl_quit = false;
	std::atomic<bool> apply_requested{false};
	std::vector<DestConfig> last_sig;
	std::vector<DestConfig> latest;     // the destinations as the settings have them now; guarded by dmx
	std::string main_key;               // the key of OBS's own stream; guarded by dmx
	// what the operator is told while it runs
	std::mutex notice_mx;
	std::string notice_changed, notice_load, notice_enc;
	void set_notice(std::string Session::*part, const std::string &text);
	std::string joined_notice() const;
	int enc_episodes = 0;               // times the encoder failed under the vertical outputs (control thread)
	EncoderEpisodes episodes;           // which report of an encoder error is a new failure; guarded by dmx
	bool want_x264 = false;             // the vertical outputs failed twice with a hardware encoder: restart with x264
	// the protection of OBS's own stream
	RateWatch rate_watch;
	ShedRecovery shed_recovery;
	SkipWatch main_skip, own_skip;
	int low_seconds = 0, pressure_main = 0, pressure_own = 0, calm_seconds = 0;
	bool main_dbr = false;
	double main_limit_bytes = 0;
	int64_t shed_at_ns = 0;
	bool line_trouble(bool main_lost);
	std::string conflict_text(int index, const DestConfig &c);
	void refresh_main_key();
	void note_encoder_episode();
	void consider_x264();
	void guard_load(int64_t now);
	void guard_network(int64_t now);
	int64_t sig_time_ns = 0;
	uint64_t last_dropped = 0;
	int drop_seconds = 0;
	bool have_base = false;
	int64_t last_guard_ns = 0, guard_cooldown_ns = 0;
	int64_t no_dest_since_ns = 0;
	void control_loop();
	void tick();
	void apply_changes(bool manual);
	void upload_guard();
	void check_dest(Dest &d);

	bool build_video(const std::string &id, std::string &err);
	bool make_output(Dest &d, std::string &err);
	bool start_output(Dest &d);
	void begin_stop(Dest &d);
	void stop_thread(Dest *d);
	void release_dest(Dest &d);
	void take_config(Dest &d, const DestConfig &c);
	bool start_new(Dest &d, const DestConfig &c);
	void release_video();
	void release_main();
	void release_all();
	bool get_main_encoders();
	void queue_stills(const StillFiles &files);
	void publish();
	static void raw_cb(void *param, video_data *frame);
	static void prio_cb(void *param, video_data *frame);
	static void hold_cb(void *, video_data *) {}
};

void Session::prio_cb(void *param, video_data *)
{
	// the first frame comes on the video thread of our own video: lower that thread once
	Session *s = (Session *)param;
	static thread_local bool done = false;
	if (!done && s) {
		lower_this_thread();
		os_set_thread_name("ntj-vert-venc");
		done = true;
	}
}

void Session::raw_cb(void *param, video_data *frame)
{
	Session *s = (Session *)param;
	const uint64_t t0 = os_gettime_ns();
	// Nothing is sent: do not copy anything (OBS goes on reading the picture back until we are removed)
	if (!s->venc || !obs_encoder_active(s->venc)) {
		// a picture that was left out before the encoder stopped is not owed to the next start: its time would stamp
		// the first picture of that start far too early
		s->shed_flip = false;
		s->shed_owed = 0;
		return;
	}
	// The PC is too slow: every second picture is left out and paid back as a repeat of the next one (with the time
	// of the first of them), so the sound stays in step and the composing and encoding work is halved.
	if (s->shed.load(std::memory_order_relaxed)) {
		if (s->shed_owed && shed_debt_stale(frame->timestamp, s->shed_ts, s->pic_ns)) {
			s->shed_owed = 0;
			s->shed_flip = false;
		}
		s->shed_flip = !s->shed_flip;
		if (s->shed_flip) {
			if (!s->shed_owed)
				s->shed_ts = frame->timestamp;
			s->shed_owed++;
			return;
		}
	}
	FrameBuf *buf = nullptr;
	{
		std::lock_guard<std::mutex> lk(s->buf_mx);
		for (FrameBuf &b : s->bufs) {
			if (b.state == 0) {
				buf = &b;
				break;
			}
		}
		if (!buf) // cannot happen (see bufs); the video thread never waits for us
			return;
		buf->state = 3; // ours while we copy
	}
	const uint32_t h = s->ovi.output_height;
	for (int i = 0; i < MAX_AV_PLANES && frame->data[i]; i++) {
		const uint32_t rows = i == 0 ? h : h / 2;
		const size_t need = (size_t)frame->linesize[i] * rows;
		if (buf->plane[i].size() < need)
			buf->plane[i].resize(need);
		std::memcpy(buf->plane[i].data(), frame->data[i], need);
		buf->linesize[i] = frame->linesize[i];
	}
	buf->t_cb = t0;
	{
		std::lock_guard<std::mutex> lk(s->buf_mx);
		int count = 1;
		// libobs expects the time of the FIRST picture that the count covers: the oldest one that is paid back
		uint64_t ts = frame->timestamp;
		if (s->shed_owed) {
			count += s->shed_owed;
			ts = s->shed_ts;
			s->shed_owed = 0;
		}
		for (FrameBuf &b : s->bufs) {
			if (b.state == 1) { // still waiting: replaced, and paid back
				count += b.count;
				ts = b.timestamp;
				b.state = 0;
				s->dropped++;
			}
		}
		buf->count = count;
		buf->timestamp = ts;
		buf->state = 1;
	}
	s->buf_cv.notify_one();
	const uint64_t dt = os_gettime_ns() - t0;
	s->cb_ns += dt;
	uint64_t n = ++s->cb_count;
	uint64_t prev = s->cb_max_ns;
	while (dt > prev && !s->cb_max_ns.compare_exchange_weak(prev, dt)) {
	}
	g_debug_cb_avg_ns.store(s->cb_ns.load() / n);
	g_debug_cb_count.store(n);
	g_debug_cb_max_ns.store(s->cb_max_ns.load());
}

// A picture of count repeats covers the times ts, ts + frame, ... (frame_ns is one frame).
[[maybe_unused]] uint64_t Session::callback_time(uint64_t dts_ns, uint64_t frame_ns) const
{
	for (const DelaySlot &slot : delay_ring) {
		const uint64_t ts = slot.ts.load(std::memory_order_relaxed), n = slot.count.load(std::memory_order_relaxed);
		if (ts && dts_ns + frame_ns / 2 >= ts && dts_ns + frame_ns / 2 < ts + n * frame_ns)
			return slot.t_cb.load(std::memory_order_relaxed);
	}
	return 0;
}

void Session::compose_loop()
{
	os_set_thread_name("ntj-vert-comp");
	// The thread takes buf_mx, which the callback on OBS's video thread also takes. It is lowered only while it
	// scales and writes the picture, never while it waits for or holds that lock.
	set_this_thread_low(false);
	for (;;) {
		FrameBuf *buf = nullptr;
		{
			std::unique_lock<std::mutex> lk(buf_mx);
			buf_cv.wait(lk, [&] {
				if (compose_quit)
					return true;
				for (FrameBuf &b : bufs)
					if (b.state == 1)
						return true;
				return false;
			});
			if (compose_quit)
				return;
			for (FrameBuf &b : bufs) {
				if (b.state == 1)
					buf = &b;
			}
			buf->state = 2;
		}
		std::shared_ptr<Composer> comp;
		{
			std::lock_guard<std::mutex> lk(comp_mx);
			comp = composer;
		}
		if (comp && own_video) {
			video_data in = {};
			for (int i = 0; i < MAX_AV_PLANES; i++) {
				in.data[i] = buf->plane[i].empty() ? nullptr : buf->plane[i].data();
				in.linesize[i] = buf->linesize[i];
			}
			in.timestamp = buf->timestamp;
			video_frame out = {};
			const uint64_t t0 = os_gettime_ns();
			// a full queue of OBS adds the count to the last picture by itself
			if (video_output_lock_frame(own_video, &out, buf->count, buf->timestamp)) {
				set_this_thread_low(true);
				comp->compose(&in, &out);
				set_this_thread_low(false);
				video_output_unlock_frame(own_video);
			} else {
				g_debug_lock_failed++;
			}
			DelaySlot &slot = delay_ring[compose_count.load() % kDelaySlots];
			slot.ts.store(buf->timestamp, std::memory_order_relaxed);
			slot.count.store((uint64_t)buf->count, std::memory_order_relaxed);
			slot.t_cb.store(buf->t_cb, std::memory_order_relaxed);
			compose_ns += os_gettime_ns() - t0;
			uint64_t n = ++compose_count;
			g_debug_compose_avg_ns.store(compose_ns.load() / n);
			g_debug_dropped.store(dropped.load());
		}
		std::lock_guard<std::mutex> lk(buf_mx);
		buf->state = 0;
	}
}

bool Session::build_video(const std::string &id, std::string &err)
{
	const bool texture = path == Path::Canvas;
	video_t *video = nullptr;
	if (std::find(registered.begin(), registered.end(), id) == registered.end()) {
		err = encoder_label(id) + " is not available on this PC";
		return false;
	}

	if (texture) {
		obs_video_info cv = ovi;
		cv.base_width = cv.output_width = (uint32_t)size.w;
		cv.base_height = cv.output_height = (uint32_t)size.h;
		if (cv.output_format != VIDEO_FORMAT_NV12 && cv.output_format != VIDEO_FORMAT_I420)
			cv.output_format = VIDEO_FORMAT_NV12;
		hold_main(HoldCanvas); // until release_video has taken the canvas away
		canvas = obs_canvas_create_private("ntj vertical", &cv, EPHEMERAL | ACTIVATE);
		if (!canvas) {
			err = "OBS could not make the canvas for the vertical picture";
			return false;
		}
		g_debug_canvases++;
		obs_canvas_set_channel(canvas, 0, picture_draw_source());
		video = obs_canvas_get_video(canvas);
		if (!video) {
			err = "The canvas has no video";
			return false;
		}
	} else {
		ComposeConfig cc;
		cc.src_w = ovi.output_width;
		cc.src_h = ovi.output_height;
		cc.format = ovi.output_format;
		convert_to_nv12 = cc.format != VIDEO_FORMAT_NV12 && cc.format != VIDEO_FORMAT_I420;
		if (convert_to_nv12)
			cc.format = VIDEO_FORMAT_NV12;
		cc.colorspace = ovi.colorspace;
		cc.range = ovi.range;
		cc.out_w = (uint32_t)size.w;
		cc.out_h = (uint32_t)size.h;
		std::string cerr;
		std::unique_ptr<Composer> c = Composer::create(cc, view_of(cfg), cerr);
		if (!c) {
			err = cerr.empty() ? "The picture cannot be composed" : cerr;
			return false;
		}
		composer = std::move(c);
		video_output_info vi = {};
		vi.name = "ntj vertical";
		vi.format = cc.format;
		vi.fps_num = ovi.fps_num;
		vi.fps_den = ovi.fps_den * (uint32_t)divisor;
		vi.width = cc.out_w;
		vi.height = cc.out_h;
		vi.cache_size = 2; // the picture being handed on, and the one being composed
		vi.colorspace = cc.colorspace;
		vi.range = cc.range;
		if (video_output_open(&own_video, &vi) != VIDEO_OUTPUT_SUCCESS) {
			own_video = nullptr;
			err = "OBS could not open the video of the vertical picture";
			return false;
		}
		video = own_video;
		// Only x264 runs on that video's own thread (with threads=1 all of its work: a pool of workers would
		// run at normal priority): lower it. Quick Sync has one lock for all its encoders, and a thread that
		// is pushed aside while it holds it would stall OBS's own stream. The thread also hands the packets
		// to the outputs under their interleaving lock; that wait of OBS's audio thread is short and rare, and
		// the competition for processor time that the lowering saves is not (design.md).
		if (id == "obs_x264") {
			video_output_connect(own_video, nullptr, &Session::prio_cb, this);
			prio_connected = true;
		}
	}

	EncoderParams p;
	p.bitrate_kbps = cfg.bitrate > 0 ? cfg.bitrate : default_bitrate_kbps(size);
	p.keyint_sec = 2;
	p.x264_preset = cfg.x264_preset;
	p.x264_threads = cfg.x264_threads;
	obs_data_t *settings = to_data(encoder_settings(id, p));
	venc = obs_video_encoder_create(id.c_str(), "ntj vertical video", settings, nullptr);
	obs_data_release(settings);
	if (!venc) {
		err = "The encoder " + id + " is not available";
		return false;
	}
	g_debug_encoders++;
	obs_encoder_set_video(venc, video);
	if (texture)
		obs_encoder_set_frame_rate_divisor(venc, (uint32_t)divisor);
	return true;
}

void Session::detach_raw()
{
	std::lock_guard<std::mutex> lk(raw_mx);
	if (raw_attached) {
		obs_remove_raw_video_callback(&Session::raw_cb, this);
		raw_attached = false;
	}
}

void Session::hold_main(int why)
{
	std::lock_guard<std::mutex> lk(raw_mx);
	// it copies nothing and is called for one picture in many: only that it is there counts
	if (!main_held)
		obs_add_raw_video_callback2(nullptr, 1u << 16, &Session::hold_cb, this);
	main_held |= why;
}

void Session::let_main_go(int why)
{
	std::lock_guard<std::mutex> lk(raw_mx);
	if (!main_held)
		return;
	main_held &= ~why;
	if (!main_held)
		obs_remove_raw_video_callback(&Session::hold_cb, this);
}

// The order matters: the outputs are gone, the encoder has let go of the video, then the callback, the
// thread and the video.
void Session::release_video()
{
	if (venc) {
		for (int i = 0; i < 300 && obs_encoder_active(venc); i++)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	detach_raw();
	if (compose_thread.joinable()) {
		{
			std::lock_guard<std::mutex> lk(buf_mx);
			compose_quit = true;
		}
		buf_cv.notify_all();
		compose_thread.join();
	}
	if (venc) {
		obs_encoder_release(venc);
		venc = nullptr;
		g_debug_encoders--;
	}
	if (stills_thread.joinable())
		stills_thread.join();
	{
		std::lock_guard<std::mutex> lk(comp_mx);
		composer.reset();
	}
	if (own_video) {
		if (prio_connected)
			video_output_disconnect(own_video, &Session::prio_cb, this);
		prio_connected = false;
		video_output_close(own_video);
		own_video = nullptr;
	}
	if (canvas) {
		obs_canvas_set_channel(canvas, 0, nullptr);
		obs_canvas_remove(canvas);
		obs_canvas_release(canvas);
		canvas = nullptr;
		g_debug_canvases--;
	}
	let_main_go(HoldCanvas); // the outputs, the encoder and the canvas are gone
	if (aenc) {
		if (aenc_own)
			g_debug_encoders--;
		obs_encoder_release(aenc);
		aenc = nullptr;
		aenc_own = false;
	}
}

void Session::release_main()
{
	if (main_venc)
		obs_encoder_release(main_venc);
	if (main_aenc)
		obs_encoder_release(main_aenc);
	main_venc = main_aenc = nullptr;
}

// Takes the encoders of OBS's own stream (fresh each time: they belong to that stream only).
bool Session::get_main_encoders()
{
	if (main_venc)
		return true;
	if (!obs_frontend_streaming_active())
		return false;
	obs_output_t *out = obs_frontend_get_streaming_output();
	if (!out)
		return false;
	obs_encoder_t *v = obs_output_get_video_encoder(out);
	obs_encoder_t *a = obs_output_get_audio_encoder(out, 0);
	main_err.clear();
	if (v && a) {
		const char *vc = obs_encoder_get_codec(v), *ac = obs_encoder_get_codec(a);
		if (!vc || std::strcmp(vc, "h264") != 0 || !ac || std::strcmp(ac, "aac") != 0 ||
		    obs_output_get_video_encoder2(out, 1))
			main_err = "OBS's stream does not use H.264 and AAC with one picture: it cannot be copied";
		else {
			main_venc = obs_encoder_get_ref(v);
			main_aenc = obs_encoder_get_ref(a);
			main_delay = obs_output_get_delay(out);
		}
	}
	obs_output_release(out);
	if (!main_venc || !main_aenc) {
		release_main();
		return false;
	}
	return true;
}

bool Session::make_output(Dest &d, std::string &err)
{
	const std::string name = "ntj vertical " + std::to_string(d.index + 1);
	obs_data_t *ss = obs_data_create();
	obs_data_set_string(ss, "server", d.cfg.server.c_str());
	obs_data_set_string(ss, "key", d.cfg.key.c_str());
	obs_data_set_bool(ss, "use_auth", false);
	d.service = obs_service_create("rtmp_custom", name.c_str(), ss, nullptr);
	obs_data_release(ss);
	obs_data_t *os = obs_data_create();
	obs_data_set_bool(os, "dyn_bitrate", false); // the encoder is shared
	d.output = obs_output_create("rtmp_output", name.c_str(), os, nullptr);
	obs_data_release(os);
	if (!d.service || !d.output) {
		err = "OBS has no RTMP output. Is obs-outputs loaded?";
		release_dest(d);
		return false;
	}
	g_debug_outputs++;
	if (!d.cfg.vertical)
		normal_outputs++;
	d.stop_wanted = false;
	d.restarting = false;
	d.retry_wanted = false;
	d.enc_retry = false;
	d.enc_error = false;
	d.tries = 0;
	d.refusals = 0;
	d.phase = P_NONE;
	// a first connect that fails is tried again by the control thread; libobs retries a line that broke
	obs_output_set_reconnect_settings(d.output, 6, 2);
	obs_output_set_service(d.output, d.service);
	if (d.cfg.vertical) {
		obs_output_set_video_encoder(d.output, venc);
		obs_output_set_audio_encoder(d.output, aenc, 0);
	} else {
		obs_output_set_video_encoder(d.output, main_venc);
		obs_output_set_audio_encoder(d.output, main_aenc, 0);
		if (main_delay)
			obs_output_set_delay(d.output, main_delay, 0);
	}
	signal_handler_t *sh = obs_output_get_signal_handler(d.output);
	signal_handler_connect(sh, "starting", sig_starting, &d);
	signal_handler_connect(sh, "start", sig_start, &d);
	signal_handler_connect(sh, "reconnect", sig_reconnect, &d);
	signal_handler_connect(sh, "reconnect_success", sig_start, &d);
	signal_handler_connect(sh, "stop", sig_stop, &d);
	return true;
}

bool Session::start_output(Dest &d)
{
	d.connect.wait_threads(); // the last thread of the output that ends now would take the new one for itself
	episodes.started(d.index);
	set_dest(&d, DestState::Connecting);
	d.phase = P_CONNECTING;
	d.live_since_ns = 0;
	d.connect.attempt_at(now_ns() + (int64_t)obs_output_get_delay(d.output) * 1000000000LL);
	if (obs_output_start(d.output))
		return true;
	d.connect.no_attempt();
	const char *e = obs_output_get_last_error(d.output);
	std::string text = redact(e && *e ? e : "The output could not start", {d.cfg.key});
	set_dest(&d, DestState::Failed, text);
	d.phase = P_NONE;
	return false;
}

// Never from a signal. The output may still be connecting. OBS cannot interrupt that, and a stop meanwhile can crash (see
// ConnectWatch), so the attempt has to end first; a late connection must not start a reconnect behind it.
void Session::stop_thread(Dest *d)
{
	os_set_thread_name("ntj-vert-stop");
	obs_output_t *o = d->output;
	if (o) {
		obs_output_set_reconnect_settings(o, 0, 0);
		d->connect.wait_attempt();
		const bool graceful = !force_all && d->phase == P_LIVE && obs_output_active(o) &&
				      !obs_output_reconnecting(o);
		const auto limit = std::chrono::seconds(6) + std::chrono::milliseconds(obs_output_get_delay(o) * 1000ull);
		if (graceful)
			obs_output_stop(o);
		else
			obs_output_force_stop(o);
		auto deadline = Clock::now() + limit;
		bool forced = !graceful;
		for (;;) {
			if (!obs_output_active(o) && !obs_output_reconnecting(o))
				break;
			// force_all can also come while we say goodbye: the pictures that it waits for no longer come
			if (Clock::now() > deadline || (!forced && force_all)) {
				if (forced)
					break;
				obs_output_force_stop(o);
				forced = true;
				deadline = Clock::now() + std::chrono::seconds(10);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
	}
	release_dest(*d);
	set_dest(d, DestState::Stopped, d->stop_note);
	d->worker_done = true;
}

// d.output exists. g_dmx or the teardown owns d.
void Session::begin_stop(Dest &d)
{
	if (d.stop_wanted)
		return;
	d.stop_wanted = true;
	set_dest(&d, DestState::Stopping);
	if (d.worker.joinable())
		d.worker.join();
	d.worker_done = false;
	d.worker = std::thread([this, &d] { stop_thread(&d); });
}

void Session::release_dest(Dest &d)
{
	if (d.output) {
		d.connect.wait_threads();
		signal_handler_t *sh = obs_output_get_signal_handler(d.output);
		signal_handler_disconnect(sh, "starting", sig_starting, &d);
		signal_handler_disconnect(sh, "start", sig_start, &d);
		signal_handler_disconnect(sh, "reconnect", sig_reconnect, &d);
		signal_handler_disconnect(sh, "reconnect_success", sig_start, &d);
		signal_handler_disconnect(sh, "stop", sig_stop, &d);
		obs_output_release(d.output);
		d.output = nullptr;
		g_debug_outputs--;
		if (!d.cfg.vertical)
			normal_outputs--;
	}
	if (d.service) {
		obs_service_release(d.service);
		d.service = nullptr;
	}
	d.phase = P_NONE;
}

void Session::publish()
{
	std::string notice;
	{
		std::lock_guard<std::mutex> lk(notice_mx);
		notice = joined_notice();
	}
	std::lock_guard<std::mutex> lk(g_st);
	g_info.mode = mode;
	g_info.vertical = vertical;
	g_info.path = path;
	g_info.encoder = encoder_label(venc_id);
	g_info.size = size;
	g_info.fps = fps;
	g_info.error.clear();
	g_info.notice = notice; // what start() noted before this (the encoder that is not used any more) stays
}

bool request_end(const std::string &why, bool restart = false); // below: stops the whole session

void Session::doctor_fill(SessionDoctorView &v) const
{
	v.encoder_id = venc_id;
	v.half_rate = shed;
	v.dropped = dropped;
	const uint64_t n = compose_count;
	v.compose_ms = n ? (double)compose_ns / (double)n / 1e6 : -1;
}

Session::~Session()
{
	{
		std::lock_guard<std::mutex> lk(ctl_mx);
		ctl_quit = true;
	}
	ctl_cv.notify_all();
	if (ctl_thread.joinable())
		ctl_thread.join();
	release_all();
}

void Session::take_config(Dest &d, const DestConfig &c)
{
	if (!same_dest(d.cfg, c)) { // a different destination: nothing of the old one counts
		d.was_live = false;
		d.guard_stops = 0;
		d.enc_errors = 0;
		d.lost_watch.reset();
	}
	d.cfg = c;
}

bool Session::start_new(Dest &d, const DestConfig &c)
{
	// dmx is held and d has no output
	take_config(d, c);
	d.guard_stopped = false;
	d.stop_note.clear();
	d.later_note = nullptr;
	std::string e = check_destination(c.type, c.server, c.key);
	if (e.empty())
		e = conflict_text(d.index, c);
	if (!e.empty()) {
		set_dest_index(d.index, DestState::Failed, e);
		return false;
	}
	if (c.vertical) {
		if (!vertical || !venc || mode != Mode::Running) {
			set_dest_index(d.index, DestState::Failed, "Stop and start again to send a vertical picture");
			return false;
		}
	} else {
		// OBS's stream has ended, and its encoders are kept only until the outputs that use them are gone: a new output
		// would send on with them after the stream. The next start of OBS's stream starts this destination.
		if (normal_closing) {
			set_dest_index(d.index, DestState::Waiting);
			return false;
		}
		if (!normal_started) {
			if (!get_main_encoders()) {
				set_dest_index(d.index, main_err.empty() ? DestState::Waiting : DestState::Failed, main_err);
				return false;
			}
			normal_started = true;
		}
	}
	std::string err;
	if (!make_output(d, err)) {
		set_dest_index(d.index, DestState::Failed, err);
		return false;
	}
	return start_output(d);
}

bool Session::start(std::string &err)
{
	cfg = picture_config();
	set_log_secrets(secrets_of(cfg));
	{
		std::lock_guard<std::mutex> lk(g_st);
		for (auto &i : g_dest)
			i = DestInfo();
		g_stills_text.clear();
	}
	latest.assign(cfg.dests, cfg.dests + kMaxDestinations);
	refresh_main_key();
	int nv = 0, nn = 0;
	std::string first_err;
	for (int i = 0; i < kMaxDestinations; i++) {
		const DestConfig &c = cfg.dests[i];
		Dest &d = ds[i];
		d.index = i;
		d.cfg = c;
		if (!c.enabled)
			continue;
		std::string e = check_destination(c.type, c.server, c.key);
		if (e.empty())
			e = conflict_text(i, c);
		if (!e.empty()) { // this one is skipped, the others start
			set_dest_index(i, DestState::Failed, e);
			if (first_err.empty())
				first_err = c.name + ": " + e;
			continue;
		}
		set_dest_index(i, DestState::Waiting);
		d.want_start = true;
		(c.vertical ? nv : nn)++;
	}
	if (nv + nn == 0) {
		err = first_err.empty() ? "No destination is switched on" : first_err;
		return false;
	}
	vertical = nv > 0;
	if (!obs_get_video_info(&ovi)) {
		err = "OBS has no video";
		return false;
	}
	size = parse_size(cfg.size);
	const double main_fps = (double)ovi.fps_num / ovi.fps_den;
	divisor = frame_divisor(main_fps, cfg.fps == "60" ? 60 : 30);
	fps = main_fps / divisor;
	pic_ns = (uint64_t)(1e9 / fps);

	if (vertical) {
		path = choose_path(cfg.use_vscenes && picture_has_vscenes());
		picture_set_mode(path == Path::Canvas ? PicMode::Canvas : PicMode::Compose);
		if (path == Path::Canvas)
			picture_refresh_vscene();
		registered = available_encoders();
		std::vector<std::string> cands = encoder_candidates(cfg.encoder, path == Path::Canvas, registered);
		if (cfg.encoder == "auto") { // an encoder that failed twice earlier in this run of OBS is not tried again
			std::vector<std::string> keep;
			std::string skipped;
			for (const std::string &id : cands) {
				if (encoder_is_bad(id))
					skipped = id;
				else
					keep.push_back(id);
			}
			if (!skipped.empty() && !keep.empty()) {
				cands = keep;
				set_notice(&Session::notice_enc, "The " + encoder_label(skipped) +
									 " encoder failed twice and is not used until OBS is closed");
			}
		}
		std::string last;
		if (cands.empty())
			last = "NVIDIA NVENC works only with [V] scenes. Choose Quick Sync, AMD AMF or x264";
		bool built = false;
		for (const std::string &id : cands) {
			std::string e;
			if (!build_video(id, e)) {
				last = e;
				release_video();
				if (cfg.encoder != "auto")
					break;
				continue;
			}
			venc_id = id;
			// sound: the encoder of OBS's own stream when it runs, else one of ours for track 1
			if (get_main_encoders()) {
				aenc = obs_encoder_get_ref(main_aenc);
			} else {
				obs_data_t *as = obs_data_create();
				obs_data_set_int(as, "bitrate", 128);
				aenc = obs_audio_encoder_create("ffmpeg_aac", "ntj vertical audio", as, 0, nullptr);
				obs_data_release(as);
				if (!aenc) {
					last = "OBS has no AAC encoder";
					release_video();
					break;
				}
				aenc_own = true;
				g_debug_encoders++;
				obs_encoder_set_audio(aenc, obs_get_audio());
			}
			if (path == Path::Compose) {
				video_scale_info conv = {};
				conv.format = VIDEO_FORMAT_NV12;
				conv.width = ovi.output_width;
				conv.height = ovi.output_height;
				conv.range = ovi.range;
				conv.colorspace = ovi.colorspace;
				compose_quit = false;
				compose_thread = std::thread([this] { compose_loop(); });
				std::lock_guard<std::mutex> rk(raw_mx);
				obs_add_raw_video_callback2(convert_to_nv12 ? &conv : nullptr, (uint32_t)divisor,
							    &Session::raw_cb, this);
				raw_attached = true;
			}
			// the first output decides whether the encoder starts; the others follow
			bool ok = true;
			bool first = true;
			for (auto &d : ds) {
				if (!d.want_start || !d.cfg.vertical)
					continue;
				std::string oerr;
				if (!make_output(d, oerr)) {
					if (first) {
						last = oerr;
						ok = false;
						break;
					}
					set_dest_index(d.index, DestState::Failed, oerr);
					continue;
				}
				if (!start_output(d)) {
					if (first) {
						// the encoder did not start, not the destination: it is not to blame
						std::lock_guard<std::mutex> lk(g_st);
						last = g_dest[d.index].error;
						g_dest[d.index].state = DestState::Off;
						g_dest[d.index].error.clear();
						ok = false;
						break;
					}
					continue; // this destination failed on its own
				}
				first = false;
			}
			if (ok) {
				built = true;
				break;
			}
			// this encoder does not work: take everything back and try the next one
			for (auto &d : ds)
				release_dest(d);
			logf(LOG_WARNING, "encoder %s did not start: %s", id.c_str(), last.c_str());
			last = "the " + encoder_label(id) + " encoder did not start";
			release_video();
			if (cfg.encoder != "auto")
				break;
		}
		if (!built) {
			err = last.empty() ? "The vertical picture could not start" : last;
			err[0] = (char)std::toupper((unsigned char)err[0]);
			picture_set_mode(PicMode::Idle);
			release_main();
			return false;
		}
		if (path == Path::Compose) {
			applied_stills = still_files(cfg);
			queue_stills(applied_stills);
		}
		logf(LOG_INFO, "vertical picture %dx%d at %.4g fps with %s, %s", size.w, size.h, fps, venc_id.c_str(),
		     path == Path::Compose ? "composed in memory" : "own canvas ([V] scenes)");
	}
	mode = Mode::Running;
	publish();
	if (video_t *mv = obs_get_video()) {
		main_skip.set_baseline(video_output_get_total_frames(mv), video_output_get_skipped_frames(mv));
		main_skip.reset();
	}
	start_normal_dests();
	last_sig.assign(kMaxDestinations, DestConfig());
	for (int i = 0; i < kMaxDestinations; i++)
		last_sig[i] = cfg.dests[i];
	ctl_thread = std::thread([this] { control_loop(); });
	return true;
}

void Session::set_notice(std::string Session::*part, const std::string &text)
{
	std::string all;
	{
		std::lock_guard<std::mutex> lk(notice_mx);
		this->*part = text;
		all = joined_notice();
	}
	std::lock_guard<std::mutex> lk(g_st);
	g_info.notice = all;
}

// notice_mx is held
std::string Session::joined_notice() const
{
	std::string all;
	for (const std::string *t : {&notice_changed, &notice_load, &notice_enc}) {
		if (t->empty())
			continue;
		if (!all.empty())
			all += ". ";
		all += *t;
	}
	return all;
}

// The key of OBS's own stream, to refuse a destination that would send a second stream into it. While OBS
// streams it comes from the output, which we hold a reference to. Otherwise the frontend's service is the only
// source; it is a bare pointer, and it is only read here, once, at the start.
void Session::refresh_main_key()
{
	std::string key;
	obs_output_t *out = obs_frontend_streaming_active() ? obs_frontend_get_streaming_output() : nullptr;
	if (out) {
		if (obs_service_t *svc = obs_output_get_service(out)) {
			const char *k = obs_service_get_connect_info(svc, OBS_SERVICE_CONNECT_INFO_STREAM_KEY);
			if (k)
				key = k;
		}
		obs_output_release(out);
	} else if (obs_service_t *svc = obs_frontend_get_streaming_service()) {
		const char *k = obs_service_get_connect_info(svc, OBS_SERVICE_CONNECT_INFO_STREAM_KEY);
		if (k)
			key = k;
	}
	std::lock_guard<std::mutex> lk(dmx);
	main_key = key;
}

// dmx is held, or nothing else runs yet. "" when the destination may start.
std::string Session::conflict_text(int index, const DestConfig &c)
{
	if (!c.enabled || c.key.empty())
		return "";
	if (same_stream_key(c.key, main_key))
		return "This is the key of OBS's own stream. A second stream needs its own key";
	for (int j = 0; j < index && j < (int)latest.size(); j++) {
		const DestConfig &o = latest[(size_t)j];
		if (o.enabled && o.server == c.server && same_stream_key(o.key, c.key))
			return "Destination " + std::to_string(j + 1) + " has the same key";
	}
	return "";
}

// OBS's stream has started: read its key again and stop what already sends into it.
void Session::main_stream_started()
{
	refresh_main_key();
	std::lock_guard<std::mutex> lk(dmx);
	for (Dest &d : ds) {
		if (!d.output || d.stop_wanted || d.owned_by_teardown || !same_stream_key(d.cfg.key, main_key))
			continue;
		logf(LOG_WARNING, "destination %d uses the key of OBS's own stream: stopping it", d.index + 1);
		d.target = d.cfg;
		d.restart_pending = false;
		d.stop_note = "This is the key of OBS's own stream. A second stream needs its own key";
		begin_stop(d);
	}
}

void Session::start_normal_dests()
{
	Config now = picture_config();
	std::lock_guard<std::mutex> lk(dmx);
	latest.assign(now.dests, now.dests + kMaxDestinations);
	for (int i = 0; i < kMaxDestinations; i++) {
		Dest &d = ds[i];
		const DestConfig &w = now.dests[i];
		if (!w.enabled || w.vertical || d.output || d.stop_wanted)
			continue;
		start_new(d, w);
	}
}

// The files are read on a thread of their own and swapped in when ready.
void Session::note_still_stamps(const StillFiles &files)
{
	const std::string *paths[3] = {&files.full, &files.top, &files.bottom};
	for (int i = 0; i < 3; i++) {
		Stamp &st = stills_stamp[i];
		still_stamp(*paths[i], st.mtime, st.size);
	}
}

void Session::queue_stills(const StillFiles &files)
{
	note_still_stamps(files);
	bool spawn;
	{
		std::lock_guard<std::mutex> lk(stills_mx);
		stills_next = files;
		stills_pending = true;
		spawn = !stills_running;
		stills_running = true;
	}
	if (!spawn)
		return;
	if (stills_thread.joinable())
		stills_thread.join();
	stills_thread = std::thread([this] {
		os_set_thread_name("ntj-vert-pic");
		lower_this_thread();
		for (;;) {
			StillFiles f;
			{
				std::lock_guard<std::mutex> lk(stills_mx);
				if (!stills_pending) {
					stills_running = false;
					return;
				}
				f = stills_next;
				stills_pending = false;
			}
			std::shared_ptr<Composer> c;
			{
				std::lock_guard<std::mutex> lk(comp_mx);
				c = composer;
			}
			if (!c)
				continue;
			std::string r = c->set_stills(f);
			if (!r.empty())
				logf(LOG_WARNING, "stills: %s", r.c_str()); // file kinds and reasons only, never a path or a key
			std::lock_guard<std::mutex> lk(g_st);
			g_stills_text = r;
		}
	});
}

void Session::settings_changed()
{
	if (mode != Mode::Running)
		return;
	Config now = picture_config();
	// what is read once, at the start, cannot change while it runs
	std::string changed;
	auto add = [&](const char *what) {
		if (!changed.empty())
			changed += ", ";
		changed += what;
	};
	const Size ns = parse_size(now.size);
	if (ns.w != size.w || ns.h != size.h)
		add("size");
	if (now.fps != cfg.fps)
		add("frame rate");
	if (now.bitrate != cfg.bitrate)
		add("bit rate");
	if (now.encoder != cfg.encoder || now.x264_preset != cfg.x264_preset || now.x264_threads != cfg.x264_threads)
		add("encoder");
	if (now.use_vscenes != cfg.use_vscenes)
		add("[V] scenes");
	set_notice(&Session::notice_changed,
		   changed.empty() ? ""
				   : "Not applied yet: " + changed +
					     ". Press Stop, then Start. This interrupts all vertical destinations");
	if (path != Path::Compose)
		return;
	std::shared_ptr<Composer> c;
	{
		std::lock_guard<std::mutex> lk(comp_mx);
		c = composer;
	}
	if (c)
		c->set_view(view_of(now));
	StillFiles f = still_files(now);
	if (f.full != applied_stills.full || f.top != applied_stills.top || f.bottom != applied_stills.bottom) {
		applied_stills = f;
		queue_stills(f);
	}
}

// The button: a still that was saved over under the same name is read again (and only then: a large picture costs
// time while live). g_ctl is held.
void Session::refresh_stills()
{
	if (mode != Mode::Running || path != Path::Compose)
		return;
	const StillFiles f = still_files(picture_config());
	bool changed = f.full != applied_stills.full || f.top != applied_stills.top || f.bottom != applied_stills.bottom;
	const std::string *paths[3] = {&f.full, &f.top, &f.bottom};
	for (int i = 0; i < 3 && !changed; i++) {
		if (paths[i]->empty())
			continue;
		Stamp now;
		still_stamp(*paths[i], now.mtime, now.size);
		changed = now.mtime != stills_stamp[i].mtime || now.size != stills_stamp[i].size;
	}
	if (changed) {
		applied_stills = f;
		queue_stills(f);
	}
}

// ------------------------------------------------------------------ the control thread

void Session::control_loop()
{
	os_set_thread_name("ntj-vert-ctl");
	// Windows keeps the PC awake per thread, and OBS does it only for its own outputs
	os_inhibit_t *inh = os_inhibit_sleep_create("NTJ Vertical is sending");
	if (inh)
		os_inhibit_sleep_set_active(inh, true);
	for (;;) {
		{
			std::unique_lock<std::mutex> lk(ctl_mx);
			ctl_cv.wait_for(lk, std::chrono::milliseconds(200), [&] { return ctl_quit; });
			if (ctl_quit)
				break;
		}
		tick();
	}
	if (inh) {
		os_inhibit_sleep_set_active(inh, false);
		os_inhibit_sleep_destroy(inh);
	}
}

void Session::check_dest(Dest &d)
{
	obs_output_t *o = d.output;
	const int64_t now = now_ns();
	if (d.phase == P_LIVE && !d.counted_live) {
		if (obs_output_get_total_frames(o) > 0) {
			d.counted_live = true;
			d.tries = 0;
			d.refusals = 0;
			d.was_live = true;
			d.enc_retry = false;
			set_dest(&d, DestState::Live);
			return;
		}
		if (!d.live_since_ns)
			return;
		const double elapsed = (now - d.live_since_ns) / 1e9;
		obs_encoder_t *v = d.cfg.vertical ? venc : main_venc;
		obs_encoder_t *a = d.cfg.vertical ? aenc : main_aenc;
		const bool dead = elapsed > 1.0 && ((v && !obs_encoder_active(v)) || (a && !obs_encoder_active(a)));
		// a destination that joins late waits for the next key frame (2 s here) plus a margin
		const double limit = (d.cfg.vertical ? 12.0 : 15.0) + (d.cfg.vertical ? 0.0 : (double)main_delay);
		if (dead || elapsed > limit) {
			logf(LOG_WARNING,
			     "destination %d is connected but sends nothing after %.1f s (encoders active: %d %d, own pictures composed: %llu, dropped: %llu, video output: %llu pictures %llu skipped, bytes sent: %llu): starting it again",
			     d.index + 1, elapsed, v && obs_encoder_active(v) ? 1 : 0, a && obs_encoder_active(a) ? 1 : 0,
			     (unsigned long long)compose_count.load(), (unsigned long long)dropped.load(),
			     (unsigned long long)(own_video ? video_output_get_total_frames(own_video) : 0),
			     (unsigned long long)(own_video ? video_output_get_skipped_frames(own_video) : 0),
			     (unsigned long long)obs_output_get_total_bytes(o));
			d.restarting = true;
			d.connect.wait_threads();
			obs_output_force_stop(o);
		}
		return;
	}
	if (d.phase == P_ENDED && d.retry_wanted && now >= d.next_try_ns && !obs_output_active(o) &&
	    !obs_output_reconnecting(o)) {
		std::string text;
		{
			std::lock_guard<std::mutex> lk(g_st);
			text = g_dest[d.index].error;
		}
		if (give_up(&d)) {
			d.retry_wanted = false;
			const bool instagram = d.cfg.type == DestType::Instagram;
			if (d.enc_retry)
				text = "The encoder keeps failing";
			else if (instagram && d.last_code == OBS_OUTPUT_INVALID_STREAM)
				text = kRefused;
			set_dest(&d, DestState::Failed, text.empty() ? (instagram ? kNoConnection : "Could not connect") : text);
			return;
		}
		d.tries++;
		d.retry_wanted = false;
		if (!start_output(d) && d.enc_retry) { // the encoder cannot even start again
			enc_episodes = std::max(enc_episodes, 2);
			consider_x264();
		}
		if (d.phase == P_CONNECTING) {
			std::lock_guard<std::mutex> lk(g_st);
			g_dest[d.index].error = text;
			g_dest[d.index].state = DestState::Retrying;
		}
	}
}

// The encoder failed under the vertical outputs. The first time every destination is simply started again (libobs
// makes the encoder afresh). The second time, with "Automatic" and a hardware encoder, the session is made again
// with x264 and the hardware encoder is left alone until OBS is closed.
void Session::note_encoder_episode()
{
	enc_episodes++;
	logf(LOG_WARNING, "the vertical encoder %s failed (%d times in this session)", venc_id.c_str(), enc_episodes);
	if (enc_episodes >= 2)
		consider_x264();
}

void Session::consider_x264()
{
	if (want_x264 || cfg.encoder != "auto" || !is_hardware_id(venc_id))
		return;
	logf(LOG_WARNING, "the encoder %s failed twice: making the vertical picture again with x264", venc_id.c_str());
	mark_encoder_bad(venc_id);
	want_x264 = true;
}

void Session::apply_changes(bool manual)
{
	Config now = picture_config();
	latest.assign(now.dests, now.dests + kMaxDestinations);
	std::vector<std::string> sec = secrets_of(now);
	for (auto &d : ds) {
		if (!d.cfg.key.empty())
			sec.push_back(d.cfg.key);
	}
	set_log_secrets(sec);
	for (int i = 0; i < kMaxDestinations; i++) {
		Dest &d = ds[i];
		const DestConfig &w = now.dests[i];
		if (d.owned_by_teardown || d.stop_wanted)
			continue;
		if (d.output) {
			if (!w.enabled) {
				d.target = w;
				d.restart_pending = false;
				d.stop_note.clear();
				begin_stop(d);
			} else if (!same_dest(d.cfg, w)) {
				d.target = w;
				d.restart_pending = true;
				d.stop_note.clear();
				begin_stop(d);
			} else if (manual && (d.phase == P_ENDED || d.phase == P_NONE) && !d.retry_wanted &&
				   !obs_output_active(d.output)) {
				d.tries = 0;
				d.refusals = 0;
				start_output(d); // try again
			}
		} else if (w.enabled && (!same_dest(d.cfg, w) || manual)) {
			start_new(d, w);
		} else if (!same_dest(d.cfg, w)) {
			d.cfg = w;
			if (!w.enabled) {
				d.guard_stopped = false; // switched off by the operator: the upload guard must not bring it back
				set_dest_index(i, DestState::Off);
			}
		}
	}
}

// A vertical or normal destination that lost its line a short time ago (it was live and is reconnecting or waiting to
// retry). One that stays away for minutes does not count any more. Called once per second.
bool Session::line_trouble(bool main_lost)
{
	bool trouble = false;
	for (Dest &d : ds) {
		if (!d.output || d.stop_wanted)
			continue;
		const bool lost = lost_line(d.was_live, obs_output_reconnecting(d.output) || d.phase == P_RECONNECT,
					    d.phase == P_CONNECTING, d.phase == P_ENDED && d.retry_wanted, d.enc_retry);
		// every destination is fed, also after one that counts
		if (d.lost_watch.feed(lost, d.phase == P_LIVE && d.counted_live, main_lost))
			trouble = true;
	}
	return trouble;
}

// The vertical picture must never cost OBS's own stream anything. Two things are watched once per second.
// (1) The PC: OBS's own encoders skip pictures because they are too slow, or the vertical picture falls behind. The
// first answer is half the pictures per second (half the composing and encoding work); if OBS's own
// encoders still skip, the vertical destinations are stopped, because stopping one of several frees no encoding time.
// (2) The upload: see guard_network.
void Session::guard_load(int64_t now)
{
	if (!vertical || !venc || !obs_encoder_active(venc))
		return;
	bool main_hit = false, own_hit = false;
	if (video_t *mv = obs_get_video())
		main_hit = main_skip.feed(video_output_get_total_frames(mv), video_output_get_skipped_frames(mv));
	if (path == Path::Compose && own_video) {
		const uint64_t lost = dropped.load() + video_output_get_skipped_frames(own_video);
		own_hit = own_skip.feed(cb_count.load(), lost);
	}
	if (const int test = g_test_load; test >= 0) {
		main_hit = test == 1;
		own_hit = false;
	}
	pressure_main = main_hit ? pressure_main + 1 : std::max(0, pressure_main - 1);
	pressure_own = own_hit ? pressure_own + 1 : std::max(0, pressure_own - 1);
	// the half rate is given up after two calm minutes (twice at most); a busy moment at the start of the
	// service must not cost the picture rate for the rest of it
	if (shed && shed_recovery.feed(main_hit || own_hit || pressure_main > 0 || pressure_own > 0)) {
		shed = false;
		logf(LOG_INFO, "the PC has been calm: the vertical picture has its full rate again");
		set_notice(&Session::notice_load, "");
		return;
	}
	if (pressure_main < 10 && pressure_own < 10)
		return;
	const bool main_bad = pressure_main >= 10;
	pressure_main = pressure_own = 0;
	if (path == Path::Compose && !shed) {
		shed = true;
		shed_at_ns = now;
		shed_recovery.entered();
		logf(LOG_WARNING, "the PC is too slow (%s): the vertical picture now has half the pictures per second",
		     main_bad ? "OBS's own encoders skip pictures" : "the vertical picture falls behind");
		set_notice(&Session::notice_load, half_rate_text(fps, shed_recovery.return_left()));
		return;
	}
	if (!main_bad || now - shed_at_ns < 10000000000LL)
		return;
	logf(LOG_WARNING, "OBS's own encoders still skip pictures: stopping the vertical picture");
	for (Dest &d : ds) {
		if (d.owned_by_teardown)
			continue;
		if (d.stop_wanted) {
			// on its way to a pause or to a new start: it must not bring the encoder back either
			if (d.target.vertical && (d.guard_stopped || d.restart_pending)) {
				d.guard_stopped = false;
				d.restart_pending = false;
				d.later_note = kPcTooSlow; // stop_note belongs to the stop thread now
			}
			continue;
		}
		if (!d.cfg.vertical)
			continue;
		if (!d.output) {
			if (d.guard_stopped) { // paused by the upload guard: it would start the encoder again after a calm minute
				d.guard_stopped = false;
				set_dest_index(d.index, DestState::Stopped, kPcTooSlow);
			}
			continue;
		}
		d.target = d.cfg;
		d.restart_pending = false;
		d.stop_note = kPcTooSlow;
		begin_stop(d);
	}
}

// (2) The upload. OBS's own stream comes first. When it drops frames (or, with OBS's dynamic bit rate, sends less
// and less), the last destination is paused; it starts again when OBS's stream has been steady for a minute, twice at
// most, then it stays stopped. A broken line is not competition for the upload: nothing is counted while OBS's
// stream or one of our outputs is reconnecting (one of ours only for the first minutes, see LostLineWatch).
void Session::guard_network(int64_t now)
{
	if (!obs_frontend_streaming_active()) {
		line_trouble(false); // the time without a line counts on
		drop_seconds = low_seconds = calm_seconds = 0;
		have_base = false;
		rate_watch.reset();
		return;
	}
	obs_output_t *out = obs_frontend_get_streaming_output();
	if (!out)
		return;
	const uint64_t dropped_now = (uint64_t)obs_output_get_frames_dropped(out);
	const uint64_t bytes = (uint64_t)obs_output_get_total_bytes(out);
	const bool main_reconnecting = obs_output_reconnecting(out);
	if (!have_base) {
		obs_data_t *os = obs_output_get_settings(out);
		main_dbr = os && obs_data_get_bool(os, "dyn_bitrate");
		if (os)
			obs_data_release(os);
		// what the stream can normally send: after a stall OBS sends its backlog in a burst, and that must not
		// become the rate that the healthy stream is compared with
		main_limit_bytes = 0;
		long long kbps = 0;
		for (obs_encoder_t *e : {obs_output_get_video_encoder(out), obs_output_get_audio_encoder(out, 0)}) {
			obs_data_t *es = e ? obs_encoder_get_settings(e) : nullptr;
			if (es) {
				kbps += obs_data_get_int(es, "bitrate");
				obs_data_release(es);
			}
		}
		if (kbps > 0)
			main_limit_bytes = (double)kbps * 125.0 * 1.15;
	}
	obs_output_release(out);
	const bool broken_line = line_trouble(main_reconnecting) || main_reconnecting;
	if (!have_base) {
		have_base = true;
		last_dropped = dropped_now;
		rate_watch.reset();
		rate_watch.set_limit(main_limit_bytes);
		calm_seconds = 0;
		return;
	}
	const bool drops = dropped_now > last_dropped;
	last_dropped = dropped_now;
	const bool low = main_dbr && rate_watch.feed(bytes);
	calm_seconds = (drops || low || broken_line) ? 0 : calm_seconds + 1;
	drop_seconds = drops && !broken_line ? drop_seconds + 1 : 0;
	low_seconds = low && !broken_line ? low_seconds + 1 : 0;

	for (Dest &d : ds) { // paused destinations come back
		if (!d.guard_stopped || d.output || d.stop_wanted || d.owned_by_teardown || d.guard_stops > 2 ||
		    !d.cfg.enabled)
			continue;
		if (calm_seconds >= 60 && now >= d.resume_at_ns) {
			logf(LOG_INFO, "OBS's own stream has been steady: starting destination %d again", d.index + 1);
			const DestConfig c = d.cfg;
			start_new(d, c);
		}
	}

	if ((drop_seconds < 5 && low_seconds < 10) || now < guard_cooldown_ns)
		return;
	drop_seconds = low_seconds = 0;
	guard_cooldown_ns = now + 15000000000LL;
	for (int i = kMaxDestinations - 1; i >= 0; i--) {
		Dest &d = ds[i];
		// one that sends nothing (waiting for its next try, connecting) frees no upload when it is stopped
		if (!d.output || d.stop_wanted || !d.cfg.enabled || d.owned_by_teardown || d.phase != P_LIVE)
			continue;
		d.guard_stops++;
		logf(LOG_WARNING, "OBS's own stream is short of upload: stopping destination %d (%d)", i + 1, d.guard_stops);
		d.target = d.cfg;
		d.restart_pending = false;
		if (d.guard_stops <= 2) {
			d.guard_stopped = true;
			d.resume_at_ns = now + (int64_t)d.guard_stops * 60000000000LL;
			d.stop_note = "Paused: OBS's own stream was dropping frames. It starts again when OBS's stream has been steady for a minute";
		} else {
			d.guard_stopped = false;
			d.stop_note = d.cfg.vertical ? "OBS's own stream kept dropping frames. Stop and start again with 720x1280 or a lower bit rate"
						     : "OBS's own stream kept dropping frames. Check the upload";
		}
		begin_stop(d);
		break;
	}
}

void Session::upload_guard()
{
	const int64_t now = now_ns();
	if (now - last_guard_ns < 1000000000LL)
		return;
	last_guard_ns = now;
	guard_load(now);
	guard_network(now);
}

void Session::tick()
{
	bool end = false;
	{
		std::lock_guard<std::mutex> lk(dmx);
		if (mode != Mode::Running)
			return;
		uint32_t enc_failed = 0;
		for (Dest &d : ds) {
			if (d.enc_error.exchange(false))
				enc_failed |= 1u << d.index;
		}
		if (episodes.failed(enc_failed))
			note_encoder_episode();
		for (int i = 0; i < kMaxDestinations; i++) {
			Dest &d = ds[i];
			if (d.owned_by_teardown)
				continue;
			if (d.stop_wanted) {
				if (!d.worker_done)
					continue;
				if (d.worker.joinable())
					d.worker.join();
				d.stop_wanted = false;
				const bool rp = d.restart_pending;
				d.restart_pending = false;
				if (rp) {
					start_new(d, d.target);
				} else {
					take_config(d, d.target);
					if (!d.target.enabled && d.stop_note.empty())
						set_dest_index(i, DestState::Off);
					else if (d.later_note)
						set_dest_index(i, DestState::Stopped, d.later_note);
				}
				d.later_note = nullptr;
				continue;
			}
			if (d.output)
				check_dest(d);
		}
		// settings change while live: after a short pause in the typing, or at once on the button
		Config now = picture_config();
		latest.assign(now.dests, now.dests + kMaxDestinations);
		std::vector<DestConfig> sig(now.dests, now.dests + kMaxDestinations);
		bool changed = sig.size() != last_sig.size();
		for (size_t i = 0; !changed && i < sig.size(); i++)
			changed = !same_dest(sig[i], last_sig[i]);
		const int64_t t = now_ns();
		if (changed) {
			last_sig = sig;
			sig_time_ns = t;
		}
		const bool manual = apply_requested.exchange(false);
		if (manual || t - sig_time_ns > 2000000000LL)
			apply_changes(manual);
		upload_guard();

		// nothing left that sends: end the session
		if (vertical) {
			bool alive = false;
			for (Dest &d : ds) {
				if (!d.cfg.vertical || !d.cfg.enabled)
					continue;
				if (d.stop_wanted || (d.output && (d.phase == P_CONNECTING || d.phase == P_LIVE ||
								  d.phase == P_RECONNECT || d.retry_wanted)))
					alive = true;
				// paused by the upload protection and due to come back (only while OBS's stream runs)
				if (d.guard_stopped && !d.output && d.guard_stops <= 2 && obs_frontend_streaming_active())
					alive = true;
				// a vertical destination that is still switched on may be started by the operator
			}
			if (alive)
				no_dest_since_ns = 0;
			else if (!no_dest_since_ns)
				no_dest_since_ns = t;
			else if (t - no_dest_since_ns > 3000000000LL)
				end = true;
		}
	}
	if (want_x264 && request_end("the encoder failed twice: starting again with x264", true))
		want_x264 = false;
	if (end && request_end("no vertical destination is sending any more"))
		no_dest_since_ns = 0;
}

// ------------------------------------------------------------------ teardown

// Runs on a thread of its own: the UI thread must not wait for the servers.
void Session::teardown(bool whole)
{
	if (whole) {
		{
			std::lock_guard<std::mutex> lk(ctl_mx);
			ctl_quit = true;
		}
		ctl_cv.notify_all();
		if (ctl_thread.joinable())
			ctl_thread.join();
	}
	std::vector<Dest *> sel;
	{
		std::lock_guard<std::mutex> lk(dmx);
		if (!whole) {
			normal_started = false;
			normal_closing = true; // what exists now is in sel; nothing is added until it is gone
		}
		for (Dest &d : ds) {
			if ((d.output || d.worker.joinable()) && (whole || !d.cfg.vertical)) {
				d.owned_by_teardown = true;
				sel.push_back(&d);
			}
		}
		for (Dest *d : sel) {
			d->restart_pending = false;
			if (d->output && !d->stop_wanted) {
				d->stop_note.clear();
				begin_stop(*d);
			}
		}
		if (has_normal_outputs())
			hold_main(HoldStop);
		if (whole) // a whole stop that was asked for before this got the lock has set it already
			stops_begun = true;
	}
	for (Dest *d : sel) {
		if (d->worker.joinable())
			d->worker.join();
	}
	for (Dest *d : sel) {
		d->later_note = nullptr; // it was for the stop that has just ended
		d->stop_wanted = false;
		d->owned_by_teardown = false;
	}
	if (!whole) {
		// the encoders of OBS's stream are only kept as long as they are used. The control thread is still running, and it
		// reads them under dmx.
		std::lock_guard<std::mutex> lk(dmx);
		release_main();
		if (!has_normal_outputs())
			let_main_go(HoldStop);
		normal_closing = false;
		return;
	}
	release_video();
	release_main();
	let_main_go(HoldAll);
	picture_set_mode(PicMode::Idle);
	mode = Mode::Idle;
	std::lock_guard<std::mutex> lk(g_st);
	g_info.mode = Mode::Idle;
	g_info.notice.clear();
	g_info.stop_note.clear();
	g_info.error = end_reason;
	for (int i = 0; i < kMaxDestinations; i++) {
		// a Failed destination and a Stopped one that carries a reason keep it: that text is all the operator has
		if (g_dest[i].state != DestState::Failed && !(g_dest[i].state == DestState::Stopped && !g_dest[i].error.empty()))
			g_dest[i].state = DestState::Off;
	}
}

// A whole stop is asked for while teardown(false) waits for the normal destinations, which can take a minute. Everything
// else begins to stop now and not after that; teardown(true) waits for it later. mode is no longer Running, so the control
// thread starts nothing behind it.
void Session::stop_rest()
{
	std::lock_guard<std::mutex> lk(dmx);
	for (Dest &d : ds) {
		d.restart_pending = false;
		if (d.output && !d.stop_wanted) {
			d.stop_note.clear();
			begin_stop(d);
		}
	}
	if (has_normal_outputs())
		hold_main(HoldStop);
	stops_begun = true;
}

void Session::release_all()
{
	for (auto &d : ds) {
		if (d.worker.joinable())
			d.worker.join();
		d.stop_wanted = true; // no text for the stop
		release_dest(d);
	}
	release_video();
	release_main();
	let_main_go(HoldAll);
}

// ------------------------------------------------------------------ control

// g_ctl is held
void reap()
{
	if (g_teardown.joinable() && !g_teardown_running)
		g_teardown.join();
	if (g_session && g_session->mode == Mode::Idle && !g_teardown_running) {
		if (g_teardown.joinable())
			g_teardown.join();
		g_session.reset();
	}
}

void wait_teardown()
{
	if (g_teardown.joinable())
		g_teardown.join();
}

void on_stream_started_locked();
void start_locked(bool quiet);

// The vertical session ended on purpose (its hardware encoder failed twice): make it again, now with x264.
void spawn_restart_session()
{
	std::lock_guard<std::mutex> lk(g_restart_mx);
	g_restarts.emplace_back([] {
		std::lock_guard<std::mutex> c(g_ctl);
		// every stop by the operator clears the flag under g_ctl, so a Stop during the teardown cancels the restart
		if (!g_restart_session.exchange(false) || g_exiting)
			return;
		if (g_restart_needs_stream && !obs_frontend_streaming_active())
			return; // OBS's stream ended meanwhile, and the session was following it
		reap();
		start_locked(true);
	});
}

void spawn_restart()
{
	std::lock_guard<std::mutex> lk(g_restart_mx);
	g_restarts.emplace_back([] {
		std::lock_guard<std::mutex> c(g_ctl);
		if (!g_exiting)
			on_stream_started_locked();
	});
}

// On the UI thread. OBS refuses by itself when something is using its video again.
void reset_video_task(void *)
{
	if (g_exiting)
		return;
	logf(LOG_INFO, "asking OBS to apply the video settings of the profile now");
	obs_frontend_reset_video();
}

void spawn_teardown(bool whole)
{
	{
		std::lock_guard<std::mutex> lk(g_down_mx);
		if (g_teardown_running) {
			// The running one sees it before it says that it has ended. When that one is a whole one, mode is not Running.
			if (whole && g_session->mode == Mode::Running) {
				g_want_whole = true;
				g_session->mode = Mode::Stopping;
				{
					std::lock_guard<std::mutex> st(g_st);
					g_info.mode = Mode::Stopping;
				}
				g_session->stop_rest();
			}
			return;
		}
		g_want_whole = false;
		g_teardown_running = true;
	}
	if (g_teardown.joinable())
		g_teardown.join();
	Session *s = g_session.get();
	if (s->has_normal_outputs()) // on this thread: when OBS's stream ends that is the one that could reset the video next
		s->hold_main(Session::HoldStop);
	if (whole)
		s->mode = Mode::Stopping;
	{
		std::lock_guard<std::mutex> lk(g_st);
		if (whole)
			g_info.mode = Mode::Stopping;
	}
	g_teardown = std::thread([s, whole] {
		os_set_thread_name("ntj-vert-down");
		for (bool all = whole;;) {
			s->teardown(all);
			std::lock_guard<std::mutex> lk(g_down_mx);
			const bool again = g_want_whole && !all;
			g_want_whole = false;
			if (!again) {
				g_teardown_running = false;
				break;
			}
			all = true;
		}
		if (g_reset_owed.exchange(false) && !g_exiting)
			obs_queue_task(OBS_TASK_UI, reset_video_task, nullptr, false);
		// OBS's stream started while we were stopping: do what that start asks for now
		// the restart of the session comes first: it takes OBS's stream into account itself, and a flag that
		// stays set would start the vertical session again at some later stop
		const bool pending = g_pending_start.exchange(false);
		if (g_restart_session)
			spawn_restart_session();
		else if (pending)
			spawn_restart();
	});
}

void set_idle_error(const std::string &text)
{
	std::lock_guard<std::mutex> lk(g_st);
	g_info.mode = Mode::Idle;
	g_info.error = text;
}

// g_ctl is held. quiet: no message when there is nothing to start.
void start_locked(bool quiet)
{
	reap();
	if (g_session && g_session->mode == Mode::Running) {
		g_session->apply_now(); // the button also applies changes to a running session
		g_session->refresh_stills(); // and reads a still again that was saved over under the same name
		return;
	}
	if (g_session || g_teardown_running) {
		if (g_session && g_session->mode == Mode::Stopping)
			set_idle_error("Still stopping. Try again in a moment.");
		return;
	}
	auto s = std::make_unique<Session>();
	{
		std::lock_guard<std::mutex> lk(g_st);
		g_info = SessionInfo();
		g_info.mode = Mode::Starting;
	}
	std::string err;
	if (!s->start(err)) {
		s.reset();
		{ // nothing runs and nothing waits: no destination may say "Waits for OBS's stream"
			std::lock_guard<std::mutex> lk(g_st);
			for (DestInfo &i : g_dest) {
				if (i.state != DestState::Failed)
					i = DestInfo();
			}
		}
		if (!quiet || err != "No destination is switched on")
			set_idle_error(err);
		else
			set_idle_error("");
		if (!err.empty())
			logf(LOG_WARNING, "not started: %s", err.c_str());
		return;
	}
	g_session = std::move(s);
}

void stop_locked(const std::string &why)
{
	reap();
	if (!g_session)
		return;
	if (!why.empty())
		logf(LOG_INFO, "stopping: %s", why.c_str());
	spawn_teardown(true);
}

// picture_reload has made a new settings source, and the canvas still draws with the one before it. On the UI thread, g_ctl held.
void Session::use_new_picture()
{
	if (!canvas)
		return;
	picture_set_mode(PicMode::Canvas);
	picture_refresh_vscene();
	obs_canvas_set_channel(canvas, 0, picture_draw_source());
}

// OBS is about to reset its video, and refuses while our callback is attached: let go of it now, also when a stop is
// already under way (a destination inside its connect attempt can keep that stop waiting for a minute).
void let_go_of_video_locked()
{
	if (!g_session)
		return;
	g_session->force_all = true;
	g_session->detach_raw();
}

// Waits for the stop. force: frames no longer come (profile change, exit), so a graceful stop would hang.
void stop_sync_locked(bool force)
{
	g_restart_session = false;
	if (force)
		let_go_of_video_locked();
	if (g_teardown_running && g_session && g_session->mode == Mode::Running)
		spawn_teardown(true); // only the normal destinations are being stopped: the others do not wait for them
	wait_teardown();
	if (g_session && g_session->mode != Mode::Idle)
		g_session->teardown(true);
	g_session.reset();
	g_teardown_running = false;
}

// OBS is about to change the profile and resets its video right after this event. What of ours can still take frames from
// that video, now or after a late connect, has to be gone by then: the outputs of the normal picture, and the canvas of the
// [V] scenes. The outputs of the composed picture take them from a video of our own and are not waited for.
// A connect attempt cannot be interrupted, so the wait has an end: after it the video is held, OBS keeps its old size, and
// it is asked to take the new one when the stop has ended.
constexpr int kProfileWaitS = 5;
void profile_changing_locked()
{
	g_restart_session = false; // a vertical session that is made again would be torn down by the reset
	reap();
	if (!g_session)
		return;
	Session *s = g_session.get();
	s->hold_main(Session::HoldProfile);
	let_go_of_video_locked(); // frames no longer come
	if (s->mode == Mode::Running)
		stop_locked("the profile changes");
	auto done = [s] { return !g_teardown_running || (s->path != Path::Canvas && s->done_with_main()); };
	const auto deadline = Clock::now() + std::chrono::seconds(kProfileWaitS);
	while (!done() && Clock::now() < deadline)
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	if (!done()) {
		g_reset_owed = true;
		if (!done()) { // the end of the stop is still to come: it lets go of the video and asks OBS
			logf(LOG_WARNING, "a server has not answered for %d s: OBS keeps its video settings until the stop has ended",
			     kProfileWaitS);
			std::lock_guard<std::mutex> lk(g_st);
			g_info.stop_note = "A server does not answer. OBS keeps the video size of the profile before until this has ended";
			return;
		}
		g_reset_owed = false;
	}
	s->let_main_go(Session::HoldAll);
	reap();
}

// A NEW profile: OBS sends no PROFILE_CHANGING, and has already tried to reset its video when PROFILE_CHANGED comes. While
// the session used that video, libobs refused. The new profile has no destinations, so the session ends, and OBS is asked
// again after that. True: ask OBS now, but only when g_ctl is free: OBS resets its video on this thread at once, and the
// signal of that (on_video_reset) takes g_ctl.
bool profile_created_locked()
{
	if (!g_session)
		return false;
	g_restart_session = false;
	if (!g_session->video_was_reset)
		g_reset_owed = true; // before the stop: its end looks at it
	stop_locked("a new profile was made");
	if (g_teardown_running) {
		if (g_reset_owed) {
			std::lock_guard<std::mutex> lk(g_st);
			g_info.stop_note = "OBS keeps the video size of the profile before until this has ended";
		}
		return false;
	}
	wait_teardown(); // it says that it has ended just before it looks at g_reset_owed
	return g_reset_owed.exchange(false);
}

bool request_end(const std::string &why, bool restart)
{
	std::unique_lock<std::mutex> lk(g_ctl, std::try_to_lock);
	if (!lk.owns_lock())
		return false;
	if (!g_session || g_session->mode != Mode::Running)
		return true;
	g_session->end_reason = "Nothing is sending any more. Check the destinations below.";
	if (restart) { // the end is followed by a new start (with x264)
		g_restart_needs_stream = picture_config().follow_obs && obs_frontend_streaming_active();
		g_restart_session = true;
	}
	stop_locked(why);
	return true;
}

void on_stream_started_locked()
{
	// either this thread or the end of a running teardown takes the flag, never both and never neither
	g_pending_start = true;
	if (g_teardown_running)
		return;
	if (!g_pending_start.exchange(false))
		return;
	reap();
	if (g_session && g_session->mode == Mode::Running) {
		g_session->main_stream_started(); // its key may be one that a destination already sends into
		g_session->start_normal_dests();
	} else if (!g_session && picture_config().follow_obs)
		start_locked(true);
}

// OBS's own stream ended (a lost server ends it without a "stopping" event, so both events come here).
void on_stream_ended_locked()
{
	if (!g_session || g_session->mode != Mode::Running)
		return;
	if (picture_config().follow_obs)
		stop_locked("OBS's stream stops");
	else
		spawn_teardown(false); // the normal destinations go, the vertical ones stay
}

void on_hotkey(void *, obs_hotkey_id, obs_hotkey_t *, bool pressed)
{
	if (pressed)
		session_toggle();
}

void on_video_reset(void *, calldata_t *)
{
	std::lock_guard<std::mutex> lk(g_ctl);
	if (g_session)
		g_session->video_was_reset = true;
	let_go_of_video_locked();
	if (g_session && g_session->mode == Mode::Running) {
		g_restart_session = false;
		stop_locked("the video settings of OBS changed");
	}
}

void save_hotkey(obs_data_t *save_data, bool saving, void *)
{
	if (g_hotkey == OBS_INVALID_HOTKEY_ID)
		return;
	if (saving) {
		obs_data_array_t *a = obs_hotkey_save(g_hotkey);
		obs_data_set_array(save_data, "ntj_vertical_hotkey", a);
		obs_data_array_release(a);
	} else {
		obs_data_array_t *a = obs_data_get_array(save_data, "ntj_vertical_hotkey");
		obs_hotkey_load(g_hotkey, a);
		obs_data_array_release(a);
	}
}

} // namespace

// ------------------------------------------------------------------ public

void session_init()
{
	g_exiting = false;
	g_hotkey = obs_hotkey_register_frontend("ntj_vertical.toggle", "NTJ Vertical start / stop", on_hotkey, nullptr);
	obs_frontend_add_save_callback(save_hotkey, nullptr);
	signal_handler_connect(obs_get_signal_handler(), "video_reset", on_video_reset, nullptr);
	g_signal_connected = true;
}

void session_shutdown()
{
	if (g_signal_connected)
		signal_handler_disconnect(obs_get_signal_handler(), "video_reset", on_video_reset, nullptr);
	g_signal_connected = false;
	obs_frontend_remove_save_callback(save_hotkey, nullptr);
	if (g_hotkey != OBS_INVALID_HOTKEY_ID)
		obs_hotkey_unregister(g_hotkey);
	g_hotkey = OBS_INVALID_HOTKEY_ID;
	g_exiting = true;
	{
		std::lock_guard<std::mutex> lk(g_ctl);
		stop_sync_locked(true);
	}
	{
		std::vector<std::thread> rs;
		{
			std::lock_guard<std::mutex> lk(g_restart_mx);
			rs.swap(g_restarts);
		}
		for (std::thread &t : rs)
			t.join();
	}
	picture_destroy();
}

void session_start()
{
	std::lock_guard<std::mutex> lk(g_ctl);
	start_locked(false);
}

void session_stop()
{
	std::lock_guard<std::mutex> lk(g_ctl);
	g_restart_session = false;
	stop_locked("asked by the operator");
}

void session_toggle()
{
	std::lock_guard<std::mutex> lk(g_ctl);
	reap();
	if (g_session) {
		g_restart_session = false;
		stop_locked("hotkey");
	} else
		start_locked(false);
}

bool session_active()
{
	std::lock_guard<std::mutex> lk(g_ctl);
	return g_session && g_session->mode != Mode::Idle;
}

void session_settings_changed()
{
	std::lock_guard<std::mutex> lk(g_ctl);
	if (g_session)
		g_session->settings_changed();
}

SessionDoctorView session_doctor_view()
{
	SessionDoctorView v;
	{
		std::lock_guard<std::mutex> lk(g_bad_mx);
		v.bad_encoders = g_bad_encoders;
	}
	{
		std::lock_guard<std::mutex> lk(g_st);
		v.running = g_info.mode == Mode::Running;
		v.vertical = g_info.vertical;
		v.path = g_info.path;
		v.size = g_info.size;
		v.fps = g_info.fps;
		for (int i = 0; i < kMaxDestinations; i++)
			v.dest[i] = g_dest[i].state;
	}
	if (!v.running)
		return v;
	std::unique_lock<std::mutex> c(g_ctl, std::try_to_lock); // a start or a stop holds it: leave the live fields at their defaults
	if (c.owns_lock() && g_session && g_session->mode == Mode::Running)
		g_session->doctor_fill(v);
	return v;
}

std::string session_status_text()
{
	std::lock_guard<std::mutex> lk(g_st);
	return session_text(g_info);
}

std::string session_dest_text(int index)
{
	std::lock_guard<std::mutex> lk(g_st);
	return dest_state_text(g_dest[index]);
}

bool session_panel_state(ntj_panel_state &out)
{
	// never g_ctl: a start holds it while it opens encoders
	PanelFacts f;
	{
		std::unique_lock<std::mutex> lk(g_st, std::try_to_lock);
		if (!lk.owns_lock())
			return false;
		f.session = g_info;
		for (int i = 0; i < kMaxDestinations; i++)
			f.dest[i] = g_dest[i];
		f.stills = g_stills_text;
	}
	if (!picture_try_labels(f.label, f.secrets))
		return false;
	// as session_stills_text: what the running session found, else the check of the chosen files
	if ((f.session.mode != Mode::Running || f.stills.empty()) && !picture_try_stills_check(f.stills))
		return false;
	f.save_failed = picture_save_failed();
	out = panel_state(f);
	return true;
}

std::string session_stills_text()
{
	std::string text;
	{
		std::lock_guard<std::mutex> lk(g_st);
		if (g_info.mode == Mode::Running)
			text = g_stills_text; // what the running session found
	}
	if (text.empty()) // before the start: the check of the chosen files
		text = picture_stills_check();
	return text.empty() ? "Stills: nothing to report" : "Stills: " + text;
}

void session_on_event(enum obs_frontend_event event)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_STREAMING_STARTED: {
		std::lock_guard<std::mutex> lk(g_ctl);
		on_stream_started_locked();
		break;
	}
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED: {
		std::lock_guard<std::mutex> lk(g_ctl);
		g_pending_start = false;
		on_stream_ended_locked();
		break;
	}
	case OBS_FRONTEND_EVENT_PROFILE_CHANGING: {
		std::lock_guard<std::mutex> lk(g_ctl);
		g_profile_announced = true;
		profile_changing_locked();
		break;
	}
	case OBS_FRONTEND_EVENT_PROFILE_LIST_CHANGED: {
		picture_save_again();
		// a new profile, a copy or a rename: OBS makes it, sends this, switches to it and then sends PROFILE_CHANGED only
		std::lock_guard<std::mutex> lk(g_ctl);
		g_profile_announced = false;
		reap(); // a session that has ended does not count any more
		if (g_session)
			g_session->video_was_reset = false;
		break;
	}
	case OBS_FRONTEND_EVENT_PROFILE_CHANGED: {
		bool ask_obs = false;
		{
			std::lock_guard<std::mutex> lk(g_ctl);
			// A copied or renamed profile has our settings file: OBS does not touch its video then, and the session goes on.
			if (!g_profile_announced && !picture_profile_has_file())
				ask_obs = profile_created_locked();
			g_profile_announced = false;
			picture_reload(); // under g_ctl: a session that is just being started again uses the drawing source
			if (g_session && g_session->mode == Mode::Running)
				g_session->use_new_picture(); // the profile was renamed or copied
		}
		if (ask_obs)
			reset_video_task(nullptr);
		break;
	}
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		picture_release_vscene();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
	case OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED:
		picture_refresh_vscene();
		break;
	case OBS_FRONTEND_EVENT_EXIT: {
		g_exiting = true;
		{
			std::lock_guard<std::mutex> lk(g_ctl);
			stop_sync_locked(true);
		}
		// OBS is closing: the settings source must go before libobs frees its data
		picture_destroy();
		break;
	}
	default:
		break;
	}
}

} // namespace ntjv

// Only for the tests. Not exported on Windows.
#ifndef _WIN32
struct NtjVerticalDebug {
	int canvases, encoders, outputs;
	unsigned long long cb_avg_ns, cb_max_ns, compose_avg_ns, dropped, lock_failed, cb_count;
};
extern "C" __attribute__((visibility("default"))) void ntj_vertical_debug(NtjVerticalDebug *out)
{
	out->canvases = ntjv::g_debug_canvases;
	out->encoders = ntjv::g_debug_encoders;
	out->outputs = ntjv::g_debug_outputs;
	out->cb_avg_ns = ntjv::g_debug_cb_avg_ns;
	out->cb_max_ns = ntjv::g_debug_cb_max_ns;
	out->compose_avg_ns = ntjv::g_debug_compose_avg_ns;
	out->dropped = ntjv::g_debug_dropped;
	out->lock_failed = ntjv::g_debug_lock_failed;
	out->cb_count = ntjv::g_debug_cb_count;
}
// Test hooks: what the PC guard sees (see g_test_load), the half-rate mode, an encoder that counts as failed, and the end that is followed by a new start.
extern "C" __attribute__((visibility("default"))) void ntj_vertical_test_shed(int on)
{
	std::lock_guard<std::mutex> c(ntjv::g_ctl);
	if (ntjv::g_session)
		ntjv::g_session->shed = on != 0;
}
extern "C" __attribute__((visibility("default"))) void ntj_vertical_test_lock(int which, int on)
{
	std::mutex &mx = which == 0 ? ntjv::g_ctl : ntjv::g_st;
	if (on)
		mx.lock();
	else
		mx.unlock();
}
extern "C" __attribute__((visibility("default"))) void ntj_vertical_test_load(int state)
{
	ntjv::g_test_load = state;
}
extern "C" __attribute__((visibility("default"))) void ntj_vertical_test_mark_bad(const char *id)
{
	ntjv::mark_encoder_bad(id);
}
extern "C" __attribute__((visibility("default"))) int ntj_vertical_test_restart_session()
{
	return ntjv::request_end("test", true) ? 1 : 0;
}
// When the callback got the picture that a packet with this time (dts, in ns) holds: 0 when not known.
extern "C" __attribute__((visibility("default"))) unsigned long long ntj_vertical_callback_time(unsigned long long dts_ns,
												 unsigned long long frame_ns)
{
	std::unique_lock<std::mutex> c(ntjv::g_ctl, std::try_to_lock); // called on an encoder thread
	if (!c.owns_lock() || !ntjv::g_session)
		return 0;
	return ntjv::g_session->callback_time(dts_ns, frame_ns);
}
#endif
