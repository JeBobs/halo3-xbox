/*
NX_CRASH.C

The exception report. The game's own __try/__except around its main loop is
compiled out on the Xbox (halo_xbox_prefix.h), so a fault would go to the
kernel, which stops the console without a word. Instead, every thread the
game runs on carries a handler frame of the kernel's structured exception
handling (the chain at fs:[0], which the Xbox kernel walks for its own
kernel-mode code): the first fault prints the exception, the registers, the
last Win32 call the platform layer traced and a walk of the frame pointers,
then holds the thread so the watchdog and the log keep running. The
addresses are the XBE's (tools/xbox_symbolize.py names them).

The entry point is here as well: the game's main (source/shell/shell_xbox.c)
is compiled as halo3_shell_main, and main installs the frame around it.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>
#include <hal/debug.h>
#include <hal/video.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nx.h"

int halo3_shell_main(void);

/* the kernel's EXCEPTION_DISPOSITION */
#define DISPOSITION_CONTINUE_EXECUTION 0
#define DISPOSITION_CONTINUE_SEARCH 1

struct exception_frame
{
	struct exception_frame *previous;
	void *handler;
};

#define MAXIMUM_STACK_DEPTH 24

/* the static constructor the start-up is running (run_constructors), for
the report of a fault inside one */
typedef void (__cdecl *crt_function)(void);
static crt_function volatile constructor_running;
static volatile unsigned long constructor_number, constructor_count;

/* the executable's code, from the XBE's section headers (the image header
stays mapped at the base address): what the stack reports pick out */
static unsigned long code_begin = 0x00010000UL, code_end = 0x01000000UL;

static void find_code_range(void)
{
	const unsigned char *image = (const unsigned char *)0x00010000UL;
	const unsigned char *section;
	unsigned long count, i, begin = ~0UL, end = 0;

	if (memcmp(image, "XBEH", 4))
		return;
	count = *(const unsigned long *)(image + 0x11C);
	section = (const unsigned char *)*(const unsigned long *)(image + 0x120);
	for (i = 0; i < count && i < 64; i++, section += 0x38)
	{
		unsigned long flags = *(const unsigned long *)(section + 0x00);
		unsigned long address = *(const unsigned long *)(section + 0x04);
		unsigned long size = *(const unsigned long *)(section + 0x08);

		if (!(flags & 0x4)) /* executable */
			continue;
		/* the first executable section alone (.text): a second one lies past
		all the data (BINK, 26 MB up), and a range that spanned both took every
		pointer to the game's data for a code address */
		begin = address;
		end = address + size;
		break;
	}
	if (end > begin)
	{
		code_begin = begin;
		code_end = end;
	}
}

static const char *exception_name(unsigned long code)
{
	switch (code)
	{
	case 0xC0000005: return "access violation";
	case 0xC000008C: return "array bounds exceeded";
	case 0xC0000094: return "integer divide by zero";
	case 0xC0000095: return "integer overflow";
	case 0xC000008E: return "floating-point divide by zero";
	case 0xC0000090: return "floating-point invalid operation";
	case 0xC0000091: return "floating-point overflow";
	case 0xC0000092: return "floating-point stack check";
	case 0xC0000093: return "floating-point underflow";
	case 0xC000008D: return "floating-point denormal operand";
	case 0xC000008F: return "floating-point inexact result";
	case 0xC000001D: return "illegal instruction";
	case 0xC0000096: return "privileged instruction";
	case 0xC00000FD: return "stack overflow";
	case 0x80000003: return "breakpoint";
	case 0x80000004: return "single step";
	case 0x80000002: return "datatype misalignment";
	case 0xC0000025: return "noncontinuable exception";
	default: return "exception";
	}
}

/* the return addresses up the chain of frame pointers, within the thread's
stack (the game keeps frame pointers; nxdk's own code may not, which ends
the walk early) */
static void print_stack(unsigned long frame)
{
	PKTHREAD thread = KeGetCurrentThread();
	unsigned long low = (unsigned long)thread->StackLimit;
	unsigned long high = (unsigned long)thread->StackBase;
	char text[256];
	int depth, count = 0;

	strcpy(text, "halo3-xbox: stack:");
	for (depth = 0; depth < MAXIMUM_STACK_DEPTH; depth++)
	{
		const unsigned long *record = (const unsigned long *)frame;
		unsigned long return_address;

		if (frame < low || frame + 8 > high || (frame & 3))
			break;
		return_address = record[1];
		snprintf(text + strlen(text), sizeof(text) - strlen(text), " %08lx", return_address);
		if (++count == 8)
		{
			strcat(text, "\n");
			nx_print(text);
			strcpy(text, "halo3-xbox:       ");
			count = 0;
		}
		if (record[0] <= frame)
			break;
		frame = record[0];
	}
	if (count || depth == 0)
	{
		strcat(text, depth == 0 ? " (no frame within the stack)\n" : "\n");
		nx_print(text);
	}
}

/* every word on the stack above the faulting stack pointer that is an
address in the program's code: the callers, with stale values among them,
when the chain of frame pointers gives nothing (a fault in a function that
keeps none, as the console layer's memcpy) */
static void print_code_addresses(unsigned long stack_pointer)
{
	PKTHREAD thread = KeGetCurrentThread();
	const unsigned long low = (unsigned long)thread->StackLimit, high = (unsigned long)thread->StackBase;
	const unsigned long *cursor = (const unsigned long *)(stack_pointer & ~3UL), *first = cursor, *end;
	unsigned long previous = 0;
	char text[256];
	int count = 0, total = 0;

	/* (a fiber's stack is not the thread's: two kilobytes of it) */
	end = stack_pointer >= low && stack_pointer < high ? (const unsigned long *)high : cursor + 512;
	strcpy(text, "halo3-xbox: code addresses on the stack:");
	for (; cursor < end && total < 48; cursor++)
	{
		unsigned long value;

		if ((cursor == first || !((unsigned long)cursor & 0xFFFUL)) && !MmIsAddressValid((PVOID)cursor))
			break;
		value = *cursor;
		if (value < code_begin || value >= code_end || value == previous)
			continue;
		previous = value;
		snprintf(text + strlen(text), sizeof(text) - strlen(text), " %08lx", value);
		total++;
		if (++count == 8)
		{
			strcat(text, "\n");
			nx_print(text);
			strcpy(text, "halo3-xbox:       ");
			count = 0;
		}
	}
	if (count || !total)
	{
		strcat(text, total ? "\n" : " (none)\n");
		nx_print(text);
	}
}

/* An access violation at an instruction that needs its memory operand on a 16-byte boundary: the SSE packed moves
and arithmetic (movaps, movntps, andps ... maxps, cmpps, shufps, unpck*ps; the Pentium III has no SSE2) with a memory
operand at an address that is not. The processor raises a general protection fault for it, which the kernel reports
as an access violation with address 0, so the report reads like a null pointer. The instruction at the faulting
address is decoded (its prefixes, ModRM, SIB and displacement, with the thread's registers): decode_sse_access
fills in the instruction (its name, the operand's address, the XMM register, the immediate and the length) when it is
one of these with a memory operand, misaligned_sse_access returns the operand's address and the instruction's name
when it is such an access to a misaligned address, else NULL. */
struct sse_access
{
	const char *name;
	unsigned long operand;		/* the memory operand's address */
	unsigned char opcode;		/* the byte after 0F */
	unsigned char reg;			/* ModRM's reg field: the XMM register */
	unsigned char immediate;	/* cmpps's predicate, shufps's selector */
	unsigned char length;		/* the instruction's bytes, prefixes to immediate */
};

static int decode_sse_access(const CONTEXT *context, struct sse_access *access)
{
	const unsigned char *code = (const unsigned char *)context->Eip;
	const unsigned long registers[8] = { context->Eax, context->Ecx, context->Edx, context->Ebx, context->Esp,
		context->Ebp, context->Esi, context->Edi };
	unsigned long address = 0;
	unsigned char opcode, modrm, mod, rm;
	const char *name;
	int at = 0, scalar = 0, segment = 0;

	if (!MmIsAddressValid((PVOID)code) || !MmIsAddressValid((PVOID)(code + 15)))
		return 0;
	/* prefixes: F3 and F2 make the scalar forms, which need no alignment; 66 makes SSE2's, which this processor
	has not; FS and GS have bases of their own (the kernel's), which this does not add */
	for (; at < 4; at++)
	{
		const unsigned char prefix = code[at];

		if (prefix == 0xF3 || prefix == 0xF2 || prefix == 0x66)
			scalar = 1;
		else if (prefix == 0x64 || prefix == 0x65)
			segment = 1;
		else if (prefix != 0x2E && prefix != 0x36 && prefix != 0x3E && prefix != 0x26)
			break;
	}
	if (scalar || segment || code[at] != 0x0F)
		return 0;
	opcode = code[at + 1];
	switch (opcode)
	{
	case 0x28: name = "movaps (load)"; break;
	case 0x29: name = "movaps (store)"; break;
	case 0x2B: name = "movntps"; break;
	case 0x14: name = "unpcklps"; break;
	case 0x15: name = "unpckhps"; break;
	case 0x51: name = "sqrtps"; break;
	case 0x52: name = "rsqrtps"; break;
	case 0x53: name = "rcpps"; break;
	case 0x54: name = "andps"; break;
	case 0x55: name = "andnps"; break;
	case 0x56: name = "orps"; break;
	case 0x57: name = "xorps"; break;
	case 0x58: name = "addps"; break;
	case 0x59: name = "mulps"; break;
	case 0x5C: name = "subps"; break;
	case 0x5D: name = "minps"; break;
	case 0x5E: name = "divps"; break;
	case 0x5F: name = "maxps"; break;
	case 0xC2: name = "cmpps"; break;
	case 0xC6: name = "shufps"; break;
	default: return 0;
	}
	modrm = code[at + 2];
	mod = modrm >> 6;
	rm = modrm & 7;
	at += 3;
	if (mod == 3)
		return 0;
	if (rm == 4)
	{
		/* a SIB byte: base + index * scale (index 4: none; base 5 with mod 0: a 32-bit displacement instead) */
		const unsigned char sib = code[at++];
		const unsigned char scale = sib >> 6, index = (sib >> 3) & 7, base = sib & 7;

		if (index != 4)
			address += registers[index] << scale;
		if (base == 5 && mod == 0)
		{
			address += *(const unsigned long *)(code + at);
			at += 4;
		}
		else
			address += registers[base];
	}
	else if (rm == 5 && mod == 0)
	{
		address = *(const unsigned long *)(code + at);
		at += 4;
	}
	else
		address = registers[rm];
	if (mod == 1)
		address += (unsigned long)(long)(signed char)code[at++];
	else if (mod == 2)
	{
		address += *(const unsigned long *)(code + at);
		at += 4;
	}
	access->name = name;
	access->operand = address;
	access->opcode = opcode;
	access->reg = (modrm >> 3) & 7;
	access->immediate = 0;
	if (opcode == 0xC2 || opcode == 0xC6)
		access->immediate = code[at++];
	access->length = (unsigned char)at;
	return 1;
}

static const char *misaligned_sse_access(const CONTEXT *context, unsigned long *operand)
{
	struct sse_access access;

	if (!decode_sse_access(context, &access))
		return NULL;
	*operand = access.operand;
	return (access.operand & 15) ? access.name : NULL;
}

/* ---------- the misaligned SSE fix-up

Such an access ends the game (above), and whether one happens can depend on where the linker or an allocator put the
data: the game's 16-byte vector types are cast from memory that was 16-byte aligned on the Xbox 360 only by the way
it was laid out (link-xbox.sh's check finds the globals among them at build time, not heap or pool memory). Instead,
the instruction is done here the slow way, as the processor would have done it on an aligned copy of the operand, and
the game goes on (HALO3_XBOX_SSE_FIXUP=1, the default; 0 reports it as a crash as before). The handlers run on the
faulting thread with its registers still in the processor: they are saved with fxsave before anything else, the
instruction is done on the saved image with the thread's own MXCSR (its rounding; the flags it raises are kept), the
image is put back with fxrstor (and into the exception's CONTEXT too, should the kernel have put the floating point
state there to restore it from), and the thread resumes after the instruction. A start-up test (sse_fixup_self_test)
runs three such instructions through the whole path and turns the fix-up off if any comes out different. Each fix-up
is counted, and the first places are logged (the watchdog's thread, every five seconds: not from the handler, which
may run while the faulting thread holds a lock the log takes); the BACK + both sticks memory report and the crash
report give the count. */

/* 1 on, -1 off (the setting, or its test failed) */
static volatile int sse_fixup_state = 1;
/* during the start-up test: an instruction the fix-up cannot do is skipped and the test fails */
static volatile int sse_fixup_testing, sse_fixup_test_skipped;
static volatile long sse_fixup_count;
#define SSE_FIXUP_PLACES 16
static struct
{
	unsigned long volatile eip;
	unsigned long operand;
	const char *name;
	volatile long count;
} sse_fixup_places[SSE_FIXUP_PLACES];
static volatile long sse_fixup_places_used, sse_fixup_places_logged;

static void sse_fixup_note(const struct sse_access *access, unsigned long eip)
{
	long i, used = sse_fixup_places_used < SSE_FIXUP_PLACES ? sse_fixup_places_used : SSE_FIXUP_PLACES;

	__atomic_add_fetch(&sse_fixup_count, 1, __ATOMIC_RELAXED);
	for (i = 0; i < used; i++)
		if (sse_fixup_places[i].eip == eip)
		{
			__atomic_add_fetch(&sse_fixup_places[i].count, 1, __ATOMIC_RELAXED);
			return;
		}
	i = __atomic_fetch_add(&sse_fixup_places_used, 1, __ATOMIC_RELAXED);
	if (i >= SSE_FIXUP_PLACES)
		return;
	sse_fixup_places[i].operand = access->operand;
	sse_fixup_places[i].name = access->name;
	sse_fixup_places[i].count = 1;
	__atomic_store_n(&sse_fixup_places[i].eip, eip, __ATOMIC_RELEASE);
}

/* the arithmetic, on unaligned copies through registers (movups: no alignment anywhere here) */
#define SSE_BINARY(instruction) \
	__asm__ __volatile__("movups %1, %%xmm0\n\tmovups %2, %%xmm1\n\t" instruction " %%xmm1, %%xmm0\n\tmovups %%xmm0, %0" \
		: "=m"(*(unsigned char (*)[16])result) : "m"(*(const unsigned char (*)[16])destination), \
		"m"(*(const unsigned char (*)[16])source) : "xmm0", "xmm1")
#define SSE_UNARY(instruction) \
	__asm__ __volatile__("movups %1, %%xmm1\n\t" instruction " %%xmm1, %%xmm0\n\tmovups %%xmm0, %0" \
		: "=m"(*(unsigned char (*)[16])result) : "m"(*(const unsigned char (*)[16])source) : "xmm0", "xmm1")

static int sse_arithmetic(unsigned char opcode, unsigned char immediate, unsigned long *result,
	const unsigned long *destination, const unsigned long *source)
{
	switch (opcode)
	{
	case 0x51: SSE_UNARY("sqrtps"); return 1;
	case 0x52: SSE_UNARY("rsqrtps"); return 1;
	case 0x53: SSE_UNARY("rcpps"); return 1;
	case 0x58: SSE_BINARY("addps"); return 1;
	case 0x59: SSE_BINARY("mulps"); return 1;
	case 0x5C: SSE_BINARY("subps"); return 1;
	case 0x5D: SSE_BINARY("minps"); return 1;
	case 0x5E: SSE_BINARY("divps"); return 1;
	case 0x5F: SSE_BINARY("maxps"); return 1;
	case 0xC2:
		switch (immediate)
		{
		case 0: SSE_BINARY("cmpps $0,"); return 1;
		case 1: SSE_BINARY("cmpps $1,"); return 1;
		case 2: SSE_BINARY("cmpps $2,"); return 1;
		case 3: SSE_BINARY("cmpps $3,"); return 1;
		case 4: SSE_BINARY("cmpps $4,"); return 1;
		case 5: SSE_BINARY("cmpps $5,"); return 1;
		case 6: SSE_BINARY("cmpps $6,"); return 1;
		case 7: SSE_BINARY("cmpps $7,"); return 1;
		}
		return 0;
	}
	return 0;
}

/* the instruction on the registers' image (fxsave's layout: XMM n at 160 + 16 n) and its memory operand, which
must be there */
static int sse_emulate(unsigned char *image, const struct sse_access *access)
{
	unsigned char *xmm = image + 160 + 16 * access->reg;
	unsigned char *memory = (unsigned char *)access->operand;
	unsigned long d[4], s[4], r[4];
	const unsigned char immediate = access->immediate;
	int i;

	if (!MmIsAddressValid(memory) || !MmIsAddressValid(memory + 15))
		return 0;
	if (access->opcode == 0x29 || access->opcode == 0x2B)
	{
		/* movaps, movntps: a store (movntps's only difference is how it passes the caches) */
		memcpy(memory, xmm, 16);
		return 1;
	}
	memcpy(d, xmm, 16);
	memcpy(s, memory, 16);
	switch (access->opcode)
	{
	case 0x28: memcpy(r, s, 16); break;
	case 0x14: r[0] = d[0]; r[1] = s[0]; r[2] = d[1]; r[3] = s[1]; break;
	case 0x15: r[0] = d[2]; r[1] = s[2]; r[2] = d[3]; r[3] = s[3]; break;
	case 0x54: for (i = 0; i < 4; i++) r[i] = d[i] & s[i]; break;
	case 0x55: for (i = 0; i < 4; i++) r[i] = ~d[i] & s[i]; break;
	case 0x56: for (i = 0; i < 4; i++) r[i] = d[i] | s[i]; break;
	case 0x57: for (i = 0; i < 4; i++) r[i] = d[i] ^ s[i]; break;
	case 0xC6:
		r[0] = d[immediate & 3];
		r[1] = d[(immediate >> 2) & 3];
		r[2] = s[(immediate >> 4) & 3];
		r[3] = s[(immediate >> 6) & 3];
		break;
	default:
		if (!sse_arithmetic(access->opcode, immediate, r, d, s))
			return 0;
	}
	memcpy(xmm, r, 16);
	return 1;
}

/* 1 when the exception was such an access and is done (the thread resumes after it) */
static int sse_fixup(const EXCEPTION_RECORD *record, CONTEXT *context)
{
	unsigned char raw[512 + 16];
	unsigned char *image = (unsigned char *)(((unsigned long)raw + 15) & ~15UL);
	struct sse_access access;

	if ((unsigned long)record->ExceptionCode != 0xC0000005 || sse_fixup_state < 0)
		return 0;
	/* the thread's registers before anything of this code's can touch them */
	__asm__ __volatile__("fxsave %0" : "=m"(*(unsigned char (*)[512])image));
	if (!decode_sse_access(context, &access) || !(access.operand & 15))
		return 0;
	if (!sse_emulate(image, &access))
	{
		if (!sse_fixup_testing)
			return 0;
		/* (the test's instruction skipped: the test fails, the console goes on) */
		sse_fixup_test_skipped++;
		context->Eip += access.length;
		return 1;
	}
	/* the flags the instruction raised (the arithmetic ran with the thread's MXCSR, which fxsave left in place) */
	__asm__ __volatile__("stmxcsr %0" : "=m"(*(unsigned long *)(image + 24)));
	__asm__ __volatile__("fxrstor %0" : : "m"(*(const unsigned char (*)[512])image));
	if ((context->ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT)
		memcpy(&context->FloatSave, image, 512);
	sse_fixup_note(&access, (unsigned long)context->Eip);
	context->Eip += access.length;
	return 1;
}

/* the game's own exception filters (shell_xenon.cpp, threads.cpp in port/xbox/override) see a fault before the
frames here: they ask first, and resume the thread when this returns 1 */
int nx_fix_exception(void *exception_pointers)
{
	EXCEPTION_POINTERS *pointers = exception_pointers;

	return pointers && pointers->ExceptionRecord && pointers->ContextRecord &&
		sse_fixup(pointers->ExceptionRecord, pointers->ContextRecord);
}

/* the count, for the memory report (BACK and both sticks) and the crash report */
void nx_report_sse_fixups(void)
{
	char text[200];

	snprintf(text, sizeof(text), "halo3-xbox: SSE fix-ups: %lu at %ld places (%s)\n", (unsigned long)sse_fixup_count,
		(long)sse_fixup_places_used, sse_fixup_state < 0 ? "the fix-up is off" :
		"aligned accesses to misaligned addresses done the slow way; the log names the places");
	nx_print(text);
}

/* the places not logged yet (the watchdog's thread) */
static void sse_fixup_log(void)
{
	long used = sse_fixup_places_used < SSE_FIXUP_PLACES ? sse_fixup_places_used : SSE_FIXUP_PLACES;
	char text[200];

	while (sse_fixup_places_logged < used && __atomic_load_n(&sse_fixup_places[sse_fixup_places_logged].eip,
		__ATOMIC_ACQUIRE))
	{
		const long i = sse_fixup_places_logged++;

		snprintf(text, sizeof(text), "halo3-xbox: SSE fix-up: %s of %08lx at %08lx (an aligned access to a misaligned "
			"address, done the slow way; %lu so far, at %ld places)\n", sse_fixup_places[i].name,
			sse_fixup_places[i].operand, sse_fixup_places[i].eip, (unsigned long)sse_fixup_count,
			(long)sse_fixup_places_used);
		nx_print(text);
	}
}

/* Three instructions with misaligned operands through the whole path (the kernel's dispatch, this file's handler,
the registers saved and put back, the thread resumed): a load, a multiplication and a store, compared with the same
done on aligned operands. */
static void sse_fixup_self_test(void)
{
	static unsigned char bytes[64] __attribute__((aligned(16)));
	static const float values[8] = { 1.5f, -2.25f, 3.0f, 0.001f, 7.0f, -0.5f, 1e-3f, 65536.0f };
	unsigned char loaded[16], stored[16], expected_product[16];
	unsigned char *misaligned = bytes + 4;
	const char *setting = port_xbox_getenv("HALO3_XBOX_SSE_FIXUP");
	const char *selftest = port_xbox_getenv("HALO3_XBOX_SSE_SELFTEST");
	char text[200];
	long count;

	if (setting && setting[0] == '0')
	{
		sse_fixup_state = -1;
		nx_print("halo3-xbox: SSE fix-up: off (HALO3_XBOX_SSE_FIXUP=0): a misaligned access is reported as a crash\n");
		return;
	}
	if (!selftest || selftest[0] != '1')
	{
		sse_fixup_state = 1;
		nx_print("halo3-xbox: SSE fix-up: on (boot self-test skipped; set HALO3_XBOX_SSE_SELFTEST=1 to verify)\n");
		return;
	}
	memcpy(misaligned, values, sizeof(values));
	/* the product of the two halves, on aligned copies */
	__asm__ __volatile__("movups %1, %%xmm0\n\tmovups %2, %%xmm1\n\tmulps %%xmm0, %%xmm1\n\tmovups %%xmm1, %0"
		: "=m"(expected_product) : "m"(*(const unsigned char (*)[16])values),
		"m"(*(const unsigned char (*)[16])(values + 4)) : "xmm0", "xmm1");
	sse_fixup_testing = 1;
	sse_fixup_test_skipped = 0;
	count = sse_fixup_count;
	/* movaps load, mulps with a memory operand, movaps store: all three at 4 past a 16-byte boundary */
	__asm__ __volatile__(
		"movups 16(%2), %%xmm1\n\t"
		"movaps (%2), %%xmm0\n\t"
		"mulps (%2), %%xmm1\n\t"
		"movaps %%xmm1, 32(%2)\n\t"
		"movups %%xmm0, %0\n\t"
		: "=m"(loaded), "+m"(*(unsigned char (*)[48])misaligned) : "r"(misaligned) : "xmm0", "xmm1", "memory");
	sse_fixup_testing = 0;
	memcpy(stored, misaligned + 32, 16);
	if (sse_fixup_count - count == 3 && !sse_fixup_test_skipped && !memcmp(loaded, values, 16) &&
		!memcmp(stored, expected_product, 16))
	{
		/* (the test's three are not the game's) */
		sse_fixup_count = 0;
		sse_fixup_places_used = 0;
		memset(sse_fixup_places, 0, sizeof(sse_fixup_places));
		nx_print("halo3-xbox: SSE fix-up: on (its test did a misaligned load, multiplication and store right)\n");
		return;
	}
	sse_fixup_state = -1;
	snprintf(text, sizeof(text), "halo3-xbox: SSE fix-up: OFF, its test failed (%ld fix-ups, %d skipped, load %s, "
		"product %s): a misaligned access is reported as a crash\n", sse_fixup_count - count, sse_fixup_test_skipped,
		memcmp(loaded, values, 16) ? "wrong" : "right", memcmp(stored, expected_product, 16) ? "wrong" : "right");
	nx_print(text);
}

/* The thread restarting the console, once the pager has given the page fault's gate back to the kernel: from then on
any other thread's touch of a page on the disk is an access violation that means nothing, and is held, not reported. */
static void *volatile restarting_thread;

void nx_restarting(void)
{
	restarting_thread = KeGetCurrentThread();
}

static int __cdecl exception_handler(EXCEPTION_RECORD *record, void *frame, CONTEXT *context,
	void *dispatcher_context)
{
	static volatile long reporting;
	static volatile unsigned long reporting_thread;
	unsigned long values[6];
	char text[256];

	(void)frame;
	(void)dispatcher_context;
	if (record->ExceptionFlags & (EXCEPTION_UNWINDING | EXCEPTION_EXIT_UNWIND))
		return DISPOSITION_CONTINUE_SEARCH;
	while (restarting_thread && restarting_thread != (void *)KeGetCurrentThread())
		Sleep(1000);
	/* an aligned SSE access to a misaligned address, done the slow way: the thread goes on (above) */
	if (sse_fixup(record, context))
		return DISPOSITION_CONTINUE_EXECUTION;

	/* the report in squares first, with no text code: the exception's code,
	its address, the address it touched, the stack pointer, the return
	address in its frame and the static constructor running, if any
	(nx_mark_fault; halo3.map names the addresses) */
	values[0] = (unsigned long)record->ExceptionCode;
	values[1] = (unsigned long)record->ExceptionAddress;
	values[2] = record->NumberParameters >= 2 ? (unsigned long)record->ExceptionInformation[1] : 0;
	values[3] = (unsigned long)context->Esp;
	values[4] = 0;
	{
		PKTHREAD thread = KeGetCurrentThread();
		unsigned long base_pointer = (unsigned long)context->Ebp;

		if (base_pointer >= (unsigned long)thread->StackLimit && base_pointer + 8 <= (unsigned long)thread->StackBase &&
			!(base_pointer & 3))
			values[4] = ((const unsigned long *)base_pointer)[1];
	}
	values[5] = (unsigned long)constructor_running;
	if (reporting && reporting_thread == (unsigned long)KeGetCurrentThread())
	{
		/* a fault inside the report itself (the text path): its squares
		under the first fault's, and no more text */
		LARGE_INTEGER second;

		nx_mark_fault(1, values, 6);
		second.QuadPart = -10000000;
		for (;;)
			KeDelayExecutionThread(KernelMode, FALSE, &second);
	}

	/* one report at a time; a second faulting thread waits its turn */
	while (__atomic_exchange_n(&reporting, 1, __ATOMIC_ACQUIRE))
		Sleep(100);
	reporting_thread = (unsigned long)KeGetCurrentThread();
	nx_mark_fault(0, values, 6);
	nx_gpu_show_console();
	/* (the watchdog's lines would scroll the report and the squares away) */
	nx_watchdog_quiet();

	snprintf(text, sizeof(text), "halo3-xbox: EXCEPTION %08lx (%s) at %08lx on thread %08lx\n",
		(unsigned long)record->ExceptionCode, exception_name((unsigned long)record->ExceptionCode),
		(unsigned long)record->ExceptionAddress, (unsigned long)KeGetCurrentThread());
	nx_print(text);
	if ((unsigned long)record->ExceptionCode == 0xC0000005 && record->NumberParameters >= 2)
	{
		unsigned long operand = 0;
		const char *instruction = misaligned_sse_access(context, &operand);

		if (instruction)
			snprintf(text, sizeof(text), "halo3-xbox: aligned SSE access to a misaligned address: %s of %08lx (a general "
				"protection fault, not a null pointer: the operand must be on a 16-byte boundary)\n", instruction, operand);
		else
			snprintf(text, sizeof(text), "halo3-xbox: %s of address %08lx\n",
				record->ExceptionInformation[0] ? "write" : "read", (unsigned long)record->ExceptionInformation[1]);
		nx_print(text);
		/* (and the squares' "address touched" is the operand) */
		if (instruction)
			values[2] = operand;
	}
	snprintf(text, sizeof(text),
		"halo3-xbox: eax %08lx ebx %08lx ecx %08lx edx %08lx esi %08lx edi %08lx ebp %08lx esp %08lx eip %08lx\n",
		(unsigned long)context->Eax, (unsigned long)context->Ebx, (unsigned long)context->Ecx,
		(unsigned long)context->Edx, (unsigned long)context->Esi, (unsigned long)context->Edi,
		(unsigned long)context->Ebp, (unsigned long)context->Esp, (unsigned long)context->Eip);
	nx_print(text);
	snprintf(text, sizeof(text), "halo3-xbox: last Win32 call %s\n", platform_last_call());
	nx_print(text);
	if (constructor_running)
	{
		snprintf(text, sizeof(text), "halo3-xbox: in static constructor %lu of %lu (function %08lx)\n",
			constructor_number, constructor_count, (unsigned long)constructor_running);
		nx_print(text);
	}
	print_stack(context->Ebp);
	print_code_addresses(context->Esp);
	nx_report_memory("at the exception");
	xbox_pager_check("the exception");
	nx_report_sse_fixups();
	{
		unsigned long refusals, largest;

		nx_physical_refusals(&refusals, &largest);
		snprintf(text, sizeof(text), "halo3-xbox: contiguous memory refused %lu times (the largest %lu KB)\n", refusals,
			largest / 1024);
		nx_print(text);
		if (xbox_pool_summary()[0])
		{
			nx_print("halo3-xbox: ");
			nx_print(xbox_pool_summary());
			nx_print("\n");
		}
	}
	/* the fault once more at the end, where the screen keeps it */
	snprintf(text, sizeof(text), "halo3-xbox: EXCEPTION %08lx at %08lx, address %08lx, esp %08lx, called from %08lx\n",
		values[0], values[1], values[2], values[3], values[4]);
	nx_print(text);
	nx_print("halo3-xbox: holding this thread; reset the console\n");
	nx_log_write_crash_dump(text);
	nx_log_flush();
	/* (the text may have run over the squares) */
	nx_mark_fault(0, values, 6);
	reporting_thread = 0;
	__atomic_store_n(&reporting, 0, __ATOMIC_RELEASE);

	for (;;)
		Sleep(1000);
}

/* The same report for a fault the game's own handlers take first: its
__try/__except filters (the main thread's in shell_xenon.cpp) get the
exception before the frames above them, and lead to the Xbox 360's crash
screen, which the console cannot draw. A filter calls this with its
EXCEPTION_POINTERS; it does not return. */
void nx_report_exception(void *exception_pointers)
{
	EXCEPTION_POINTERS *pointers = exception_pointers;

	if (pointers && pointers->ExceptionRecord && pointers->ContextRecord)
		exception_handler(pointers->ExceptionRecord, NULL, pointers->ContextRecord, NULL);
}

/* nxdk's assert (its C library's, which lwIP and the network driver use
too) prints to the screen and halts the processor; this one reports over the
log and holds the thread instead, so the watchdog keeps reporting */
void _xbox_assert(const char *expression, const char *file, const char *function, unsigned long line)
{
	char text[512];
	unsigned long values[3];

	/* in squares first (no text code): a marker, the caller and the line */
	values[0] = 0xA55E57EDUL;
	values[1] = (unsigned long)__builtin_return_address(0);
	values[2] = line;
	nx_mark_fault(2, values, 3);
	if (KeGetCurrentIrql() == PASSIVE_LEVEL)
		nx_gpu_show_console();
	snprintf(text, sizeof(text), "halo3-xbox: ASSERTION %s in %s (%s, line %lu) on thread %08lx\n",
		expression, function, file, line, (unsigned long)KeGetCurrentThread());
	nx_print(text);
	snprintf(text, sizeof(text), "halo3-xbox: last Win32 call %s\n", platform_last_call());
	nx_print(text);
	print_stack((unsigned long)__builtin_frame_address(0));
	if (KeGetCurrentIrql() != PASSIVE_LEVEL)
	{
		/* no waiting up here: stop the processor as nxdk does */
		nx_print("halo3-xbox: asserted at a raised IRQL; halting\n");
		__asm__ __volatile__("cli\n1:\thlt\n\tjmp 1b");
	}
	nx_report_memory("at the assertion");
	nx_print("halo3-xbox: holding this thread; reset the console\n");
	nx_log_write_crash_dump(text);
	nx_log_flush();
	for (;;)
		Sleep(1000);
}

/* ---------- the way out

A fault the kernel takes at dispatch level (a bad buffer in a driver), or
its own bugcheck, ends in HalReturnToFirmware without a word; so does an
exit. The kernel calls its shutdown notifications on the way, from the
faulting thread: this one shows the console, names the last SDK call and
every address of the executable found on the thread's stack (the trap
frame's is among them), and holds for a while. */

static HAL_SHUTDOWN_REGISTRATION shutdown_registration;

static void NTAPI shutdown_notification(PHAL_SHUTDOWN_REGISTRATION registration)
{
	PKTHREAD thread = KeGetCurrentThread();
	const unsigned long *cursor = (const unsigned long *)__builtin_frame_address(0);
	const unsigned long *top = (const unsigned long *)thread->StackBase;
	char text[256];
	int found = 0;

	(void)registration;
	nx_gpu_show_console();
	snprintf(text, sizeof(text), "halo3-xbox: the kernel is returning to the firmware (IRQL %d, thread %08lx)\n",
		(int)KeGetCurrentIrql(), (unsigned long)thread);
	nx_print(text);
	nx_watchdog_quiet();
	if (platform_last_failed_file()[0])
	{
		snprintf(text, sizeof(text), "halo3-xbox: last file not opened for writing: %s\n", platform_last_failed_file());
		nx_print(text);
	}
	snprintf(text, sizeof(text), "halo3-xbox: last Win32 call %s\n", platform_last_call());
	nx_print(text);
	strcpy(text, "halo3-xbox: executable addresses on the stack:");
	if (constructor_running)
	{
		snprintf(text, sizeof(text), "halo3-xbox: in static constructor %lu of %lu (function %08lx)\n",
			constructor_number, constructor_count, (unsigned long)constructor_running);
		nx_print(text);
	}
	for (; cursor < top && found < 24; cursor++)
	{
		if (*cursor >= code_begin && *cursor < code_end)
		{
			snprintf(text + strlen(text), sizeof(text) - strlen(text), " %08lx", *cursor);
			if (++found % 8 == 0)
			{
				strcat(text, "\n");
				nx_print(text);
				strcpy(text, "halo3-xbox:       ");
			}
		}
	}
	if (found % 8 || !found)
	{
		strcat(text, found ? "\n" : " none\n");
		nx_print(text);
	}
	if (KeGetCurrentIrql() != PASSIVE_LEVEL)
	{
		KfLowerIrql(PASSIVE_LEVEL);
		/* the GPU goes on with what it was given once its traps are served
		again: the report again after it (at 720p in the low 64 MB the screen
		is the depth buffer) */
		nx_gpu_show_console();
	}
	nx_print("halo3-xbox: holding 20 seconds before the console restarts\n");
	nx_log_flush();
	Sleep(20000);
}

/* the frame must live on the thread's stack for as long as it is linked
in, so the callers place it in their own frames */
#define PUSH_EXCEPTION_FRAME(frame) \
	do \
	{ \
		(frame).handler = (void *)exception_handler; \
		__asm__ __volatile__("movl %%fs:0, %0" : "=r"((frame).previous)); \
		__asm__ __volatile__("movl %0, %%fs:0" : : "r"(&(frame)) : "memory"); \
	} while (0)
#define POP_EXCEPTION_FRAME(frame) \
	__asm__ __volatile__("movl %0, %%fs:0" : : "r"((frame).previous) : "memory")

static void register_shutdown_notification(void)
{
	static int registered;

	if (registered)
		return;
	registered = 1;
	shutdown_registration.NotificationRoutine = shutdown_notification;
	shutdown_registration.Priority = 100;
	HalRegisterShutdownNotification(&shutdown_registration, TRUE);
}

/* a restart that is meant: without the report above, its 20 seconds and its use of the device, which the render
thread may be using (the remote EXIT comes from the log's thread) */
void nx_shutdown_expected(void)
{
	if (shutdown_registration.NotificationRoutine)
		HalRegisterShutdownNotification(&shutdown_registration, FALSE);
	shutdown_registration.NotificationRoutine = NULL;
}

/* ---------- the start-up, before the game's static constructors

The game is C++ with thousands of static constructors, which nxdk runs from
its start-up thread before main, in the order of the table between its
__xc_a and __xc_z (pdclib's crt_initializers.c; the linker sorts the
.CRT$XC* sections by name). This start-up's entry sits in .CRT$XCB, ahead
of every ordinary constructor (.CRT$XCU): it brings up the screen and the
console layer, then runs all the other constructors itself, inside the
exception frame, so a fault in one is reported with its number and
address (halo3.map names it), and each one's start goes to the log, so a
hang points at one too.

It then never returns to nxdk's loop, which would run every constructor a
second time: it calls main itself and exits with its result, which is all
nxdk's start-up does after the loop. (The table is in the executable's
read-only data, so its entries cannot simply be cleared; and the physical
memory window at 0x80000000 maps contiguous allocations only, not the
executable's pages: a write through it faulted the seventh test disc.) */

extern crt_function __xc_a[], __xc_z[];

static void early_start(void);
int main(int argc, char **argv);

#pragma comment(linker, "/include:_nx_early_start_entry")
__attribute__((section(".CRT$XCB"), used)) crt_function nx_early_start_entry = early_start;

static void run_constructors(void)
{
	crt_function *entry;
	unsigned long count = 0;
	char text[96];

	/* MAP CHANGE ROOM: the C heap's settings before anything big is taken */
	nx_heap_room(NULL);
	for (entry = __xc_a; entry < __xc_z; entry++)
		if (*entry && entry != &nx_early_start_entry)
			count++;
	constructor_count = count;
	snprintf(text, sizeof(text), "halo3-xbox: running the %lu static constructors (table %08lx-%08lx)\n", count,
		(unsigned long)__xc_a, (unsigned long)__xc_z);
	nx_print(text);
	count = 0;
	for (entry = __xc_a; entry < __xc_z; entry++)
	{
		crt_function function = *entry;

		if (!function || entry == &nx_early_start_entry)
			continue;
		constructor_number = ++count;
		constructor_running = function;
		snprintf(text, sizeof(text), "ctor %lu %08lx\n", count, (unsigned long)function);
		nx_log_quiet(text);
		function();
		if (count % 500 == 0)
		{
			snprintf(text, sizeof(text), "halo3-xbox:   %lu of %lu static constructors ran\n", count, constructor_count);
			nx_print(text);
		}
	}
	constructor_running = NULL;
	snprintf(text, sizeof(text), "halo3-xbox: %lu static constructors ran\n", count);
	nx_print(text);
}

/* The first addresses of the executable's code on the calling thread's
stack, innermost first: who called, for a log line. The game keeps no frame
pointers, so this is every stack word that points into the code (a few may
be stale); halo3.map names them. */
void nx_stack_addresses(char *text, unsigned long size, int count)
{
	const unsigned long *cursor = (const unsigned long *)__builtin_frame_address(0);
	const unsigned long *top = (const unsigned long *)KeGetCurrentThread()->StackBase;
	unsigned long previous = 0;
	int found = 0;

	if (!size)
		return;
	text[0] = 0;
	for (; cursor < top && found < count; cursor++)
	{
		const unsigned long value = *cursor;

		if (value >= code_begin && value < code_end && value != previous)
		{
			snprintf(text + strlen(text), size - strlen(text), " %08lx", value);
			previous = value;
			found++;
		}
	}
}

/* ---------- the watchdog

A thread that stops without a fault says nothing: it waits on something
that never comes, or spins. Every five seconds this thread, above the
game's priority, looks at the game's main thread: when it has made no
traced Win32 call since the last look, it logs the last one and the
addresses of the executable's code found on that thread's stack, from where
the kernel saved it (its KernelStack) up to its base: the return addresses
of what it is in, innermost first (with some stale ones among them;
halo3.map names them). A thread that still makes calls gets a line every
thirty seconds. */

static PKTHREAD watched_thread;
static volatile int watchdog_silent;

void nx_watchdog_quiet(void)
{
	watchdog_silent = 1;
}

static void watchdog_report(unsigned long quiet_seconds, unsigned long calls)
{
	const unsigned long *cursor = (const unsigned long *)watched_thread->KernelStack;
	const unsigned long *top = (const unsigned long *)watched_thread->StackBase;
	unsigned long previous = 0;
	char text[320];
	int found = 0;

	snprintf(text, sizeof(text), "halo3-xbox: watchdog: the game's main thread: %lu s without a Win32 call (%lu so far, the last %s); "
		"on its stack:", quiet_seconds, calls, platform_last_call());
	if ((unsigned long)cursor < (unsigned long)watched_thread->StackLimit || cursor >= top)
		cursor = top;
	for (; cursor < top && found < 20; cursor++)
	{
		const unsigned long value = *cursor;

		if (value >= code_begin && value < code_end && value != previous)
		{
			snprintf(text + strlen(text), sizeof(text) - strlen(text), " %08lx", value);
			previous = value;
			found++;
		}
	}
	strcat(text, found ? "\n" : " nothing of the executable's\n");
	nx_print(text);
	nx_log_flush();
}

static unsigned long __stdcall watchdog_thread(void *parameter)
{
	unsigned long last_calls = platform_call_count(), quiet = 0, since_line = 0;

	(void)parameter;
	for (;;)
	{
		unsigned long calls;

		Sleep(5000);
		if (watchdog_silent)
			continue;
		/* the places of misaligned SSE accesses the fix-up did since the last look */
		sse_fixup_log();
		calls = platform_call_count();
		since_line += 5;
		if (calls == last_calls)
		{
			quiet += 5;
			/* at 5, 10 and 20 seconds, then every minute */
			if (quiet == 5 || quiet == 10 || quiet == 20 || quiet % 60 == 0)
			{
				watchdog_report(quiet, calls);
				since_line = 0;
			}
		}
		else
		{
			quiet = 0;
			if (since_line >= 30)
			{
				char text[160];

				snprintf(text, sizeof(text), "halo3-xbox: watchdog: running: %lu Win32 calls so far, the last %s\n", calls,
					platform_last_call());
				nx_print(text);
				nx_report_memory("now");
				{
					/* what the game's own pools hold (nx_kernel.c) */
					extern void xbox_game_memory_report(void);

					xbox_game_memory_report();
				}
				since_line = 0;
			}
		}
		last_calls = calls;
	}
	return 0;
}

static void watchdog_start(void)
{
	HANDLE thread;

	watched_thread = KeGetCurrentThread();
	thread = nx_create_thread(32 * 1024, watchdog_thread, NULL, 0, NULL);
	if (thread)
		SetThreadPriority(thread, THREAD_PRIORITY_ABOVE_NORMAL);
}

static void early_start(void)
{
	struct exception_frame frame;

#ifdef NX_CONTROL_HELLO
	/* Control D (cmake -DHALO3_XBOX_CONTROL=ON; port/xbox/tests): the whole
	executable, but its first act is nxdk's hello sample and nothing of the
	console layer's or the game's runs. Text here with none from the normal
	build means the console layer's start-up is at fault; none here either
	means the executable itself (its size, sections, what the link put under
	nxdk's code) is. */
	{
		LARGE_INTEGER two_seconds;
		int count = 0;

		XVideoSetMode(640, 480, 32, REFRESH_DEFAULT);
		two_seconds.QuadPart = -20000000;
		for (;;)
		{
			debugPrint("control D: hello from the Halo 3 executable (%d)\n", count++);
			KeDelayExecutionThread(KernelMode, FALSE, &two_seconds);
		}
	}
#endif

	/* the frame before anything else: a fault from here on is reported, in
	squares even before there is a text screen (the handler sets the plain
	video mode itself) */
	PUSH_EXCEPTION_FRAME(frame);
	/* the screen before anything prints */
	nx_startup_screen();
	nx_mark(NX_MARK_ENTERED);
	find_code_range();
	register_shutdown_notification();
	nx_startup();
	/* start the watchdog before any risky self-test, GPU init, or static constructor */
	watchdog_start();
	nx_log_breadcrumb("sse_fixup init");
	/* (after the settings: nx_startup reads them) */
	sse_fixup_self_test();
	nx_log_breadcrumb("renderer configure");
	nx_renderer_configure();
	nx_log_breadcrumb("gpu/renderer selftests");
	/* the NV2A's first frames and the renderer's test screen (both off by default) */
	nx_gpu_selftest();
	nx_renderer_selftest();
	/* (the tests showed the console from this thread; the game draws from its render thread) */
	if (nx_gpu_started())
		nx_gpu_release_console();
	nx_log_breadcrumb("profiler & stall watch");
	nx_profile_code_range(code_begin, code_end);
	xbox_stall_start(code_begin, code_end);
	nx_profile_start();
	nx_log_breadcrumb("static constructors");
	run_constructors();
	nx_mark(NX_MARK_CONSTRUCTORS);
	nx_log_breadcrumb("entering main");
	POP_EXCEPTION_FRAME(frame);
	/* Never return to CRT __cinit() loop (it would run every constructor a second time). */
	exit(main(0, NULL));
}

/* ---------- the entry point */

int main(int argc, char **argv)
{
	struct exception_frame frame;
	int result;

	(void)argc;
	(void)argv;
	/* (both done already by early_start; here in case the table moved it) */
	nx_startup();
	register_shutdown_notification();
	PUSH_EXCEPTION_FRAME(frame);
	nx_mark(NX_MARK_MAIN);
	nx_log_breadcrumb("entering halo3_shell_main");
	nx_log_set_boot_mode(0);
	result = halo3_shell_main();
	POP_EXCEPTION_FRAME(frame);
	return result;
}

/* ---------- threads */

struct thread_start
{
	unsigned long (__stdcall *routine)(void *);
	void *parameter;
};

static DWORD WINAPI thread_trampoline(LPVOID parameter)
{
	struct thread_start start = *(struct thread_start *)parameter;
	struct exception_frame frame;
	unsigned long result;

	free(parameter);
	PUSH_EXCEPTION_FRAME(frame);
	result = start.routine(start.parameter);
	POP_EXCEPTION_FRAME(frame);
	return result;
}

void *nx_create_thread(unsigned long stack_size, unsigned long (__stdcall *routine)(void *), void *parameter,
	unsigned long flags, unsigned long *thread_id)
{
	struct thread_start *start = malloc(sizeof(*start));
	HANDLE thread;

	if (!start)
		return NULL;
	start->routine = routine;
	start->parameter = parameter;
	thread = CreateThread(NULL, stack_size, thread_trampoline, start, flags, (LPDWORD)thread_id);
	if (!thread)
		free(start);
	return thread;
}
