/* The engine on the PC (service/check.py uses it): update_test <folder> <update.txt> <64|128> check|run|every|log [stop after KB] */
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "update.h"
static long limit;
static DWORD WINAPI stopper(void *) { while (update.wire_kb < limit) Sleep(1); update.stop = 1; return 0; }
int main(int count, char **a)
{
	char text[1024] = ""; FILE *f; bool good = false; WSADATA w;
	WSAStartup(MAKEWORD(2, 2), &w);
	if (count < 5 || !(f = fopen(a[2], "rb"))) return 2;
	fread(text, 1, sizeof(text) - 1, f); fclose(f);
	const char mode = a[4][0]; DWORD t = GetTickCount(), u = t;
	if (update_configure(text))
	{
		if (mode == 'l') good = update_send_logs(a[1], "a test"), printf("code %s\n", update.code);
		else
		{
			good = update_check(a[1], a[3], mode == 'e'); u = GetTickCount();
			printf("checked: build %s, %ld files, %ld to change, %ld KB to fetch, %ld KB received, %lu ms\n", update.build, update.files, update.files_changed, update.download_kb, update.wire_kb, u - t);
			if (count > 5) limit = atol(a[5]), CreateThread(NULL, 0, stopper, NULL, 0, NULL);
			if (good && mode != 'c') good = update_run(a[1]), printf("done: %ld of %ld KB, %ld KB received, %lu ms\n", update.done_kb, update.total_kb, update.wire_kb, GetTickCount() - u);
		}
	}
	printf("%s: %s\n", good ? "good" : "FAILED", good ? update.line : update.error);
	return !good;
}
