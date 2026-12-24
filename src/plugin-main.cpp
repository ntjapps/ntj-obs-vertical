#include <obs-module.h>

#include "version.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("ntj-obs-vertical", "en-US")

MODULE_EXPORT const char *obs_module_name(void)
{
	return "NTJ Vertical";
}

MODULE_EXPORT const char *obs_module_description(void)
{
	return "A light vertical canvas with streaming to several destinations.";
}

bool obs_module_load(void)
{
	blog(LOG_INFO, "[ntj-obs-vertical] version %s loaded", NTJ_PLUGIN_VERSION);
	return true;
}
