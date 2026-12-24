// The section that NTJ Vertical gives to the NTJ Doctor (docs/doctor.md): what the vertical picture and its ONE shared
// encoder cost this PC, what each destination and all of them send, what is live now. No libobs calls in here, so that
// it is unit tested without OBS. src/doctor_provider.cpp reads OBS and the settings and fills the input.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "doctor/section.hpp"
#include "logic.hpp"

namespace ntjv {

// What the running session tells the doctor. Defined in session.cpp (it owns all of this). Every field has a harmless
// default; with no session the defaults say "nothing runs". The function is read-only, quick, called on OBS's user
// interface thread, and must never wait for a lock that a start or a stop holds (use try_lock for the fields marked
// "live" and leave the default when the lock is busy).
struct SessionDoctorView {
	bool running = false;   // Mode::Running (not Starting, not Stopping)
	bool vertical = false;  // it makes a vertical picture, so an encoder exists
	Path path = Path::Compose;
	Size size;              // the size of the vertical picture it runs with
	double fps = 0;         // pictures per second it is set to make (main fps / divisor), before the half rate
	// live: the id of the encoder that is really in use ("obs_x264", "obs_qsv11_soft_v2", ...), "" when not known
	std::string encoder_id;
	bool half_rate = false;  // live: the PC is too slow and every second picture is left out
	uint64_t dropped = 0;    // live: pictures that were replaced because the composing was late, since the start
	double compose_ms = -1;  // live: average time to compose one picture in milliseconds; -1 not known
	DestState dest[kMaxDestinations]; // the state of each destination slot (Off when nothing runs)
	std::vector<std::string> bad_encoders; // encoders that failed twice in this run of OBS ("Automatic" skips them)
};
SessionDoctorView session_doctor_view();

struct DoctorDest {
	std::string name;       // already without any key
	bool enabled = false;
	bool vertical = true;   // false: the normal picture, with OBS's own stream and encoders
	bool valid = false;     // check_destination() found nothing wrong; says nothing about the key itself
};

struct DoctorInput {
	std::string plugin_version;
	// the settings
	std::string size = "1080x1920", fps = "30", encoder = "auto", x264_preset = "superfast";
	int x264_threads = 1;
	int bitrate = 0;               // 0 = the default for the size
	bool use_vscenes = false;      // the setting "use scenes ending in [V]" AND such a scene exists now
	std::vector<DoctorDest> dests; // all eight slots, in order
	// OBS
	std::vector<std::string> registered; // the encoder ids that this OBS has
	uint32_t main_fps_num = 60, main_fps_den = 1;
	int main_video_kbps = 0;       // OBS's own stream (what the normal destinations copy); 0: not known
	int main_audio_kbps = 0;       // 0: 160 is assumed
	// the session
	SessionDoctorView live;
};

// Audio that goes with the picture of each vertical destination (the encoder of the plugin or OBS's own AAC)
constexpr int kDoctorAudioKbps = 128;

ntj::doctor::Section build_doctor_section(const DoctorInput &in);

// Defined in doctor_provider.cpp (libobs): reads OBS and the plugin's settings and gives the section as JSON.
std::string doctor_section_json();

} // namespace ntjv
