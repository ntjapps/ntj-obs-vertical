// Logic that needs no libobs, so that the unit tests run without OBS.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "dock/ntj_panel_api.h"

namespace ntjv {

constexpr int kMaxDestinations = 8;

struct Rect {
	int x = 0, y = 0, w = 0, h = 0;
};
struct RectF {
	float x = 0, y = 0, w = 0, h = 0;
};

// For a [V] scene: the matrix that puts the 9:16 strip in the middle of the normal canvas on the whole
// vertical picture, so that the scene is arranged in OBS's normal editor: p' = scale * (p - origin).
struct SceneMatrix {
	float scale = 1, origin_x = 0, origin_y = 0;
};
SceneMatrix scene_matrix(int main_w, int main_h, int out_w, int out_h);

// "Interview" -> "Interview [V]"
std::string vscene_name(const std::string &program);
bool is_vscene_name(const std::string &name);
bool any_vscene(const std::vector<std::string> &scene_names);
// The name of the [V] scene of the program scene, or "" when there is none.
std::string find_vscene(const std::string &program, const std::vector<std::string> &scene_names);

// The picture is composed in memory from the program unless the operator has made [V] scenes.
enum class Path { Compose, Canvas };
inline Path choose_path(bool has_vscenes)
{
	return has_vscenes ? Path::Canvas : Path::Compose;
}

// Number by which the main frame rate is divided so that it comes nearest to what is wanted.
int frame_divisor(double main_fps, double wanted_fps);

struct Size {
	int w = 0, h = 0;
};
// "1080x1920" or "720x1280"; anything else gives 1080x1920.
Size parse_size(const std::string &text);
int default_bitrate_kbps(const Size &size);

// Encoders: the settings value is "auto", "x264", "nvenc", "amf" or "qsv".
// "" for auto. The texture variants take frames from the GPU (canvas path), the others frames in memory
// (compose path).
const char *encoder_id(const std::string &choice, bool texture);
bool is_hardware_id(const std::string &id);
// "x264 (software)", "Intel Quick Sync", "NVIDIA NVENC", "AMD AMF"
std::string encoder_label(const std::string &id);
// Encoders to try, in this order. `available` are the ids that OBS has registered.
std::vector<std::string> encoder_candidates(const std::string &choice, bool texture,
					    const std::vector<std::string> &available);

struct Setting {
	enum Type { Int, Str, Bool } type = Int;
	std::string key;
	long long i = 0;
	std::string s;
	bool b = false;
};
using Settings = std::vector<Setting>;
struct EncoderParams {
	int bitrate_kbps = 6000;
	int keyint_sec = 2;
	std::string x264_preset = "superfast";
	int x264_threads = 1; // 1: x264 encodes on the calling (lowered) thread, no pool of normal-priority workers
};
Settings encoder_settings(const std::string &id, const EncoderParams &p);
const Setting *find_setting(const Settings &s, const std::string &key);

// Destinations
std::string check_server(const std::string &server); // "" when it is fine, else a short reason
std::string check_key(const std::string &key);
// Pasted text often has a space or a line end at its ends.
std::string trim(const std::string &text);
enum class DestType { Other, YouTube, Instagram };
DestType parse_dest_type(const std::string &text); // "youtube", "instagram", else Other
const char *youtube_server();                      // the RTMPS server that OBS's own list has for YouTube
// "" when the destination can start. YouTube needs only the key: its server is fixed.
std::string check_destination(DestType type, const std::string &server, const std::string &key);
// The same stream key, whatever follows a '?' and whatever is around it. Empty keys are never the same.
bool same_stream_key(const std::string &a, const std::string &b);
// scheme://host:port/path without user name, password and query
std::string safe_server(const std::string &server);
// Replaces every secret in the text. Used for everything that is shown or logged.
std::string redact(std::string text, const std::vector<std::string> &secrets);

enum class DestState { Off, Waiting, Connecting, Live, Reconnecting, Retrying, Failed, Stopping, Stopped };
struct DestInfo {
	DestState state = DestState::Off;
	int attempt = 0;
	std::string error;
	std::string codec; // of the encoder that the output has, as OBS names it
};
std::string dest_state_text(const DestInfo &d);

enum class Mode { Idle, Starting, Running, Stopping };
struct SessionInfo {
	Mode mode = Mode::Idle;
	std::string notice; // something the operator should know while it runs (a changed setting, a PC that is too slow)
	bool vertical = false;
	Path path = Path::Canvas;
	std::string encoder; // human name of the encoder in use
	Size size;
	double fps = 0;
	std::string error;
	std::string stop_note; // shown while it stops: why that takes long, and what waits for it
};
std::string session_text(const SessionInfo &s);

// What is never shown of one destination: the key, the server address and its host name.
void add_secrets(std::vector<std::string> &secrets, const std::string &server, const std::string &key);

// What the side panel needs to know of one destination from the settings. No server and no key.
struct DestLabel {
	bool enabled = false;
	bool vertical = true;
	DestType type = DestType::Other;
	std::string name;
};
struct PanelFacts {
	SessionInfo session;
	DestInfo dest[kMaxDestinations];
	DestLabel label[kMaxDestinations];
	std::string stills;       // "" when there is nothing to report
	bool save_failed = false; // the settings cannot be written
	std::vector<std::string> secrets; // keys, server addresses and host names: taken out of every text
};
// What the side panel shows.
ntj_panel_state panel_state(const PanelFacts &facts);

// Watches OBS's own stream for the bit rate that OBS's dynamic bit rate lowers (it then drops no frames). Fed once
// per second with the bytes sent so far. A rate under 70 % of the highest one seen over 5 s counts as low.
// The highest rate is capped by set_limit: after a stall OBS sends its backlog in a burst, and the average of that
// burst must not become the rate that a healthy stream is compared with.
class RateWatch {
public:
	bool feed(uint64_t total_bytes);
	void reset(); // also forgets the limit
	// The most that the stream can normally send per second (the bit rates of its encoders plus some room). 0: none.
	void set_limit(double bytes_per_second) { limit_ = bytes_per_second; }

private:
	static constexpr int kWindow = 5;
	uint64_t samples_[kWindow + 1] = {};
	int count_ = 0;
	double peak_ = 0;
	double limit_ = 0;
};

// How many answers "refused" (INVALID_STREAM) in a row, with no live picture and no other answer between, a
// destination that was live may get before it is given up. Any other answer or a live picture starts the count again.
constexpr int kMaxRefusals = 3;
int next_refusals(int refusals, bool refused);
// Whether a retry that is due must be given up. `tries` counts every try since the line broke (or since the start).
bool retries_exhausted(bool encoder_retry, bool was_live, bool instagram, bool last_refused, int tries, int refusals);

// A destination that was live and lost its line: libobs is reconnecting, or it waits for the next try of the
// plugin, or that try is connecting. Nothing is sent then, so it is not competition for the upload.
bool lost_line(bool was_live, bool reconnecting, bool connecting, bool ended_waiting_retry, bool encoder_retry);

// For how long one destination that lost its line holds back the protection of OBS's own upload. The line of the PC may
// be the reason, so nothing is counted against the upload at first. A destination that stays away is gone for good (its
// live was ended, its server is down) and says nothing about the upload any more: after `kLostSeconds` without a line it
// is ignored, until it has been live again for `kSteadySeconds` in a row (a server that accepts and then drops does not
// start the time again). Fed once per second.
class LostLineWatch {
public:
	static constexpr int kLostSeconds = 180;
	static constexpr int kSteadySeconds = 60;
	// lost: see lost_line. live: pictures go out. main_lost: OBS's own stream has no line either, so it is the line of
	// the PC and this time does not count. True: this destination still counts as line trouble.
	bool feed(bool lost, bool live, bool main_lost);
	void reset() { lost_ = steady_ = 0; }

private:
	int lost_ = 0, steady_ = 0;
};

// Tells one failure of the shared encoder from the next. Every destination reports the same failure from its own thread,
// some of them seconds later than the others (a slow line closes slowly). A report opens a new episode only when it comes
// from a destination whose own output was started after the last episode.
class EncoderEpisodes {
public:
	void started(int dest) { fresh_ |= 1u << dest; }
	// The destinations that reported an encoder error since the last call, as bits. True: this is a new episode.
	bool failed(uint32_t dests);

private:
	uint32_t fresh_ = 0;
};

// The half-rate mode: back to the full rate after `kCalmSeconds` without any pressure, at most `kMaxReturns` times
// per session. Fed once per second.
class ShedRecovery {
public:
	static constexpr int kCalmSeconds = 120;
	static constexpr int kMaxReturns = 2;
	// pressure: the PC was too slow in this second. True: leave the half-rate mode now.
	bool feed(bool pressure);
	void entered() { calm_ = 0; }
	// Whether the half-rate mode that runs now can still end by itself in this session.
	bool return_left() const { return returns_ < kMaxReturns; }

private:
	int calm_ = 0, returns_ = 0;
};

// What the window says in the half-rate mode. fps: the full rate.
std::string half_rate_text(double fps, bool return_left);

// The half-rate mode owes pictures that it left out. A debt older than a few picture times (the encoder stopped in
// between) must not be paid: its time would stamp the first picture of the next start far too early.
bool shed_debt_stale(uint64_t now_ts, uint64_t debt_ts, uint64_t frame_ns);

// Watches the pictures that OBS's main video output had to skip because its encoders were too slow. Fed once per
// second with the totals. A second counts as pressure when more than 5 % of its pictures were skipped and that is
// well above what the output skipped before the vertical picture started (the baseline).
class SkipWatch {
public:
	void set_baseline(uint64_t total, uint64_t skipped);
	bool feed(uint64_t total, uint64_t skipped);
	void reset();

private:
	double baseline_ = 0;
	uint64_t last_total_ = 0, last_skipped_ = 0;
	bool have_last_ = false;
};

} // namespace ntjv
