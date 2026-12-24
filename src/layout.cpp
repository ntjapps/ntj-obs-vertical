#include "layout.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace ntjv {

namespace {

constexpr int kMinSize = 16;
constexpr int kMaxSize = 16384;

int even_near(double v)
{
	return 2 * static_cast<int>(std::lround(v / 2));
}

double unit(double v, double fallback)
{
	if (!std::isfinite(v))
		return fallback;
	return std::min(1.0, std::max(0.0, v));
}

// How tall the whole program is when it is scaled to the full width.
double base_height(int src_w, int src_h, int out_w)
{
	return static_cast<double>(out_w) * src_h / src_w;
}

uint32_t be16(const uint8_t *p)
{
	return static_cast<uint32_t>(p[0]) << 8 | p[1];
}
uint32_t be32(const uint8_t *p)
{
	return be16(p) << 16 | be16(p + 2);
}
uint32_t le16(const uint8_t *p)
{
	return static_cast<uint32_t>(p[1]) << 8 | p[0];
}
uint32_t le32(const uint8_t *p)
{
	return le16(p + 2) << 16 | le16(p);
}

bool probe_jpeg(const uint8_t *b, size_t n, int &w, int &h)
{
	size_t pos = 2;
	while (pos + 4 <= n) {
		if (b[pos] != 0xFF) {
			pos++;
			continue;
		}
		const uint8_t marker = b[pos + 1];
		if (marker == 0xFF) { // fill byte
			pos++;
			continue;
		}
		if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8) || marker == 0x00) {
			pos += 2;
			continue;
		}
		if (marker == 0xD9 || marker == 0xDA) // no size before the picture data
			return false;
		const uint32_t length = be16(b + pos + 2);
		const bool frame = marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
		if (frame) {
			if (pos + 9 > n)
				return false;
			h = static_cast<int>(be16(b + pos + 5));
			w = static_cast<int>(be16(b + pos + 7));
			return true;
		}
		if (length < 2)
			return false;
		pos += 2 + length;
	}
	return false;
}

bool probe_webp(const uint8_t *b, size_t n, int &w, int &h)
{
	if (n < 30)
		return false;
	if (!std::memcmp(b + 12, "VP8X", 4)) {
		w = 1 + static_cast<int>(b[24] | b[25] << 8 | b[26] << 16);
		h = 1 + static_cast<int>(b[27] | b[28] << 8 | b[29] << 16);
		return true;
	}
	if (!std::memcmp(b + 12, "VP8L", 4)) {
		if (b[20] != 0x2F)
			return false;
		w = 1 + static_cast<int>((b[21] | (b[22] & 0x3F) << 8));
		h = 1 + static_cast<int>((b[22] >> 6) | b[23] << 2 | (b[24] & 0x0F) << 10);
		return true;
	}
	if (!std::memcmp(b + 12, "VP8 ", 4)) {
		if (b[23] != 0x9D || b[24] != 0x01 || b[25] != 0x2A)
			return false;
		w = static_cast<int>(le16(b + 26) & 0x3FFF);
		h = static_cast<int>(le16(b + 28) & 0x3FFF);
		return true;
	}
	return false;
}

} // namespace

std::string check_sizes(int src_w, int src_h, int out_w, int out_h)
{
	auto ok = [](int v) { return v >= kMinSize && v <= kMaxSize && v % 2 == 0; };
	if (!ok(src_w) || !ok(src_h))
		return "The size of the program picture must be even, from 16 to 16384";
	if (!ok(out_w) || !ok(out_h))
		return "The size of the vertical picture must be even, from 16 to 16384";
	return "";
}

double max_zoom(int src_w, int src_h, int out_w, int out_h)
{
	return std::max(1.0, out_h / base_height(src_w, src_h, out_w));
}

Layout make_layout(int src_w, int src_h, int out_w, int out_h, double zoom, double pos_x, double pos_y)
{
	pos_x = unit(pos_x, 0.5);
	pos_y = unit(pos_y, 0.5);
	const double base_h = base_height(src_w, src_h, out_w);
	const double zmax = max_zoom(src_w, src_h, out_w, out_h);
	zoom = std::isfinite(zoom) ? std::min(zmax, std::max(1.0, zoom)) : 1.0;

	Layout l;
	l.dst.w = out_w;
	l.dst.h = std::min(out_h, std::max(2, even_near(std::min<double>(base_h * zoom, out_h))));
	l.dst.y = even_near(pos_y * (out_h - l.dst.h));

	if (base_h <= out_h) {
		// The sides are cut: the zoom is how many times fewer columns the program shows. At zoom 1 the
		// cut is exactly nothing, even when the height is rounded to an even number.
		l.crop.h = src_h;
		l.crop.w = std::min(src_w, std::max(2, even_near(src_w / zoom)));
		l.crop.y = 0;
	} else {
		// The program is taller than the vertical picture: cut top and bottom to its shape instead.
		l.crop.w = src_w;
		l.crop.h = std::min(src_h, std::max(2, even_near(static_cast<double>(src_w) * l.dst.h / out_w)));
		l.crop.y = even_near((src_h - l.crop.h) / 2.0);
	}
	l.crop.x = even_near(pos_x * (src_w - l.crop.w));

	l.top_h = l.dst.y;
	l.bottom_y = l.dst.y + l.dst.h;
	l.bottom_h = out_h - l.bottom_y;
	return l;
}

Box cover_crop(int img_w, int img_h, int area_w, int area_h)
{
	Box b;
	const int64_t lhs = static_cast<int64_t>(img_w) * area_h;
	const int64_t rhs = static_cast<int64_t>(img_h) * area_w;
	if (lhs >= rhs) { // the picture is wider than the area: cut the sides
		b.h = img_h;
		b.w = static_cast<int>(std::llround(static_cast<double>(img_h) * area_w / area_h));
	} else {
		b.w = img_w;
		b.h = static_cast<int>(std::llround(static_cast<double>(img_w) * area_h / area_w));
	}
	b.w = std::min(img_w, std::max(1, b.w));
	b.h = std::min(img_h, std::max(1, b.h));
	b.x = (img_w - b.w) / 2;
	b.y = (img_h - b.h) / 2;
	return b;
}

bool probe_image_size(const uint8_t *b, size_t n, int &w, int &h)
{
	w = h = 0;
	static const uint8_t png[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
	bool ok = false;
	if (n >= 24 && !std::memcmp(b, png, 8) && !std::memcmp(b + 12, "IHDR", 4)) {
		const uint32_t pw = be32(b + 16), ph = be32(b + 20);
		if (pw > 0x7FFFFFFF || ph > 0x7FFFFFFF)
			return false;
		w = static_cast<int>(pw);
		h = static_cast<int>(ph);
		ok = true;
	} else if (n >= 4 && b[0] == 0xFF && b[1] == 0xD8) {
		ok = probe_jpeg(b, n, w, h);
	} else if (n >= 10 && (!std::memcmp(b, "GIF87a", 6) || !std::memcmp(b, "GIF89a", 6))) {
		w = static_cast<int>(le16(b + 6));
		h = static_cast<int>(le16(b + 8));
		ok = true;
	} else if (n >= 26 && b[0] == 'B' && b[1] == 'M') {
		const uint32_t header = le32(b + 14);
		if (header == 12) {
			w = static_cast<int>(le16(b + 18));
			h = static_cast<int>(le16(b + 20));
			ok = true;
		} else if (header >= 40 && n >= 26) {
			const int32_t bw = static_cast<int32_t>(le32(b + 18));
			const int32_t bh = static_cast<int32_t>(le32(b + 22));
			if (bw == INT32_MIN || bh == INT32_MIN)
				return false;
			w = bw;
			h = bh < 0 ? -bh : bh; // a negative height means top-down
			ok = true;
		}
	} else if (n >= 16 && !std::memcmp(b, "RIFF", 4) && !std::memcmp(b + 8, "WEBP", 4)) {
		ok = probe_webp(b, n, w, h);
	}
	return ok && w > 0 && h > 0;
}

} // namespace ntjv
