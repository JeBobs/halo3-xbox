/*
XBOX_THEATER.C

Which games Theater records on this console: the THEATER row of the start menu's Settings
(tu/interfacelibxbox/start_menu_settings.cpp), followed where the engine starts a film
(simulation_film_start_recording, tu/networkinglibxbox/simulation.cpp's override). It counts from the next game on.

It is the console's, not a profile's: kept in the data folder (theater_recording.txt: a word of the list below, replaced
atomically by port_storage_data_write). Until somebody chooses, the disc's own setting counts (HALO3_XBOX_THEATER).
*/

#include <stdio.h>
#include <string.h>

#include "nx.h"
#include "../../sdk/runtime/port_abi.h"
#include "../../sdk/kernel/storage.h"

#define THEATER_FILE "theater_recording.txt"

/* in the order A steps through them; the first is the default */
static const char *const theater_words[] = { "multiplayer", "all", "none" };
enum { THEATER_MULTIPLAYER, THEATER_ALL, THEATER_NONE, THEATER_CHOICES };

static int choice = -1;                      /* -1: not read yet */

/* the word's place in the list; -1: none of them (what follows the word, the file's line end, does not count) */
static int theater_word(const char *text)
{
	int i;

	for (i = 0; text && i < THEATER_CHOICES; i++)
	{
		const size_t size = strlen(theater_words[i]);

		if (!strncmp(text, theater_words[i], size) && (unsigned char)text[size] <= ' ')
			return i;
	}
	return -1;
}

int port_xbox_theater_choice(void)
{
	if (choice < 0)
	{
		char text[32];
		unsigned int size = 0;

		if (port_storage_data_read(THEATER_FILE, text, sizeof(text) - 1, &size) == 0)
		{
			text[size < sizeof(text) ? size : sizeof(text) - 1] = 0;
			choice = theater_word(text);
		}
		if (choice < 0)
			choice = theater_word(port_xbox_getenv("HALO3_XBOX_THEATER"));
		if (choice < 0)
			choice = THEATER_MULTIPLAYER;
	}
	return choice;
}

/* A on the row: the next of the list */
void port_xbox_theater_step(void)
{
	char line[128];
	unsigned int result;

	choice = (port_xbox_theater_choice() + 1) % THEATER_CHOICES;
	result = port_storage_data_write(THEATER_FILE, theater_words[choice], (unsigned int)strlen(theater_words[choice]));
	snprintf(line, sizeof(line), "halo3-xbox: theater: records %s, chosen in the menu (%s, %u)\n", theater_words[choice],
		THEATER_FILE, result);
	nx_log_quiet(line);
}

/* is a game of that mode (e_game_mode: 1 the campaign, 2 multiplayer and Forge) recorded? */
int port_xbox_theater_records(int game_mode)
{
	const int chosen = port_xbox_theater_choice();
	const int records = chosen == THEATER_ALL || (chosen == THEATER_MULTIPLAYER && game_mode == 2);
	char line[96];

	snprintf(line, sizeof(line), "halo3-xbox: theater: this game is %srecorded (the setting: %s)\n", records ? "" : "not ",
		theater_words[chosen]);
	nx_log_quiet(line);
	return records;
}
