// What the parts of the plugin that use libobs share.
#pragma once

#include <string>
#include <vector>

#include <obs.h>

#include "compose.hpp"
#include "logic.hpp"

namespace ntjv {

struct DestConfig {
	bool enabled = false;
	bool vertical = true; // false: the normal picture, with the encoders of OBS's own stream
	DestType type = DestType::Other;
	std::string name, server, key; // server and key are trimmed; YouTube has its fixed server
};

struct Config {
	DestConfig dests[kMaxDestinations];
	std::string still_full, still_top, still_bottom;
	std::string size = "1080x1920", fps = "30", encoder = "auto", x264_preset = "superfast";
	int bitrate = 0; // 0 = the default for the size
	int x264_threads = 1;
	double zoom = 1, pos_x = 0.5, pos_y = 0.5;
	bool follow_obs = true;
	bool use_vscenes = false; // the canvas path for scenes ending in [V]; off: only the composed picture
};

void set_defaults(obs_data_t *settings);
Config read_config(obs_data_t *settings);
StillFiles still_files(const Config &cfg);
View view_of(const Config &cfg);
std::vector<std::string> secrets_of(const Config &cfg);

// Prints to the OBS log. Keys are removed from the text.
void logf(int level, const char *fmt, ...);
void set_log_secrets(const std::vector<std::string> &secrets);

// ---- the picture source (settings.cpp)
// Creates the private source on first use. Returns nullptr when libobs refuses.
obs_source_t *picture_get();
// The source that draws the canvas path (made on first use, owned by the plugin).
obs_source_t *picture_draw_source();
void picture_destroy();
// A copy of the settings as they were at the last change. Safe from every thread: the obs_data of the settings
// source belongs to OBS's window and is never read anywhere but on the thread that changes it.
Config picture_config();
// What is wrong with the chosen still files ("" when nothing). Header check only; the UI thread makes it.
std::string picture_stills_check();
void picture_refresh_stills_check();
// The [V] scene of the program scene, or nullptr. Called from the UI thread.
void picture_refresh_vscene();
void picture_release_vscene();
// For the side panel. They never wait: false when another thread has the lock just now.
bool picture_try_labels(DestLabel (&labels)[kMaxDestinations], std::vector<std::string> &secrets);
bool picture_try_stills_check(std::string &text);
bool picture_save_failed(); // the settings cannot be written. UI thread.
// Whether a scene with a name ending in " [V]" exists.
bool picture_has_vscenes();
// Canvas: the [V] scene is drawn and active; Compose: only the program; Idle: for the settings window.
enum class PicMode { Idle, Canvas, Compose };
void picture_set_mode(PicMode mode);
void picture_reload();
// Writes settings that could not be written before, if there are any. UI thread.
void picture_save_again();
bool picture_profile_has_file();
void register_picture_source();
void picture_open_settings();
std::vector<std::string> frontend_scene_names();
std::string frontend_current_scene_name();

// ---- the session (session.cpp)
void session_init();
void session_shutdown();
void session_start();
void session_stop();
void session_toggle();
bool session_active();
// Called by the picture source when the settings changed.
void session_settings_changed();
std::string session_status_text();
std::string session_dest_text(int index);
std::string session_stills_text();
// What the side panel shows. Never waits and calls nothing of libobs: false leaves the panel as it is. UI thread.
bool session_panel_state(ntj_panel_state &out);
void session_on_event(enum obs_frontend_event event);

} // namespace ntjv
