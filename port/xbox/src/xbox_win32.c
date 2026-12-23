/*
XBOX_WIN32.C

The game's Win32-style kernel calls that nxdk does not answer as the game
means them, after upstream's Windows layer (port/sdk/kernel/win32_windows.c).

The game is compiled with __stdcall removed (port/build/CMakeLists.txt), so
its Win32 calls are cdecl and most of them bind straight to nxdk's Win32
subset (cdecl too). What is here:
  - the calls that take a path: the game names the 360's drives (game:\,
    cache:, ...), which upstream's storage layer turns into console paths
    (port/sdk/kernel/storage.c over xbox_storage.c). The Xbox build compiles
    the game, the SDK files and the shared runtime with these names renamed
    to port_xbox_* (port/xbox/build/xbox.cmake), so the wrappers here can call
    nxdk's own;
  - ReadFile and WriteFile, which pass the OVERLAPPED to the kernel as the
    completion context as Windows does (nxdk passes none), so a file tied to
    a completion port reports there, and which run upstream's map header
    hooks (port/sdk/kernel/map_swap.h);
  - I/O completion ports over the kernel's own (NtCreateIoCompletion and
    FileCompletionInformation): the cache-file bulk reader waits on one;
  - fibers (the tag-resource pager runs its streams on 32 KB fibers);
  - the calls nxdk lacks: heaps, critical sections under their kernel names,
    interlocked lists, semaphores, physical memory, XMem*, memory status.
Names the game calls under a Win32 name nxdk's headers declare differently
are defined through an assembler label (GAME_NAME) beside a C name of their
own.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nx.h"
#include "xbox_memory.h"
#include "../../sdk/kernel/storage.h"
#include "../../sdk/kernel/map_swap.h"

/* a cdecl name the game links to (i386 adds one underscore) */
#define GAME_NAME(name) __asm__("_" #name)

#define WIN32_ERROR_IO_PENDING 997
#define WIN32_ERROR_INVALID_PARAMETER 87
#define WIN32_WAIT_TIMEOUT 258

static void set_error_from_status(NTSTATUS status)
{
	SetLastError(RtlNtStatusToDosError(status));
}

/* ---------- the last call traced (the crash report names it: nx_crash.c) */

static const char *volatile last_call = "none";
/* how many calls were traced: the watchdog (nx_crash.c) tells a thread that
waits from one that still calls */
static volatile unsigned long call_count;

const char *platform_last_call(void)
{
	return last_call;
}

unsigned long platform_call_count(void)
{
	return call_count;
}

#define TRACE(name) (call_count++, last_call = (name))

/* ---------- files the game could not open to write (a save, a cache file, its saved state): the first few are
logged, the last is kept for the exit screen (nx_kernel.c, nx_crash.c): a start-up that ends in the game's "dirty
disc" halt is usually one of these */

static char failed_file[200];
static unsigned long failed_files;

const char *platform_last_failed_file(void)
{
	return failed_file;
}

static void note_failed_file(const char *name, const char *path, unsigned long error)
{
	snprintf(failed_file, sizeof(failed_file), "%s (as %s): error %lu", name ? name : "(null)", path ? path : "", error);
	if (failed_files++ < 6)
	{
		char text[280];

		snprintf(text, sizeof(text), "halo3-xbox: cannot open for writing %s\n", failed_file);
		nx_print(text);
	}
}

/* ---------- paths */

static int resolve(const char *name, int access, char path[PORT_STORAGE_PATH])
{
	unsigned long error = 0;

	if (!name || !port_storage_path(name, access, path, &error))
	{
		SetLastError(error ? error : WIN32_ERROR_INVALID_PARAMETER);
		return 0;
	}
	return 1;
}

HANDLE port_xbox_CreateFileA(const char *name, DWORD access, DWORD share, void *security, DWORD disposition,
	DWORD flags, HANDLE template_file)
{
	int write_access = (access & GENERIC_WRITE) != 0 || disposition == CREATE_NEW || disposition == CREATE_ALWAYS ||
		disposition == OPEN_ALWAYS || disposition == TRUNCATE_EXISTING;
	char path[PORT_STORAGE_PATH];

	HANDLE handle;

	TRACE("CreateFileA");
	if (!resolve(name, write_access ? PORT_STORAGE_WRITE : PORT_STORAGE_READ, path))
	{
		if (write_access)
			note_failed_file(name, name, GetLastError());
		return INVALID_HANDLE_VALUE;
	}
	handle = CreateFileA(path, access, share, security, disposition, flags, template_file);
	if (handle == INVALID_HANDLE_VALUE && write_access)
	{
		DWORD error = GetLastError();

		note_failed_file(name, path, error);
		SetLastError(error);
	}
	xbox_stall_file_opened(handle, name);
	return handle;
}

DWORD port_xbox_GetFileAttributesA(const char *name)
{
	char path[PORT_STORAGE_PATH];

	TRACE("GetFileAttributesA");
	if (!resolve(name, PORT_STORAGE_READ, path))
		return INVALID_FILE_ATTRIBUTES;
	return GetFileAttributesA(path);
}

BOOL port_xbox_GetFileAttributesExA(const char *name, int level, void *data)
{
	char path[PORT_STORAGE_PATH];

	TRACE("GetFileAttributesExA");
	if (!resolve(name, PORT_STORAGE_READ, path))
		return FALSE;
	return GetFileAttributesExA(path, (GET_FILEEX_INFO_LEVELS)level, data);
}

BOOL port_xbox_SetFileAttributesA(const char *name, DWORD attributes)
{
	char path[PORT_STORAGE_PATH];

	TRACE("SetFileAttributesA");
	if (!resolve(name, PORT_STORAGE_WRITE, path))
		return FALSE;
	return SetFileAttributesA(path, attributes);
}

BOOL port_xbox_CreateDirectoryA(const char *name, void *security)
{
	char path[PORT_STORAGE_PATH];

	TRACE("CreateDirectoryA");
	if (!resolve(name, PORT_STORAGE_WRITE, path))
		return FALSE;
	return CreateDirectoryA(path, security);
}

BOOL port_xbox_RemoveDirectoryA(const char *name)
{
	char path[PORT_STORAGE_PATH];

	TRACE("RemoveDirectoryA");
	if (!resolve(name, PORT_STORAGE_WRITE, path))
		return FALSE;
	return RemoveDirectoryA(path);
}

BOOL port_xbox_DeleteFileA(const char *name)
{
	char path[PORT_STORAGE_PATH];

	TRACE("DeleteFileA");
	if (!resolve(name, PORT_STORAGE_WRITE, path))
		return FALSE;
	return DeleteFileA(path);
}

BOOL port_xbox_MoveFileA(const char *existing, const char *target)
{
	char from[PORT_STORAGE_PATH], to[PORT_STORAGE_PATH];

	TRACE("MoveFileA");
	if (!resolve(existing, PORT_STORAGE_WRITE, from) || !resolve(target, PORT_STORAGE_WRITE, to))
		return FALSE;
	return MoveFileA(from, to);
}

BOOL port_xbox_CopyFileA(const char *existing, const char *target, BOOL fail_if_exists)
{
	char from[PORT_STORAGE_PATH], to[PORT_STORAGE_PATH];

	TRACE("CopyFileA");
	if (!resolve(existing, PORT_STORAGE_READ, from) || !resolve(target, PORT_STORAGE_WRITE, to))
		return FALSE;
	return CopyFileA(from, to, fail_if_exists);
}

HANDLE port_xbox_FindFirstFileA(const char *name, void *data)
{
	char path[PORT_STORAGE_PATH];

	TRACE("FindFirstFileA");
	if (!resolve(name, PORT_STORAGE_READ, path))
		return INVALID_HANDLE_VALUE;
	return FindFirstFileA(path, data);
}

BOOL port_xbox_GetDiskFreeSpaceExA(const char *directory, void *available, void *total, void *free_bytes)
{
	char path[PORT_STORAGE_PATH];

	TRACE("GetDiskFreeSpaceExA");
	if (!resolve(directory ? directory : "d:\\", PORT_STORAGE_READ, path))
		return FALSE;
	return GetDiskFreeSpaceExA(path, available, total, free_bytes);
}

BOOL port_xbox_GetVolumeInformationA(const char *root, char *volume_name, DWORD volume_name_size,
	DWORD *serial_number, DWORD *max_component_length, DWORD *file_system_flags, char *file_system_name,
	DWORD file_system_name_size)
{
	unsigned int error = 0;
	int ok;

	TRACE("GetVolumeInformationA");
	ok = port_volume_information(root, volume_name, volume_name_size, (unsigned int *)serial_number,
		(unsigned int *)max_component_length, (unsigned int *)file_system_flags, file_system_name,
		file_system_name_size, &error);
	SetLastError(error);
	return ok;
}

/* the two classes the game sets (async_helpers.cpp), as upstream gives them:
FileEndOfFileInfo (6) sets the size, FileAllocationInfo (5) grows the file
to the size and never shrinks it */
BOOL port_xbox_SetFileInformationByHandle(HANDLE handle, int info_class, void *info, DWORD bytes)
{
	LARGE_INTEGER size, current;
	FILE_END_OF_FILE_INFORMATION end;
	IO_STATUS_BLOCK io;
	NTSTATUS status;

	TRACE("SetFileInformationByHandle");
	if ((info_class != 5 && info_class != 6) || !info || bytes < 8)
	{
		SetLastError(WIN32_ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	memcpy(&size, info, sizeof(size));
	if (size.QuadPart < 0)
	{
		SetLastError(WIN32_ERROR_INVALID_PARAMETER);
		return FALSE;
	}
	if (info_class == 5)
	{
		if (!GetFileSizeEx(handle, &current))
			return FALSE;
		if (size.QuadPart <= current.QuadPart)
			return TRUE;
	}
	end.EndOfFile = size;
	status = NtSetInformationFile(handle, &io, &end, sizeof(end), FileEndOfFileInformation);
	if (!NT_SUCCESS(status))
	{
		set_error_from_status(status);
		return FALSE;
	}
	return TRUE;
}

BOOL port_xbox_FlushFileBuffers(HANDLE handle)
{
	IO_STATUS_BLOCK io;
	const unsigned long long started = nx_microseconds();
	NTSTATUS status = NtFlushBuffersFile(handle, &io);

	TRACE("FlushFileBuffers");
	xbox_stall_file("FlushFileBuffers", handle, 0, started);
	if (!NT_SUCCESS(status))
	{
		set_error_from_status(status);
		return FALSE;
	}
	return TRUE;
}

/* ---------- reads and writes */

/* the file offset of a header-sized transfer (map_swap.h looks at no other):
the OVERLAPPED's, or the file pointer; ~0 when unknown */
static unsigned long long transfer_offset(HANDLE file, DWORD bytes, const OVERLAPPED *overlapped)
{
	LONG high = 0;
	DWORD low;

	if (bytes != PORT_MAP_SWAP_HEADER_SIZE)
		return ~0ULL;
	if (overlapped)
		return (unsigned long long)overlapped->OffsetHigh << 32 | overlapped->Offset;
	low = SetFilePointer(file, 0, &high, FILE_CURRENT);
	if (low == INVALID_SET_FILE_POINTER && GetLastError() != NO_ERROR)
		return ~0ULL;
	return (unsigned long long)(DWORD)high << 32 | low;
}

/* NtReadFile or NtWriteFile the way kernel32 calls it: with an OVERLAPPED,
asynchronously at its offset with its event, the OVERLAPPED as the
completion port's context (unless the event's low bit says not to);
without one, synchronously at the file pointer */
static BOOL transfer(HANDLE file, void *buffer, DWORD bytes, DWORD *done, OVERLAPPED *overlapped, int write)
{
	NTSTATUS status;
	int kept;

	if (done)
		*done = 0;
	xbox_stall_file_count(file, bytes, write);
	/* IO GUARD (nx_pager.c xbox_pager_io_begin): bytes in the pager's addresses are kept in their frames until the
	drive is done; an overlapped transfer is waited for here (it completes as it would have: the kernel sets its
	event and queues its completion port's packet) */
	kept = xbox_pager_io_begin(buffer, bytes, !write);
	if (overlapped)
	{
		LARGE_INTEGER offset;
		HANDLE event = (HANDLE)((ULONG_PTR)overlapped->hEvent & ~(ULONG_PTR)1);
		void *context = ((ULONG_PTR)overlapped->hEvent & 1) ? NULL : overlapped;

		offset.LowPart = overlapped->Offset;
		offset.HighPart = (LONG)overlapped->OffsetHigh;
		overlapped->Internal = (ULONG_PTR)STATUS_PENDING;
		overlapped->InternalHigh = 0;
		if (write)
			status = NtWriteFile(file, event, NULL, context, (PIO_STATUS_BLOCK)&overlapped->Internal, buffer, bytes,
				&offset);
		else
		{
			status = NtReadFile(file, event, NULL, context, (PIO_STATUS_BLOCK)&overlapped->Internal, buffer, bytes,
				&offset);
			/* (the drive writes the bytes without the page tables seeing it: nx_kernel.c xbox_mirror_copy) */
			xbox_mirror_note_read(buffer, bytes, status == STATUS_PENDING);
		}
		if (kept)
		{
			if (status == STATUS_PENDING)
				xbox_pager_io_wait((volatile long *)&overlapped->Internal);
			xbox_pager_io_end(buffer, bytes, !write);
		}
		if (status == STATUS_PENDING)
		{
			SetLastError(WIN32_ERROR_IO_PENDING);
			return FALSE;
		}
		if (NT_SUCCESS(status))
		{
			if (done)
				*done = (DWORD)overlapped->InternalHigh;
			return TRUE;
		}
		if (status == STATUS_END_OF_FILE && !write)
			return TRUE;
		set_error_from_status(status);
		return FALSE;
	}
	{
		IO_STATUS_BLOCK io;

		if (write)
			status = NtWriteFile(file, NULL, NULL, NULL, &io, buffer, bytes, NULL);
		else
			status = NtReadFile(file, NULL, NULL, NULL, &io, buffer, bytes, NULL);
		if (status == STATUS_PENDING)
		{
			NtWaitForSingleObject(file, FALSE, NULL);
			status = io.Status;
		}
		if (kept)
			xbox_pager_io_end(buffer, bytes, !write);
		if (!write)
			xbox_mirror_note_read(buffer, bytes, 0);
		if (NT_SUCCESS(status))
		{
			if (done)
				*done = (DWORD)io.Information;
			return TRUE;
		}
		if (status == STATUS_END_OF_FILE && !write)
			return TRUE;
		set_error_from_status(status);
		return FALSE;
	}
}

BOOL port_xbox_ReadFile(HANDLE file, void *buffer, DWORD bytes, DWORD *read, OVERLAPPED *overlapped)
{
	unsigned long long offset;
	DWORD done = 0;
	BOOL ok;

	TRACE("ReadFile");
	offset = transfer_offset(file, bytes, overlapped);
	{
		const unsigned long long started = nx_microseconds();
		DWORD error;

		ok = transfer(file, buffer, bytes, &done, overlapped, 0);
		error = GetLastError();
		xbox_stall_file(overlapped ? "ReadFile (started)" : "ReadFile", file, bytes, started);
		SetLastError(error);
	}
	if (read)
		*read = done;
	/* completed now (a pending overlapped read is not seen, map_swap.h):
	cache-file headers arrive in host order */
	if (ok)
		port_map_swap_after_read(buffer, bytes, done, offset);
	return ok;
}

BOOL port_xbox_WriteFile(HANDLE file, const void *buffer, DWORD bytes, DWORD *written, OVERLAPPED *overlapped)
{
	unsigned char scratch[PORT_MAP_SWAP_HEADER_SIZE];
	const void *source = buffer;

	TRACE("WriteFile");
	/* cache-file headers leave in disk order; an overlapped write may finish
	after this returns, so it goes as it is */
	if (bytes == PORT_MAP_SWAP_HEADER_SIZE && !overlapped)
		source = port_map_swap_before_write(buffer, bytes, transfer_offset(file, bytes, NULL), scratch);
	{
		const unsigned long long started = nx_microseconds();
		const BOOL ok = transfer(file, (void *)source, bytes, written, overlapped, 1);
		const DWORD error = GetLastError();

		xbox_stall_file(overlapped ? "WriteFile (started)" : "WriteFile", file, bytes, started);
		SetLastError(error);
		return ok;
	}
}

/* a read or write at an offset that is done when this returns (upstream's
xapi_io.c builds the asynchronous XAPI calls on it); a Win32 error code */
unsigned int port_file_transfer_at(void *file, void *buffer, unsigned int bytes, unsigned long long offset, int write,
	unsigned int *done)
{
	OVERLAPPED overlapped;
	HANDLE event;
	DWORD transferred = 0;
	DWORD error = 0;

	*done = 0;
	event = CreateEventA(NULL, TRUE, FALSE, NULL);
	if (!event)
		return GetLastError();
	memset(&overlapped, 0, sizeof(overlapped));
	overlapped.Offset = (DWORD)offset;
	overlapped.OffsetHigh = (DWORD)(offset >> 32);
	/* the low bit: no completion port packet for this one */
	overlapped.hEvent = (HANDLE)((ULONG_PTR)event | 1);
	if (!transfer(file, buffer, bytes, &transferred, &overlapped, write))
	{
		error = GetLastError();
		if (error == WIN32_ERROR_IO_PENDING)
		{
			WaitForSingleObject(event, INFINITE);
			error = NT_SUCCESS((NTSTATUS)overlapped.Internal) ? 0 : RtlNtStatusToDosError((NTSTATUS)overlapped.Internal);
			if ((NTSTATUS)overlapped.Internal == STATUS_END_OF_FILE)
				error = 0;
			transferred = (DWORD)overlapped.InternalHigh;
		}
	}
	CloseHandle(event);
	*done = transferred;
	return error;
}

/* ---------- completion ports */

HANDLE xbox_CreateIoCompletionPort(HANDLE file, HANDLE existing, ULONG_PTR key, DWORD threads)
	GAME_NAME(CreateIoCompletionPort);
HANDLE xbox_CreateIoCompletionPort(HANDLE file, HANDLE existing, ULONG_PTR key, DWORD threads)
{
	HANDLE port = existing;
	NTSTATUS status;

	TRACE("CreateIoCompletionPort");
	if (!port)
	{
		status = NtCreateIoCompletion(&port, 0x1F0003 /* IO_COMPLETION_ALL_ACCESS */, NULL, threads);
		if (!NT_SUCCESS(status))
		{
			set_error_from_status(status);
			return NULL;
		}
	}
	if (file != INVALID_HANDLE_VALUE && file)
	{
		FILE_COMPLETION_INFORMATION completion;
		IO_STATUS_BLOCK io;

		completion.Port = port;
		completion.Key = (PVOID)key;
		status = NtSetInformationFile(file, &io, &completion, sizeof(completion), FileCompletionInformation);
		if (!NT_SUCCESS(status))
		{
			if (!existing)
				NtClose(port);
			set_error_from_status(status);
			return NULL;
		}
	}
	return port;
}

BOOL xbox_GetQueuedCompletionStatus(HANDLE port, DWORD *bytes, ULONG_PTR *key, OVERLAPPED **overlapped,
	DWORD milliseconds) GAME_NAME(GetQueuedCompletionStatus);
BOOL xbox_GetQueuedCompletionStatus(HANDLE port, DWORD *bytes, ULONG_PTR *key, OVERLAPPED **overlapped,
	DWORD milliseconds)
{
	LARGE_INTEGER timeout, *wait = NULL;
	PVOID key_context = NULL, apc_context = NULL;
	IO_STATUS_BLOCK io;
	NTSTATUS status;

	TRACE("GetQueuedCompletionStatus");
	if (milliseconds != INFINITE)
	{
		timeout.QuadPart = -(LONGLONG)milliseconds * 10000;
		wait = &timeout;
	}
	io.Status = 0;
	io.Information = 0;
	status = NtRemoveIoCompletion(port, &key_context, &apc_context, &io, wait);
	if (status == STATUS_TIMEOUT || !NT_SUCCESS(status))
	{
		*overlapped = NULL;
		if (status == STATUS_TIMEOUT)
			SetLastError(WIN32_WAIT_TIMEOUT);
		else
			set_error_from_status(status);
		return FALSE;
	}
	*key = (ULONG_PTR)key_context;
	*overlapped = (OVERLAPPED *)apc_context;
	*bytes = (DWORD)io.Information;
	if (!NT_SUCCESS(io.Status))
	{
		set_error_from_status(io.Status);
		return FALSE;
	}
	return TRUE;
}

/* ---------- fibers

A fiber is its own stack and the registers a call keeps (ebx, esi, edi,
ebp), switched by fiber_switch. The thread's exception list (fs:[0], the
kernel's structured exception chain) is swapped with it. The stack bounds
in the processor's record are not: the kernel restores them from the thread
at every thread switch. The record's first field is the fiber's data, as
GetFiberData reads it. */

struct fiber
{
	void *parameter;
	void *stack_pointer;
	void *exception_list;
	void (*start)(void *);
	void *allocation;
	int is_thread;
	unsigned long stack_size;
};

static __declspec(thread) struct fiber *current_fiber;

/* The C runtime's stack check, which every function with more than a page
of locals calls: nxdk's compares the stack pointer with the thread's stack
alone, so the first such function on a fiber's stack (the resource pager's
decompressor, on the retail menu's first page) was "Stack overflow caught!"
and a non-continuable exception. This one takes its place in the link and
knows a fiber's stack by its own bounds; a stack that is neither is left
alone. */
void _xlibc_check_stack(DWORD requested_size, DWORD stack_ptr)
{
	PKTHREAD thread = KeGetCurrentThread();
	DWORD limit = (DWORD)thread->StackLimit;

	if (stack_ptr < limit || stack_ptr > (DWORD)thread->StackBase)
	{
		const struct fiber *fiber = current_fiber;

		if (!fiber || !fiber->allocation)
			return;
		limit = (DWORD)fiber->allocation;
		if (stack_ptr < limit || stack_ptr > limit + fiber->stack_size)
			return;
	}
	if (requested_size >= stack_ptr || stack_ptr - requested_size < limit)
	{
		char text[160];

		snprintf(text, sizeof(text), "halo3-xbox: STACK OVERFLOW: %lu bytes asked at stack pointer %08lx, the stack's limit is %08lx\n",
			(unsigned long)requested_size, (unsigned long)stack_ptr, (unsigned long)limit);
		nx_print(text);
		RaiseException(EXCEPTION_STACK_OVERFLOW, EXCEPTION_NONCONTINUABLE, 0, NULL);
	}
}

/* (build 94) __chkstk in place of nxdk's chkstk.obj, which called the check above every time, through two pushes of
every register: some 45 instructions, a percent of a thread's time at the game's rate of large locals. EAX is the size
asked for; ESP comes back lowered by it, every register as it was (EAX too, as nxdk's leaves it). Where the stack
pointer is in the running thread's stack and stays above its limit, which is what the check looks for, it is done
in registers; anything else (a fiber's stack, an overflow, a size under 16, whose saved registers would lie below the
new stack pointer) takes nxdk's own way through the check. KTHREAD's StackBase and StackLimit are at 0x1c and 0x20. */
_Static_assert(offsetof(KTHREAD, StackBase) == 0x1c && offsetof(KTHREAD, StackLimit) == 0x20, "KTHREAD's stack bounds moved");
#ifndef HALO3_RXDK
__attribute__((naked)) void _chkstk(void)
{
	__asm__ __volatile__(
		"pushl %edx\n\t"
		"pushl %ecx\n\t"
		"leal 12(%esp), %ecx\n\t" /* the caller's stack pointer */
		"movl %fs:0x28, %edx\n\t" /* the running thread */
		"cmpl $16, %eax\n\t"
		"jb 1f\n\t"
		"cmpl 0x1c(%edx), %ecx\n\t"
		"ja 1f\n\t"
		"subl %eax, %ecx\n\t"
		"jb 1f\n\t"
		"cmpl 0x20(%edx), %ecx\n\t"
		"jb 1f\n\t"
		"movl %ecx, %esp\n\t"
		"movl -8(%esp,%eax), %edx\n\t"
		"movl -12(%esp,%eax), %ecx\n\t"
		"pushl -4(%esp,%eax)\n\t"
		"ret\n"
		"1:\n\t"
		"popl %ecx\n\t"
		"popl %edx\n\t"
		"pushl %ecx\n\t"
		"leal 8(%esp), %ecx\n\t"
		"pushl %ecx\n\t"
		"pushl %eax\n\t"
		"pushl %edx\n\t"
		"pushl %ecx\n\t"
		"pushl %eax\n\t"
		"call __xlibc_check_stack\n\t"
		"addl $8, %esp\n\t"
		"popl %edx\n\t"
		"popl %eax\n\t"
		"popl %ecx\n\t"
		"subl %eax, %ecx\n\t"
		"leal 4(%esp), %eax\n\t"
		"movl %ecx, %esp\n\t"
		"movl -4(%eax), %ecx\n\t"
		"pushl (%eax)\n\t"
		"subl %esp, %eax\n\t"
		"ret\n\t");
}
#endif /* HALO3_RXDK */

/* saves the kept registers and the stack pointer to *save, loads target's */
__attribute__((naked)) static void fiber_switch(void **save, void *target)
{
	__asm__ __volatile__(
		"movl 4(%esp), %eax\n\t"
		"movl 8(%esp), %edx\n\t"
		"pushl %ebp\n\t"
		"pushl %ebx\n\t"
		"pushl %esi\n\t"
		"pushl %edi\n\t"
		"movl %esp, (%eax)\n\t"
		"movl %edx, %esp\n\t"
		"popl %edi\n\t"
		"popl %esi\n\t"
		"popl %ebx\n\t"
		"popl %ebp\n\t"
		"ret\n\t");
}

static void *read_exception_list(void)
{
	void *list;

	__asm__ __volatile__("movl %%fs:0, %0" : "=r"(list));
	return list;
}

static void write_exception_list(void *list)
{
	__asm__ __volatile__("movl %0, %%fs:0" : : "r"(list) : "memory");
}

/* where a new fiber starts: fiber_switch returns here with the fiber as the
argument of this frame */
static void fiber_entry(struct fiber *fiber)
{
	fiber->start(fiber->parameter);
	/* a fiber's routine that returns ends its thread, as on Windows */
	ExitThread(0);
}

/* MAP CHANGE ROOM: fiber stacks are kept for the next fiber instead of going back to the C heap. The resource
pager makes its 32 KB decoder fiber again at every map's load (tag_resource_paging_fiber_initialize: DeleteFiber, then
CreateFiber); with the heap cut up and the kernel's memory nearly gone (a console of 64 MB going back to the main
menu, build 70), the new stack's malloc failed, CreateFiber returned NULL, the game went on without its fiber and
the access violation followed in submit_indirect_async_read. The first fiber's stack comes with a spare while there
is room, and a CreateFiber without memory says so in the log. */
#define FIBER_STACKS_KEPT 4
static void *fiber_stack_kept[FIBER_STACKS_KEPT];
static unsigned long fiber_stack_kept_size[FIBER_STACKS_KEPT];
static volatile long fiber_stack_lock;
static int fiber_stack_spare_made;

static void fiber_stacks_lock(void)
{
	unsigned spins = 0;

	/* AUDIT 72: NtYieldExecution lets only threads of the same or a higher priority run: a holder of lower
	priority runs only if the waiter sleeps */
	while (__sync_lock_test_and_set(&fiber_stack_lock, 1))
	{
		if (++spins >= 8)
		{
			LARGE_INTEGER one_ms;

			spins = 0;
			one_ms.QuadPart = -10000;
			KeDelayExecutionThread(KernelMode, FALSE, &one_ms);
		}
		else
			NtYieldExecution();
	}
}

static void fiber_stacks_unlock(void)
{
	__sync_lock_release(&fiber_stack_lock);
}

/* the smallest kept stack of at least size bytes, else a new one */
static void *fiber_stack_take(unsigned long size, unsigned long *given)
{
	int index, best = -1;

	fiber_stacks_lock();
	for (index = 0; index < FIBER_STACKS_KEPT; index++)
		if (fiber_stack_kept[index] && fiber_stack_kept_size[index] >= size &&
			(best < 0 || fiber_stack_kept_size[index] < fiber_stack_kept_size[best]))
			best = index;
	if (best >= 0)
	{
		void *memory = fiber_stack_kept[best];

		*given = fiber_stack_kept_size[best];
		fiber_stack_kept[best] = NULL;
		fiber_stacks_unlock();
		return memory;
	}
	fiber_stacks_unlock();
	*given = size;
	return malloc(size);
}

static void fiber_stack_give(void *memory, unsigned long size)
{
	int index;

	if (!memory)
		return;
	fiber_stacks_lock();
	for (index = 0; index < FIBER_STACKS_KEPT; index++)
		if (!fiber_stack_kept[index])
		{
			fiber_stack_kept[index] = memory;
			fiber_stack_kept_size[index] = size;
			fiber_stacks_unlock();
			return;
		}
	fiber_stacks_unlock();
	free(memory);
}

static void fiber_no_memory(const char *what, unsigned long bytes)
{
	char text[160];

	snprintf(text, sizeof(text), "halo3-xbox: CreateFiber: NO MEMORY for %s (%lu bytes): the fiber is not made\n", what,
		bytes);
	nx_print(text);
	nx_report_memory("now");
}

void *xbox_ConvertThreadToFiber(void *parameter) GAME_NAME(ConvertThreadToFiber);
void *xbox_ConvertThreadToFiber(void *parameter)
{
	struct fiber *fiber;

	TRACE("ConvertThreadToFiber");
	if (current_fiber)
		return current_fiber;
	fiber = calloc(1, sizeof(*fiber));
	if (!fiber)
		return NULL;
	fiber->parameter = parameter;
	fiber->is_thread = 1;
	current_fiber = fiber;
	return fiber;
}

void *xbox_CreateFiber(SIZE_T stack_size, void (*start)(void *), void *parameter) GAME_NAME(CreateFiber);
void *xbox_CreateFiber(SIZE_T stack_size, void (*start)(void *), void *parameter)
{
	struct fiber *fiber;
	unsigned long *stack;
	unsigned long given;

	TRACE("CreateFiber");
	if (stack_size < 0x4000)
		stack_size = 0x4000;
	stack_size = (stack_size + 15) & ~(SIZE_T)15;
	fiber = calloc(1, sizeof(*fiber));
	if (!fiber)
	{
		fiber_no_memory("the fiber", (unsigned long)sizeof(*fiber));
		return NULL;
	}
	/* MAP CHANGE ROOM: a kept stack if there is one (it may be bigger) */
	fiber->allocation = fiber_stack_take((unsigned long)stack_size, &given);
	if (!fiber->allocation)
	{
		fiber_no_memory("its stack", (unsigned long)stack_size);
		free(fiber);
		return NULL;
	}
	stack_size = given;
	if (!fiber_stack_spare_made && stack_size <= 0x10000)
	{
		fiber_stack_spare_made = 1;
		fiber_stack_give(malloc(stack_size), (unsigned long)stack_size);
	}
	fiber->parameter = parameter;
	fiber->start = start;
	fiber->stack_size = stack_size;
	/* the end of the exception chain */
	fiber->exception_list = (void *)-1;
	/* the stack fiber_switch pops: edi, esi, ebx, ebp, then it returns to
	fiber_entry, whose frame has a return address and the fiber */
	stack = (unsigned long *)((char *)fiber->allocation + stack_size);
	*--stack = (unsigned long)fiber;
	*--stack = 0;
	*--stack = (unsigned long)fiber_entry;
	*--stack = 0; /* ebp */
	*--stack = 0; /* ebx */
	*--stack = 0; /* esi */
	*--stack = 0; /* edi */
	fiber->stack_pointer = stack;
	return fiber;
}

void xbox_SwitchToFiber(void *target) GAME_NAME(SwitchToFiber);
void xbox_SwitchToFiber(void *target)
{
	struct fiber *from = current_fiber;
	struct fiber *to = target;

	if (!from || !to || from == to)
		return;
	from->exception_list = read_exception_list();
	current_fiber = to;
	write_exception_list(to->exception_list);
	fiber_switch(&from->stack_pointer, to->stack_pointer);
}

void xbox_DeleteFiber(void *target) GAME_NAME(DeleteFiber);
void xbox_DeleteFiber(void *target)
{
	struct fiber *fiber = target;

	TRACE("DeleteFiber");
	if (!fiber)
		return;
	if (fiber == current_fiber)
		ExitThread(0);
	/* MAP CHANGE ROOM: the stack is kept for the next fiber */
	fiber_stack_give(fiber->allocation, fiber->stack_size);
	free(fiber);
}

void *xbox_GetCurrentFiber(void) GAME_NAME(GetCurrentFiber);
void *xbox_GetCurrentFiber(void)
{
	return current_fiber;
}

/* ---------- heaps (the process heap is the C library's) */

HANDLE xbox_GetProcessHeap(void) GAME_NAME(GetProcessHeap);
HANDLE xbox_GetProcessHeap(void)
{
	return (HANDLE)1;
}

void *xbox_RtlAllocateHeap(HANDLE heap, DWORD flags, SIZE_T bytes) GAME_NAME(RtlAllocateHeap);
void *xbox_RtlAllocateHeap(HANDLE heap, DWORD flags, SIZE_T bytes)
{
	(void)heap;
	if (!bytes)
		bytes = 1;
	return (flags & 0x8 /* HEAP_ZERO_MEMORY */) ? calloc(1, bytes) : malloc(bytes);
}

BOOL xbox_RtlFreeHeap(HANDLE heap, DWORD flags, void *memory) GAME_NAME(RtlFreeHeap);
BOOL xbox_RtlFreeHeap(HANDLE heap, DWORD flags, void *memory)
{
	(void)heap;
	(void)flags;
	free(memory);
	return TRUE;
}

/* ---------- critical sections: the game calls the kernel's names as cdecl;
the console's RTL_CRITICAL_SECTION is 28 bytes, as the 360's */

void xbox_RtlInitializeCriticalSection(void *section) GAME_NAME(RtlInitializeCriticalSection);
void xbox_RtlInitializeCriticalSection(void *section)
{
	RtlInitializeCriticalSection(section);
}

void xbox_RtlInitializeCriticalSectionAndSpinCount(void *section, DWORD spin)
	GAME_NAME(RtlInitializeCriticalSectionAndSpinCount);
void xbox_RtlInitializeCriticalSectionAndSpinCount(void *section, DWORD spin)
{
	(void)spin;
	RtlInitializeCriticalSection(section);
}

void xbox_RtlEnterCriticalSection(void *section) GAME_NAME(RtlEnterCriticalSection);
void xbox_RtlEnterCriticalSection(void *section)
{
	RtlEnterCriticalSection(section);
}

void xbox_RtlLeaveCriticalSection(void *section) GAME_NAME(RtlLeaveCriticalSection);
void xbox_RtlLeaveCriticalSection(void *section)
{
	RtlLeaveCriticalSection(section);
}

BOOL xbox_RtlTryEnterCriticalSection(void *section) GAME_NAME(RtlTryEnterCriticalSection);
BOOL xbox_RtlTryEnterCriticalSection(void *section)
{
	return RtlTryEnterCriticalSection(section);
}

void xbox_RtlSetLastNTError(NTSTATUS status) GAME_NAME(RtlSetLastNTError);
void xbox_RtlSetLastNTError(NTSTATUS status)
{
	set_error_from_status(status);
}

/* ---------- interlocked singly linked lists (x86's SLIST_HEADER: the first
entry, a depth and a sequence, swapped as one quadword) */

struct list_entry
{
	struct list_entry *next;
};

void *xbox_InterlockedPushEntrySList(void *head, void *entry) GAME_NAME(InterlockedPushEntrySList);
void *xbox_InterlockedPushEntrySList(void *head, void *entry)
{
	volatile unsigned long long *header = head;
	unsigned long long old_value, new_value;

	do
	{
		old_value = *header;
		((struct list_entry *)entry)->next = (struct list_entry *)(unsigned long)old_value;
		new_value = (unsigned long)entry | (((old_value >> 32) + 1) & 0xffffULL) << 32 |
			(((old_value >> 48) + 1) & 0xffffULL) << 48;
	} while (__sync_val_compare_and_swap(header, old_value, new_value) != old_value);
	return (void *)(unsigned long)old_value;
}

void *xbox_InterlockedPopEntrySList(void *head) GAME_NAME(InterlockedPopEntrySList);
void *xbox_InterlockedPopEntrySList(void *head)
{
	volatile unsigned long long *header = head;
	unsigned long long old_value, new_value;
	struct list_entry *first;

	do
	{
		old_value = *header;
		first = (struct list_entry *)(unsigned long)old_value;
		if (!first)
			return NULL;
		new_value = (unsigned long)first->next | (((old_value >> 32) - 1) & 0xffffULL) << 32 |
			(((old_value >> 48) + 1) & 0xffffULL) << 48;
	} while (__sync_val_compare_and_swap(header, old_value, new_value) != old_value);
	return first;
}

void *xbox_InterlockedFlushSList(void *head) GAME_NAME(InterlockedFlushSList);
void *xbox_InterlockedFlushSList(void *head)
{
	volatile unsigned long long *header = head;
	unsigned long long old_value, new_value;

	do
	{
		old_value = *header;
		if (!(unsigned long)old_value)
			return NULL;
		new_value = (((old_value >> 48) + 1) & 0xffffULL) << 48;
	} while (__sync_val_compare_and_swap(header, old_value, new_value) != old_value);
	return (void *)(unsigned long)old_value;
}

unsigned short xbox_QueryDepthSList(void *head) GAME_NAME(QueryDepthSList);
unsigned short xbox_QueryDepthSList(void *head)
{
	return (unsigned short)(*(volatile unsigned long long *)head >> 32);
}

/* ---------- semaphores, debug output, threads */

HANDLE xbox_CreateSemaphoreA(void *security, LONG initial, LONG maximum, const char *name)
	GAME_NAME(CreateSemaphoreA);
HANDLE xbox_CreateSemaphoreA(void *security, LONG initial, LONG maximum, const char *name)
{
	HANDLE semaphore = NULL;
	NTSTATUS status;

	(void)security;
	(void)name;
	status = NtCreateSemaphore(&semaphore, NULL, initial, maximum);
	if (!NT_SUCCESS(status))
	{
		set_error_from_status(status);
		return NULL;
	}
	return semaphore;
}

void xbox_OutputDebugStringA(const char *text) GAME_NAME(OutputDebugStringA);
void xbox_OutputDebugStringA(const char *text)
{
	if (text)
		nx_print(text);
}

/* The plain sleep of upstream's SleepEx (port/sdk/kernel/xapi_io.c, compiled
with -DSleep=port_xbox_Sleep: xbox.cmake). That SleepEx is the game's
alertable wait, where its completion routines run, and the only SleepEx in
the link, so nxdk's own Sleep (SleepEx(ms, FALSE)) lands in it too; had it
called nxdk's Sleep back, the two would have recursed until the stack ran
out. Straight to the kernel instead. */
void port_xbox_Sleep(unsigned long milliseconds)
{
	LARGE_INTEGER duration;

	duration.QuadPart = (LONGLONG)milliseconds * -10000;
	KeDelayExecutionThread(KernelMode, FALSE, &duration);
}

/* the 360 has six hardware threads; the console one: nothing to pin */
DWORD xbox_XSetThreadProcessor(HANDLE thread, DWORD processor) GAME_NAME(XSetThreadProcessor);
DWORD xbox_XSetThreadProcessor(HANDLE thread, DWORD processor)
{
	(void)thread;
	(void)processor;
	return 0;
}

/* ---------- physical memory and XMem */

/* the 360's XPhysicalAlloc: anywhere below the address given, aligned, with
the protection's caching (write-combined and uncached kept). The pool the
game's shell carves is reserved separately (nx_kernel.c) */
void *xbox_XPhysicalAlloc(SIZE_T size, ULONG_PTR address, ULONG_PTR alignment, DWORD protect)
	GAME_NAME(XPhysicalAlloc);
void *xbox_XPhysicalAlloc(SIZE_T size, ULONG_PTR address, ULONG_PTR alignment, DWORD protect)
{
	DWORD caching = protect & (PAGE_WRITECOMBINE | PAGE_NOCACHE);
	void *memory;

	(void)address;
	TRACE("XPhysicalAlloc");
	memory = nx_physical_alloc(size, 0xffffffffUL, alignment, PAGE_READWRITE | caching);
	/* who asked, for the memory budget: the game's caller and its caller
	(halo3.map names them); the 64 MB console has to account for each */
	if (size >= 64 * 1024 || !memory)
	{
		char text[160];
		void *caller = __builtin_return_address(0);
		const unsigned long *frame = (const unsigned long *)__builtin_frame_address(0);
		unsigned long outer = 0;

		/* (the game keeps frame pointers: the caller's return address, if its frame looks like one) */
		if (frame && frame[0] > (unsigned long)frame && frame[0] - (unsigned long)frame < 0x10000)
			outer = ((const unsigned long *)frame[0])[1];
		snprintf(text, sizeof(text), "halo3-xbox: XPhysicalAlloc %lu KB %s, asked from %08lx (from %08lx)\n",
			(unsigned long)size / 1024, memory ? "given" : "REFUSED", (unsigned long)caller, outer);
		nx_print(text);
	}
	return memory;
}

void xbox_XPhysicalFree(void *address) GAME_NAME(XPhysicalFree);
void xbox_XPhysicalFree(void *address)
{
	nx_physical_free(address);
}

/* the pool's pages count as the 360's 64 KB ones (the game's stages round
to them), the rest as 4 KB */
DWORD xbox_XMemGetPageSize(const void *address) GAME_NAME(XMemGetPageSize);
DWORD xbox_XMemGetPageSize(const void *address)
{
	return xbox_pool_contains(address) ? 0x10000 : 4096;
}

void *xbox_XMemSet(void *destination, int value, SIZE_T size) GAME_NAME(XMemSet);
void *xbox_XMemSet(void *destination, int value, SIZE_T size)
{
	return memset(destination, value, size);
}

void *xbox_XMemCpy(void *destination, const void *source, SIZE_T size) GAME_NAME(XMemCpy);
void *xbox_XMemCpy(void *destination, const void *source, SIZE_T size)
{
	return memcpy(destination, source, size);
}

/* the 360's MEMORYSTATUS is Win32's */
struct memory_status
{
	DWORD length, memory_load;
	SIZE_T total_physical, available_physical, total_page_file, available_page_file, total_virtual,
		available_virtual;
};

void xbox_GlobalMemoryStatus(struct memory_status *status) GAME_NAME(GlobalMemoryStatus);
void xbox_GlobalMemoryStatus(struct memory_status *status)
{
	unsigned long total = 0, available = 0;

	nx_memory_status(&total, &available);
	memset(status, 0, sizeof(*status));
	status->length = sizeof(*status);
	status->total_physical = total;
	status->available_physical = available;
	status->total_virtual = 0x80000000UL;
	status->available_virtual = available;
	status->memory_load = total ? (DWORD)(100 - (unsigned long long)available * 100 / total) : 0;
}

/* ---------- smaller pieces */

/* the kernel's debug monitor data, which the game's debugger check reads
through an import slot: the slot points at a zeroed record (no debugger) */
static unsigned long debug_monitor_data[8];
void *xbox_ke_debug_monitor_data_slot __asm__("__imp__KeDebugMonitorData") = debug_monitor_data;

/* The CRT's 64-bit time: seconds since 1970, from the kernel's clock (100 ns
units since 1601).

Never through the C library's time(). The game has a time() of its own
(tu/hkconstraintsolver/hkSolverTimeDate.cpp: time -> _time64, this
function), and the link puts the game's objects ahead of nxdk's libraries,
so every call to time() lands there, nxdk's own included: its allocator
calls time(0) to seed itself on the very first malloc, which nxdk's
start-up makes before a line of the console layer runs. When this called
time(), the two called each other until the stack ran out, and the first
four test discs never reached their first line (nor the handler that
reports a fault). */
long long xbox_time64(long long *timer) GAME_NAME(_time64);
long long xbox_time64(long long *timer)
{
	LARGE_INTEGER system_time;
	long long now;

	KeQuerySystemTime(&system_time);
	now = (system_time.QuadPart - 116444736000000000LL) / 10000000LL;
	if (timer)
		*timer = now;
	return now;
}
