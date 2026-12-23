/*
NX_TLS.C

HTTPS for the client of the Live server on the console (live_host_tls_* of
port/sdk/online/live_host.h), over BearSSL (port/xbox/third_party/bearssl,
MIT): TLS 1.2 on the TCP socket live.c has connected, the server's
certificate chain checked against the trust anchors below and its name
against the host's, as live_linux.c does with OpenSSL and live_windows.c
with Schannel. slopboxlive.com (and the HTTPS relay ticket live.c only asks
for over TLS) is a Let's Encrypt certificate: ISRG Root X1 and X2 are built
in. HALO3_TLS_CA_FILE (or SSL_CERT_FILE) names a PEM file of other roots,
for a server of one's own, as on the PC.

The certificates' dates are checked against the console's clock. A console
whose clock was never set reads 2000 or so: then this build's date stands in
for it, and the log says to set the clock.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>
#ifdef HALO3_RXDK
#include <winsockx.h>
#define lwip_select select
#define lwip_send send
#define lwip_recv recv
#else
#include <lwip/sockets.h>
#endif

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include <bearssl.h>

#include "nx.h"
#include "../../sdk/online/live_host.h"
#include "../../sdk/online/lan_host.h"

/* ---------- trust anchors: ISRG Root X1 and X2 (TAs, TAs_NUM) */

#include "nx_tls_anchors.h"

/* LIVE UI: why a secure connection failed, for the SlopBox Live screen (nx_liveui.c) */
void xbox_live_problem(const char *text, int strength);

/* BearSSL's own (src/inner.h): ends the engine with an error, so a socket
that failed is not read again */
void br_ssl_engine_fail(br_ssl_engine_context *cc, int err);

/* ---------- the console's clock, as BearSSL counts it: days since 1 January
of year 0 and seconds into the day */

#define DAYS_TO_1601 584754UL         /* 1601-01-01, where the kernel's clock starts */
#define DAYS_TO_2025 739617UL         /* 2025-01-01: a clock before this was never set */

static unsigned long build_days(void)
{
	/* __DATE__ is "Mmm dd yyyy" */
	static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
	const char *date = __DATE__;
	unsigned long year = strtoul(date + 7, NULL, 10), month = 0, day = strtoul(date + 4, NULL, 10);
	unsigned long y, days;

	while (month < 12 && memcmp(months + 3 * month, date, 3) != 0)
		month++;
	/* days from 0000-03-01, the usual civil-from-days arithmetic */
	y = year - (month < 2);
	days = 365 * y + y / 4 - y / 100 + y / 400;
	days += (153 * ((month + 9) % 12) + 2) / 5 + day - 1;
	return days + 60; /* 0000-01-01 is 60 days before 0000-03-01 (year 0 is a leap year) */
}

static void clock_now(unsigned long *days, unsigned long *seconds, int *guessed)
{
	LARGE_INTEGER now;
	unsigned long long total;

	KeQuerySystemTime(&now);
	total = (unsigned long long)now.QuadPart / 10000000ULL;
	*days = DAYS_TO_1601 + (unsigned long)(total / 86400ULL);
	*seconds = (unsigned long)(total % 86400ULL);
	*guessed = 0;
	/* LIVE UI: a clock before this build was made is as wrong as one never set (a console whose clock battery ran
	down keeps an old date): the server's certificate is newer than such a date and fails as not yet valid */
	if (*days < DAYS_TO_2025 || *days < build_days())
	{
		*days = build_days();
		*seconds = 43200;
		*guessed = 1;
	}
}

/* ---------- more roots from HALO3_TLS_CA_FILE: PEM certificates */

#define EXTRA_ANCHOR_LIMIT 64

static br_x509_trust_anchor *anchors;
static size_t anchor_count;
static volatile long anchors_state; /* 0 not read, 1 reading, 2 ready */

struct growing
{
	unsigned char *data;
	size_t size, capacity;
};

static int grow_append(struct growing *g, const void *bytes, size_t size)
{
	if (g->size + size > g->capacity)
	{
		size_t capacity = g->capacity ? g->capacity * 2 : 1024;
		unsigned char *data;

		while (capacity < g->size + size)
			capacity *= 2;
		data = realloc(g->data, capacity);
		if (!data)
			return 0;
		g->data = data;
		g->capacity = capacity;
	}
	memcpy(g->data + g->size, bytes, size);
	g->size += size;
	return 1;
}

static void pem_append(void *context, const void *bytes, size_t size)
{
	grow_append(context, bytes, size);
}

static void dn_append(void *context, const void *bytes, size_t size)
{
	grow_append(context, bytes, size);
}

static void *copy_bytes(const void *bytes, size_t size)
{
	void *copy = malloc(size ? size : 1);

	if (copy && size)
		memcpy(copy, bytes, size);
	return copy;
}

/* a DER certificate as a trust anchor; 0 if it is not one BearSSL can use */
static int anchor_from_certificate(const unsigned char *der, size_t size, br_x509_trust_anchor *anchor)
{
	br_x509_decoder_context decoder;
	struct growing dn = { NULL, 0, 0 };
	const br_x509_pkey *key;

	br_x509_decoder_init(&decoder, dn_append, &dn);
	br_x509_decoder_push(&decoder, der, size);
	key = br_x509_decoder_get_pkey(&decoder);
	if (!key || !dn.data)
	{
		free(dn.data);
		return 0;
	}
	memset(anchor, 0, sizeof(*anchor));
	anchor->dn.data = dn.data;
	anchor->dn.len = dn.size;
	anchor->flags = br_x509_decoder_isCA(&decoder) ? BR_X509_TA_CA : 0;
	anchor->pkey.key_type = key->key_type;
	if (key->key_type == BR_KEYTYPE_RSA)
	{
		anchor->pkey.key.rsa.n = copy_bytes(key->key.rsa.n, key->key.rsa.nlen);
		anchor->pkey.key.rsa.nlen = key->key.rsa.nlen;
		anchor->pkey.key.rsa.e = copy_bytes(key->key.rsa.e, key->key.rsa.elen);
		anchor->pkey.key.rsa.elen = key->key.rsa.elen;
	}
	else if (key->key_type == BR_KEYTYPE_EC)
	{
		anchor->pkey.key.ec.curve = key->key.ec.curve;
		anchor->pkey.key.ec.q = copy_bytes(key->key.ec.q, key->key.ec.qlen);
		anchor->pkey.key.ec.qlen = key->key.ec.qlen;
	}
	else
	{
		free(dn.data);
		return 0;
	}
	return 1;
}

static size_t read_ca_file(const char *path, br_x509_trust_anchor *out, size_t capacity)
{
	char name[MAX_PATH];
	HANDLE file;
	unsigned char chunk[2048];
	DWORD got = 0;
	br_pem_decoder_context pem;
	struct growing object = { NULL, 0, 0 };
	int in_certificate = 0;
	size_t count = 0, i;

	for (i = 0; path[i] && i + 1 < sizeof(name); i++)
		name[i] = path[i] == '/' ? '\\' : path[i];
	name[i] = 0;
	file = CreateFileA(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return 0;
	br_pem_decoder_init(&pem);
	while (count < capacity && ReadFile(file, chunk, sizeof(chunk), &got, NULL) && got > 0)
	{
		size_t used = 0;

		while (used < got && count < capacity)
		{
			used += br_pem_decoder_push(&pem, chunk + used, got - used);
			switch (br_pem_decoder_event(&pem))
			{
			case BR_PEM_BEGIN_OBJ:
				in_certificate = !strcmp(br_pem_decoder_name(&pem), "CERTIFICATE") ||
					!strcmp(br_pem_decoder_name(&pem), "X509 CERTIFICATE");
				object.size = 0;
				br_pem_decoder_setdest(&pem, in_certificate ? pem_append : NULL, &object);
				break;
			case BR_PEM_END_OBJ:
				if (in_certificate && anchor_from_certificate(object.data, object.size, &out[count]))
					count++;
				in_certificate = 0;
				break;
			case BR_PEM_ERROR:
				used = got;
				break;
			}
		}
	}
	CloseHandle(file);
	free(object.data);
	return count;
}

static void anchors_load(void)
{
	const char *path;
	br_x509_trust_anchor *list;
	size_t count = 0;

	if (__atomic_load_n(&anchors_state, __ATOMIC_ACQUIRE) == 2)
		return;
	if (!__sync_bool_compare_and_swap(&anchors_state, 0, 1))
	{
		while (__atomic_load_n(&anchors_state, __ATOMIC_ACQUIRE) != 2)
			SwitchToThread();
		return;
	}
	list = calloc(TAs_NUM + EXTRA_ANCHOR_LIMIT, sizeof(*list));
	if (list)
	{
		memcpy(list, TAs, sizeof(TAs));
		count = TAs_NUM;
		path = lan_host_getenv("HALO3_TLS_CA_FILE");
		if (!path || !*path)
			path = lan_host_getenv("SSL_CERT_FILE");
		if (path && *path)
		{
			size_t extra = read_ca_file(path, list + count, EXTRA_ANCHOR_LIMIT);
			char text[200];

			snprintf(text, sizeof(text), "live: HTTPS: %u trust anchors from %s", (unsigned)extra, path);
			lan_host_log(text);
			count += extra;
		}
		anchors = list;
		anchor_count = count;
	}
	__atomic_store_n(&anchors_state, 2, __ATOMIC_RELEASE);
}

/* ---------- entropy for BearSSL's own generator: the cycle counter's jitter
across kernel calls, the time, the console's hard disk key */

static void inject_entropy(br_ssl_engine_context *engine)
{
	unsigned long long samples[48];
	LARGE_INTEGER time;
	int index;

	for (index = 0; index < 48; index++)
	{
		samples[index] = __builtin_ia32_rdtsc();
		if (index & 1)
			SwitchToThread();
		else
			samples[index] ^= (unsigned long long)KeQueryPerformanceCounter() << 7;
	}
	KeQuerySystemTime(&time);
	br_ssl_engine_inject_entropy(engine, samples, sizeof(samples));
	br_ssl_engine_inject_entropy(engine, &time, sizeof(time));
	br_ssl_engine_inject_entropy(engine, XboxHDKey, sizeof(XboxHDKey));
}

/* ---------- the connection */

struct live_host_tls
{
	br_ssl_client_context client;
	br_x509_minimal_context x509;
	unsigned char buffer[BR_SSL_BUFSIZE_BIDI];
	live_host_socket sock;
	unsigned int timeout_ms;
};

static int would_block(int error)
{
#ifdef HALO3_RXDK
	return error == WSAEWOULDBLOCK;
#else
	return error == EWOULDBLOCK || error == EAGAIN;
#endif
}

static int last_sock_error(void)
{
#ifdef HALO3_RXDK
	return WSAGetLastError();
#else
	return errno;
#endif
}

/* waits until the socket can be read (writing 0) or written (writing 1), or the deadline */
static int wait_socket(int s, int writing, unsigned long long deadline)
{
	unsigned long long now = nx_microseconds();
	fd_set set;
	struct timeval timeout;
	unsigned long long left;

	if (now >= deadline)
		return 0;
	left = deadline - now;
	FD_ZERO(&set);
	FD_SET(s, &set);
	timeout.tv_sec = (long)(left / 1000000ULL);
	timeout.tv_usec = (long)(left % 1000000ULL);
	return lwip_select(s + 1, writing ? NULL : &set, writing ? &set : NULL, NULL, &timeout) > 0;
}

enum { WANT_HANDSHAKE, WANT_SEND, WANT_RECEIVE, WANT_FLUSHED };

/* runs the engine, moving records between it and the socket, until it can take
(WANT_SEND) or give (WANT_RECEIVE) application data, the handshake is done
(WANT_HANDSHAKE) or every record is out (WANT_FLUSHED). 1 when it can,
0 when the connection is closed, LIVE_HOST_WOULD_BLOCK when time ran out,
LIVE_HOST_FAILED on an error */
static int run_engine(live_host_tls *tls, int want)
{
	br_ssl_engine_context *engine = &tls->client.eng;
	unsigned long long deadline = nx_microseconds() + (unsigned long long)tls->timeout_ms * 1000ULL;
	int s = (int)tls->sock;

	for (;;)
	{
		unsigned state = br_ssl_engine_current_state(engine);

		if (state & BR_SSL_CLOSED)
			return br_ssl_engine_last_error(engine) == BR_ERR_OK ? 0 : LIVE_HOST_FAILED;
		if (state & BR_SSL_SENDREC)
		{
			size_t length;
			unsigned char *record = br_ssl_engine_sendrec_buf(engine, &length);
			int sent = lwip_send(s, record, length, 0);

			if (sent > 0)
			{
				br_ssl_engine_sendrec_ack(engine, (size_t)sent);
				continue;
			}
			if (sent < 0 && !would_block(last_sock_error()))
			{
				br_ssl_engine_close(engine);
				return LIVE_HOST_FAILED;
			}
			if (!wait_socket(s, 1, deadline))
				return LIVE_HOST_WOULD_BLOCK;
			continue;
		}
		if (want == WANT_FLUSHED)
			return 1;
		if ((want == WANT_SEND || want == WANT_HANDSHAKE) && (state & BR_SSL_SENDAPP))
			return 1;
		if (want == WANT_RECEIVE && (state & BR_SSL_RECVAPP))
			return 1;
		if (state & BR_SSL_RECVREC)
		{
			size_t length;
			unsigned char *record = br_ssl_engine_recvrec_buf(engine, &length);
			int received = lwip_recv(s, record, length, 0);

			if (received > 0)
			{
				br_ssl_engine_recvrec_ack(engine, (size_t)received);
				continue;
			}
			if (received == 0)
			{
				/* the peer closed without close_notify: no more data */
				br_ssl_engine_fail(engine, BR_ERR_IO);
				return want == WANT_RECEIVE ? 0 : LIVE_HOST_FAILED;
			}
			if (!would_block(last_sock_error()))
			{
				br_ssl_engine_fail(engine, BR_ERR_IO);
				return LIVE_HOST_FAILED;
			}
			if (!wait_socket(s, 0, deadline))
				return LIVE_HOST_WOULD_BLOCK;
			continue;
		}
		/* nothing to send, nothing wanted from the socket, and not what the caller waits for */
		return LIVE_HOST_FAILED;
	}
}

static int is_ipv4_literal(const char *host)
{
	int dots = 0;

	for (; *host; host++)
	{
		if (*host == '.')
			dots++;
		else if (*host < '0' || *host > '9')
			return 0;
	}
	return dots == 3;
}

/* ---------- the last session with the server, for a resumed handshake

A whole handshake checks the server's certificate chain and agrees a key: public-key arithmetic, a good part of a
second of the console's processor. A server that remembers its sessions takes the last one's identifier instead and
both sides go on from the secret they share: a few hashes. BearSSL does the rest (br_ssl_client_reset's last
argument); a server that has forgotten the session answers with a whole handshake, as if nothing had been asked.
With HALO3_XBOX_LIVE_LEAN=0 no session is offered (upstream's client offers none). */

static br_ssl_session_parameters kept_session;
static char kept_host[128];
static volatile long kept_lock;
static unsigned long handshake_counts[2], handshake_processor_ms[2];

static int tls_lean(void)
{
	const char *text = lan_host_getenv("HALO3_XBOX_LIVE_LEAN");

	return !(text && text[0] == '0');
}

static int session_take(const char *host, br_ssl_session_parameters *session)
{
	int found;

	while (__sync_lock_test_and_set(&kept_lock, 1))
		SwitchToThread();
	found = kept_session.session_id_len != 0 && !strcmp(kept_host, host);
	if (found)
		*session = kept_session;
	__sync_lock_release(&kept_lock);
	return found;
}

static void session_keep(const char *host, const br_ssl_session_parameters *session)
{
	if (strlen(host) >= sizeof(kept_host))
		return;
	while (__sync_lock_test_and_set(&kept_lock, 1))
		SwitchToThread();
	kept_session = *session;
	strcpy(kept_host, host);
	__sync_lock_release(&kept_lock);
}

void nx_tls_handshakes(unsigned long counts[2], unsigned long processor_ms[2])
{
	counts[0] = handshake_counts[0];
	counts[1] = handshake_counts[1];
	processor_ms[0] = handshake_processor_ms[0];
	processor_ms[1] = handshake_processor_ms[1];
}

const char *live_host_tls_connect(live_host_socket sock, const char *host, const char *ca_file,
	unsigned int timeout_ms, live_host_tls **out)
{
	live_host_tls *tls;
	unsigned long days, seconds;
	int guessed, result, error;
	static int clock_noted;
	br_ssl_session_parameters session;
	int resume;
	unsigned long long handshake_started;
	unsigned long processor_before;

	(void)ca_file; /* read once with the built-in anchors (anchors_load) */
	*out = NULL;
	anchors_load();
	if (!anchors || anchor_count == 0)
		return "live: HTTPS could not initialize the trusted CA store";
	tls = lan_host_pages_alloc(sizeof(*tls));
	if (!tls)
		return "live: HTTPS out of memory";
	tls->sock = sock;
	/* the handshake's public-key work takes the console's processor a good part of a second (an emulator's, several
	seconds): live.c's 5 s for an answer is not enough time for it, so the handshake has at least 20 s. Reads and
	writes after it have the caller's time. */
	tls->timeout_ms = timeout_ms > 20000 ? timeout_ms : 20000;
	br_ssl_client_init_full(&tls->client, &tls->x509, anchors, anchor_count);
	clock_now(&days, &seconds, &guessed);
	br_x509_minimal_set_time(&tls->x509, days, seconds);
	if (guessed && !clock_noted)
	{
		clock_noted = 1;
		lan_host_log("live: HTTPS: the console's clock is not set; certificates are checked against this "
			"build's date (set the clock in the dashboard)");
	}
	br_ssl_engine_set_buffer(&tls->client.eng, tls->buffer, sizeof(tls->buffer), 1);
	inject_entropy(&tls->client.eng);
	/* an address has no name to check (BearSSL matches DNS names only): the chain is still checked */
	memset(&session, 0, sizeof(session));
	resume = tls_lean() && session_take(host, &session);
	if (resume)
		br_ssl_engine_set_session_parameters(&tls->client.eng, &session);
	if (!br_ssl_client_reset(&tls->client, is_ipv4_literal(host) ? NULL : host, resume))
	{
		lan_host_pages_free(tls, sizeof(*tls));
		return "live: HTTPS TLS handshake failed";
	}
	handshake_started = nx_microseconds();
	processor_before = KeGetCurrentThread()->KernelTime;
	result = run_engine(tls, WANT_HANDSHAKE);
	if (result == 1)
	{
		br_ssl_session_parameters now;
		const unsigned long processor_ms = KeGetCurrentThread()->KernelTime - processor_before;
		const char *log = lan_host_getenv("HALO3_LIVE_LOG");
		int resumed;

		/* resumed when the server kept the identifier that was offered; either way the session is the next one's */
		br_ssl_engine_get_session_parameters(&tls->client.eng, &now);
		resumed = resume && now.session_id_len != 0 && now.session_id_len == session.session_id_len &&
			!memcmp(now.session_id, session.session_id, now.session_id_len);
		if (now.session_id_len != 0)
			session_keep(host, &now);
		__sync_fetch_and_add(&handshake_counts[resumed], 1);
		__sync_fetch_and_add(&handshake_processor_ms[resumed], processor_ms);
		if (log && *log && *log != '0')
		{
			char text[160];

			snprintf(text, sizeof(text), "live: HTTPS handshake %s: %lu ms, %lu ms of the processor",
				resumed ? "resumed" : resume ? "whole (the server did not resume)" : "whole",
				(unsigned long)((nx_microseconds() - handshake_started) / 1000ULL), processor_ms);
			lan_host_log(text);
		}
		tls->timeout_ms = timeout_ms;
		*out = tls;
		return NULL;
	}
	error = br_ssl_engine_last_error(&tls->client.eng);
	lan_host_pages_free(tls, sizeof(*tls));
	{
		char text[120];

		snprintf(text, sizeof(text), "live: HTTPS: BearSSL error %d (%s)", error,
			result == LIVE_HOST_WOULD_BLOCK ? "no answer in time" : "handshake");
		lan_host_log(text);
	}
	/* LIVE UI: in words */
	{
		char problem[160];

		if (result == LIVE_HOST_WOULD_BLOCK)
			snprintf(problem, sizeof(problem), "the secure connection to %s timed out", host ? host : "the server");
		else if (error == BR_ERR_X509_EXPIRED)
			snprintf(problem, sizeof(problem), "the server's certificate is not valid at the console's date (set "
				"the clock in the dashboard)");
		else if (error == BR_ERR_X509_NOT_TRUSTED)
			snprintf(problem, sizeof(problem), "the server's certificate is not from a trusted authority (does the "
				"network intercept secure connections?)");
		else if (error >= BR_ERR_X509_OK && error < BR_ERR_X509_OK + 64)
			snprintf(problem, sizeof(problem), "the server's certificate did not check out (BearSSL error %d)", error);
		else
			snprintf(problem, sizeof(problem), "the secure connection to %s failed (BearSSL error %d)",
				host ? host : "the server", error);
		xbox_live_problem(problem, 2);
	}
	if (error >= BR_ERR_X509_OK && error < BR_ERR_X509_OK + 64)
		return "live: HTTPS certificate or hostname verification failed";
	return "live: HTTPS TLS handshake failed";
}

int live_host_tls_send(live_host_tls *tls, const void *data, int size)
{
	br_ssl_engine_context *engine = &tls->client.eng;
	int result = run_engine(tls, WANT_SEND);
	unsigned char *buffer;
	size_t room;

	if (result != 1)
		return result == 0 ? LIVE_HOST_FAILED : result;
	buffer = br_ssl_engine_sendapp_buf(engine, &room);
	if ((size_t)size < room)
		room = (size_t)size;
	memcpy(buffer, data, room);
	br_ssl_engine_sendapp_ack(engine, room);
	br_ssl_engine_flush(engine, 0);
	result = run_engine(tls, WANT_FLUSHED);
	if (result != 1)
		return result == 0 ? LIVE_HOST_FAILED : result;
	return (int)room;
}

int live_host_tls_recv(live_host_tls *tls, void *buffer, int size)
{
	br_ssl_engine_context *engine = &tls->client.eng;
	int result = run_engine(tls, WANT_RECEIVE);
	unsigned char *data;
	size_t available;

	if (result != 1)
		return result;
	data = br_ssl_engine_recvapp_buf(engine, &available);
	if ((size_t)size < available)
		available = (size_t)size;
	memcpy(buffer, data, available);
	br_ssl_engine_recvapp_ack(engine, available);
	return (int)available;
}

int live_host_tls_pending(live_host_tls *tls)
{
	return (br_ssl_engine_current_state(&tls->client.eng) & BR_SSL_RECVAPP) != 0;
}

void live_host_tls_close(live_host_tls *tls)
{
	if (!tls)
		return;
	/* close_notify, if it can go out at once; the caller closes the socket */
	br_ssl_engine_close(&tls->client.eng);
	tls->timeout_ms = 0;
	run_engine(tls, WANT_FLUSHED);
	lan_host_pages_free(tls, sizeof(*tls));
}
