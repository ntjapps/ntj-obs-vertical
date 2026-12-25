// A stand-in for libobs-frontend-api. The real one answers only inside OBS's window. This library has
// the same soname and the same C functions that the plugin calls; the test loads it first, and fires
// the events itself. Only what the plugin uses is here.
#include <obs-frontend-api.h>
#include <util/bmem.h>

#include <cstring>
#include <mutex>
#include <string>
#include <vector>

namespace {
std::mutex g_mx;
std::vector<std::pair<obs_frontend_event_cb, void *>> g_event_cbs;
struct MenuItem {
	std::string name;
	obs_frontend_cb cb;
	void *data;
};
std::vector<MenuItem> g_menu;
std::vector<std::pair<obs_frontend_save_cb, void *>> g_save_cbs;
std::string g_profile_path;
std::string g_current_scene;
obs_output_t *g_stream = nullptr;
bool g_stream_active = false;
obs_service_t *g_service = nullptr;
std::string g_opened_properties;
obs_source_t *g_opened_source = nullptr;
int g_opened_count = 0;
void (*g_reset_video)(void) = nullptr;

bool collect_scenes(void *param, obs_source_t *scene)
{
	((std::vector<std::string> *)param)->push_back(obs_source_get_name(scene));
	return true;
}
} // namespace

extern "C" {

// ---- what the plugin calls

void obs_frontend_add_event_callback(obs_frontend_event_cb cb, void *data)
{
	std::lock_guard<std::mutex> lk(g_mx);
	g_event_cbs.push_back({cb, data});
}
void obs_frontend_remove_event_callback(obs_frontend_event_cb cb, void *data)
{
	std::lock_guard<std::mutex> lk(g_mx);
	for (size_t i = 0; i < g_event_cbs.size(); i++) {
		if (g_event_cbs[i].first == cb && g_event_cbs[i].second == data) {
			g_event_cbs.erase(g_event_cbs.begin() + (long)i);
			return;
		}
	}
}
void obs_frontend_add_tools_menu_item(const char *name, obs_frontend_cb cb, void *data)
{
	std::lock_guard<std::mutex> lk(g_mx);
	g_menu.push_back({name, cb, data});
}
void obs_frontend_add_save_callback(obs_frontend_save_cb cb, void *data)
{
	std::lock_guard<std::mutex> lk(g_mx);
	g_save_cbs.push_back({cb, data});
}
void obs_frontend_remove_save_callback(obs_frontend_save_cb cb, void *data)
{
	std::lock_guard<std::mutex> lk(g_mx);
	for (size_t i = 0; i < g_save_cbs.size(); i++) {
		if (g_save_cbs[i].first == cb && g_save_cbs[i].second == data) {
			g_save_cbs.erase(g_save_cbs.begin() + (long)i);
			return;
		}
	}
}
char *obs_frontend_get_current_profile_path(void)
{
	std::lock_guard<std::mutex> lk(g_mx);
	return g_profile_path.empty() ? nullptr : bstrdup(g_profile_path.c_str());
}
char **obs_frontend_get_scene_names(void)
{
	std::vector<std::string> names;
	obs_enum_scenes(collect_scenes, &names);
	size_t total = sizeof(char *) * (names.size() + 1);
	for (auto &n : names)
		total += n.size() + 1;
	char **list = (char **)bmalloc(total);
	char *text = (char *)(list + names.size() + 1);
	for (size_t i = 0; i < names.size(); i++) {
		list[i] = text;
		std::memcpy(text, names[i].c_str(), names[i].size() + 1);
		text += names[i].size() + 1;
	}
	list[names.size()] = nullptr;
	return list;
}
obs_source_t *obs_frontend_get_current_scene(void)
{
	std::string name;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		name = g_current_scene;
	}
	return name.empty() ? nullptr : obs_get_source_by_name(name.c_str());
}
obs_output_t *obs_frontend_get_streaming_output(void)
{
	std::lock_guard<std::mutex> lk(g_mx);
	return g_stream ? obs_output_get_ref(g_stream) : nullptr;
}
obs_service_t *obs_frontend_get_streaming_service(void)
{
	std::lock_guard<std::mutex> lk(g_mx);
	return g_service; // like OBS's own: no reference is added
}
bool obs_frontend_streaming_active(void)
{
	std::lock_guard<std::mutex> lk(g_mx);
	return g_stream && g_stream_active;
}
void obs_frontend_open_source_properties(obs_source_t *source)
{
	std::lock_guard<std::mutex> lk(g_mx);
	g_opened_properties = obs_source_get_name(source);
	g_opened_count++;
	if (!g_opened_source)
		g_opened_source = obs_source_get_ref(source);
}

void obs_frontend_reset_video(void)
{
	void (*fn)(void);
	{
		std::lock_guard<std::mutex> lk(g_mx);
		fn = g_reset_video;
	}
	if (fn)
		fn();
}

// ---- what the test calls

// what OBS does when it applies the video settings of the profile
void fake_frontend_set_reset_video(void (*fn)(void))
{
	std::lock_guard<std::mutex> lk(g_mx);
	g_reset_video = fn;
}

void fake_frontend_fire(int event)
{
	std::vector<std::pair<obs_frontend_event_cb, void *>> cbs;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		cbs = g_event_cbs;
	}
	for (auto &c : cbs)
		c.first((obs_frontend_event)event, c.second);
}
void fake_frontend_menu(int index)
{
	MenuItem item;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		if (index < 0 || index >= (int)g_menu.size())
			return;
		item = g_menu[(size_t)index];
	}
	item.cb(item.data);
}
int fake_frontend_menu_count(void)
{
	std::lock_guard<std::mutex> lk(g_mx);
	return (int)g_menu.size();
}
const char *fake_frontend_menu_name(int index)
{
	std::lock_guard<std::mutex> lk(g_mx);
	return index >= 0 && index < (int)g_menu.size() ? g_menu[(size_t)index].name.c_str() : "";
}
void fake_frontend_save(bool saving, obs_data_t *data)
{
	std::vector<std::pair<obs_frontend_save_cb, void *>> cbs;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		cbs = g_save_cbs;
	}
	for (auto &c : cbs)
		c.first(data, saving, c.second);
}
int fake_frontend_event_callbacks(void)
{
	std::lock_guard<std::mutex> lk(g_mx);
	return (int)g_event_cbs.size();
}
void fake_frontend_set_profile_path(const char *path)
{
	std::lock_guard<std::mutex> lk(g_mx);
	g_profile_path = path ? path : "";
}
void fake_frontend_set_scene(const char *name)
{
	std::lock_guard<std::mutex> lk(g_mx);
	g_current_scene = name ? name : "";
}
// An output that carries the encoders of the stand-in for OBS's own stream.
void fake_frontend_set_stream(obs_output_t *output, bool active)
{
	obs_output_t *old;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		old = g_stream;
		g_stream = output ? obs_output_get_ref(output) : nullptr;
		g_stream_active = active;
	}
	if (old)
		obs_output_release(old);
}
// The service that OBS's settings have (the test keeps it alive).
void fake_frontend_set_service(obs_service_t *service)
{
	std::lock_guard<std::mutex> lk(g_mx);
	g_service = service;
}
int fake_frontend_opened_properties(char *name, int size)
{
	std::lock_guard<std::mutex> lk(g_mx);
	if (name)
		std::snprintf(name, (size_t)size, "%s", g_opened_properties.c_str());
	return g_opened_count;
}
void fake_frontend_release_source(void)
{
	obs_source_t *s;
	{
		std::lock_guard<std::mutex> lk(g_mx);
		s = g_opened_source;
		g_opened_source = nullptr;
	}
	if (s)
		obs_source_release(s);
}
// the source that OBS's window would show; the test keeps the reference
obs_source_t *fake_frontend_opened_source(void)
{
	std::lock_guard<std::mutex> lk(g_mx);
	return g_opened_source;
}

} // extern "C"
