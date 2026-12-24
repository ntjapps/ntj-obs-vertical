// Loads DLLs the way OBS does and checks that the plugin exports what OBS looks for. Run under Wine, in a
// folder that has the DLLs of OBS (bin/64bit) and the plugin. Exit code 10: a DLL of OBS itself did not load
// (Wine cannot run it), which says nothing about the plugin.
#include <windows.h>

#include <cstdio>
#include <initializer_list>

int main(int argc, char **argv)
{
	HMODULE plugin = nullptr;
	for (int i = 1; i < argc; i++) {
		HMODULE h = LoadLibraryExA(argv[i], nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
		if (!h) {
			std::printf("cannot load %s: error %lu\n", argv[i], GetLastError());
			return i == argc - 1 ? 1 : 10;
		}
		std::printf("loaded %s\n", argv[i]);
		plugin = h;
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
