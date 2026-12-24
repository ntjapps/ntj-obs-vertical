// Geometry of the vertical picture. No libobs here, so the unit tests can run without OBS.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace ntjv {

struct Box {
	int x = 0, y = 0, w = 0, h = 0;
	bool operator==(const Box &o) const { return x == o.x && y == o.y && w == o.w && h == o.h; }
	bool operator!=(const Box &o) const { return !(*this == o); }
};

struct Layout {
	Box crop; // the part of the program that is scaled; x, y, w and h are even
	Box dst;  // where it stands in the vertical picture; x is 0, w is the full width, y and h are even
	// The still areas are what is left above and below the program.
	int top_h = 0;
	int bottom_y = 0, bottom_h = 0;
	bool operator==(const Layout &o) const { return crop == o.crop && dst == o.dst; }
};

// Sizes that the composer can work with: all four even, not smaller than 16, not larger than 16384.
// Returns "" or a short reason.
std::string check_sizes(int src_w, int src_h, int out_w, int out_h);

// The zoom at which the program picture is as tall as the whole vertical picture.
double max_zoom(int src_w, int src_h, int out_w, int out_h);

// zoom is clamped to 1..max_zoom, pos_x and pos_y to 0..1 (NaN gives the default), so that any value is safe.
Layout make_layout(int src_w, int src_h, int out_w, int out_h, double zoom, double pos_x, double pos_y);

// The part of a picture that fills an area without stretching it: the middle, cut on the sides or on
// top and bottom.
Box cover_crop(int img_w, int img_h, int area_w, int area_h);

// Reads the size of a PNG, JPEG, GIF, BMP or WebP from the first bytes of the file, so that a file
// that claims to be huge is refused before anything is decoded. false when the type is none of those
// or the header is cut or damaged.
bool probe_image_size(const uint8_t *bytes, size_t length, int &width, int &height);

} // namespace ntjv
