#include "doctor_section.hpp"

#include <algorithm>
#include <cmath>

#include "doctor/text.hpp"

namespace ntjv {

namespace {

namespace nd = ntj::doctor;

constexpr int kMainAudioDefaultKbps = 160;

struct Plan {
	bool vertical = false; // an encoder and a composing/canvas exist, or would
	Path path = Path::Compose;
	Size size;
	double fps = 30;       // pictures per second, with the half rate when it is on
	double main_fps = 60;
	std::string encoder_id; // "" when none can be chosen (NVENC by hand without [V] scenes)
	bool hand_chosen = false;
	bool chosen_missing = false; // chosen by hand, but this OBS does not have it
	bool active = false;
};

nd::Encoder encoder_of(const std::string &id)
{
	if (id == "obs_x264")
		return nd::Encoder::X264;
	if (id == "obs_qsv11_v2" || id == "obs_qsv11_soft_v2")
		return nd::Encoder::QuickSync;
	if (id == "obs_nvenc_h264_tex" || id == "obs_nvenc_h264_soft")
		return nd::Encoder::Nvenc;
	if (id == "h264_texture_amf" || id == "h264_fallback_amf")
		return nd::Encoder::Amf;
	return nd::Encoder::None;
}

std::string str_of(const Settings &s, const char *key)
{
	const Setting *x = find_setting(s, key);
	return x && x->type == Setting::Str ? x->s : "";
}

int int_of(const Settings &s, const char *key, int fallback)
{
	const Setting *x = find_setting(s, key);
	return x && x->type == Setting::Int ? (int)x->i : fallback;
}

std::string plural(size_t n, const char *one, const char *many)
{
	return std::to_string(n) + " " + (n == 1 ? one : many);
}

std::string quoted(const std::string &name)
{
	return "'" + nd::clean_text(name, 40) + "'";
}

// 'A', 'B', 'C' and 2 more
std::string join_names(const std::vector<std::string> &names, size_t shown = 4)
{
	std::string t;
	for (size_t i = 0; i < names.size() && i < shown; i++)
		t += (i ? ", " : "") + quoted(names[i]);
	if (names.size() > shown)
		t += " and " + std::to_string(names.size() - shown) + " more";
	return t;
}

std::string fit(const std::string &text, size_t max)
{
	return nd::clean_text(text, max);
}

// What the vertical picture is, or would be: the running session's own numbers when it runs, else the settings.
Plan make_plan(const DoctorInput &in, size_t vertical_dests)
{
	Plan p;
	const SessionDoctorView &v = in.live;
	p.main_fps = in.main_fps_den ? (double)in.main_fps_num / in.main_fps_den : 60.0;
	p.hand_chosen = in.encoder != "auto";
	if (v.running && v.vertical) {
		p.vertical = true;
		p.active = true;
		p.path = v.path;
		p.size = v.size.w > 0 && v.size.h > 0 ? v.size : parse_size(in.size);
		p.fps = v.fps > 0 ? v.fps : 30;
		p.encoder_id = v.encoder_id;
		if (p.encoder_id.empty()) { // the session did not say: what the settings give
			const std::vector<std::string> c = encoder_candidates(in.encoder, p.path == Path::Canvas, in.registered);
			p.encoder_id = c.empty() ? "" : c.front();
		}
	} else {
		p.vertical = vertical_dests > 0;
		p.path = choose_path(in.use_vscenes);
		p.size = parse_size(in.size);
		const int divisor = frame_divisor(p.main_fps, in.fps == "60" ? 60 : 30);
		p.fps = p.main_fps / divisor;
		std::vector<std::string> c = encoder_candidates(in.encoder, p.path == Path::Canvas, in.registered);
		if (!p.hand_chosen) { // an encoder that failed twice earlier in this run of OBS is not tried again
			std::vector<std::string> keep;
			for (const std::string &id : c)
				if (std::find(v.bad_encoders.begin(), v.bad_encoders.end(), id) == v.bad_encoders.end())
					keep.push_back(id);
			if (!keep.empty())
				c = keep;
		}
		p.encoder_id = c.empty() ? "" : c.front();
	}
	if (p.hand_chosen && !p.encoder_id.empty() && p.encoder_id != "obs_x264")
		p.chosen_missing = std::find(in.registered.begin(), in.registered.end(), p.encoder_id) == in.registered.end();
	if (v.half_rate && p.active)
		p.fps /= 2;
	return p;
}

nd::Workload encode_workload(const DoctorInput &in, const Plan &p)
{
	nd::Workload w;
	w.kind = nd::Kind::Encode;
	w.label = fit("Vertical encoder " + std::to_string(p.size.w) + "x" + std::to_string(p.size.h), nd::kMaxLabel);
	w.count = 1; // one encoder, whatever the number of destinations
	w.width = p.size.w;
	w.height = p.size.h;
	w.fps = p.fps;
	w.active = p.active;
	EncoderParams params;
	params.bitrate_kbps = in.bitrate > 0 ? in.bitrate : default_bitrate_kbps(p.size);
	params.x264_preset = in.x264_preset;
	params.x264_threads = in.x264_threads;
	const Settings s = encoder_settings(p.encoder_id, params);
	w.encoder = encoder_of(p.encoder_id);
	w.bitrate_kbps = params.bitrate_kbps;
	w.rate_control = "cbr";
	w.bframes = int_of(s, "bf", 0);
	w.profile = str_of(s, "profile");
	if (w.encoder == nd::Encoder::X264) {
		w.preset = in.x264_preset;
		w.threads = params.x264_threads < 1 ? 1 : params.x264_threads;
	} else {
		w.preset = str_of(s, w.encoder == nd::Encoder::QuickSync ? "target_usage" : "preset");
	}
	// "Automatic" goes on to the next encoder and ends with x264; an encoder chosen by hand is the only one tried.
	if (p.hand_chosen && w.encoder != nd::Encoder::X264) {
		w.no_fallback = true;
	} else {
		w.fallback_encoder = nd::Encoder::X264;
		w.fallback_preset = in.x264_preset;
	}
	return w;
}

std::string kbps_text(double kbps)
{
	return nd::fmt_rate(kbps);
}

bool sending_state(DestState s)
{
	return s != DestState::Off && s != DestState::Failed && s != DestState::Stopped;
}

} // namespace

nd::Section build_doctor_section(const DoctorInput &in)
{
	nd::Section s;
	s.plugin = "vertical";
	s.plugin_version = in.plugin_version;
	s.contract = nd::kContract;

	const SessionDoctorView &v = in.live;
	const bool running = v.running;

	// the destinations that count: switched on and complete. A running session leaves out those that do not send.
	std::vector<size_t> counted;
	std::vector<std::string> incomplete, failed, live, trying;
	size_t switched_on = 0, vertical_on = 0, normal_on = 0;
	for (size_t i = 0; i < in.dests.size() && i < (size_t)kMaxDestinations; i++) {
		const DoctorDest &d = in.dests[i];
		if (!d.enabled)
			continue;
		switched_on++;
		(d.vertical ? vertical_on : normal_on)++;
		if (!d.valid) {
			incomplete.push_back(d.name);
			continue;
		}
		const DestState st = v.dest[i];
		if (running) {
			if (st == DestState::Live)
				live.push_back(d.name);
			else if (st == DestState::Failed)
				failed.push_back(d.name);
			else if (sending_state(st))
				trying.push_back(d.name);
			if (!sending_state(st))
				continue;
		}
		counted.push_back(i);
	}
	size_t vertical_counted = 0;
	for (size_t i : counted)
		vertical_counted += in.dests[i].vertical ? 1 : 0;
	const size_t normal_counted = counted.size() - vertical_counted;

	// the vertical picture exists when a complete vertical destination is there (a running session says so itself)
	const size_t vertical_dests = vertical_counted + (running && v.vertical && vertical_counted == 0 ? 1 : 0);
	const Plan plan = make_plan(in, vertical_dests);

	// workloads: composing (or the canvas) and the one encoder
	if (plan.vertical) {
		const std::string size = std::to_string(plan.size.w) + "x" + std::to_string(plan.size.h);
		if (plan.path == Path::Compose) {
			nd::Workload c;
			c.kind = nd::Kind::Compose;
			c.label = fit("Vertical picture " + size + " made in memory", nd::kMaxLabel);
			c.count = 1;
			c.width = plan.size.w;
			c.height = plan.size.h;
			c.fps = plan.fps;
			c.active = plan.active;
			s.workloads.push_back(c);
		} else {
			nd::Workload c;
			c.kind = nd::Kind::Canvas;
			c.label = fit("Canvas of the [V] scenes " + size, nd::kMaxLabel);
			c.count = 1;
			c.width = plan.size.w;
			c.height = plan.size.h;
			c.fps = plan.main_fps; // OBS draws a canvas at its own rate, also when the encoder takes every second picture
			c.active = plan.active;
			s.workloads.push_back(c);
		}
		if (!plan.encoder_id.empty())
			s.workloads.push_back(encode_workload(in, plan));
	}

	// upload: each vertical destination sends the vertical picture, each normal one a copy of OBS's own stream
	const int audio_main = in.main_audio_kbps > 0 ? in.main_audio_kbps : kMainAudioDefaultKbps;
	const int vertical_kbps = (in.bitrate > 0 ? in.bitrate : default_bitrate_kbps(plan.size)) + kDoctorAudioKbps;
	const double normal_kbps = in.main_video_kbps > 0 ? in.main_video_kbps + audio_main : 0;
	const double up = (double)vertical_counted * vertical_kbps + (double)normal_counted * normal_kbps;
	const bool up_known = normal_counted == 0 || normal_kbps > 0;
	if (up_known)
		s.network_up_kbps = up;
	s.network_down_kbps = 0; // nothing comes in

	// the sentence about now
	if (switched_on == 0) {
		s.state = "No destination is switched on.";
	} else if (running) {
		if (!live.empty())
			s.state = "Live now: " + join_names(live) + " (" + std::to_string(live.size()) + " of " + std::to_string(switched_on) +
				  " switched on).";
		else
			s.state = "Started; " + (trying.empty() ? std::string("no destination is") : join_names(trying) + (trying.size() == 1 ? " is" : " are")) +
				  " not live yet.";
		if (v.half_rate)
			s.state += " Half rate.";
	} else {
		s.state = "Not sending. " + plural(switched_on, "destination is", "destinations are") + " switched on (" +
			  std::to_string(vertical_on) + " vertical, " + std::to_string(normal_on) + " normal).";
	}
	s.state = fit(s.state, nd::kMaxState);

	// notes
	std::vector<nd::Note> notes;
	if (v.half_rate && plan.active)
		notes.push_back({nd::Level::Warning, "The PC is too slow for the vertical picture: every second picture is left out, so it is "
						      "sent at half the frame rate. Choose 720x1280, or a faster encoder preset, or close other programs."});
	if (plan.active && plan.path == Path::Compose && v.compose_ms > 0) {
		const double frame_ms = 1000.0 / (v.fps > 0 ? v.fps : 30.0); // the time one picture has, also at the half rate
		if (v.compose_ms > 0.6 * frame_ms)
			notes.push_back({nd::Level::Warning, "Making the vertical picture takes " + nd::fmt_number(v.compose_ms, 1) + " ms of the " +
								     nd::fmt_number(frame_ms, 0) + " ms that one picture has. The processor is the limit."});
	}
	if (plan.active && v.dropped > 0)
		notes.push_back({nd::Level::Warning, std::to_string(v.dropped) + " vertical pictures were replaced because the composing was late. "
						     "The vertical stream may jerk."});
	if (!failed.empty())
		notes.push_back({nd::Level::Warning, join_names(failed) + (failed.size() == 1 ? " is" : " are") +
							     " not sending: the connection failed. See the NTJ Vertical settings window for the reason."});
	if (plan.vertical && plan.hand_chosen && plan.encoder_id.empty())
		notes.push_back({nd::Level::Warning, "NVIDIA NVENC works only with [V] scenes, so the vertical picture will not start. "
						     "Choose Automatic, Quick Sync, AMD AMF or x264."});
	else if (plan.vertical && plan.chosen_missing)
		notes.push_back({nd::Level::Warning, "The encoder chosen in the settings (" + encoder_label(plan.encoder_id) +
							     ") is not in this OBS, so the vertical picture will not start. Choose Automatic."});
	if (!incomplete.empty())
		notes.push_back({nd::Level::Advice, join_names(incomplete) + (incomplete.size() == 1 ? " is" : " are") +
							    " switched on but not complete (server or key); " +
							    (incomplete.size() == 1 ? "it is" : "they are") + " left out of the figures and not started."});
	if (!v.bad_encoders.empty() && in.encoder == "auto") {
		std::vector<std::string> labels;
		for (const std::string &id : v.bad_encoders)
			labels.push_back(encoder_label(id));
		notes.push_back({nd::Level::Advice, "Automatic does not use " + join_names(labels) +
							    " again until OBS is closed: it failed twice."});
	}
	if (normal_counted > 0 && !up_known)
		notes.push_back({nd::Level::Advice, "The bit rate of OBS's own stream is not known, so the upload of the normal destinations is not "
						    "counted. Each vertical destination sends about " + kbps_text(vertical_kbps) + "."});

	// upload, for each destination and in all
	if (!counted.empty()) {
		std::string t = "Upload: ";
		size_t shown = 0;
		for (size_t i : counted) {
			const DoctorDest &d = in.dests[i];
			const std::string one = quoted(d.name) + " " + (d.vertical ? kbps_text(vertical_kbps) : normal_kbps > 0 ? kbps_text(normal_kbps) : "not known");
			if (t.size() + one.size() + 40 > nd::kMaxNote) {
				t += " and " + std::to_string(counted.size() - shown) + " more";
				break;
			}
			t += (shown ? ", " : "") + one;
			shown++;
		}
		if (up_known)
			t += "; in all " + kbps_text(up);
		t += ".";
		notes.push_back({nd::Level::Ok, t});
	}
	if (plan.vertical && vertical_counted > 0)
		notes.push_back({nd::Level::Ok, std::string(plan.path == Path::Compose ? "The vertical picture is made in memory from OBS's frames, so no graphics card is needed. "
										       : "The vertical picture is drawn by OBS from the [V] scenes. ") +
						"One encoder serves " + plural(vertical_counted, "vertical destination.", "vertical destinations.")});
	if (normal_counted > 0)
		notes.push_back({nd::Level::Ok, plural(normal_counted, "normal destination copies", "normal destinations copy") +
							" OBS's own stream: no extra processor work, only upload."});

	std::stable_sort(notes.begin(), notes.end(), [](const nd::Note &a, const nd::Note &b) { return a.level > b.level; });
	for (nd::Note &n : notes) {
		if (s.notes.size() >= nd::kMaxNotes)
			break;
		n.text = fit(n.text, nd::kMaxNote);
		s.notes.push_back(n);
	}
	if (s.workloads.size() > nd::kMaxWorkloads)
		s.workloads.resize(nd::kMaxWorkloads);
	return s;
}

} // namespace ntjv
