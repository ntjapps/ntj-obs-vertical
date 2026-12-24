// Tests of the composer (src/compose.cpp) and its geometry (src/layout.cpp). Needs libobs for the
// decoder and the scaler, but no running OBS and no display. All pictures are made here.
#include <media-io/video-scaler.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "check.hpp"
#include "compose.hpp"
#include "layout.hpp"

#ifdef __GLIBC__
// Counts the allocations that happen while g_count is set, to show that compose() makes none.
extern "C" {
void *__libc_malloc(size_t);
void *__libc_calloc(size_t, size_t);
void *__libc_realloc(void *, size_t);
void *__libc_memalign(size_t, size_t);
}
static std::atomic<bool> g_count{false};
static std::atomic<long> g_allocs{0};
static inline void note_alloc()
{
	if (g_count.load(std::memory_order_relaxed))
		g_allocs.fetch_add(1, std::memory_order_relaxed);
}
extern "C" {
void *malloc(size_t n)
{
	note_alloc();
	return __libc_malloc(n);
}
void *calloc(size_t a, size_t b)
{
	note_alloc();
	return __libc_calloc(a, b);
}
void *realloc(void *p, size_t n)
{
	note_alloc();
	return __libc_realloc(p, n);
}
void *memalign(size_t al, size_t n)
{
	note_alloc();
	return __libc_memalign(al, n);
}
void *aligned_alloc(size_t al, size_t n)
{
	note_alloc();
	return __libc_memalign(al, n);
}
int posix_memalign(void **out, size_t al, size_t n)
{
	note_alloc();
	void *p = __libc_memalign(al, n);
	if (!p)
		return 12;
	*out = p;
	return 0;
}
}
#define HAVE_ALLOC_COUNT 1
#endif

// CHECK takes one argument, so the commas of a wait_for call must be inside parentheses.
#define CHECK_WAIT(...) CHECK((wait_for(__VA_ARGS__)))

using namespace ntjv;
namespace fs = std::filesystem;

namespace {

double now_ms()
{
	using namespace std::chrono;
	return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// ---- pictures in the video formats ----

struct TFmt {
	video_format f;
	int planes, bps, sx, sy;
	bool nv;
	int bits;
	bool msb;
	const char *name;
};
const TFmt kNV12 = {VIDEO_FORMAT_NV12, 2, 1, 1, 1, true, 8, false, "NV12"};
const TFmt kI420 = {VIDEO_FORMAT_I420, 3, 1, 1, 1, false, 8, false, "I420"};
const TFmt kI444 = {VIDEO_FORMAT_I444, 3, 1, 0, 0, false, 8, false, "I444"};
const TFmt kP010 = {VIDEO_FORMAT_P010, 2, 2, 1, 1, true, 10, true, "P010"};
const TFmt kI010 = {VIDEO_FORMAT_I010, 3, 2, 1, 1, false, 10, false, "I010"};
const TFmt *const kFormats[] = {&kNV12, &kI420, &kI444, &kP010, &kI010};

struct Yuv {
	float y, u, v;
};

// One picture; usable as the program (video_data) and as the vertical picture (video_frame).
class Frame {
public:
	Frame(const TFmt &f, int w, int h, int pad = 0) : fmt(f), w(w), h(h)
	{
		size_t total = 0, off[3] = {};
		for (int p = 0; p < f.planes; p++) {
			vf.linesize[p] = static_cast<uint32_t>(row_bytes(p) + pad);
			off[p] = total;
			total += static_cast<size_t>(vf.linesize[p]) * rows(p);
		}
		mem.assign(total, 0xA5); // a reused buffer is full of something old
		for (int p = 0; p < f.planes; p++) {
			vf.data[p] = mem.data() + off[p];
			vd.data[p] = vf.data[p];
			vd.linesize[p] = vf.linesize[p];
		}
	}
	int row_bytes(int p) const
	{
		if (p == 0)
			return w * fmt.bps;
		const int cw = w >> fmt.sx;
		return fmt.nv ? cw * 2 * fmt.bps : cw * fmt.bps;
	}
	int rows(int p) const { return p == 0 ? h : h >> fmt.sy; }

	uint8_t *sample(int p, int cx, int cy, int comp) const
	{
		if (p == 0)
			return vf.data[0] + static_cast<size_t>(cy) * vf.linesize[0] + static_cast<size_t>(cx) * fmt.bps;
		if (fmt.nv)
			return vf.data[1] + static_cast<size_t>(cy) * vf.linesize[1] + static_cast<size_t>(cx * 2 + comp) * fmt.bps;
		return vf.data[p] + static_cast<size_t>(cy) * vf.linesize[p] + static_cast<size_t>(cx) * fmt.bps;
	}
	void put(int p, int cx, int cy, int comp, int v8) const
	{
		unsigned v = static_cast<unsigned>(v8) << (fmt.bits - 8);
		if (fmt.msb)
			v <<= 6;
		uint8_t *s = sample(p, cx, cy, comp);
		if (fmt.bps == 1) {
			*s = static_cast<uint8_t>(v);
		} else {
			s[0] = static_cast<uint8_t>(v & 0xFF);
			s[1] = static_cast<uint8_t>(v >> 8);
		}
	}
	float get(int p, int cx, int cy, int comp) const
	{
		const uint8_t *s = sample(p, cx, cy, comp);
		unsigned v = fmt.bps == 1 ? s[0] : static_cast<unsigned>(s[0] | s[1] << 8);
		if (fmt.msb)
			v >>= 6;
		return static_cast<float>(v) / static_cast<float>(1 << (fmt.bits - 8));
	}
	Yuv at(int x, int y) const
	{
		return {get(0, x, y, 0), get(1, x >> fmt.sx, y >> fmt.sy, 0),
			get(fmt.nv ? 1 : 2, x >> fmt.sx, y >> fmt.sy, fmt.nv ? 1 : 0)};
	}
	// x, y, w, h even
	void fill(int x0, int y0, int rw, int rh, Yuv c) const
	{
		for (int y = y0; y < y0 + rh; y++)
			for (int x = x0; x < x0 + rw; x++)
				put(0, x, y, 0, static_cast<int>(c.y));
		for (int y = y0 >> fmt.sy; y < (y0 + rh) >> fmt.sy; y++)
			for (int x = x0 >> fmt.sx; x < (x0 + rw) >> fmt.sx; x++) {
				put(1, x, y, 0, static_cast<int>(c.u));
				put(fmt.nv ? 1 : 2, x, y, fmt.nv ? 1 : 0, static_cast<int>(c.v));
			}
	}

	const TFmt &fmt;
	int w, h;
	std::vector<uint8_t> mem;
	video_frame vf = {};
	video_data vd = {};
};

const Yuv kA = {100, 90, 160}, kB = {180, 170, 100}, kC = {235, 128, 128}, kD = {60, 200, 70};

// The program: a left colour, a right colour, a bar on top and a bar at the bottom.
void make_source(Frame &f)
{
	f.fill(0, 0, f.w / 2, f.h, kA);
	f.fill(f.w / 2, 0, f.w / 2, f.h, kB);
	const int bar = (f.h / 10) & ~1;
	f.fill(0, 0, f.w, bar, kC);
	f.fill(0, f.h - bar, f.w, bar, kD);
}

bool compose(Composer &c, Frame &src, Frame &out)
{
	return c.compose(&src.vd, &out.vf);
}

int g_prints = 0;
void section(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void section(const char *fmt, ...)
{
	g_prints = 0;
	va_list ap;
	va_start(ap, fmt);
	std::vprintf(fmt, ap);
	va_end(ap);
}

bool is_yuv(const Frame &f, int x, int y, Yuv e, float tol)
{
	const Yuv a = f.at(x, y);
	return std::fabs(a.y - e.y) <= tol && std::fabs(a.u - e.u) <= tol && std::fabs(a.v - e.v) <= tol;
}

bool near_yuv(const Frame &f, int x, int y, Yuv e, float tol, const char *what)
{
	if (is_yuv(f, x, y, e, tol))
		return true;
	const Yuv a = f.at(x, y);
	if (g_prints++ >= 6)
		return false;
	std::printf("  %s at (%d,%d): got %.1f %.1f %.1f, wanted %.1f %.1f %.1f\n", what, x, y, a.y, a.u, a.v, e.y, e.u,
		    e.v);
	return false;
}

const Yuv kBlack = {16, 128, 128}; // black of the limited range

// RGB to the 8-bit equivalent of what the video has, with the matrix and range of the vertical video.
Yuv rgb_to_yuv(int r, int g, int b, video_colorspace cs, video_range_type range)
{
	const double kr = cs == VIDEO_CS_601 ? 0.299 : 0.2126, kb = cs == VIDEO_CS_601 ? 0.114 : 0.0722;
	const double kg = 1 - kr - kb;
	const double ey = (kr * r + kg * g + kb * b) / 255.0;
	const double cb = (b / 255.0 - ey) / (2 * (1 - kb)), cr = (r / 255.0 - ey) / (2 * (1 - kr));
	if (range == VIDEO_RANGE_FULL)
		return {static_cast<float>(255 * ey), static_cast<float>(128 + 255 * cb), static_cast<float>(128 + 255 * cr)};
	return {static_cast<float>(16 + 219 * ey), static_cast<float>(128 + 224 * cb), static_cast<float>(128 + 224 * cr)};
}

// ---- files ----

uint32_t crc32_of(const uint8_t *p, size_t n, uint32_t crc = 0)
{
	static uint32_t table[256];
	static bool ready = false;
	if (!ready) {
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++)
				c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
		ready = true;
	}
	crc = ~crc;
	for (size_t i = 0; i < n; i++)
		crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
	return ~crc;
}

void be32(std::vector<uint8_t> &v, uint32_t x)
{
	for (int s = 24; s >= 0; s -= 8)
		v.push_back(static_cast<uint8_t>(x >> s));
}

void png_chunk(std::vector<uint8_t> &out, const char *type, const std::vector<uint8_t> &data)
{
	be32(out, static_cast<uint32_t>(data.size()));
	std::vector<uint8_t> body(type, type + 4);
	body.insert(body.end(), data.begin(), data.end());
	out.insert(out.end(), body.begin(), body.end());
	be32(out, crc32_of(body.data(), body.size()));
}

struct Img {
	int w, h;
	std::vector<uint8_t> rgba;
	Img(int w, int h) : w(w), h(h), rgba(static_cast<size_t>(w) * h * 4, 255) {}
	void set(int x, int y, int r, int g, int b, int a = 255)
	{
		uint8_t *p = &rgba[(static_cast<size_t>(y) * w + x) * 4];
		p[0] = static_cast<uint8_t>(r);
		p[1] = static_cast<uint8_t>(g);
		p[2] = static_cast<uint8_t>(b);
		p[3] = static_cast<uint8_t>(a);
	}
	void rect(int x0, int y0, int x1, int y1, int r, int g, int b, int a = 255)
	{
		for (int y = y0; y < y1; y++)
			for (int x = x0; x < x1; x++)
				set(x, y, r, g, b, a);
	}
};

// A PNG with the data in stored (not compressed) deflate blocks: enough for tests and short to write.
std::vector<uint8_t> png_bytes(const Img &img)
{
	std::vector<uint8_t> raw;
	for (int y = 0; y < img.h; y++) {
		raw.push_back(0);
		raw.insert(raw.end(), img.rgba.begin() + static_cast<size_t>(y) * img.w * 4,
			   img.rgba.begin() + static_cast<size_t>(y + 1) * img.w * 4);
	}
	std::vector<uint8_t> z = {0x78, 0x01};
	for (size_t pos = 0; pos < raw.size() || pos == 0;) {
		const size_t n = std::min<size_t>(65535, raw.size() - pos);
		const bool last = pos + n >= raw.size();
		z.push_back(last ? 1 : 0);
		z.push_back(static_cast<uint8_t>(n & 0xFF));
		z.push_back(static_cast<uint8_t>(n >> 8));
		z.push_back(static_cast<uint8_t>(~n & 0xFF));
		z.push_back(static_cast<uint8_t>((~n >> 8) & 0xFF));
		z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
		pos += n;
		if (last)
			break;
	}
	uint32_t a = 1, b = 0;
	for (uint8_t c : raw) {
		a = (a + c) % 65521;
		b = (b + a) % 65521;
	}
	be32(z, b << 16 | a);

	std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
	std::vector<uint8_t> ihdr;
	be32(ihdr, static_cast<uint32_t>(img.w));
	be32(ihdr, static_cast<uint32_t>(img.h));
	ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0}); // 8 bit RGBA
	png_chunk(out, "IHDR", ihdr);
	png_chunk(out, "IDAT", z);
	png_chunk(out, "IEND", {});
	return out;
}

bool write_file(const std::string &path, const std::vector<uint8_t> &bytes)
{
	std::ofstream f(path, std::ios::binary);
	f.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	return static_cast<bool>(f);
}

// A 24-bit BMP (bottom-up), to get a picture without alpha through another decoder path.
std::vector<uint8_t> bmp_bytes(const Img &img)
{
	const int ls = (img.w * 3 + 3) & ~3;
	std::vector<uint8_t> v(54 + static_cast<size_t>(ls) * img.h, 0);
	auto le32 = [&](size_t at, uint32_t x) {
		for (int i = 0; i < 4; i++)
			v[at + i] = static_cast<uint8_t>(x >> (8 * i));
	};
	v[0] = 'B';
	v[1] = 'M';
	le32(2, static_cast<uint32_t>(v.size()));
	le32(10, 54);
	le32(14, 40);
	le32(18, static_cast<uint32_t>(img.w));
	le32(22, static_cast<uint32_t>(img.h));
	v[26] = 1;
	v[28] = 24;
	for (int y = 0; y < img.h; y++)
		for (int x = 0; x < img.w; x++) {
			const uint8_t *p = &img.rgba[(static_cast<size_t>(y) * img.w + x) * 4];
			uint8_t *d = &v[54 + static_cast<size_t>(img.h - 1 - y) * ls + static_cast<size_t>(x) * 3];
			d[0] = p[2];
			d[1] = p[1];
			d[2] = p[0];
		}
	return v;
}

struct TempDir {
	std::string path;
	TempDir()
	{
		char tpl[] = "/tmp/ntjcompose.XXXXXX";
		path = mkdtemp(tpl);
	}
	~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
	std::string file(const char *name) const { return path + "/" + name; }
};

// ---- helpers for the checks ----

constexpr int kW = 1920, kH = 1080;

ComposeConfig config(const TFmt &f, int sw = kW, int sh = kH, video_range_type range = VIDEO_RANGE_PARTIAL,
		     video_colorspace cs = VIDEO_CS_709)
{
	ComposeConfig c;
	c.src_w = static_cast<uint32_t>(sw);
	c.src_h = static_cast<uint32_t>(sh);
	c.format = f.f;
	c.colorspace = cs;
	c.range = range;
	return c;
}

std::unique_ptr<Composer> make(const ComposeConfig &c, const View &v = View())
{
	std::string err;
	auto comp = Composer::create(c, v, err);
	if (!comp)
		std::printf("  create failed: %s\n", err.c_str());
	return comp;
}

// Calls compose() until the picture looks as wanted. The view is built on another thread.
template <class Pred> bool wait_for(Composer &c, Frame &src, Frame &out, Pred pred, double *max_ms = nullptr)
{
	const double end = now_ms() + 8000;
	while (now_ms() < end) {
		const double t0 = now_ms();
		compose(c, src, out);
		if (max_ms)
			*max_ms = std::max(*max_ms, now_ms() - t0);
		if (pred())
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
	return false;
}

// Rows outside the program must hold exactly what the stills (or black) say.
bool check_areas(const Frame &out, const Layout &l, Yuv top, Yuv bottom, float tol, const char *what)
{
	bool ok = true;
	const int xs[] = {0, 3, out.w / 2, out.w - 1};
	auto row = [&](int y, Yuv e) {
		for (int x : xs)
			ok = near_yuv(out, x, y, e, tol, what) && ok;
	};
	if (l.top_h > 0) {
		row(0, top);
		row(l.top_h - 1, top);
		for (int y = 1; y < l.top_h - 1; y += 41)
			row(y, top);
	}
	if (l.bottom_h > 0) {
		row(l.bottom_y, bottom);
		row(out.h - 1, bottom);
		for (int y = l.bottom_y + 1; y < out.h - 1; y += 43)
			row(y, bottom);
	}
	return ok;
}

// The program in its place: the bars on the edge rows, the two halves in the middle.
bool check_picture(const Frame &out, const Layout &l, bool bars, const char *what)
{
	bool ok = true;
	const int mid = l.dst.y + l.dst.h / 2;
	if (bars) {
		ok = near_yuv(out, out.w / 2, l.dst.y, kC, 3, what) && ok;
		ok = near_yuv(out, 5, l.dst.y + 2, kC, 3, what) && ok;
		ok = near_yuv(out, out.w / 2, l.dst.y + l.dst.h - 1, kD, 3, what) && ok;
		ok = near_yuv(out, out.w - 6, l.dst.y + l.dst.h - 3, kD, 3, what) && ok;
	}
	ok = near_yuv(out, out.w / 10, mid, kA, 3, what) && ok;
	ok = near_yuv(out, out.w * 9 / 10, mid, kB, 3, what) && ok;
	return ok;
}

// ---- the tests ----

void test_layout()
{
	section("== layout\n");
	Layout l = make_layout(1920, 1080, 1080, 1920, 1, 0.5, 0.5);
	CHECK(l.crop == (Box{0, 0, 1920, 1080}));
	CHECK(l.dst == (Box{0, 656, 1080, 608}));
	CHECK_EQ(l.top_h, 656);
	CHECK_EQ(l.bottom_y, 1264);
	CHECK_EQ(l.bottom_h, 656);

	CHECK_EQ(make_layout(1920, 1080, 1080, 1920, 1, 0.5, 0.0).dst.y, 0);
	CHECK_EQ(make_layout(1920, 1080, 1080, 1920, 1, 0.5, 1.0).dst.y, 1312);
	CHECK_EQ(make_layout(1920, 1080, 1080, 1920, 1, 0.5, 1.0).bottom_h, 0);

	const double zmax = max_zoom(1920, 1080, 1080, 1920);
	CHECK(std::fabs(zmax - 1920.0 / 607.5) < 1e-9);
	l = make_layout(1920, 1080, 1080, 1920, 1000, 0.5, 0.5);
	CHECK(l.dst == (Box{0, 0, 1080, 1920}));
	CHECK_EQ(l.crop.w, 608);
	CHECK_EQ(l.crop.h, 1080);
	CHECK_EQ(l.crop.x, 656);
	CHECK(make_layout(1920, 1080, 1080, 1920, zmax, 0.5, 0.5) == l);

	l = make_layout(1920, 1080, 1080, 1920, 2, 0, 0.5);
	CHECK_EQ(l.crop.w, 960);
	CHECK_EQ(l.crop.x, 0);
	CHECK_EQ(l.dst.h, 1216);
	CHECK_EQ(l.dst.y, 352);
	CHECK_EQ(make_layout(1920, 1080, 1080, 1920, 2, 1, 0.5).crop.x, 960);

	// Rubbish in: the default view out.
	const double nan = std::nan("");
	CHECK(make_layout(1920, 1080, 1080, 1920, nan, nan, nan) == make_layout(1920, 1080, 1080, 1920, 1, 0.5, 0.5));
	CHECK(make_layout(1920, 1080, 1080, 1920, 0.2, -5, 7) == make_layout(1920, 1080, 1080, 1920, 1, 0, 1));
	CHECK(make_layout(1920, 1080, 1080, 1920, 1e300, 9, 0.5) == make_layout(1920, 1080, 1080, 1920, zmax, 1, 0.5));

	// Whatever the sizes: even, inside the source, inside the picture, the areas add up.
	const int sizes[][2] = {{1920, 1080}, {1280, 720}, {2560, 1440}, {1366, 768}, {1920, 800}, {3840, 1080},
				{1000, 1000}, {1080, 1920}, {540, 1920}, {854, 480}, {16, 16}, {7680, 4320}};
	const int outs[][2] = {{1080, 1920}, {720, 1280}, {1080, 1080}, {2160, 3840}, {16, 4000}};
	bool ok = true;
	for (auto &s : sizes)
		for (auto &o : outs)
			for (double z : {1.0, 1.3, 2.0, 3.0, 50.0})
				for (double px : {0.0, 0.37, 1.0})
					for (double py : {0.0, 0.61, 1.0}) {
						const Layout k = make_layout(s[0], s[1], o[0], o[1], z, px, py);
						const bool even = k.crop.x % 2 == 0 && k.crop.y % 2 == 0 && k.crop.w % 2 == 0 &&
								  k.crop.h % 2 == 0 && k.dst.y % 2 == 0 && k.dst.h % 2 == 0;
						const bool inside = k.crop.x >= 0 && k.crop.y >= 0 && k.crop.w >= 2 && k.crop.h >= 2 &&
								    k.crop.x + k.crop.w <= s[0] && k.crop.y + k.crop.h <= s[1] &&
								    k.dst.y >= 0 && k.dst.h >= 2 && k.dst.y + k.dst.h <= o[1] &&
								    k.dst.w == o[0] && k.dst.x == 0;
						const bool sum = k.top_h + k.dst.h + k.bottom_h == o[1];
						if (!even || !inside || !sum) {
							ok = false;
							std::printf("  bad layout %dx%d -> %dx%d zoom %g\n", s[0], s[1], o[0], o[1], z);
						}
					}
	CHECK(ok);

	// The picture is not stretched: the cut has the shape of the place it goes to.
	l = make_layout(1366, 768, 1080, 1920, 1.7, 0.4, 0.5);
	CHECK(std::fabs(static_cast<double>(l.crop.w) / l.crop.h - static_cast<double>(l.dst.w) / l.dst.h) < 0.01);

	CHECK(cover_crop(3000, 500, 1080, 656) == (Box{1088, 0, 823, 500}));
	CHECK(cover_crop(1000, 3000, 1080, 656) == (Box{0, 1213, 1000, 607}) || cover_crop(1000, 3000, 1080, 656).w == 1000);
	CHECK(cover_crop(1080, 1920, 1080, 1920) == (Box{0, 0, 1080, 1920}));
	CHECK(cover_crop(10, 10, 5000, 2).h >= 1);

	CHECK_STR(check_sizes(1920, 1080, 1080, 1920), "");
	CHECK(!check_sizes(1921, 1080, 1080, 1920).empty());
	CHECK(!check_sizes(1920, 1080, 1080, 0).empty());
	CHECK(!check_sizes(1920, 1080, 1081, 1920).empty());
	CHECK(!check_sizes(20000, 1080, 1080, 1920).empty());
}

void test_probe()
{
	section("== file header\n");
	int w = 0, h = 0;
	Img img(300, 200);
	auto png = png_bytes(img);
	CHECK(probe_image_size(png.data(), png.size(), w, h) && w == 300 && h == 200);
	CHECK(!probe_image_size(png.data(), 20, w, h));

	auto bmp = bmp_bytes(img);
	CHECK(probe_image_size(bmp.data(), bmp.size(), w, h) && w == 300 && h == 200);

	const uint8_t jpeg[] = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x06, 'J', 'F', 'I', 'F', 0xFF, 0xC0, 0x00,
				0x11, 0x08, 0x04, 0x38, 0x07, 0x80, 0x03, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
	CHECK(probe_image_size(jpeg, sizeof(jpeg), w, h) && w == 1920 && h == 1080);
	CHECK(!probe_image_size(jpeg, 14, w, h));
	const uint8_t gif[] = {'G', 'I', 'F', '8', '9', 'a', 0x40, 0x01, 0xF0, 0x00, 0, 0};
	CHECK(probe_image_size(gif, sizeof(gif), w, h) && w == 320 && h == 240);
	uint8_t webp[30] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P', 'V', 'P', '8', 'X', 10, 0, 0, 0, 0, 0, 0, 0};
	webp[24] = 0x7F; // 128 - 1 wide
	webp[27] = 0x3F; // 64 - 1 high
	CHECK(probe_image_size(webp, sizeof(webp), w, h) && w == 128 && h == 64);

	const uint8_t junk[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28};
	CHECK(!probe_image_size(junk, sizeof(junk), w, h));
	const char *playlist = "#EXTM3U\n#EXT-X-VERSION:3\nhttp://127.0.0.1:1/a.ts\n";
	CHECK(!probe_image_size(reinterpret_cast<const uint8_t *>(playlist), std::strlen(playlist), w, h));
	CHECK(!probe_image_size(nullptr, 0, w, h));
}

void test_create_errors()
{
	section("== create errors\n");
	std::string err;
	ComposeConfig c = config(kNV12);
	c.src_w = 1921;
	CHECK(!Composer::create(c, View(), err) && !err.empty());
	c = config(kNV12);
	c.src_w = 0;
	CHECK(!Composer::create(c, View(), err) && !err.empty());
	c = config(kNV12);
	c.out_h = 1921;
	CHECK(!Composer::create(c, View(), err) && !err.empty());
	c = config(kNV12);
	c.format = VIDEO_FORMAT_RGBA;
	CHECK(!Composer::create(c, View(), err) && !err.empty());
	c.format = VIDEO_FORMAT_I422;
	CHECK(!Composer::create(c, View(), err) && !err.empty());
	c = config(kP010);
	c.colorspace = VIDEO_CS_2100_PQ;
	CHECK(!Composer::create(c, View(), err) && !err.empty());
	c = config(kNV12);
	CHECK(Composer::create(c, View(), err) != nullptr && err.empty());
	// "Default" colour space and range are the same as 709 and limited
	c.colorspace = VIDEO_CS_DEFAULT;
	c.range = VIDEO_RANGE_DEFAULT;
	CHECK(Composer::create(c, View(), err) != nullptr);
}

void test_basic(const TFmt &fmt)
{
	section("== program in the middle, %s\n", fmt.name);
	auto comp = make(config(fmt));
	CHECK(comp != nullptr);
	if (!comp)
		return;
	Frame src(fmt, kW, kH), out(fmt, 1080, 1920);
	make_source(src);
	CHECK(compose(*comp, src, out));
	const Layout l = make_layout(kW, kH, 1080, 1920, 1, 0.5, 0.5);
	const Yuv blk = kBlack;

	// Exact borders: the row above the program is black, the first row is the program.
	CHECK(near_yuv(out, 540, 655, blk, 0.01f, "above"));
	CHECK(near_yuv(out, 540, 656, kC, 3, "first row"));
	CHECK(near_yuv(out, 540, 1263, kD, 3, "last row"));
	CHECK(near_yuv(out, 540, 1264, blk, 0.01f, "below"));
	CHECK(check_picture(out, l, true, "picture"));
	CHECK(check_areas(out, l, blk, blk, 0.01f, "black"));
	// Left and right half meet in the middle of the picture, to within a pixel.
	CHECK(near_yuv(out, 526, 960, kA, 3, "left of the middle"));
	CHECK(near_yuv(out, 554, 960, kB, 3, "right of the middle"));
}

void test_range_colour()
{
	section("== full range and 601, no colour shift\n");
	TempDir dir;
	Img full(540, 960);
	full.rect(0, 0, 540, 480, 200, 30, 30);
	full.rect(0, 480, 540, 960, 30, 60, 220);
	write_file(dir.file("f.png"), png_bytes(full));

	struct Case {
		const TFmt *fmt;
		video_range_type range;
		video_colorspace cs;
	} cases[] = {{&kNV12, VIDEO_RANGE_FULL, VIDEO_CS_709},
		     {&kNV12, VIDEO_RANGE_PARTIAL, VIDEO_CS_601},
		     {&kI420, VIDEO_RANGE_FULL, VIDEO_CS_601},
		     {&kP010, VIDEO_RANGE_PARTIAL, VIDEO_CS_709}};
	for (auto &k : cases) {
		auto comp = make(config(*k.fmt, kW, kH, k.range, k.cs));
		if (!comp) {
			CHECK(false);
			continue;
		}
		StillFiles files;
		files.full = dir.file("f.png");
		CHECK_STR(comp->set_stills(files), "");
		Frame src(*k.fmt, kW, kH), out(*k.fmt, 1080, 1920);
		// A program of one flat colour, as the video has it (the values of the full range).
		const Yuv flat = {120, 100, 150};
		src.fill(0, 0, kW, kH, flat);
		CHECK(compose(*comp, src, out));
		const Layout l = make_layout(kW, kH, 1080, 1920, 1, 0.5, 0.5);
		const Yuv top = rgb_to_yuv(200, 30, 30, k.cs, k.range), bot = rgb_to_yuv(30, 60, 220, k.cs, k.range);
		std::printf("  %s %s %s\n", k.fmt->name, k.range == VIDEO_RANGE_FULL ? "full" : "partial",
			    k.cs == VIDEO_CS_601 ? "601" : "709");
		CHECK(check_areas(out, l, top, bot, 3, "still colour"));
		// The same range and matrix on both sides: a flat colour comes out as it went in.
		CHECK(near_yuv(out, 100, 900, flat, 1.5f, "program colour"));
		CHECK(near_yuv(out, 1000, 1200, flat, 1.5f, "program colour"));
	}
}

void test_stills()
{
	section("== stills\n");
	TempDir dir;
	const Layout l = make_layout(kW, kH, 1080, 1920, 1, 0.5, 0.5);
	const Yuv blk = kBlack;
	auto yuv = [](int r, int g, int b) { return rgb_to_yuv(r, g, b, VIDEO_CS_709, VIDEO_RANGE_PARTIAL); };

	// Full picture: red top, green middle, blue bottom, as 3 bands.
	Img full(540, 960);
	full.rect(0, 0, 540, 384, 220, 20, 20);
	full.rect(0, 384, 540, 576, 20, 200, 20);
	full.rect(0, 576, 540, 960, 20, 20, 220);
	write_file(dir.file("full.png"), png_bytes(full));
	write_file(dir.file("full.bmp"), bmp_bytes(full));

	Frame src(kNV12, kW, kH), out(kNV12, 1080, 1920);
	make_source(src);
	{
		auto comp = make(config(kNV12));
		StillFiles f;
		f.full = dir.file("full.png");
		CHECK_STR(comp->set_stills(f), "");
		CHECK(compose(*comp, src, out));
		CHECK(check_areas(out, l, yuv(220, 20, 20), yuv(20, 20, 220), 3, "full still"));
		CHECK(check_picture(out, l, true, "picture over full still"));
		CHECK(near_yuv(out, 540, 655, yuv(220, 20, 20), 3, "row above"));
		CHECK(near_yuv(out, 540, 1264, yuv(20, 20, 220), 3, "row below"));

		// The full picture goes on under the program: with the program at the top, green shows.
		comp->set_view(View{1, 0.5, 0});
		Frame o2(kNV12, 1080, 1920);
		const Layout l0 = make_layout(kW, kH, 1080, 1920, 1, 0.5, 0);
		CHECK_WAIT(*comp, src, o2, [&] { return is_yuv(o2, 540, 700, yuv(220, 20, 20), 3); });
		CHECK(near_yuv(o2, 540, 608, yuv(220, 20, 20), 3, "just under the program (red band)"));
		CHECK(near_yuv(o2, 540, 800, yuv(20, 200, 20), 3, "green band"));
		CHECK(near_yuv(o2, 540, 1300, yuv(20, 20, 220), 3, "blue band"));
		CHECK(check_picture(o2, l0, true, "picture at the top"));

		// A BMP (no alpha) gives the same colours.
		comp->set_view(View());
		f.full = dir.file("full.bmp");
		CHECK_STR(comp->set_stills(f), "");
		Frame o3(kNV12, 1080, 1920);
		CHECK_WAIT(*comp, src, o3, [&] { return is_yuv(o3, 540, 0, yuv(220, 20, 20), 3); });
		CHECK(check_areas(o3, l, yuv(220, 20, 20), yuv(20, 20, 220), 3, "bmp"));
	}

	// Top and bottom: wide picture with a red stripe that must be cut away, and a square in the middle.
	Img top(3000, 500);
	top.rect(0, 0, 3000, 500, 250, 250, 0);
	top.rect(0, 0, 100, 500, 255, 0, 0);
	top.rect(2900, 0, 3000, 500, 255, 0, 0);
	Img bottom(1000, 1000);
	bottom.rect(0, 0, 1000, 1000, 255, 0, 0);
	bottom.rect(250, 250, 750, 750, 0, 255, 0);
	write_file(dir.file("top.png"), png_bytes(top));
	write_file(dir.file("bottom.png"), png_bytes(bottom));
	{
		auto comp = make(config(kNV12));
		StillFiles f;
		f.top = dir.file("top.png");
		f.bottom = dir.file("bottom.png");
		CHECK_STR(comp->set_stills(f), "");
		CHECK(compose(*comp, src, out));
		const Yuv yellow = yuv(250, 250, 0);
		CHECK(near_yuv(out, 0, 0, yellow, 3, "top, left edge: the stripe is cut away, not squeezed"));
		CHECK(near_yuv(out, 1079, 655, yellow, 3, "top, right edge"));
		CHECK(near_yuv(out, 540, 300, yellow, 3, "top middle"));
		// The square keeps its shape: 500 source pixels are 540 pixels wide and 540 high.
		const int y_mid = 1264 + 328;
		int cols = 0, rows = 0;
		for (int x = 0; x < 1080; x++)
			if (out.at(x, y_mid).y > 100 && out.at(x, y_mid).u < 100)
				cols++;
		for (int y = 1264; y < 1920; y++)
			if (out.at(540, y).y > 100 && out.at(540, y).u < 100)
				rows++;
		std::printf("  square: %d columns, %d rows\n", cols, rows);
		CHECK(std::abs(cols - 540) <= 4);
		CHECK(std::abs(rows - 540) <= 4);
		CHECK(near_yuv(out, 540, y_mid, yuv(0, 255, 0), 4, "square colour"));
		CHECK(near_yuv(out, 10, 1264 + 10, yuv(255, 0, 0), 4, "bottom red"));

		// Moving the picture changes the shape of both areas; they stay full of picture.
		comp->set_view(View{1, 0.5, 0.2});
		const Layout lv = make_layout(kW, kH, 1080, 1920, 1, 0.5, 0.2);
		Frame o2(kNV12, 1080, 1920);
		CHECK_WAIT(*comp, src, o2, [&] { return is_yuv(o2, 540, lv.top_h + 1, kC, 3); });
		Layout lt = lv; // the square of the bottom picture is in the middle, so look at the top only and the edges
		lt.bottom_h = 0;
		CHECK(check_areas(o2, lt, yellow, yellow, 4, "moved"));
		for (int y = lv.bottom_y + 3; y < 1919; y += 97)
			CHECK(near_yuv(o2, 5, y, yuv(255, 0, 0), 4, "bottom red after the move"));
		CHECK(near_yuv(o2, 540, 1919, yuv(255, 0, 0), 4, "bottom row"));

		// Only a top picture: the bottom is black.
		f.bottom.clear();
		CHECK_STR(comp->set_stills(f), "");
		comp->set_view(View());
		Frame o3(kNV12, 1080, 1920);
		CHECK_WAIT(*comp, src, o3, [&] { return is_yuv(o3, 540, 300, yellow, 3); });
		CHECK(check_areas(o3, l, yellow, blk, 3, "top only"));
	}

	// Transparency goes over black; the top half is half opaque white, the bottom half is transparent.
	{
		Img a(540, 960);
		a.rect(0, 0, 540, 480, 255, 255, 255, 128);
		a.rect(0, 480, 540, 960, 255, 255, 255, 0);
		write_file(dir.file("alpha.png"), png_bytes(a));
		auto comp = make(config(kNV12));
		StillFiles f;
		f.full = dir.file("alpha.png");
		CHECK_STR(comp->set_stills(f), "");
		CHECK(compose(*comp, src, out));
		const float grey = 16 + 219 * 128 / 255.f;
		CHECK(near_yuv(out, 100, 100, Yuv{grey, 128, 128}, 3, "half transparent white"));
		CHECK(near_yuv(out, 100, 1800, blk, 2, "fully transparent"));
	}

	// Missing and broken files: a text, black where the file is unusable, the rest works.
	{
		auto comp = make(config(kNV12));
		const std::string good = dir.file("top.png");
		struct Bad {
			const char *name;
			std::vector<uint8_t> bytes;
		};
		std::vector<uint8_t> trunc = png_bytes(full);
		trunc.resize(trunc.size() / 2);
		std::vector<uint8_t> huge = png_bytes(Img(16, 16));
		huge[18] = 0xEA; // IHDR says 60000 x 60000 (the CRC is wrong, as a real attacker's would be)
		huge[19] = 0x60;
		huge[22] = 0xEA;
		huge[23] = 0x60;
		std::vector<uint8_t> hls;
		for (char ch : std::string("#EXTM3U\n#EXTINF:1,\nhttp://127.0.0.1:1/x.png\n"))
			hls.push_back(static_cast<uint8_t>(ch));
		std::vector<uint8_t> junk(5000);
		for (size_t i = 0; i < junk.size(); i++)
			junk[i] = static_cast<uint8_t>(i * 131 + 7);
		const Bad bads[] = {{"truncated", trunc}, {"huge", huge}, {"playlist", hls}, {"junk", junk}, {"empty", {}}};
		for (const Bad &b : bads) {
			write_file(dir.file(b.name), b.bytes);
			StillFiles f;
			f.top = good;
			f.bottom = dir.file(b.name);
			const std::string msg = comp->set_stills(f);
			std::printf("  %-9s -> %s\n", b.name, msg.c_str());
			CHECK(!msg.empty());
			CHECK(msg.find("Bottom") != std::string::npos);
			CHECK(msg.find("Top") == std::string::npos);
			Frame o(kNV12, 1080, 1920);
			CHECK(compose(*comp, src, o));
			CHECK(near_yuv(o, 540, 100, yuv(250, 250, 0), 3, "good top"));
			CHECK(near_yuv(o, 540, 1800, blk, 0.01f, "black bottom"));
		}
		StillFiles f;
		f.top = dir.path + "/does-not-exist.png";
		f.bottom = dir.path; // a folder
		const std::string msg = comp->set_stills(f);
		std::printf("  missing + folder -> %s\n", msg.c_str());
		CHECK(msg.find("Top") != std::string::npos && msg.find("Bottom") != std::string::npos);
		Frame o(kNV12, 1080, 1920);
		CHECK(compose(*comp, src, o));
		CHECK(check_areas(o, l, blk, blk, 0.01f, "all black"));

		// A full picture that cannot be used: everything black, and the message says so.
		f = StillFiles();
		f.full = dir.file("junk");
		f.top = good;
		CHECK(!comp->set_stills(f).empty());
		CHECK(compose(*comp, src, o));
		CHECK(check_areas(o, l, blk, blk, 0.01f, "black after a bad full picture"));
		// A still that was saved over under the same name and cannot be read now keeps the picture on air.
		{
			std::error_code ec;
			fs::copy_file(good, dir.file("keep.png"), fs::copy_options::overwrite_existing, ec);
			StillFiles k;
			k.top = dir.file("keep.png");
			CHECK_STR(comp->set_stills(k), "");
			CHECK(compose(*comp, src, o));
			CHECK(near_yuv(o, 540, 100, yuv(250, 250, 0), 3, "top still before the damage"));
			write_file(dir.file("keep.png"), junk);
			const std::string kept = comp->set_stills(k);
			CHECK(kept.find("Top") != std::string::npos && kept.find("earlier picture stays") != std::string::npos);
			CHECK(compose(*comp, src, o));
			CHECK(near_yuv(o, 540, 100, yuv(250, 250, 0), 3, "top still kept"));
			// another file that cannot be read is not the one on air: black
			k.top = dir.file("junk");
			CHECK(comp->set_stills(k).find("earlier picture stays") == std::string::npos);
			CHECK(compose(*comp, src, o));
			CHECK(near_yuv(o, 540, 100, blk, 0.01f, "another bad file gives black"));
		}
		// The header check that runs when a file is chosen (no decoding), and the stamp of a file.
		{
			CHECK_STR(check_still_file(good), "");
			CHECK_STR(check_still_file(""), "");
			CHECK(!check_still_file(dir.path + "/does-not-exist.png").empty());
			CHECK(!check_still_file(dir.file("junk")).empty());
			CHECK(check_still_file(dir.file("huge")).find("too large") != std::string::npos);
			CHECK(check_still_file(dir.file("huge")).find("24 megapixels") != std::string::npos);
			CHECK(check_still_file(dir.file("playlist")).find("PNG, JPEG") != std::string::npos);
			int64_t m1 = 0, s1 = 0, m2 = 0, s2 = 0;
			CHECK(still_stamp(good, m1, s1) && s1 > 0);
			write_file(dir.file("stamp.png"), std::vector<uint8_t>(10, 1));
			CHECK(still_stamp(dir.file("stamp.png"), m1, s1));
			write_file(dir.file("stamp.png"), std::vector<uint8_t>(20, 1));
			CHECK(still_stamp(dir.file("stamp.png"), m2, s2) && s2 == 20 && s1 == 10);
			CHECK(!still_stamp(dir.path + "/does-not-exist.png", m2, s2));
		}
		// No files at all: black, and no message.
		CHECK_STR(comp->set_stills(StillFiles()), "");
		CHECK(compose(*comp, src, o));
		CHECK(check_areas(o, l, blk, blk, 0.01f, "black without files"));
	}
}

void test_swap_and_reuse()
{
	section("== swap of a still and reused buffers\n");
	TempDir dir;
	auto yuv = [](int r, int g, int b) { return rgb_to_yuv(r, g, b, VIDEO_CS_709, VIDEO_RANGE_PARTIAL); };
	auto solid = [&](const char *name, int r, int g, int b) {
		Img i(270, 480);
		i.rect(0, 0, 270, 480, r, g, b);
		write_file(dir.file(name), png_bytes(i));
	};
	solid("red.png", 220, 20, 20);
	solid("blue.png", 20, 20, 220);
	StillFiles red, blue;
	red.full = dir.file("red.png");
	blue.full = dir.file("blue.png");

	auto comp = make(config(kNV12));
	Frame src(kNV12, kW, kH);
	make_source(src);
	Frame b[3] = {Frame(kNV12, 1080, 1920), Frame(kNV12, 1080, 1920), Frame(kNV12, 1080, 1920)};
	Layout l = make_layout(kW, kH, 1080, 1920, 1, 0.5, 0.5);
	const Yuv blk = kBlack;

	// The first picture into a buffer: black. Then red goes in; every buffer shows it at once.
	for (auto &f : b)
		CHECK(compose(*comp, src, f));
	for (auto &f : b)
		CHECK(check_areas(f, l, blk, blk, 0.01f, "start"));
	CHECK_STR(comp->set_stills(red), "");
	for (int round = 0; round < 2; round++)
		for (auto &f : b) {
			CHECK(compose(*comp, src, f));
			CHECK(check_areas(f, l, yuv(220, 20, 20), yuv(220, 20, 20), 3, "red"));
		}
	// The swap: buffers that held red get blue, also when they were already composed several times.
	CHECK_STR(comp->set_stills(blue), "");
	for (auto &f : b) {
		CHECK(compose(*comp, src, f));
		CHECK(check_areas(f, l, yuv(20, 20, 220), yuv(20, 20, 220), 3, "blue"));
		CHECK(check_picture(f, l, true, "picture"));
	}
	// A change of the program position only must not need the areas, and must still look right.
	comp->set_view(View{2, 0.0, 0.5});
	const Layout l2 = make_layout(kW, kH, 1080, 1920, 2, 0.0, 0.5);
	double max_ms = 0;
	CHECK_WAIT(*comp, src, b[0], [&] { return is_yuv(b[0], 540, l2.dst.y, kC, 3); }, &max_ms);
	for (auto &f : b) {
		CHECK(compose(*comp, src, f));
		CHECK(check_areas(f, l2, yuv(20, 20, 220), yuv(20, 20, 220), 3, "blue at zoom 2"));
		CHECK(near_yuv(f, 540, l2.dst.y + l2.dst.h / 2, kA, 3, "left half only"));
	}
	std::printf("  longest compose() while the view changed: %.2f ms\n", max_ms);

	// Back: no rest of the big picture may be left in the areas.
	comp->set_view(View());
	CHECK_WAIT(*comp, src, b[0], [&] { return is_yuv(b[0], 540, 656, kC, 3); });
	for (auto &f : b) {
		CHECK(compose(*comp, src, f));
		CHECK(check_areas(f, l, yuv(20, 20, 220), yuv(20, 20, 220), 3, "back at zoom 1"));
		CHECK(check_picture(f, l, true, "picture back"));
	}
	// Buffers that the table has never seen, more than it holds: still right every time.
	std::vector<std::unique_ptr<Frame>> many;
	for (int i = 0; i < 40; i++)
		many.push_back(std::make_unique<Frame>(kNV12, 1080, 1920));
	for (int round = 0; round < 2; round++)
		for (auto &f : many) {
			CHECK(compose(*comp, src, *f));
			if (!check_areas(*f, l, yuv(20, 20, 220), yuv(20, 20, 220), 3, "many buffers"))
				return;
		}
}

void test_views()
{
	section("== zoom and position\n");
	auto comp = make(config(kNV12));
	Frame src(kNV12, kW, kH), out(kNV12, 1080, 1920);
	make_source(src);
	const Yuv blk = kBlack;
	double max_ms = 0;

	// Full height.
	comp->set_view(View{100, 0.5, 0.5});
	Layout l = make_layout(kW, kH, 1080, 1920, 100, 0.5, 0.5);
	CHECK_WAIT(*comp, src, out, [&] { return out.at(540, 0).y > 200; }, &max_ms);
	CHECK(near_yuv(out, 540, 0, kC, 3, "row 0"));
	CHECK(near_yuv(out, 540, 1919, kD, 3, "last row"));
	CHECK(near_yuv(out, 100, 960, kA, 3, "left half"));
	CHECK(near_yuv(out, 1000, 960, kB, 3, "right half"));
	// The middle of the source is in the middle of the picture: the two halves meet at x = 540.
	CHECK(near_yuv(out, 526, 960, kA, 3, "just left of the middle"));
	CHECK(near_yuv(out, 554, 960, kB, 3, "just right of the middle"));

	// Zoom 2: sides are cut. Left end shows only the left colour, right end only the right colour.
	comp->set_view(View{2, 0, 0.5});
	l = make_layout(kW, kH, 1080, 1920, 2, 0, 0.5);
	CHECK_WAIT(*comp, src, out, [&] { return out.at(540, 100).y < 20; }, &max_ms);
	CHECK(near_yuv(out, 1075, l.dst.y + l.dst.h / 2, kA, 3, "pos_x 0, right end"));
	CHECK(near_yuv(out, 5, l.dst.y + l.dst.h / 2, kA, 3, "pos_x 0, left end"));
	CHECK(near_yuv(out, 540, l.dst.y, kC, 3, "zoom 2 first row"));
	CHECK(near_yuv(out, 540, l.dst.y - 1, blk, 0.01f, "above"));
	CHECK(near_yuv(out, 540, l.dst.y + l.dst.h, blk, 0.01f, "below"));
	comp->set_view(View{2, 1, 0.5});
	CHECK_WAIT(*comp, src, out, [&] { return out.at(5, l.dst.y + 300).y > 150; }, &max_ms);
	CHECK(near_yuv(out, 5, l.dst.y + l.dst.h / 2, kB, 3, "pos_x 1, left end"));
	CHECK(near_yuv(out, 1075, l.dst.y + l.dst.h / 2, kB, 3, "pos_x 1, right end"));
	comp->set_view(View{2, 0.5, 0.5});
	CHECK_WAIT(*comp, src, out, [&] { return out.at(526, l.dst.y + 300).y < 150; }, &max_ms);
	CHECK(near_yuv(out, 526, l.dst.y + 300, kA, 3, "pos_x 0.5 left of the middle"));
	CHECK(near_yuv(out, 554, l.dst.y + 300, kB, 3, "pos_x 0.5 right of the middle"));

	// pos_y: at the top and at the bottom.
	comp->set_view(View{1, 0.5, 0});
	l = make_layout(kW, kH, 1080, 1920, 1, 0.5, 0);
	CHECK_WAIT(*comp, src, out, [&] { return out.at(540, 0).y > 200; }, &max_ms);
	CHECK(near_yuv(out, 540, 0, kC, 3, "picture at the top"));
	CHECK(near_yuv(out, 540, 607, kD, 3, "last picture row"));
	CHECK(near_yuv(out, 540, 608, blk, 0.01f, "black under it"));
	CHECK(near_yuv(out, 540, 1919, blk, 0.01f, "black at the end"));
	comp->set_view(View{1, 0.5, 1});
	CHECK_WAIT(*comp, src, out, [&] { return is_yuv(out, 540, 1919, kD, 3); }, &max_ms);
	CHECK(near_yuv(out, 540, 1919, kD, 3, "picture at the bottom"));
	CHECK(near_yuv(out, 540, 1312, kC, 3, "first picture row"));
	CHECK(near_yuv(out, 540, 1311, blk, 0.01f, "black over it"));
	CHECK(near_yuv(out, 540, 0, blk, 0.01f, "black at the top"));
	std::printf("  longest compose() while the view was rebuilt: %.2f ms\n", max_ms);

	// Rubbish values do not break the picture.
	comp->set_view(View{std::nan(""), -3, 9});
	comp->set_view(View{1, 0.5, 0.5});
	l = make_layout(kW, kH, 1080, 1920, 1, 0.5, 0.5);
	CHECK_WAIT(*comp, src, out, [&] { return out.at(540, 0).y < 20 && out.at(540, 656).y > 200; }, &max_ms);
	CHECK(check_picture(out, l, true, "default view again"));
}

void test_formats_views()
{
	for (const TFmt *f : kFormats) {
		section("== %s: stills and zoom\n", f->name);
		TempDir dir;
		Img full(270, 480);
		full.rect(0, 0, 270, 480, 220, 20, 20);
		write_file(dir.file("f.png"), png_bytes(full));
		auto comp = make(config(*f));
		StillFiles files;
		files.full = dir.file("f.png");
		CHECK_STR(comp->set_stills(files), "");
		Frame src(*f, kW, kH), out(*f, 1080, 1920);
		make_source(src);
		CHECK(compose(*comp, src, out));
		Layout l = make_layout(kW, kH, 1080, 1920, 1, 0.5, 0.5);
		const Yuv red = rgb_to_yuv(220, 20, 20, VIDEO_CS_709, VIDEO_RANGE_PARTIAL);
		CHECK(check_areas(out, l, red, red, 3, "still"));
		CHECK(check_picture(out, l, true, "picture"));
		comp->set_view(View{2, 0, 0.3});
		l = make_layout(kW, kH, 1080, 1920, 2, 0, 0.3);
		CHECK_WAIT(*comp, src, out, [&] { return is_yuv(out, 540, l.dst.y, kC, 3); });
		CHECK(check_areas(out, l, red, red, 3, "still after zoom"));
		CHECK(near_yuv(out, 540, l.dst.y + 300, kA, 3, "left half"));
	}
}

void test_sizes()
{
	section("== other program sizes and picture sizes\n");
	struct S {
		int sw, sh, ow, oh;
	} cases[] = {{1280, 720, 1080, 1920},  {2560, 1440, 1080, 1920}, {1366, 768, 1080, 1920}, {1920, 800, 1080, 1920},
		     {1000, 1000, 1080, 1920}, {1080, 1920, 1080, 1920}, {3840, 1080, 1080, 1920}, {854, 480, 1080, 1920},
		     {540, 1920, 1080, 1920},  {1920, 1080, 720, 1280},  {1920, 1080, 1080, 1080}};
	for (const S &s : cases) {
		for (double zoom : {1.0, 1.6}) {
			ComposeConfig c = config(kNV12, s.sw, s.sh);
			c.out_w = static_cast<uint32_t>(s.ow);
			c.out_h = static_cast<uint32_t>(s.oh);
			auto comp = make(c, View{zoom, 0.5, 0.5});
			if (!comp) {
				CHECK(false);
				continue;
			}
			Frame src(kNV12, s.sw, s.sh), out(kNV12, s.ow, s.oh);
			make_source(src);
			CHECK(compose(*comp, src, out));
			const Layout l = make_layout(s.sw, s.sh, s.ow, s.oh, zoom, 0.5, 0.5);
			const bool bars = l.crop.y == 0 && l.crop.h == s.sh;
			std::printf("  %4dx%-4d -> %4dx%-4d zoom %.1f: picture %dx%d at y %d, cut %dx%d at %d,%d\n", s.sw, s.sh,
				    s.ow, s.oh, zoom, l.dst.w, l.dst.h, l.dst.y, l.crop.w, l.crop.h, l.crop.x, l.crop.y);
			CHECK(check_picture(out, l, bars, "picture"));
			CHECK(check_areas(out, l, kBlack, kBlack, 0.01f, "black"));
			if (l.top_h > 0)
				CHECK(near_yuv(out, s.ow / 2, l.dst.y - 1, kBlack, 0.01f, "border above"));
			if (l.bottom_h > 0)
				CHECK(near_yuv(out, s.ow / 2, l.bottom_y, kBlack, 0.01f, "border below"));
		}
	}
}

void test_linesizes()
{
	section("== linesizes\n");
	TempDir dir;
	Img full(270, 480);
	full.rect(0, 0, 270, 480, 20, 200, 20);
	write_file(dir.file("f.png"), png_bytes(full));
	for (const TFmt *f : {&kNV12, &kI420}) {
		auto comp = make(config(*f));
		StillFiles files;
		files.full = dir.file("f.png");
		CHECK_STR(comp->set_stills(files), "");
		Frame src(*f, kW, kH, 160), out(*f, 1080, 1920, 96); // both with padding at the end of every row
		make_source(src);
		CHECK(compose(*comp, src, out));
		const Layout l = make_layout(kW, kH, 1080, 1920, 1, 0.5, 0.5);
		const Yuv green = rgb_to_yuv(20, 200, 20, VIDEO_CS_709, VIDEO_RANGE_PARTIAL);
		CHECK(check_areas(out, l, green, green, 3, "padded still rows"));
		CHECK(check_picture(out, l, true, "padded picture"));
		// libobs writes up to the 32 byte alignment of its own row; nothing may go further than that.
		bool untouched = true;
		for (int p = 0; p < f->planes; p++)
			for (int y = 0; y < out.rows(p); y++) {
				const uint8_t *row = out.vf.data[p] + static_cast<size_t>(y) * out.vf.linesize[p];
				for (uint32_t x = static_cast<uint32_t>(out.row_bytes(p)) + 64; x < out.vf.linesize[p]; x++)
					if (row[x] != 0xA5)
						untouched = false;
			}
		CHECK(untouched);
	}
	// A frame whose linesize is too short, or a missing plane, is refused and not written.
	auto comp = make(config(kNV12));
	Frame src(kNV12, kW, kH), out(kNV12, 1080, 1920);
	video_frame bad = out.vf;
	bad.linesize[0] = 1000;
	CHECK(!comp->compose(&src.vd, &bad));
	bad = out.vf;
	bad.data[1] = nullptr;
	CHECK(!comp->compose(&src.vd, &bad));
	CHECK(!comp->compose(nullptr, &out.vf));
	CHECK(!comp->compose(&src.vd, nullptr));
}

void test_no_allocation()
{
#ifdef HAVE_ALLOC_COUNT
	section("== no allocation in compose()\n");
	TempDir dir;
	Img full(270, 480);
	full.rect(0, 0, 270, 480, 20, 200, 20);
	write_file(dir.file("f.png"), png_bytes(full));
	auto comp = make(config(kNV12));
	StillFiles files;
	files.full = dir.file("f.png");
	comp->set_stills(files);
	Frame src(kNV12, kW, kH);
	make_source(src);
	Frame b[4] = {Frame(kNV12, 1080, 1920), Frame(kNV12, 1080, 1920), Frame(kNV12, 1080, 1920), Frame(kNV12, 1080, 1920)};
	for (auto &f : b)
		compose(*comp, src, f); // first use of every buffer and of the scaler
	g_allocs = 0;
	g_count = true;
	for (int i = 0; i < 60; i++)
		compose(*comp, src, b[i % 4]);
	Frame fresh(kNV12, 1080, 1920);
	g_allocs = 0;
	g_count = true;
	compose(*comp, src, fresh);
	g_count = false;
	const long fresh_allocs = g_allocs.load();
	g_allocs = 0;
	g_count = true;
	for (int i = 0; i < 60; i++)
		compose(*comp, src, b[i % 4]);
	g_count = false;
	std::printf("  allocations in 60 compositions: %ld, in one into a new buffer: %ld\n", g_allocs.load(), fresh_allocs);
	CHECK_EQ(g_allocs.load(), 0);
	CHECK_EQ(fresh_allocs, 0);
#endif
}

// ---- measuring ----

// Dense small text: random 5x7 glyphs with 1 pixel strokes, black on white, moved by `shift` pixels.
void draw_text(Frame &f, int shift)
{
	f.fill(0, 0, f.w, f.h, Yuv{235, 128, 128});
	for (int line = 0, y0 = 8; y0 + 8 < f.h; line++, y0 += 12) {
		for (int cell = 0; 4 + cell * 6 + 6 + 8 < f.w; cell++) {
			uint64_t hsh = (static_cast<uint64_t>(line) * 1000003u + cell) * 0x9E3779B97F4A7C15ull;
			hsh ^= hsh >> 29;
			hsh *= 0xBF58476D1CE4E5B9ull;
			hsh ^= hsh >> 32;
			for (int gy = 0; gy < 7; gy++)
				for (int gx = 0; gx < 5; gx++)
					if ((hsh >> (gy * 5 + gx)) & 1)
						f.put(0, 4 + shift + cell * 6 + gx, y0 + gy, 0, 16);
		}
	}
}

// What a perfect box filter makes of the luma plane (double precision, exact fractions).
std::vector<double> reference_luma(const Frame &f, int ow, int oh)
{
	auto weights = [](int in, int out, int o, int &first, std::vector<double> &w) {
		const double a = static_cast<double>(o) * in / out, b = static_cast<double>(o + 1) * in / out;
		first = static_cast<int>(std::floor(a));
		w.clear();
		for (int i = first; i < std::min<int>(in, static_cast<int>(std::ceil(b))); i++)
			w.push_back((std::min<double>(i + 1, b) - std::max<double>(i, a)) / (b - a));
	};
	std::vector<double> tmp(static_cast<size_t>(ow) * f.h), res(static_cast<size_t>(ow) * oh);
	std::vector<double> w;
	int first = 0;
	for (int x = 0; x < ow; x++) {
		weights(f.w, ow, x, first, w);
		for (int y = 0; y < f.h; y++) {
			double s = 0;
			for (size_t i = 0; i < w.size(); i++)
				s += w[i] * f.vf.data[0][static_cast<size_t>(y) * f.vf.linesize[0] + first + i];
			tmp[static_cast<size_t>(y) * ow + x] = s;
		}
	}
	for (int y = 0; y < oh; y++) {
		weights(f.h, oh, y, first, w);
		for (int x = 0; x < ow; x++) {
			double s = 0;
			for (size_t i = 0; i < w.size(); i++)
				s += w[i] * tmp[static_cast<size_t>(first + i) * ow + x];
			res[static_cast<size_t>(y) * ow + x] = s;
		}
	}
	return res;
}

void measure_scalers()
{
	section("== scaler types, small text, NV12 1920x1080 -> 1080x608\n");
	struct T {
		video_scale_type type;
		const char *name;
	} types[] = {{VIDEO_SCALE_POINT, "POINT"},
		     {VIDEO_SCALE_FAST_BILINEAR, "FAST_BILINEAR"},
		     {VIDEO_SCALE_BILINEAR, "BILINEAR"},
		     {VIDEO_SCALE_BICUBIC, "BICUBIC"}};
	Frame srcs[4] = {Frame(kNV12, kW, kH), Frame(kNV12, kW, kH), Frame(kNV12, kW, kH), Frame(kNV12, kW, kH)};
	std::vector<double> refs[4];
	for (int s = 0; s < 4; s++) {
		draw_text(srcs[s], s);
		refs[s] = reference_luma(srcs[s], 1080, 608);
	}
	for (const T &t : types) {
		video_scale_info si = {VIDEO_FORMAT_NV12, kW, kH, VIDEO_RANGE_PARTIAL, VIDEO_CS_709};
		video_scale_info di = {VIDEO_FORMAT_NV12, 1080, 608, VIDEO_RANGE_PARTIAL, VIDEO_CS_709};
		video_scaler_t *sc = nullptr;
		if (video_scaler_create(&sc, &di, &si, t.type) != VIDEO_SCALER_SUCCESS) {
			// libobs maps BILINEAR to two swscale algorithms at once, which swscale refuses.
			std::printf("  %-14s cannot be created\n", t.name);
			CHECK(t.type == VIDEO_SCALE_BILINEAR);
			continue;
		}
		Frame out(kNV12, 1080, 608);
		double mae = 0, energy[4] = {};
		for (int s = 0; s < 4; s++) {
			uint8_t *o[4] = {out.vf.data[0], out.vf.data[1], nullptr, nullptr};
			const uint8_t *in[4] = {srcs[s].vf.data[0], srcs[s].vf.data[1], nullptr, nullptr};
			video_scaler_scale(sc, o, out.vf.linesize, in, srcs[s].vf.linesize);
			double sum = 0, sumsq = 0;
			for (int y = 0; y < 608; y++)
				for (int x = 0; x < 1080; x++) {
					const double v = out.vf.data[0][static_cast<size_t>(y) * out.vf.linesize[0] + x];
					sum += std::fabs(v - refs[s][static_cast<size_t>(y) * 1080 + x]);
					sumsq += (v - 235) * (v - 235);
				}
			mae += sum / (1080.0 * 608) / 4;
			energy[s] = sumsq;
		}
		const double mx = *std::max_element(energy, energy + 4), mn = *std::min_element(energy, energy + 4);
		const double mean = (energy[0] + energy[1] + energy[2] + energy[3]) / 4;
		for (int i = 0; i < 10; i++) {
			uint8_t *o[4] = {out.vf.data[0], out.vf.data[1], nullptr, nullptr};
			const uint8_t *in[4] = {srcs[0].vf.data[0], srcs[0].vf.data[1], nullptr, nullptr};
			video_scaler_scale(sc, o, out.vf.linesize, in, srcs[0].vf.linesize);
		}
		const int n = 150;
		const double t0 = now_ms();
		for (int i = 0; i < n; i++) {
			uint8_t *o[4] = {out.vf.data[0], out.vf.data[1], nullptr, nullptr};
			const uint8_t *in[4] = {srcs[i % 4].vf.data[0], srcs[i % 4].vf.data[1], nullptr, nullptr};
			video_scaler_scale(sc, o, out.vf.linesize, in, srcs[i % 4].vf.linesize);
		}
		const double ms = (now_ms() - t0) / n;
		std::printf("  %-14s %6.2f ms/frame   error vs. exact box filter: %5.2f levels   "
			    "brightness change when text moves 1 px: %4.1f %%\n",
			    t.name, ms, mae, 100 * (mx - mn) / mean);
		video_scaler_destroy(sc);
	}
}

// Does a new scaler allocate or do other slow work on its first picture? That would land on the video thread.
void measure_first_call()
{
#ifdef HAVE_ALLOC_COUNT
	section("== first picture of a new scaler\n");
	Frame src(kNV12, kW, kH), out(kNV12, 1080, 608);
	draw_text(src, 0);
	video_scale_info si = {VIDEO_FORMAT_NV12, kW, kH, VIDEO_RANGE_PARTIAL, VIDEO_CS_709};
	video_scale_info di = {VIDEO_FORMAT_NV12, 1080, 608, VIDEO_RANGE_PARTIAL, VIDEO_CS_709};
	video_scaler_t *sc = nullptr;
	video_scaler_create(&sc, &di, &si, VIDEO_SCALE_BICUBIC);
	for (int call = 1; call <= 3; call++) {
		uint8_t *o[4] = {out.vf.data[0], out.vf.data[1], nullptr, nullptr};
		const uint8_t *in[4] = {src.vf.data[0], src.vf.data[1], nullptr, nullptr};
		g_allocs = 0;
		g_count = true;
		const double t0 = now_ms();
		video_scaler_scale(sc, o, out.vf.linesize, in, src.vf.linesize);
		const double ms = now_ms() - t0;
		g_count = false;
		std::printf("  call %d: %.2f ms, %ld allocations\n", call, ms, g_allocs.load());
	}
	video_scaler_destroy(sc);
#endif
}

void measure_compose()
{
	section("== compose() with the final choice\n");
	for (const TFmt *f : {&kNV12, &kI420}) {
		auto comp = make(config(*f));
		Frame src(*f, kW, kH);
		draw_text(src, 0);
		Frame b[6] = {Frame(*f, 1080, 1920), Frame(*f, 1080, 1920), Frame(*f, 1080, 1920),
			      Frame(*f, 1080, 1920), Frame(*f, 1080, 1920), Frame(*f, 1080, 1920)};
		for (auto &x : b)
			compose(*comp, src, x);
		const int n = 200;
		double t0 = now_ms();
		for (int i = 0; i < n; i++)
			compose(*comp, src, b[i % 6]);
		const double steady = (now_ms() - t0) / n;

		// Every frame is a buffer that has not got the areas: the worst case after a change.
		std::vector<std::unique_ptr<Frame>> fresh;
		for (int i = 0; i < 40; i++)
			fresh.push_back(std::make_unique<Frame>(*f, 1080, 1920));
		t0 = now_ms();
		for (auto &x : fresh)
			compose(*comp, src, *x);
		const double first = (now_ms() - t0) / fresh.size();

		comp->set_view(View{2, 0.5, 0.5});
		const Layout l = make_layout(kW, kH, 1080, 1920, 2, 0.5, 0.5);
		wait_for(*comp, src, b[0], [&] { return b[0].at(540, l.dst.y - 2).y < 20 && b[0].at(540, l.dst.y + 2).y > 20 ; });
		t0 = now_ms();
		for (int i = 0; i < n; i++)
			compose(*comp, src, b[i % 6]);
		const double zoomed = (now_ms() - t0) / n;
		std::printf("  %s: %.2f ms per picture (same buffers again), %.2f ms (new buffer, areas written), "
			    "%.2f ms (zoom 2, cut source)\n",
			    f->name, steady, first, zoomed);
	}
}

} // namespace

int main()
{
	std::printf("compose test, %s\n", "libobs scaler and decoder only");
	test_layout();
	test_probe();
	test_create_errors();
	for (const TFmt *f : kFormats)
		test_basic(*f);
	test_range_colour();
	test_stills();
	test_swap_and_reuse();
	test_views();
	test_formats_views();
	test_sizes();
	test_linesizes();
	test_no_allocation();
	measure_scalers();
	measure_first_call();
	measure_compose();
	std::printf("\n%d checks passed, %d failed\n", check::passes(), check::failures());
	return check::failures() == 0 ? 0 : 1;
}
