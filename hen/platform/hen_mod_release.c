/* At exit, after the mod threads stopped: unmaps the mod images and the hook arenas (kaihenUnmapJitImage).
 * Returning to the loader does not end the process; images left mapped would stay locked as code aliases. */
#include <stdint.h>
#include <stdio.h>

void hen_app_trace(const char *msg);
__attribute__((weak)) int hen_release_mod_images(int *released, uint32_t *last_rc);                /* switch_elf_memory.cpp */
__attribute__((weak)) uint32_t aleks2_hook_slots_in_use(void);                                   /* funchook_os_switch.c */
__attribute__((weak)) int aleks2_release_hook_arenas(uint32_t *released, uint32_t *last_rc);       /* funchook_os_switch.c */

void hen_release_mod_code(void)
{
	if (aleks2_hook_slots_in_use != NULL && aleks2_hook_slots_in_use() != 0) {
		char line[96];
		snprintf(line, sizeof line, "hen: exit: mod code left mapped: %u hook slot(s) still installed\n",
			(unsigned)aleks2_hook_slots_in_use());
		hen_app_trace(line);
		return;
	}
	int images = 0;
	uint32_t arenas = 0, rc = 0;
	int failures = hen_release_mod_images != NULL ? hen_release_mod_images(&images, &rc) : 0;
	if (aleks2_release_hook_arenas != NULL) {
		failures += aleks2_release_hook_arenas(&arenas, &rc);
	}
	char line[128];
	snprintf(line, sizeof line, "hen: exit: released %d mod image(s), %u hook arena(s), %d failure(s), last 0x%x\n", images,
		(unsigned)arenas, failures, (unsigned)rc);
	hen_app_trace(line);
}
