// Reads OBS and the plugin's settings for the NTJ Doctor's section (src/doctor_section.cpp builds it). Called by the
// doctor only while its window is open or refreshed, on OBS's user interface thread; nothing runs otherwise.
// Nothing in here ever touches a stream key: the destinations are given to the section as names and flags only.
#include <string>
#include <vector>

#include <obs-frontend-api.h>
#include <obs.h>
#include <util/base.h>
#include <util/bmem.h>
#include <util/config-file.h>

#include "doctor_section.hpp"
#include "plugin.hpp"
#include "version.hpp"

namespace ntjv {

namespace {

std::string text_of(const char *s)
{
	return s ? s : "";
}

// The bit rate of OBS's own stream, which the normal destinations copy: from the running stream when there is one,
// else from the profile (Simple mode: SimpleOutput; Advanced mode: the stream encoder's own file). 0: not known.
void main_stream_bitrates(int &video, int &audio)
{
	video = audio = 0;
	if (obs_frontend_streaming_active()) {
		if (obs_output_t *out = obs_frontend_get_streaming_output()) {
			if (obs_encoder_t *enc = obs_output_get_video_encoder(out)) {
				if (obs_data_t *s = obs_encoder_get_settings(enc)) {
					video = (int)obs_data_get_int(s, "bitrate");
					obs_data_release(s);
				}
			}
			if (obs_encoder_t *enc = obs_output_get_audio_encoder(out, 0)) {
				if (obs_data_t *s = obs_encoder_get_settings(enc)) {
					audio = (int)obs_data_get_int(s, "bitrate");
					obs_data_release(s);
				}
			}
			obs_output_release(out);
		}
		if (video > 0)
			return;
	}
	config_t *cfg = obs_frontend_get_profile_config();
	if (!cfg)
		return;
	if (text_of(config_get_string(cfg, "Output", "Mode")) == "Advanced") {
		audio = (int)config_get_uint(cfg, "AdvOut", "Track1Bitrate");
		if (char *dir = obs_frontend_get_current_profile_path()) {
			const std::string path = std::string(dir) + "/streamEncoder.json";
			bfree(dir);
			if (obs_data_t *s = obs_data_create_from_json_file(path.c_str())) {
				video = (int)obs_data_get_int(s, "bitrate");
				obs_data_release(s);
			}
		}
	} else {
		video = (int)config_get_uint(cfg, "SimpleOutput", "VBitrate");
		audio = (int)config_get_uint(cfg, "SimpleOutput", "ABitrate");
	}
}

} // namespace

std::string doctor_section_json()
{
	const Config cfg = picture_config();
	const std::vector<std::string> secrets = secrets_of(cfg);

	DoctorInput in;
	in.plugin_version = NTJ_PLUGIN_VERSION;
	in.size = cfg.size;
	in.fps = cfg.fps;
	in.encoder = cfg.encoder;
	in.x264_preset = cfg.x264_preset;
	in.x264_threads = cfg.x264_threads;
	in.bitrate = cfg.bitrate;
	in.use_vscenes = picture_has_vscenes(); // false unless the setting is on and such a scene exists now

	for (int i = 0; i < kMaxDestinations; i++) {
		const DestConfig &c = cfg.dests[i];
		DoctorDest d;
		d.name = redact(c.name.empty() ? "Destination " + std::to_string(i + 1) : c.name, secrets);
		d.enabled = c.enabled;
		d.vertical = c.vertical;
		d.valid = check_destination(c.type, c.server, c.key).empty();
		in.dests.push_back(d);
	}

	const char *id = nullptr;
	for (size_t i = 0; obs_enum_encoder_types(i, &id); i++)
		in.registered.push_back(id);

	obs_video_info ovi = {};
	if (obs_get_video_info(&ovi)) {
		in.main_fps_num = ovi.fps_num;
		in.main_fps_den = ovi.fps_den;
	}
	main_stream_bitrates(in.main_video_kbps, in.main_audio_kbps);
	in.live = session_doctor_view();
	return ntj::doctor::section_to_json(build_doctor_section(in));
}

} // namespace ntjv
