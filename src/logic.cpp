#include "logic.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "dock/panel_text.hpp"

namespace ntjv {

static_assert(kMaxDestinations == NTJ_PANEL_ROWS, "one row of the side panel for each destination");

SceneMatrix scene_matrix(int main_w, int main_h, int out_w, int out_h)
{
	SceneMatrix m;
	if (main_w <= 0 || main_h <= 0 || out_w <= 0 || out_h <= 0)
		return m;
	double strip_h = main_h;
	double strip_w = strip_h * out_w / out_h;
	m.scale = (float)(out_h / strip_h);
	m.origin_x = (float)((main_w - strip_w) / 2.0);
	m.origin_y = 0;
	return m;
}

static const char kSuffix[] = " [V]";

std::string vscene_name(const std::string &program)
{
	return program + kSuffix;
}

bool is_vscene_name(const std::string &name)
{
	const size_t n = sizeof(kSuffix) - 1;
	return name.size() > n && name.compare(name.size() - n, n, kSuffix) == 0;
}

bool any_vscene(const std::vector<std::string> &names)
{
	return std::any_of(names.begin(), names.end(), is_vscene_name);
}

std::string find_vscene(const std::string &program, const std::vector<std::string> &names)
{
	if (program.empty() || is_vscene_name(program))
		return "";
	std::string want = vscene_name(program);
	return std::find(names.begin(), names.end(), want) != names.end() ? want : "";
}

int frame_divisor(double main_fps, double wanted_fps)
{
	if (main_fps <= 0 || wanted_fps <= 0)
		return 1;
	int d = (int)std::lround(main_fps / wanted_fps);
	return d < 1 ? 1 : d;
}

Size parse_size(const std::string &text)
{
	if (text == "720x1280")
		return {720, 1280};
	return {1080, 1920};
}

int default_bitrate_kbps(const Size &size)
{
	return size.h >= 1920 ? 6000 : 3500;
}

const char *encoder_id(const std::string &choice, bool texture)
{
	if (choice == "x264")
		return "obs_x264";
	// No NVENC for frames in memory: its "_soft" id crashes OBS when the video is not one of OBS's own mixes.
	if (choice == "nvenc")
		return texture ? "obs_nvenc_h264_tex" : "";
	if (choice == "amf")
		return texture ? "h264_texture_amf" : "h264_fallback_amf";
	if (choice == "qsv")
		return texture ? "obs_qsv11_v2" : "obs_qsv11_soft_v2";
	return "";
}

bool is_hardware_id(const std::string &id)
{
	return id != "obs_x264" && !id.empty();
}

std::string encoder_label(const std::string &id)
{
	if (id == "obs_x264")
		return "x264 (software)";
	if (id == "obs_qsv11_v2" || id == "obs_qsv11_soft_v2")
		return "Intel Quick Sync";
	if (id == "obs_nvenc_h264_tex" || id == "obs_nvenc_h264_soft")
		return "NVIDIA NVENC";
	if (id == "h264_texture_amf" || id == "h264_fallback_amf")
		return "AMD AMF";
	return id;
}

std::vector<std::string> encoder_candidates(const std::string &choice, bool texture,
					    const std::vector<std::string> &available)
{
	std::vector<std::string> out;
	if (choice == "nvenc" && !texture)
		return out; // the caller says why
	std::string id = encoder_id(choice, texture);
	if (!id.empty()) {
		out.push_back(id);
		return out;
	}
	// the video encoder that is built into the processor first, then the ones of graphics cards
	for (const char *name : {"qsv", "nvenc", "amf"}) {
		if (std::string(name) == "nvenc" && !texture)
			continue;
		std::string want = encoder_id(name, texture);
		if (std::find(available.begin(), available.end(), want) != available.end())
			out.push_back(want);
	}
	out.push_back("obs_x264");
	return out;
}

static void add_i(Settings &s, const char *k, long long v)
{
	Setting x;
	x.type = Setting::Int;
	x.key = k;
	x.i = v;
	s.push_back(x);
}
static void add_s(Settings &s, const char *k, const std::string &v)
{
	Setting x;
	x.type = Setting::Str;
	x.key = k;
	x.s = v;
	s.push_back(x);
}
static void add_b(Settings &s, const char *k, bool v)
{
	Setting x;
	x.type = Setting::Bool;
	x.key = k;
	x.b = v;
	s.push_back(x);
}

Settings encoder_settings(const std::string &id, const EncoderParams &p)
{
	Settings s;
	add_s(s, "rate_control", "CBR");
	add_i(s, "bitrate", p.bitrate_kbps);
	add_i(s, "keyint_sec", p.keyint_sec);
	if (id == "obs_x264") {
		add_s(s, "preset", p.x264_preset);
		add_s(s, "profile", "high");
		add_i(s, "bf", 0); // the preset allows B-frames; they only add delay
		// no frame threads that hold pictures back, no look-ahead: measured 10 ms instead of 75 ms from the
		// callback to the packet, at the same processor time
		add_s(s, "tune", "zerolatency");
		add_s(s, "x264opts", "threads=" + std::to_string(p.x264_threads < 1 ? 1 : p.x264_threads));
	} else if (id == "obs_nvenc_h264_tex" || id == "obs_nvenc_h264_soft") {
		// OBS's own defaults are P5, two passes, look-ahead and adaptive quantization; this is the cheapest.
		add_s(s, "preset", "p2");
		add_s(s, "tune", "ll");
		add_s(s, "multipass", "disabled");
		add_b(s, "lookahead", false);
		add_b(s, "adaptive_quantization", false);
		add_i(s, "bf", 0);
		add_s(s, "profile", "high");
	} else if (id == "h264_texture_amf" || id == "h264_fallback_amf") {
		add_s(s, "preset", "speed");
		add_s(s, "profile", "high");
		add_i(s, "bf", 0);
		add_b(s, "pre_analysis", false);
	} else if (id == "obs_qsv11_v2" || id == "obs_qsv11_soft_v2") {
		add_s(s, "target_usage", "TU7");
		add_s(s, "profile", "high");
		add_i(s, "bframes", 0);
		add_i(s, "bf", 0);
		add_i(s, "max_bitrate", p.bitrate_kbps);
		add_s(s, "latency", "ultra-low"); // "low" means 4 pictures in flight and a look-ahead of 30
	}
	return s;
}

const Setting *find_setting(const Settings &s, const std::string &key)
{
	for (const Setting &x : s) {
		if (x.key == key)
			return &x;
	}
	return nullptr;
}

static bool has_bad_char(const std::string &t)
{
	for (unsigned char c : t) {
		if (c <= 0x20 || c == 0x7f)
			return true;
	}
	return false;
}

std::string check_server(const std::string &server)
{
	if (server.empty())
		return "The server is empty";
	if (server.size() > 1024)
		return "The server address is too long";
	if (has_bad_char(server))
		return "The server address has a space or a control character";
	size_t scheme;
	if (server.compare(0, 7, "rtmp://") == 0)
		scheme = 7;
	else if (server.compare(0, 8, "rtmps://") == 0)
		scheme = 8;
	else
		return "The server must start with rtmp:// or rtmps://";
	if (server.find('#') != std::string::npos)
		return "The server address has a # part: put the key into the key field";
	// no server of OBS's own list has one; OBS would write a user name, a password or a key in the address to its log
	if (server.find('@') != std::string::npos)
		return "The server address has an @ (a user name, a password or a key): put the key into the key field";
	size_t end = server.find_first_of("/?#", scheme);
	std::string authority = server.substr(scheme, end == std::string::npos ? std::string::npos : end - scheme);
	std::string host = authority;
	if (!host.empty() && host[0] == '[') { // IPv6 literal
		size_t close = host.find(']');
		if (close == std::string::npos)
			return "The server address is not valid";
		std::string rest = host.substr(close + 1);
		host = host.substr(1, close - 1);
		if (!rest.empty() && rest[0] != ':')
			return "The server address is not valid";
		if (!rest.empty())
			authority = rest.substr(1);
		else
			authority.clear();
	} else {
		size_t colon = host.rfind(':');
		if (colon != std::string::npos) {
			authority = host.substr(colon + 1);
			host = host.substr(0, colon);
		} else {
			authority.clear();
		}
	}
	if (host.empty())
		return "The server has no host name";
	for (unsigned char c : host) {
		if (!(std::isalnum(c) || c == '.' || c == '-' || c == '_' || c == ':'))
			return "The host name has a character that is not allowed";
	}
	if (!authority.empty()) {
		if (authority.size() > 5 || !std::all_of(authority.begin(), authority.end(), ::isdigit))
			return "The port is not a number";
		int port = std::atoi(authority.c_str());
		if (port < 1 || port > 65535)
			return "The port must be between 1 and 65535";
	}
	return "";
}

std::string check_key(const std::string &key)
{
	if (key.size() > 512)
		return "The key is too long";
	if (has_bad_char(key))
		return "The key has a space or a control character";
	if (key.find("://") != std::string::npos)
		return "This is an address: enter only the stream key";
	return "";
}

std::string trim(const std::string &t)
{
	size_t a = 0, b = t.size();
	while (a < b && (t[a] == ' ' || t[a] == '\t' || t[a] == '\r' || t[a] == '\n'))
		a++;
	while (b > a && (t[b - 1] == ' ' || t[b - 1] == '\t' || t[b - 1] == '\r' || t[b - 1] == '\n'))
		b--;
	return t.substr(a, b - a);
}

DestType parse_dest_type(const std::string &t)
{
	if (t == "youtube")
		return DestType::YouTube;
	if (t == "instagram")
		return DestType::Instagram;
	return DestType::Other;
}

const char *youtube_server()
{
	return "rtmps://a.rtmps.youtube.com:443/live2";
}

// Instagram's address is known: scheme, host and port, at most "/rtmp/". A key or a query behind it is a paste mistake
// (OBS writes the whole server address to its log).
static std::string check_instagram_server(const std::string &server)
{
	if (server.find('?') != std::string::npos)
		return "The server address has a ? part: put the key into the key field";
	const size_t scheme = server.find("://") + 3;
	const size_t slash = server.find('/', scheme);
	if (slash == std::string::npos)
		return "";
	size_t end = server.size();
	while (end > slash && server[end - 1] == '/')
		end--;
	std::string path = server.substr(slash + 1, end - slash - 1);
	if (path.find('/') != std::string::npos)
		return "The server address has more than the server: put the key into the key field";
	return "";
}

std::string check_destination(DestType type, const std::string &server, const std::string &key)
{
	std::string e = type == DestType::YouTube ? "" : check_server(server);
	if (e.empty() && type == DestType::Instagram)
		e = check_instagram_server(server);
	if (e.empty())
		e = check_key(key);
	if (e.empty() && key.empty())
		e = "The stream key is empty";
	if (e.empty() && key.size() >= 4 && server.find(key) != std::string::npos)
		e = "The server address contains the key: put the key into the key field";
	return e;
}

bool same_stream_key(const std::string &a, const std::string &b)
{
	auto core = [](const std::string &k) {
		std::string t = trim(k);
		const size_t q = t.find('?');
		if (q != std::string::npos)
			t.resize(q);
		return t;
	};
	const std::string x = core(a), y = core(b);
	return !x.empty() && x == y;
}

std::string safe_server(const std::string &server)
{
	std::string s = server;
	size_t cut = s.find_first_of("?#");
	if (cut != std::string::npos)
		s.resize(cut);
	size_t scheme = s.find("://");
	if (scheme != std::string::npos) {
		size_t start = scheme + 3;
		size_t slash = s.find('/', start);
		size_t at = s.find('@', start);
		if (at != std::string::npos && (slash == std::string::npos || at < slash))
			s.erase(start, at + 1 - start);
	}
	return s;
}

std::string redact(std::string text, const std::vector<std::string> &secrets)
{
	for (const std::string &secret : secrets) {
		if (secret.size() < 3) // shorter ones would wreck ordinary words
			continue;
		size_t pos = 0;
		while ((pos = text.find(secret, pos)) != std::string::npos) {
			text.replace(pos, secret.size(), "***");
			pos += 3;
		}
	}
	return text;
}

void add_secrets(std::vector<std::string> &secrets, const std::string &server, const std::string &key)
{
	if (!key.empty())
		secrets.push_back(key);
	if (server.empty())
		return;
	secrets.push_back(server); // before the host name, which is a part of it
	const size_t scheme = server.find("://");
	std::string host = scheme == std::string::npos ? server : server.substr(scheme + 3);
	host = host.substr(0, host.find_first_of("/?#"));
	const size_t at = host.rfind('@');
	if (at != std::string::npos)
		host.erase(0, at + 1);
	if (!host.empty() && host[0] == '[') // IPv6
		host = host.substr(1, host.find(']') == std::string::npos ? std::string::npos : host.find(']') - 1);
	else
		host = host.substr(0, host.find(':'));
	// a name without a dot is an ordinary word ("live"), and taking it out everywhere would spoil the texts
	if (host.find_first_of(".:") != std::string::npos)
		secrets.push_back(host);
}

std::string dest_state_text(const DestInfo &d)
{
	switch (d.state) {
	case DestState::Off:
		return "Off";
	case DestState::Waiting:
		return "Waits for OBS's stream";
	case DestState::Connecting:
		return "Connecting";
	case DestState::Live:
		return "Live";
	case DestState::Reconnecting:
		return d.attempt > 0 ? "Connection lost, trying again (try " + std::to_string(d.attempt) + ")"
				     : "Connection lost, trying again";
	case DestState::Retrying:
		return "Could not connect, trying again" + (d.error.empty() ? std::string() : " (" + d.error + ")");
	case DestState::Failed:
		return d.error.empty() ? "Failed" : "Failed: " + d.error;
	case DestState::Stopping:
		return "Stopping";
	case DestState::Stopped:
		return d.error.empty() ? "Stopped" : "Stopped: " + d.error;
	}
	return "";
}

std::string session_text(const SessionInfo &s)
{
	char buf[64];
	switch (s.mode) {
	case Mode::Idle:
		return s.error.empty() ? "Not sending. Nothing is running." : s.error;
	case Mode::Starting:
		return "Starting";
	case Mode::Stopping:
		return s.stop_note.empty() ? "Stopping" : "Stopping. " + s.stop_note;
	case Mode::Running:
		break;
	}
	auto with_notice = [&](std::string t) { return s.notice.empty() ? t : t + ". " + s.notice; };
	if (!s.vertical)
		return with_notice("Running: only destinations of the normal picture");
	std::snprintf(buf, sizeof(buf), "%dx%d, %.4g fps", s.size.w, s.size.h, s.fps);
	std::string t = std::string("Running: ") + buf + ", " + s.encoder + ", ";
	if (s.path == Path::Compose)
		t += "picture composed from the program";
	else
		t += "own canvas ([V] scene)";
	return with_notice(t);
}

ntj_panel_state panel_state(const PanelFacts &f)
{
	using ntj::dock::put;
	const SessionInfo &s = f.session;
	const bool running = s.mode == Mode::Running;
	auto shown = [&](const std::string &text) { return ntj::dock::hide_private(redact(text, f.secrets)); };

	ntj_panel_state out = {};
	out.size = sizeof(out);
	out.can_start = s.mode == Mode::Idle;
	out.can_stop = running || s.mode == Mode::Starting;

	int live = 0, connecting = 0, waiting = 0, stopping = 0, reconnecting = 0, warn = 0, bad = 0;
	for (int i = 0; i < kMaxDestinations; i++) {
		const DestLabel &label = f.label[i];
		const DestInfo &d = f.dest[i];
		if (!label.enabled && (s.mode == Mode::Idle || d.state == DestState::Off))
			continue;
		ntj_panel_row &row = out.rows[out.row_count++];
		std::string name = label.name;
		if (name.empty())
			name = label.type == DestType::YouTube     ? "YouTube"
			       : label.type == DestType::Instagram ? "Instagram"
								   : "Destination " + std::to_string(i + 1);
		const char *state = "";
		std::string detail = label.vertical ? "Vertical picture" : "Normal picture";
		row.level = NTJ_NEUTRAL;
		switch (d.state) {
		case DestState::Off:
			state = s.mode == Mode::Idle ? "Ready" : "Off";
			break;
		case DestState::Waiting:
			state = "Waits for OBS's stream";
			row.level = NTJ_BUSY;
			waiting++;
			break;
		case DestState::Connecting:
			state = "Connecting";
			row.level = NTJ_BUSY;
			connecting++;
			break;
		case DestState::Live:
			state = "Live";
			row.level = NTJ_GOOD;
			live++;
			break;
		case DestState::Reconnecting:
			state = "Reconnecting";
			row.level = NTJ_WARN;
			reconnecting++;
			detail = "Connection lost, trying again";
			if (d.attempt > 0)
				detail += " (try " + std::to_string(d.attempt) + ")";
			break;
		case DestState::Retrying:
			state = "Trying again";
			row.level = NTJ_WARN;
			warn++;
			detail = d.error.empty() ? "Could not connect" : d.error;
			break;
		case DestState::Failed:
			state = "Failed";
			row.level = NTJ_BAD;
			bad++;
			detail = d.error;
			break;
		case DestState::Stopping:
			state = "Stopping";
			row.level = NTJ_BUSY;
			stopping++;
			break;
		case DestState::Stopped:
			state = "Stopped";
			if (!d.error.empty()) { // it did not end because the operator wanted it
				row.level = NTJ_WARN;
				warn++;
				detail = d.error;
			}
			break;
		}
		if (d.state == DestState::Live) // only what is really being sent
			out.codecs[out.row_count - 1] = ntj::dock::codec_label(d.codec);
		put(row.name, shown(name));
		put(row.state, state);
		put(row.detail, shown(detail));
	}

	std::string headline = "Not sending", summary, warning;
	int level = NTJ_NEUTRAL;
	switch (s.mode) {
	case Mode::Idle:
		warning = s.error;
		if (!warning.empty())
			level = NTJ_BAD;
		break;
	case Mode::Starting:
		headline = "Starting";
		level = NTJ_BUSY;
		break;
	case Mode::Stopping:
		headline = "Stopping";
		level = NTJ_BUSY;
		warning = s.stop_note;
		break;
	case Mode::Running: {
		warning = s.notice;
		const bool trouble = reconnecting || warn || bad || !s.notice.empty();
		if (!out.row_count || bad == (int)out.row_count) {
			level = out.row_count ? NTJ_BAD : NTJ_WARN;
		} else if (live) { // "LIVE" only when somebody gets a picture
			headline = "LIVE";
			level = trouble ? NTJ_WARN : NTJ_GOOD;
		} else if (trouble) {
			headline = reconnecting ? "Reconnecting" : "Not live";
			level = NTJ_WARN;
		} else {
			// Without any of these, OBS's own stream ended and the normal destinations ended with it.
			const bool busy = connecting || waiting || stopping;
			headline = connecting ? "Connecting" : waiting ? "Waiting" : stopping ? "Stopping" : "Not sending";
			level = busy ? NTJ_BUSY : NTJ_NEUTRAL;
		}
		if (s.vertical) {
			char buf[64];
			std::snprintf(buf, sizeof(buf), "%dx%d, %.4g fps, ", s.size.w, s.size.h, s.fps);
			summary = buf + s.encoder;
		} else {
			summary = "Only destinations of the normal picture";
		}
		break;
	}
	}
	if (f.save_failed) {
		warning = "The settings cannot be saved (is the disk full?)" + (warning.empty() ? warning : ". " + warning);
		if (level != NTJ_BAD)
			level = NTJ_WARN;
	}
	out.level = level;
	put(out.headline, headline);
	put(out.summary, shown(summary));
	put(out.warning, shown(warning));
	put(out.note, shown(f.stills.empty() ? "Stills: nothing to report" : "Stills: " + f.stills));
	return out;
}

void RateWatch::reset()
{
	count_ = 0;
	peak_ = 0;
	limit_ = 0;
}

int next_refusals(int refusals, bool refused)
{
	return refused ? refusals + 1 : 0;
}

bool retries_exhausted(bool encoder_retry, bool was_live, bool instagram, bool last_refused, int tries, int refusals)
{
	if (encoder_retry)
		return tries >= 3;
	if (was_live) // a lost line is tried for as long as the session runs; only repeated refusals end it
		return last_refused && refusals >= kMaxRefusals;
	return tries >= (instagram ? 2 : 8);
}

bool lost_line(bool was_live, bool reconnecting, bool connecting, bool ended_waiting_retry, bool encoder_retry)
{
	if (reconnecting)
		return true;
	return was_live && !encoder_retry && (connecting || ended_waiting_retry);
}

bool LostLineWatch::feed(bool lost, bool live, bool main_lost)
{
	if (lost) {
		steady_ = 0;
		if (!main_lost && lost_ <= kLostSeconds)
			lost_++;
		return lost_ <= kLostSeconds;
	}
	steady_ = live ? steady_ + 1 : 0;
	if (steady_ >= kSteadySeconds)
		reset();
	return false;
}

bool EncoderEpisodes::failed(uint32_t dests)
{
	if (!(dests & fresh_))
		return false;
	fresh_ = 0;
	return true;
}

std::string half_rate_text(double fps, bool return_left)
{
	char buf[160];
	std::snprintf(buf, sizeof(buf),
		      "The PC is too slow: the vertical picture was cut to half its rate (%.3g pictures per second). ", fps / 2);
	return std::string(buf) + (return_left ? "It goes back to the full rate after two calm minutes"
					       : "It stays at half rate until you press Stop, then Start");
}

bool ShedRecovery::feed(bool pressure)
{
	if (pressure) {
		calm_ = 0;
		return false;
	}
	if (returns_ >= kMaxReturns || ++calm_ < kCalmSeconds)
		return false;
	calm_ = 0;
	returns_++;
	return true;
}

bool shed_debt_stale(uint64_t now_ts, uint64_t debt_ts, uint64_t frame_ns)
{
	return now_ts < debt_ts || now_ts - debt_ts > 4 * frame_ns;
}

bool RateWatch::feed(uint64_t total_bytes)
{
	if (count_ < kWindow + 1) {
		samples_[count_++] = total_bytes;
	} else {
		for (int i = 0; i < kWindow; i++)
			samples_[i] = samples_[i + 1];
		samples_[kWindow] = total_bytes;
	}
	if (count_ < kWindow + 1 || samples_[kWindow] < samples_[0])
		return false;
	const double rate = (double)(samples_[kWindow] - samples_[0]) / kWindow;
	const double capped = limit_ > 0 ? std::min(rate, limit_) : rate;
	if (capped > peak_)
		peak_ = capped;
	return peak_ > 0 && rate < peak_ * 0.7;
}

void SkipWatch::reset()
{
	have_last_ = false;
}

void SkipWatch::set_baseline(uint64_t total, uint64_t skipped)
{
	baseline_ = total > 600 ? (double)skipped / (double)total : 0;
}

bool SkipWatch::feed(uint64_t total, uint64_t skipped)
{
	const bool had = have_last_;
	const uint64_t pt = last_total_, ps = last_skipped_;
	last_total_ = total;
	last_skipped_ = skipped;
	have_last_ = true;
	if (!had || total <= pt || skipped < ps)
		return false;
	const double ratio = (double)(skipped - ps) / (double)(total - pt);
	return ratio > 0.05 && ratio > baseline_ * 3;
}

} // namespace ntjv
