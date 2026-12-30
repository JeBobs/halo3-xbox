/* Checks which games Theater records (src/xbox_theater.c), on the build machine:
   clang -m32 port/xbox/tests/theater_test.c -o theater_test.exe && ./theater_test.exe */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

static char file[32];
static const char *disc = "multiplayer";
/* (the console's own headers are left out) */
#define __HALO_XBOX_NX_H
#define PORT_ABI_H
#define PORT_MS_ABI
unsigned int port_storage_data_read(const char *name, void *out, unsigned int capacity, unsigned int *size)
{
	(void)name;
	if (!file[0])
		return 2;
	*size = (unsigned int)strlen(file) < capacity ? (unsigned int)strlen(file) : capacity;
	memcpy(out, file, *size);
	return 0;
}
unsigned int port_storage_data_write(const char *name, const void *data, unsigned int size)
{
	(void)name;
	memcpy(file, data, size);
	file[size] = 0;
	return 0;
}
char *port_xbox_getenv(const char *name) { (void)name; return (char *)disc; }
void nx_log_quiet(const char *text) { (void)text; }
#include "../src/xbox_theater.c"

/* 1: the campaign, 2: multiplayer and Forge */
static void expect(int campaign, int multiplayer)
{
	assert(port_xbox_theater_records(1) == campaign && port_xbox_theater_records(2) == multiplayer);
}
static void again(const char *in_file, const char *on_disc) { choice = -1; strcpy(file, in_file); disc = on_disc; }

int main(void)
{
	again("", "multiplayer"); expect(0, 1);
	port_xbox_theater_step(); expect(1, 1); assert(!strcmp(file, "all"));
	port_xbox_theater_step(); expect(0, 0); assert(!strcmp(file, "none"));
	choice = -1; expect(0, 0);                  /* read back at the next start */
	port_xbox_theater_step(); expect(0, 1);
	again("", "all"); expect(1, 1);             /* nobody chose: the disc's setting */
	again("none\r\n", "all"); expect(0, 0);     /* chosen: the file's */
	again("allow", "none"); expect(0, 0);       /* no word of the list */
	again("", NULL); expect(0, 1);
	puts("theater: ok");
	return 0;
}
