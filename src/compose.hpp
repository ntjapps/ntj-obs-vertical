// Makes the vertical picture in RAM: the whole program picture in the centre, stills above and below.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include <media-io/video-frame.h>
#include <media-io/video-io.h>

namespace ntjv {

struct ComposeConfig {
	// The main output's raw frames; the vertical picture has the same format, colour space and range.
	uint32_t src_w = 0, src_h = 0;
	video_format format = VIDEO_FORMAT_NV12;
	video_colorspace colorspace = VIDEO_CS_709;
	video_range_type range = VIDEO_RANGE_PARTIAL;
	uint32_t out_w = 1080, out_h = 1920;
};

struct View {
	double zoom = 1;    // 1 = the whole program picture, more cuts its sides, up to the full height
	double pos_x = 0.5; // which part of the program is kept, 0..1; matters only when zoom is above 1
	double pos_y = 0.5; // where the picture stands in the vertical one, 0 = top, 1 = bottom
};

struct StillFiles {
	std::string full;        // one picture for the whole vertical one; the program covers its centre
	std::string top, bottom; // or one for each area; an area without a picture is black
};

// Opens a still and checks its header and size without decoding it. "" when it can be used, else a short reason.
// Reads at most 512 KB.
std::string check_still_file(const std::string &path);
// When the file was last written and how big it is (-1 when it cannot be read), to see that a file was saved over.
bool still_stamp(const std::string &path, int64_t &mtime, int64_t &size);

class Composer {
public:
	// nullptr and a short reason when the format or the size cannot be used.
	static std::unique_ptr<Composer> create(const ComposeConfig &config, const View &view, std::string &error);
	virtual ~Composer() = default;

	// Reads and converts the files, then swaps them in. Slow: never call it on a video thread. Returns ""
	// or a short text for the user; an area whose file cannot be used is black.
	virtual std::string set_stills(const StillFiles &files) = 0;
	// Any thread; used from the next picture on.
	virtual void set_view(const View &view) = 0;
	// Video thread. `out` is a locked frame of the vertical video_t.
	virtual bool compose(const video_data *in, video_frame *out) = 0;
};

} // namespace ntjv
