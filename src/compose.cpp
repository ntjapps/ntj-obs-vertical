#include "compose.hpp"
#include "layout.hpp"

#include <graphics/graphics.h>
#include <media-io/video-scaler.h>
#include <util/base.h>
#include <util/bmem.h>
#include <util/platform.h>

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/stat.h>
#endif

namespace ntjv {

namespace {

// The scaler of the program picture (see the test output for the measurements). VIDEO_SCALE_BILINEAR is
// no choice: libobs gives swscale two algorithms at once for it and swscale refuses to start.
constexpr video_scale_type kPictureScale = VIDEO_SCALE_BICUBIC;
// A still is converted once, so it gets the best of the three.
constexpr video_scale_type kStillScale = VIDEO_SCALE_BICUBIC;

// Files are untrusted: these limits stop a small file that claims to be enormous.
constexpr int64_t kMaxFileBytes = 64ll << 20;
constexpr size_t kProbeBytes = 512 << 10;
constexpr int kMinStillSide = 16;
constexpr int kMaxStillSide = 16384;
constexpr int64_t kMaxStillPixels = 24ll * 1000 * 1000;

// The video_t has a fixed set of cache frames; this is room for more than it has.
constexpr size_t kSeenSlots = 16;

constexpr int kMaxPlanes = 3;

// ---- pixel formats ----

struct Fmt {
	int planes = 0;
	int bps = 1;        // bytes per sample
	int sx = 0, sy = 0; // chroma shift
	bool nv = false;    // U and V alternate in plane 1
	int bits = 8;
	bool msb = false; // the sample sits in the high bits of the 16, as in P010
};

bool fmt_info(video_format format, Fmt &f)
{
	switch (format) {
	case VIDEO_FORMAT_NV12:
		f = {2, 1, 1, 1, true, 8, false};
		return true;
	case VIDEO_FORMAT_I420:
		f = {3, 1, 1, 1, false, 8, false};
		return true;
	case VIDEO_FORMAT_I444:
		f = {3, 1, 0, 0, false, 8, false};
		return true;
	case VIDEO_FORMAT_P010:
		f = {2, 2, 1, 1, true, 10, true};
		return true;
	case VIDEO_FORMAT_I010:
		f = {3, 2, 1, 1, false, 10, false};
		return true;
	default:
		return false;
	}
}

// Bytes of one row of the plane for a picture that is w pixels wide. Also the byte offset of pixel x.
int row_bytes(const Fmt &f, int plane, int w)
{
	if (plane == 0)
		return w * f.bps;
	const int cw = w >> f.sx;
	return f.nv ? cw * 2 * f.bps : cw * f.bps;
}

// Rows of the plane for a picture that is h pixels tall. Also the row of pixel row y.
int plane_rows(const Fmt &f, int plane, int h)
{
	return plane == 0 ? h : h >> f.sy;
}

// A whole picture in tight planes, used for the background behind the program.
struct Planes {
	std::vector<uint8_t> mem;
	uint8_t *data[kMaxPlanes] = {};
	uint32_t linesize[kMaxPlanes] = {};

	Planes() = default;
	Planes(const Planes &) = delete;
	Planes &operator=(const Planes &) = delete;

	void init(const Fmt &f, int w, int h)
	{
		size_t total = 0, offset[kMaxPlanes] = {};
		for (int p = 0; p < f.planes; p++) {
			linesize[p] = static_cast<uint32_t>(row_bytes(f, p, w));
			offset[p] = total;
			total += static_cast<size_t>(linesize[p]) * plane_rows(f, p, h);
		}
		mem.assign(total, 0);
		for (int p = 0; p < f.planes; p++)
			data[p] = mem.data() + offset[p];
	}
};

void fill_black(const Fmt &f, video_range_type range, Planes &pl, int w, int h)
{
	for (int p = 0; p < f.planes; p++) {
		int v = (p == 0) ? (range == VIDEO_RANGE_FULL ? 0 : 16 << (f.bits - 8)) : 128 << (f.bits - 8);
		if (f.msb)
			v <<= 16 - f.bits;
		const int rows = plane_rows(f, p, h);
		const int bytes = row_bytes(f, p, w);
		if (f.bps == 1) {
			std::memset(pl.data[p], v, static_cast<size_t>(bytes) * rows);
		} else {
			// Little-endian 16-bit samples, as on every machine OBS runs on.
			uint16_t *s = reinterpret_cast<uint16_t *>(pl.data[p]);
			std::fill(s, s + static_cast<size_t>(bytes) / 2 * rows, static_cast<uint16_t>(v));
		}
	}
}

void copy_rows(uint8_t *dst, uint32_t dst_ls, const uint8_t *src, uint32_t src_ls, int bytes, int rows)
{
	if (rows <= 0)
		return;
	if (dst_ls == src_ls && dst_ls == static_cast<uint32_t>(bytes)) {
		std::memcpy(dst, src, static_cast<size_t>(bytes) * rows);
		return;
	}
	for (int y = 0; y < rows; y++) {
		std::memcpy(dst, src, static_cast<size_t>(bytes));
		dst += dst_ls;
		src += src_ls;
	}
}

// ---- scaler ----

struct Scaler {
	video_scaler_t *s = nullptr;
	int src_w = 0, src_h = 0, dst_w = 0, dst_h = 0;
	Scaler() = default;
	Scaler(const Scaler &) = delete;
	Scaler &operator=(const Scaler &) = delete;
	~Scaler() { video_scaler_destroy(s); }
};

struct Setup {
	ComposeConfig c;
	Fmt f;
};

std::shared_ptr<Scaler> make_scaler(const Setup &st, video_format src_format, video_range_type src_range, int sw, int sh,
				    int dw, int dh, video_scale_type type)
{
	video_scale_info src = {}, dst = {};
	src.format = src_format;
	src.width = static_cast<uint32_t>(sw);
	src.height = static_cast<uint32_t>(sh);
	src.range = src_range;
	src.colorspace = st.c.colorspace;
	dst.format = st.c.format;
	dst.width = static_cast<uint32_t>(dw);
	dst.height = static_cast<uint32_t>(dh);
	dst.range = st.c.range;
	dst.colorspace = st.c.colorspace;

	auto sc = std::make_shared<Scaler>();
	if (video_scaler_create(&sc->s, &dst, &src, type) != VIDEO_SCALER_SUCCESS)
		return nullptr;
	sc->src_w = sw;
	sc->src_h = sh;
	sc->dst_w = dw;
	sc->dst_h = dh;
	return sc;
}

// ---- stills ----

struct BFree {
	void operator()(uint8_t *p) const { bfree(p); }
};

struct Decoded {
	std::unique_ptr<uint8_t, BFree> px; // 4 bytes per pixel, transparency already put over black
	int w = 0, h = 0;
	video_format format = VIDEO_FORMAT_RGBA;
};

FILE *open_rb(const std::string &path)
{
#ifdef _WIN32
	wchar_t *w = nullptr;
	if (os_utf8_to_wcs_ptr(path.c_str(), 0, &w) == 0 || !w)
		return nullptr;
	FILE *fp = _wfopen(w, L"rb");
	bfree(w);
	return fp;
#else
	return std::fopen(path.c_str(), "rb");
#endif
}
int seek64(FILE *fp, int64_t off, int whence)
{
#ifdef _WIN32
	return _fseeki64(fp, off, whence);
#else
	return fseeko(fp, (off_t)off, whence);
#endif
}
int64_t tell64(FILE *fp)
{
#ifdef _WIN32
	return _ftelli64(fp);
#else
	return (int64_t)ftello(fp);
#endif
}

// Opens the file and reads its header only (at most kProbeBytes): the checks that need no decoder.
bool probe_still(const std::string &path, std::string &error)
{
	// The plugin's own C runtime opens and reads: a FILE from obs.dll must not cross into it on Windows.
	FILE *fp = open_rb(path);
	if (!fp) {
		error = "the file cannot be opened";
		return false;
	}
	std::vector<uint8_t> head;
	int64_t size = 0;
	if (seek64(fp, 0, SEEK_END) == 0)
		size = tell64(fp);
	if (size > 0 && seek64(fp, 0, SEEK_SET) == 0) {
		head.resize(static_cast<size_t>(std::min<int64_t>(size, kProbeBytes)));
		head.resize(std::fread(head.data(), 1, head.size(), fp));
	}
	std::fclose(fp);

	if (size <= 0 || head.empty()) {
		error = "the file is empty";
		return false;
	}
	if (size > kMaxFileBytes) {
		error = "the file is bigger than 64 MB";
		return false;
	}
	// Only the types that are checked here reach the decoder: it would also open playlists and URLs.
	int w = 0, h = 0;
	if (!probe_image_size(head.data(), head.size(), w, h)) {
		error = "not a usable PNG, JPEG, GIF, BMP or WebP picture";
		return false;
	}
	if (w < kMinStillSide || h < kMinStillSide) {
		error = "the picture is too small";
		return false;
	}
	if (w > kMaxStillSide || h > kMaxStillSide || static_cast<int64_t>(w) * h > kMaxStillPixels) {
		error = "the picture is too large (at most 24 megapixels)";
		return false;
	}
	return true;
}

std::shared_ptr<const Decoded> decode_still(const std::string &path, std::string &error)
{
	if (!probe_still(path, error))
		return nullptr;

	gs_color_format gformat = GS_UNKNOWN;
	uint32_t cx = 0, cy = 0;
	gs_color_space space = GS_CS_SRGB;
	// Needs no graphics context: it only decodes with ffmpeg. PREMULTIPLY puts transparency over black.
	uint8_t *pixels = gs_create_texture_file_data3(path.c_str(), GS_IMAGE_ALPHA_PREMULTIPLY, &gformat, &cx, &cy,
						       &space);
	if (!pixels) {
		error = "the picture cannot be decoded";
		return nullptr;
	}
	auto d = std::make_shared<Decoded>();
	d->px.reset(pixels);
	switch (gformat) {
	case GS_RGBA:
		d->format = VIDEO_FORMAT_RGBA;
		break;
	case GS_BGRA:
		d->format = VIDEO_FORMAT_BGRA;
		break;
	case GS_BGRX:
		d->format = VIDEO_FORMAT_BGRX;
		break;
	default:
		error = "the picture has a pixel format that is not supported";
		return nullptr;
	}
	// The decoder can turn the picture (EXIF), so look at what it really returned.
	if (cx < kMinStillSide || cy < kMinStillSide || cx > kMaxStillSide || cy > kMaxStillSide ||
	    static_cast<int64_t>(cx) * cy > kMaxStillPixels) {
		error = "the picture has an unexpected size";
		return nullptr;
	}
	d->w = static_cast<int>(cx);
	d->h = static_cast<int>(cy);
	return d;
}

// Cuts the part of the picture that has the shape of the area, scales it and writes it into the
// planes at the area, converted with the matrix and the range of the vertical video.
bool convert_area(const Setup &st, const Decoded &img, Planes &pl, const Box &area)
{
	const Box cut = cover_crop(img.w, img.h, area.w, area.h);
	auto sc = make_scaler(st, img.format, VIDEO_RANGE_FULL, cut.w, cut.h, area.w, area.h, kStillScale);
	if (!sc)
		return false;
	const uint8_t *in[4] = {img.px.get() + (static_cast<size_t>(cut.y) * img.w + cut.x) * 4, nullptr, nullptr,
				nullptr};
	const uint32_t in_ls[4] = {static_cast<uint32_t>(img.w) * 4, 0, 0, 0};
	uint8_t *out[4] = {};
	uint32_t out_ls[4] = {};
	for (int p = 0; p < st.f.planes; p++) {
		out[p] = pl.data[p] + static_cast<size_t>(plane_rows(st.f, p, area.y)) * pl.linesize[p] +
			 row_bytes(st.f, p, area.x);
		out_ls[p] = pl.linesize[p];
	}
	return video_scaler_scale(sc->s, out, out_ls, in, in_ls);
}

struct Stills {
	std::shared_ptr<const Decoded> top, bottom; // kept: their areas change with the view
	std::shared_ptr<const Planes> full;         // already converted: it does not depend on the view
	uint64_t version = 0;
};

// What a state's background was made from.
struct BgKey {
	uint64_t version = 0;
	int top_h = 0, bottom_y = 0;
	bool operator==(const BgKey &o) const
	{
		return version == o.version && top_h == o.top_h && bottom_y == o.bottom_y;
	}
};

// Everything that compose() needs for one view; it is made on another thread and swapped in whole.
struct State {
	uint64_t fill_id = 0; // changes when the areas outside the program must be written again
	Layout layout;
	std::shared_ptr<Scaler> scaler;
	std::shared_ptr<const Planes> bg;
	BgKey key;
};

class Impl final : public Composer {
public:
	~Impl() override
	{
		{
			std::lock_guard<std::mutex> g(ctl_);
			quit_ = true;
		}
		cv_.notify_all();
		if (worker_.joinable())
			worker_.join();
	}

	std::string start(const ComposeConfig &config, const View &view)
	{
		st_.c = config;
		if (st_.c.colorspace == VIDEO_CS_DEFAULT)
			st_.c.colorspace = VIDEO_CS_709;
		if (st_.c.range == VIDEO_RANGE_DEFAULT)
			st_.c.range = VIDEO_RANGE_PARTIAL;
		if (!fmt_info(st_.c.format, st_.f))
			return "This video format is not supported (use NV12, I420, I444, P010 or I010)";
		if (st_.c.colorspace == VIDEO_CS_2100_PQ || st_.c.colorspace == VIDEO_CS_2100_HLG)
			return "HDR colour spaces are not supported";
		const std::string sizes = check_sizes(static_cast<int>(st_.c.src_w), static_cast<int>(st_.c.src_h),
						      static_cast<int>(st_.c.out_w), static_cast<int>(st_.c.out_h));
		if (!sizes.empty())
			return sizes;

		view_ = view;
		auto black = std::make_shared<Planes>();
		black->init(st_.f, static_cast<int>(st_.c.out_w), static_cast<int>(st_.c.out_h));
		fill_black(st_.f, st_.c.range, *black, static_cast<int>(st_.c.out_w), static_cast<int>(st_.c.out_h));
		black_ = black;

		std::string err;
		{
			std::lock_guard<std::mutex> g(build_);
			err = rebuild_locked();
		}
		if (!err.empty())
			return err;
		try {
			worker_ = std::thread([this] { worker_loop(); });
		} catch (const std::exception &) {
			return "Cannot start a thread";
		}
		return "";
	}

	std::string set_stills(const StillFiles &files) override
	{
		std::string notes;
		auto note = [&](const char *what, const std::string &why) {
			if (!notes.empty())
				notes += "; ";
			notes += what;
			notes += ": ";
			notes += why;
		};
		auto load = [&](const std::string &path, const char *what) -> std::shared_ptr<const Decoded> {
			if (path.empty())
				return nullptr;
			std::string why;
			auto d = decode_still(path, why);
			if (!d)
				note(what, why);
			return d;
		};

		// A file that is read again under the same name and cannot be read this time (it is being saved, or it
		// was damaged) keeps the picture that is on air.
		Stills s;
		const int w = static_cast<int>(st_.c.out_w), h = static_cast<int>(st_.c.out_h);
		if (!files.full.empty()) {
			bool kept = false;
			if (auto img = load(files.full, "Picture")) {
				auto planes = std::make_shared<Planes>();
				planes->init(st_.f, w, h);
				if (convert_area(st_, *img, *planes, Box{0, 0, w, h}))
					s.full = planes;
				else
					note("Picture", "it cannot be converted");
			} else if (files.full == loaded_.full && stills_.full) {
				s.full = stills_.full;
				kept = true;
			}
			if (kept)
				notes += " (the earlier picture stays)";
			// A failed full picture leaves everything black; the top and bottom files are not used then.
		} else {
			s.top = load(files.top, "Top picture");
			if (!s.top && !files.top.empty() && files.top == loaded_.top && stills_.top) {
				s.top = stills_.top;
				notes += " (the earlier picture stays)";
			}
			s.bottom = load(files.bottom, "Bottom picture");
			if (!s.bottom && !files.bottom.empty() && files.bottom == loaded_.bottom && stills_.bottom) {
				s.bottom = stills_.bottom;
				notes += " (the earlier picture stays)";
			}
		}
		loaded_ = files;

		std::lock_guard<std::mutex> g(build_);
		s.version = stills_.version + 1;
		stills_ = std::move(s);
		const std::string err = rebuild_locked();
		if (!err.empty())
			note("Vertical picture", err);
		return notes;
	}

	void set_view(const View &view) override
	{
		{
			std::lock_guard<std::mutex> g(ctl_);
			if (view.zoom == view_.zoom && view.pos_x == view_.pos_x && view.pos_y == view_.pos_y)
				return;
			view_ = view;
			dirty_ = true;
		}
		cv_.notify_one();
	}

	bool compose(const video_data *in, video_frame *out) override
	{
		if (!in || !out)
			return false;
		std::shared_ptr<const State> s;
		{
			std::lock_guard<std::mutex> g(state_mtx_);
			s = state_;
		}
		const Fmt &f = st_.f;
		const int sw = static_cast<int>(st_.c.src_w), ow = static_cast<int>(st_.c.out_w);
		const int oh = static_cast<int>(st_.c.out_h);
		for (int p = 0; p < f.planes; p++) {
			if (!in->data[p] || !out->data[p] || in->linesize[p] < static_cast<uint32_t>(row_bytes(f, p, sw)) ||
			    out->linesize[p] < static_cast<uint32_t>(row_bytes(f, p, ow)))
				return false;
		}
		const Layout &l = s->layout;

		// A cache frame keeps what was written to it, so the areas outside the program are written
		// only when this frame has not got the current ones.
		Seen *seen = find_seen(out);
		if (!seen || seen->fill_id != s->fill_id)
			write_areas(*s, out, oh);

		const uint8_t *src[4] = {};
		uint32_t src_ls[4] = {};
		uint8_t *dst[4] = {};
		uint32_t dst_ls[4] = {};
		for (int p = 0; p < f.planes; p++) {
			src[p] = in->data[p] + static_cast<size_t>(plane_rows(f, p, l.crop.y)) * in->linesize[p] +
				 row_bytes(f, p, l.crop.x);
			src_ls[p] = in->linesize[p];
			dst[p] = out->data[p] + static_cast<size_t>(plane_rows(f, p, l.dst.y)) * out->linesize[p];
			dst_ls[p] = out->linesize[p];
		}
		if (!video_scaler_scale(s->scaler->s, dst, dst_ls, src, src_ls))
			return false;

		if (!seen)
			seen = &seen_[seen_next_++ % kSeenSlots];
		seen->ptr = out->data[0];
		seen->fill_id = s->fill_id;
		for (int p = 0; p < kMaxPlanes; p++)
			seen->linesize[p] = out->linesize[p];
		return true;
	}

private:
	struct Seen {
		const uint8_t *ptr = nullptr;
		uint64_t fill_id = 0;
		uint32_t linesize[kMaxPlanes] = {};
	};

	Seen *find_seen(const video_frame *out)
	{
		for (Seen &e : seen_) {
			if (e.ptr != out->data[0])
				continue;
			// Same memory but another stride: what is in it is not laid out as we think.
			for (int p = 0; p < st_.f.planes; p++)
				if (e.linesize[p] != out->linesize[p])
					return nullptr;
			return &e;
		}
		return nullptr;
	}

	// Copies the rows above and below the program from the background.
	void write_areas(const State &s, video_frame *out, int out_h)
	{
		const Fmt &f = st_.f;
		const int ow = static_cast<int>(st_.c.out_w);
		for (int p = 0; p < f.planes; p++) {
			const int bytes = row_bytes(f, p, ow);
			const int top_rows = plane_rows(f, p, s.layout.top_h);
			const int bottom_row = plane_rows(f, p, s.layout.bottom_y);
			const int total = plane_rows(f, p, out_h);
			copy_rows(out->data[p], out->linesize[p], s.bg->data[p], s.bg->linesize[p], bytes, top_rows);
			copy_rows(out->data[p] + static_cast<size_t>(bottom_row) * out->linesize[p], out->linesize[p],
				  s.bg->data[p] + static_cast<size_t>(bottom_row) * s.bg->linesize[p], s.bg->linesize[p],
				  bytes, total - bottom_row);
		}
	}

	// Builds the state for the requested view and the current stills and swaps it in. The caller
	// holds build_. Returns "" or why the old state stays.
	std::string rebuild_locked()
	{
		View v;
		{
			std::lock_guard<std::mutex> g(ctl_);
			v = view_;
		}
		const int sw = static_cast<int>(st_.c.src_w), sh = static_cast<int>(st_.c.src_h);
		const int ow = static_cast<int>(st_.c.out_w), oh = static_cast<int>(st_.c.out_h);
		const Layout lay = make_layout(sw, sh, ow, oh, v.zoom, v.pos_x, v.pos_y);

		std::shared_ptr<const State> prev;
		{
			std::lock_guard<std::mutex> g(state_mtx_);
			prev = state_;
		}

		auto s = std::make_shared<State>();
		s->layout = lay;
		if (stills_.full)
			s->key = BgKey{stills_.version, 0, 0};
		else if (stills_.top || stills_.bottom)
			s->key = BgKey{stills_.version, lay.top_h, lay.bottom_y};
		else
			s->key = BgKey{stills_.version, 0, 0};

		if (prev && prev->layout == lay && prev->key == s->key)
			return "";

		// The scaler depends on the sizes only; the offsets are given with every picture.
		if (prev && prev->scaler->src_w == lay.crop.w && prev->scaler->src_h == lay.crop.h &&
		    prev->scaler->dst_w == lay.dst.w && prev->scaler->dst_h == lay.dst.h) {
			s->scaler = prev->scaler;
		} else {
			s->scaler = make_scaler(st_, st_.c.format, st_.c.range, lay.crop.w, lay.crop.h, lay.dst.w,
						lay.dst.h, kPictureScale);
			if (!s->scaler)
				return "the scaler cannot be made";
		}

		std::string note;
		if (stills_.full) {
			s->bg = stills_.full;
		} else if (stills_.top || stills_.bottom) {
			if (prev && prev->key == s->key) {
				s->bg = prev->bg;
			} else {
				auto pl = std::make_shared<Planes>();
				pl->init(st_.f, ow, oh);
				fill_black(st_.f, st_.c.range, *pl, ow, oh);
				if (stills_.top && lay.top_h >= 2 &&
				    !convert_area(st_, *stills_.top, *pl, Box{0, 0, ow, lay.top_h}))
					note = "the top picture cannot be converted";
				if (stills_.bottom && lay.bottom_h >= 2 &&
				    !convert_area(st_, *stills_.bottom, *pl, Box{0, lay.bottom_y, ow, lay.bottom_h}))
					note = "the bottom picture cannot be converted";
				s->bg = pl;
			}
		} else {
			s->bg = black_;
		}

		s->fill_id = (prev && prev->layout.dst == lay.dst && prev->bg == s->bg) ? prev->fill_id : ++fill_counter_;
		{
			std::lock_guard<std::mutex> g(state_mtx_);
			state_ = s;
		}
		return note;
	}

	void worker_loop()
	{
		std::unique_lock<std::mutex> lk(ctl_);
		while (!quit_) {
			cv_.wait(lk, [this] { return quit_ || dirty_; });
			if (quit_)
				break;
			dirty_ = false;
			lk.unlock();
			try {
				std::lock_guard<std::mutex> g(build_);
				const std::string err = rebuild_locked();
				if (!err.empty())
					blog(LOG_WARNING, "[ntj-vertical] new view not used: %s", err.c_str());
			} catch (const std::exception &e) {
				blog(LOG_WARNING, "[ntj-vertical] new view not used: %s", e.what());
			}
			lk.lock();
		}
	}

	Setup st_;
	std::shared_ptr<const Planes> black_;

	// Video thread only.
	std::array<Seen, kSeenSlots> seen_;
	size_t seen_next_ = 0;

	// Swapped in whole under a short lock, read by compose().
	StillFiles loaded_; // the files that stills_ was made from; only the thread that calls set_stills
	std::mutex state_mtx_;
	std::shared_ptr<const State> state_;

	// Held while a state is being built (decoding is done before it is taken).
	std::mutex build_;
	Stills stills_;
	uint64_t fill_counter_ = 0;

	// The requested view and the worker that builds the state for it.
	std::mutex ctl_;
	std::condition_variable cv_;
	View view_;
	bool dirty_ = false;
	bool quit_ = false;
	std::thread worker_;
};

} // namespace

bool still_stamp(const std::string &path, int64_t &mtime, int64_t &size)
{
	mtime = size = -1;
	if (path.empty())
		return false;
#ifdef _WIN32
	wchar_t *w = nullptr;
	if (os_utf8_to_wcs_ptr(path.c_str(), 0, &w) == 0 || !w)
		return false;
	WIN32_FILE_ATTRIBUTE_DATA data;
	const bool ok = GetFileAttributesExW(w, GetFileExInfoStandard, &data) != 0;
	bfree(w);
	if (!ok)
		return false;
	mtime = (int64_t)(((uint64_t)data.ftLastWriteTime.dwHighDateTime << 32) | data.ftLastWriteTime.dwLowDateTime);
	size = (int64_t)(((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow);
	return true;
#else
	struct stat st;
	if (stat(path.c_str(), &st) != 0)
		return false;
#ifdef __APPLE__
	const timespec &t = st.st_mtimespec;
#else
	const timespec &t = st.st_mtim;
#endif
	mtime = (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
	size = (int64_t)st.st_size;
	return true;
#endif
}

std::string check_still_file(const std::string &path)
{
	if (path.empty())
		return "";
	std::string why;
	return probe_still(path, why) ? "" : why;
}

std::unique_ptr<Composer> Composer::create(const ComposeConfig &config, const View &view, std::string &error)
{
	auto impl = std::make_unique<Impl>();
	error = impl->start(config, view);
	if (!error.empty())
		return nullptr;
	return impl;
}

} // namespace ntjv
