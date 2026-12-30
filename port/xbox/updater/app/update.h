/* The updater's engine: brings a folder to the build a server offers (../service/updates.py says how a build is stored),
and sends the game's log there. The same code runs on the console and, for its check, on the PC (update_test.cpp). */
#pragma once

#define UPDATE_VERSION "1"

struct update_status               /* what the screen shows: the engine writes it, anyone may read it */
{
	volatile long busy, stop;      /* stop: set it, and the work ends at the next megabyte */
	char line[96];                 /* what is going on */
	char error[192];               /* why it ended, or empty */
	char build[48];                /* the server's build: its name */
	volatile long checked;         /* the folder was compared with it: the next five hold */
	volatile long files, files_changed;
	volatile long download_kb;     /* to be fetched, before packing */
	volatile long total_kb, done_kb;
	volatile long wire_kb;         /* received so far */
	char code[16];                 /* of the log that was sent */
};
extern update_status update;

/* the settings: server=http://host[:port][/path], key=<the publisher's public key>, token=<if the server wants one> */
bool update_configure(const char *text);
const char *update_server();

/* one at a time, from a thread of its own; false: update.error says why */
bool update_check(const char *folder, const char *build, bool every_file);
bool update_run(const char *folder);
bool update_send_logs(const char *folder, const char *about);
