// What the NTJ Doctor calls in the frontend of OBS and tests/fake_frontend.cpp does not answer. Part of the same
// stand-in library (see CMakeLists.txt). OBS is never recording here, and the profile has no output settings, so the
// doctor reads "Simple" mode with no bit rate.
#include <obs-frontend-api.h>

extern "C" {

bool obs_frontend_recording_active(void)
{
	return false;
}

config_t *obs_frontend_get_profile_config(void)
{
	return nullptr;
}

}
