// The section that NTJ Vertical gives to the NTJ Doctor (src/doctor_section.cpp), without libobs.
#include <cmath>
#include <cstdio>
#include <string>

#include "check.hpp"
#include "../src/doctor/section.hpp"
#include "../src/doctor_section.hpp"

using namespace ntjv;
namespace nd = ntj::doctor;

static DoctorDest dest(const char *name, bool vertical = true, bool valid = true, bool enabled = true)
{
	DoctorDest d;
	d.name = name;
	d.vertical = vertical;
	d.valid = valid;
	d.enabled = enabled;
	return d;
}

// YouTube and Instagram, vertical, 1080x1920 at 30 from a 1080p60 program, in Automatic with x264 only
static DoctorInput base()
{
	DoctorInput in;
	in.plugin_version = "0.1.0";
	in.registered = {"obs_x264"};
	in.dests.assign(kMaxDestinations, DoctorDest());
	in.dests[0] = dest("YouTube");
	in.dests[1] = dest("Instagram");
	return in;
}

static nd::Section g_kept; // find() points into its section, so a section made only for it has to stay
static const nd::Workload *find(const nd::Section &s, nd::Kind k)
{
	for (const auto &w : s.workloads)
		if (w.kind == k)
			return &w;
	return nullptr;
}
static const nd::Workload *find(nd::Section &&, nd::Kind) = delete;

static bool has_note(const nd::Section &s, nd::Level level, const char *text)
{
	for (const nd::Note &n : s.notes)
		if (n.level == level && n.text.find(text) != std::string::npos)
			return true;
	return false;
}

static void roundtrip(const nd::Section &s)
{
	nd::ParseResult r = nd::parse_section(nd::section_to_json(s), "vertical");
	CHECK(r.ok);
	CHECK(r.problems.empty());
	if (!r.problems.empty())
		std::printf("    problem: %s\n", r.problems[0].c_str());
	CHECK_EQ(r.section.workloads.size(), s.workloads.size());
	CHECK_EQ(r.section.notes.size(), s.notes.size());
	CHECK_STR(r.section.state, s.state);
	CHECK(r.section.network_up_kbps.has_value() == s.network_up_kbps.has_value());
}

static void compose_and_one_encoder()
{
	nd::Section s = build_doctor_section(base());
	CHECK_STR(s.plugin, "vertical");
	CHECK_EQ(s.contract, nd::kContract);
	CHECK_EQ(s.workloads.size(), (size_t)2);
	const nd::Workload *c = find(s, nd::Kind::Compose);
	CHECK(c != nullptr);
	if (c) {
		CHECK(c->width == 1080 && c->height == 1920 && std::fabs(c->fps - 30) < 0.01 && c->count == 1 && !c->active);
	}
	CHECK(find(s, nd::Kind::Canvas) == nullptr);
	const nd::Workload *e = find(s, nd::Kind::Encode);
	CHECK(e != nullptr);
	if (e) {
		CHECK(e->encoder == nd::Encoder::X264);
		CHECK_STR(e->preset, "superfast");
		CHECK_EQ(e->threads, 1);
		CHECK_EQ(e->bitrate_kbps, 6000);
		CHECK_STR(e->rate_control, "cbr");
		CHECK_EQ(e->bframes, 0);
		CHECK_STR(e->profile, "high");
		CHECK_EQ(e->count, 1); // one encoder for two destinations
		CHECK(e->width == 1080 && e->height == 1920 && std::fabs(e->fps - 30) < 0.01);
		CHECK(e->fallback_encoder == nd::Encoder::X264 && !e->no_fallback);
		CHECK_STR(e->fallback_preset, "superfast");
		CHECK(!e->active);
	}
	CHECK(s.network_up_kbps && std::fabs(*s.network_up_kbps - 2 * (6000 + kDoctorAudioKbps)) < 0.5);
	CHECK(s.network_down_kbps && *s.network_down_kbps == 0);
	CHECK_EQ(s.disk_kb_per_s, 0.0);
	CHECK_STR(s.state, "Not sending. 2 destinations are switched on (2 vertical, 0 normal).");
	CHECK(has_note(s, nd::Level::Ok, "'YouTube' 6.1 Mbps, 'Instagram' 6.1 Mbps; in all 12.3 Mbps."));
	CHECK(has_note(s, nd::Level::Ok, "One encoder serves 2 vertical destinations."));
	roundtrip(s);
}

static void eight_destinations_still_one_encoder()
{
	DoctorInput in = base();
	for (int i = 0; i < kMaxDestinations; i++)
		in.dests[i] = dest(("A long name of a destination number " + std::to_string(i + 1) + " with more words").c_str());
	nd::Section s = build_doctor_section(in);
	const nd::Workload *e = find(s, nd::Kind::Encode);
	CHECK(e && e->count == 1);
	CHECK(s.network_up_kbps && std::fabs(*s.network_up_kbps - 8 * 6128) < 0.5);
	CHECK(s.notes.size() <= nd::kMaxNotes);
	for (const nd::Note &n : s.notes)
		CHECK(n.text.size() <= nd::kMaxNote);
	CHECK(s.state.size() <= nd::kMaxState);
	CHECK(has_note(s, nd::Level::Ok, "in all 49 Mbps") || has_note(s, nd::Level::Ok, "in all 49.0 Mbps"));
	roundtrip(s);
}

static void sizes_rates_bitrate()
{
	DoctorInput in = base();
	in.size = "720x1280";
	nd::Section s = build_doctor_section(in);
	const nd::Workload *e = find(s, nd::Kind::Encode);
	CHECK(e && e->width == 720 && e->height == 1280 && e->bitrate_kbps == 3500);
	CHECK(s.network_up_kbps && std::fabs(*s.network_up_kbps - 2 * (3500 + kDoctorAudioKbps)) < 0.5);

	in = base();
	in.fps = "60"; // wanted 60, OBS at 60
	e = find(g_kept = build_doctor_section(in), nd::Kind::Encode);
	nd::Section s60 = build_doctor_section(in);
	e = find(s60, nd::Kind::Encode);
	CHECK(e && std::fabs(e->fps - 60) < 0.01);

	in.main_fps_num = 30; // never faster than OBS
	nd::Section s30 = build_doctor_section(in);
	e = find(s30, nd::Kind::Encode);
	CHECK(e && std::fabs(e->fps - 30) < 0.01);

	in = base();
	in.main_fps_num = 60000; // 59.94
	in.main_fps_den = 1001;
	nd::Section sn = build_doctor_section(in);
	e = find(sn, nd::Kind::Encode);
	CHECK(e && std::fabs(e->fps - 29.97) < 0.01);

	in = base();
	in.bitrate = 4500;
	nd::Section sb = build_doctor_section(in);
	e = find(sb, nd::Kind::Encode);
	CHECK(e && e->bitrate_kbps == 4500);
	CHECK(sb.network_up_kbps && std::fabs(*sb.network_up_kbps - 2 * (4500 + kDoctorAudioKbps)) < 0.5);

	in = base();
	in.x264_preset = "veryfast";
	in.x264_threads = 2;
	e = find(g_kept = build_doctor_section(in), nd::Kind::Encode);
	CHECK(e && e->preset == "veryfast" && e->threads == 2);
}

static void encoder_choice()
{
	// Automatic: Quick Sync first when this OBS has it, x264 (with the plugin's preset) as the way out
	DoctorInput in = base();
	in.registered = {"obs_x264", "obs_qsv11_soft_v2", "h264_fallback_amf"};
	nd::Section s = build_doctor_section(in);
	const nd::Workload *e = find(s, nd::Kind::Encode);
	CHECK(e && e->encoder == nd::Encoder::QuickSync);
	if (e) {
		CHECK_STR(e->preset, "TU7");
		CHECK(!e->no_fallback && e->fallback_encoder == nd::Encoder::X264);
	}
	// that encoder failed twice in this run of OBS: Automatic does not take it
	in.live.bad_encoders = {"obs_qsv11_soft_v2"};
	s = build_doctor_section(in);
	e = find(s, nd::Kind::Encode);
	CHECK(e && e->encoder == nd::Encoder::Amf && e->preset == "speed");
	CHECK(has_note(s, nd::Level::Advice, "Automatic does not use 'Intel Quick Sync' again until OBS is closed"));
	in.live.bad_encoders = {"obs_qsv11_soft_v2", "h264_fallback_amf"};
	e = find(g_kept = build_doctor_section(in), nd::Kind::Encode);
	CHECK(e && e->encoder == nd::Encoder::X264);

	// chosen by hand: nothing else is tried, so the doctor must count "none" as the way out
	in = base();
	in.registered = {"obs_x264", "obs_qsv11_soft_v2"};
	in.encoder = "qsv";
	s = build_doctor_section(in);
	e = find(s, nd::Kind::Encode);
	CHECK(e && e->encoder == nd::Encoder::QuickSync && e->no_fallback);
	CHECK(!has_note(s, nd::Level::Warning, "not in this OBS"));
	roundtrip(s);
	// ... and it is not in this OBS: the plugin does not start
	in.registered = {"obs_x264"};
	s = build_doctor_section(in);
	e = find(s, nd::Kind::Encode);
	CHECK(e && e->no_fallback);
	CHECK(has_note(s, nd::Level::Warning, "(Intel Quick Sync) is not in this OBS"));
	// x264 by hand has nothing to fall back from
	in.encoder = "x264";
	e = find(g_kept = build_doctor_section(in), nd::Kind::Encode);
	CHECK(e && e->encoder == nd::Encoder::X264 && !e->no_fallback);

	// NVENC by hand takes no pictures from memory: with no [V] scene it does not start
	in = base();
	in.registered = {"obs_x264", "obs_nvenc_h264_tex"};
	in.encoder = "nvenc";
	s = build_doctor_section(in);
	CHECK(find(s, nd::Kind::Encode) == nullptr);
	CHECK(find(s, nd::Kind::Compose) != nullptr);
	CHECK(has_note(s, nd::Level::Warning, "NVIDIA NVENC works only with [V] scenes"));
	roundtrip(s);
	// ... with [V] scenes it does, on the canvas
	in.use_vscenes = true;
	s = build_doctor_section(in);
	e = find(s, nd::Kind::Encode);
	CHECK(e && e->encoder == nd::Encoder::Nvenc && e->no_fallback && e->preset == "p2");
}

static void canvas_path()
{
	DoctorInput in = base();
	in.use_vscenes = true;
	nd::Section s = build_doctor_section(in);
	CHECK(find(s, nd::Kind::Compose) == nullptr);
	const nd::Workload *c = find(s, nd::Kind::Canvas);
	CHECK(c != nullptr);
	if (c)
		CHECK(c->width == 1080 && c->height == 1920 && std::fabs(c->fps - 60) < 0.01); // OBS draws it at its own rate
	const nd::Workload *e = find(s, nd::Kind::Encode);
	CHECK(e && std::fabs(e->fps - 30) < 0.01);
	CHECK(has_note(s, nd::Level::Ok, "drawn by OBS from the [V] scenes"));
	roundtrip(s);
}

static void live_now()
{
	DoctorInput in = base();
	in.registered = {"obs_x264", "obs_qsv11_soft_v2"};
	in.live.running = true;
	in.live.vertical = true;
	in.live.path = Path::Compose;
	in.live.size = {720, 1280};
	in.live.fps = 30;
	in.live.encoder_id = "obs_x264"; // what is really used, not what Automatic would try first
	in.live.dest[0] = DestState::Live;
	in.live.dest[1] = DestState::Connecting;
	nd::Section s = build_doctor_section(in);
	const nd::Workload *e = find(s, nd::Kind::Encode);
	CHECK(e && e->active && e->encoder == nd::Encoder::X264 && e->width == 720);
	const nd::Workload *c = find(s, nd::Kind::Compose);
	CHECK(c && c->active);
	CHECK_STR(s.state, "Live now: 'YouTube' (1 of 2 switched on).");
	CHECK(s.network_up_kbps && std::fabs(*s.network_up_kbps - 2 * (3500 + kDoctorAudioKbps)) < 0.5);
	roundtrip(s);

	// one destination failed: not sending, so not counted, and said in words
	in.live.dest[1] = DestState::Failed;
	s = build_doctor_section(in);
	CHECK(s.network_up_kbps && std::fabs(*s.network_up_kbps - (3500 + kDoctorAudioKbps)) < 0.5);
	CHECK(has_note(s, nd::Level::Warning, "'Instagram' is not sending"));
	CHECK(!s.notes.empty() && s.notes[0].level == nd::Level::Warning); // worst first

	// nothing is live yet
	in.live.dest[0] = DestState::Connecting;
	in.live.dest[1] = DestState::Waiting;
	s = build_doctor_section(in);
	CHECK_STR(s.state, "Started; 'YouTube', 'Instagram' are not live yet.");

	// the PC is too slow: half rate, and the work per second halves with it
	in.live.dest[0] = DestState::Live;
	in.live.half_rate = true;
	s = build_doctor_section(in);
	e = find(s, nd::Kind::Encode);
	CHECK(e && std::fabs(e->fps - 15) < 0.01);
	c = find(s, nd::Kind::Compose);
	CHECK(c && std::fabs(c->fps - 15) < 0.01);
	CHECK(has_note(s, nd::Level::Warning, "half the frame rate"));
	roundtrip(s);

	// composing takes most of the time of a picture; pictures were replaced
	in.live.half_rate = false;
	in.live.compose_ms = 25;
	in.live.dropped = 40;
	s = build_doctor_section(in);
	CHECK(has_note(s, nd::Level::Warning, "takes 25.0 ms of the 33 ms"));
	CHECK(has_note(s, nd::Level::Warning, "40 vertical pictures were replaced"));
	in.live.compose_ms = 3;
	in.live.dropped = 0;
	s = build_doctor_section(in);
	for (const nd::Note &n : s.notes)
		CHECK(n.level != nd::Level::Warning);

	// the session runs on the canvas path: the canvas stays at OBS's rate
	in.live.path = Path::Canvas;
	s = build_doctor_section(in);
	c = find(s, nd::Kind::Canvas);
	CHECK(c && c->active && std::fabs(c->fps - 60) < 0.01);

	// a session that has stopped (or none): nothing is active, planned from the settings again
	in = base();
	in.live.dest[0] = DestState::Live; // stale states of a session that is not running are ignored
	s = build_doctor_section(in);
	e = find(s, nd::Kind::Encode);
	CHECK(e && !e->active);
	CHECK(s.state.find("Not sending.") == 0);
}

static void normal_destinations()
{
	// only normal destinations: they copy OBS's own stream, so no encoder and no composing, only upload
	DoctorInput in = base();
	in.dests[0] = dest("Backup", false);
	in.dests[1] = dest("Second backup", false);
	in.main_video_kbps = 6000;
	in.main_audio_kbps = 128;
	nd::Section s = build_doctor_section(in);
	CHECK(s.workloads.empty());
	CHECK(s.network_up_kbps && std::fabs(*s.network_up_kbps - 2 * (6000 + 128)) < 0.5);
	CHECK(has_note(s, nd::Level::Ok, "2 normal destinations copy OBS's own stream: no extra processor work"));
	CHECK_STR(s.state, "Not sending. 2 destinations are switched on (0 vertical, 2 normal).");
	roundtrip(s);

	// the bit rate of OBS's stream is not known (OBS is not set up yet): the upload is "not known", not a guess
	in.main_video_kbps = 0;
	s = build_doctor_section(in);
	CHECK(!s.network_up_kbps.has_value());
	CHECK(has_note(s, nd::Level::Advice, "bit rate of OBS's own stream is not known"));
	roundtrip(s);

	// one of each: the vertical one counts alone when the other cannot be known, with a default audio of 160
	in = base();
	in.dests[1] = dest("Backup", false);
	in.main_video_kbps = 8000; // no audio figure: 160
	s = build_doctor_section(in);
	CHECK(s.network_up_kbps && std::fabs(*s.network_up_kbps - ((6000 + kDoctorAudioKbps) + (8000 + 160))) < 0.5);
	CHECK(find(s, nd::Kind::Encode) != nullptr);
	CHECK_STR(s.state, "Not sending. 2 destinations are switched on (1 vertical, 1 normal).");
	// the normal destination is the only one that fails while running: the vertical picture still runs
	in.live.running = true;
	in.live.vertical = true;
	in.live.size = {1080, 1920};
	in.live.fps = 30;
	in.live.dest[0] = DestState::Live;
	in.live.dest[1] = DestState::Failed;
	s = build_doctor_section(in);
	CHECK(s.network_up_kbps && std::fabs(*s.network_up_kbps - (6000 + kDoctorAudioKbps)) < 0.5);
	const nd::Workload *e = find(s, nd::Kind::Encode);
	CHECK(e && e->active);
	// all vertical destinations failed but the session still holds the encoder: it still costs the processor
	in.live.dest[0] = DestState::Failed;
	e = find(g_kept = build_doctor_section(in), nd::Kind::Encode);
	CHECK(e && e->active);
}

static void nothing_or_incomplete()
{
	DoctorInput in = base();
	in.dests.assign(kMaxDestinations, DoctorDest());
	nd::Section s = build_doctor_section(in);
	CHECK(s.workloads.empty());
	CHECK_STR(s.state, "No destination is switched on.");
	CHECK(s.network_up_kbps && *s.network_up_kbps == 0);
	roundtrip(s);

	// switched on but without a key: left out of the figures; the others still count
	in = base();
	in.dests[1] = dest("Instagram", true, false);
	s = build_doctor_section(in);
	CHECK(s.network_up_kbps && std::fabs(*s.network_up_kbps - (6000 + kDoctorAudioKbps)) < 0.5);
	CHECK(has_note(s, nd::Level::Advice, "'Instagram' is switched on but not complete"));
	CHECK_STR(s.state, "Not sending. 2 destinations are switched on (2 vertical, 0 normal).");

	// all of them incomplete: nothing would start, so nothing costs anything
	in.dests[0] = dest("YouTube", true, false);
	s = build_doctor_section(in);
	CHECK(s.workloads.empty());
	CHECK(s.network_up_kbps && *s.network_up_kbps == 0);
	roundtrip(s);

	// a destination that is switched off is not counted at all
	in = base();
	in.dests[1].enabled = false;
	s = build_doctor_section(in);
	CHECK(s.network_up_kbps && std::fabs(*s.network_up_kbps - (6000 + kDoctorAudioKbps)) < 0.5);
	CHECK_STR(s.state, "Not sending. 1 destination is switched on (1 vertical, 0 normal).");
}

static void texts_are_safe()
{
	// names are the operator's words: cut and cleaned, and the whole section reads back without a problem
	DoctorInput in = base();
	in.dests[0] = dest("<b>Very long name of a destination that goes on and on and on and on and on</b>");
	in.dests[1] = dest("Line\nbreak");
	in.live.running = true;
	in.live.vertical = true;
	in.live.size = {1080, 1920};
	in.live.fps = 30;
	in.live.dest[0] = DestState::Live;
	in.live.dest[1] = DestState::Failed;
	nd::Section s = build_doctor_section(in);
	for (const nd::Note &n : s.notes)
		CHECK(n.text.find('<') == std::string::npos && n.text.find('\n') == std::string::npos);
	CHECK(s.state.find('<') == std::string::npos);
	CHECK(s.state.size() <= nd::kMaxState);
	for (const nd::Workload &w : s.workloads)
		CHECK(w.label.size() <= nd::kMaxLabel);
	roundtrip(s);
	// no key can get in: the input has only names and flags
	CHECK(nd::section_to_json(s).find("rtmp") == std::string::npos);
}

int main()
{
	compose_and_one_encoder();
	eight_destinations_still_one_encoder();
	sizes_rates_bitrate();
	encoder_choice();
	canvas_path();
	live_now();
	normal_destinations();
	nothing_or_incomplete();
	texts_are_safe();
	std::printf("%d checks passed, %d failed\n", check::passes(), check::failures());
	return check::failures() ? 1 : 0;
}
