// System modules a native app doesn't get at start-up.
//
// The PS5 loads only an app's standard set of modules. libSceImeDialog (the
// on-screen keyboard) isn't in it: SDL's calls into it jumped to address 0.
// Looking its functions up by name doesn't work in a title either (no runtime
// loader). What works, as in the Kodi port for PS5 (PS5ImeDialog.cpp): import
// the functions normally and have the system load the module by its ID
// before the first call - ps5_load_modules(), called before SDL starts.
//
#include <stdint.h>
#include <stdio.h>

int sceSysmoduleLoadModule(uint16_t id);
int sceKernelDebugOutText(int channel, const char* text);

#define SCE_SYSMODULE_IME_DIALOG 0x0096
#define SCE_SYSMODULE_KEYBOARD 0x0106

static int load_module(uint16_t id, const char* name) {
	char line[128];
	int r = sceSysmoduleLoadModule(id);
	snprintf(line, sizeof(line), "[stremio] %s module: %s (0x%x)\n", name,
	         r == 0 ? "loaded" : "FAILED", (unsigned)r);
	sceKernelDebugOutText(0, line);
	return r == 0;
}

int ps5_load_modules(void) {
	int ime = load_module(SCE_SYSMODULE_IME_DIALOG, "on-screen keyboard");
	int keyboard = load_module(SCE_SYSMODULE_KEYBOARD, "hardware keyboard");
	return ime | (keyboard << 1);
}
