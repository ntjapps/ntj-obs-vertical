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

int main()
{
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
