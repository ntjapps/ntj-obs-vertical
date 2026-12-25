// Loads DLLs the way OBS does and checks that the plugin exports what OBS looks for. Run under Wine, in a
// folder that has the DLLs of OBS (bin/64bit) and the plugin. Exit code 10: a DLL of OBS itself did not load
// (Wine cannot run it), which says nothing about the plugin.
// With --panel first: the last DLL is the side panel; it is checked for its three functions.
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "../src/dock/ntj_panel_api.h"

int main(int argc, char **argv)
{
	HMODULE plugin = nullptr;
	const bool panel = argc > 1 && std::strcmp(argv[1], "--panel") == 0;
	for (int i = panel ? 2 : 1; i < argc; i++) {
		HMODULE h = LoadLibraryExA(argv[i], nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
		if (!h) {
			std::printf("cannot load %s: error %lu\n", argv[i], GetLastError());
			return i == argc - 1 ? 1 : 10;
		}
		std::printf("loaded %s\n", argv[i]);
		plugin = h;
	}
	if (panel) {
		auto abi = (ntj_panel_abi_fn)GetProcAddress(plugin, "ntj_panel_abi");
		auto create = (ntj_panel_create_fn)GetProcAddress(plugin, "ntj_panel_create");
		auto detach = (ntj_panel_detach_fn)GetProcAddress(plugin, "ntj_panel_detach");
		if (!abi || !create || !detach || abi() != NTJ_PANEL_ABI) {
			std::printf("the panel's functions are not there, or of another version\n");
			return 1;
		}
		if (create(nullptr)) { // without a host and without an application: refused
			std::printf("the panel made a widget out of nothing\n");
			return 1;
		}
		detach();
		std::printf("panel loaded\n");
		return 0;
	}
	for (const char *name : {"obs_module_load", "obs_module_post_load", "obs_module_unload", "obs_module_ver",
				 "obs_module_set_pointer", "obs_module_set_locale"}) {
		if (!GetProcAddress(plugin, name)) {
			std::printf("missing export %s\n", name);
			return 1;
		}
	}
	std::printf("exports found\n");
	return 0;
}
