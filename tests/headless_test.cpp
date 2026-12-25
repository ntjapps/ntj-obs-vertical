// Loads the built plugin into a real libobs (no window) and checks what it does and what it costs.
//
// Only the frontend of OBS is faked (tests/fake_frontend.cpp). The main output is 640x360 at 60 frames
// per second (see kMainW), the destinations are local RTMP receivers (ffmpeg), and what arrives is read back with
// ffprobe and ffmpeg.
//
// usage: headless_test <plugin.so> <plugin data dir> <scratch dir> [cpu|minimal|bare|canvas]
//   cpu      1920x1080 at 60, a moving camera picture, and a table of the processor use
//   minimal  load, open the settings, unload (to look for leaks)
//   bare     libobs and the test objects only, no plugin (what leaks without it)
#include <algorithm>
#include <arpa/inet.h>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <execinfo.h>
#include <signal.h>
#include <dlfcn.h>
#include <functional>
#include <map>
#include <mutex>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <obs.h>
#include <obs-avc.h>
#include <obs-frontend-api.h>
#include <util/base.h>
#include <util/bmem.h>
#include <util/platform.h>
#include <graphics/graphics.h>

#include "obs_bench.hpp"
#include "../src/doctor/doctor.hpp"
#include "../src/doctor/section.hpp"
#include "../src/layout.hpp"
#include "../src/logic.hpp"

extern "C" {
void fake_frontend_fire(int event);
void fake_frontend_menu(int index);
int fake_frontend_menu_count(void);
const char *fake_frontend_menu_name(int index);
void fake_frontend_save(bool saving, obs_data_t *data);
int fake_frontend_event_callbacks(void);
void fake_frontend_set_profile_path(const char *path);
void fake_frontend_set_scene(const char *name);
void fake_frontend_set_stream(obs_output_t *output, bool active);
void fake_frontend_set_service(obs_service_t *service);
int fake_frontend_opened_properties(char *name, int size);
obs_source_t *fake_frontend_opened_source(void);
void fake_frontend_release_source(void);
void fake_frontend_set_reset_video(void (*fn)(void));
void fake_frontend_set_dock_log(void (*fn)(const char *));
void fake_frontend_use_dock_id(const char *id);
int fake_frontend_dock_count(void);
void *fake_frontend_dock(int index, char *text, int size);
int fake_frontend_dock_errors(void);
}

struct NtjVerticalDebug {
	int canvases, encoders, outputs;
	unsigned long long cb_avg_ns, cb_max_ns, compose_avg_ns, dropped, lock_failed, cb_count;
};

// The main output of the functional steps. OBS draws and encodes it in software here, and at 1280x720 that alone took most of
// the 2 processors of the container: on a machine with less, the first pictures came after the plugin's limit of 12 s and the
// steps failed for the machine, not for a fault. A quarter of the pixels has the same shape (the same layout, zoom and matrix of
// the vertical picture, which stays at 720x1280) and the same 60 frames per second (the divisor of 2). What a real size costs is
// the subject of the cost table.
static constexpr int kMainW = 640, kMainH = 360;

static int g_pass = 0, g_fail = 0;
static void note(const char *fmt, ...)
{
	if (!*fmt)
		return;
	va_list args;
	va_start(args, fmt);
	std::vprintf(fmt, args);
	va_end(args);
}
#define CHECK(cond, ...)                                                              \
	do {                                                                          \
		if (cond) {                                                           \
			g_pass++;                                                     \
		} else {                                                              \
			g_fail++;                                                     \
			std::printf("FAIL line %d: %s  ", __LINE__, #cond);           \
			note("" __VA_ARGS__);                                         \
			std::printf("\n");                                            \
		}                                                                     \
	} while (0)

// NTJ_STOP_AFTER=n ends the run (with the shutdown) at the start of step n + 1: to find what leaks.
static int g_steps = 0;
static std::function<void()> g_stop_here;
static void step(const char *s)
{
	std::printf("--- %s\n", s);
	std::fflush(stdout);
	const char *limit = std::getenv("NTJ_STOP_AFTER");
	if (limit && g_stop_here && ++g_steps > std::atoi(limit)) {
		auto f = g_stop_here;
		g_stop_here = nullptr; // finish() makes a step of its own
		f();
	}
}

// ------------------------------------------------------------------ threads of OBS
//
// The RTMP output of OBS connects on a thread that detaches itself at its end, and a stop of the output joins that thread. Both at
// once is a use of freed memory in the C library, which crashes only now and then. These two stand before those of the C library
// for the whole process and count every such case, so that a test does not depend on the crash.
// Threads are told apart by the number that the kernel gives them, not by their pthread_t: as soon as a join is done, before
// this code gets to run again, the next thread can have the same pthread_t. OBS does exactly that in every connect (it joins one helper
// thread and detaches another), so with several connects at once such a thread was taken for one that is still being joined.
static std::atomic<int> g_joined_now[64];
static std::atomic<int> g_joins{0}, g_self_detached{0}, g_detached_in_join{0};
template <typename F> static F libc_function(const char *name)
{
	return reinterpret_cast<F>(dlsym(RTLD_NEXT, name));
}
extern "C" int pthread_join(pthread_t t, void **result)
{
	static const auto real = libc_function<int (*)(pthread_t, void **)>("pthread_join");
	std::atomic<int> *slot = nullptr;
	const int id = pthread_gettid_np(t); // -1: it has ended already and cannot detach itself any more
	for (auto &j : g_joined_now) {
		int none = 0;
		if (id > 0 && j.compare_exchange_strong(none, id)) {
			slot = &j;
			break;
		}
	}
	g_joins++;
	const int r = real(t, result);
	if (slot)
		*slot = 0;
	return r;
}
extern "C" int pthread_detach(pthread_t t) noexcept
{
	static const auto real = libc_function<int (*)(pthread_t) noexcept>("pthread_detach");
	if (pthread_equal(t, pthread_self()))
		g_self_detached++;
	const int id = pthread_gettid_np(t);
	for (auto &j : g_joined_now) {
		if (id > 0 && j == id) {
			g_detached_in_join++;
			char name[32] = "";
			pthread_getname_np(t, name, sizeof(name));
			std::printf("    the thread '%s' is detached while it is being joined\n", name);
		}
	}
	return real(t);
}

// ------------------------------------------------------------------ packets that OBS loses
//
// When a server goes away and bytes of it are still waiting to be read, the RTMP output of OBS (32.1, 33.0.3) fails to read them and gives
// up without releasing the packet that it was about to send (send_packet in rtmp-stream.c): one packet per broken line, now and then.
// The last check must not take it for a leak of the plugin, nor hide one behind it. So these three stand before those of libobs and
// note which packets the RTMP output has taken and not given back. Only calls out of obs-outputs.so count.
static std::mutex g_packets_mx;
static std::map<void *, long> g_rtmp_packets; // the data of a packet, and how often the RTMP outputs hold it
static std::atomic<long> g_rtmp_read_failed{0};
static bool from_rtmp_output(void *caller)
{
	Dl_info i = {};
	return dladdr(caller, &i) && i.dli_fname && std::strstr(i.dli_fname, "/obs-outputs.so");
}
static void packet_taken(void *caller, const struct encoder_packet *p)
{
	if (!p->data || !from_rtmp_output(caller))
		return;
	std::lock_guard<std::mutex> lk(g_packets_mx);
	g_rtmp_packets[p->data]++;
}
extern "C" void obs_parse_avc_packet(struct encoder_packet *out, const struct encoder_packet *src)
{
	static const auto real = libc_function<decltype(&obs_parse_avc_packet)>("obs_parse_avc_packet");
	real(out, src);
	packet_taken(__builtin_return_address(0), out);
}
extern "C" void obs_encoder_packet_ref(struct encoder_packet *dst, struct encoder_packet *src)
{
	static const auto real = libc_function<decltype(&obs_encoder_packet_ref)>("obs_encoder_packet_ref");
	real(dst, src);
	packet_taken(__builtin_return_address(0), dst);
}
extern "C" void obs_encoder_packet_release(struct encoder_packet *p)
{
	static const auto real = libc_function<decltype(&obs_encoder_packet_release)>("obs_encoder_packet_release");
	if (p && p->data && from_rtmp_output(__builtin_return_address(0))) {
		std::lock_guard<std::mutex> lk(g_packets_mx);
		auto i = g_rtmp_packets.find(p->data);
		if (i != g_rtmp_packets.end() && --i->second == 0)
			g_rtmp_packets.erase(i);
	}
	real(p);
}

// ------------------------------------------------------------------ log

static std::mutex g_log_mx;
static std::vector<std::string> g_log;
static void log_handler(int level, const char *fmt, va_list args, void *)
{
	char buf[4096];
	vsnprintf(buf, sizeof(buf), fmt, args);
	{
		std::lock_guard<std::mutex> lk(g_log_mx);
		g_log.push_back(buf);
	}
	if (std::strstr(buf, "RTMP_ReadPacket error"))
		g_rtmp_read_failed++;
	if (level <= LOG_WARNING || std::strstr(buf, "ntj-obs-vertical") || std::strstr(buf, "fps_num"))
		std::printf("    [obs] %s\n", buf);
}
static bool log_contains(const std::string &needle)
{
	std::lock_guard<std::mutex> lk(g_log_mx);
	for (auto &l : g_log) {
		if (l.find(needle) != std::string::npos)
			return true;
	}
	return false;
}

// ------------------------------------------------------------------ test pattern source

struct Pattern {
	bool bands = true;
	uint32_t color = 0xFFFFFFFF;
};
static const uint32_t kBands[8] = {0xFF0000FF, 0xFF00FF00, 0xFFFF0000, 0xFF00FFFF,
				   0xFFFFFF00, 0xFFFF00FF, 0xFFFFFFFF, 0xFF404040}; // 0xAABBGGRR
static const uint8_t kBandRgb[8][3] = {{255, 0, 0},   {0, 255, 0},   {0, 0, 255},     {255, 255, 0},
				       {0, 255, 255}, {255, 0, 255}, {255, 255, 255}, {64, 64, 64}};

static const char *pattern_name(void *) { return "test pattern"; }
static void *pattern_create(obs_data_t *s, obs_source_t *)
{
	auto *p = new Pattern;
	p->bands = std::strcmp(obs_data_get_string(s, "mode"), "solid") != 0;
	p->color = (uint32_t)obs_data_get_int(s, "color");
	return p;
}
static void pattern_destroy(void *d) { delete (Pattern *)d; }
static uint32_t pattern_size(void *)
{
	obs_video_info ovi;
	obs_get_video_info(&ovi);
	return ovi.base_width;
}
static uint32_t pattern_height(void *)
{
	obs_video_info ovi;
	obs_get_video_info(&ovi);
	return ovi.base_height;
}
static void pattern_render(void *d, gs_effect_t *)
{
	auto *p = (Pattern *)d;
	obs_video_info ovi;
	obs_get_video_info(&ovi);
	gs_effect_t *solid = obs_get_base_effect(OBS_EFFECT_SOLID);
	gs_eparam_t *color = gs_effect_get_param_by_name(solid, "color");
	gs_technique_t *tech = gs_effect_get_technique(solid, "Solid");
	const int n = p->bands ? 8 : 1;
	const float w = (float)ovi.base_width / n;
	gs_technique_begin(tech);
	gs_technique_begin_pass(tech, 0);
	for (int i = 0; i < n; i++) {
		struct vec4 c;
		vec4_from_rgba(&c, p->bands ? kBands[i] : p->color);
		gs_effect_set_vec4(color, &c);
		gs_matrix_push();
		gs_matrix_translate3f(w * i, 0, 0);
		gs_draw_sprite(nullptr, 0, (uint32_t)std::ceil(w), ovi.base_height);
		gs_matrix_pop();
	}
	gs_technique_end_pass(tech);
	gs_technique_end(tech);
}

// An encoder that cannot be made, to see what the plugin does with it.
static const char *broken_name(void *) { return "broken"; }
static void *broken_create(obs_data_t *, obs_encoder_t *) { return nullptr; }
static void broken_destroy(void *) {}

static void register_test_types()
{
	obs_source_info pat = {};
	pat.id = "ntj_test_pattern";
	pat.type = OBS_SOURCE_TYPE_INPUT;
	pat.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW;
	pat.get_name = pattern_name;
	pat.create = pattern_create;
	pat.destroy = pattern_destroy;
	pat.get_width = pattern_size;
	pat.get_height = pattern_height;
	pat.video_render = pattern_render;
	obs_register_source(&pat);

	obs_encoder_info broken = {};
	broken.id = "obs_qsv11_soft_v2";
	broken.type = OBS_ENCODER_VIDEO;
	broken.codec = "h264";
	broken.get_name = broken_name;
	broken.create = broken_create;
	broken.destroy = broken_destroy;
	broken.encode = [](void *, struct encoder_frame *, struct encoder_packet *, bool *) { return false; };
	obs_register_encoder(&broken);
}

// ------------------------------------------------------------------ helpers

static bool wait_until(const std::function<bool()> &f, int timeout_ms)
{
	auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (std::chrono::steady_clock::now() < end) {
		if (f())
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	return f();
}
static void sleep_s(double s)
{
	std::this_thread::sleep_for(std::chrono::milliseconds((int)(s * 1000)));
}

static std::string run(const std::string &cmd)
{
	std::string out;
	FILE *f = popen(cmd.c_str(), "r");
	if (!f)
		return out;
	char buf[4096];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		out.append(buf, n);
	pclose(f);
	return out;
}
static std::vector<uint8_t> run_bytes(const std::string &cmd)
{
	std::vector<uint8_t> out;
	FILE *f = popen(cmd.c_str(), "r");
	if (!f)
		return out;
	uint8_t buf[65536];
	size_t n;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		out.insert(out.end(), buf, buf + n);
	pclose(f);
	return out;
}
static std::string field(const std::string &text, const std::string &key)
{
	size_t p = text.find(key + "=");
	if (p == std::string::npos)
		return "";
	size_t e = text.find('\n', p);
	return text.substr(p + key.size() + 1, e == std::string::npos ? std::string::npos : e - p - key.size() - 1);
}

struct Probe {
	int w = 0, h = 0;
	double fps = 0;
	std::string codec, acodec;
	int rate = 0;
	double duration = 0;
};
static Probe probe(const std::string &file)
{
	Probe p;
	std::string v = run("ffprobe -v error -select_streams v:0 -show_entries stream=width,height,avg_frame_rate,codec_name "
			    "-of default=nw=1 '" + file + "'");
	p.w = std::atoi(field(v, "width").c_str());
	p.h = std::atoi(field(v, "height").c_str());
	p.codec = field(v, "codec_name");
	std::string fr = field(v, "avg_frame_rate");
	double a = std::atof(fr.c_str()), b = 1;
	size_t slash = fr.find('/');
	if (slash != std::string::npos)
		b = std::atof(fr.c_str() + slash + 1);
	p.fps = b > 0 ? a / b : 0;
	std::string au = run("ffprobe -v error -select_streams a:0 -show_entries stream=codec_name,sample_rate -of default=nw=1 '" +
			     file + "'");
	p.acodec = field(au, "codec_name");
	p.rate = std::atoi(field(au, "sample_rate").c_str());
	std::string d = run("ffprobe -v error -show_entries format=duration -of default=nw=1 '" + file + "'");
	p.duration = std::atof(field(d, "duration").c_str());
	return p;
}

struct Image {
	int w = 0, h = 0;
	std::vector<uint8_t> rgb;
	bool ok() const { return w > 0 && rgb.size() == (size_t)w * h * 3; }
	const uint8_t *at(int x, int y) const { return &rgb[((size_t)y * w + x) * 3]; }
};
static Image grab(const std::string &file, double t, const Probe &p)
{
	Image img;
	img.w = p.w;
	img.h = p.h;
	char cmd[1024];
	std::snprintf(cmd, sizeof(cmd),
		      "ffmpeg -v error -ss %.2f -i '%s' -frames:v 1 -f rawvideo -pix_fmt rgb24 pipe:1", t, file.c_str());
	img.rgb = run_bytes(cmd);
	return img;
}
static bool is_color(const Image &img, int x, int y, int r, int g, int b, int tol = 48)
{
	if (!img.ok() || x < 0 || y < 0 || x >= img.w || y >= img.h)
		return false;
	const uint8_t *p = img.at(x, y);
	return std::abs(p[0] - r) <= tol && std::abs(p[1] - g) <= tol && std::abs(p[2] - b) <= tol;
}
static std::string pix(const Image &img, int x, int y)
{
	if (!img.ok() || x < 0 || y < 0 || x >= img.w || y >= img.h)
		return "(none)";
	const uint8_t *p = img.at(x, y);
	char b[64];
	std::snprintf(b, sizeof(b), "(%d,%d,%d)", p[0], p[1], p[2]);
	return b;
}
#define IS_COLOR(img, x, y, r, g, b) CHECK(is_color(img, x, y, r, g, b), "at %d,%d is %s", (int)(x), (int)(y), pix(img, x, y).c_str())

static std::string thread_names()
{
	std::string out;
	if (DIR *d = opendir("/proc/self/task")) {
		while (dirent *e = readdir(d)) {
			if (e->d_name[0] == '.')
				continue;
			if (FILE *f = std::fopen((std::string("/proc/self/task/") + e->d_name + "/comm").c_str(), "r")) {
				char buf[64] = {};
				if (std::fgets(buf, sizeof(buf), f)) {
					std::string n = buf;
					while (!n.empty() && n.back() == '\n')
						n.pop_back();
					out += n + ",";
				}
				std::fclose(f);
			}
		}
		closedir(d);
	}
	return out;
}

// Threads of the process. GLib's two (gmain, pool-spawner) are not ours: os_inhibit_sleep_create starts them
// through D-Bus on Linux, and they stay for the life of the process.
static int thread_count()
{
	int n = 0;
	if (DIR *d = opendir("/proc/self/task")) {
		while (dirent *e = readdir(d)) {
			if (e->d_name[0] == '.')
				continue;
			std::string name;
			if (FILE *f = std::fopen((std::string("/proc/self/task/") + e->d_name + "/comm").c_str(), "r")) {
				char buf[64] = {};
				if (std::fgets(buf, sizeof(buf), f))
					name = buf;
				std::fclose(f);
			}
			if (name.rfind("gmain", 0) == 0 || name.rfind("pool-spawner", 0) == 0 ||
			    name.rfind("headles:disk", 0) == 0)
				continue;
			n++;
		}
		closedir(d);
	}
	return n;
}

static int count_encoders(obs_encoder_type type)
{
	struct Ctx {
		obs_encoder_type type;
		int n;
	} ctx = {type, 0};
	obs_enum_encoders(
		[](void *p, obs_encoder_t *e) {
			auto *c = (Ctx *)p;
			if (obs_encoder_get_type(e) == c->type)
				c->n++;
			return true;
		},
		&ctx);
	return ctx.n;
}

static void (*g_debug_fn)(NtjVerticalDebug *) = nullptr;
static void (*g_shed_fn)(int) = nullptr;
static void (*g_load_fn)(int) = nullptr; // what the PC guard sees: -1 measured, 0 fast enough, 1 OBS's encoders skip
static void (*g_mark_bad_fn)(const char *) = nullptr;
static int (*g_restart_fn)() = nullptr;
static NtjVerticalDebug debug()
{
	NtjVerticalDebug d = {};
	if (g_debug_fn)
		g_debug_fn(&d);
	return d;
}

// The delay of the plugin: from the callback that got a picture to the packet that holds it. An output of
// our own listens to the vertical video encoder (the plugin keeps when each callback came).
static unsigned long long (*g_cb_time_fn)(unsigned long long, unsigned long long) = nullptr;
struct DelayProbe {
	std::mutex mx;
	std::vector<double> ms;
	unsigned long long unknown = 0;
	unsigned long long frame_ns = 33333333;
	bool wanted = false;
};
static DelayProbe g_probe;
static void probe_packet(void *, encoder_packet *pkt)
{
	const uint64_t now = os_gettime_ns();
	if (pkt->type != OBS_ENCODER_VIDEO || !g_cb_time_fn)
		return;
	const unsigned long long t = g_cb_time_fn((unsigned long long)pkt->dts_usec * 1000ULL, g_probe.frame_ns);
	std::lock_guard<std::mutex> lk(g_probe.mx);
	if (t && now > t)
		g_probe.ms.push_back((now - t) / 1e6);
	else
		g_probe.unknown++;
}
static void register_probe_output()
{
	obs_output_info out = {};
	out.id = "ntj_delay_probe";
	out.flags = OBS_OUTPUT_VIDEO | OBS_OUTPUT_ENCODED;
	out.get_name = [](void *) { return "delay probe"; };
	out.create = [](obs_data_t *, obs_output_t *o) -> void * { return o; };
	out.destroy = [](void *) {};
	out.start = [](void *d) -> bool {
		obs_output_t *o = (obs_output_t *)d;
		return obs_output_can_begin_data_capture(o, 0) && obs_output_initialize_encoders(o, 0) &&
		       obs_output_begin_data_capture(o, 0);
	};
	out.stop = [](void *d, uint64_t) { obs_output_end_data_capture((obs_output_t *)d); };
	out.encoded_packet = probe_packet;
	obs_register_output(&out);
}

// Something else that uses the AAC encoder of OBS's stream, so that it stays active. A late connect finds it active then. If
// it is not, libobs (32 and 33) pairs the two idle encoders and never lets go of the pair when the encoders were shut down
// meanwhile: 4 small allocations of libobs, not of the plugin, that would hide a real leak in the last check.
static void register_audio_user()
{
	obs_output_info out = {};
	out.id = "ntj_test_audio_user";
	out.flags = OBS_OUTPUT_AUDIO | OBS_OUTPUT_ENCODED;
	out.get_name = [](void *) { return "audio user"; };
	out.create = [](obs_data_t *, obs_output_t *o) -> void * { return o; };
	out.destroy = [](void *) {};
	out.start = [](void *d) -> bool {
		obs_output_t *o = (obs_output_t *)d;
		return obs_output_can_begin_data_capture(o, 0) && obs_output_initialize_encoders(o, 0) &&
		       obs_output_begin_data_capture(o, 0);
	};
	out.stop = [](void *d, uint64_t) { obs_output_end_data_capture((obs_output_t *)d); };
	out.encoded_packet = [](void *, encoder_packet *) {};
	obs_register_output(&out);
}

static obs_output_t *g_probe_output = nullptr;
static bool probe_start(double fps)
{
	obs_encoder_t *venc = nullptr;
	obs_enum_encoders(
		[](void *p, obs_encoder_t *e) {
			if (obs_encoder_get_type(e) == OBS_ENCODER_VIDEO && std::string(obs_encoder_get_name(e)) == "ntj vertical video")
				*(obs_encoder_t **)p = obs_encoder_get_ref(e);
			return true;
		},
		&venc);
	if (!venc)
		return false;
	{
		std::lock_guard<std::mutex> lk(g_probe.mx);
		g_probe.ms.clear();
		g_probe.unknown = 0;
		g_probe.frame_ns = (unsigned long long)(1e9 / fps);
	}
	g_probe_output = obs_output_create("ntj_delay_probe", "delay probe", nullptr, nullptr);
	obs_output_set_video_encoder(g_probe_output, venc);
	obs_encoder_release(venc);
	return obs_output_start(g_probe_output);
}
// median and worst in ms, and how many packets were timed
static bool probe_stop(double &median, double &worst, size_t &n)
{
	if (!g_probe_output)
		return false;
	obs_output_stop(g_probe_output);
	for (int i = 0; i < 100 && obs_output_active(g_probe_output); i++)
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	obs_output_release(g_probe_output);
	g_probe_output = nullptr;
	std::lock_guard<std::mutex> lk(g_probe.mx);
	std::vector<double> v = g_probe.ms;
	n = v.size();
	if (v.empty())
		return false;
	std::sort(v.begin(), v.end());
	median = v[v.size() / 2];
	worst = v.back();
	return true;
}

static obs_source_t *g_picture = nullptr; // the settings source of the plugin, as OBS's window would get it

static std::string prop_text(const char *name)
{
	obs_properties_t *props = obs_source_properties(g_picture);
	obs_property_t *p = obs_properties_get(props, name);
	std::string t = p ? obs_property_description(p) : "(no such property)";
	obs_properties_destroy(props);
	return t;
}
static std::string status() { return prop_text("status"); }
static std::string dest_state(int i) { return prop_text(("dest" + std::to_string(i) + "_state").c_str()); }

static void apply(const std::function<void(obs_data_t *)> &fn)
{
	obs_data_t *d = obs_data_create();
	fn(d);
	obs_source_update(g_picture, d);
	obs_data_release(d);
}
static void set_dest(int i, bool vertical, const std::string &server, const std::string &key, bool enabled = true,
		     const char *type = "other")
{
	apply([&](obs_data_t *d) {
		std::string p = "dest" + std::to_string(i) + "_";
		obs_data_set_string(d, (p + "type").c_str(), type);
		obs_data_set_bool(d, (p + "enabled").c_str(), enabled);
		obs_data_set_string(d, (p + "name").c_str(), ("Test " + std::to_string(i)).c_str());
		obs_data_set_string(d, (p + "picture").c_str(), vertical ? "vertical" : "normal");
		obs_data_set_string(d, (p + "server").c_str(), server.c_str());
		obs_data_set_string(d, (p + "key").c_str(), key.c_str());
	});
}
static void clear_dests()
{
	apply([&](obs_data_t *d) {
		for (int i = 1; i <= 8; i++)
			obs_data_set_bool(d, ("dest" + std::to_string(i) + "_enabled").c_str(), false);
	});
}

static std::string g_dir;
static int g_port = 19350;
static int next_port() { return g_port++; }

// A server that takes the connection and never answers: an output stays inside its connect attempt, which nobody can interrupt.
class SilentServer {
	int fd = -1, port;

public:
	SilentServer() : SilentServer(next_port()) {}
	explicit SilentServer(int on_port) : port(on_port)
	{
		fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
		const int one = 1; // connections of a server that was there before may still be closing
		if (fd >= 0)
			setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
		sockaddr_in a = {};
		a.sin_family = AF_INET;
		a.sin_port = htons((uint16_t)port);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (fd >= 0 && (bind(fd, (sockaddr *)&a, sizeof(a)) != 0 || listen(fd, 8) != 0)) {
			::close(fd);
			fd = -1;
		}
	}
	SilentServer(const SilentServer &) = delete;
	SilentServer &operator=(const SilentServer &) = delete;
	~SilentServer() { close(); }
	bool ok() const { return fd >= 0; }
	std::string url() const { return "rtmp://127.0.0.1:" + std::to_string(port) + "/live"; }
	void close() // ends the connect attempts
	{
		if (fd >= 0)
			::close(fd);
		fd = -1;
	}
};

// A server that takes the connection but answers only when it is told to: from then on it passes everything between the
// output and a real receiver. A connect attempt that the plugin cannot interrupt succeeds late.
class LateServer {
	int fd = -1, port = next_port(), up_port;
	std::atomic<bool> answering{false}, quit{false};
	std::thread worker;

	static void addr_of(sockaddr_in &a, int p)
	{
		a = {};
		a.sin_family = AF_INET;
		a.sin_port = htons((uint16_t)p);
		a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	}
	// everything that has come on one side goes out on the other; false when that side has ended
	static bool pass(int from, int to)
	{
		char buf[16384];
		const ssize_t n = recv(from, buf, sizeof(buf), 0);
		for (ssize_t done = 0; done < n;) {
			const ssize_t w = send(to, buf + done, (size_t)(n - done), MSG_NOSIGNAL);
			if (w <= 0)
				return false;
			done += w;
		}
		return n > 0;
	}
	void loop()
	{
		pollfd l = {fd, POLLIN, 0};
		while (!quit && poll(&l, 1, 50) <= 0) {
		}
		const int in = quit ? -1 : accept(fd, nullptr, nullptr);
		while (in >= 0 && !quit && !answering)
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		int out = -1;
		if (in >= 0 && !quit) {
			sockaddr_in a;
			addr_of(a, up_port);
			out = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
			if (out >= 0 && connect(out, (sockaddr *)&a, sizeof(a)) == 0) {
				pollfd p[2] = {{in, POLLIN, 0}, {out, POLLIN, 0}};
				for (bool open = true; open && !quit;) {
					if (poll(p, 2, 50) <= 0)
						continue;
					if (p[0].revents)
						open = pass(in, out);
					if (open && p[1].revents)
						open = pass(out, in);
				}
			}
		}
		if (out >= 0)
			::close(out);
		if (in >= 0)
			::close(in);
	}

public:
	explicit LateServer(int receiver_port) : up_port(receiver_port)
	{
		sockaddr_in a;
		addr_of(a, port);
		fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
		if (fd >= 0 && (bind(fd, (sockaddr *)&a, sizeof(a)) != 0 || listen(fd, 1) != 0)) {
			::close(fd);
			fd = -1;
		}
		if (fd >= 0)
			worker = std::thread([this] { loop(); });
	}
	LateServer(const LateServer &) = delete;
	LateServer &operator=(const LateServer &) = delete;
	~LateServer() { close(); }
	bool ok() const { return fd >= 0; }
	std::string url() const { return "rtmp://127.0.0.1:" + std::to_string(port) + "/live"; }
	void answer() { answering = true; }
	void close()
	{
		quit = true;
		if (worker.joinable())
			worker.join();
		if (fd >= 0)
			::close(fd);
		fd = -1;
	}
};

// OBS runs tasks for its window on the thread of the window: at once when it is asked on that thread. Here that is the thread of
// the test; what other threads ask for runs when it calls run_ui_tasks.
static const std::thread::id g_ui_thread = std::this_thread::get_id();
static std::mutex g_ui_mx;
static std::vector<std::pair<obs_task_t, void *>> g_ui_tasks;
static void queue_ui_task(obs_task_t task, void *param, bool)
{
	if (std::this_thread::get_id() == g_ui_thread) {
		task(param);
		return;
	}
	std::lock_guard<std::mutex> lk(g_ui_mx);
	g_ui_tasks.push_back({task, param});
}
static void run_ui_tasks()
{
	std::vector<std::pair<obs_task_t, void *>> now;
	{
		std::lock_guard<std::mutex> lk(g_ui_mx);
		now.swap(g_ui_tasks);
	}
	for (auto &t : now)
		t.first(t.second);
}

// What OBS does right after PROFILE_CHANGING: it sets the size of the new profile. Not possible while its video is in use.
static int reset_main_size(uint32_t w, uint32_t h)
{
	obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi))
		return OBS_VIDEO_FAIL;
	ovi.base_width = ovi.output_width = w;
	ovi.base_height = ovi.output_height = h;
	return obs_reset_video(&ovi);
}

static bool main_size_is(uint32_t w, uint32_t h)
{
	obs_video_info now = {};
	return obs_get_video_info(&now) && now.output_width == w && now.output_height == h;
}
// OBS's own ResetVideo, for a profile with 480x272: how often it was asked for, and what came of it
static int g_resets_asked = 0, g_reset_code = OBS_VIDEO_FAIL;
static void reset_for_profile()
{
	g_resets_asked++;
	g_reset_code = reset_main_size(480, 272);
}
static double seconds_of(const std::function<void()> &f)
{
	const auto t0 = std::chrono::steady_clock::now();
	f();
	return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// The pictures that the first destination has sent.
static int pictures_sent()
{
	int n = 0;
	obs_enum_outputs(
		[](void *p, obs_output_t *o) {
			const char *name = obs_output_get_name(o);
			if (name && std::strcmp(name, "ntj vertical 1") == 0)
				*(int *)p = obs_output_get_total_frames(o);
			return true;
		},
		&n);
	return n;
}
// Seconds of clock time say nothing about what has been sent: on a slow PC the encoder of the [V] canvas is behind, and the longer it
// runs the more (every picture is encoded, none is left out). Waits until the pictures of this moment and of `more` seconds after
// it have gone out. The count begins after `started`, so it cannot be reached too early.
static bool sent_beyond_now(std::chrono::steady_clock::time_point started, double more, int fps = 30)
{
	const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
	const int needed = (int)std::ceil((now + more) * fps);
	const double took = seconds_of([&] { wait_until([&] { return pictures_sent() >= needed; }, 180000); });
	std::printf("    %.1f s after the start: %d pictures sent %.1f s later, %d needed\n", now, pictures_sent(), took, needed);
	return pictures_sent() >= needed;
}

static void toggle() { fake_frontend_menu(1); }
static bool idle() { return status().rfind("Not sending", 0) == 0; }
static bool running() { return status().rfind("Running", 0) == 0; }

// A stand-in for OBS's own stream: x264 and AAC, and an output of the frontend that carries them.
// The processor of the whole machine (this file is also run on a PC that other jobs use): busy cores since the last call.
struct HostLoad {
	unsigned long long busy = 0, total = 0;
	static HostLoad read()
	{
		HostLoad h;
		std::FILE *f = std::fopen("/proc/stat", "r");
		if (!f)
			return h;
		unsigned long long v[10] = {0};
		if (std::fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5],
				&v[6], &v[7], &v[8], &v[9]) >= 8) {
			for (int i = 0; i < 8; i++)
				h.total += v[i];
			h.busy = h.total - v[3] - v[4]; // not idle, not waiting for the disk
		}
		std::fclose(f);
		return h;
	}
	// busy cores between two readings (all programs on the machine, ours included)
	static double cores(const HostLoad &a, const HostLoad &b)
	{
		if (b.total <= a.total)
			return 0;
		return (double)(b.busy - a.busy) / (double)(b.total - a.total) * (double)std::thread::hardware_concurrency();
	}
};

// The output that the fake frontend hands out as OBS's own stream. It is never started; the tests set its dropped frames.
static std::atomic<int> g_main_dropped{0};
static void register_main_output()
{
	obs_output_info out = {};
	out.id = "ntj_test_main_output";
	out.flags = OBS_OUTPUT_AV | OBS_OUTPUT_ENCODED | OBS_OUTPUT_SERVICE;
	out.protocols = "RTMP";
	out.get_name = [](void *) { return "stand-in for OBS's stream"; };
	out.create = [](obs_data_t *, obs_output_t *o) -> void * { return o; };
	out.destroy = [](void *) {};
	out.start = [](void *) { return false; };
	out.stop = [](void *, uint64_t) {};
	out.encoded_packet = [](void *, encoder_packet *) {};
	out.get_dropped_frames = [](void *) { return g_main_dropped.load(); };
	obs_register_output(&out);
}

// OBS's stream, the drawing in software and the vertical picture together need most of the 2 processors of the container.
// On a machine that has less to give, the plugin's PC guard does what it must (half the pictures, then it stops the vertical
// picture), and every step that needs a destination to stay live fails, whatever it looks at. Those steps are not about
// the speed of the machine, so while this stream runs the guard is told that the PC is fast enough. The guard itself is tested
// by a step of its own, with a load that is told to it as well, so that a fault in it shows on every machine. For the same
// reason the preset is superfast (it has B-frames, like the veryfast of a real stream). The cost table measures the machine:
// it takes veryfast and the real guard.
struct MainStream {
	std::unique_ptr<bench::MainStream> stream;
	obs_output_t *output = nullptr;
	obs_service_t *service = nullptr;
	// key: the stream key of OBS's own service (a made-up one)
	bool start(const char *key = nullptr, bool cost_table = false)
	{
		std::string err;
		if (!cost_table)
			g_load_fn(0);
		stream = bench::MainStream::start(cost_table ? "veryfast" : "superfast", 4500, err);
		if (!stream) {
			std::printf("main stream: %s\n", err.c_str());
			return false;
		}
		output = obs_output_create("ntj_test_main_output", "fake main", nullptr, nullptr);
		if (key) {
			obs_data_t *ss = obs_data_create();
			obs_data_set_string(ss, "server", "rtmp://127.0.0.1:19999/live");
			obs_data_set_string(ss, "key", key);
			service = obs_service_create("rtmp_custom", "fake main service", ss, nullptr);
			obs_data_release(ss);
			obs_output_set_service(output, service);
		}
		obs_output_set_video_encoder(output, stream->video_encoder());
		obs_output_set_audio_encoder(output, stream->audio_encoder(), 0);
		fake_frontend_set_stream(output, true);
		fake_frontend_fire(OBS_FRONTEND_EVENT_STREAMING_STARTED);
		return true;
	}
	void stop()
	{
		fake_frontend_fire(OBS_FRONTEND_EVENT_STREAMING_STOPPING);
		fake_frontend_set_stream(nullptr, false);
		if (output)
			obs_output_release(output);
		output = nullptr;
		if (service)
			obs_service_release(service);
		service = nullptr;
		stream.reset();
		fake_frontend_fire(OBS_FRONTEND_EVENT_STREAMING_STOPPED);
		g_load_fn(-1);
	}
};

// Since libobs 31 the canvas holds its scenes: a scene is gone only when it is removed and let go of.
static void drop_scene(obs_scene_t *scene)
{
	obs_source_remove(obs_scene_get_source(scene));
	obs_scene_release(scene);
}

static void make_png(const std::string &file, const std::string &filter)
{
	std::string cmd = "ffmpeg -v error -y -f lavfi -i \"" + filter + "\" -frames:v 1 '" + file + "'";
	if (std::system(cmd.c_str()) != 0)
		std::printf("cannot make %s\n", file.c_str());
}

// ------------------------------------------------------------------ main

static void on_segv(int)
{
	void *frames[40];
	int n = backtrace(frames, 40);
	backtrace_symbols_fd(frames, n, 2);
	_exit(139);
}

// ------------------------------------------------------------------ the side panel

static std::mutex g_dock_mx;
static std::string g_dock_calls; // "create add_dock detach remove_dock "
static void dock_call(const char *what)
{
	std::lock_guard<std::mutex> lk(g_dock_mx);
	g_dock_calls += std::string(what) + " ";
}
static std::string dock_calls()
{
	std::lock_guard<std::mutex> lk(g_dock_mx);
	return g_dock_calls;
}
static const ntj_panel_host *g_host = nullptr;

// Every text of a state in one, to look for what must not be in it.
static std::string texts_of(const ntj_panel_state &s)
{
	std::string all = std::string(s.headline) + "\n" + s.summary + "\n" + s.warning + "\n" + s.note;
	for (uint32_t i = 0; i < s.row_count && i < NTJ_PANEL_ROWS; i++)
		all += std::string("\n") + s.rows[i].name + "|" + s.rows[i].state + "|" + s.rows[i].detail + "|" + s.codecs[i].name;
	return all;
}
static std::string g_seen; // the texts of every state that was read

// As the panel does: a state that is busy just now (a thread of OBS writes it) is asked for again.
static ntj_panel_state panel_read_now()
{
	ntj_panel_state s = {};
	int32_t r = 0;
	for (int i = 0; i < 100 && r != 1; i++) {
		if (i)
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
		s = ntj_panel_state();
		s.size = sizeof(s);
		r = g_host->read(g_host->ctx, &s);
	}
	CHECK(r == 1, "the panel got no state");
	if (r == 1)
		g_seen += texts_of(s) + "\n";
	return s;
}

// read() while another thread holds a lock: it has to come back at once, with or without a state.
static void read_while_locked(void (*lock)(int, int), int which, int32_t want, const char *name)
{
	lock(which, 1);
	std::atomic<bool> done{false};
	std::atomic<int> got{-1};
	std::atomic<long> us{0};
	std::thread other([&] {
		ntj_panel_state s = {};
		s.size = sizeof(s);
		const auto t0 = std::chrono::steady_clock::now();
		got = g_host->read(g_host->ctx, &s);
		us = (long)std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
		done = true;
	});
	const bool came_back = wait_until([&] { return done.load(); }, 2000);
	lock(which, 0);
	other.join();
	CHECK(came_back, "read() waits for %s", name);
	CHECK(got == want, "read() gave %d with %s held", got.load(), name);
	CHECK(us < 5000, "read() took %ld us with %s held", us.load(), name);
}

static void test_panel(const std::string &plugin_handle_path)
{
	void *handle = dlopen(plugin_handle_path.c_str(), RTLD_LAZY | RTLD_NOLOAD);
	auto lock = (void (*)(int, int))dlsym(handle, "ntj_vertical_test_lock");
	auto lock_settings = (void (*)(int, int))dlsym(handle, "ntj_vertical_test_lock_settings");
	CHECK(lock && lock_settings, "no lock hooks in the plugin");
	if (!lock || !lock_settings || !g_host || !g_host->read)
		return;
	const std::string key = "panelkey-not-real-0001";

	step("the panel is in the Docks menu");
	char dock[128] = "";
	CHECK(fake_frontend_dock_count() == 1);
	CHECK(fake_frontend_dock(0, dock, sizeof(dock)) != nullptr);
	CHECK(std::string(dock) == "ntj-obs-vertical-panel|NTJ Vertical", "dock '%s'", dock);
	CHECK(dock_calls() == "create add_dock ", "calls '%s'", dock_calls().c_str());
	CHECK(log_contains("side panel added"));

	step("the panel lists the destinations of the profile before anybody opens the settings");
	fake_frontend_fire(OBS_FRONTEND_EVENT_FINISHED_LOADING);
	ntj_panel_state s = panel_read_now();
	CHECK(std::string(s.headline) == "Not sending" && s.level == NTJ_NEUTRAL, "%s", s.headline);
	CHECK(s.can_start == 1 && s.can_stop == 0);
	CHECK(s.row_count == 1 && std::string(s.rows[0].name) == "Panel test" && std::string(s.rows[0].state) == "Ready",
	      "%s", texts_of(s).c_str());

	step("start and stop from the panel");
	{
		SilentServer silent(g_port);
		CHECK(silent.ok());
		g_host->start(g_host->ctx);
		s = panel_read_now();
		CHECK(std::string(s.headline) == "Connecting" && s.level == NTJ_BUSY, "%s", texts_of(s).c_str());
		CHECK(s.can_start == 0 && s.can_stop == 1);
		CHECK(std::string(s.summary).find("1080x1920") == 0, "%s", s.summary);
		CHECK(s.row_count == 1 && std::string(s.rows[0].state) == "Connecting", "%s", texts_of(s).c_str());
		CHECK(s.codecs[0].kind == NTJ_CODEC_NONE, "a codec before anything is sent: %s", texts_of(s).c_str());
		g_host->stop(g_host->ctx);
		s = panel_read_now();
		CHECK(std::string(s.headline) == "Stopping" && s.can_start == 0 && s.can_stop == 0, "%s", texts_of(s).c_str());
		silent.close();
		CHECK(wait_until(
			      [] {
				      ntj_panel_state now = panel_read_now();
				      return std::string(now.headline) == "Not sending" && now.can_start == 1;
			      },
			      20000),
		      "it does not come to an end");
		sleep_s(0.5); // the thread of the stop has said so just before it ends
	}

	step("open the settings, and start with nothing switched on");
	const int before = fake_frontend_opened_properties(nullptr, 0);
	g_host->open_settings(g_host->ctx);
	CHECK(fake_frontend_opened_properties(nullptr, 0) == before + 1);
	g_picture = fake_frontend_opened_source();
	CHECK(g_picture != nullptr);
	if (!g_picture)
		return;
	step("the codec of what is really sent, only while it is sent");
	{
		next_port(); // the one of the silent server above may still be closing
		std::string err;
		auto r = bench::Receiver::start(next_port(), g_dir + "/panel-codec.mkv", err);
		CHECK(r != nullptr, "%s", err.c_str());
		if (!r)
			return;
		clear_dests();
		set_dest(1, true, r->url(), "bench");
		g_host->start(g_host->ctx);
		CHECK(wait_until([] { return std::string(panel_read_now().rows[0].state) == "Live"; }, 25000), "%s",
		      texts_of(panel_read_now()).c_str());
		s = panel_read_now();
		CHECK(s.codecs[0].kind == NTJ_CODEC_H264 && std::string(s.codecs[0].name) == "H.264", "%s", texts_of(s).c_str());
		CHECK(s.codecs[1].kind == NTJ_CODEC_NONE);
		sleep_s(2);
		g_host->stop(g_host->ctx);
		CHECK(wait_until(
			      [] {
				      const ntj_panel_state now = panel_read_now();
				      return std::string(now.headline) == "Not sending" && now.can_start == 1;
			      },
			      20000));
		CHECK(panel_read_now().codecs[0].kind == NTJ_CODEC_NONE);
		sleep_s(0.5);
	}
	clear_dests();
	g_host->start(g_host->ctx);
	s = panel_read_now();
	CHECK(s.level == NTJ_BAD && std::string(s.warning) == "No destination is switched on", "%s", texts_of(s).c_str());
	CHECK(s.row_count == 0 && s.can_start == 1);

	step("no key, server or folder in anything that the panel was given");
	for (const std::string &secret : {key, std::string("rtmp://"), std::string("127.0.0.1"), g_dir})
		CHECK(g_seen.find(secret) == std::string::npos, "'%s' is in:\n%s", secret.c_str(), g_seen.c_str());
	CHECK(!log_contains(key));

	step("reading never waits for a lock");
	read_while_locked(lock, 0, 1, "the control lock"); // held by a start: it is not needed at all
	read_while_locked(lock, 1, 0, "the lock of the state");
	read_while_locked(lock_settings, 0, 0, "the lock of the settings");
	read_while_locked(lock_settings, 1, 0, "the lock of the check of the stills");
	panel_read_now();

	step("OBS exits: the panel goes first");
	g_picture = nullptr;
	fake_frontend_release_source();
	fake_frontend_fire(OBS_FRONTEND_EVENT_EXIT);
	CHECK(dock_calls() == "create add_dock detach remove_dock ", "calls '%s'", dock_calls().c_str());
	CHECK(fake_frontend_dock_count() == 0 && fake_frontend_dock_errors() == 0);
}

int main(int argc, char **argv)
{
	signal(SIGSEGV, on_segv);
	setvbuf(stdout, nullptr, _IOLBF, 0); // after a crash the lines before it are there, also in a pipe
	if (argc != 4 && argc != 5) {
		std::printf("usage: headless_test <plugin.so> <plugin data dir> <scratch dir> "
			    "[cpu|minimal|bare|canvas|panel|panel-bad|panel-used]\n");
		return 2;
	}
	const std::string mode = argc == 5 ? argv[4] : "";
	const bool cpu_mode = mode == "cpu", minimal = mode == "minimal";
	const bool panel_mode = mode.rfind("panel", 0) == 0;
	std::string plugin = argv[1];
	const std::string plugin_data = argv[2];
	g_dir = argv[3];
	if (std::system(("mkdir -p " + g_dir + "/profile1 " + g_dir + "/profile2").c_str()) != 0)
		return 2;

	// NTJ_CPU_MAIN=1920x1080x30 for a PC that cannot draw 1080p60 (this one cannot, in software)
	unsigned mw = 1920, mh = 1080, mf = 60;
	if (cpu_mode && std::getenv("NTJ_CPU_MAIN"))
		std::sscanf(std::getenv("NTJ_CPU_MAIN"), "%ux%ux%u", &mw, &mh, &mf);
	step(cpu_mode ? "start libobs for the cost table" : "start libobs, 640x360 at 60 frames per second");
	if (cpu_mode)
		std::printf("    main output %ux%u at %u frames per second\n", mw, mh, mf);
	std::string e = cpu_mode ? bench::start_obs(mw, mh, mf) : bench::start_obs(kMainW, kMainH, 60);
	if (!e.empty()) {
		std::printf("start_obs: %s\n", e.c_str());
		return 1;
	}
	base_set_log_handler(log_handler, nullptr);
	register_test_types();
	register_probe_output();
	register_audio_user();
	register_main_output();
	obs_set_ui_task_handler(queue_ui_task);
	fake_frontend_set_reset_video(reset_for_profile);
	e = bench::load_plugin("/usr/lib/x86_64-linux-gnu/obs-plugins/rtmp-services.so",
			       "/usr/share/obs/obs-plugins/rtmp-services");
	CHECK(e.empty(), "%s", e.c_str());

	// the main canvas shows colour bands
	obs_data_t *ps = obs_data_create();
	obs_source_t *bands = obs_source_create("ntj_test_pattern", "bands", ps, nullptr);
	obs_data_release(ps);
	obs_scene_t *prog = obs_scene_create("Program");
	obs_scene_add(prog, bands);
	obs_set_output_source(0, obs_scene_get_source(prog));
	fake_frontend_set_profile_path((g_dir + "/profile1").c_str());
	fake_frontend_set_scene("Program");

	bool exited = false;
	auto finish = [&]() {
		step("unload: nothing is left");
		if (!exited) { // OBS closes
			g_picture = nullptr;
			fake_frontend_release_source();
			fake_frontend_fire(OBS_FRONTEND_EVENT_EXIT);
		}
		// the program goes first and for good: libobs destroys sources on a thread of its own
		obs_set_output_source(0, nullptr);
		// every scene is emptied and removed, as OBS does before it exits: a scene that still holds its
		// sources when libobs frees everything crashes there
		obs_enum_scenes(
			[](void *, obs_source_t *scene) {
				obs_scene_enum_items(
					obs_scene_from_source(scene),
					[](obs_scene_t *, obs_sceneitem_t *item, void *) {
						obs_sceneitem_remove(item);
						return true;
					},
					nullptr);
				obs_source_remove(scene);
				return true;
			},
			nullptr);
		obs_source_release(bands);
		obs_scene_release(prog);
		if (auto wait = (bool (*)(void))dlsym(RTLD_DEFAULT, "obs_wait_for_destroy_queue"))
			wait();
		// the sources are destroyed on a thread of libobs: wait until they are gone
		for (int i = 0; i < 60; i++) {
			int left = 0;
			obs_enum_all_sources([](void *p, obs_source_t *) { return ++*(int *)p, true; }, &left);
			if (!left)
				break;
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		obs_enum_all_sources(
			[](void *, obs_source_t *src) {
				std::printf("    source still there before the shutdown: %s (%s)\n", obs_source_get_name(src),
					    obs_source_get_id(src));
				return true;
			},
			nullptr);
		std::printf("    shutting libobs down\n");
		std::fflush(stdout);
		bench::stop_obs();
		std::printf("    libobs is down\n");
		std::fflush(stdout);
		CHECK(g_detached_in_join == 0, "%d threads of OBS detached themselves while they were joined", g_detached_in_join.load());
		long leaks = bnum_allocs();
		// the packets that the RTMP output of OBS has lost: one for each line on which reading failed, and held by nobody else
		long lost = 0;
		for (const auto &[data, held] : g_rtmp_packets) {
			lost += held;
			const long references = ((const long *)data)[-1]; // libobs keeps the count in front of the data
			CHECK(references == held, "a packet that OBS has lost %ld times still has %ld references", held, references);
		}
		if (lost)
			std::printf("    OBS lost %ld packets on lines that broke (%ld allocations)\n", lost, (long)g_rtmp_packets.size());
		CHECK(lost == g_rtmp_read_failed, "OBS did not give back %ld packets, but reading failed on %ld lines", lost,
		      g_rtmp_read_failed.load());
		leaks -= (long)g_rtmp_packets.size();
		CHECK(leaks == 0, "libobs reports %ld allocations that were not freed, besides the packets that OBS has lost", leaks);
		std::printf("%d checks passed, %d failed\n", g_pass, g_fail);
		std::fflush(stdout);
		_exit(g_fail ? 1 : 0); // two builds of libsrt are in the process (obs-outputs, ffmpeg); their exit handlers clash
	};
	g_stop_here = finish;
	if (mode == "bare") // libobs and the test objects only: what leaks without the plugin
		finish();
	if (mode == "canvas") { // a private canvas with its own mix, made and removed the way the plugin does it
		obs_video_info cv{};
		obs_get_video_info(&cv);
		cv.base_width = cv.output_width = 720;
		cv.base_height = cv.output_height = 1280;
		cv.output_format = VIDEO_FORMAT_NV12;
		obs_canvas_t *c = obs_canvas_create_private("leak probe", &cv, EPHEMERAL | ACTIVATE);
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		obs_canvas_remove(c);
		obs_canvas_release(c);
		std::this_thread::sleep_for(std::chrono::milliseconds(500));
		finish();
	}

	if (panel_mode) { // a copy of the plugin with the stand-in for the panel next to it
		const char *stub = std::getenv("NTJ_STUB_PANEL");
		const std::string copy = g_dir + "/with-panel/ntj-obs-vertical.so",
				  panel = g_dir + "/with-panel/ntj-obs-vertical-panel.so";
		CHECK(stub && std::system(("mkdir -p '" + g_dir + "/with-panel' && cp '" + plugin + "' '" + copy + "' && cp '" +
					   (stub ? stub : "") + "' '" + panel + "'")
						  .c_str()) == 0,
		      "NTJ_STUB_PANEL");
		plugin = copy;
		void *lib = dlopen(panel.c_str(), RTLD_NOW);
		CHECK(lib != nullptr, "the stand-in panel does not load");
		if (!lib)
			return 1;
		((void (*)(void (*)(const char *)))dlsym(lib, "stub_set_log"))(dock_call);
		g_host = ((const ntj_panel_host *(*)(void))dlsym(lib, "stub_host"))();
		fake_frontend_set_dock_log(dock_call);
		if (mode == "panel-bad")
			setenv("NTJ_STUB_ABI", "99", 1);
		if (mode == "panel-used")
			fake_frontend_use_dock_id("ntj-obs-vertical-panel");
		// one destination is already in the profile: the panel has to list it
		FILE *f = std::fopen((g_dir + "/profile1/ntj-vertical.json").c_str(), "wb");
		CHECK(f != nullptr);
		if (f) {
			std::fprintf(f,
				     "{\"dest1_enabled\": true, \"dest1_type\": \"other\", \"dest1_name\": \"Panel test\", "
				     "\"dest1_server\": \"rtmp://127.0.0.1:%d/live\", \"dest1_key\": \"panelkey-not-real-0001\"}",
				     g_port);
			std::fclose(f);
		}
	}

	int base_threads = thread_count();
	step("load the plugin");
	e = bench::load_plugin(plugin.c_str(), plugin_data.c_str());
	CHECK(e.empty(), "%s", e.c_str());
	obs_post_load_modules();
	void *handle = dlopen(plugin.c_str(), RTLD_LAZY | RTLD_NOLOAD);
	if (handle) {
		g_debug_fn = (void (*)(NtjVerticalDebug *))dlsym(handle, "ntj_vertical_debug");
		g_shed_fn = (void (*)(int))dlsym(handle, "ntj_vertical_test_shed");
		g_load_fn = (void (*)(int))dlsym(handle, "ntj_vertical_test_load");
		g_mark_bad_fn = (void (*)(const char *))dlsym(handle, "ntj_vertical_test_mark_bad");
		g_restart_fn = (int (*)())dlsym(handle, "ntj_vertical_test_restart_session");
		g_cb_time_fn = (unsigned long long (*)(unsigned long long, unsigned long long))dlsym(handle,
												     "ntj_vertical_callback_time");
	}
	CHECK(g_debug_fn != nullptr, "no debug function in the plugin");
	CHECK(g_shed_fn && g_load_fn && g_mark_bad_fn && g_restart_fn, "no test hooks in the plugin");
	if (!g_load_fn)
		return 1;
	CHECK(fake_frontend_menu_count() >= 3 && std::string(fake_frontend_menu_name(0)) == "NTJ Vertical settings" &&
		      std::string(fake_frontend_menu_name(1)) == "NTJ Vertical start / stop",
	      "menu has %d items", fake_frontend_menu_count());
	CHECK(fake_frontend_event_callbacks() == 1);

	if (panel_mode) {
		if (mode == "panel") {
			test_panel(plugin);
			exited = true;
		} else {
			step("a panel that does not fit, or an id that is taken: the plugin works without the panel");
			CHECK(fake_frontend_dock_count() == 0);
			CHECK(log_contains("side panel not loaded"));
			CHECK(dock_calls() == (mode == "panel-used" ? "create detach " : ""), "calls '%s'", dock_calls().c_str());
			fake_frontend_fire(OBS_FRONTEND_EVENT_FINISHED_LOADING);
			fake_frontend_menu(0);
			g_picture = fake_frontend_opened_source();
			CHECK(g_picture && idle(), "status");
			g_picture = nullptr;
			fake_frontend_release_source();
			fake_frontend_fire(OBS_FRONTEND_EVENT_EXIT);
			exited = true;
			CHECK(fake_frontend_dock_errors() == 0);
			CHECK(dock_calls().find("remove_dock") == std::string::npos);
		}
		finish();
	}
	CHECK(fake_frontend_dock_count() == 0 && log_contains("side panel not installed"), "a dock without a panel file");

	step("loaded and idle: nothing exists");
	{
		NtjVerticalDebug d = debug();
		CHECK(d.canvases == 0 && d.encoders == 0 && d.outputs == 0);
		CHECK(count_encoders(OBS_ENCODER_VIDEO) == 0 && count_encoders(OBS_ENCODER_AUDIO) == 0);
	}
	bench::Usage idle_usage = bench::measure(3);
	base_threads = thread_count(); // what OBS and the bench need by themselves
	std::printf("    idle with the plugin loaded: %.3f cpu, %.2f ms per frame\n", idle_usage.cpu, idle_usage.render_ms);

	step("the settings window");
	int before = fake_frontend_opened_properties(nullptr, 0);
	fake_frontend_menu(0);
	CHECK(fake_frontend_opened_properties(nullptr, 0) == before + 1);
	g_picture = fake_frontend_opened_source();
	CHECK(g_picture != nullptr);
	if (!g_picture)
		return 1;
	CHECK(idle(), "status '%s'", status().c_str());
	CHECK(dest_state(1) == "Off");
	{
		obs_properties_t *props = obs_source_properties(g_picture);
		for (const char *k : {"status", "start", "stop", "follow_obs", "dest1_enabled", "dest8_enabled", "still_full",
				      "still_top", "still_bottom", "size", "fps", "zoom", "pos_x", "pos_y", "encoder",
					      "still_full_clear", "still_top_clear", "still_bottom_clear"})
			CHECK(obs_properties_get(props, k) != nullptr, "property %s", k);
		CHECK(obs_properties_get(props, "dest9_enabled") == nullptr);
		obs_properties_destroy(props);
	}

	step("nothing is switched on, or a server is wrong: nothing starts and the message says why");
	toggle();
	CHECK(wait_until([] { return status() == "No destination is switched on"; }, 2000), "status '%s'", status().c_str());
	set_dest(1, true, "http://example.com/live", "abcd");
	toggle();
	CHECK(wait_until([] { return status().find("rtmp://") != std::string::npos; }, 2000), "status '%s'", status().c_str());
	CHECK(debug().encoders == 0 && debug().outputs == 0 && debug().canvases == 0);
	clear_dests();

	if (minimal)
		finish();

	// pictures for the stills
	make_png(g_dir + "/top.png", "color=c=0xFF8000:s=800x600");
	make_png(g_dir + "/bottom.png", "color=c=0x8000FF:s=600x900");
	make_png(g_dir + "/top2.jpg", "color=c=0x00FFFF:s=800x600"); // a JPEG, made by ffmpeg in this run
	make_png(g_dir + "/full.png", "color=c=0xFF0000:s=1000x500,drawbox=x=300:y=0:w=400:h=500:color=0x00FF00:t=fill");
	make_png(g_dir + "/huge.png", "color=c=0x101010:s=6000x5000"); // 30 megapixels
	run("printf 'not a picture' > '" + g_dir + "/bad.tga'");

	step("private helpers, a still can be removed, a bad still shows before the start");
	{
		CHECK((obs_get_source_output_flags("ntj_vertical_picture") & OBS_SOURCE_CAP_DISABLED) != 0,
		      "the settings source is in the Add Source list");
		CHECK((obs_get_source_output_flags("ntj_vertical_draw") & OBS_SOURCE_CAP_DISABLED) != 0,
		      "the drawing source is in the Add Source list");
		// OBS made a source of that type (a scene collection kept one): it must not take the place of the real one
		obs_source_t *foreign = obs_source_create("ntj_vertical_picture", "foreign", nullptr, nullptr);
		CHECK(foreign != nullptr);
		set_dest(1, true, "http://example.com/live", "abcd"); // a server that is wrong: the message proves whose settings
		toggle();
		CHECK(wait_until([] { return status().find("rtmp://") != std::string::npos; }, 2000), "status '%s'",
		      status().c_str());
		clear_dests();
		obs_source_release(foreign);
		set_dest(1, true, "http://example.com/live", "abcd");
		toggle();
		CHECK(wait_until([] { return status().find("rtmp://") != std::string::npos; }, 2000), "after the other source is gone: '%s'",
		      status().c_str());
		clear_dests();

		// stills: the check shows before the start, with the reason
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "still_top", (g_dir + "/missing.png").c_str());
			obs_data_set_string(d, "still_bottom", (g_dir + "/bad.tga").c_str());
		});
		std::string t = prop_text("stills_state");
		CHECK(t.find("Top picture") != std::string::npos && t.find("cannot be opened") != std::string::npos, "stills '%s'", t.c_str());
		CHECK(t.find("Bottom picture") != std::string::npos && t.find("PNG, JPEG") != std::string::npos, "stills '%s'", t.c_str());
		apply([&](obs_data_t *d) { obs_data_set_string(d, "still_top", (g_dir + "/huge.png").c_str()); });
		t = prop_text("stills_state");
		CHECK(t.find("24 megapixels") != std::string::npos, "stills '%s'", t.c_str());
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "still_top", (g_dir + "/top.png").c_str());
			obs_data_set_string(d, "still_bottom", (g_dir + "/bottom.png").c_str());
		});
		CHECK(prop_text("stills_state") == "Stills: nothing to report", "stills '%s'", prop_text("stills_state").c_str());

		// the window offers no way to empty a path field, so each still has a button that does
		obs_properties_t *props = obs_source_properties(g_picture);
		for (const char *k : {"still_full_clear", "still_top_clear", "still_bottom_clear"})
			CHECK(obs_properties_get(props, k) != nullptr, "property %s", k);
		obs_property_t *btn = obs_properties_get(props, "still_top_clear");
		CHECK(btn && obs_property_button_clicked(btn, nullptr));
		obs_properties_destroy(props);
		obs_data_t *cfg = obs_source_get_settings(g_picture);
		CHECK(std::string(obs_data_get_string(cfg, "still_top")) == "" &&
			      std::string(obs_data_get_string(cfg, "still_bottom")) == g_dir + "/bottom.png",
		      "top '%s' bottom '%s'", obs_data_get_string(cfg, "still_top"), obs_data_get_string(cfg, "still_bottom"));
		obs_data_release(cfg);
		apply([&](obs_data_t *d) { obs_data_set_string(d, "still_top", ""); obs_data_set_string(d, "still_bottom", ""); });
	}

	const ntjv::Layout lay = ntjv::make_layout(kMainW, kMainH, 720, 1280, 1, 0.5, 0.5);
	const int py = lay.dst.y, ph = lay.dst.h;
	std::printf("    layout of the picture in 720x1280: y %d, height %d\n", py, ph);

	auto receiver = [&](const char *file) -> std::unique_ptr<bench::Receiver> {
		std::string err;
		auto r = bench::Receiver::start(next_port(), g_dir + "/" + file, err);
		if (!r)
			std::printf("receiver: %s\n", err.c_str());
		return r;
	};
	auto live_states = [&](std::initializer_list<int> ds) {
		return wait_until(
			[&] {
				for (int d : ds)
					if (dest_state(d) != "Live")
						return false;
				return true;
			},
			20000);
	};
	auto stop_and_wait = [&] {
		// the menu entry starts what is not running: after a session that ended by itself it would spoil the next steps too
		CHECK(running(), "it ended by itself: '%s'", status().c_str());
		if (!running())
			return;
		toggle();
		bool ok = wait_until([] { return idle(); }, 15000);
		CHECK(ok, "status '%s'", status().c_str());
	};
	auto nothing_left = [&](const char *when) {
		wait_until([&] { return thread_count() == base_threads; }, 3000);
		NtjVerticalDebug d = debug();
		CHECK(d.canvases == 0 && d.encoders == 0 && d.outputs == 0, "%s: canvases %d encoders %d outputs %d", when,
		      d.canvases, d.encoders, d.outputs);
		CHECK(wait_until([] { return count_encoders(OBS_ENCODER_VIDEO) == 0 && count_encoders(OBS_ENCODER_AUDIO) == 0; },
				 3000),
		      "%s: encoders in libobs: video %d audio %d", when, count_encoders(OBS_ENCODER_VIDEO),
		      count_encoders(OBS_ENCODER_AUDIO));
		CHECK(thread_count() == base_threads, "%s: threads %d, before %d (%s)", when, thread_count(), base_threads,
		      thread_names().c_str());
	};
	auto packets_gap = [&](const std::string &file, const char *stream) {
		std::string out = run(std::string("ffprobe -v error -select_streams ") + stream +
				      " -show_entries packet=pts_time -of csv=p=0 '" + file + "'");
		double prev = -1, gap = 0, last = 0;
		size_t pos = 0;
		while (pos < out.size()) {
			double t = std::atof(out.c_str() + pos);
			size_t nl = out.find('\n', pos);
			if (nl == std::string::npos)
				break;
			pos = nl + 1;
			if (prev >= 0 && t - prev > gap)
				gap = t - prev;
			prev = t;
			last = t;
		}
		return std::pair<double, double>(gap, last);
	};

	// ---------------------------------------------------------------- what it costs
	if (cpu_mode) {
		step("cost: a moving camera picture as the program");
		bench::Camera cam;
		cam.width = mw;
		cam.height = mh;
		cam.fps = 30;
		obs_source_t *camera = bench::create_camera("program camera", cam);
		obs_scene_t *cs = obs_scene_create("CpuProgram");
		obs_scene_add(cs, camera);
		if (!(std::getenv("NTJ_CPU_PATTERN") && *std::getenv("NTJ_CPU_PATTERN"))) // diagnostics: the colour bands instead of the camera
			obs_set_output_source(0, obs_scene_get_source(cs));
		fake_frontend_set_scene("CpuProgram");
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		sleep_s(2);
		struct Row {
			std::string name;
			bench::Usage u;
			double cb_ms = 0, compose_ms = 0;
			unsigned long long dropped = 0;
			double vfps = 0;
		};
		std::vector<Row> rows;
		const char *rows_filter = std::getenv("NTJ_CPU_ROWS");
		const bool threads_rows = rows_filter && !std::strcmp(rows_filter, "threads"); // x264 with 1 and 2 threads only
		auto add_row = [&](const char *name, double vfps) {
			sleep_s(3);
			Row r;
			r.name = name;
			const HostLoad h0 = HostLoad::read();
			r.u = bench::measure(8);
			const double machine = HostLoad::cores(h0, HostLoad::read());
			NtjVerticalDebug d = debug();
			r.cb_ms = d.cb_avg_ns / 1e6;
			r.compose_ms = d.compose_avg_ns / 1e6;
			r.dropped = d.dropped;
			r.vfps = vfps;
			std::printf("    ROW %-62s cpu %.2f  lagged %3u  skipped %3u  callback %.2f ms  compose %.2f ms  dropped %llu  sent %.1f fps\n",
				    name, r.u.cpu, r.u.lagged, r.u.skipped, r.cb_ms, r.compose_ms, r.dropped, vfps);
			// other jobs on this machine, in cores: the whole machine minus this process (a quiet run has under 0.3)
			std::printf("        machine: %.2f cores busy, %.2f of them not this process\n", machine,
				    machine > r.u.cpu ? machine - r.u.cpu : 0.0);
			if (threads_rows) { // where the work of this process goes
				auto th = bench::measure_threads(4);
				std::printf("        threads (4 s): drawing %.2f (graphic + llvmpipe), composing %.2f, encode thread %.2f, "
					    "others of ours %.2f; encoder workers and OBS under the process name: %.2f\n",
					    bench::cpu_of(th, "libobs: graphic") + bench::cpu_of(th, "llvmpipe"), bench::cpu_of(th, "ntj-vert-comp"),
					    bench::cpu_of(th, "ntj-vert-venc"),
					    bench::cpu_of(th, "ntj-vert-ctl") + bench::cpu_of(th, "ntj-vert-pic") + bench::cpu_of(th, "ntj-vert-stop"),
					    bench::cpu_of(th, "headless_test"));
			}
			rows.push_back(r);
		};
		// the pictures per second that a file holds
		auto sent_fps = [&](const std::string &file, Probe &p) {
			p = probe(file);
			double frames = std::atof(run("ffprobe -v error -count_frames -select_streams v:0 -show_entries "
						      "stream=nb_read_frames -of csv=p=0 '" + file + "'").c_str());
			return p.duration > 0 ? frames / p.duration : 0.0;
		};
		clear_dests();
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "size", "1080x1920");
			obs_data_set_string(d, "encoder", "x264");
			obs_data_set_string(d, "preset", "superfast");
			obs_data_set_int(d, "threads", 2);
			obs_data_set_bool(d, "follow_obs", false);
			obs_data_set_string(d, "still_top", (g_dir + "/top.png").c_str());
			obs_data_set_string(d, "still_bottom", (g_dir + "/bottom.png").c_str());
		});
		add_row("OBS only, no stream", 0);
		MainStream main_stream;
		if (!main_stream.start(nullptr, true))
			return 1;
		add_row("OBS stream: x264 veryfast, 6000 kbps (base line)", 0);

		auto vertical_run = [&](const char *name, int dests, const char *size, int threads, bool canvas, bool with_main,
					const char *file) {
			// NTJ_CPU_ROWS=short: the rows that tell the most, for a quick run
			const char *short_rows = std::getenv("NTJ_CPU_ROWS");
			if (threads_rows != (file[0] == 't'))
				return;
			if (short_rows && !std::strcmp(short_rows, "alone") && std::strcmp(file, "c_g"))
				return;
			if (short_rows && *short_rows && (!std::strcmp(file, "c_b") || !std::strcmp(file, "c_c") ||
							    !std::strcmp(file, "c_d") || !std::strcmp(file, "c_f")))
				return;
			std::vector<std::unique_ptr<bench::Receiver>> rx;
			clear_dests();
			apply([&](obs_data_t *d) {
				obs_data_set_string(d, "size", size);
				obs_data_set_int(d, "threads", threads);
				obs_data_set_bool(d, "use_vscenes", canvas);
			});
			std::vector<int> ids;
			for (int i = 1; i <= dests; i++) {
				// the cost table: a receiver that takes one sender after the other, so that a restart of the output is no artefact
				std::string rerr;
				auto again_rx = threads_rows ? bench::Receiver::start(next_port(), g_dir + "/" + file + std::to_string(i) + ".mkv", rerr, true)
							     : nullptr;
				rx.push_back(again_rx ? std::move(again_rx) : receiver((std::string(file) + std::to_string(i) + ".mkv").c_str()));
				set_dest(i, true, rx.back()->url(), "bench");
				ids.push_back(i);
			}
			(void)canvas;
			(void)with_main;
			toggle();
			bool live = wait_until(
				[&] {
					for (int i : ids)
						if (dest_state(i) != "Live")
							return false;
					return true;
				},
				30000);
			CHECK(live, "%s: status '%s'", name, status().c_str());
			CHECK(!canvas || debug().canvases == 1);
			double t0 = 0;
			(void)t0;
			const unsigned long long lock_failed0 = debug().lock_failed;
			const bool probing = !canvas && probe_start(30);
			const uint64_t probe_t0 = os_gettime_ns();
			add_row(name, 0);
			if (probing) {
				double med = 0, worst = 0;
				size_t n = 0;
				const double window = (double)(os_gettime_ns() - probe_t0) / 1e9;
				const bool timed = probe_stop(med, worst, n);
				unsigned long long unknown = 0;
				{
					std::lock_guard<std::mutex> lk(g_probe.mx);
					unknown = g_probe.unknown;
				}
				if (timed)
					std::printf("        delay from the callback to the packet: median %.1f ms, worst %.1f ms (%zu packets); "
						    "%llu pictures not taken by the video output\n",
						    med, worst, n, debug().lock_failed - lock_failed0);
				// pictures lost: what the encoder gave in the window against what it is set to make (30 per second)
				std::printf("        encoder: %.1f packets per second over %.1f s (%zu timed, %llu not timed; 30 expected), "
					    "%llu pictures replaced by the composing thread, the half-rate mode: %s\n",
					    (double)(n + unknown) / window, window, n, unknown, debug().dropped,
					    status().find("half its rate") != std::string::npos ? "ON" : "off");
			}
			stop_and_wait();
			double fps = 0;
			for (auto &r : rx)
				r->stop();
			Probe p;
			fps = sent_fps(g_dir + "/" + file + "1.mkv", p);
			CHECK(p.w == std::atoi(size) && p.h == (std::atoi(size) == 1080 ? 1920 : 1280), "%s: size %dx%d", name, p.w, p.h);
			rows.back().vfps = fps;
			std::printf("        file: %dx%d, %.1f pictures per second\n", p.w, p.h, fps);
		};
		if (threads_rows) {
			// x264 with 1 and 2 threads, both sizes, next to the program and OBS's own stream; the order turns round
			// on every round so that a slow minute of the machine does not always fall on the same row
			const int rounds = std::getenv("NTJ_CPU_REPEAT") ? std::max(0, std::atoi(std::getenv("NTJ_CPU_REPEAT"))) : 1;
			struct Case {
				const char *size;
				int threads;
			};
			std::vector<Case> cases = {{"1080x1920", 1}, {"1080x1920", 2}, {"720x1280", 1}, {"720x1280", 2}};
			for (int round = 0; round < rounds; round++) {
				std::vector<Case> order = cases;
				if (round % 2)
					std::reverse(order.begin(), order.end());
				for (const Case &c : order) {
					char name[160], file[32];
					std::snprintf(name, sizeof(name), "round %d: + vertical %s p30, composed, x264 %d thread%s", round + 1, c.size,
						      c.threads, c.threads == 1 ? "" : "s");
					std::snprintf(file, sizeof(file), "t_%d_%d_%d", round, std::atoi(c.size), c.threads);
					vertical_run(name, 1, c.size, c.threads, false, true, file);
				}
			}
		}
		vertical_run("+ vertical 1080x1920 p30, composed, 1 destination, 2 x264 threads", 1, "1080x1920", 2, false, true, "c_a");
		vertical_run("+ vertical 1080x1920 p30, composed, 1 destination, 3 x264 threads", 1, "1080x1920", 3, false, true, "c_b");
		vertical_run("+ vertical 1080x1920 p30, composed, 1 destination, 4 x264 threads", 1, "1080x1920", 4, false, true, "c_c");
		vertical_run("+ vertical 1080x1920 p30, composed, 3 destinations", 3, "1080x1920", 2, false, true, "c_d");
		vertical_run("+ vertical 720x1280 p30, composed, 1 destination", 1, "720x1280", 2, false, true, "c_e");
		obs_scene_t *cv = obs_scene_create("CpuProgram [V]");
		obs_scene_add(cv, camera);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		vertical_run("+ vertical 1080x1920 p30, [V] canvas, 1 destination", 1, "1080x1920", 2, true, true, "c_f");
		obs_scene_release(cv);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		main_stream.stop();
		vertical_run("vertical 1080x1920 p30 alone, composed, 2 x264 threads (no OBS stream)", 1, "1080x1920", 2, false, false,
			     "c_g");
		vertical_run("vertical 1080x1920 p30 alone, composed, 3 x264 threads (no OBS stream)", 1, "1080x1920", 3, false, false,
			     "c_h");
		vertical_run("vertical 1080x1920 p30 alone, composed, 4 x264 threads (no OBS stream)", 1, "1080x1920", 4, false, false,
			     "c_i");
		vertical_run("vertical 720x1280 p30 alone, composed, 2 x264 threads (no OBS stream)", 1, "720x1280", 2, false, false,
			     "c_j");
		std::printf("\n");
		for (const Row &r : rows)
			std::printf("TABLE | %-64s | %.2f | %.2f | %.2f | %u | %u | %.1f\n", r.name.c_str(), r.u.cpu, r.cb_ms, r.compose_ms,
				    r.u.lagged, r.u.skipped, r.vfps);
		obs_set_output_source(0, nullptr);
		obs_scene_release(cs);
		obs_source_release(camera);
		finish();
	}

	// ---------------------------------------------------------------- two vertical destinations, in memory
	step("two vertical destinations: one encoder, picture composed in memory, stills above and below");
	{
		auto r1 = receiver("v1.mkv"), r2 = receiver("v2.mkv");
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "size", "720x1280");
			obs_data_set_string(d, "encoder", "x264");
			obs_data_set_bool(d, "follow_obs", false);
			obs_data_set_string(d, "still_top", (g_dir + "/top.png").c_str());
			obs_data_set_string(d, "still_bottom", (g_dir + "/bottom.png").c_str());
		});
		set_dest(1, true, r1->url(), "bench");
		set_dest(2, true, r2->url(), "bench");
		toggle();
		CHECK(live_states({1, 2}), "states '%s' '%s', status '%s'", dest_state(1).c_str(), dest_state(2).c_str(),
		      status().c_str());
		CHECK(status() == "Running: 720x1280, 30 fps, x264 (software), picture composed from the program", "status '%s'",
		      status().c_str());
		NtjVerticalDebug d = debug();
		CHECK(d.canvases == 0, "a canvas was made for the composed picture");
		CHECK(count_encoders(OBS_ENCODER_VIDEO) == 1, "video encoders: %d", count_encoders(OBS_ENCODER_VIDEO));
		CHECK(count_encoders(OBS_ENCODER_AUDIO) == 1, "audio encoders: %d", count_encoders(OBS_ENCODER_AUDIO));
		CHECK(d.outputs == 2, "outputs %d", d.outputs);
		sleep_s(3);
		bench::Usage u = bench::measure(4);
		d = debug();
		std::printf("    live, two vertical destinations: %.3f cpu, %.2f ms per frame, lagged %u; the callback of the main output "
			    "takes %.2f ms (longest %.2f), composing %.2f ms, %llu pictures dropped\n",
			    u.cpu, u.render_ms, u.lagged, d.cb_avg_ns / 1e6, d.cb_max_ns / 1e6, d.compose_avg_ns / 1e6, d.dropped);
		{
			// It may only copy the frame. The time is that of the clock, so a machine that takes the processor away for a
			// moment lengthens it: up to 5 windows of 2 s, and one good one is enough. A callback that composes, or waits
			// for the composing thread, is slow in all of them. (640x360: the copy itself takes well under 0.1 ms.)
			double ms = 0;
			for (int i = 0; i < 5; i++) {
				const NtjVerticalDebug d0 = debug();
				sleep_s(2);
				const NtjVerticalDebug d1 = debug();
				const double n = (double)(d1.cb_count - d0.cb_count);
				ms = n > 0 ? ((double)d1.cb_avg_ns * d1.cb_count - (double)d0.cb_avg_ns * d0.cb_count) / n / 1e6 : 1e9;
				std::printf("    callback in window %d: %.3f ms on average over %.0f pictures\n", i + 1, ms, n);
				if (n >= 20 && ms < 0.5)
					break;
				ms = std::max(ms, 0.5);
			}
			CHECK(ms < 0.5, "the callback takes %.2f ms on average", ms);
		}
		{
			CHECK(probe_start(30), "the delay probe did not start");
			sleep_s(6);
			double med = 0, worst = 0;
			size_t n = 0;
			CHECK(probe_stop(med, worst, n) && n > 100, "%zu packets timed", n);
			std::printf("    delay from the callback to the packet: median %.1f ms, worst %.1f ms (%zu packets), "
				    "%llu pictures could not be taken by the video output\n",
				    med, worst, n, debug().lock_failed);
			CHECK(med < 150, "the median delay is %.1f ms", med);
		}
		step("a still is replaced during the stream");
		apply([&](obs_data_t *d2) { obs_data_set_string(d2, "still_top", (g_dir + "/top2.jpg").c_str()); });
		sleep_s(4);
		// the same file, saved over (a spelling mistake corrected), and the button of the window
		make_png(g_dir + "/top2.jpg", "color=c=0xFF00FF:s=800x600");
		{
			obs_properties_t *props = obs_source_properties(g_picture);
			obs_property_t *btn = obs_properties_get(props, "start");
			CHECK(btn != nullptr);
			obs_property_button_clicked(btn, nullptr);
			obs_properties_destroy(props);
		}
		sleep_s(4);
		stop_and_wait();
		CHECK(dest_state(1) == "Off" && dest_state(2) == "Off");
		nothing_left("after stop");
		r1->stop();
		r2->stop();
		for (const char *f : {"v1.mkv", "v2.mkv"}) {
			std::string file = g_dir + "/" + f;
			Probe p = probe(file);
			std::printf("    %s: %dx%d, %.2f fps, %s + %s %d Hz, %.1f s\n", f, p.w, p.h, p.fps, p.codec.c_str(),
				    p.acodec.c_str(), p.rate, p.duration);
			CHECK(p.w == 720 && p.h == 1280, "size %dx%d", p.w, p.h);
			CHECK(p.fps > 29 && p.fps < 31, "fps %.2f", p.fps);
			CHECK(p.codec == "h264" && p.acodec == "aac" && p.rate == 48000, "codecs %s %s %d", p.codec.c_str(),
			      p.acodec.c_str(), p.rate);
			CHECK(p.duration > 8, "duration %.1f", p.duration);
			{
				// pictures that were dropped on the way are repeated, so the count follows the time
				double frames = std::atof(run("ffprobe -v error -count_frames -select_streams v:0 -show_entries "
							      "stream=nb_read_frames -of csv=p=0 '" + file + "'").c_str());
				CHECK(frames / p.duration > 29.0 && frames / p.duration < 31.0, "%s: %.0f pictures in %.1f s", f,
				      frames, p.duration);
			}
			auto gap = packets_gap(file, "v:0");
			CHECK(gap.first < 0.25, "the longest gap between video packets is %.2f s", gap.first);
			Image a = grab(file, 2.0, p);
			CHECK(a.ok());
			for (int i = 0; i < 8; i++)
				IS_COLOR(a, 45 + 90 * i, 640, kBandRgb[i][0], kBandRgb[i][1], kBandRgb[i][2]);
			IS_COLOR(a, 100, 100, 255, 128, 0);
			IS_COLOR(a, 620, 100, 255, 128, 0);
			IS_COLOR(a, 100, 1190, 128, 0, 255);
			IS_COLOR(a, 360, py - 8, 255, 128, 0);       // the still, just above the picture
			IS_COLOR(a, 360, py + ph + 8, 128, 0, 255);  // the still, just below it
			IS_COLOR(a, 45, py + 8, 255, 0, 0);          // the picture, just inside
			IS_COLOR(a, 45, py + ph - 8, 255, 0, 0);
			Image c = grab(file, p.duration - 6.0, p);
			IS_COLOR(c, 100, 100, 0, 255, 255); // the new top still
			Image b = grab(file, p.duration - 1.5, p);
			IS_COLOR(b, 100, 100, 255, 0, 255); // the same file saved over, read again by the button
			IS_COLOR(b, 100, 1190, 128, 0, 255);
			IS_COLOR(b, 45 + 90 * 3, 640, 255, 255, 0);
		}
	}

#include "doctor_headless.inc"
	step("a destination joins late, is corrected while live, and is stopped alone; the first one goes on");
	{
		auto r1 = receiver("late1.mkv"), r2 = receiver("late2.mkv");
		clear_dests();
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "size", "720x1280");
			obs_data_set_string(d, "encoder", "x264");
			obs_data_set_bool(d, "follow_obs", false);
		});
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		sleep_s(3);
		// a key or server that does not work: nobody listens there. The others are not disturbed.
		set_dest(2, true, "rtmp://127.0.0.1:19391/live", " bench \n", true);
		CHECK(wait_until([] { return dest_state(2).find("trying again") != std::string::npos; }, 20000), "state '%s'",
		      dest_state(2).c_str());
		CHECK(dest_state(1) == "Live", "state '%s'", dest_state(1).c_str());
		// corrected while the first one is live (the key is pasted with spaces and a line end)
		set_dest(2, true, r2->url(), "  bench\r\n");
		CHECK(wait_until([] { return dest_state(2) == "Live"; }, 25000), "state '%s'", dest_state(2).c_str());
		CHECK(count_encoders(OBS_ENCODER_VIDEO) == 1, "video encoders: %d", count_encoders(OBS_ENCODER_VIDEO));
		// the size is read at the start: a change while live is not applied, and the window says so
		apply([&](obs_data_t *d) { obs_data_set_string(d, "size", "1080x1920"); });
		CHECK(status().find("Not applied yet: size") != std::string::npos, "status '%s'", status().c_str());
		CHECK(status().find("Stop, then Start") != std::string::npos, "status '%s'", status().c_str());
		apply([&](obs_data_t *d) { obs_data_set_string(d, "size", "720x1280"); });
		CHECK(status().find("Not applied yet") == std::string::npos, "status '%s'", status().c_str());
		sleep_s(9);
		// stopped alone
		set_dest(2, true, r2->url(), "bench", false);
		CHECK(wait_until([] { return dest_state(2) == "Off"; }, 15000), "state '%s'", dest_state(2).c_str());
		CHECK(dest_state(1) == "Live", "state '%s'", dest_state(1).c_str());
		CHECK(debug().outputs == 1, "outputs %d", debug().outputs);
		sleep_s(3);
		stop_and_wait();
		nothing_left("after the late destination");
		r1->stop();
		r2->stop();
		Probe p1 = probe(g_dir + "/late1.mkv"), p2 = probe(g_dir + "/late2.mkv");
		std::printf("    first %.1f s, late one %.1f s\n", p1.duration, p2.duration);
		CHECK(p1.duration > 20, "first duration %.1f", p1.duration);
		CHECK(p2.duration > 6 && p2.duration < p1.duration - 8, "late duration %.1f", p2.duration);
		for (const char *f : {"late1.mkv", "late2.mkv"}) {
			std::string file = g_dir + "/" + f;
			for (const char *st : {"v:0", "a:0"}) {
				std::string n = run(std::string("ffprobe -v error -count_packets -select_streams ") + st +
						    " -show_entries stream=nb_read_packets -of csv=p=0 '" + file + "'");
				CHECK(std::atoi(n.c_str()) > 100, "%s %s packets: %s", f, st, n.c_str());
			}
			auto vg = packets_gap(file, "v:0");
			auto ag = packets_gap(file, "a:0");
			CHECK(vg.first < 0.25 && ag.first < 0.3, "%s gaps: video %.2f s, sound %.2f s", f, vg.first, ag.first);
		}
	}

	step("a missing still: black, a clear text, the stream goes on");
	{
		auto r1 = receiver("miss.mkv");
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "still_top", "/nonexistent/top.png");
			obs_data_set_string(d, "still_bottom", (g_dir + "/bottom.png").c_str());
		});
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}), "state '%s'", dest_state(1).c_str());
		CHECK(wait_until([] { return prop_text("stills_state").find("Top") != std::string::npos; }, 8000),
		      "stills text '%s'", prop_text("stills_state").c_str());
		sleep_s(3);
		CHECK(dest_state(1) == "Live" && running());
		stop_and_wait();
		r1->stop();
		Probe p = probe(g_dir + "/miss.mkv");
		Image a = grab(g_dir + "/miss.mkv", 2.0, p);
		IS_COLOR(a, 100, 100, 0, 0, 0);
		IS_COLOR(a, 100, 1190, 128, 0, 255);
		IS_COLOR(a, 45 + 90, 640, 0, 255, 0);
		nothing_left("after the missing still");
	}

	step("an output that stops by itself (an encoder error ends outputs the same way) is started again, not given up");
	{
		auto r1 = receiver("self.mkv");
		clear_dests();
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "still_top", (g_dir + "/top.png").c_str());
			obs_data_set_string(d, "still_bottom", (g_dir + "/bottom.png").c_str());
		});
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		obs_output_t *o = obs_get_output_by_name("ntj vertical 1");
		CHECK(o != nullptr);
		if (o) {
			obs_output_force_stop(o);
			obs_output_release(o);
		}
		CHECK(wait_until([] { return dest_state(1).find("trying again") != std::string::npos; }, 6000), "state '%s'",
		      dest_state(1).c_str());
		CHECK(running(), "the session ended: '%s'", status().c_str());
		stop_and_wait();
		r1->stop();
		nothing_left("after an output stopped by itself");
	}

	step("the half-rate mode: an output that is stopped and started again sends at once (no old time on the first picture)");
	{
		std::string rerr;
		auto r1 = bench::Receiver::start(next_port(), g_dir + "/shed.log", rerr, true);
		CHECK(r1 != nullptr, "%s", rerr.c_str());
		if (!r1)
			return 1;
		clear_dests();
		apply([&](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", false); });
		set_dest(1, true, r1->url(), "bench");
		MainStream main_stream; // its AAC encoder is shared and is never stopped by the vertical output
		CHECK(main_stream.start());
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		const bool stuck_before = log_contains("is connected but sends nothing");
		g_shed_fn(1);
		sleep_s(1);
		// whether the last picture before a stop was a left-out one depends on chance: several rounds
		for (int round = 0; round < 5; round++) {
			sleep_s(0.13 * round);
			obs_output_t *o = obs_get_output_by_name("ntj vertical 1");
			CHECK(o != nullptr);
			if (o) {
				obs_output_force_stop(o);
				obs_output_release(o);
			}
			CHECK(wait_until([] { return dest_state(1) != "Live"; }, 6000), "round %d: state '%s'", round,
			      dest_state(1).c_str());
			CHECK(wait_until([] { return dest_state(1) == "Live"; }, 25000), "round %d: state '%s'", round,
			      dest_state(1).c_str());
		}
		CHECK(running(), "status '%s'", status().c_str());
		// a start that is stamped with an old time is connected but sends nothing, and is stopped after 12 s
		CHECK(stuck_before || !log_contains("is connected but sends nothing"), "a start after the stop sent nothing");
		g_shed_fn(0);
		stop_and_wait();
		main_stream.stop();
		r1->stop();
		nothing_left("after the half-rate mode");
	}

	step("the guards: short upload pauses the last destination, a slow PC halves the rate and then stops all, also the paused one");
	{
		std::string rerr;
		auto r1 = bench::Receiver::start(next_port(), g_dir + "/guard1.log", rerr, true);
		auto r2 = bench::Receiver::start(next_port(), g_dir + "/guard2.log", rerr, true);
		CHECK(r1 && r2, "%s", rerr.c_str());
		if (!r1 || !r2)
			return 1;
		clear_dests();
		apply([&](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", false); });
		set_dest(1, true, r1->url(), "bench");
		set_dest(2, true, r2->url(), "bench");
		MainStream main_stream;
		CHECK(main_stream.start());
		toggle();
		CHECK(live_states({1, 2}), "status '%s'", status().c_str());
		// OBS's own stream drops frames in every second
		CHECK(wait_until(
			      [] {
				      g_main_dropped++;
				      return dest_state(2).rfind("Stopped: Paused", 0) == 0;
			      },
			      20000),
		      "state '%s'", dest_state(2).c_str());
		CHECK(dest_state(1) == "Live", "state '%s'", dest_state(1).c_str());
		// and OBS's own encoders skip pictures
		g_load_fn(1);
		CHECK(wait_until([] { return status().find("half its rate (15 pictures per second). It goes back") != std::string::npos; },
				 25000),
		      "status '%s'", status().c_str());
		CHECK(dest_state(1) == "Live", "state '%s'", dest_state(1).c_str());
		CHECK(wait_until([] { return dest_state(1).rfind("Stopped: The PC is too slow", 0) == 0; }, 30000), "state '%s'",
		      dest_state(1).c_str());
		CHECK(dest_state(2).rfind("Stopped: The PC is too slow", 0) == 0, "the paused destination says '%s'",
		      dest_state(2).c_str());
		g_load_fn(0);
		// nothing is due to come back, so the session ends (it would wait for a paused destination)
		CHECK(wait_until([] { return status().find("Nothing is sending any more") != std::string::npos; }, 20000),
		      "status '%s'", status().c_str());
		CHECK(dest_state(1).rfind("Stopped: The PC is too slow", 0) == 0 && dest_state(2).rfind("Stopped: The PC is too slow", 0) == 0,
		      "states '%s' '%s'", dest_state(1).c_str(), dest_state(2).c_str());
		if (running())
			stop_and_wait(); // it failed: do not take the next steps with it
		main_stream.stop();
		r1->stop();
		r2->stop();
		nothing_left("after the guards");
	}

	step("a stop by the operator cancels the restart with x264 that is under way");
	{
		std::string rerr;
		auto r1 = bench::Receiver::start(next_port(), g_dir + "/restart.log", rerr, true);
		CHECK(r1 != nullptr, "%s", rerr.c_str());
		if (!r1)
			return 1;
		// "down": not sending (the text of a session that ended by itself is another one)
		auto down = [] { return idle() || status().rfind("Nothing is sending", 0) == 0; };
		clear_dests();
		apply([&](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", false); });
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		CHECK(g_restart_fn() == 1);
		toggle(); // Stop, while the session is being torn down
		CHECK(wait_until(down, 15000), "status '%s'", status().c_str());
		sleep_s(6); // a restart that nobody cancelled would show up by now
		CHECK(down(), "the session came back after Stop: '%s'", status().c_str());
		nothing_left("after the cancelled restart");
		// the flag does not stay set for a later stop either
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		toggle();
		CHECK(wait_until(down, 15000), "status '%s'", status().c_str());
		sleep_s(4);
		CHECK(down(), "the session came back after a later Stop: '%s'", status().c_str());
		r1->stop();
		nothing_left("after the later stop");
	}

	step("an encoder that failed twice before is named in the window after the start");
	{
		auto r1 = receiver("bad.mkv");
		clear_dests();
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "encoder", "auto");
			obs_data_set_bool(d, "follow_obs", false);
		});
		set_dest(1, true, r1->url(), "bench");
		g_mark_bad_fn("obs_qsv11_soft_v2");
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		CHECK(status().find("Intel Quick Sync encoder failed twice and is not used until OBS is closed") != std::string::npos &&
			      status().find("x264") != std::string::npos,
		      "status '%s'", status().c_str());
		stop_and_wait();
		r1->stop();
		nothing_left("after the notice");
		apply([&](obs_data_t *d) { obs_data_set_string(d, "encoder", "x264"); });
	}

	step("one picture for the whole height: the other shape is cropped, not stretched");
	{
		auto r1 = receiver("full.mkv");
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "still_full", (g_dir + "/full.png").c_str());
			obs_data_set_string(d, "still_top", "");
			obs_data_set_string(d, "still_bottom", "");
		});
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}));
		sleep_s(4);
		stop_and_wait();
		r1->stop();
		Probe p = probe(g_dir + "/full.mkv");
		Image a = grab(g_dir + "/full.mkv", 2.0, p);
		// the 1000x500 picture has a green middle; its centre 281x500 part is all green. A stretched picture
		// would show red at the sides.
		IS_COLOR(a, 20, 100, 0, 255, 0);
		IS_COLOR(a, 700, 100, 0, 255, 0);
		IS_COLOR(a, 20, 1200, 0, 255, 0);
		IS_COLOR(a, 45 + 90 * 5, 640, 255, 0, 255);
		nothing_left("after the full still");
	}

	step("zoom: 100 shows the whole program, the most fills the height");
	{
		auto r1 = receiver("zoom.mkv");
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "still_full", "");
			obs_data_set_string(d, "still_top", (g_dir + "/top.png").c_str());
			obs_data_set_string(d, "still_bottom", (g_dir + "/bottom.png").c_str());
			obs_data_set_double(d, "zoom", 100);
		});
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}));
		sleep_s(2);
		apply([&](obs_data_t *d) {
			obs_data_set_double(d, "zoom", 320);
			obs_data_set_double(d, "pos_x", 0);
		});
		sleep_s(4);
		stop_and_wait();
		r1->stop();
		Probe p = probe(g_dir + "/zoom.mkv");
		Image a = grab(g_dir + "/zoom.mkv", 1.0, p);
		IS_COLOR(a, 100, 100, 255, 128, 0);
		Image b = grab(g_dir + "/zoom.mkv", p.duration - 1.5, p);
		// the left 32 % of the columns (405 of 1280) fill the width: red, green, blue
		IS_COLOR(b, 140, 100, 255, 0, 0);
		IS_COLOR(b, 430, 100, 0, 255, 0);
		IS_COLOR(b, 650, 1200, 0, 0, 255);
		apply([&](obs_data_t *d) {
			obs_data_set_double(d, "zoom", 100);
			obs_data_set_double(d, "pos_x", 50);
		});
		nothing_left("after zoom");
	}

	// ---------------------------------------------------------------- OBS's own stream and the normal picture
	step("OBS's own stream, a vertical and a normal destination, one that is refused");
	{
		auto r1 = receiver("n_v.mkv"), r2 = receiver("n_main.mkv");
		clear_dests();
		apply([&](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", true); });
		set_dest(1, true, r1->url(), "bench");
		set_dest(2, false, r2->url(), "bench");
		set_dest(3, true, "rtmp://127.0.0.1:19399/live", "SECRETKEY-9f3a71");
		MainStream main_stream;
		CHECK(main_stream.start());
		// the stream of OBS started, the plugin follows it
		CHECK(wait_until([] { return running(); }, 15000), "status '%s'", status().c_str());
		CHECK(live_states({1, 2}), "states '%s' '%s'", dest_state(1).c_str(), dest_state(2).c_str());
		CHECK(wait_until([] { return dest_state(3).find("trying again") != std::string::npos || dest_state(3).rfind("Failed", 0) == 0; },
				 15000),
		      "the refused destination is '%s'", dest_state(3).c_str());
		CHECK(dest_state(3) != "Live");
		// the destination that is refused does not disturb the others
		sleep_s(3);
		CHECK(dest_state(1) == "Live" && dest_state(2) == "Live");
		NtjVerticalDebug d = debug();
		CHECK(count_encoders(OBS_ENCODER_VIDEO) == 2, "video encoders: %d (OBS's stream and the vertical picture)",
		      count_encoders(OBS_ENCODER_VIDEO));
		CHECK(count_encoders(OBS_ENCODER_AUDIO) == 1, "audio encoders: %d (shared)", count_encoders(OBS_ENCODER_AUDIO));
		CHECK(d.outputs == 3 && d.canvases == 0, "outputs %d canvases %d", d.outputs, d.canvases);
		bench::Usage u = bench::measure(4);
		std::printf("    OBS stream and vertical (three destinations, one refused): %.3f cpu, lagged %u skipped %u\n", u.cpu,
			    u.lagged, u.skipped);
		// OBS's stream stops: everything of ours stops with it
		main_stream.stop();
		CHECK(wait_until([] { return idle(); }, 15000), "status '%s'", status().c_str());
		nothing_left("after OBS's stream stopped");
		r1->stop();
		r2->stop();
		Probe pv = probe(g_dir + "/n_v.mkv"), pm = probe(g_dir + "/n_main.mkv");
		std::printf("    vertical %dx%d %.1f fps; normal %dx%d %.1f fps %s+%s\n", pv.w, pv.h, pv.fps, pm.w, pm.h, pm.fps,
			    pm.codec.c_str(), pm.acodec.c_str());
		CHECK(pv.w == 720 && pv.h == 1280 && pv.fps > 29 && pv.fps < 31 && pv.acodec == "aac");
		CHECK(pm.w == kMainW && pm.h == kMainH && pm.fps > 58 && pm.fps < 62 && pm.acodec == "aac");
		Image a = grab(g_dir + "/n_main.mkv", 3.0, pm);
		IS_COLOR(a, kMainW / 16, kMainH / 2, 255, 0, 0);
		IS_COLOR(a, kMainW * 15 / 16, kMainH / 2, 64, 64, 64);
	}

	step("OBS's stream stops while the vertical picture goes on (not following it)");
	{
		auto r1 = receiver("keep_v.mkv"), r2 = receiver("keep_n.mkv");
		clear_dests();
		apply([&](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", false); });
		set_dest(1, true, r1->url(), "bench");
		set_dest(2, false, r2->url(), "bench");
		MainStream main_stream;
		CHECK(main_stream.start());
		sleep_s(1);
		CHECK(!running(), "the plugin started by itself: '%s'", status().c_str());
		toggle(); // vertical now, with the audio encoder of OBS's stream
		CHECK(live_states({1, 2}), "states '%s' '%s'", dest_state(1).c_str(), dest_state(2).c_str());
		CHECK(count_encoders(OBS_ENCODER_AUDIO) == 1 && count_encoders(OBS_ENCODER_VIDEO) == 2);
		sleep_s(3);
		main_stream.stop();
		CHECK(wait_until([] { return dest_state(2) == "Stopped" || dest_state(2) == "Off"; }, 15000), "normal is '%s'",
		      dest_state(2).c_str());
		sleep_s(4);
		CHECK(dest_state(1) == "Live" && running(), "vertical is '%s', status '%s'", dest_state(1).c_str(),
		      status().c_str());
		CHECK(count_encoders(OBS_ENCODER_VIDEO) == 1 && count_encoders(OBS_ENCODER_AUDIO) == 1,
		      "after OBS's stream stopped: video %d audio %d", count_encoders(OBS_ENCODER_VIDEO),
		      count_encoders(OBS_ENCODER_AUDIO));
		stop_and_wait();
		nothing_left("after the vertical picture stopped");
		r1->stop();
		r2->stop();
		Probe pv = probe(g_dir + "/keep_v.mkv");
		auto gv = packets_gap(g_dir + "/keep_v.mkv", "v:0");
		auto ga = packets_gap(g_dir + "/keep_v.mkv", "a:0");
		std::printf("    vertical %.1f s, audio until %.1f s (largest gap %.2f s), video until %.1f s\n", pv.duration, ga.second,
			    ga.first, gv.second);
		CHECK(gv.second > 7 && ga.second > 7, "the stream ended early");
		CHECK(ga.first < 0.5 && gv.first < 0.5, "gaps: audio %.2f video %.2f", ga.first, gv.first);
	}

	step("a key that is already in use is refused: by another destination, by OBS's own stream, and when OBS's stream starts later");
	{
		auto r1 = receiver("dup1.mkv"), r2 = receiver("dup2.mkv");
		clear_dests();
		apply([&](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", false); });
		obs_data_t *ss = obs_data_create();
		obs_data_set_string(ss, "server", "rtmp://127.0.0.1:19998/live");
		obs_data_set_string(ss, "key", "idlekey-5555");
		obs_service_t *idle_service = obs_service_create("rtmp_custom", "idle service", ss, nullptr);
		obs_data_release(ss);
		fake_frontend_set_service(idle_service);
		set_dest(1, true, r1->url(), "samekey-1234");
		set_dest(2, true, r1->url(), " samekey-1234?x=1 ");
		set_dest(3, true, r2->url(), "idlekey-5555");
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		CHECK(dest_state(2) == "Failed: Destination 1 has the same key", "state '%s'", dest_state(2).c_str());
		CHECK(dest_state(3).rfind("Failed: This is the key of OBS's own stream", 0) == 0, "state '%s'", dest_state(3).c_str());
		fake_frontend_set_service(nullptr);
		obs_service_release(idle_service);
		// OBS's stream starts later, with the key that destination 4 already sends into
		set_dest(4, true, r2->url(), "mainkey-7777");
		CHECK(wait_until([] { return dest_state(4) == "Live"; }, 25000), "state '%s'", dest_state(4).c_str());
		MainStream main_stream;
		CHECK(main_stream.start("mainkey-7777"));
		CHECK(wait_until([] { return dest_state(4).rfind("Stopped: This is the key of OBS's own stream", 0) == 0; }, 15000),
		      "state '%s'", dest_state(4).c_str());
		CHECK(dest_state(1) == "Live", "state '%s'", dest_state(1).c_str());
		sleep_s(4);
		CHECK(dest_state(4).rfind("Stopped:", 0) == 0, "it was started again: '%s'", dest_state(4).c_str());
		// nothing else sends: the session ends, and the reason of that stop is still in the window
		set_dest(1, true, r1->url(), "samekey-1234", false);
		CHECK(wait_until([] { return status().find("Nothing is sending any more") != std::string::npos; }, 20000),
		      "status '%s'", status().c_str());
		CHECK(dest_state(4).rfind("Stopped: This is the key of OBS's own stream", 0) == 0, "state '%s'", dest_state(4).c_str());
		main_stream.stop();
		r1->stop();
		r2->stop();
		nothing_left("after the keys that were in use");
		CHECK(!log_contains("samekey-1234") && !log_contains("mainkey-7777") && !log_contains("idlekey-5555"),
		      "a key is in the log");
	}

	// ---------------------------------------------------------------- encoders
	step("encoder choice: a broken hardware encoder falls back to software, a chosen one is an error");
	{
		auto r1 = receiver("auto.mkv");
		clear_dests();
		apply([&](obs_data_t *d) {
			obs_data_set_string(d, "encoder", "auto");
			obs_data_set_bool(d, "follow_obs", false);
		});
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		CHECK(status().find("x264") != std::string::npos, "status '%s'", status().c_str());
		sleep_s(2);
		stop_and_wait();
		r1->stop();
		nothing_left("after automatic choice");
		apply([&](obs_data_t *d) { obs_data_set_string(d, "encoder", "qsv"); });
		toggle();
		CHECK(wait_until([] { return status().find("did not start") != std::string::npos; }, 5000), "status '%s'",
		      status().c_str());
		CHECK(status().find("Intel Quick Sync") != std::string::npos, "status '%s'", status().c_str());
		CHECK(dest_state(1) == "Off", "a destination of a start that failed says '%s'", dest_state(1).c_str());
		// NVENC never takes pictures from memory (its soft encoder crashes OBS with an own video)
		apply([&](obs_data_t *d) { obs_data_set_string(d, "encoder", "nvenc"); });
		toggle();
		CHECK(wait_until([] { return status().find("only with [V] scenes") != std::string::npos; }, 5000), "status '%s'",
		      status().c_str());
		apply([&](obs_data_t *d) { obs_data_set_string(d, "encoder", "amf"); });
		toggle();
		CHECK(wait_until([] { return status().find("not available") != std::string::npos; }, 5000), "status '%s'",
		      status().c_str());
		CHECK(status() == "AMD AMF is not available on this PC", "status '%s'", status().c_str());
		nothing_left("after the encoder that cannot start");
		apply([&](obs_data_t *d) { obs_data_set_string(d, "encoder", "x264"); });
	}

	// ---------------------------------------------------------------- [V] scene
	step("a [V] scene: the canvas path, one canvas, the scene fills the vertical picture");
	apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", true); });
	{
		obs_data_t *sd = obs_data_create();
		obs_data_set_string(sd, "mode", "solid");
		obs_data_set_int(sd, "color", 0xFFFF00FF); // magenta
		obs_source_t *solid = obs_source_create("ntj_test_pattern", "magenta", sd, nullptr);
		obs_data_release(sd);
		obs_scene_t *vs = obs_scene_create("Program [V]");
		obs_scene_add(vs, solid);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		auto r1 = receiver("vscene.mkv");
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		const auto started = std::chrono::steady_clock::now();
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		CHECK(status() == "Running: 720x1280, 30 fps, x264 (software), own canvas ([V] scene)", "status '%s'",
		      status().c_str());
		NtjVerticalDebug d = debug();
		CHECK(d.canvases == 1 && count_encoders(OBS_ENCODER_VIDEO) == 1, "canvases %d video encoders %d", d.canvases,
		      count_encoders(OBS_ENCODER_VIDEO));
		sleep_s(4);
		bench::Usage u = bench::measure(3);
		std::printf("    [V] canvas, one destination: %.3f cpu, %.2f ms per frame\n", u.cpu, u.render_ms);
		// the scene collection is cleared: the plugin must let go of the scene and show the program
		CHECK(obs_source_active(solid), "the [V] scene is not active: this step tests nothing");
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP);
		CHECK(!obs_source_active(solid), "the [V] scene is still active after the event");
		CHECK(sent_beyond_now(started, 2), "the pictures after the event did not go out: the file cannot show them");
		stop_and_wait();
		nothing_left("after the canvas");
		r1->stop();
		Probe p = probe(g_dir + "/vscene.mkv");
		std::printf("    [V] file: %dx%d %.2f fps, %.1f s, frames %s\n", p.w, p.h, p.fps, p.duration,
			    run("ffprobe -v error -count_frames -select_streams v:0 -show_entries stream=nb_read_frames -of csv=p=0 '" +
				g_dir + "/vscene.mkv'").c_str());
		{
			// the stream header of a divided frame rate says 60 (OBS writes the rate of the canvas); what
			// matters is how many pictures arrive
			double frames = std::atof(run("ffprobe -v error -count_frames -select_streams v:0 -show_entries "
						      "stream=nb_read_frames -of csv=p=0 '" + g_dir + "/vscene.mkv'").c_str());
			double rate = frames / p.duration;
			CHECK(p.w == 720 && p.h == 1280 && rate > 27 && rate < 32, "%dx%d, %.1f pictures per second", p.w, p.h, rate);
		}
		Image a = grab(g_dir + "/vscene.mkv", 2.0, p);
		IS_COLOR(a, 360, 100, 255, 0, 255);
		IS_COLOR(a, 100, 640, 255, 0, 255);
		IS_COLOR(a, 360, 1200, 255, 0, 255);
		Image b = grab(g_dir + "/vscene.mkv", p.duration - 1.0, p);
		IS_COLOR(b, 360, 100, 0, 0, 0); // after the clean-up: the program in the middle, black around it
		IS_COLOR(b, 45 + 90 * 2, 640, 0, 0, 255);
		drop_scene(vs);
		obs_source_release(solid);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
	}

	step("scenes that the test lets go of are destroyed (what the plugin does not hold)");
	{
		auto gone = [&](const char *n) {
			return wait_until(
				[&] {
					obs_source_t *s = obs_get_source_by_name(n);
					if (s)
						obs_source_release(s);
					return !s;
				},
				3000);
		};
		{
			obs_scene_t *e = obs_scene_create("E0 [V]");
			drop_scene(e);
			CHECK(gone("E0 [V]"), "E0: a scene nobody uses is still alive");
		}
		{
			obs_scene_t *e = obs_scene_create("E1");
			obs_scene_t *ev = obs_scene_create("E1 [V]");
			fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
			fake_frontend_set_scene("E1");
			fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_CHANGED);
			fake_frontend_set_scene("Program");
			fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_CHANGED);
			drop_scene(e);
			drop_scene(ev);
			CHECK(gone("E1"), "E1: a scene that was the program for a moment is still alive");
			CHECK(gone("E1 [V]"), "E1: a [V] scene that was seen by the plugin is still alive");
		}
		{
			auto r1 = receiver("e2.mkv");
			obs_scene_t *e = obs_scene_create("E2");
			obs_scene_t *ev = obs_scene_create("E2 [V]");
			fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
			fake_frontend_set_scene("E2");
			clear_dests();
			set_dest(1, true, r1->url(), "bench");
			toggle();
			CHECK(live_states({1}), "status '%s'", status().c_str());
			stop_and_wait();
			fake_frontend_set_scene("Program");
			fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_CHANGED);
			r1->stop();
			drop_scene(e);
			drop_scene(ev);
			CHECK(gone("E2"), "E2: the program of a session is still alive");
			CHECK(gone("E2 [V]"), "E2: the [V] scene of a session is still alive");
		}
	}

	step("[V] scenes are kept active exactly while they are drawn: a swapped-in one too, and never one that is OBS's program");
	{
		auto make_solid = [&](const char *name, int color) {
			obs_data_t *sd = obs_data_create();
			obs_data_set_string(sd, "mode", "solid");
			obs_data_set_int(sd, "color", color);
			obs_source_t *src = obs_source_create("ntj_test_pattern", name, sd, nullptr);
			obs_data_release(sd);
			return src;
		};
		obs_source_t *solid_a = make_solid("solid a", 0xFFFF00FF), *solid_b = make_solid("solid b", 0xFF00FFFF);
		obs_scene_t *va = obs_scene_create("Act A [V]");
		obs_scene_t *vb = obs_scene_create("Act B [V]");
		obs_scene_t *pa = obs_scene_create("Act A"), *pb = obs_scene_create("Act B");
		obs_scene_add(va, solid_a);
		obs_scene_add(vb, solid_b);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		auto r1 = receiver("vact1.mkv"), r2 = receiver("vact2.mkv");
		fake_frontend_set_scene("Act A");
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		CHECK(!obs_source_active(solid_a) && !obs_source_active(solid_b));
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		CHECK(debug().canvases == 1, "canvases %d", debug().canvases);
		CHECK(obs_source_active(solid_a), "the source of the [V] scene that is drawn is not active");
		// the program changes: the other [V] scene is swapped in
		fake_frontend_set_scene("Act B");
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_CHANGED);
		CHECK(wait_until([&] { return !obs_source_active(solid_a) && obs_source_active(solid_b); }, 3000), "a %d b %d",
		      (int)obs_source_active(solid_a), (int)obs_source_active(solid_b));
		stop_and_wait();
		CHECK(!obs_source_active(solid_b), "a source that is only in a [V] scene that was swapped in stays active after the stop");
		CHECK(!obs_source_active(solid_a));
		nothing_left("after the [V] scenes were swapped");

		// the [V] scene is OBS's own program: letting go of it must not take away what OBS holds
		r1->stop();
		fake_frontend_set_scene("Act A");
		set_dest(1, true, r2->url(), "bench");
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		CHECK(obs_source_active(solid_a));
		obs_set_output_source(0, obs_scene_get_source(va));
		CHECK(obs_source_active(solid_a));
		fake_frontend_set_scene("Act A [V]");
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_CHANGED);
		sleep_s(1);
		CHECK(obs_source_active(solid_a), "the source of OBS's own program was deactivated by the plugin");
		obs_set_output_source(0, obs_scene_get_source(prog));
		fake_frontend_set_scene("Program");
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_CHANGED);
		stop_and_wait();
		CHECK(!obs_source_active(solid_a), "the source is still active after the stop and the end of the program");
		nothing_left("after the [V] scene that was OBS's program");
		r2->stop();
		drop_scene(va);
		drop_scene(vb);
		drop_scene(pa);
		drop_scene(pb);
		obs_source_release(solid_a);
		obs_source_release(solid_b);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		for (const char *n : {"Act A [V]", "Act B [V]", "Act A", "Act B", "solid a", "solid b"}) {
			bool gone = wait_until(
				[&] {
					obs_source_t *s = obs_get_source_by_name(n);
					if (s)
						obs_source_release(s);
					return !s;
				},
				3000);
			CHECK(gone, "'%s' was released but is still alive", n);
		}
	}

	// ---------------------------------------------------------------- profile, exit, video change, hotkey, keys
	apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", false); });
	step("a profile change while live stops the stream and loads the settings of the new profile");
	{
		auto r1 = receiver("profile.mkv");
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}));
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGING);
		CHECK(wait_until([] { return idle(); }, 15000), "status '%s'", status().c_str());
		nothing_left("after the profile changed");
		r1->stop();
		// the window of the old profile is still open (we keep its source) when the profile changes
		obs_source_t *old_src = obs_source_get_ref(g_picture);
		obs_data_t *old_vals = obs_data_create();
		{
			obs_data_t *c0 = obs_source_get_settings(old_src);
			obs_data_apply(old_vals, c0);
			obs_data_release(c0);
		}
		fake_frontend_set_profile_path((g_dir + "/profile2").c_str());
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGED);
		fake_frontend_release_source(); // the plugin made a new source for the new profile: open its window
		g_picture = nullptr;
		fake_frontend_menu(0);
		g_picture = fake_frontend_opened_source();
		CHECK(g_picture != nullptr && g_picture != old_src);
		obs_data_t *cfg = obs_source_get_settings(g_picture);
		CHECK(!obs_data_get_bool(cfg, "dest1_enabled"), "settings of the old profile are still there");
		obs_data_release(cfg);
		// Cancel in the old window: it clears its settings and puts the old values back
		{
			obs_data_t *c1 = obs_source_get_settings(old_src);
			obs_data_clear(c1);
			obs_data_release(c1);
			obs_source_update(old_src, old_vals);
		}
		CHECK(run("test -e '" + g_dir + "/profile2/ntj-vertical.json' && echo yes || echo no") == "no\n",
		      "the old profile's settings were written into the new profile's file");
		cfg = obs_source_get_settings(g_picture);
		CHECK(!obs_data_get_bool(cfg, "dest1_enabled"), "the old window changed the new profile");
		obs_data_release(cfg);
		CHECK(idle(), "status '%s'", status().c_str());
		obs_data_release(old_vals);
		obs_source_release(old_src);
		fake_frontend_set_profile_path((g_dir + "/profile1").c_str());
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGED);
		fake_frontend_release_source();
		g_picture = nullptr;
		fake_frontend_menu(0);
		g_picture = fake_frontend_opened_source();
		CHECK(g_picture != nullptr);
		cfg = obs_source_get_settings(g_picture);
		CHECK(obs_data_get_bool(cfg, "dest1_enabled") && std::string(obs_data_get_string(cfg, "dest1_server")) != "",
		      "the settings of the first profile did not come back");
		obs_data_release(cfg);
	}

	step("a profile change while a stop is still under way: OBS can change its size at once");
	{
		SilentServer silent;
		CHECK(silent.ok());
		clear_dests();
		set_dest(1, true, silent.url(), "bench");
		toggle();
		CHECK(running() && dest_state(1) == "Connecting", "status '%s', state '%s'", status().c_str(), dest_state(1).c_str());
		sleep_s(1); // the output is inside its connect attempt now
		CHECK(obs_video_active(), "the callback on OBS's video is not there: this step tests nothing");
		toggle();
		sleep_s(0.5);
		CHECK(status() == "Stopping", "status '%s'", status().c_str());
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGING);
		CHECK(!obs_video_active(), "the plugin still holds OBS's video after the event");
		int r = reset_main_size(480, 272);
		CHECK(r == OBS_VIDEO_SUCCESS, "OBS could not set the size of the new profile (code %d)", r);
		obs_video_info now = {};
		CHECK(obs_get_video_info(&now) && now.output_width == 480 && now.output_height == 272, "the size is %ux%u",
		      now.output_width, now.output_height);
		CHECK(status() == "Stopping", "the stop ended too early for this step: '%s'", status().c_str());
		silent.close();
		CHECK(wait_until([] { return idle(); }, 40000), "status '%s'", status().c_str());
		nothing_left("after the profile changed during a stop");
		r = reset_main_size(kMainW, kMainH);
		CHECK(r == OBS_VIDEO_SUCCESS, "code %d", r);
	}

	step("a stop inside a connect attempt: OBS's connect thread is not joined while it detaches itself");
	{
		CHECK(g_joins > 0, "the join of the C library is not watched: this step tests nothing");
		const int in_join_before = g_detached_in_join;
		for (int round = 0; round < 3; round++) { // a crash needs several threads that end together, so all 8 destinations
			SilentServer silent;
			CHECK(silent.ok());
			const int self_before = g_self_detached;
			clear_dests();
			for (int i = 1; i <= 8; i++)
				set_dest(i, true, silent.url(), "bench" + std::to_string(i));
			toggle();
			CHECK(running() && debug().outputs == 8, "status '%s', outputs %d", status().c_str(), debug().outputs);
			sleep_s(0.5);
			toggle();
			sleep_s(0.5);
			CHECK(status() == "Stopping" && debug().outputs == 8, "status '%s', outputs %d", status().c_str(), debug().outputs);
			silent.close();
			const double took = seconds_of([] { wait_until([] { return idle(); }, 40000); });
			std::printf("    the stop ended %.2f s after the server had gone\n", took);
			CHECK(idle() && took < 5, "%.2f s, status '%s'", took, status().c_str());
			CHECK(g_self_detached - self_before >= 8, "round %d: only %d connect threads were seen to detach themselves: this step tests nothing",
			      round + 1, g_self_detached - self_before);
			CHECK(g_detached_in_join == in_join_before, "round %d: %d threads detached themselves while they were joined", round + 1,
			      g_detached_in_join - in_join_before);
		}
		nothing_left("after the stops inside a connect");
	}

	step("the same inside an attempt to connect again, in the pause before it, and in the moment of the first connect");
	const int in_join_before = g_detached_in_join, self_before = g_self_detached;
	for (const bool inside : {false, true}) {
		std::string err;
		const int port = next_port();
		auto r1 = bench::Receiver::start(port, g_dir + "/again.mkv", err);
		CHECK(r1 != nullptr, "%s", err.c_str());
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		r1->stop();
		SilentServer silent(port); // the same address does not answer any more
		CHECK(silent.ok());
		CHECK(wait_until([] { return dest_state(1).rfind("Connection lost, trying again", 0) == 0; }, 10000), "state '%s'", dest_state(1).c_str());
		sleep_s(inside ? 4 : 0.5); // OBS connects again after 2 s
		toggle();
		if (inside) {
			sleep_s(0.5);
			CHECK(status() == "Stopping", "status '%s': this step tests nothing", status().c_str());
			silent.close();
		}
		const double took = seconds_of([] { wait_until([] { return idle(); }, 40000); });
		std::printf("    %s: the stop took %.2f s\n", inside ? "inside the attempt, after the server had gone" : "in the pause", took);
		CHECK(idle() && took < 5, "%.2f s, status '%s'", took, status().c_str());
	}
	for (int round = 0; round < 6; round++) {
		std::string err;
		auto r1 = bench::Receiver::start(next_port(), g_dir + "/moment.mkv", err);
		CHECK(r1 != nullptr, "%s", err.c_str());
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		toggle();
		sleep_s(0.02 * round);
		toggle();
		CHECK(wait_until([] { return idle(); }, 15000), "round %d: status '%s'", round + 1, status().c_str());
		r1->stop();
	}
	// two first connects, one line that connects again, and the six above
	CHECK(g_self_detached - self_before >= 9, "only %d connect threads were seen to detach themselves: this step tests nothing",
	      g_self_detached - self_before);
	CHECK(g_detached_in_join == in_join_before, "%d threads detached themselves while they were joined", g_detached_in_join - in_join_before);
	nothing_left("after the stops around a connect");

	step("a profile change right after Stop: a destination that is saying goodbye does not wait for pictures that no longer come");
	{
		auto r1 = receiver("profile_stop.mkv");
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}), "status '%s'", status().c_str());
		toggle();
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGING);
		CHECK(!obs_video_active(), "the plugin still holds OBS's video after the event");
		CHECK(wait_until([] { return idle(); }, 4000), "status '%s'", status().c_str());
		wait_until([] { return idle(); }, 15000);
		nothing_left("after the profile changed right after Stop");
		r1->stop();
	}

	step("the same with the canvas of a [V] scene: it is gone when the event returns");
	{
		obs_scene_t *vs = obs_scene_create("Profile [V]");
		obs_scene_add(vs, bands);
		apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", true); });
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		SilentServer silent;
		CHECK(silent.ok());
		clear_dests();
		set_dest(1, true, silent.url(), "bench");
		toggle();
		CHECK(running() && debug().canvases == 1, "status '%s', canvases %d", status().c_str(), debug().canvases);
		sleep_s(1);
		toggle();
		sleep_s(0.5);
		CHECK(status() == "Stopping", "status '%s'", status().c_str());
		std::thread later([&] {
			sleep_s(1);
			silent.close();
		});
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGING);
		NtjVerticalDebug d = debug();
		CHECK(d.canvases == 0 && d.encoders == 0 && d.outputs == 0, "canvases %d encoders %d outputs %d", d.canvases, d.encoders,
		      d.outputs);
		CHECK(!obs_video_active());
		CHECK(idle(), "status '%s'", status().c_str());
		later.join();
		wait_until([] { return idle(); }, 40000);
		nothing_left("after the profile changed during a stop, with the canvas");
		apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", false); });
		drop_scene(vs);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
	}

	step("a profile change while a normal destination is inside its connect: the event waits for it, OBS's video is not freed under it");
	for (const bool follow : {true, false}) {
		std::printf("    %s\n", follow ? "OBS's stream ends the whole session" : "OBS's stream ends the normal destinations only");
		auto r1 = receiver("late_v.mkv");
		const int port = next_port();
		std::string err;
		auto r2 = bench::Receiver::start(port, g_dir + "/late_n.mkv", err);
		CHECK(r2 != nullptr, "%s", err.c_str());
		LateServer late(port);
		CHECK(late.ok());
		clear_dests();
		apply([&](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", follow); });
		set_dest(1, true, r1->url(), "bench");
		set_dest(2, false, late.url(), "bench");
		MainStream main_stream;
		CHECK(main_stream.start());
		if (!follow)
			toggle();
		CHECK(live_states({1}), "status '%s', state '%s'", status().c_str(), dest_state(1).c_str());
		CHECK(dest_state(2) == "Connecting", "state '%s'", dest_state(2).c_str());
		// the vertical destination is stopped at once and does not keep the AAC encoder active for the late connect
		obs_output_t *audio_user = obs_output_create("ntj_test_audio_user", "audio user", nullptr, nullptr);
		obs_output_set_audio_encoder(audio_user, main_stream.stream->audio_encoder(), 0);
		CHECK(obs_output_start(audio_user));
		sleep_s(1);
		main_stream.stop();
		sleep_s(0.5);
		CHECK(debug().outputs >= 1 && dest_state(2) == "Stopping", "outputs %d, state '%s': this step tests nothing", debug().outputs,
		      dest_state(2).c_str());
		CHECK(follow ? status() == "Stopping" : running(), "status '%s'", status().c_str());
		std::thread later([&] { // both ends of a slow connect: it fails, or it succeeds after all
			sleep_s(1);
			if (follow)
				late.close();
			else
				late.answer();
		});
		const double took = seconds_of([] { fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGING); });
		std::printf("    the event took %.2f s\n", took);
		CHECK(took < 4.5, "%.2f s", took);
		CHECK(dest_state(2) != "Stopping" && dest_state(2) != "Live", "the normal destination is still there: '%s'", dest_state(2).c_str());
		CHECK(!obs_video_active(), "the plugin still holds OBS's video after the event");
		int r = reset_main_size(480, 272);
		CHECK(r == OBS_VIDEO_SUCCESS && main_size_is(480, 272), "OBS could not set the size of the new profile (code %d)", r);
		later.join();
		CHECK(wait_until([] { return idle(); }, 15000), "status '%s'", status().c_str());
		run_ui_tasks();
		CHECK(g_resets_asked == 0, "OBS had its size already, and was asked %d times", g_resets_asked);
		late.close();
		obs_output_stop(audio_user);
		CHECK(wait_until([&] { return !obs_output_active(audio_user); }, 3000));
		obs_output_release(audio_user);
		nothing_left("after the profile changed during the connect of a normal destination");
		r1->stop();
		r2->stop();
		r = reset_main_size(kMainW, kMainH);
		CHECK(r == OBS_VIDEO_SUCCESS, "code %d", r);
	}

	step("the same, but the server does not answer for longer than the window waits: OBS keeps its video, and takes the new size later");
	{
		const int port = next_port();
		std::string err;
		auto r1 = bench::Receiver::start(port, g_dir + "/very_late.mkv", err);
		CHECK(r1 != nullptr, "%s", err.c_str());
		LateServer late(port);
		CHECK(late.ok());
		clear_dests();
		apply([&](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", true); });
		set_dest(1, false, late.url(), "bench");
		MainStream main_stream;
		CHECK(main_stream.start());
		CHECK(wait_until([] { return running() && dest_state(1) == "Connecting"; }, 5000), "status '%s', state '%s'", status().c_str(),
		      dest_state(1).c_str());
		obs_output_t *audio_user = obs_output_create("ntj_test_audio_user", "audio user", nullptr, nullptr);
		obs_output_set_audio_encoder(audio_user, main_stream.stream->audio_encoder(), 0);
		CHECK(obs_output_start(audio_user));
		sleep_s(1);
		main_stream.stop();
		sleep_s(0.5);
		CHECK(debug().outputs == 1 && status() == "Stopping", "outputs %d, status '%s'", debug().outputs, status().c_str());
		// OBS's settings window can reset the video too, and sends no event before it
		int r = reset_main_size(480, 272);
		CHECK(r == OBS_VIDEO_CURRENTLY_ACTIVE, "OBS freed the video of an output that is still connecting (code %d)", r);
		const double took = seconds_of([] { fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGING); });
		std::printf("    the event took %.2f s\n", took);
		CHECK(took > 4 && took < 7, "%.2f s", took);
		CHECK(debug().outputs == 1, "outputs %d", debug().outputs);
		r = reset_main_size(480, 272);
		CHECK(r == OBS_VIDEO_CURRENTLY_ACTIVE && main_size_is(kMainW, kMainH), "code %d", r);
		CHECK(status().find("Stopping. A server does not answer") == 0, "status '%s'", status().c_str());
		CHECK(log_contains("OBS keeps its video settings until the stop has ended"));
		CHECK(g_resets_asked == 0, "OBS was asked %d times", g_resets_asked);
		late.answer(); // the connect succeeds now, after the stop, with the encoders of a stream that has ended
		CHECK(wait_until([] { return idle(); }, 15000), "status '%s'", status().c_str());
		obs_output_stop(audio_user);
		CHECK(wait_until([&] { return !obs_output_active(audio_user); }, 3000));
		obs_output_release(audio_user);
		wait_until([] { run_ui_tasks(); return g_resets_asked > 0; }, 3000);
		CHECK(g_resets_asked == 1 && g_reset_code == OBS_VIDEO_SUCCESS && main_size_is(480, 272), "asked %d times, code %d", g_resets_asked,
		      g_reset_code);
		late.close();
		nothing_left("after the profile changed and a server answered late");
		r1->stop();
		r = reset_main_size(kMainW, kMainH);
		CHECK(r == OBS_VIDEO_SUCCESS, "code %d", r);
		g_resets_asked = 0;
	}

	step("the wait has the same end with the canvas of a [V] scene");
	{
		obs_scene_t *vs = obs_scene_create("Late [V]");
		obs_scene_add(vs, bands);
		apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", true); });
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		SilentServer silent;
		CHECK(silent.ok());
		clear_dests();
		set_dest(1, true, silent.url(), "bench");
		toggle();
		CHECK(running() && debug().canvases == 1, "status '%s', canvases %d", status().c_str(), debug().canvases);
		sleep_s(1);
		std::thread limit([&] { // the plugin before this limit waited for as long as the server is silent
			sleep_s(9);
			silent.close();
		});
		const double took = seconds_of([] { fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGING); });
		std::printf("    the event took %.2f s\n", took);
		CHECK(took < 7, "%.2f s", took);
		CHECK(debug().canvases == 1, "canvases %d", debug().canvases);
		int r = reset_main_size(480, 272);
		CHECK(r == OBS_VIDEO_CURRENTLY_ACTIVE, "OBS freed the video of the canvas while an output uses it (code %d)", r);
		limit.join();
		CHECK(wait_until([] { return idle(); }, 15000), "status '%s'", status().c_str());
		wait_until([] { run_ui_tasks(); return g_resets_asked > 0; }, 3000);
		CHECK(g_resets_asked == 1 && g_reset_code == OBS_VIDEO_SUCCESS && main_size_is(480, 272), "asked %d times, code %d", g_resets_asked,
		      g_reset_code);
		nothing_left("after the profile changed and a server was silent, with the canvas");
		apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", false); });
		drop_scene(vs);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		r = reset_main_size(kMainW, kMainH);
		CHECK(r == OBS_VIDEO_SUCCESS, "code %d", r);
		g_resets_asked = 0;
	}

	step("the canvas of a [V] scene while a server does not answer: OBS does not free its video, while live and while stopping");
	for (const bool stopping : {false, true}) {
		std::printf("    the server answers %s\n", stopping ? "after the stop" : "while the session runs");
		obs_scene_t *vs = obs_scene_create("Held [V]");
		obs_scene_add(vs, bands);
		apply([](obs_data_t *d) {
			obs_data_set_bool(d, "use_vscenes", true);
			obs_data_set_bool(d, "follow_obs", false);
		});
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		const int port = next_port();
		std::string err;
		auto r1 = bench::Receiver::start(port, g_dir + (stopping ? "/held_s.mkv" : "/held_r.mkv"), err);
		CHECK(r1 != nullptr, "%s", err.c_str());
		LateServer late(port);
		CHECK(late.ok());
		clear_dests();
		set_dest(1, true, late.url(), "bench");
		// the sound comes from the AAC encoder of a stream that ends: it stays active for the late connect (see register_audio_user)
		MainStream main_stream;
		CHECK(main_stream.start());
		obs_output_t *audio_user = obs_output_create("ntj_test_audio_user", "audio user", nullptr, nullptr);
		obs_output_set_audio_encoder(audio_user, main_stream.stream->audio_encoder(), 0);
		CHECK(obs_output_start(audio_user));
		toggle();
		CHECK(running() && debug().canvases == 1, "status '%s', canvases %d", status().c_str(), debug().canvases);
		main_stream.stop();
		sleep_s(1); // the output is inside its connect attempt, and nothing of OBS's own uses the video any more
		CHECK(dest_state(1) == "Connecting" && running(), "state '%s', status '%s'", dest_state(1).c_str(), status().c_str());
		// what OBS's settings window does on OK: no event comes before it
		int r = reset_main_size(480, 272);
		CHECK(r == OBS_VIDEO_CURRENTLY_ACTIVE && main_size_is(kMainW, kMainH),
		      "OBS freed the video of the canvas while an output is connecting (code %d)", r);
		if (stopping) {
			toggle();
			sleep_s(0.5);
			CHECK(status() == "Stopping" && debug().outputs == 1 && debug().canvases == 1, "status '%s', outputs %d, canvases %d",
			      status().c_str(), debug().outputs, debug().canvases);
			r = reset_main_size(480, 272);
			CHECK(r == OBS_VIDEO_CURRENTLY_ACTIVE && main_size_is(kMainW, kMainH),
			      "OBS freed the video of the canvas during a stop (code %d)", r);
			late.answer(); // the connect succeeds now, after the stop
		} else {
			late.answer();
			CHECK(live_states({1}), "state '%s'", dest_state(1).c_str());
			stop_and_wait();
		}
		CHECK(wait_until([] { return idle(); }, 40000), "status '%s'", status().c_str());
		obs_output_stop(audio_user);
		CHECK(wait_until([&] { return !obs_output_active(audio_user); }, 3000));
		obs_output_release(audio_user);
		late.close();
		nothing_left("after a server that answered late, with the canvas");
		r1->stop();
		CHECK(!obs_video_active(), "the plugin still holds OBS's video after the stop");
		r = reset_main_size(480, 272);
		CHECK(r == OBS_VIDEO_SUCCESS, "code %d", r);
		r = reset_main_size(kMainW, kMainH);
		CHECK(r == OBS_VIDEO_SUCCESS, "code %d", r);
		CHECK(g_resets_asked == 0, "OBS was asked %d times", g_resets_asked);
		apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", false); });
		drop_scene(vs);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
	}

	step("a normal destination that is switched on while the others are being stopped waits for OBS's next stream");
	{
		auto r1 = receiver("closing_v.mkv"), r3 = receiver("closing_3.mkv");
		const int port = next_port();
		std::string err;
		auto r2 = bench::Receiver::start(port, g_dir + "/closing_2.mkv", err);
		CHECK(r1 && r2 && r3, "%s", err.c_str());
		LateServer late(port);
		CHECK(late.ok());
		clear_dests();
		apply([](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", false); });
		set_dest(1, true, r1->url(), "bench");
		set_dest(2, false, late.url(), "bench");
		{
			MainStream main_stream;
			CHECK(main_stream.start());
			toggle();
			CHECK(live_states({1}), "state '%s'", dest_state(1).c_str());
			CHECK(dest_state(2) == "Connecting", "state '%s'", dest_state(2).c_str());
			main_stream.stop();
			g_load_fn(0); // the vertical picture goes on: the speed of this machine is not the subject
		}
		sleep_s(0.5);
		CHECK(running() && dest_state(2) == "Stopping", "status '%s', state '%s': this step tests nothing", status().c_str(),
		      dest_state(2).c_str());
		set_dest(3, false, r3->url(), "bench3");
		bool sent = false;
		wait_until([&] { return sent = sent || dest_state(3) == "Live" || dest_state(3) == "Connecting"; }, 6000);
		CHECK(!sent && debug().outputs == 2, "it sends with the encoders of a stream that has ended: '%s', outputs %d",
		      dest_state(3).c_str(), debug().outputs);
		CHECK(dest_state(3) == "Waits for OBS's stream", "state '%s'", dest_state(3).c_str());
		CHECK(dest_state(2) == "Stopping", "the stop ended too early for this step: '%s'", dest_state(2).c_str());
		late.close();
		CHECK(wait_until([] { return debug().outputs == 1; }, 15000), "outputs %d", debug().outputs);
		CHECK(wait_until([] { return count_encoders(OBS_ENCODER_VIDEO) == 1; }, 5000), "the video encoder of the stream that has ended is still there (%d)",
		      count_encoders(OBS_ENCODER_VIDEO));
		CHECK(dest_state(1) == "Live" && dest_state(3) == "Waits for OBS's stream", "states '%s' '%s'", dest_state(1).c_str(),
		      dest_state(3).c_str());
		set_dest(2, false, late.url(), "bench", false);
		{
			MainStream main_stream; // the next stream of OBS starts it
			CHECK(main_stream.start());
			CHECK(live_states({1, 3}), "states '%s' '%s'", dest_state(1).c_str(), dest_state(3).c_str());
			main_stream.stop();
			g_load_fn(0);
		}
		CHECK(wait_until([] { return debug().outputs == 1; }, 15000), "outputs %d", debug().outputs);
		stop_and_wait();
		g_load_fn(-1);
		nothing_left("after a normal destination that was switched on during a stop");
		r1->stop();
		r2->stop();
		r3->stop();
	}

	// what OBS's window shows after a change of the profile, with the settings of that profile
	auto open_profile = [&](const char *dir) {
		run("mkdir -p '" + g_dir + dir + "'");
		fake_frontend_set_profile_path((g_dir + dir).c_str());
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGED);
		fake_frontend_release_source();
		g_picture = nullptr;
		fake_frontend_menu(0);
		g_picture = fake_frontend_opened_source();
		CHECK(g_picture != nullptr);
	};
	// A vertical destination is live, OBS's stream has ended, and a normal destination is still inside its connect attempt.
	auto live_with_a_silent_normal_one = [&](bench::Receiver &r, SilentServer &silent) {
		clear_dests();
		apply([](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", false); });
		set_dest(1, true, r.url(), "bench");
		set_dest(2, false, silent.url(), "bench");
		MainStream main_stream;
		CHECK(main_stream.start());
		toggle();
		CHECK(live_states({1}), "state '%s'", dest_state(1).c_str());
		CHECK(dest_state(2) == "Connecting", "state '%s'", dest_state(2).c_str());
		main_stream.stop();
		g_load_fn(0); // the vertical picture goes on: the speed of this machine is not the subject
		sleep_s(0.5);
		CHECK(running() && dest_state(1) == "Live" && dest_state(2) == "Stopping", "status '%s', states '%s' '%s': this step tests nothing",
		      status().c_str(), dest_state(1).c_str(), dest_state(2).c_str());
	};

	step("Stop while a normal destination of a stream that has ended is still inside its connect: the vertical one ends at once");
	{
		auto r1 = receiver("stop_rest.mkv");
		SilentServer silent;
		CHECK(r1 && silent.ok());
		live_with_a_silent_normal_one(*r1, silent);
		toggle();
		CHECK(status() == "Stopping", "status '%s'", status().c_str());
		const double took = seconds_of([] { wait_until([] { return debug().outputs == 1; }, 8000); });
		std::printf("    the vertical destination was gone after %.2f s\n", took);
		CHECK(took < 4 && dest_state(1) == "Stopped", "%.2f s, state '%s'", took, dest_state(1).c_str());
		CHECK(debug().outputs == 1 && dest_state(2) == "Stopping" && status() == "Stopping", "outputs %d, state '%s', status '%s'", debug().outputs,
		      dest_state(2).c_str(), status().c_str());
		const int r = reset_main_size(480, 272);
		CHECK(r == OBS_VIDEO_CURRENTLY_ACTIVE, "OBS freed the video of an output that is still connecting (code %d)", r);
		silent.close();
		CHECK(wait_until([] { return idle(); }, 15000), "status '%s'", status().c_str());
		g_load_fn(-1);
		nothing_left("after Stop during the stop of a normal destination");
		CHECK(!obs_video_active(), "the plugin still holds OBS's video after the stop");
		r1->stop();
	}

	step("the profile changes in that state and the server stays silent: the window says why, and nothing of the new profile starts");
	for (const bool canvas : {false, true}) {
		std::printf("    %s\n", canvas ? "the canvas of a [V] scene" : "the composed picture");
		auto r1 = receiver(canvas ? "old_c.mkv" : "old_m.mkv");
		SilentServer silent, next; // next: the server of the new profile. An output that connects to it stays there
		CHECK(r1 && silent.ok() && next.ok());
		open_profile("/profile3");
		clear_dests();
		apply([](obs_data_t *d) {
			obs_data_set_string(d, "size", "720x1280");
			obs_data_set_bool(d, "follow_obs", false);
		});
		set_dest(3, true, next.url(), "bench");
		open_profile("/profile1");
		obs_scene_t *vs = nullptr;
		if (canvas) {
			vs = obs_scene_create("Next [V]");
			obs_scene_add(vs, bands);
			apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", true); });
			fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		}
		live_with_a_silent_normal_one(*r1, silent);
		CHECK(debug().canvases == (canvas ? 1 : 0), "canvases %d", debug().canvases);
		const double took = seconds_of([] { fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGING); });
		std::printf("    the event took %.2f s\n", took);
		CHECK(took > 4 && took < 7, "%.2f s", took);
		CHECK(status().find("Stopping. A server does not answer") == 0, "status '%s'", status().c_str());
		CHECK(debug().outputs == 1, "outputs %d: the vertical destination of the profile before still sends", debug().outputs);
		int r = reset_main_size(480, 272);
		CHECK(r == OBS_VIDEO_CURRENTLY_ACTIVE && main_size_is(kMainW, kMainH), "code %d", r);
		open_profile("/profile3");
		bool started = false;
		wait_until([&] { return started = started || debug().outputs > 1 || dest_state(3) == "Connecting" || dest_state(3) == "Live"; }, 5000);
		CHECK(!started, "a destination of the new profile was started in the session that is ending: '%s', outputs %d", dest_state(3).c_str(),
		      debug().outputs);
		CHECK(status().find("Stopping. A server does not answer") == 0, "status '%s'", status().c_str());
		CHECK(g_resets_asked == 0, "OBS was asked %d times", g_resets_asked);
		silent.close();
		next.close();
		CHECK(wait_until([] { return idle(); }, 15000), "status '%s'", status().c_str());
		wait_until([] { run_ui_tasks(); return g_resets_asked > 0; }, 3000);
		CHECK(g_resets_asked == 1 && g_reset_code == OBS_VIDEO_SUCCESS && main_size_is(480, 272), "asked %d times, code %d", g_resets_asked,
		      g_reset_code);
		if (running()) // the plugin before this was repaired could go on here
			stop_and_wait();
		g_load_fn(-1);
		nothing_left("after the profile changed during the stop of a normal destination");
		r = reset_main_size(kMainW, kMainH);
		CHECK(r == OBS_VIDEO_SUCCESS, "code %d", r);
		g_resets_asked = 0;
		open_profile("/profile1");
		if (canvas) {
			apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", false); });
			drop_scene(vs);
			fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		}
		r1->stop();
	}

	// OBS makes a new profile without PROFILE_CHANGING: the list changes, OBS tries to set the size, and then the profile has changed.
	step("a new profile is made while live, or while a stop is under way: OBS gets its new size when the stop has ended");
	for (const int when : {0, 1, 2}) {
		const bool stopping = when == 1, ended = when == 2;
		std::printf("    %s\n", stopping ? "while a stop is under way" : ended ? "the stop ends before the profile has changed" : "while live");
		auto r1 = receiver("made.mkv");
		SilentServer silent;
		CHECK(r1 && silent.ok());
		clear_dests();
		apply([](obs_data_t *d) { obs_data_set_bool(d, "follow_obs", false); });
		set_dest(1, true, stopping ? silent.url() : r1->url(), "bench");
		toggle();
		if (stopping) {
			CHECK(running(), "status '%s'", status().c_str());
			sleep_s(1);
			toggle();
			CHECK(status() == "Stopping", "status '%s'", status().c_str());
		} else
			CHECK(live_states({1}), "state '%s'", dest_state(1).c_str());
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_LIST_CHANGED);
		int r = reset_main_size(480, 272);
		CHECK(r == OBS_VIDEO_CURRENTLY_ACTIVE, "code %d: this step tests nothing", r);
		if (ended)
			stop_and_wait();
		const double took = seconds_of([&] { open_profile(("/made" + std::to_string(when + 1)).c_str()); });
		CHECK(took < 2, "OBS's window waited %.2f s", took);
		if (stopping) {
			CHECK(status() == "Stopping. OBS keeps the video size of the profile before until this has ended", "status '%s'", status().c_str());
			run_ui_tasks();
			CHECK(g_resets_asked == 0, "OBS was asked %d times before the stop had ended", g_resets_asked);
			silent.close();
		}
		CHECK(wait_until([] { return idle(); }, 15000), "status '%s'", status().c_str());
		wait_until([] { run_ui_tasks(); return g_resets_asked > 0; }, 3000);
		CHECK(g_resets_asked == 1 && g_reset_code == OBS_VIDEO_SUCCESS && main_size_is(480, 272), "asked %d times, code %d", g_resets_asked,
		      g_reset_code);
		nothing_left("after a new profile was made");
		r1->stop();
		r = reset_main_size(kMainW, kMainH);
		CHECK(r == OBS_VIDEO_SUCCESS, "code %d", r);
		g_resets_asked = 0;
		// nothing runs: the size was set at once, and OBS is not asked again
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_LIST_CHANGED);
		r = reset_main_size(kMainW, kMainH);
		CHECK(r == OBS_VIDEO_SUCCESS, "code %d", r);
		open_profile("/profile1");
		run_ui_tasks();
		CHECK(g_resets_asked == 0, "OBS was asked %d times", g_resets_asked);
	}

	step("the profile is renamed while live: OBS copies its files and does not touch its video, and the stream goes on");
	{
		auto r1 = receiver("renamed.mkv");
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}), "state '%s'", dest_state(1).c_str());
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_LIST_CHANGED);
		run("cp -r '" + g_dir + "/profile1' '" + g_dir + "/renamed'");
		open_profile("/renamed");
		sleep_s(4); // changes of the settings are applied after 2 s, and a session without destinations ends 3 s later
		CHECK(running() && dest_state(1) == "Live" && debug().outputs == 1, "status '%s', state '%s'", status().c_str(), dest_state(1).c_str());
		stop_and_wait();
		run_ui_tasks();
		CHECK(g_resets_asked == 0, "OBS was asked %d times", g_resets_asked);
		nothing_left("after the profile was renamed");
		open_profile("/profile1");
		r1->stop();
	}

	step("the same with a [V] scene: the canvas goes on showing that scene");
	{
		apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", true); });
		obs_data_t *sd = obs_data_create();
		obs_data_set_string(sd, "mode", "solid");
		obs_data_set_int(sd, "color", 0xFFFF00FF); // magenta
		obs_source_t *solid = obs_source_create("ntj_test_pattern", "renamed solid", sd, nullptr);
		obs_data_release(sd);
		obs_scene_t *vs = obs_scene_create("Program [V]");
		obs_scene_add(vs, solid);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
		auto r1 = receiver("renamedv.mkv");
		clear_dests();
		set_dest(1, true, r1->url(), "bench");
		const auto started = std::chrono::steady_clock::now();
		toggle();
		CHECK(live_states({1}) && debug().canvases == 1, "state '%s'", dest_state(1).c_str());
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_LIST_CHANGED);
		run("cp -r '" + g_dir + "/profile1' '" + g_dir + "/renamedv'");
		open_profile("/renamedv");
		CHECK(obs_source_active(solid), "the [V] scene is not active any more");
		CHECK(sent_beyond_now(started, 2), "the pictures after the event did not go out: the file cannot show them");
		CHECK(running() && dest_state(1) == "Live", "status '%s', state '%s'", status().c_str(), dest_state(1).c_str());
		stop_and_wait();
		CHECK(!obs_source_active(solid), "the [V] scene stays active after the stop");
		nothing_left("after the profile was renamed with a [V] scene");
		r1->stop();
		Probe p = probe(g_dir + "/renamedv.mkv");
		Image a = grab(g_dir + "/renamedv.mkv", p.duration - 1.0, p);
		IS_COLOR(a, 360, 100, 255, 0, 255);
		IS_COLOR(a, 360, 640, 255, 0, 255);
		open_profile("/profile1");
		apply([](obs_data_t *d) { obs_data_set_bool(d, "use_vscenes", false); });
		drop_scene(vs);
		obs_source_release(solid);
		fake_frontend_fire(OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED);
	}

	step("the video settings of OBS change while live");
	{
		auto r1 = receiver("reset.mkv");
		set_dest(1, true, r1->url(), "bench");
		toggle();
		CHECK(live_states({1}));
		calldata_t cd;
		calldata_init(&cd);
		signal_handler_signal(obs_get_signal_handler(), "video_reset", &cd);
		calldata_free(&cd);
		CHECK(wait_until([] { return idle(); }, 15000), "status '%s'", status().c_str());
		nothing_left("after the video reset");
		r1->stop();
	}

	step("the hotkey starts and stops; its binding is saved in the scene collection without keys");
	{
		auto r1 = receiver("hotkey.mkv");
		set_dest(1, true, r1->url(), "bench");
		obs_hotkey_enable_callback_rerouting(true);
		obs_hotkey_id id = OBS_INVALID_HOTKEY_ID;
		obs_enum_hotkeys(
			[](void *p, size_t i, obs_hotkey_t *k) {
				(void)i;
				if (std::string(obs_hotkey_get_name(k)) == "ntj_vertical.toggle")
					*(obs_hotkey_id *)p = obs_hotkey_get_id(k);
				return true;
			},
			&id);
		CHECK(id != OBS_INVALID_HOTKEY_ID);
		obs_hotkey_trigger_routed_callback(id, true);
		obs_hotkey_trigger_routed_callback(id, false);
		CHECK(live_states({1}), "status '%s'", status().c_str());
		obs_hotkey_trigger_routed_callback(id, true);
		obs_hotkey_trigger_routed_callback(id, false);
		CHECK(wait_until([] { return idle(); }, 15000), "status '%s'", status().c_str());
		r1->stop();
		obs_data_t *save = obs_data_create();
		fake_frontend_save(true, save);
		obs_data_array_t *arr = obs_data_get_array(save, "ntj_vertical_hotkey");
		CHECK(arr != nullptr);
		obs_data_array_release(arr);
		std::string json = obs_data_get_json(save);
		CHECK(json.find("SECRETKEY") == std::string::npos && json.find("bench") == std::string::npos,
		      "a key is in the data of the scene collection");
		obs_data_release(save);
	}

	step("keys: never in the log, only in the file of the profile");
	{
		CHECK(!log_contains("SECRETKEY-9f3a71"), "the key of the refused destination is in the log");
		CHECK(!log_contains("9f3a71"), "part of the key is in the log");
		std::string f = run("cat '" + g_dir + "/profile1/ntj-vertical.json'");
		CHECK(f.find("SECRETKEY-9f3a71") != std::string::npos || f.find("dest1_key") != std::string::npos,
		      "the settings are not in the profile folder");
	}

	step("settings that cannot be written: the window and the log say so, and the next change tries again");
	{
		const std::string file = g_dir + "/profile1/ntj-vertical.json";
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Saved 1"); });
		run("mkdir '" + file + ".tmp'"); // the file that is written first cannot be opened: also true for root
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Not saved 1"); });
		CHECK(wait_until([] { return status().find("THE SETTINGS CANNOT BE SAVED") == 0; }, 3000), "status '%s'", status().c_str());
		CHECK(log_contains("cannot save the settings"));
		CHECK(run("cat '" + file + "'").find("Not saved 1") == std::string::npos, "the test could write the file");
		// the old value again (also what Cancel does): the file holds exactly these values, so nothing is unsaved
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Saved 1"); });
		CHECK(status().find("CANNOT BE SAVED") == std::string::npos, "status '%s'", status().c_str());
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Not saved 1"); });
		CHECK(status().find("CANNOT BE SAVED") != std::string::npos, "status '%s'", status().c_str());
		run("rmdir '" + file + ".tmp'");
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Saved 2"); });
		CHECK(wait_until([] { return status().find("CANNOT BE SAVED") == std::string::npos; }, 3000), "status '%s'", status().c_str());
		CHECK(run("cat '" + file + "'").find("Saved 2") != std::string::npos, "the settings are not in the file");
	}

	step("a disk that is full, with settings of less than 4 KB: the write fails only when the buffer is flushed");
	{
		const std::string file = g_dir + "/profile1/ntj-vertical.json";
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Good 1"); });
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Good 2"); });
		const std::string good = run("cat '" + file + "'"), bak = run("cat '" + file + ".bak'");
		CHECK(good.find("Good 2") != std::string::npos && bak.find("Good 1") != std::string::npos);
		CHECK(good.size() > 100 && good.size() < 3900, "the settings are %zu bytes: this step tests nothing", good.size());
		auto unsaved = [] { return status().find("THE SETTINGS CANNOT BE SAVED") == 0; };
		// /dev/full takes the bytes of a write as long as they stay in the buffer
		for (const char *name : {"Not saved 1", "Not saved 2"}) { // the second one would push the good settings out of the .bak
			run("ln -sfn /dev/full '" + file + ".tmp'");
			apply([&](obs_data_t *d) { obs_data_set_string(d, "dest3_name", name); });
			CHECK(unsaved(), "status '%s'", status().c_str());
			CHECK(run("head -c 8000 '" + file + "' 2>&1") == good, "the good settings were replaced by a file that was not written");
			CHECK(run("head -c 8000 '" + file + ".bak' 2>&1") == bak, "the .bak was replaced after a write that failed");
			CHECK(run("test -e '" + file + ".tmp' -o -L '" + file + ".tmp' && echo there") == "", "a part of the settings is left behind");
			run("test -L '" + file + "' && cp /dev/null '" + file + ".x' && mv '" + file + ".x' '" + file + "'"); // if it failed: go on
		}
		// back to what the file holds: nothing is unsaved, whether there is room or not
		run("ln -sfn /dev/full '" + file + ".tmp'");
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Good 2"); });
		CHECK(!unsaved(), "the file holds these values, and the window says that they are not saved");
		CHECK(run("head -c 8000 '" + file + "' 2>&1") == good);
		run("mv '" + file + ".tmp' '" + g_dir + "/used'");

		// the .bak cannot be replaced: nothing is changed
		run("mv '" + file + ".bak' '" + g_dir + "/bak' && mkdir '" + file + ".bak' && touch '" + file + ".bak/x'");
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Not saved 3"); });
		CHECK(unsaved(), "status '%s'", status().c_str());
		CHECK(run("head -c 8000 '" + file + "' 2>&1") == good, "the good settings are gone");
		run("mv '" + file + ".bak' '" + g_dir + "/bakdir'");

		// a window that is already open: the text changes with its buttons, as the README says
		obs_properties_t *props = obs_source_properties(g_picture);
		auto shown = [&] { return std::string(obs_property_description(obs_properties_get(props, "status"))); };
		CHECK(shown().find("CANNOT BE SAVED") != std::string::npos && shown().find("Refresh the state") != std::string::npos, "'%s'",
		      shown().c_str());
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Saved 3"); });
		CHECK(run("cat '" + file + "'").find("Saved 3") != std::string::npos, "the settings are not in the file");
		obs_property_button_clicked(obs_properties_get(props, "refresh"), nullptr);
		CHECK(shown().find("CANNOT BE SAVED") == std::string::npos, "'%s'", shown().c_str());
		obs_properties_destroy(props);
	}

	step("the warning belongs to one profile: a window that still holds the settings of another one does not change it");
	{
		const std::string one = g_dir + "/profile1/ntj-vertical.json", two = g_dir + "/profile2/ntj-vertical.json";
		auto unsaved = [] { return status().find("THE SETTINGS CANNOT BE SAVED") == 0; };
		auto name = [](obs_source_t *src, const char *text) {
			obs_data_t *d = obs_data_create();
			obs_data_set_string(d, "dest3_name", text);
			obs_source_update(src, d);
			obs_data_release(d);
		};
		auto change_profile = [&](const char *dir) {
			fake_frontend_set_profile_path((g_dir + dir).c_str());
			fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_CHANGED);
			fake_frontend_release_source();
			g_picture = nullptr;
			fake_frontend_menu(0);
			g_picture = fake_frontend_opened_source();
		};
		obs_source_t *old_window = obs_source_get_ref(g_picture);
		change_profile("/profile2");
		CHECK(g_picture && g_picture != old_window);
		run("mkdir '" + two + ".tmp'");
		name(g_picture, "New profile");
		CHECK(unsaved(), "status '%s'", status().c_str());
		name(old_window, "Old window 1");
		CHECK(run("cat '" + one + "'").find("Old window 1") != std::string::npos);
		CHECK(unsaved(), "the write of the old window took the warning of the new profile away");
		run("rmdir '" + two + ".tmp'");
		name(g_picture, "New profile 2");
		CHECK(!unsaved() && run("cat '" + two + "'").find("New profile 2") != std::string::npos, "status '%s'", status().c_str());
		run("mkdir '" + one + ".tmp'");
		name(old_window, "Old window 2");
		CHECK(!unsaved(), "the failed write of the old window shows in the window of the new profile");
		run("rmdir '" + one + ".tmp'");
		obs_source_release(old_window);
		change_profile("/profile1");
		CHECK(g_picture != nullptr);

		// The operator makes room and does not change a setting: what was not saved is tried again before it would be lost.
		// The text says when that is.
		name(g_picture, "Kept 1");
		name(g_picture, "Kept 2");
		const std::string good = run("cat '" + one + "'"), bak = run("cat '" + one + ".bak'");
		CHECK(good.find("Kept 2") != std::string::npos && bak.find("Kept 1") != std::string::npos);
		run("ln -sfn /dev/full '" + one + ".tmp'");
		name(g_picture, "Before the profile changes");
		CHECK(unsaved() && status().find("lost when the profile changes or OBS closes") != std::string::npos, "status '%s'", status().c_str());
		change_profile("/profile2"); // there is room now (the test's stand-in for a full disk is gone after one write)
		CHECK(run("cat '" + one + "'").find("Before the profile changes") != std::string::npos,
		      "the settings that could not be saved are lost with the change of the profile");
		CHECK(!unsaved(), "status '%s'", status().c_str());
		CHECK(run("cat '" + two + "'").find("Before the profile changes") == std::string::npos, "they are in the file of another profile");
		change_profile("/profile1");
		CHECK(g_picture && !unsaved());

		// no room until the end: the good file and its .bak stay as they were, and the log says that something is lost
		const std::string good2 = run("cat '" + one + "'"), bak2 = run("cat '" + one + ".bak'");
		CHECK(bak2 == good, "the .bak is not what was saved before");
		run("mkdir '" + one + ".tmp'");
		name(g_picture, "Lost");
		CHECK(unsaved());
		change_profile("/profile2");
		CHECK(run("cat '" + one + "'") == good2 && run("cat '" + one + ".bak'") == bak2, "a write that failed changed the good files");
		CHECK(log_contains("could not be saved and are lost"));
		run("rmdir '" + one + ".tmp'");
		change_profile("/profile1");

		// OBS copies the folder of the profile when it renames or duplicates it; this is the event before that
		run("mkdir '" + one + ".tmp'");
		name(g_picture, "Before the copy");
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_LIST_CHANGED);
		CHECK(unsaved() && run("cat '" + one + "'") == good2);
		run("rmdir '" + one + ".tmp'");
		fake_frontend_fire(OBS_FRONTEND_EVENT_PROFILE_LIST_CHANGED);
		CHECK(!unsaved() && run("cat '" + one + "'").find("Before the copy") != std::string::npos, "status '%s'", status().c_str());
	}

	step("OBS exits while live, and while a normal destination is inside its connect: everything is down, and the settings source is gone");
	{
		auto r1 = receiver("exit.mkv");
		SilentServer silent;
		CHECK(silent.ok());
		live_with_a_silent_normal_one(*r1, silent);
		const std::string file = g_dir + "/profile1/ntj-vertical.json";
		run("mkdir '" + file + ".tmp'");
		apply([](obs_data_t *d) { obs_data_set_string(d, "dest3_name", "Before the exit"); });
		CHECK(status().find("THE SETTINGS CANNOT BE SAVED") == 0, "status '%s'", status().c_str());
		run("rmdir '" + file + ".tmp'"); // there is room again, and no setting is changed after that
		g_picture = nullptr;
		fake_frontend_release_source(); // OBS's window has closed
		auto t0 = std::chrono::steady_clock::now();
		exited = true;
		int outputs_left = -1;
		std::thread later([&] { // OBS has to wait for the connect attempt, but the vertical destination must not wait for it too
			sleep_s(2);
			outputs_left = debug().outputs;
			silent.close();
		});
		fake_frontend_fire(OBS_FRONTEND_EVENT_EXIT);
		double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		std::printf("    the exit event took %.2f s\n", took);
		CHECK(took < 8, "exit took %.1f s", took);
		later.join();
		g_load_fn(-1);
		CHECK(outputs_left == 1, "outputs %d while OBS waited: the vertical destination was not stopped with the normal one", outputs_left);
		CHECK(run("cat '" + file + "'").find("Before the exit") != std::string::npos,
		      "the settings that could not be saved are lost with the end of OBS");
		nothing_left("after exit");
		r1->stop();
		CHECK(probe(g_dir + "/exit.mkv").w == 720);
	}

	finish();
}
