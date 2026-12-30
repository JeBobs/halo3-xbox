/* See update.h. A file is brought up to date a megabyte (region) at a time by several threads, each with a connection of
its own: the console's stack has at most 64 KB under way on one, which over the internet is a fraction of the line. A
region's blocks come from the file as it is where it has them, anywhere in it, and from the server where not; every block
is checked against the signed index before it is written.
  <name>.part  being changed in place, or new. What is right in it stays: after an interruption the work goes on there
  <name>.new   written anew beside the old one, where much of it only moved
The game's folder keeps update\state.txt (each file's id, size and time) and update\<id> (its index), so that the next
update need not read the files to know them. */
#ifdef _XBOX
#include <xtl.h>
#include <winsockx.h>
#else
#define WIN32_LEAN_AND_MEAN
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "update.h"
#include "inflate.h"
extern "C" {
#include "bearssl_hash.h"
#include "bearssl_ec.h"
}

typedef unsigned char byte;
typedef unsigned long u32;

enum { BLOCK = 4096, PIECE = 65536, HASH = 12, REGION = 256, PER = PIECE / BLOCK, WORKERS = 8, FILES = 1024 };
enum { REGION_BYTES = REGION * BLOCK, WIRE_BYTES = REGION_BYTES + 4096 };
static const u32 NOWHERE = 0xFFFFFFFFUL;

update_status update;
static CRITICAL_SECTION disk, words;
static bool ready;

static char host[128], prefix[128], token[80];
static unsigned short port;
static in_addr address;
static byte public_key[65];

static void prepare() { if (!ready) InitializeCriticalSection(&disk), InitializeCriticalSection(&words), ready = true; }
static bool fail(const char *form, ...)
{
	va_list list;
	EnterCriticalSection(&words);
	if (!update.error[0])
	{
		va_start(list, form); _vsnprintf(update.error, sizeof(update.error) - 1, form, list); va_end(list);
	}
	LeaveCriticalSection(&words);
	update.stop = 1;
	return false;
}
static void say(const char *form, ...)
{
	char text[sizeof(update.line)] = ""; va_list list;
	va_start(list, form); _vsnprintf(text, sizeof(text) - 1, form, list); va_end(list);
	EnterCriticalSection(&words); memcpy(update.line, text, sizeof(text)); LeaveCriticalSection(&words);
}
static bool stopped() { return update.stop && (update.error[0] || fail("Stopped. Start the update again to go on from here.")); }

/* ---------- the settings */

static int hex_digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static int hex_bytes(const char *text, byte *out, int room)   /* bytes read, up to what is not a digit */
{
	int n = 0;
	for (; n < room && hex_digit(text[0]) >= 0 && hex_digit(text[1]) >= 0; text += 2)
		out[n++] = (byte)(hex_digit(text[0]) << 4 | hex_digit(text[1]));
	return n;
}
static bool setting(const char *text, const char *name, char *out, int room)
{
	const int length = (int)strlen(name);
	for (const char *p = text; p; p = strchr(p, '\n'), p = p ? p + 1 : 0)
		if (!strncmp(p, name, length) && p[length] == '=')
		{
			int n = (int)strcspn(p + length + 1, "\r\n \t");
			if (n >= room) return false;
			memcpy(out, p + length + 1, n); out[n] = 0;
			return true;
		}
	return false;
}
bool update_configure(const char *text)
{
	char url[256] = "", key[140] = "";
	prepare();
	address.s_addr = 0; host[0] = prefix[0] = token[0] = 0; port = 80; update.error[0] = 0;
	if (!setting(text, "server", url, sizeof(url)) || strncmp(url, "http://", 7))
		return fail("update.txt needs server=http://...");
	if (!setting(text, "key", key, sizeof(key)) || hex_bytes(key, public_key, 65) != 65 || public_key[0] != 4)
		return fail("update.txt needs key=, the publisher's public key");
	setting(text, "token", token, sizeof(token));
	int n = (int)strcspn(url + 7, ":/");
	if (n < 1 || n >= (int)sizeof(host)) return fail("update.txt: the server's name does not read");
	memcpy(host, url + 7, n); host[n] = 0;
	const char *rest = url + 7 + n;
	if (*rest == ':') port = (unsigned short)atoi(rest + 1), rest += 1 + strcspn(rest + 1, "/");
	strncpy(prefix, rest, sizeof(prefix) - 1);
	for (n = (int)strlen(prefix); n && prefix[n - 1] == '/';) prefix[--n] = 0;
	return true;
}
const char *update_server() { return host; }

/* ---------- the network */

struct connection { SOCKET s; int have, at; char buffer[8192]; };

static bool find_host()
{
	if (address.s_addr) return true;
	unsigned long numbers = inet_addr(host);
	if (numbers != INADDR_NONE) { address.s_addr = numbers; return true; }
#ifdef _XBOX
	XNDNS *dns = NULL;
	if (XNetDnsLookup(host, NULL, &dns) || !dns) return false;
	for (int i = 0; i < 200 && dns->iStatus == WSAEINPROGRESS; i++) Sleep(50);
	if (!dns->iStatus && dns->cina) address = dns->aina[0];
	XNetDnsRelease(dns);
#else
	addrinfo want = {}, *got = NULL; want.ai_family = AF_INET;
	if (getaddrinfo(host, NULL, &want, &got) || !got) return false;
	address = ((sockaddr_in *)got->ai_addr)->sin_addr; freeaddrinfo(got);
#endif
	return address.s_addr != 0;
}
static void hang_up(connection *c) { if (c->s != INVALID_SOCKET) closesocket(c->s); c->s = INVALID_SOCKET; c->have = c->at = 0; }
static bool dial(connection *c)
{
	sockaddr_in to; int wait = 30000, one = 1;
	hang_up(c);
	if (!find_host() || (c->s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) == INVALID_SOCKET) return false;
	setsockopt(c->s, SOL_SOCKET, SO_RCVTIMEO, (char *)&wait, sizeof(wait));
	setsockopt(c->s, SOL_SOCKET, SO_SNDTIMEO, (char *)&wait, sizeof(wait));
	setsockopt(c->s, IPPROTO_TCP, TCP_NODELAY, (char *)&one, sizeof(one));
	memset(&to, 0, sizeof(to)); to.sin_family = AF_INET; to.sin_port = htons(port); to.sin_addr = address;
	return !connect(c->s, (sockaddr *)&to, sizeof(to));
}
static bool send_all(connection *c, const char *data, int size)
{
	for (int n; size > 0; data += n, size -= n)
		if ((n = send(c->s, data, size, 0)) <= 0) return false;
	return true;
}
static int take(connection *c, char *out, int size)   /* up to size bytes */
{
	if (c->at == c->have)
	{
		if (size >= (int)sizeof(c->buffer)) return recv(c->s, out, size, 0);
		c->at = 0; c->have = recv(c->s, c->buffer, sizeof(c->buffer), 0);
		if (c->have <= 0) { c->have = 0; return -1; }
	}
	if (size > c->have - c->at) size = c->have - c->at;
	memcpy(out, c->buffer + c->at, size); c->at += size;
	return size;
}
static const char *header(const char *head, const char *name)
{
	const int length = (int)strlen(name);
	for (const char *p = strstr(head, "\r\n"); p; p = strstr(p + 2, "\r\n"))
		if (!_strnicmp(p + 2, name, length) && p[2 + length] == ':')
			return p + 3 + length + strspn(p + 3 + length, " ");
	return NULL;
}
/* one question and its answer; its status, or 0 if the line broke. size: the room, then the answer's bytes */
static int ask(connection *c, const char *path, const char *post, int post_size, byte *out, int *size)
{
	char head[2048]; int n = 0, status, length;
	if (c->s == INVALID_SOCKET && !dial(c)) return 0;
	n = _snprintf(head, sizeof(head) - 1, "%s %s%s HTTP/1.1\r\nHost: %s:%u\r\nUser-Agent: halo3-updater/" UPDATE_VERSION
		"\r\nAccept-Encoding: identity\r\n%s%s%s", post ? "POST" : "GET", prefix, path, host, port, token[0] ? "X-Halo3-Token: " : "", token, token[0] ? "\r\n" : "");
	if (n < 0 || n > (int)sizeof(head) - 80) return 0;
	n += post ? sprintf(head + n, "Content-Type: text/plain\r\nContent-Length: %d\r\n\r\n", post_size) : sprintf(head + n, "\r\n");
	if (!send_all(c, head, n) || (post && !send_all(c, post, post_size))) return 0;
	for (n = 0; n < 4 || memcmp(head + n - 4, "\r\n\r\n", 4); n++)
		if (n >= (int)sizeof(head) - 1 || take(c, head + n, 1) != 1) return 0;
	head[n] = 0;
	const char *field = header(head, "Content-Length");
	if (strncmp(head, "HTTP/1.", 7) || !(status = atoi(head + 9))) return 0;
	if (status != 200) { hang_up(c); return status; }
	if (!field || (length = atoi(field)) < 0 || length > *size) { hang_up(c); return -1; }
	for (int at = 0, got, seen = 0; at < length; at += got)
	{
		if (update.stop || (got = take(c, (char *)out + at, length - at)) <= 0) return 0;
		if ((at + got) >> 10 > seen) InterlockedExchangeAdd(&update.wire_kb, ((at + got) >> 10) - seen), seen = (at + got) >> 10;
	}
	*size = length;
	field = header(head, "Connection");
	if (field && !_strnicmp(field, "close", 5)) hang_up(c);
	return status;
}
/* the same, asked again when the line breaks; a kept connection the server has closed meanwhile is the usual case */
static bool fetch(connection *c, const char *path, const char *post, int post_size, byte *out, int *size)
{
	const int room = *size;
	for (int attempt = 0; attempt < 7; attempt++)
	{
		if (attempt > 1) for (int i = 0; i < (1 << attempt) && !update.stop; i++) Sleep(125);
		if (stopped()) return false;
		*size = room;
		const int status = ask(c, path, post, post_size, out, size);
		if (status == 200) return true;
		hang_up(c);
		if (status == 403) return fail("The server wants a token (token= in update.txt).");
		if (status == 404) return !strncmp(path, "/m/", 3) ? fail("There is no build for a %.8s MB console on the server yet.", path + 3) : fail("The server does not have %.60s.", path);
		if (status == 429) return fail("Too many logs in an hour. Try again later.");
		if (status >= 300 && status < 400) return fail("The server wants HTTPS; the updater needs a plain http address.");
		if (status == -1) return fail("The server's answer to %.40s is not one of ours.", path);
	}
	return fail(address.s_addr ? "The connection to %.60s failed. Try again to go on from here." : "%.60s was not found. Is the console online?", host);
}

/* ---------- hashes */

static void hash_block(const byte *data, u32 size, byte *out)
{
	br_sha1_context c; byte whole[20];
	br_sha1_init(&c); br_sha1_update(&c, data, size); br_sha1_out(&c, whole);
	memcpy(out, whole, HASH);
}
static bool is_id(const byte *data, u32 size, const char *id)
{
	br_sha1_context c; byte whole[20], want[20];
	br_sha1_init(&c); br_sha1_update(&c, data, size); br_sha1_out(&c, whole);
	return hex_bytes(id, want, 20) == 20 && !memcmp(whole, want, 20);
}
static bool is_signed(const char *text, u32 size, const char *signature)
{
	byte hash[32], bytes[80]; br_sha256_context c; br_ec_public_key key = { BR_EC_secp256r1, public_key, 65 };
	br_sha256_init(&c); br_sha256_update(&c, text, size); br_sha256_out(&c, hash);
	const int n = hex_bytes(signature, bytes, sizeof(bytes));
	return n > 8 && br_ecdsa_i31_vrfy_asn1(&br_ec_p256_m31, hash, 32, &key, bytes, n) == 1;
}

/* ---------- what is known of the folder's files (update\state.txt) */

struct known_file { char id[41], path[128]; u32 size; FILETIME time; };
static known_file known[FILES];
static int known_count;
static char folder[200];

static void name_of(char *out, const char *path, const char *more = "") { _snprintf(out, 340, "%s\\%s%s", folder, path, more); }
static bool look(const char *name, u32 *size, FILETIME *time)
{
	WIN32_FIND_DATAA d; HANDLE h = FindFirstFileA(name, &d);
	if (h == INVALID_HANDLE_VALUE) return false;
	FindClose(h);
	if (size) *size = d.nFileSizeLow;
	if (time) *time = d.ftLastWriteTime;
	return !(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
}
static char *read_text(const char *name, u32 *size)
{
	HANDLE f = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	DWORD got = 0; const u32 n = f == INVALID_HANDLE_VALUE ? 0 : GetFileSize(f, NULL);
	char *text = f == INVALID_HANDLE_VALUE || n > (16UL << 20) ? NULL : (char *)malloc(n + 1);
	if (text && (!ReadFile(f, text, n, &got, NULL) || got != n)) free(text), text = NULL;
	if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
	if (text) text[n] = 0;
	if (size) *size = n;
	return text;
}
static bool write_whole(const char *name, const void *data, u32 size)
{
	DWORD put = 0; HANDLE f = CreateFileA(name, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (f == INVALID_HANDLE_VALUE) return false;
	bool good = WriteFile(f, data, size, &put, NULL) && put == size && FlushFileBuffers(f);
	CloseHandle(f);
	return good;
}
static void state_load()
{
	char name[340]; name_of(name, "update\\state.txt");
	char *text = read_text(name, NULL); known_count = 0;
	for (char *p = text; p && *p && known_count < FILES; p = strchr(p, '\n'), p = p ? p + 1 : p)
	{
		known_file *k = &known[known_count]; unsigned long size, low, high;
		if (sscanf(p, "%40s %lu %lx %lx %127[^\r\n]", k->id, &size, &high, &low, k->path) == 5)
			k->size = size, k->time.dwHighDateTime = high, k->time.dwLowDateTime = low, known_count++;
	}
	free(text);
}
static void state_save()
{
	char name[340], *text = (char *)malloc(FILES * 224); int n = 0;
	if (!text) return;
	for (int i = 0; i < known_count; i++)
		n += sprintf(text + n, "%s %lu %lx %lx %s\n", known[i].id, known[i].size, known[i].time.dwHighDateTime, known[i].time.dwLowDateTime, known[i].path);
	name_of(name, "update\\state.txt"); write_whole(name, text, n); free(text);
}
static void state_build(const char *build) { char name[340]; name_of(name, "update\\build.txt"); write_whole(name, build, (u32)strlen(build)); }
static known_file *find_known(const char *path) { for (int i = 0; i < known_count; i++) if (!_stricmp(known[i].path, path)) return &known[i]; return NULL; }
static void forget(const char *path) { known_file *k = find_known(path); if (k) *k = known[--known_count], state_save(); }
static void remember(const char *path, const char *id)
{
	known_file *k = find_known(path); char name[340]; name_of(name, path);
	if (!k && known_count == FILES) return;
	if (!k) k = &known[known_count++];
	strcpy(k->path, path); strcpy(k->id, id);
	if (!look(name, &k->size, &k->time)) *k = known[--known_count];
	state_save();
}

/* ---------- the plan: for each file of the build, where its blocks are */

enum { SAME, CHANGE, KEPT };
struct plan
{
	char path[128], id[41]; bool settings;
	u32 size, blocks; int state;
	byte *index;                 /* what it should be */
	u32 *from;                   /* each block's place in the file as it is, or NOWHERE; none: there is no such file */
	bool anew;                   /* written beside the old one (.new); else in place (.part) */
	u32 fetched;                 /* blocks the server sends */
};
static plan plans[FILES];
static int plan_count;

static void plans_free() { for (int i = 0; i < plan_count; i++) free(plans[i].index), free(plans[i].from); plan_count = 0; memset(plans, 0, sizeof(plans)); }

static bool good_path(char *path)     /* the signed manifest's names; the drive's rules all the same */
{
	int length = 0;
	if (!path[0] || strlen(path) >= sizeof(plans[0].path)) return false;
	for (char *p = path; ; p++)
	{
		if (*p == '/') *p = '\\';
		if (*p == '\\' || !*p)
		{
			if (!length || length > 37 || p[-1] == '.' || p[-1] == ' ') return false;
			length = 0;
			if (!*p) return true;
			continue;
		}
		if ((byte)*p < 32 || (byte)*p > 126 || strchr(":*?\"<>|", *p)) return false;
		length++;
	}
}
static bool read_manifest(connection *c, const char *build)
{
	char path[64]; int size = 128 << 10; char *text = (char *)malloc(size + 1);
	if (!text) return fail("Out of memory.");
	_snprintf(path, sizeof(path), "/m/%.16s", build);
	if (!fetch(c, path, NULL, 0, (byte *)text, &size)) { free(text); return false; }
	text[size] = 0;
	char *signature = strstr(text, "\nsignature "), first[32]; bool good = false;
	_snprintf(first, sizeof(first), "build %.16s\n", build);
	if (!signature || !is_signed(text, (u32)(signature + 1 - text), signature + 11))
		fail("The server's build is not signed by the publisher in update.txt.");
	else if (strncmp(text, "halo3-update 1\n", 15))
		fail("This build needs a newer updater.");
	else if (strncmp(text + 15, first, strlen(first)))
		fail("The server's build is for another console.");
	else good = true;
	signature ? signature[1] = 0 : 0;
	plans_free();
	for (char *p = text; good && p && *p; p = strchr(p, '\n'), p = p ? p + 1 : p)
	{
		plan *f = &plans[plan_count]; char mode; unsigned long bytes;
		if (!strncmp(p, "name ", 5)) { int n = (int)strcspn(p + 5, "\n"); if (n > 40) n = 40; memcpy(update.build, p + 5, n); update.build[n] = 0; }
		if (strncmp(p, "file ", 5)) continue;
		if (plan_count == FILES || sscanf(p, "file %40[0-9a-f] %lu %c %127[^\n]", f->id, &bytes, &mode, f->path) != 4 || strlen(f->id) != 40 || !good_path(f->path))
			good = fail("The server's list of files does not read.");
		else
			f->settings = mode == 'k', f->size = bytes, f->blocks = (u32)(((unsigned __int64)bytes + BLOCK - 1) / BLOCK), plan_count++;
	}
	free(text);
	if (good && !plan_count) good = fail("The server's build is empty.");
	return good;
}
static bool read_index(connection *c, plan *f)
{
	char name[340], path[64]; u32 bytes = f->blocks * HASH, got = 0;
	if (f->index) return true;
	_snprintf(path, sizeof(path), "update\\%s", f->id); name_of(name, path);
	f->index = (byte *)read_text(name, &got);          /* (an update that was interrupted has it already) */
	if (f->index && got == bytes && is_id(f->index, bytes, f->id)) return true;
	free(f->index);
	int size = (int)bytes;
	if (!(f->index = (byte *)malloc(bytes + 1))) return fail("Out of memory.");
	_snprintf(path, sizeof(path), "/i/%s", f->id);
	if (!fetch(c, path, NULL, 0, f->index, &size)) return false;
	if (size != (int)bytes || !is_id(f->index, bytes, f->id)) return fail("The index of %.60s is damaged on the way.", f->path);
	write_whole(name, f->index, bytes);
	return true;
}
static u32 bytes_of(const plan *f, u32 block) { return block + 1 < f->blocks || !(f->size % BLOCK) ? BLOCK : f->size % BLOCK; }

static byte *scan(const char *name, u32 size, const char *path)     /* the hashes of a file as it is */
{
	HANDLE h = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
	byte *all = (byte *)malloc((size / BLOCK + 1) * HASH), *data = (byte *)VirtualAlloc(NULL, REGION_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	bool good = h != INVALID_HANDLE_VALUE && all && data;
	for (u32 at = 0; good && at < size;)
	{
		DWORD got = 0;
		say("Checking %.50s: %lu%%", path, (u32)((unsigned __int64)at * 100 / size));
		good = !stopped() && ReadFile(h, data, REGION_BYTES, &got, NULL) && got;
		for (u32 i = 0; good && i < got; i += BLOCK)
			hash_block(data + i, got - i < BLOCK ? got - i : BLOCK, all + (at + i) / BLOCK * HASH);
		at += got;
		InterlockedExchangeAdd(&update.done_kb, got >> 10);
	}
	if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
	if (data) VirtualFree(data, 0, MEM_RELEASE);
	if (!good) { free(all); if (!stopped()) fail("%.60s does not read.", path); return NULL; }
	return all;
}
static __int64 room_on_drive()
{
	ULARGE_INTEGER mine, all, empty; char name[340]; name_of(name, "");
	return GetDiskFreeSpaceExA(name, &mine, &all, &empty) ? (__int64)mine.QuadPart : 0;
}
static void clean_name(const char *name) { SetFileAttributesA(name, FILE_ATTRIBUTE_NORMAL); DeleteFileA(name); }

static bool plan_file(connection *c, plan *f, bool every_file)
{
	char name[340], part[340], anew[340]; u32 size = 0; FILETIME time; byte *old = NULL; bool whole = true;
	name_of(name, f->path); name_of(part, f->path, ".part"); name_of(anew, f->path, ".new");
	const bool there = look(name, &size, &time);
	known_file *k = there ? find_known(f->path) : NULL;
	if (k && (k->size != size || CompareFileTime(&k->time, &time))) k = NULL;      /* (changed since by something else) */
	f->state = SAME;
	if (there && k && !strcmp(k->id, f->id) && !every_file) { InterlockedExchangeAdd(&update.done_kb, size >> 10); return true; }
	if (there) clean_name(part), clean_name(anew);
	else
	{
		/* interrupted: what was reached is in .part, or complete in .new, the old one gone just before */
		if (look(anew, NULL, NULL)) clean_name(part), MoveFileA(anew, part);
		whole = false;
		if (!look(part, &size, NULL)) size = 0;
	}
	if (k && !every_file)
	{
		char index[340], path[64]; u32 got = 0;
		_snprintf(path, sizeof(path), "update\\%s", k->id); name_of(index, path);
		old = (byte *)read_text(index, &got);
		if (old && (got != (size + BLOCK - 1) / BLOCK * HASH || !is_id(old, got, k->id))) free(old), old = NULL;
		if (old) InterlockedExchangeAdd(&update.done_kb, size >> 10);
	}
	if (!old && size && !(old = scan(whole ? name : part, size, f->path))) return false;
	const u32 count = (u32)(((unsigned __int64)size + BLOCK - 1) / BLOCK);
	if (whole && size == f->size && is_id(old, count * HASH, f->id)) { free(old); remember(f->path, f->id); return true; }
	if (there && f->settings && !k) { free(old); f->state = KEPT; return true; }
	f->state = CHANGE; f->fetched = f->blocks;
	if (!count) { free(old); return true; }        /* (new: its index is fetched when its turn comes) */
	if (!read_index(c, f)) { free(old); return false; }
	/* (the last block of the file as it is may be short, and is then no whole block of the new one: its hash says so) */
	u32 slots = 1024; while (slots < count * 2) slots *= 2;
	u32 *table = (u32 *)calloc(slots, 4);
	if (!(f->from = (u32 *)malloc(f->blocks * 4 + 4)) || !table) { free(old); free(table); return fail("Out of memory."); }
	#define SLOT(hash) ((*(const u32 *)(hash)) & (slots - 1))
	for (u32 i = 0; i < count; i++)
	{
		u32 s = SLOT(old + i * HASH);
		while (table[s] && memcmp(old + (table[s] - 1) * HASH, old + i * HASH, HASH)) s = (s + 1) & (slots - 1);
		if (!table[s]) table[s] = i + 1;
	}
	u32 moved = 0, missing = 0;
	for (u32 i = 0; i < f->blocks; i++)
	{
		const byte *want = f->index + i * HASH; const u32 next = i ? f->from[i - 1] + 1 : 0; u32 found = NOWHERE;
		if (i < count && !memcmp(old + i * HASH, want, HASH)) found = i;
		else if (i && f->from[i - 1] != NOWHERE && next < count && !memcmp(old + next * HASH, want, HASH)) found = next;
		else for (u32 s = SLOT(want); table[s]; s = (s + 1) & (slots - 1))
			if (!memcmp(old + (table[s] - 1) * HASH, want, HASH)) { found = table[s] - 1; break; }
		f->from[i] = found;
		if (found == NOWHERE) missing++; else if (found != i) moved++;
	}
	free(table); free(old);
	/* moved blocks cannot be put right in place (each may lie where another goes): written anew, if the drive has the room */
	f->anew = whole && moved > 256 && room_on_drive() > (__int64)f->size + (64 << 20);
	f->fetched = missing + (f->anew ? 0 : moved);
	return true;
}

bool update_check(const char *where, const char *build, bool every_file)
{
	connection *c = (connection *)calloc(1, sizeof(connection)); char name[340]; bool good;
	prepare();
	update.error[0] = 0; update.checked = update.files_changed = update.download_kb = update.done_kb = update.total_kb = update.wire_kb = 0;
	if (!c) return fail("Out of memory.");
	c->s = INVALID_SOCKET;
	strncpy(folder, where, sizeof(folder) - 1);
	say("Asking %.60s for the newest build", host);
	good = read_manifest(c, build);
	name_of(name, "update");
	CreateDirectoryA(folder, NULL); CreateDirectoryA(name, NULL);
	state_load();
	if (good && GetFileAttributesA(name) == 0xFFFFFFFFUL) good = fail("%.100s cannot be written to.", folder);
	update.files = plan_count;
	for (int i = 0; good && i < plan_count; i++) { u32 size = 0; name_of(name, plans[i].path); if (look(name, &size, NULL)) update.total_kb += size >> 10; }
	for (int i = 0; good && i < plan_count; i++)
	{
		say("Comparing %.60s", plans[i].path);
		good = !stopped() && plan_file(c, &plans[i], every_file);
		if (good && plans[i].state == CHANGE) update.files_changed++, update.download_kb += plans[i].fetched * (BLOCK / 1024);
	}
	hang_up(c); free(c);
	if (good && !update.files_changed) state_build(update.build);
	update.checked = good;
	return good;
}

/* ---------- the work: a file's regions, handed to the threads one after another */

static plan *job;
static HANDLE job_old, job_out;
static volatile long job_next;

struct worker { connection line; byte *data, *wire; };

static bool at(HANDLE h, u32 block) { LARGE_INTEGER p; p.QuadPart = (__int64)block * BLOCK; return SetFilePointerEx(h, p, NULL, FILE_BEGIN) != 0; }

static bool region_fetch(worker *w, u32 first, const u32 *want, int count)     /* blocks, in order, into the region's data */
{
	char path[1600]; int n = _snprintf(path, sizeof(path), "/b/%s?r=", job->id), size = WIRE_BYTES;
	for (int i = 0, j; i < count; i = j)
	{
		for (j = i + 1; j < count && want[j] == want[j - 1] + 1; j++) ;
		n += j > i + 1 ? sprintf(path + n, "%s%lu-%lu", i ? "," : "", want[i], want[j - 1]) : sprintf(path + n, "%s%lu", i ? "," : "", want[i]);
	}
	if (!fetch(&w->line, path, NULL, 0, w->wire, &size)) return false;
	const byte *p = w->wire, *end = w->wire + size;
	for (int i = 0, j; i < count; i = j)
	{
		byte *piece = w->data + REGION_BYTES; u32 bytes = 0, length;
		for (j = i; j < count && want[j] / PER == want[i] / PER; j++) bytes += bytes_of(job, want[j]);
		if (end - p < 4) return false;
		memcpy(&length, p, 4); p += 4;
		const bool plain = (length & 0x80000000UL) != 0; length &= 0x7FFFFFFFUL;
		if (length > (u32)(end - p) || (plain && length != bytes)) return false;
		const bool direct = want[j - 1] - want[i] == (u32)(j - 1 - i);
		if (direct) piece = w->data + (want[i] - first) * BLOCK;
		if (plain) memcpy(piece, p, bytes); else if (inflate_raw(p, length, piece, bytes) != bytes) return false;
		p += length;
		for (int k = i; !direct && k < j; k++) memcpy(w->data + (want[k] - first) * BLOCK, piece + (k - i) * BLOCK, BLOCK);
	}
	return p == end;
}
static bool region_do(worker *w, u32 first)
{
	const plan *f = job; const u32 count = f->blocks - first < REGION ? f->blocks - first : REGION;
	u32 lacks[REGION]; byte need[REGION], hash[HASH]; int lacking = 0, needed = 0;
	for (u32 i = 0; i < count; i++)
	{
		const u32 from = f->from ? f->from[first + i] : NOWHERE;
		need[i] = f->anew || from != first + i; needed += need[i];
		if (need[i] && (from == NOWHERE || !f->anew)) lacks[lacking++] = first + i;
	}
	if (!needed) return true;
	if (f->anew)     /* from the file as it is, as few reads as its runs allow */
	{
		EnterCriticalSection(&disk);
		for (u32 i = 0, j; i < count; i = j)
		{
			const u32 from = f->from[first + i]; DWORD got = 0;
			for (j = i + 1; from != NOWHERE && j < count && f->from[first + j] == from + (j - i); j++) ;
			if (from != NOWHERE && at(job_old, from)) ReadFile(job_old, w->data + i * BLOCK, (j - i) * BLOCK, &got, NULL);
		}
		LeaveCriticalSection(&disk);
	}
	for (int attempt = 0; lacking || !attempt; attempt++)
	{
		if (attempt == 5) return fail("%.60s keeps arriving damaged.", f->path);
		if (lacking && !region_fetch(w, first, lacks, lacking)) { if (stopped()) return false; hang_up(&w->line); continue; }
		/* what does not match is fetched (again): a block of the old file that is not what its index said, too */
		for (u32 i = lacking = 0; i < count; i++)
			if (need[i] && (hash_block(w->data + i * BLOCK, bytes_of(f, first + i), hash), memcmp(hash, f->index + (first + i) * HASH, HASH)))
				lacks[lacking++] = first + i;
	}
	bool good = true;
	EnterCriticalSection(&disk);
	for (u32 i = 0, j; good && i < count; i = j)
	{
		DWORD put = 0; u32 bytes = 0;
		for (j = i; j < count && need[j] == need[i]; j++) bytes += bytes_of(f, first + j);
		if (need[i]) good = at(job_out, first + i) && WriteFile(job_out, w->data + i * BLOCK, bytes, &put, NULL) && put == bytes;
	}
	LeaveCriticalSection(&disk);
	InterlockedExchangeAdd(&update.done_kb, needed * (BLOCK / 1024));
	return good || fail("%.60s could not be written: is the drive full?", f->path);
}
static DWORD WINAPI work(void *)
{
	worker *w = (worker *)calloc(1, sizeof(worker));
	if (w) w->line.s = INVALID_SOCKET, w->data = (byte *)VirtualAlloc(NULL, REGION_BYTES + PIECE + WIRE_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	if (!w || !w->data) fail("Out of memory.");
	else
	{
		w->wire = w->data + REGION_BYTES + PIECE;
		for (;;)
		{
			const u32 first = (u32)InterlockedExchangeAdd(&job_next, 1) * REGION;
			if (first >= job->blocks || stopped() || !region_do(w, first)) break;
		}
		hang_up(&w->line); VirtualFree(w->data, 0, MEM_RELEASE);
	}
	free(w);
	return 0;
}
static bool apply(connection *c, plan *f)
{
	char name[340], out[340]; HANDLE threads[WORKERS]; int count = 0; LARGE_INTEGER end; end.QuadPart = f->size;
	name_of(name, f->path); name_of(out, f->path, f->anew ? ".new" : ".part");
	if (!read_index(c, f)) return false;
	for (char *p = strchr(name + strlen(folder) + 1, '\\'); p; p = strchr(p + 1, '\\')) *p = 0, CreateDirectoryA(name, NULL), *p = '\\';
	forget(f->path);               /* from here on it is what its blocks say, no longer what was noted */
	if (!f->anew && look(name, NULL, NULL))
	{
		SetFileAttributesA(name, FILE_ATTRIBUTE_NORMAL); clean_name(out);
		if (!MoveFileA(name, out)) return fail("%.60s could not be changed: is it in use?", f->path);
	}
	job = f; job_next = 0;
	job_old = f->anew ? CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
	job_out = CreateFileA(out, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	bool good = job_out != INVALID_HANDLE_VALUE && (!f->anew || job_old != INVALID_HANDLE_VALUE);
	/* its full length first: the drive's table is written once, and a full drive says so now */
	if (!good || !SetFilePointerEx(job_out, end, NULL, FILE_BEGIN) || !SetEndOfFile(job_out)) good = fail("%.60s could not be written: is the drive full?", f->path);
	const u32 regions = (f->blocks + REGION - 1) / REGION;
	for (; good && count < WORKERS && (u32)count < regions; count++)
		if (!(threads[count] = CreateThread(NULL, 64 << 10, work, NULL, 0, NULL))) break;
	if (good && !count && regions) good = fail("Out of memory.");
	for (int i = 0; i < count; i++) WaitForSingleObject(threads[i], INFINITE), CloseHandle(threads[i]);
	good = good && !stopped();
	if (job_out != INVALID_HANDLE_VALUE) { if (good && !FlushFileBuffers(job_out)) good = fail("%.60s could not be written.", f->path); CloseHandle(job_out); }
	if (job_old != INVALID_HANDLE_VALUE) CloseHandle(job_old);
	if (!good) return false;
	if (f->anew) clean_name(name);
	if (!MoveFileA(out, name)) return fail("%.60s could not be renamed.", f->path);
	remember(f->path, f->id);
	free(f->index); free(f->from); f->index = NULL; f->from = NULL; f->state = SAME;
	return true;
}
bool update_run(const char *where)
{
	__int64 more = 0; char name[340]; bool good = true; static connection line; line.s = INVALID_SOCKET;
	if (!update.checked || strcmp(where, folder)) return fail("Check for updates first.");
	update.checked = 0; update.error[0] = 0; update.done_kb = update.total_kb = update.wire_kb = 0;
	for (int i = 0; i < plan_count; i++) if (plans[i].state == CHANGE)
	{
		u32 size = 0; name_of(name, plans[i].path); if (!look(name, &size, NULL)) name_of(name, plans[i].path, ".part"), look(name, &size, NULL);
		more += (__int64)plans[i].size - size;
		update.total_kb += (plans[i].anew ? plans[i].blocks : plans[i].fetched) * (BLOCK / 1024);
	}
	if (more > 0 && room_on_drive() < more + (4 << 20)) return fail("The drive needs %lu MB more room.", (u32)((more - room_on_drive()) >> 20) + 5);
	for (int i = 0, n = 0; good && i < plan_count; i++) if (plans[i].state == CHANGE)
		say("%.60s (%d of %ld)", plans[i].path, ++n, update.files_changed), good = !stopped() && apply(&line, &plans[i]);
	hang_up(&line);
	/* the indexes no file has any more */
	WIN32_FIND_DATAA d; name_of(name, "update\\*"); HANDLE h = good ? FindFirstFileA(name, &d) : INVALID_HANDLE_VALUE;
	for (bool more_files = h != INVALID_HANDLE_VALUE; more_files; more_files = FindNextFileA(h, &d) != 0)
	{
		char path[340]; int used = strlen(d.cFileName) != 40;
		for (int i = 0; i < known_count; i++) used |= !strcmp(known[i].id, d.cFileName);
		if (!used) _snprintf(path, sizeof(path), "%s\\update\\%s", folder, d.cFileName), DeleteFileA(path);
	}
	if (h != INVALID_HANDLE_VALUE) FindClose(h);
	if (good) say("Up to date: build %.40s", update.build), state_build(update.build);
	return good;
}

/* ---------- the game's log */

static int log_add(char *out, int n, const char *title, const char *name, bool settings)
{
	enum { HEAD = 96 << 10, TAIL = 900 << 10 };
	HANDLE f = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
	if (f == INVALID_HANDLE_VALUE) return n;
	const u32 size = GetFileSize(f, NULL); DWORD got = 0; FILETIME t; SYSTEMTIME s; memset(&s, 0, sizeof(s));
	if (GetFileTime(f, NULL, NULL, &t)) FileTimeToSystemTime(&t, &s);
	n += sprintf(out + n, "\n======== %s, %lu bytes, %04d-%02d-%02d %02d:%02d\n", title, size, s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute);
	const int start = n;
	if (size <= HEAD + TAIL) ReadFile(f, out + n, size, &got, NULL), n += got;
	else
	{
		ReadFile(f, out + n, HEAD, &got, NULL); n += got;
		n += sprintf(out + n, "\n======== (%lu bytes left out)\n", size - HEAD - TAIL);
		SetFilePointer(f, -(long)TAIL, NULL, FILE_END); ReadFile(f, out + n, TAIL, &got, NULL); n += got;
	}
	CloseHandle(f);
	/* a setting that names a secret goes without its value */
	for (int i = start; settings && i < n;)
	{
		int end = i, value; while (end < n && out[end] != '\n') end++;
		for (value = i; value < end && out[value] != '='; value++) ;
		for (int k = i; k + 3 <= value; k++)
			if (!_strnicmp(out + k, "KEY", 3) || !_strnicmp(out + k, "PASS", 4) || !_strnicmp(out + k, "TOKEN", 5) || !_strnicmp(out + k, "SECRET", 6))
				{ memset(out + value + 1 < out + end ? out + value + 1 : out + end, '*', end > value + 1 ? end - value - 1 : 0); break; }
		i = end + 1;
	}
	return n;
}
bool update_send_logs(const char *where, const char *about)
{
	static const char *const names[] = { "crash_dump.txt", "halo3.log", "halo3.prev.log", "halo3-xbox.txt" };
	static const char *const places[] = { "", "E:\\TDATA\\4d5307e6" };      /* (beside the game, or its T: when that was read only) */
	char name[340], title[64]; char *text = (char *)malloc(4 << 20); connection *c = (connection *)calloc(1, sizeof(connection)); int n, first, size = 64;
	prepare(); update.error[0] = update.code[0] = 0;
	if (!text || !c) { free(text); free(c); return fail("Out of memory."); }
	c->s = INVALID_SOCKET; say("Sending the game's log");
	strncpy(folder, where, sizeof(folder) - 1); state_load();
	name_of(name, "update\\build.txt"); char *build = read_text(name, NULL);
	n = first = sprintf(text, "build: %.60s\n%.400s\nfolder: %s\nfiles known to the updater:\n", build ? build : "not from the updater", about, folder);
	free(build);
	for (int i = 0; i < known_count; i++) n += sprintf(text + n, "  %.12s %s\n", known[i].id, known[i].path);
	first = n;
	for (int p = 0; p < 2; p++) for (int i = 0; i < 4 && n < (2500 << 10); i++)
	{
		_snprintf(name, sizeof(name), "%s\\%s", p ? places[p] : folder, names[i]);
		_snprintf(title, sizeof(title), "%s%s", p ? "T:\\" : "", names[i]);
		n = log_add(text, n, title, name, i == 3);
	}
	byte answer[65] = "";
	bool good = n > first ? fetch(c, "/log", text, n, answer, &size) : fail("There is no game log in %.100s.", folder);
	if (good) { answer[size] = 0; answer[strcspn((char *)answer, "\r\n")] = 0; strncpy(update.code, (char *)answer, sizeof(update.code) - 1); say("Log sent"); }
	hang_up(c); free(c); free(text);
	return good;
}
