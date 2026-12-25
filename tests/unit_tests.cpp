// Unit tests for the logic that needs no libobs.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#include "check.hpp"
#include "../src/logic.hpp"

using namespace ntjv;

static bool near(double a, double b, double eps = 0.01)
{
	return std::fabs(a - b) <= eps;
}

static void test_scene_matrix()
{
	SceneMatrix m = scene_matrix(1920, 1080, 1080, 1920);
	CHECK(near(m.scale, 1920.0 / 1080.0, 0.0001));
	CHECK(near(m.origin_x, (1920 - 607.5) / 2) && near(m.origin_y, 0));
	// the left edge of the strip goes to 0, the right edge to the width of the picture
	CHECK(near(m.scale * (m.origin_x - m.origin_x), 0));
	CHECK(near(m.scale * ((m.origin_x + 607.5) - m.origin_x), 1080, 0.01));
	m = scene_matrix(1920, 1080, 720, 1280);
	CHECK(near(m.scale, 1280.0 / 1080.0, 0.0001));
	m = scene_matrix(0, 0, 1, 1);
	CHECK(near(m.scale, 1));
}

static void test_scenes()
{
	CHECK_STR(vscene_name("Interview"), "Interview [V]");
	CHECK(is_vscene_name("Interview [V]"));
	CHECK(!is_vscene_name("Interview"));
	CHECK(!is_vscene_name(" [V]")); // no name in front
	CHECK(!is_vscene_name("Interview [v]"));
	std::vector<std::string> names = {"Wide", "Interview", "Interview [V]"};
	CHECK(any_vscene(names));
	CHECK(!any_vscene({"Wide", "Interview"}));
	CHECK_STR(find_vscene("Interview", names), "Interview [V]");
	CHECK_STR(find_vscene("Wide", names), "");
	CHECK_STR(find_vscene("", names), "");
	CHECK_STR(find_vscene("Interview [V]", names), ""); // the [V] scene as program has no twin
}

static void test_path()
{
	CHECK(choose_path(false) == Path::Compose);
	CHECK(choose_path(true) == Path::Canvas);
}

static void test_divisor()
{
	CHECK_EQ(frame_divisor(60, 30), 2);
	CHECK_EQ(frame_divisor(60, 60), 1);
	CHECK_EQ(frame_divisor(59.94, 30), 2);
	CHECK_EQ(frame_divisor(30, 30), 1);
	CHECK_EQ(frame_divisor(30, 60), 1);
	CHECK_EQ(frame_divisor(25, 30), 1);
	CHECK_EQ(frame_divisor(50, 30), 2);
	CHECK_EQ(frame_divisor(120, 30), 4);
	CHECK_EQ(frame_divisor(0, 30), 1);
}

static void test_size_and_encoder()
{
	CHECK_EQ(parse_size("1080x1920").w, 1080);
	CHECK_EQ(parse_size("720x1280").h, 1280);
	CHECK_EQ(parse_size("junk").h, 1920);
	CHECK_EQ(default_bitrate_kbps({1080, 1920}), 6000);
	CHECK_EQ(default_bitrate_kbps({720, 1280}), 3500);

	std::vector<std::string> none, all = {"obs_qsv11_soft_v2", "obs_nvenc_h264_soft", "h264_fallback_amf",
					     "obs_nvenc_h264_tex"};
	auto c = encoder_candidates("auto", false, none);
	CHECK(c.size() == 1 && c[0] == "obs_x264");
	c = encoder_candidates("auto", false, all);
	// Quick Sync (in the processor) first, then the graphics cards, software last
	// NVENC is never used for frames in memory: its "_soft" id crashes OBS with an own video
	CHECK(c.size() == 3 && c[0] == "obs_qsv11_soft_v2" && c[1] == "h264_fallback_amf" && c[2] == "obs_x264");
	for (const char *choice : {"auto", "qsv", "nvenc", "amf", "x264"}) {
		for (const std::string &id : encoder_candidates(choice, false, all))
			CHECK(id != "obs_nvenc_h264_soft" && id != "obs_nvenc_hevc_soft");
	}
	CHECK(encoder_candidates("nvenc", false, all).empty());
	c = encoder_candidates("auto", true, all); // texture variants (canvas path): NVENC is fine there
	CHECK(c.size() == 2 && c[0] == "obs_nvenc_h264_tex" && c[1] == "obs_x264");
	c = encoder_candidates("auto", false, {"obs_qsv11_soft_v2"});
	CHECK(c.size() == 2 && c[0] == "obs_qsv11_soft_v2");
	c = encoder_candidates("x264", false, all);
	CHECK(c.size() == 1 && c[0] == "obs_x264");
	c = encoder_candidates("amf", false, none); // chosen by hand: no silent change
	CHECK(c.size() == 1 && c[0] == "h264_fallback_amf");
	c = encoder_candidates("amf", true, none);
	CHECK(c.size() == 1 && c[0] == "h264_texture_amf");
	CHECK(is_hardware_id("obs_qsv11_v2") && !is_hardware_id("obs_x264"));
	CHECK_STR(encoder_label("obs_x264"), "x264 (software)");
	CHECK_STR(encoder_label("obs_qsv11_soft_v2"), "Intel Quick Sync");
	CHECK_STR(encoder_label("obs_nvenc_h264_tex"), "NVIDIA NVENC");
	CHECK_STR(encoder_label("h264_fallback_amf"), "AMD AMF");
}

// The order in which a start tries the encoders when some fail (a fake registry: the ids that exist, and
// the ones that fail when they are started).
static std::string first_that_works(const std::string &choice, bool texture, const std::vector<std::string> &registered,
				    const std::vector<std::string> &failing, int *tries = nullptr)
{
	int n = 0;
	for (const std::string &id : encoder_candidates(choice, texture, registered)) {
		n++;
		if (std::find(failing.begin(), failing.end(), id) == failing.end()) {
			if (tries)
				*tries = n;
			return id;
		}
	}
	if (tries)
		*tries = n;
	return "";
}

static void test_fallback()
{
	const std::vector<std::string> all = {"obs_qsv11_soft_v2", "obs_nvenc_h264_soft", "h264_fallback_amf"};
	int tries = 0;
	CHECK_STR(first_that_works("auto", false, all, {}, &tries), "obs_qsv11_soft_v2");
	CHECK_EQ(tries, 1);
	CHECK_STR(first_that_works("auto", false, all, {"obs_qsv11_soft_v2"}, &tries), "h264_fallback_amf");
	CHECK_EQ(tries, 2);
	CHECK_STR(first_that_works("auto", false, all, {"obs_qsv11_soft_v2", "h264_fallback_amf"}, &tries), "obs_x264");
	CHECK_EQ(tries, 3);
	CHECK_STR(first_that_works("auto", false, {}, {}), "obs_x264"); // no hardware encoder registered
	// chosen by hand: only that one, so a failure is an error and nothing else is tried
	CHECK_STR(first_that_works("qsv", false, all, {"obs_qsv11_soft_v2"}, &tries), "");
	CHECK_EQ(tries, 1);
	CHECK_STR(first_that_works("x264", false, all, {}), "obs_x264");
}

static void test_encoder_settings()
{
	EncoderParams p;
	p.bitrate_kbps = 6000;
	p.x264_threads = 3;
	Settings s = encoder_settings("obs_x264", p);
	CHECK_STR(find_setting(s, "rate_control")->s, "CBR");
	CHECK_EQ(find_setting(s, "bitrate")->i, 6000);
	CHECK_EQ(find_setting(s, "keyint_sec")->i, 2);
	CHECK_STR(find_setting(s, "preset")->s, "superfast");
	CHECK_STR(find_setting(s, "x264opts")->s, "threads=3");
	CHECK_EQ(find_setting(s, "bf")->i, 0);
	CHECK_STR(find_setting(s, "tune")->s, "zerolatency");
	p.x264_threads = 0;
	CHECK_STR(find_setting(encoder_settings("obs_x264", p), "x264opts")->s, "threads=1");

	s = encoder_settings("obs_nvenc_h264_tex", p);
	CHECK_STR(find_setting(s, "preset")->s, "p2");
	CHECK_STR(find_setting(s, "multipass")->s, "disabled");
	CHECK(!find_setting(s, "lookahead")->b);
	CHECK(!find_setting(s, "adaptive_quantization")->b);
	CHECK_EQ(find_setting(s, "bf")->i, 0);
	CHECK(find_setting(s, "x264opts") == nullptr);

	s = encoder_settings("h264_texture_amf", p);
	CHECK_STR(find_setting(s, "preset")->s, "speed");
	CHECK(!find_setting(s, "pre_analysis")->b);
	s = encoder_settings("obs_qsv11_v2", p);
	CHECK_STR(find_setting(s, "target_usage")->s, "TU7");
	CHECK_EQ(find_setting(s, "bframes")->i, 0);
	// "low" would mean 4 pictures in flight and a look-ahead of 30 pictures; "ultra-low" is 1 and none
	CHECK_STR(find_setting(s, "latency")->s, "ultra-low");
	CHECK_STR(find_setting(encoder_settings("obs_qsv11_soft_v2", p), "latency")->s, "ultra-low");
	// x264 runs on the calling (lowered) thread: one thread unless the operator asks for more
	EncoderParams d;
	CHECK_EQ(d.x264_threads, 1);
	CHECK_STR(find_setting(encoder_settings("obs_x264", d), "x264opts")->s, "threads=1");
}

static void test_urls()
{
	CHECK_STR(check_server("rtmp://live.example.com/app"), "");
	CHECK_STR(check_server("rtmps://live.example.com:443/app"), "");
	CHECK_STR(check_server("rtmp://127.0.0.1:1935/live"), "");
	CHECK_STR(check_server("rtmp://[::1]:1935/live"), "");
	CHECK(!check_server("rtmp://user:pw@host/app").empty()); // OBS would take "user" as the host
	CHECK(!check_server("rtmp://host/app/x@y").empty()); // OBS writes the whole address to its log
	CHECK(!check_server("rtmp://host/app?user=x@y").empty());
	CHECK(!check_server("rtmp://host/app@").empty());
	CHECK_STR(check_key("name@12345"), ""); // some networks have an @ in the stream name; it belongs into the key field
	CHECK(!check_server("rtmp://host/app#frag").empty());
	CHECK_STR(check_server("rtmp://host/app?token=abc"), ""); // allowed: some servers want it
	CHECK(!check_server("").empty());
	CHECK(!check_server("http://example.com/app").empty());
	CHECK(!check_server("rtmp:/example.com").empty());
	CHECK(!check_server("rtmp://").empty());
	CHECK(!check_server("rtmp:///app").empty());
	CHECK(!check_server("rtmp://exa mple.com/app").empty());
	CHECK(!check_server("rtmp://example.com:99999/app").empty());
	CHECK(!check_server("rtmp://example.com:0/app").empty());
	CHECK(!check_server("rtmp://example.com:abc/app").empty());
	CHECK(!check_server("rtmp://exa$mple.com/app").empty());
	CHECK(!check_server("rtmp://[::1/app").empty());
	CHECK(!check_server("RTMP://example.com/app").empty()); // OBS's rtmp_output wants lower case
	CHECK(!check_server("rtmp://example.com/app\n").empty());
	CHECK(!check_server(std::string("rtmp://example.com/") + std::string(2000, 'a')).empty());

	CHECK_STR(check_key("abcd-1234_ef?x=1"), "");
	CHECK_STR(check_key(""), "");
	CHECK(!check_key("with space").empty());
	CHECK(!check_key("tab\t").empty());
	CHECK(!check_key(std::string(600, 'k')).empty());

	CHECK_STR(safe_server("rtmps://user:secret@live.example.com:443/app?key=abc#x"), "rtmps://live.example.com:443/app");
	CHECK_STR(trim("  abc\r\n"), "abc");
	CHECK_STR(trim(" \t "), "");
	CHECK_STR(trim("a b"), "a b");
	CHECK(parse_dest_type("youtube") == DestType::YouTube && parse_dest_type("instagram") == DestType::Instagram);
	CHECK(parse_dest_type("") == DestType::Other && parse_dest_type("x") == DestType::Other);
	CHECK_STR(check_server(youtube_server()), "");
	CHECK_STR(check_destination(DestType::YouTube, "", "abcd-efgh-ijkl"), ""); // the server is fixed
	CHECK(!check_destination(DestType::YouTube, "", "").empty());
	CHECK(!check_destination(DestType::Instagram, "", "key123").empty());
	CHECK_STR(check_destination(DestType::Instagram, "rtmps://live-upload.example.com:443/rtmp/", "key123"), "");
	CHECK_STR(check_destination(DestType::Instagram, "rtmps://live-upload.example.com", "key123"), "");
	CHECK(!check_destination(DestType::Other, "rtmp://h/app/key123", "key123").empty()); // key in the server
	CHECK_STR(safe_server("rtmp://live.example.com/app"), "rtmp://live.example.com/app");
	CHECK_STR(safe_server("rtmp://live.example.com/app/x@y"), "rtmp://live.example.com/app/x@y");
}

static void test_keys_and_addresses()
{
	// an address in the key field
	CHECK(!check_key("rtmps://live.example.com/app/abcd-1234").empty());
	CHECK(!check_destination(DestType::YouTube, "", "rtmps://a.rtmps.youtube.com/live2/abcd-efgh").empty());
	CHECK_STR(check_key("abcd-1234_ef?x=1&y=2"), ""); // a key with a query is a key
	// Instagram: the known address only, never the key or a query behind it
	const std::string ig = "rtmps://edge.example.com:443/rtmp/";
	CHECK_STR(check_destination(DestType::Instagram, ig, "FB-123"), "");
	CHECK_STR(check_destination(DestType::Instagram, "rtmps://edge.example.com:443/rtmp", "FB-123"), "");
	CHECK_STR(check_destination(DestType::Instagram, "rtmps://edge.example.com", "FB-123"), "");
	CHECK_STR(check_destination(DestType::Instagram, "rtmps://edge.example.com:443/", "FB-123"), "");
	CHECK(!check_destination(DestType::Instagram, ig + "FB-OLDKEY-1", "FB-123").empty()); // last week's key, a new one pasted
	CHECK(!check_destination(DestType::Instagram, ig + "?s_bl=1&s_sc=2", "FB-123").empty());
	CHECK(!check_destination(DestType::Instagram, "rtmps://edge.example.com:443/rtmp?x=1", "FB-123").empty());
	// other types keep their path
	CHECK_STR(check_destination(DestType::Other, "rtmp://h/app/stream", "k123456"), "");

	CHECK(same_stream_key("abcd-1234", " abcd-1234\n"));
	CHECK(same_stream_key("abcd-1234?x=1", "abcd-1234"));
	CHECK(same_stream_key("abcd-1234?x=1", "abcd-1234?x=2"));
	CHECK(!same_stream_key("abcd-1234", "abcd-1235"));
	CHECK(!same_stream_key("", ""));
	CHECK(!same_stream_key("?x=1", "?x=1")); // nothing before the query: no key
}

static void test_watches()
{
	// OBS's own stream sends 500 000 bytes per second; its dynamic bit rate then lowers it to 40 %
	RateWatch r;
	uint64_t bytes = 0;
	bool low = false;
	for (int i = 0; i < 12; i++) {
		bytes += 500000;
		low = r.feed(bytes);
		CHECK(!low);
	}
	int low_seconds = 0;
	for (int i = 0; i < 10; i++) {
		bytes += 200000;
		if (r.feed(bytes))
			low_seconds++;
	}
	CHECK(low_seconds >= 5); // the window of 5 s sees it from about the third second on
	r.reset();
	bytes = 0;
	for (int i = 0; i < 20; i++) { // a stream that always sends less: no earlier rate, so nothing is "lower"
		bytes += 100000;
		CHECK(!r.feed(bytes));
	}
	r.reset();
	CHECK(!r.feed(1000));
	CHECK(!r.feed(500)); // a counter that went back (a new stream) is no signal

	// pictures that OBS's main video output had to skip: 60 per second, more than 5 % and well above the baseline
	SkipWatch w;
	w.set_baseline(60000, 600); // 1 % since OBS started
	CHECK(!w.feed(1000, 10));   // the first sample only sets the start
	CHECK(!w.feed(1060, 12));   // 2 of 60
	CHECK(w.feed(1120, 20));    // 8 of 60
	CHECK(!w.feed(1180, 20));
	SkipWatch noisy;
	noisy.set_baseline(60000, 6000); // OBS skipped 10 % all along: 8 % now is not caused by us
	noisy.feed(1000, 100);
	CHECK(!noisy.feed(1060, 105));
	CHECK(noisy.feed(1120, 125)); // 20 of 60 is three times the baseline
	SkipWatch fresh; // no baseline yet (OBS just started)
	fresh.feed(100, 0);
	CHECK(fresh.feed(160, 10));
}

static void test_redact()
{
	CHECK_STR(redact("connect to rtmp://h/app/SECRETKEY failed", {"SECRETKEY"}), "connect to rtmp://h/app/*** failed");
	CHECK_STR(redact("SECRETKEY and SECRETKEY", {"SECRETKEY"}), "*** and ***");
	CHECK_STR(redact("a SECRET b", {"SECRETKEY"}), "a SECRET b");
	CHECK_STR(redact("short ab key", {"ab"}), "short ab key"); // too short to be safe to replace
	CHECK_STR(redact("one two", {"", "two"}), "one ***");
	CHECK_STR(redact("k1k1k1 and k2k2", {"k1k1k1", "k2k2"}), "*** and ***");
	CHECK_STR(redact("nothing", {}), "nothing");
}

static void test_texts()
{
	DestInfo d;
	CHECK_STR(dest_state_text(d), "Off");
	d.state = DestState::Live;
	CHECK_STR(dest_state_text(d), "Live");
	d.state = DestState::Reconnecting;
	d.attempt = 3;
	CHECK_STR(dest_state_text(d), "Connection lost, trying again (try 3)");
	d.state = DestState::Failed;
	d.error = "Could not connect";
	CHECK_STR(dest_state_text(d), "Failed: Could not connect");
	d.state = DestState::Waiting;
	CHECK_STR(dest_state_text(d), "Waits for OBS's stream");
	d.state = DestState::Retrying;
	d.error = "";
	CHECK_STR(dest_state_text(d), "Could not connect, trying again");

	SessionInfo s;
	CHECK_STR(session_text(s), "Not sending. Nothing is running.");
	s.error = "No GPU encoder";
	CHECK_STR(session_text(s), "No GPU encoder");
	s.mode = Mode::Running;
	s.vertical = true;
	s.path = Path::Compose;
	s.size = {1080, 1920};
	s.fps = 30;
	s.encoder = "x264";
	CHECK_STR(session_text(s), "Running: 1080x1920, 30 fps, x264, picture composed from the program");
	s.path = Path::Canvas;
	CHECK_STR(session_text(s), "Running: 1080x1920, 30 fps, x264, own canvas ([V] scene)");
	s.vertical = false;
	CHECK_STR(session_text(s), "Running: only destinations of the normal picture");
	s.vertical = true;
	s.path = Path::Compose;
	s.notice = "Not applied yet: size. Press Stop, then Start";
	CHECK_STR(session_text(s), "Running: 1080x1920, 30 fps, x264, picture composed from the program. Not applied yet: size. Press Stop, then Start");
	s.mode = Mode::Idle;
	CHECK_STR(session_text(s), "No GPU encoder"); // a notice belongs to a running session only
	s.mode = Mode::Stopping;
	CHECK_STR(session_text(s), "Stopping");
	s.stop_note = "A server does not answer";
	CHECK_STR(session_text(s), "Stopping. A server does not answer");
	s.mode = Mode::Idle;
	CHECK_STR(session_text(s), "No GPU encoder"); // gone when the stop has ended

	d.state = DestState::Stopped;
	d.error = "Paused: OBS's own stream was dropping frames";
	CHECK_STR(dest_state_text(d), "Stopped: Paused: OBS's own stream was dropping frames");
}

static void test_rate_burst()
{
	// OBS sends 750 000 bytes per second (6000 kbps); the line can carry twice that. The line stalls for 3 s and the
	// backlog goes out at full speed: the burst must not become the reference of the healthy stream afterwards.
	for (int stall : {2, 3, 4}) {
		RateWatch r;
		r.set_limit((6000 + 128) * 125.0 * 1.15);
		uint64_t bytes = 0;
		for (int i = 0; i < 20; i++)
			r.feed(bytes += 750000);
		for (int i = 0; i < stall; i++)
			r.feed(bytes); // nothing goes out
		for (int i = 0; i < stall; i++)
			r.feed(bytes += 1500000); // the backlog, at double speed
		int after = 0; // the seconds of the stall and of the burst itself may be "low"; the healthy ones after it not
		for (int i = 0; i < 70; i++) {
			bytes += 750000;
			const bool l = r.feed(bytes);
			if (i >= 8)
				after += l;
		}
		CHECK_EQ(after, 0);
	}
	// without the limit the same burst makes the healthy stream "low" (what the limit is for)
	RateWatch free_run;
	uint64_t bytes = 0;
	for (int i = 0; i < 20; i++)
		free_run.feed(bytes += 750000);
	for (int i = 0; i < 3; i++)
		free_run.feed(bytes);
	for (int i = 0; i < 3; i++)
		free_run.feed(bytes += 1500000);
	int after = 0;
	for (int i = 0; i < 70; i++) {
		const bool l = free_run.feed(bytes += 750000);
		if (i >= 8)
			after += l;
	}
	CHECK(after > 0);
	// the real lowering is still seen with the limit
	RateWatch w;
	w.set_limit(850000);
	bytes = 0;
	for (int i = 0; i < 12; i++)
		CHECK(!w.feed(bytes += 750000));
	int seen = 0;
	for (int i = 0; i < 10; i++)
		seen += w.feed(bytes += 300000);
	CHECK(seen >= 5);
	w.reset(); // the limit is gone with the rest
	CHECK(!w.feed(1000));
}

static void test_retries()
{
	// a destination that was live: three refusals in a row end it, any other answer starts the count again
	int refusals = 0;
	refusals = next_refusals(refusals, true);
	refusals = next_refusals(refusals, true);
	CHECK(!retries_exhausted(false, true, true, true, 3, refusals));
	refusals = next_refusals(refusals, false); // a plain connect failure in between
	CHECK_EQ(refusals, 0);
	refusals = next_refusals(refusals, true);
	CHECK(!retries_exhausted(false, true, true, true, 9, refusals)); // 9 tries, but one refusal
	refusals = next_refusals(refusals, true);
	refusals = next_refusals(refusals, true);
	CHECK(retries_exhausted(false, true, true, true, 3, refusals));
	CHECK(!retries_exhausted(false, true, true, false, 50, refusals)); // the last answer was not a refusal
	// long outage with only connect failures: never given up while the session runs
	CHECK(!retries_exhausted(false, true, true, false, 1000, 0));
	// never live: Instagram 2 tries, others 8; an encoder retry 3
	CHECK(!retries_exhausted(false, false, true, false, 1, 0));
	CHECK(retries_exhausted(false, false, true, false, 2, 0));
	CHECK(!retries_exhausted(false, false, false, false, 7, 0));
	CHECK(retries_exhausted(false, false, false, false, 8, 0));
	CHECK(!retries_exhausted(true, true, true, false, 2, 0));
	CHECK(retries_exhausted(true, true, true, false, 3, 0));
}

static void test_lost_line()
{
	CHECK(lost_line(false, true, false, false, false)); // libobs reconnects
	CHECK(lost_line(true, false, false, true, false));  // it was live, waits for the next try of the plugin
	CHECK(lost_line(true, false, true, false, false));  // ... or that try is connecting
	CHECK(!lost_line(false, false, true, false, false)); // a first connect is not a lost line
	CHECK(!lost_line(true, false, false, false, false)); // live, or ended for good
	CHECK(!lost_line(true, false, false, true, true));   // an encoder error is not the line
}

// A destination that is gone for good must not switch the protection of OBS's own upload off for the rest of the session.
static void test_lost_line_limit()
{
	LostLineWatch w;
	for (int i = 0; i < LostLineWatch::kLostSeconds; i++)
		CHECK(w.feed(true, false, false));
	CHECK(!w.feed(true, false, false)); // 180 s without a line: ignored from now on
	for (int i = 0; i < 3600; i++)
		CHECK(!w.feed(true, false, false));
	// a server that accepts and then drops: 20 s live, then lost again
	for (int round = 0; round < 10; round++) {
		for (int i = 0; i < 20; i++)
			CHECK(!w.feed(false, true, false));
		CHECK(!w.feed(true, false, false));
	}
	// connected, but not live, is not steady
	for (int i = 0; i < 2 * LostLineWatch::kSteadySeconds; i++)
		CHECK(!w.feed(false, false, false));
	CHECK(!w.feed(true, false, false));
	// it is back for good: the next broken line counts again, with its whole time
	for (int i = 0; i < LostLineWatch::kSteadySeconds; i++)
		CHECK(!w.feed(false, true, false));
	for (int i = 0; i < LostLineWatch::kLostSeconds; i++)
		CHECK(w.feed(true, false, false));
	CHECK(!w.feed(true, false, false));

	// a flapping line adds its lost seconds up
	w.reset();
	int counted = 0;
	for (int i = 0; i < 100; i++) {
		for (int k = 0; k < 15; k++)
			counted += w.feed(true, false, false) ? 1 : 0;
		w.feed(false, true, false);
	}
	CHECK_EQ(counted, LostLineWatch::kLostSeconds);

	// OBS's own stream has no line either: it is the line of the PC, however long it takes, and the time starts after it
	w.reset();
	for (int i = 0; i < 1000; i++)
		CHECK(w.feed(true, false, true));
	for (int i = 0; i < LostLineWatch::kLostSeconds; i++)
		CHECK(w.feed(true, false, false));
	CHECK(!w.feed(true, false, false));
}

static void test_encoder_episodes()
{
	EncoderEpisodes e;
	e.started(0);
	e.started(1);
	CHECK(!e.failed(0));  // nothing was reported
	CHECK(e.failed(1u << 0)); // destination 1 reports the first failure
	CHECK(!e.failed(1u << 1)); // destination 2 reports the same one a moment later
	e.started(0);              // destination 1 runs again, after 1 s
	CHECK(!e.failed(1u << 1)); // destination 2 was held up by a slow line and reports only now: still the same failure
	e.started(1);
	CHECK(e.failed((1u << 0) | (1u << 1))); // both had been started again: the second failure, counted once
	CHECK(!e.failed(1u << 0));
	e.started(0);
	CHECK(e.failed((1u << 0) | (1u << 1))); // one late report and one of a new start in the same moment: a new failure
	e.started(7);
	CHECK(e.failed(1u << 7)); // the last destination has a bit too
}

static void test_half_rate_text()
{
	const std::string t30 = half_rate_text(30, true), t60 = half_rate_text(60, true), last = half_rate_text(30, false);
	CHECK(t30.find("(15 pictures per second)") != std::string::npos);
	CHECK(t60.find("(30 pictures per second)") != std::string::npos);
	CHECK(half_rate_text(60000.0 / 1001, true).find("(30 pictures per second)") != std::string::npos);
	CHECK(half_rate_text(25, true).find("(12.5 pictures per second)") != std::string::npos);
	CHECK(t30.find("two calm minutes") != std::string::npos);
	CHECK(last.find("calm") == std::string::npos && last.find("until you press Stop, then Start") != std::string::npos);
}

static void test_shed()
{
	ShedRecovery r;
	r.entered();
	CHECK(r.return_left());
	for (int i = 0; i < ShedRecovery::kCalmSeconds - 1; i++)
		CHECK(!r.feed(false));
	CHECK(!r.feed(true)); // pressure starts the count again
	for (int i = 0; i < ShedRecovery::kCalmSeconds - 1; i++)
		CHECK(!r.feed(false));
	CHECK(r.feed(false)); // 120 calm seconds: back to the full rate
	r.entered();
	CHECK(r.return_left());
	for (int i = 0; i < ShedRecovery::kCalmSeconds - 1; i++)
		CHECK(!r.feed(false));
	CHECK(r.feed(false)); // the second time
	r.entered();
	CHECK(!r.return_left()); // the third time it stays, and the window must not promise anything else
	for (int i = 0; i < 3 * ShedRecovery::kCalmSeconds; i++)
		CHECK(!r.feed(false)); // twice at most

	const uint64_t frame = 33333333;
	CHECK(!shed_debt_stale(1000 + frame, 1000, frame)); // the normal debt: one picture
	CHECK(!shed_debt_stale(1000 + 3 * frame, 1000, frame));
	CHECK(shed_debt_stale(1000 + 10ull * 1000000000ull, 1000, frame)); // the encoder stopped for 10 s
	CHECK(shed_debt_stale(500, 1000, frame));                           // time went back
}

static std::string row_of(const ntj_panel_state &p, uint32_t i)
{
	const ntj_panel_row &r = p.rows[i];
	return std::string(r.name) + "|" + r.state + "|" + r.detail + "|" + std::to_string(r.level);
}

static PanelFacts two_destinations(Mode mode, DestState first, DestState second)
{
	PanelFacts f;
	f.session.mode = mode;
	f.session.vertical = true;
	f.session.size = {1080, 1920};
	f.session.fps = 30;
	f.session.encoder = "x264 (software)";
	f.label[0].enabled = f.label[1].enabled = true;
	f.label[0].type = DestType::YouTube;
	f.label[1].name = "Church page";
	f.label[1].vertical = false;
	f.dest[0].state = first;
	f.dest[1].state = second;
	return f;
}

static void test_panel_idle()
{
	PanelFacts f;
	ntj_panel_state p = panel_state(f);
	CHECK(p.size == sizeof(p));
	CHECK_STR(p.headline, "Not sending");
	CHECK(p.level == NTJ_NEUTRAL && p.row_count == 0 && p.can_start == 1 && p.can_stop == 0);
	CHECK_STR(p.warning, "");
	CHECK_STR(p.summary, "");
	CHECK_STR(p.note, "Stills: nothing to report");

	f = two_destinations(Mode::Idle, DestState::Off, DestState::Off);
	f.label[1].name = "";
	f.label[1].type = DestType::Instagram;
	p = panel_state(f);
	CHECK(p.row_count == 2);
	CHECK_STR(row_of(p, 0), "YouTube|Ready|Vertical picture|0");
	CHECK_STR(row_of(p, 1), "Instagram|Ready|Normal picture|0");

	f.label[1].type = DestType::Other;
	f.stills = "Top picture: file not found";
	f.session.error = "No destination is switched on";
	p = panel_state(f);
	CHECK(p.level == NTJ_BAD && p.can_start == 1);
	CHECK_STR(p.headline, "Not sending");
	CHECK_STR(p.warning, "No destination is switched on");
	CHECK_STR(p.note, "Stills: Top picture: file not found");
	CHECK_STR(p.rows[1].name, "Destination 2");

	// switched off and left over from the session before: not listed while nothing runs
	f.label[1].enabled = false;
	f.dest[1].state = DestState::Failed;
	CHECK(panel_state(f).row_count == 1);
}

static void test_panel_running()
{
	PanelFacts f = two_destinations(Mode::Running, DestState::Live, DestState::Live);
	ntj_panel_state p = panel_state(f);
	CHECK_STR(p.headline, "LIVE");
	CHECK(p.level == NTJ_GOOD && p.can_start == 0 && p.can_stop == 1);
	CHECK_STR(p.summary, "1080x1920, 30 fps, x264 (software)");
	CHECK_STR(row_of(p, 0), "YouTube|Live|Vertical picture|1");

	// one is live, one is not: still "LIVE", as a warning
	f.dest[1].state = DestState::Failed;
	f.dest[1].error = "Could not connect";
	p = panel_state(f);
	CHECK_STR(p.headline, "LIVE");
	CHECK(p.level == NTJ_WARN);
	CHECK_STR(row_of(p, 1), "Church page|Failed|Could not connect|4");

	f.dest[1].state = DestState::Reconnecting;
	f.dest[1].attempt = 3;
	p = panel_state(f);
	CHECK(p.level == NTJ_WARN);
	CHECK_STR(row_of(p, 1), "Church page|Reconnecting|Connection lost, trying again (try 3)|3");

	// a notice alone is a warning too
	f.dest[1].state = DestState::Live;
	f.session.notice = "Not applied yet: size";
	p = panel_state(f);
	CHECK(p.level == NTJ_WARN);
	CHECK_STR(p.warning, "Not applied yet: size");

	// nobody is live: never "LIVE"
	f = two_destinations(Mode::Running, DestState::Connecting, DestState::Waiting);
	p = panel_state(f);
	CHECK_STR(p.headline, "Connecting");
	CHECK(p.level == NTJ_BUSY);
	CHECK_STR(row_of(p, 1), "Church page|Waits for OBS's stream|Normal picture|2");
	f.dest[0].state = DestState::Waiting;
	CHECK_STR(panel_state(f).headline, "Waiting");

	// OBS's stream ended while the session stays: nothing connects any more
	f = two_destinations(Mode::Running, DestState::Stopping, DestState::Stopped);
	CHECK_STR(panel_state(f).headline, "Stopping");
	CHECK(panel_state(f).level == NTJ_BUSY);
	f.dest[0].state = DestState::Stopped;
	CHECK_STR(panel_state(f).headline, "Not sending");
	CHECK(panel_state(f).level == NTJ_NEUTRAL && panel_state(f).can_stop == 1);
	f.dest[0].state = DestState::Reconnecting;
	p = panel_state(f);
	CHECK_STR(p.headline, "Reconnecting");
	CHECK(p.level == NTJ_WARN);
	f.dest[0].state = DestState::Retrying;
	p = panel_state(f);
	CHECK_STR(p.headline, "Not live");
	CHECK(p.level == NTJ_WARN);
	CHECK_STR(row_of(p, 0), "YouTube|Trying again|Could not connect|3");
	f.dest[0].state = f.dest[1].state = DestState::Failed;
	p = panel_state(f);
	CHECK_STR(p.headline, "Not sending");
	CHECK(p.level == NTJ_BAD && p.can_stop == 1);

	// stopped with a reason (the protection of the upload) is a warning; without one it is not
	f = two_destinations(Mode::Running, DestState::Live, DestState::Stopped);
	CHECK(panel_state(f).level == NTJ_GOOD);
	f.dest[1].error = "Paused";
	CHECK(panel_state(f).level == NTJ_WARN);

	// switched off while live but still ending: it is listed until it is off
	f = two_destinations(Mode::Running, DestState::Live, DestState::Stopping);
	f.label[1].enabled = false;
	CHECK(panel_state(f).row_count == 2);
	f.dest[1].state = DestState::Off;
	CHECK(panel_state(f).row_count == 1);

	f.session.vertical = false;
	CHECK_STR(panel_state(f).summary, "Only destinations of the normal picture");
}

// The label for the codec is only there while a destination is live, and it is the codec of its own encoder.
static void test_panel_codec()
{
	PanelFacts f = two_destinations(Mode::Running, DestState::Live, DestState::Live);
	f.label[2].enabled = true;
	f.dest[2].state = DestState::Live;
	f.dest[0].codec = "h264";
	f.dest[1].codec = "hevc";
	f.dest[2].codec = "av1";
	ntj_panel_state p = panel_state(f);
	CHECK(p.codecs[0].kind == NTJ_CODEC_H264 && p.codecs[1].kind == NTJ_CODEC_H265 && p.codecs[2].kind == NTJ_CODEC_OTHER);
	CHECK_STR(p.codecs[0].name, "H.264");
	CHECK_STR(p.codecs[1].name, "H.265");
	CHECK_STR(p.codecs[2].name, "AV1");
	CHECK(p.codecs[3].kind == NTJ_CODEC_NONE);

	for (DestState s : {DestState::Off, DestState::Waiting, DestState::Connecting, DestState::Reconnecting, DestState::Retrying,
			    DestState::Failed, DestState::Stopping, DestState::Stopped}) {
		f.dest[0].state = s;
		CHECK(panel_state(f).codecs[0].kind == NTJ_CODEC_NONE);
	}
	// a row that is not listed does not move the labels of the others
	f.label[0].enabled = false;
	f.dest[0].state = DestState::Off;
	p = panel_state(f);
	CHECK(p.row_count == 2 && p.codecs[0].kind == NTJ_CODEC_H265 && p.codecs[1].kind == NTJ_CODEC_OTHER);
}

static void test_panel_starting_stopping()
{
	PanelFacts f = two_destinations(Mode::Starting, DestState::Waiting, DestState::Waiting);
	ntj_panel_state p = panel_state(f);
	CHECK_STR(p.headline, "Starting");
	CHECK(p.level == NTJ_BUSY && p.can_start == 0 && p.can_stop == 1);
	f.session.mode = Mode::Stopping;
	f.session.stop_note = "A server does not answer";
	p = panel_state(f);
	CHECK_STR(p.headline, "Stopping");
	CHECK(p.level == NTJ_BUSY && p.can_start == 0 && p.can_stop == 0);
	CHECK_STR(p.warning, "A server does not answer");
	f.save_failed = true;
	p = panel_state(f);
	CHECK(p.level == NTJ_WARN);
	CHECK_STR(p.warning, "The settings cannot be saved (is the disk full?). A server does not answer");
}

static void test_panel_secrets()
{
	auto of = [](const std::string &server, const std::string &key) {
		std::vector<std::string> s;
		add_secrets(s, server, key);
		std::string all;
		for (const std::string &part : s)
			all += part + " ";
		return all;
	};
	CHECK_STR(of("", ""), "");
	CHECK_STR(of("", "k-1"), "k-1 ");
	CHECK_STR(of("rtmps://a.example.com:443/live2", "k-1"), "k-1 rtmps://a.example.com:443/live2 a.example.com ");
	CHECK_STR(of("rtmp://127.0.0.1/app", ""), "rtmp://127.0.0.1/app 127.0.0.1 ");
	CHECK_STR(of("rtmp://[2001:db8::1]:1935/a", ""), "rtmp://[2001:db8::1]:1935/a 2001:db8::1 ");
	CHECK_STR(of("rtmp://live/app", ""), "rtmp://live/app "); // "live" alone is a word of the texts
}

static void test_panel_private_and_long()
{
	PanelFacts f = two_destinations(Mode::Running, DestState::Failed, DestState::Retrying);
	f.secrets = {"abcd-efgh-ijkl", "rtmp://stream.example.com/app", "stream.example.com"};
	f.label[0].name = "key abcd-efgh-ijkl";
	f.dest[0].error = "No answer from stream.example.com";
	f.dest[1].error = "rtmp://other.example.net/x refused";
	f.stills = "cannot read C:\\Users\\someone\\top.png";
	f.session.notice = "bad key abcd-efgh-ijkl";
	f.session.encoder = "x264 (software)";
	const ntj_panel_state p = panel_state(f);
	const std::string all = std::string(p.headline) + p.summary + p.warning + p.note + row_of(p, 0) + row_of(p, 1);
	for (const char *secret : {"abcd-efgh-ijkl", "example.com", "example.net", "rtmp:", "Users"})
		CHECK(all.find(secret) == std::string::npos);
	CHECK_STR(p.rows[0].name, "key ***");
	CHECK_STR(p.rows[1].detail, "(hidden) refused");

	// texts longer than their field are cut and still end
	f.label[0].name = std::string(500, 'n');
	f.dest[0].error = std::string(5000, 'e');
	f.session.notice = std::string(5000, 'w');
	const ntj_panel_state q = panel_state(f);
	CHECK(std::string(q.rows[0].name).size() == sizeof(q.rows[0].name) - 1);
	CHECK(std::string(q.rows[0].detail).size() == sizeof(q.rows[0].detail) - 1);
	CHECK(std::string(q.warning).size() == sizeof(q.warning) - 1);

	// eight destinations fill the eight rows
	PanelFacts all_of_them;
	for (DestLabel &l : all_of_them.label)
		l.enabled = true;
	CHECK(panel_state(all_of_them).row_count == 8);
}

int main()
{
	test_panel_idle();
	test_panel_running();
	test_panel_codec();
	test_panel_starting_stopping();
	test_panel_secrets();
	test_panel_private_and_long();
	test_scene_matrix();
	test_scenes();
	test_path();
	test_divisor();
	test_size_and_encoder();
	test_fallback();
	test_encoder_settings();
	test_urls();
	test_keys_and_addresses();
	test_watches();
	test_rate_burst();
	test_retries();
	test_lost_line();
	test_lost_line_limit();
	test_encoder_episodes();
	test_half_rate_text();
	test_shed();
	test_redact();
	test_texts();
	std::printf("%d checks passed, %d failed\n", check::passes(), check::failures());
	return check::failures() ? 1 : 0;
}
