/* The updater: installs and updates the game in a folder of the console's drive from the publisher's service, and sends
the game's log there. update.txt beside it says where (see update.h); T:\updater.txt keeps the folder and the build.
update.txt may also have auto=<letters>, done one after the other at the start without a player: c check, u update,
e check every file, l send the log, g start the game, x leave; and folder=<path>, which goes before the kept one and the
game that is found. What happened is noted in D:\updater.log. */
#include <xtl.h>
#include <winsockx.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "update.h"
#include "launcher/LauncherUI.h"
#include "launcher/LauncherInput.h"
#include "launcher/LauncherBrowser.h"

struct kernel_string { USHORT length, room; const char *text; };
extern "C" {
__declspec(dllimport) LONG WINAPI IoCreateSymbolicLink(kernel_string *, kernel_string *);
__declspec(dllimport) LONG WINAPI IoDeleteSymbolicLink(kernel_string *);
__declspec(dllimport) void WINAPI HalReturnToFirmware(int);
}
using namespace Launcher;
using namespace Launcher::UI;
static const Render::EBitmapFont TEXT_FONT = Render::EBitmapFont::E_DEBUG, HEAD_FONT = Render::EBitmapFont::E_UI;

static IDirect3DDevice8 *device;
static char folder[200], build[4] = "64", settings[1024], about[400];
static bool big, online, good, ended;
static char job, notice[96];
static DWORD job_began;

/* ---------- the drives and leaving */

static const struct { char letter; const char *device; } drives[] = { { 'C', "\\Device\\Harddisk0\\Partition2" }, { 'E', "\\Device\\Harddisk0\\Partition1" },
	{ 'F', "\\Device\\Harddisk0\\Partition6" }, { 'G', "\\Device\\Harddisk0\\Partition7" } };

static LONG link_drive(char letter, const char *target)
{
	char name[8] = { '\\', '?', '?', '\\', letter, ':', 0 };
	kernel_string link = { 6, 7, name }, to = { (USHORT)strlen(target), (USHORT)(strlen(target) + 1), target };
	return IoCreateSymbolicLink(&link, &to);
}
static bool there(const char *path) { return GetFileAttributesA(path) != 0xFFFFFFFFUL; }
static void start_program(const char *where, const char *name)     /* only D: can be started from: it is pointed there */
{
	char target[260], file[300]; kernel_string link = { 6, 7, "\\??\\D:" };
	_snprintf(file, sizeof(file), "%s\\%s", where, name);
	for (int i = 0; i < 4; i++) if ((where[0] & ~0x20) == drives[i].letter && where[1] == ':' && there(file))
	{
		_snprintf(target, sizeof(target), "%s%s", drives[i].device, where + 2);
		_snprintf(file, sizeof(file), "D:\\%s", name);
		IoDeleteSymbolicLink(&link); link_drive('D', target);
		XLaunchNewImageA(file, NULL);
		HalReturnToFirmware(2);      /* (it did not start: the console begins anew) */
	}
	strcpy(notice, "There is no game in this folder yet.");
}
static void leave()
{
	if (there("E:\\DEVKIT\\0_NXLauncher\\default.xbe")) start_program("E:\\DEVKIT\\0_NXLauncher", "default.xbe");
	HalReturnToFirmware(2);
}

/* ---------- the folder and the build, kept */

static void keep()
{
	DWORD put; char text[260]; HANDLE f = CreateFileA("T:\\updater.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) return;
	WriteFile(f, text, _snprintf(text, sizeof(text), "%s\r\n%s\r\n", build, folder), &put, NULL); CloseHandle(f);
}
static int read_file(const char *name, char *text, int room)
{
	DWORD got = 0; HANDLE f = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (f != INVALID_HANDLE_VALUE) ReadFile(f, text, room - 1, &got, NULL), CloseHandle(f);
	text[got] = 0;
	return got;
}
static bool find_game()          /* a folder with the game in it, where games usually are */
{
	static const char *const places[] = { "", "\\Games", "\\Apps", "\\Applications" };
	for (int d = 1; d < 4; d++) for (int p = 0; p < 4; p++)
	{
		char pattern[64], path[340]; WIN32_FIND_DATAA found;
		_snprintf(pattern, sizeof(pattern), "%c:%s\\*", drives[d].letter, places[p]);
		HANDLE h = FindFirstFileA(pattern, &found);
		if (h == INVALID_HANDLE_VALUE) continue;
		do
		{
			_snprintf(path, sizeof(path), "%c:%s\\%s\\halo3.map", drives[d].letter, places[p], found.cFileName);
			if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !there(path)) continue;
			FindClose(h); path[strlen(path) - 10] = 0; strcpy(folder, path);
			return true;
		} while (FindNextFileA(h, &found));
		FindClose(h);
	}
	return false;
}
static void remember_or_find()
{
	char text[260] = "", kept_folder[200] = "", kept_build[8] = "";
	read_file("T:\\updater.txt", text, sizeof(text));
	strcpy(build, big ? "128" : "64");
	if (sscanf(text, "%7[^\r\n]%*[\r\n]%199[^\r\n]", kept_build, kept_folder) == 2 && kept_folder[1] == ':')
	{
		strcpy(folder, kept_folder);
		if (!strcmp(kept_build, "64")) strcpy(build, "64");
	}
	else if (!find_game())
	{
		/* a new one: on the drive with the most room */
		unsigned __int64 most = 0; char best = 'E';
		for (int d = 1; d < 4; d++)
		{
			char root[4] = { drives[d].letter, ':', '\\', 0 }; ULARGE_INTEGER mine, all, empty;
			if (GetDiskFreeSpaceExA(root, &mine, &all, &empty) && mine.QuadPart > most) most = mine.QuadPart, best = drives[d].letter;
		}
		_snprintf(folder, sizeof(folder), "%c:\\Games\\Halo 3", best);
	}
}

/* ---------- the work, beside the screen */

static void note()
{
	char text[400]; DWORD put; HANDLE f = CreateFileA("D:\\updater.log", GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) f = CreateFileA("T:\\updater.log", GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) return;
	SetFilePointer(f, 0, NULL, FILE_END);
	WriteFile(f, text, _snprintf(text, sizeof(text), "%c %s build %s (%s), %s: %ld of %ld files, %ld KB to fetch; %ld KB done, %ld KB received, %lu ms; %s%s%s\r\n",
		job, folder, build, update.build, good ? "good" : "FAILED", update.files_changed, update.files, update.download_kb, update.done_kb, update.wire_kb,
		GetTickCount() - job_began, good ? update.line : update.error, update.code[0] ? " code " : "", update.code), &put, NULL);
	CloseHandle(f);
}
static DWORD WINAPI do_job(void *)
{
	good = job == 'l' ? update_send_logs(folder, about) : job == 'u' ? update.checked || update_check(folder, build, false) : update_check(folder, build, job == 'e');
	if (good && job == 'u') good = update_run(folder);
	if (good && job != 'u' && job != 'l') _snprintf(update.line, sizeof(update.line), update.files_changed ? "Build %.40s is ready to install" : "Up to date: build %.40s", update.build);
	note();
	ended = true; update.busy = 0;
	return 0;
}
static void begin(char which)
{
	if (update.busy) return;
	notice[0] = 0; job = which; ended = false; update.stop = 0; update.error[0] = update.code[0] = 0; update.busy = 1; job_began = GetTickCount();
	/* (the drive is made of folders: the one above the game's may not be there yet) */
	for (char *p = strchr(folder + 3, '\\'); p; p = strchr(p + 1, '\\')) *p = 0, CreateDirectoryA(folder, NULL), *p = '\\';
	HANDLE t = CreateThread(NULL, 128 << 10, do_job, NULL, 0, NULL);
	if (t) CloseHandle(t); else update.busy = 0, strcpy(update.error, "Out of memory.");
}

/* ---------- the screen */

enum { FOLDER, BUILD, UPDATE, EVERY, LOG, PLAY, LEAVE, ROWS };
static int chosen = UPDATE;

static void size_text(char *out, long kb) { if (kb < 1024) sprintf(out, "%ld KB", kb); else if (kb < 1024 * 1024) sprintf(out, "%ld MB", kb >> 10); else sprintf(out, "%ld.%ld GB", kb >> 20, (kb >> 10) % 1024 * 10 / 1024); }

static void draw(float seconds)
{
	char text[260], size[32]; const bool busy = update.busy != 0;
	device->Clear(0, NULL, D3DCLEAR_TARGET, 0xFF05080C, 1.0f, 0);
	device->BeginScene();
	UI_Set2DState(device);
	UI_RectGradient(0, 0, gfScreenW, KF_SCREEN_H, 0xFF10212E, 0xFF0A161F, 0xFF030507, 0xFF05090D);
	if (LauncherBrowser_IsOpen()) { LauncherBrowser_Render(seconds); UI_Flush(); device->EndScene(); device->Present(NULL, NULL, NULL, NULL); return; }

	UI_Text(HEAD_FONT, KF_SAFE_L, 34, 1, "HALO 3 UPDATER", KU_COL_TEXT);
	UI_TextRight(TEXT_FONT, gfSafeR, 50, 1, online ? update_server() : "No network", online ? KU_COL_TEXT_FAINT : KU_COL_BAD);
	UI_Rect(KF_SAFE_L, 80, gfSafeW, 2, KU_COL_RULE);

	const char *label[ROWS] = { "Folder", "Version", "Check for updates", "Check every file", "Send the game's log", "Start Halo 3", "Leave" };
	char value[ROWS][220] = {};
	strcpy(value[FOLDER], folder);
	sprintf(value[BUILD], big ? "%s MB console  <>" : "%s MB console", build);
	if (update.checked && update.files_changed) size_text(size, update.download_kb), label[UPDATE] = "Update now", _snprintf(value[UPDATE], 219, "%s, up to %s", update.build, size);
	else if (update.checked) label[UPDATE] = "Up to date", _snprintf(value[UPDATE], 219, "%s", update.build);
	if (update.code[0]) sprintf(value[LOG], "sent: %s", update.code);
	for (int i = 0; i < ROWS; i++)
		UI_Row(KF_SAFE_L, 94 + i * 30.0f, gfSafeW, 28, i != chosen ? ERowState::E_REST : busy ? ERowState::E_GHOST : ERowState::E_FOCUS, UI_Accent(), label[i], value[i]);

	const float y = 94 + ROWS * 30.0f + 10;
	if (busy)
	{
		const long total = update.total_kb, done = update.done_kb; const DWORD ms = GetTickCount() - job_began;
		static long rate_from, rate; static DWORD rate_at, rate_job;
		if (rate_job != job_began) rate_job = job_began, rate_at = GetTickCount(), rate_from = 0, rate = 0;
		if (GetTickCount() - rate_at >= 1000) { const long now = update.wire_kb; rate = (now - rate_from) * 1000 / (long)(GetTickCount() - rate_at); rate_from = now; rate_at = GetTickCount(); if (rate < 0) rate = 0; }
		_snprintf(text, sizeof(text), "%s", update.line);
		UI_TextClipped(TEXT_FONT, KF_SAFE_L, y, 1, gfSafeW - 60, text, KU_COL_TEXT);
		if (total > 0)
		{
			sprintf(text, "%ld%%", done >= total ? 100L : done / (total / 100 + 1));
			UI_TextRight(TEXT_FONT, gfSafeR, y, 1, text, KU_COL_TEXT);
			UI_Bar(KF_SAFE_L, y + 24, gfSafeW, 8, done >= total ? 1.0f : (float)done / total, UI_Accent(), KU_COL_FIELD);
		}
		size_text(size, update.wire_kb);
		sprintf(text, "%s received, %ld.%ld MB/s, %lu:%02lu", size, rate >> 10, rate % 1024 * 10 / 1024, ms / 60000, ms / 1000 % 60);
		UI_Text(TEXT_FONT, KF_SAFE_L, y + 38, 1, text, KU_COL_TEXT_DIM);
	}
	else if (update.code[0])
	{
		_snprintf(text, sizeof(text), "Log sent. Tell us this code:  %s", update.code);
		UI_Text(HEAD_FONT, KF_SAFE_L, y, 1, text, UI_Accent());
	}
	else
	{
		const char *say = update.error[0] ? update.error : notice[0] ? notice : ended ? update.line : "";
		if (chosen == LOG && !update.error[0]) say = "Sends the game's last two logs and its settings to the developers. They can hold your gamertag and network addresses.";
		else if (chosen == EVERY && !update.error[0]) say = "Reads every file of the game and repairs what is damaged. This takes a few minutes.";
		UI_TextWrapped(TEXT_FONT, KF_SAFE_L, y, 1, gfSafeW, 3, 22, say, update.error[0] ? KU_COL_BAD : KU_COL_TEXT_DIM);
	}
	float x = KF_SAFE_L;
	if (!busy) x += UI_ButtonBadge(x, 420, EButtonGlyph::E_A, chosen == FOLDER ? "Change" : chosen == BUILD && !big ? "This console has 64 MB" : "Select", KU_COL_TEXT_DIM) + 16;
	if (busy) UI_ButtonBadge(x, 420, EButtonGlyph::E_B, update.stop ? "Stopping..." : "Stop", KU_COL_TEXT_DIM);
	UI_Flush();
	device->EndScene(); device->Present(NULL, NULL, NULL, NULL);
}
static void press(const LauncherInputState &in, float delta)
{
	if (LauncherBrowser_IsOpen())
	{
		char path[200];
		if (LauncherBrowser_Update(in, delta, path, sizeof(path)) == EBrowserResult::E_CHOSE)
			strcpy(folder, path), keep(), update.checked = 0, begin('c');
		return;
	}
	if (update.busy) { if (LauncherInput_Pressed(in, ELauncherButton::E_B)) update.stop = 1; return; }
	if (LauncherInput_Repeated(in, ELauncherButton::E_UP)) chosen = (chosen + ROWS - 1) % ROWS;
	if (LauncherInput_Repeated(in, ELauncherButton::E_DOWN)) chosen = (chosen + 1) % ROWS;
	const bool side = LauncherInput_Pressed(in, ELauncherButton::E_LEFT) || LauncherInput_Pressed(in, ELauncherButton::E_RIGHT);
	const bool a = LauncherInput_Pressed(in, ELauncherButton::E_A) || LauncherInput_Pressed(in, ELauncherButton::E_START);
	if (chosen == BUILD && (a || side) && big) { strcpy(build, strcmp(build, "64") ? "64" : "128"); keep(); update.checked = 0; begin('c'); return; }
	if (!a) return;
	if (chosen == FOLDER)
	{
		char above[200]; strcpy(above, folder);
		while (!there(above) && strrchr(above, '\\')) *strrchr(above, '\\') = 0;
		const LauncherBrowserConfig c = { "GAME FOLDER", "Where Halo 3 is, or where it is to be installed", above, true };
		LauncherBrowser_Open(c);
	}
	else if (chosen == UPDATE) keep(), begin(update.checked && update.files_changed ? 'u' : 'c');
	else if (chosen == EVERY) begin('e');
	else if (chosen == LOG) begin('l');
	else if (chosen == PLAY) start_program(folder, "default.xbe");
	else if (chosen == LEAVE) leave();
}

int __cdecl main()
{
	char automatic[16] = "";
	for (int i = 0; i < 4; i++) link_drive(drives[i].letter, drives[i].device);
	MEMORYSTATUS memory; GlobalMemoryStatus(&memory); big = memory.dwTotalPhys > (80UL << 20);
	read_file("D:\\update.txt", settings, sizeof(settings));
	remember_or_find();
	const char *fixed = strstr(settings, "folder="); if (fixed && fixed[7] && fixed[8] == ':') sscanf(fixed + 7, "%199[^\r\n]", folder);
	const char *a = strstr(settings, "auto="); if (a) sscanf(a + 5, "%15[a-z]", automatic);
	sprintf(about, "console: %lu MB, video %08lx, AV pack %lx, updater " UPDATE_VERSION, (memory.dwTotalPhys + (1 << 19)) >> 20, XGetVideoFlags(), XGetAVPack());

	/* 64 KB for each connection both ways, and room for them all: what a full pool loses is sent again */
	XNetStartupParams net; WSADATA wsa; memset(&net, 0, sizeof(net));
	net.cfgSizeOfStruct = sizeof(net); net.cfgFlags = XNET_STARTUP_BYPASS_SECURITY; net.cfgPrivatePoolSizeInPages = 255; net.cfgEnetReceiveQueueLength = 64;
	net.cfgIpFragMaxSimultaneous = 16; net.cfgIpFragMaxPacketDiv256 = 32; net.cfgSockMaxSockets = 64; net.cfgSockDefaultRecvBufsizeInK = 64; net.cfgSockDefaultSendBufsizeInK = 64;
	const bool network = !XNetStartup(&net) && !WSAStartup(MAKEWORD(2, 2), &wsa);

	D3DPRESENT_PARAMETERS pp; memset(&pp, 0, sizeof(pp));
	pp.BackBufferWidth = 640; pp.BackBufferHeight = 480; pp.BackBufferFormat = D3DFMT_LIN_X8R8G8B8; pp.BackBufferCount = 1; pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
	pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8; pp.FullScreen_PresentationInterval = D3DPRESENT_INTERVAL_TWO;
	if (XGetAVPack() == XC_AV_PACK_HDTV && XGetVideoFlags() & XC_VIDEO_FLAGS_HDTV_480p) pp.Flags = D3DPRESENTFLAG_PROGRESSIVE;
	IDirect3D8 *d3d = Direct3DCreate8(D3D_SDK_VERSION);
	if (!d3d || (FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, NULL, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device))
		&& (pp.Flags = 0, FAILED(d3d->CreateDevice(0, D3DDEVTYPE_HAL, NULL, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device))))) leave();
	UI_SetDisplay(640, 480); UI_Init(device); LauncherInput_Init();

	const bool configured = update_configure(settings);
	bool first = true; int step = 0; DWORD last = GetTickCount(); const DWORD start = last;
	for (;;)
	{
		const DWORD now = GetTickCount(); const float delta = (now - last > 250 ? 250 : now - last) * 0.001f; last = now;
		XNADDR address; const DWORD state = network ? XNetGetTitleXnAddr(&address) : XNET_GET_XNADDR_PENDING;
		online = state != XNET_GET_XNADDR_PENDING && !(state & XNET_GET_XNADDR_NONE) && XNetGetEthernetLinkStatus() & XNET_ETHERNET_LINK_ACTIVE;
		LauncherInputState in; memset(&in, 0, sizeof(in)); LauncherInput_Poll(&in, delta);
		if (configured && online && !update.busy && !LauncherBrowser_IsOpen())
		{
			if (automatic[step])
			{
				const char c = automatic[step++]; first = false;
				if (c == 'g') start_program(folder, "default.xbe"); else if (c == 'x') leave(); else begin(c);
			}
			else if (first) first = false, begin('c');
		}
		press(in, delta);
		draw((now - start) * 0.001f);
	}
}
