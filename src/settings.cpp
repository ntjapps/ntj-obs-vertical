// The settings of the plugin, kept as the settings of a private source. OBS's own properties window shows
// them (obs_frontend_open_source_properties). The source draws nothing, so the window has no live picture.
#include <obs-frontend-api.h>
#include <obs-module.h>
#include <graphics/graphics.h>
#include <util/bmem.h>
#include <util/platform.h>

#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <mutex>

#include "plugin.hpp"

namespace ntjv {

// ------------------------------------------------------------------ log

static std::mutex g_log_mx;
static std::vector<std::string> g_log_secrets;

void set_log_secrets(const std::vector<std::string> &secrets)
{
	std::lock_guard<std::mutex> lk(g_log_mx);
	g_log_secrets = secrets;
}

void logf(int level, const char *fmt, ...)
{
	char buf[1024];
	va_list args;
	va_start(args, fmt);
	vsnprintf(buf, sizeof(buf), fmt, args);
	va_end(args);
	std::string text;
	{
		std::lock_guard<std::mutex> lk(g_log_mx);
		text = redact(buf, g_log_secrets);
	}
	blog(level, "[ntj-obs-vertical] %s", text.c_str());
}

// ------------------------------------------------------------------ config

static const char *kPictureId = "ntj_vertical_picture";

static std::string key_of(int i, const char *what)
{
	return "dest" + std::to_string(i + 1) + "_" + what;
}

void set_defaults(obs_data_t *s)
{
	for (int i = 0; i < kMaxDestinations; i++) {
		obs_data_set_default_bool(s, key_of(i, "enabled").c_str(), false);
		obs_data_set_default_string(s, key_of(i, "picture").c_str(), "vertical");
		obs_data_set_default_string(s, key_of(i, "type").c_str(), i == 0 ? "youtube" : i == 1 ? "instagram" : "other");
	}
	obs_data_set_default_bool(s, "use_vscenes", false);
	obs_data_set_default_string(s, "size", "1080x1920");
	obs_data_set_default_string(s, "fps", "30");
	obs_data_set_default_string(s, "encoder", "auto");
	obs_data_set_default_string(s, "preset", "superfast");
	obs_data_set_default_int(s, "threads", 1);
	obs_data_set_default_int(s, "bitrate", 0);
	obs_data_set_default_double(s, "zoom", 100);
	obs_data_set_default_double(s, "pos_x", 50);
	obs_data_set_default_double(s, "pos_y", 50);
	obs_data_set_default_bool(s, "follow_obs", true);
}

Config read_config(obs_data_t *s)
{
	Config c;
	for (int i = 0; i < kMaxDestinations; i++) {
		DestConfig &d = c.dests[i];
		d.enabled = obs_data_get_bool(s, key_of(i, "enabled").c_str());
		d.vertical = std::string(obs_data_get_string(s, key_of(i, "picture").c_str())) != "normal";
		d.type = parse_dest_type(obs_data_get_string(s, key_of(i, "type").c_str()));
		d.name = trim(obs_data_get_string(s, key_of(i, "name").c_str()));
		d.server = trim(obs_data_get_string(s, key_of(i, "server").c_str()));
		d.key = trim(obs_data_get_string(s, key_of(i, "key").c_str()));
		if (d.type == DestType::YouTube)
			d.server = youtube_server();
		if (d.name.empty())
			d.name = d.type == DestType::YouTube ? "YouTube" : d.type == DestType::Instagram ? "Instagram" :
								      "Destination " + std::to_string(i + 1);
	}
	c.still_full = obs_data_get_string(s, "still_full");
	c.still_top = obs_data_get_string(s, "still_top");
	c.still_bottom = obs_data_get_string(s, "still_bottom");
	c.size = obs_data_get_string(s, "size");
	c.fps = obs_data_get_string(s, "fps");
	c.encoder = obs_data_get_string(s, "encoder");
	c.x264_preset = obs_data_get_string(s, "preset");
	if (c.x264_preset != "ultrafast" && c.x264_preset != "superfast" && c.x264_preset != "veryfast")
		c.x264_preset = "superfast";
	c.bitrate = (int)obs_data_get_int(s, "bitrate");
	c.x264_threads = (int)obs_data_get_int(s, "threads");
	if (c.x264_threads < 1 || c.x264_threads > 8)
		c.x264_threads = 1;
	c.zoom = obs_data_get_double(s, "zoom") / 100.0;
	if (c.zoom < 1)
		c.zoom = 1;
	c.pos_x = obs_data_get_double(s, "pos_x") / 100.0;
	c.pos_y = obs_data_get_double(s, "pos_y") / 100.0;
	c.follow_obs = obs_data_get_bool(s, "follow_obs");
	c.use_vscenes = obs_data_get_bool(s, "use_vscenes");
	return c;
}

StillFiles still_files(const Config &cfg)
{
	StillFiles f;
	f.full = cfg.still_full;
	f.top = cfg.still_top;
	f.bottom = cfg.still_bottom;
	return f;
}

View view_of(const Config &cfg)
{
	View v;
	v.zoom = cfg.zoom;
	v.pos_x = cfg.pos_x;
	v.pos_y = cfg.pos_y;
	return v;
}

std::vector<std::string> secrets_of(const Config &cfg)
{
	std::vector<std::string> s;
	for (const DestConfig &d : cfg.dests) {
		if (!d.key.empty())
			s.push_back(d.key);
	}
	return s;
}

// ------------------------------------------------------------------ files

// The settings are in the folder of the OBS profile, next to OBS's own service.json. Not in the scene
// collection: that is passed on to other people.
static std::string settings_path()
{
	char *dir = obs_frontend_get_current_profile_path();
	if (!dir)
		return "";
	std::string p = std::string(dir) + "/ntj-vertical.json";
	bfree(dir);
	return p;
}

// With the C runtime of this DLL: on Windows a FILE of obs.dll must not be used here (docs/design.md).
static std::FILE *open_to_write(const std::string &path)
{
#ifdef _WIN32
	wchar_t *w = nullptr;
	if (os_utf8_to_wcs_ptr(path.c_str(), 0, &w) == 0 || !w)
		return nullptr;
	std::FILE *f = _wfopen(w, L"wb");
	bfree(w);
	return f;
#else
	return std::fopen(path.c_str(), "wb");
#endif
}

// Writes a new file next to the settings and puts it in their place only when every byte of it was accepted; the settings
// before it become the .bak. A write that fails touches neither. Not obs_data_save_json_safe: it does not look at the
// results of fflush and fclose, and on a full disk a file of less than about 4 KB fails only there, so it would put an empty
// file in the place of the settings and call that a success.
static bool write_settings_file(const std::string &path, const std::string &json)
{
	if (json.empty())
		return false;
	const std::string tmp = path + ".tmp", bak = path + ".bak";
	std::FILE *f = open_to_write(tmp);
	if (!f)
		return false;
	bool ok = std::fwrite(json.data(), 1, json.size(), f) == json.size();
	ok = std::fflush(f) == 0 && ok;
	ok = std::fclose(f) == 0 && ok;
	if (ok) {
		const bool had = os_file_exists(path.c_str());
		if (os_safe_replace(path.c_str(), tmp.c_str(), bak.c_str()) == 0)
			return true;
		// it can stop half way, with the settings already moved to the .bak: put them back
		if (had && !os_file_exists(path.c_str()))
			os_rename(bak.c_str(), path.c_str());
	}
	os_unlink(tmp.c_str()); // it holds keys, and maybe only a part
	return false;
}

// ------------------------------------------------------------------ the source

namespace {

// The settings are kept by a source that draws nothing: its update runs on the thread that changes a value
// and not on the graphics thread. The canvas path ([V] scenes) draws with a second private source.
struct Picture {
	obs_source_t *source = nullptr; // the settings
	obs_source_t *draw = nullptr;   // the canvas path only
	std::atomic<int> w{1080}, h{1920};
	std::atomic<bool> use_scene{true};
	PicMode mode = PicMode::Idle; // guarded by mx
	std::atomic<int> zoom_m{1000}, pos_x_m{500}, pos_y_m{500};
	std::atomic<bool> loading{true};
	std::atomic<bool> stale{false};   // the profile changed while a window still holds this source
	std::atomic<bool> foreign{false}; // made by OBS (a scene collection that holds one), not by picture_get
	std::mutex mx; // guards scene and mode
	obs_source_t *scene = nullptr; // a strong reference
	bool scene_active = false;     // obs_source_inc_active was called on the scene, once
	std::string saved;             // the JSON that is in the file
	std::atomic<bool> save_failed{false}; // the file does not hold the values of this source
	std::string unsaved;           // the JSON that could not be written (while save_failed)
	std::string path;              // the file of the profile this source was loaded from: it only ever saves there
	std::string stills_checked;    // the still paths that g_still_check was made for
};
Picture *g_pic = nullptr;
std::mutex g_dead_mx;
std::vector<Picture *> g_dead;
std::atomic<bool> g_creating{false}; // picture_get is making the one private source
std::mutex g_get_mx;                 // one thread makes it

// What every thread but the UI thread reads. The obs_data of the settings source is written by OBS's window with
// no lock at all (it frees and moves items while a key is typed), so only the thread that gets the change reads it.
std::mutex g_cfg_mx;
Config g_cfg;
std::mutex g_check_mx;
std::string g_still_check;

void store_config(const Config &c)
{
	std::lock_guard<std::mutex> lk(g_cfg_mx);
	g_cfg = c;
}

// The header of each chosen still, so that a file that is missing or refused shows before the start.
void check_stills(Picture *p, const Config &c)
{
	const std::string key = c.still_full + "\n" + c.still_top + "\n" + c.still_bottom;
	if (key == p->stills_checked)
		return;
	p->stills_checked = key;
	std::string text;
	auto add = [&](const char *what, const std::string &path) {
		const std::string why = check_still_file(path);
		if (why.empty())
			return;
		if (!text.empty())
			text += "; ";
		text += std::string(what) + ": " + why;
	};
	if (!c.still_full.empty()) {
		add("Picture", c.still_full);
	} else {
		add("Top picture", c.still_top);
		add("Bottom picture", c.still_bottom);
	}
	std::lock_guard<std::mutex> lk(g_check_mx);
	g_still_check = text;
}

void apply_view(Picture *p, obs_data_t *settings)
{
	Size s = parse_size(obs_data_get_string(settings, "size"));
	p->w = s.w;
	p->h = s.h;
	double zoom = obs_data_get_double(settings, "zoom");
	p->zoom_m = (int)std::lround((zoom < 100 ? 100 : zoom) * 10);
	p->pos_x_m = (int)std::lround(obs_data_get_double(settings, "pos_x") * 10);
	p->pos_y_m = (int)std::lround(obs_data_get_double(settings, "pos_y") * 10);
}

const char *pic_name(void *)
{
	return "NTJ Vertical settings";
}
const char *draw_name(void *)
{
	return "NTJ Vertical picture";
}

void *pic_create(obs_data_t *settings, obs_source_t *source)
{
	Picture *p = new Picture;
	p->source = source;
	apply_view(p, settings);
	if (g_creating)
		g_pic = p;
	else
		p->foreign = true; // OBS made it (a scene collection kept one): it must never replace the real one
	return p;
}

void pic_destroy(void *data)
{
	Picture *p = (Picture *)data;
	if (g_pic == p) {
		g_pic = nullptr;
		delete p;
	} else if (p->foreign) {
		delete p;
	} else {
		// A source of an earlier profile that a window held. Another thread may still be inside a call that took
		// the pointer from g_pic before the profile changed, so it is kept until the plugin unloads.
		std::lock_guard<std::mutex> lk(g_dead_mx);
		g_dead.push_back(p);
	}
}

void pic_defaults(obs_data_t *settings)
{
	set_defaults(settings);
}

// Each source has a state of its own: a window that still holds the settings of an earlier profile saves to another file,
// and must neither clear nor set the warning of the profile that is in use. The window reads the state when it opens and
// with its buttons (OBS gives no way to change a text in it at any other time).
void note_saved(Picture *p, bool ok)
{
	if (p->save_failed.exchange(!ok) == !ok)
		return;
	if (ok)
		logf(LOG_INFO, "the settings are saved again");
	else
		logf(LOG_WARNING, "cannot save the settings (is the disk full?): without room they are lost when the profile changes or OBS closes");
}

// Tries to write again what could not be written: the operator may have made room without changing a setting. On the UI thread,
// and always to the file of the profile that the values belong to. False when they are still not saved.
bool save_again(Picture *p)
{
	if (!p->save_failed)
		return true;
	if (!write_settings_file(p->path, p->unsaved))
		return false;
	p->saved = p->unsaved;
	p->unsaved.clear();
	note_saved(p, true);
	return true;
}

// p stops being the settings in use (the profile has changed, OBS closes).
void save_last_time(Picture *p)
{
	if (!save_again(p))
		logf(LOG_WARNING, "the last changes of the settings could not be saved and are lost; the file has the settings before them");
}

// Runs on the thread that changes the value (the window's), never on the graphics thread.
void pic_update(void *data, obs_data_t *settings)
{
	Picture *p = (Picture *)data;
	apply_view(p, settings);
	if (p->loading || p->foreign)
		return;
	const char *js = obs_data_get_json(settings);
	std::string json = js ? js : "";
	if (json != p->saved) {
		// Always the file this source was loaded from: after a profile change a window that is still open must
		// not write the old profile's values into the new profile's file.
		// What could not be written is tried again at the next change, and in save_again.
		if (p->path.empty() || write_settings_file(p->path, json)) {
			p->saved = json;
			p->unsaved.clear();
			note_saved(p, true);
		} else {
			p->unsaved = json;
			note_saved(p, false);
		}
	} else {
		p->unsaved.clear();
		note_saved(p, true); // back to what the file holds: nothing is unsaved
	}
	if (p->stale)
		return;
	const Config c = read_config(settings);
	store_config(c); // before the session hears about it
	check_stills(p, c);
	session_settings_changed();
}

uint32_t pic_width(void *)
{
	return g_pic ? (uint32_t)g_pic->w.load() : 1080;
}
uint32_t pic_height(void *)
{
	return g_pic ? (uint32_t)g_pic->h.load() : 1920;
}

// The program in the middle of the vertical picture, as far as the zoom and the position allow.
void draw_program(Picture *p)
{
	gs_texture_t *tex = obs_get_main_texture();
	if (!tex)
		return;
	const float tw = (float)gs_texture_get_width(tex), th = (float)gs_texture_get_height(tex);
	const float ow = (float)p->w.load(), oh = (float)p->h.load();
	if (tw < 2 || th < 2)
		return;
	double zoom = p->zoom_m / 1000.0;
	double zmax = (double)oh * tw / ((double)ow * th);
	if (zoom > zmax)
		zoom = zmax;
	float crop_w = (float)(tw / zoom);
	float dst_h = ow * th / crop_w;
	if (dst_h > oh)
		dst_h = oh;
	float crop_x = (tw - crop_w) * (p->pos_x_m / 1000.0f);
	float dst_y = (oh - dst_h) * (p->pos_y_m / 1000.0f);

	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);
	gs_eparam_t *image = gs_effect_get_param_by_name(effect, "image");
	gs_eparam_t *mult = gs_effect_get_param_by_name(effect, "multiplier");
	const bool srgb = gs_framebuffer_srgb_enabled();
	gs_enable_framebuffer_srgb(true);
	gs_effect_set_texture_srgb(image, tex);
	if (mult)
		gs_effect_set_float(mult, 1.0f);
	gs_blend_state_push();
	gs_blend_function(GS_BLEND_ONE, GS_BLEND_INVSRCALPHA);
	gs_matrix_push();
	gs_matrix_translate3f(0, dst_y, 0);
	gs_matrix_scale3f(ow / crop_w, dst_h / th, 1.0f);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite_subregion(tex, 0, (uint32_t)std::lround(crop_x), 0, (uint32_t)std::lround(crop_w),
					 (uint32_t)th);
	gs_matrix_pop();
	gs_blend_state_pop();
	gs_enable_framebuffer_srgb(srgb);
}

void *draw_create(obs_data_t *, obs_source_t *)
{
	return g_pic;
}
void draw_destroy(void *) {}

void draw_render(void *data, gs_effect_t *)
{
	Picture *p = (Picture *)data;
	if (!p)
		return;
	if (p->use_scene) {
		std::lock_guard<std::mutex> lk(p->mx);
		if (p->scene) {
			obs_video_info ovi;
			if (obs_get_video_info(&ovi)) {
				SceneMatrix m = scene_matrix((int)ovi.base_width, (int)ovi.base_height, p->w, p->h);
				gs_matrix_push();
				gs_matrix_scale3f(m.scale, m.scale, 1.0f);
				gs_matrix_translate3f(-m.origin_x, -m.origin_y, 0.0f);
				obs_source_video_render(p->scene);
				gs_matrix_pop();
			}
			return;
		}
	}
	draw_program(p);
}

// ---------------------------------------------------------------- properties

const char *hint_for(DestType t)
{
	switch (t) {
	case DestType::YouTube:
		return "In YouTube's Live Control Room set this stream to \"Encoder\" with its own (second) key BEFORE you start. It cannot be added later.";
	case DestType::Instagram:
		return "End the live in Live Producer first, then stop this destination, or the last picture stays frozen. If Instagram refuses the picture, choose 720x1280 and stop and start again (the size is read at the start).";
	default:
		return "OBS writes the server address to its log: never put the key into the server field.";
	}
}

std::string status_line()
{
	std::string s = session_status_text();
	if (g_pic && g_pic->save_failed)
		s = "THE SETTINGS CANNOT BE SAVED (is the disk full?). Without room they are lost when the profile changes "
		    "or OBS closes. Make room, change any setting, then press \"Refresh the state\": this text goes when they are "
		    "saved.\n" +
		    s;
	return s;
}

// Sets what the buttons and the type lists change in the window, without a new properties object.
void show_texts(obs_properties_t *props)
{
	auto set = [&](const char *name, const std::string &text) {
		obs_property_t *p = obs_properties_get(props, name);
		if (p)
			obs_property_set_description(p, text.c_str());
	};
	set("status", status_line());
	set("stills_state", session_stills_text());
	for (int i = 0; i < kMaxDestinations; i++)
		set(key_of(i, "state").c_str(), session_dest_text(i));
}

void show_type(obs_properties_t *props, int i, obs_data_t *settings)
{
	const DestType t = parse_dest_type(obs_data_get_string(settings, key_of(i, "type").c_str()));
	obs_property_t *server = obs_properties_get(props, key_of(i, "server").c_str());
	obs_property_t *key = obs_properties_get(props, key_of(i, "key").c_str());
	obs_property_t *hint = obs_properties_get(props, key_of(i, "hint").c_str());
	if (server)
		obs_property_set_visible(server, t != DestType::YouTube);
	if (key)
		obs_property_set_description(key, t == DestType::Instagram
							  ? "Stream key (new for each live: copy it from Live Producer)"
							  : "Stream key");
	if (hint)
		obs_property_set_description(hint, hint_for(t));
}

bool on_type(void *priv, obs_properties_t *props, obs_property_t *, obs_data_t *settings)
{
	show_type(props, (int)(intptr_t)priv, settings);
	return true;
}

bool on_start(obs_properties_t *props, obs_property_t *, void *)
{
	session_start();
	show_texts(props);
	return true;
}
bool on_stop(obs_properties_t *props, obs_property_t *, void *)
{
	session_stop();
	show_texts(props);
	return true;
}
bool on_refresh(obs_properties_t *props, obs_property_t *, void *)
{
	show_texts(props);
	return true;
}

void add_list(obs_properties_t *props, const char *key, const char *text,
	      std::initializer_list<std::pair<const char *, const char *>> items)
{
	obs_property_t *l = obs_properties_add_list(props, key, text, OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	for (auto &it : items)
		obs_property_list_add_string(l, it.first, it.second);
}

// Puts "" into one of the still paths. OBS draws a path as a read-only field with only a Browse button, so a
// chosen still could never be taken away again. The change goes through the source, like any other.
bool on_clear_still(obs_properties_t *props, obs_property_t *, void *priv)
{
	Picture *p = (Picture *)obs_properties_get_param(props);
	if (!p || !p->source)
		return false;
	obs_data_t *patch = obs_data_create();
	obs_data_set_string(patch, (const char *)priv, "");
	obs_source_update(p->source, patch);
	obs_data_release(patch);
	return true;
}

obs_properties_t *pic_properties(void *data)
{
	Picture *self = (Picture *)data;
	obs_properties_t *props = obs_properties_create();
	obs_properties_set_param(props, self, nullptr);
	obs_data_t *cur = self ? obs_source_get_settings(self->source) : nullptr;

	obs_properties_add_text(props, "status", status_line().c_str(), OBS_TEXT_INFO);
	obs_properties_add_text(props, "note",
				"Close this window with OK (Cancel puts the old values back). Do not press Ctrl+Z in OBS after "
				"changing these settings while live.",
				OBS_TEXT_INFO);
	obs_properties_add_button2(props, "start", "Start (or apply changes while live)", on_start, nullptr);
	obs_properties_add_button2(props, "stop", "Stop", on_stop, nullptr);
	obs_properties_add_button2(props, "refresh", "Refresh the state", on_refresh, nullptr);
	obs_properties_add_bool(props, "follow_obs", "Start and stop with OBS's stream");

	for (int i = 0; i < kMaxDestinations; i++) {
		obs_properties_t *g = obs_properties_create();
		std::string title = "Destination " + std::to_string(i + 1);
		obs_properties_add_text(g, key_of(i, "name").c_str(), "Name", OBS_TEXT_DEFAULT);
		obs_property_t *t = obs_properties_add_list(g, key_of(i, "type").c_str(), "Type", OBS_COMBO_TYPE_LIST,
							   OBS_COMBO_FORMAT_STRING);
		obs_property_list_add_string(t, "YouTube", "youtube");
		obs_property_list_add_string(t, "Instagram", "instagram");
		obs_property_list_add_string(t, "Other", "other");
		obs_property_set_modified_callback2(t, on_type, (void *)(intptr_t)i);
		add_list(g, key_of(i, "picture").c_str(), "Picture",
			 {{"Vertical", "vertical"}, {"Normal (the encoders of OBS's stream)", "normal"}});
		obs_properties_add_text(g, key_of(i, "server").c_str(), "Server (rtmp:// or rtmps://)", OBS_TEXT_DEFAULT);
		obs_properties_add_text(g, key_of(i, "key").c_str(), "Stream key", OBS_TEXT_PASSWORD);
		obs_properties_add_text(g, key_of(i, "hint").c_str(), "", OBS_TEXT_INFO);
		obs_properties_add_text(g, key_of(i, "state").c_str(), session_dest_text(i).c_str(), OBS_TEXT_INFO);
		obs_properties_add_group(props, key_of(i, "enabled").c_str(), title.c_str(), OBS_GROUP_CHECKABLE, g);
		if (cur)
			show_type(props, i, cur);
	}
	if (cur)
		obs_data_release(cur);

	obs_properties_add_text(props, "stills_state", session_stills_text().c_str(), OBS_TEXT_INFO);
	static const char *kPictures = "Pictures (*.png *.jpg *.jpeg *.bmp *.webp);;All files (*.*)";
	obs_properties_add_path(props, "still_full", "Still for the whole picture (the program covers its centre)",
				OBS_PATH_FILE, kPictures, nullptr);
	obs_properties_add_button2(props, "still_full_clear", "Remove the still for the whole picture", on_clear_still,
				   (void *)"still_full");
	obs_properties_add_path(props, "still_top", "Still above the program (not used when there is a whole picture)",
				OBS_PATH_FILE, kPictures, nullptr);
	obs_properties_add_button2(props, "still_top_clear", "Remove the still above", on_clear_still, (void *)"still_top");
	obs_properties_add_path(props, "still_bottom", "Still below the program (not used when there is a whole picture)",
				OBS_PATH_FILE, kPictures, nullptr);
	obs_properties_add_button2(props, "still_bottom_clear", "Remove the still below", on_clear_still,
				   (void *)"still_bottom");

	add_list(props, "size", "Size (read at the start: to change it, stop and start again)",
		 {{"1080 x 1920", "1080x1920"}, {"720 x 1280 (weaker PC)", "720x1280"}});
	add_list(props, "fps", "Frame rate (read at the start)", {{"30", "30"}, {"60", "60"}});
	obs_properties_add_int(props, "bitrate", "Bitrate in kbps, read at the start (0 = 6000 for 1080x1920, 3500 for 720x1280)",
			       0, 50000, 100);

	obs_properties_add_float_slider(props, "zoom", "Zoom % (100 = the whole program, more cuts its sides)", 100,
					320, 1);
	obs_properties_add_float_slider(props, "pos_x", "Part of the program that stays (zoom above 100 only)", 0, 100,
					1);
	obs_properties_add_float_slider(props, "pos_y", "Position of the picture, top to bottom", 0, 100, 1);

	obs_properties_t *adv = obs_properties_create();
	add_list(adv, "encoder", "Encoder",
#ifdef __APPLE__
		 // OBS for macOS has none of the other three. Apple's own encoder is not used yet: nobody has tried it here.
		 {{"Automatic (x264)", "auto"}, {"Software (x264)", "x264"}});
#else
		 {{"Automatic (a hardware encoder when there is one)", "auto"},
		  {"Software (x264)", "x264"},
		  {"NVIDIA NVENC (only with [V] scenes)", "nvenc"},
		  {"AMD AMF", "amf"},
		  {"Intel Quick Sync", "qsv"}});
#endif
	add_list(adv, "preset", "x264 preset", {{"superfast", "superfast"}, {"ultrafast", "ultrafast"}, {"veryfast", "veryfast"}});
	obs_properties_add_int(adv, "threads", "x264 threads (1: it runs below normal priority; more threads run at normal priority)", 1, 8, 1);
	obs_properties_add_bool(adv, "use_vscenes",
				"Use scenes ending in [V] (a second full drawing every frame; no stills there; off by default)");
	obs_properties_add_group(props, "advanced", "Encoder and [V] scenes", OBS_GROUP_NORMAL, adv);
	return props;
}

} // namespace

// ------------------------------------------------------------------ public

void register_picture_source()
{
	obs_source_info info = {};
	info.id = kPictureId;
	info.type = OBS_SOURCE_TYPE_INPUT;
	info.output_flags = OBS_SOURCE_CAP_DISABLED; // private helpers: not for the Add Source list
	info.get_name = pic_name;
	info.create = pic_create;
	info.destroy = pic_destroy;
	info.update = pic_update;
	info.get_defaults = pic_defaults;
	info.get_properties = pic_properties;
	obs_register_source(&info);

	obs_source_info d = {};
	d.id = "ntj_vertical_draw";
	d.type = OBS_SOURCE_TYPE_INPUT;
	d.output_flags = OBS_SOURCE_VIDEO | OBS_SOURCE_CUSTOM_DRAW | OBS_SOURCE_CAP_DISABLED;
	d.get_name = draw_name;
	d.create = draw_create;
	d.destroy = draw_destroy;
	d.get_width = pic_width;
	d.get_height = pic_height;
	d.video_render = draw_render;
	obs_register_source(&d);
}

// g_get_mx is held. Makes the one private source from the file of the current profile and makes it the current one.
static obs_source_t *make_picture()
{
	obs_data_t *settings = nullptr;
	const std::string path = settings_path();
	if (!path.empty())
		settings = obs_data_create_from_json_file_safe(path.c_str(), "bak");
	if (!settings)
		settings = obs_data_create();
	g_creating = true;
	obs_source_t *src = obs_source_create_private(kPictureId, "ntj vertical", settings);
	g_creating = false;
	obs_data_release(settings);
	if (!src || !g_pic)
		return nullptr;
	obs_data_t *now = obs_source_get_settings(src);
	apply_view(g_pic, now);
	const char *json = obs_data_get_json(now);
	g_pic->saved = json ? json : "";
	g_pic->path = path;
	const Config c = read_config(now);
	store_config(c);
	check_stills(g_pic, c);
	obs_data_release(now);
	g_pic->loading = false;
	return src;
}

obs_source_t *picture_get()
{
	std::lock_guard<std::mutex> get(g_get_mx);
	if (g_pic)
		return g_pic->source;
	return make_picture();
}

obs_source_t *picture_draw_source()
{
	if (!picture_get())
		return nullptr;
	if (!g_pic->draw)
		g_pic->draw = obs_source_create_private("ntj_vertical_draw", "ntj vertical picture", nullptr);
	return g_pic->draw;
}

static void set_scene(Picture *p, obs_source_t *scene);

void picture_destroy()
{
	{
		std::lock_guard<std::mutex> lk(g_dead_mx);
		for (Picture *d : g_dead)
			delete d;
		g_dead.clear();
	}
	if (!g_pic)
		return;
	save_last_time(g_pic);
	set_scene(g_pic, nullptr);
	obs_source_t *draw = g_pic->draw;
	g_pic->draw = nullptr;
	if (draw)
		obs_source_release(draw);
	obs_source_release(g_pic->source);
}

Config picture_config()
{
	if (!picture_get())
		return Config();
	std::lock_guard<std::mutex> lk(g_cfg_mx);
	return g_cfg;
}

std::string picture_stills_check()
{
	std::lock_guard<std::mutex> lk(g_check_mx);
	return g_still_check;
}

bool picture_try_labels(DestLabel (&labels)[kMaxDestinations], std::vector<std::string> &secrets)
{
	std::unique_lock<std::mutex> lk(g_cfg_mx, std::try_to_lock);
	if (!lk.owns_lock())
		return false;
	for (int i = 0; i < kMaxDestinations; i++) {
		const DestConfig &d = g_cfg.dests[i];
		labels[i].enabled = d.enabled;
		labels[i].vertical = d.vertical;
		labels[i].type = d.type;
		labels[i].name = d.name;
		add_secrets(secrets, d.server, d.key);
	}
	return true;
}

bool picture_try_stills_check(std::string &text)
{
	std::unique_lock<std::mutex> lk(g_check_mx, std::try_to_lock);
	if (!lk.owns_lock())
		return false;
	text = g_still_check;
	return true;
}

bool picture_save_failed()
{
	return g_pic && g_pic->save_failed;
}

void picture_refresh_stills_check()
{
	if (!g_pic)
		return;
	g_pic->stills_checked.clear();
	check_stills(g_pic, picture_config());
}

// OBS fires this before it copies the folder of a profile (rename, duplicate): what is not saved would be missing in the copy.
void picture_save_again()
{
	if (g_pic)
		save_again(g_pic);
}

// Whether the profile that OBS uses now has settings of the plugin. A profile that OBS has just made has none.
bool picture_profile_has_file()
{
	const std::string path = settings_path();
	return !path.empty() && (os_file_exists(path.c_str()) || os_file_exists((path + ".bak").c_str()));
}

// The profile has just changed. The values of the new profile go into a NEW source. A window that is still
// open keeps the old source, which only ever saves to the old profile's file (so its Cancel cannot write the old
// destinations and keys into the new profile), and which no longer tells the session anything.
void picture_reload()
{
	if (!g_pic)
		return; // nothing was made yet: the first use loads the new profile
	Picture *old = g_pic;
	save_last_time(old);
	old->stale = true;
	set_scene(old, nullptr);
	obs_source_t *draw = old->draw;
	old->draw = nullptr;
	if (draw)
		obs_source_release(draw);
	obs_source_t *src = old->source;
	std::lock_guard<std::mutex> get(g_get_mx);
	// the new one replaces g_pic in pic_create, so other threads never see it empty
	if (!make_picture()) {
		old->stale = false;
		return;
	}
	obs_source_release(src); // gone now unless a window holds it
}

std::vector<std::string> frontend_scene_names()
{
	std::vector<std::string> names;
	char **list = obs_frontend_get_scene_names();
	if (!list)
		return names;
	for (char **it = list; *it; it++)
		names.push_back(*it);
	bfree(list);
	return names;
}

std::string frontend_current_scene_name()
{
	obs_source_t *cur = obs_frontend_get_current_scene();
	if (!cur)
		return "";
	std::string name = obs_source_get_name(cur);
	obs_source_release(cur);
	return name;
}

bool picture_has_vscenes()
{
	if (!picture_config().use_vscenes)
		return false;
	return any_vscene(frontend_scene_names());
}

// libobs calls that take its own locks are never made while p->mx is held: the graphics thread holds
// libobs's locks while it draws and then wants p->mx.
//
// A [V] scene is kept active (its sources run, its sound is monitored) while it is drawn on the canvas. That is one
// obs_source_inc_active on the scene itself, matched by one obs_source_dec_active before we let go of it. It does
// not depend on what the drawing source's reference count is at that moment.
static void activate_scene(Picture *p, obs_source_t *scene)
{
	{
		std::lock_guard<std::mutex> lk(p->mx);
		if (p->scene != scene || p->scene_active)
			return;
		p->scene_active = true;
	}
	obs_source_inc_active(scene);
}

static void deactivate_scene(Picture *p, obs_source_t *scene)
{
	{
		std::lock_guard<std::mutex> lk(p->mx);
		if (p->scene != scene || !p->scene_active)
			return;
		p->scene_active = false;
	}
	obs_source_dec_active(scene);
}

static void set_scene(Picture *p, obs_source_t *scene)
{
	obs_source_t *old;
	bool old_active;
	PicMode mode;
	obs_source_t *hold = nullptr; // keeps the scene alive while it is activated, whatever another thread does
	{
		std::lock_guard<std::mutex> lk(p->mx);
		if (p->scene == scene) {
			if (scene)
				obs_source_release(scene); // we already hold one
			return;
		}
		old = p->scene;
		old_active = p->scene_active;
		mode = p->mode;
		p->scene = scene;
		p->scene_active = false;
		if (scene && mode == PicMode::Canvas)
			hold = obs_source_get_ref(scene);
	}
	if (old && old_active)
		obs_source_dec_active(old);
	if (old)
		obs_source_release(old);
	if (hold) {
		activate_scene(p, hold);
		obs_source_release(hold);
	}
}

void picture_refresh_vscene()
{
	if (!g_pic)
		return;
	obs_source_t *found = nullptr;
	std::string want = find_vscene(frontend_current_scene_name(), frontend_scene_names());
	if (!want.empty()) {
		found = obs_get_source_by_name(want.c_str());
		if (found && !obs_source_is_scene(found)) {
			obs_source_release(found);
			found = nullptr;
		}
	}
	set_scene(g_pic, found);
}

void picture_release_vscene()
{
	if (!g_pic)
		return;
	set_scene(g_pic, nullptr);
}

void picture_set_mode(PicMode mode)
{
	if (!g_pic)
		return;
	if (mode == PicMode::Canvas)
		picture_draw_source();
	obs_source_t *scene = nullptr;
	{
		std::lock_guard<std::mutex> lk(g_pic->mx);
		g_pic->mode = mode;
		g_pic->use_scene = mode != PicMode::Compose;
		if (g_pic->scene)
			scene = obs_source_get_ref(g_pic->scene);
	}
	if (!scene)
		return;
	if (mode == PicMode::Canvas)
		activate_scene(g_pic, scene);
	else
		deactivate_scene(g_pic, scene);
	obs_source_release(scene);
}

void picture_open_settings()
{
	obs_source_t *src = picture_get();
	if (!src)
		return;
	picture_refresh_vscene();
	picture_refresh_stills_check();
	obs_frontend_open_source_properties(src);
}

} // namespace ntjv

#ifndef _WIN32
// Only for the tests: holds (on) or lets go of a lock of the settings, to show that the side panel does not wait for it.
extern "C" __attribute__((visibility("default"))) void ntj_vertical_test_lock_settings(int which, int on)
{
	std::mutex &mx = which == 0 ? ntjv::g_cfg_mx : ntjv::g_check_mx;
	if (on)
		mx.lock();
	else
		mx.unlock();
}
#endif
