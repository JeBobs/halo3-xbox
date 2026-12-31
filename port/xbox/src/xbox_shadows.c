/*
XBOX_SHADOWS.C

(build 110) The console's choice of stencil shadows: the STENCIL SHADOWS row of the start menu's Settings > Screen Settings
(tu/interfacelibxbox/start_menu_settings_controls.cpp's override), which the renderer follows (render/xr_shadows.h).

It is the console's, not a profile's: kept in the data folder (stencil_shadows.txt: 1 or 0, replaced atomically by
port_storage_data_write). Until somebody chooses, the disc's own setting counts (HALO3_XBOX_SHADOWS).
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx.h"
#include "../../sdk/runtime/port_abi.h"
#include "../../sdk/kernel/storage.h"

int xbox_memory_small(void);                 /* nx_kernel.c */

#define SHADOWS_FILE "stencil_shadows.txt"

/* the disc's own setting */
int port_xbox_shadows_disc(void)
{
	const char *text = port_xbox_getenv("HALO3_XBOX_SHADOWS");

	return text && (text[0] == '1' || text[0] == 's' || text[0] == 'S');
}

/* does the menu have the row? Not on a console of 64 MB: the 812 KB they take (render/xr_shadows.h) are not there in a level,
and the main menu's map does not fit any more when start-up keeps them out of the game's pool */
int port_xbox_shadows_offered(void)
{
	return !xbox_memory_small();
}

static int choice = -2;                      /* -2: not read yet; -1: nobody chose */

/* 1 or 0 as chosen in the menu; -1: not chosen */
int port_xbox_shadows_choice(void)
{
	if (choice == -2)
	{
		char text[16];
		unsigned int size = 0;

		choice = -1;
		if (port_storage_data_read(SHADOWS_FILE, text, sizeof(text) - 1, &size) == 0 && size > 0 &&
			(text[0] == '0' || text[0] == '1'))
		{
			choice = text[0] - '0';
			nx_log_quiet(choice ? "halo3-xbox: stencil shadows: on, as chosen in the menu\n" :
				"halo3-xbox: stencil shadows: off, as chosen in the menu\n");
		}
	}
	return choice;
}

void xr_shadows_chosen(void);                /* render/xr_shadows.h */

void port_xbox_shadows_choose(int on)
{
	char line[128];
	unsigned int result;

	choice = on ? 1 : 0;
	xr_shadows_chosen();
	result = port_storage_data_write(SHADOWS_FILE, on ? "1\n" : "0\n", 2);
	snprintf(line, sizeof(line), "halo3-xbox: stencil shadows: turned %s in the menu (%s, %u)\n", on ? "on" : "off",
		SHADOWS_FILE, result);
	nx_log_quiet(line);
}
