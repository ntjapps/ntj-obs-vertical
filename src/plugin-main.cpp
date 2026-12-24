#include <obs-frontend-api.h>
#include <obs-module.h>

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
	ntjv::session_on_event(event);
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
	// last, so that the two entries above keep their places; the doctor adds "NTJ Doctor" when this copy owns it
	ntj::doctor::post_load();
}

MODULE_EXPORT void obs_module_unload(void)
{
	ntj::doctor::unload();
	obs_frontend_remove_event_callback(on_event, nullptr);
	ntjv::session_shutdown();
}
