#include <obs-frontend-api.h>
#include <obs-module.h>

#include "dock/dock_host.hpp"
#include "doctor/doctor.hpp"
#include "doctor_section.hpp"
#include "plugin.hpp"
#include "version.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("ntj-obs-vertical", "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
	return "NTJ Vertical";
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return "A vertical picture for several destinations, at a low cost.";
}

static void on_event(enum obs_frontend_event event, void *)
{
	// first: the stop below can take seconds, and the panel reads and calls nothing any more
	if (event == OBS_FRONTEND_EVENT_EXIT)
		ntj::dock::remove();
	// the panel lists the destinations before anything else has asked for the settings
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING && ntj::dock::added())
		ntjv::picture_get();
	ntjv::session_on_event(event);
}

// The side panel calls what the settings window calls. No exception may reach it: it is built by another compiler.
static int32_t panel_read(void *, ntj_panel_state *out)
{
	try {
		return ntjv::session_panel_state(*out) ? 1 : 0;
	} catch (...) {
		return 0;
	}
}

static void panel_call(void (*what)())
{
	try {
		what();
	} catch (...) {
		blog(LOG_WARNING, "[ntj-obs-vertical] a button of the side panel failed");
	}
}

static void add_panel()
{
	ntj::dock::Spec panel;
	panel.id = "ntj-obs-vertical-panel"; // OBS stores the place of the dock under it: never change it
	panel.title = "NTJ Vertical";
	panel.read = panel_read;
	panel.start = [](void *) { panel_call(ntjv::session_start); };
	panel.stop = [](void *) { panel_call(ntjv::session_stop); };
	panel.open_settings = [](void *) { panel_call(ntjv::picture_open_settings); };
	ntj::dock::add(panel);
}

static void on_menu_settings(void *)
{
	ntjv::picture_open_settings();
}

static void on_menu_toggle(void *)
{
	ntjv::session_toggle();
}

bool obs_module_load(void)
{
	ntjv::register_picture_source();
	// The NTJ Doctor: two procedures and a private source; nothing runs while its window is closed.
	ntj::doctor::Provider doctor;
	doctor.plugin = "vertical";
	doctor.section = [] { return ntjv::doctor_section_json(); };
	ntj::doctor::register_provider(doctor);
	blog(LOG_INFO, "[ntj-obs-vertical] version %s loaded", NTJ_PLUGIN_VERSION);
	return true;
}

// The menu and the hotkey need the frontend, which is there when all modules are loaded.
MODULE_EXPORT void obs_module_post_load(void)
{
	obs_frontend_add_event_callback(on_event, nullptr);
	obs_frontend_add_tools_menu_item("NTJ Vertical settings", on_menu_settings, nullptr);
	obs_frontend_add_tools_menu_item("NTJ Vertical start / stop", on_menu_toggle, nullptr);
	ntjv::session_init();
	add_panel(); // here OBS can still give the dock the place that it had
	// last, so that the two entries above keep their places; the doctor adds "NTJ Doctor" when this copy owns it
	ntj::doctor::post_load();
}

MODULE_EXPORT void obs_module_unload(void)
{
	ntj::doctor::unload();
	obs_frontend_remove_event_callback(on_event, nullptr);
	ntjv::session_shutdown();
}
