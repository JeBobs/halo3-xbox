/*
XBOX_STORAGE.C

The host directory hooks under upstream's storage layer
(port/sdk/kernel/storage.c, storage_host.h), after storage_windows.c, over
nxdk's Win32 subset. The game's drives land on the console's:
  - the title disc (game:, d:) is the folder the XBE runs from, which nxdk
    mounts as D: (a disc, or a folder on the hard disk);
  - the data root (cache0:, cache1:, preferences, profiles) is the title's
    data folder, T: (E:\TDATA\4d5307e6, mounted by nx_kernel.c).
The console's file system ignores case, as Windows does.
*/

#include <xboxkrnl/xboxkrnl.h>
#include <windows.h>

#include <stdio.h>
#include <string.h>

#include "nx.h"
#include "../../sdk/kernel/storage.h"
#include "../../sdk/kernel/storage_host.h"

#define PORT_ERROR_SUCCESS 0UL
#define PORT_ERROR_GEN_FAILURE 31UL
#define PORT_ERROR_HANDLE_EOF 38UL
#define PORT_ERROR_INSUFFICIENT_BUFFER 122UL

BOOL port_xbox_FlushFileBuffers(HANDLE handle);   /* xbox_win32.c */
unsigned int port_file_transfer_at(void *file, void *buffer, unsigned int bytes, unsigned long long offset,
	int write, unsigned int *done);

/* (h3_campaign.py) XFlushUtilityDrive (port/sdk/kernel/storage.c) on the console: its file cache keeps written data
until a flush, and a console switched off at its button closes nothing. This flushes the volume that holds a folder
("Z:\..." -> \??\Z:). The first two flushes are said, with the kernel's answer. */
unsigned long port_xbox_flush_volume(const char *folder)
{
	static int said;
	char name[8] = "\\??\\X:";
	ANSI_STRING path;
	OBJECT_ATTRIBUTES attributes;
	IO_STATUS_BLOCK io;
	HANDLE volume;
	NTSTATUS status;

	if (!folder || !folder[0] || folder[1] != ':')
		return PORT_ERROR_SUCCESS;
	name[4] = folder[0];
	RtlInitAnsiString(&path, name);
	InitializeObjectAttributes(&attributes, &path, OBJ_CASE_INSENSITIVE, NULL, NULL);
	status = NtOpenFile(&volume, SYNCHRONIZE | FILE_READ_DATA | FILE_WRITE_DATA, &attributes, &io,
		FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_SYNCHRONOUS_IO_NONALERT);
	if (NT_SUCCESS(status))
	{
		status = NtFlushBuffersFile(volume, &io);
		NtClose(volume);
	}
	if (said < 2)
	{
		char line[120];

		said++;
		snprintf(line, sizeof(line), "halo3-xbox: utility drive flush: volume %s, status %08lx\n", name,
			(unsigned long)status);
		nx_print(line);
	}
	return NT_SUCCESS(status) ? PORT_ERROR_SUCCESS : PORT_ERROR_GEN_FAILURE;
}

static unsigned long last_error_or_failure(void)
{
	DWORD error = GetLastError();

	return error ? error : PORT_ERROR_GEN_FAILURE;
}

static int copy_path(char *path, unsigned long size, const char *text)
{
	unsigned long length = (unsigned long)strlen(text);

	if (length + 1 > size)
		return 0;
	memcpy(path, text, length + 1);
	return 1;
}

int port_host_executable_directory(char *path, unsigned long size)
{
	return copy_path(path, size, "D:");
}

/* The game's data folder. Before anything else the game makes two files of 0x7e0000 bytes for its saved states
(cache1:\savegame0.bin and 1, game_state_create_or_open_file) and stops with its "dirty disc" halt when it cannot: on
a tester's console that was the end of the start-up (the data partition full, or a folder that could not be made
there). So the folder is chosen by trying: the title's data folder (T:, E:\TDATA\4d5307e6); where that cannot take
the files, a folder on a cache partition (Z: is Partition3, Y: Partition4: other games may wipe those, so
preferences kept there can be lost). What was chosen and why is logged and stays for the exit screen. */
#define STATE_FILE_BYTES 0x7e0000UL
#define STATE_FILE_COUNT 2
#define DATA_SLACK_BYTES (1024UL * 1024UL)

static char data_root[32];
static char data_root_note[160];

const char *xbox_storage_note(void)
{
	return data_root_note;
}

static unsigned long long existing_size(const char *path)
{
	HANDLE file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	LARGE_INTEGER size;

	if (file == INVALID_HANDLE_VALUE)
		return 0;
	if (!GetFileSizeEx(file, &size))
		size.QuadPart = 0;
	CloseHandle(file);
	return (unsigned long long)size.QuadPart;
}

/* whether the folder can take the saved state files: they are there already, or a file of the size still needed
can be made in it; the error of the step that failed otherwise */
static int root_holds(const char *folder, unsigned long *error, const char **step)
{
	char path[64];
	unsigned long long need = DATA_SLACK_BYTES;
	FILE_END_OF_FILE_INFORMATION end;
	IO_STATUS_BLOCK io;
	NTSTATUS status;
	HANDLE file;
	int index;

	*error = 0;
	*step = "";
	if (strlen(folder) > 3 && !port_host_directory_exists(folder) && !CreateDirectoryA(folder, NULL) &&
		!port_host_directory_exists(folder))
	{
		*error = GetLastError();
		*step = "making the folder";
		return 0;
	}
	for (index = 0; index < STATE_FILE_COUNT; index++)
	{
		unsigned long long have;

		snprintf(path, sizeof(path), "%s\\cache1\\savegame%d.bin", folder, index);
		have = existing_size(path);
		if (have < STATE_FILE_BYTES)
			need += STATE_FILE_BYTES - have;
	}
	snprintf(path, sizeof(path), "%s\\halo3x.tmp", folder);
	file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
	{
		*error = GetLastError();
		*step = "making a file";
		return 0;
	}
	end.EndOfFile.QuadPart = (LONGLONG)need;
	status = NtSetInformationFile(file, &io, &end, sizeof(end), FileEndOfFileInformation);
	CloseHandle(file);
	DeleteFileA(path);
	if (!NT_SUCCESS(status))
	{
		*error = (unsigned long)status;
		*step = "giving a file its size";
		return 0;
	}
	return 1;
}

static void choose_data_root(void)
{
	static const char *const candidates[] = { "T:", "Z:\\halo3x", "Y:\\halo3x", NULL };
	char text[256];
	int index;

	/* (to try the other choices on a console whose data partition is fine: a file named halo3x-skip-e.txt beside
	the XBE passes over T:, and halo3x-skip-z.txt over Z: too. A file, not a setting: this runs while the settings
	are being read, port_config_init asks for the folder first.) */
	int skip = GetFileAttributesA("D:\\halo3x-skip-z.txt") != INVALID_FILE_ATTRIBUTES ? 2 :
		GetFileAttributesA("D:\\halo3x-skip-e.txt") != INVALID_FILE_ATTRIBUTES ? 1 : 0;

	for (index = skip; candidates[index]; index++)
	{
		unsigned long error;
		const char *step;

		if (root_holds(candidates[index], &error, &step))
		{
			strcpy(data_root, candidates[index]);
			if (index)
			{
				snprintf(text, sizeof(text), "halo3-xbox: the game's data goes to %s (a cache partition: another game may wipe it)\n",
					data_root);
				nx_print(text);
			}
			if (!data_root_note[0])
				snprintf(data_root_note, sizeof(data_root_note), "the game's data folder is %s", data_root);
			snprintf(text, sizeof(text), "halo3-xbox: the game's data folder: %s\n", data_root);
			nx_print(text);
			return;
		}
		snprintf(text, sizeof(text), "halo3-xbox: cannot keep the game's data in %s: %s failed (%08lx)\n", candidates[index],
			step, error);
		nx_print(text);
		if (!data_root_note[0])
			snprintf(data_root_note, sizeof(data_root_note), "%s could not take the game's data: %s failed (%08lx)",
				candidates[index], step, error);
	}
	nx_print("halo3-xbox: no drive can take the game's data files (16 MB): free some space on E: or clear the cache partitions\n");
	strcpy(data_root, "T:");
}

/* The utility drive's place (HALO3_UTILITY "auto"): a cache partition (Z:, then Y:) that can take what the game
copies there for multiplayer (the main menu's, shared.map's and a map's slots: 511 MB, and the saved states), else
the data folder as before. A folder used before is taken again without the test: the game empties it when it mounts
it, so its old files say nothing about the room. */
#define UTILITY_BYTES (540UL * 1024UL * 1024UL)

/* (h3_campaign.py) The console's map cache layout, with HALO3_XBOX_SKIP_SHARED_MAPS=1: the bytes each of the game's 15
cache slots is given (cache_files_windows.cpp cached_map_file_get_size; the largest map of a kind, cache_files.cpp
cache_file_get_max_file_size), sized for converted maps: the main menu 64 MB (a converted menu is 27-32 MB); the
shared maps' slots 64 KB (nothing reads them); four multiplayer slots of 96 MB (a converted Valhalla is 37-40 MB),
the other six 64 KB; one campaign slot of 192 MB (a converted level is 42 MB to about 190), the second 64 KB. With the
16 MB of saved states, 656 MB of a 750 MB cache partition. The room test below takes the same sum. */
static const unsigned long cache_layout[15] = {
	0x04000000UL, 0x10000UL, 0x10000UL, 0x06000000UL, 0x06000000UL, 0x06000000UL, 0x06000000UL,
	0x10000UL, 0x10000UL, 0x10000UL, 0x10000UL, 0x10000UL, 0x10000UL, 0x0c000000UL, 0x10000UL,
};
#define STATE_FILES_BYTES (2UL * 0x7e0000UL)

char *port_xbox_getenv(const char *name);   /* xbox_runtime.c */

int xbox_cache_layout_on(void)
{
	static int setting = -1;

	if (setting < 0)
	{
		const char *value = port_xbox_getenv("HALO3_XBOX_SKIP_SHARED_MAPS");
		setting = !(value && value[0] == '0');   /* (h3_testers.py) on unless set to 0 */
	}
	return setting;
}

/* A map is read where it is when the game was started from the hard disk: the game's own mode without a map cache
(cache_files_windows.cpp, CACHE_FILES_OVERRIDE). The cache is for a disc: from a folder it read and wrote the whole of
every map again, 30 to 130 MB, before the first load of it. HALO3_XBOX_MAPS_IN_PLACE: 1 always, 0 never. */
int xbox_maps_in_place(void)
{
	const char *setting = port_xbox_getenv("HALO3_XBOX_MAPS_IN_PLACE");
	static const char disk[] = "\\Device\\Harddisk";

	if (setting && (setting[0] == '0' || setting[0] == '1'))
		return setting[0] == '1';
	return XeImageFileName->Length >= sizeof(disk) - 1 && !_strnicmp(XeImageFileName->Buffer, disk, sizeof(disk) - 1);
}

unsigned long xbox_cache_slot_bytes(long index)
{
	return index >= 0 && index < 15 ? cache_layout[index] : 0;
}

static unsigned long long cache_layout_bytes(void)
{
	unsigned long long total = STATE_FILES_BYTES;
	int index;

	for (index = 0; index < 15; index++)
		total += cache_layout[index];
	return total;
}

static char utility_root[32];

static int folder_takes(const char *folder, unsigned long long bytes, unsigned long *error)
{
	char path[64];
	FILE_END_OF_FILE_INFORMATION end;
	IO_STATUS_BLOCK io;
	NTSTATUS status;
	HANDLE file;

	*error = 0;
	if (!port_host_directory_exists(folder) && !CreateDirectoryA(folder, NULL) && !port_host_directory_exists(folder))
	{
		*error = GetLastError();
		return 0;
	}
	snprintf(path, sizeof(path), "%s\\halo3x.tmp", folder);
	file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
	{
		*error = GetLastError();
		return 0;
	}
	end.EndOfFile.QuadPart = (LONGLONG)bytes;
	{
		/* (h3_campaign.py) the drive's free space before the test, with the file at full size, and after its delete */
		unsigned long long total = 0, before = 0, during = 0, after = 0;
		char line[200];

		port_host_disk_space(folder, &total, &before);
		status = NtSetInformationFile(file, &io, &end, sizeof(end), FileEndOfFileInformation);
		port_host_disk_space(folder, &total, &during);
		CloseHandle(file);
		DeleteFileA(path);
		port_host_disk_space(folder, &total, &after);
		snprintf(line, sizeof(line), "halo3-xbox: room test on %s: %lu MB free before, %lu with the test file, %lu after its "
			"delete (status %08lx)\n", folder, (unsigned long)(before >> 20), (unsigned long)(during >> 20),
			(unsigned long)(after >> 20), (unsigned long)status);
		nx_print(line);
	}
	if (!NT_SUCCESS(status))
	{
		*error = (unsigned long)status;
		return 0;
	}
	return 1;
}

const char *xbox_utility_root(void)
{
	static const char *const candidates[] = { "Z:\\halo3x", "Y:\\halo3x", NULL };
	char text[200], probe[64];
	int index;

	if (utility_root[0])
		return utility_root;
	for (index = 0; candidates[index]; index++)
	{
		unsigned long error = 0;

		snprintf(probe, sizeof(probe), "%s\\cache0", candidates[index]);
		if (port_host_directory_exists(probe) ||
			folder_takes(candidates[index], xbox_cache_layout_on() ? cache_layout_bytes() : UTILITY_BYTES, &error))
		{
			strcpy(utility_root, candidates[index]);
			snprintf(text, sizeof(text), "halo3-xbox: the game's map copies and saved states go to %s\n", utility_root);
			nx_print(text);
			return utility_root;
		}
		snprintf(text, sizeof(text), "halo3-xbox: %s cannot take the game's map copies (%lu MB): error %08lx\n",
			candidates[index], (unsigned long)((xbox_cache_layout_on() ? cache_layout_bytes() : UTILITY_BYTES) >> 20), error);
		nx_print(text);
	}
	if (!data_root[0])
		choose_data_root();
	strcpy(utility_root, data_root);
	snprintf(text, sizeof(text), "halo3-xbox: the game's map copies go to the data folder %s (no cache partition had room)\n",
		utility_root);
	nx_print(text);
	return utility_root;
}

int port_host_user_data_directory(char *path, unsigned long size)
{
	if (!data_root[0])
		choose_data_root();
	return copy_path(path, size, data_root);
}

int port_host_directory_exists(const char *path)
{
	DWORD attributes = GetFileAttributesA(path);

	return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

unsigned long port_host_make_directories(const char *path)
{
	char work[PORT_STORAGE_PATH];
	unsigned long length = (unsigned long)strlen(path);
	unsigned long start, index;

	if (!length || length >= sizeof(work))
		return PORT_ERROR_GEN_FAILURE;
	memcpy(work, path, length + 1);
	start = (length >= 2 && work[1] == ':') ? 3 : 1;
	for (index = start; index <= length; index++)
	{
		char saved;

		if (work[index] != '\\' && work[index] != '/' && work[index])
			continue;
		saved = work[index];
		work[index] = 0;
		if (work[0] && !port_host_directory_exists(work) && !CreateDirectoryA(work, NULL))
		{
			DWORD error = GetLastError();

			if (error != ERROR_ALREADY_EXISTS || !port_host_directory_exists(work))
				return error ? error : PORT_ERROR_GEN_FAILURE;
		}
		work[index] = saved;
	}
	return PORT_ERROR_SUCCESS;
}

static int join(char *out, const char *directory, const char *name)
{
	unsigned long directory_length = (unsigned long)strlen(directory);
	unsigned long name_length = (unsigned long)strlen(name);

	if (directory_length + 1 + name_length >= PORT_STORAGE_PATH)
		return 0;
	memcpy(out, directory, directory_length);
	out[directory_length] = '\\';
	memcpy(out + directory_length + 1, name, name_length + 1);
	return 1;
}

static int dot_entry(const char *name)
{
	return name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]));
}

unsigned long port_host_empty_directory(const char *path)
{
	char pattern[PORT_STORAGE_PATH];
	WIN32_FIND_DATAA entry;
	HANDLE find;
	unsigned long result = PORT_ERROR_SUCCESS;
	DWORD attributes = GetFileAttributesA(path);

	if (attributes == INVALID_FILE_ATTRIBUTES)
	{
		DWORD error = GetLastError();

		return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? PORT_ERROR_SUCCESS : error;
	}
	if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || !join(pattern, path, "*"))
		return PORT_ERROR_GEN_FAILURE;
	find = FindFirstFileA(pattern, &entry);
	if (find == INVALID_HANDLE_VALUE)
	{
		DWORD error = GetLastError();

		return error == ERROR_FILE_NOT_FOUND || error == ERROR_NO_MORE_FILES ? PORT_ERROR_SUCCESS : error;
	}
	do
	{
		char child[PORT_STORAGE_PATH];

		if (dot_entry(entry.cFileName))
			continue;
		if (!join(child, path, entry.cFileName))
		{
			result = PORT_ERROR_GEN_FAILURE;
			break;
		}
		if (entry.dwFileAttributes & FILE_ATTRIBUTE_READONLY)
			SetFileAttributesA(child, entry.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
		if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
		{
			result = port_host_empty_directory(child);
			if (result != PORT_ERROR_SUCCESS)
				break;
			if (!RemoveDirectoryA(child))
			{
				result = last_error_or_failure();
				break;
			}
		}
		else if (!DeleteFileA(child))
		{
			result = last_error_or_failure();
			break;
		}
	} while (FindNextFileA(find, &entry));
	FindClose(find);
	return result;
}

void port_host_match_case(char *path, unsigned long root_length)
{
	(void)path;
	(void)root_length;
}

unsigned long port_host_read_file(const char *path, void *buffer, unsigned long capacity, unsigned int *size)
{
	HANDLE file;
	LARGE_INTEGER length;
	DWORD done = 0;

	*size = 0;
	file = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return last_error_or_failure();
	if (!GetFileSizeEx(file, &length))
	{
		unsigned long error = last_error_or_failure();

		CloseHandle(file);
		return error;
	}
	if (length.HighPart || length.LowPart > capacity)
	{
		*size = length.HighPart ? 0xffffffffU : length.LowPart;
		CloseHandle(file);
		return PORT_ERROR_INSUFFICIENT_BUFFER;
	}
	while (done < length.LowPart)
	{
		DWORD read = 0;

		if (!ReadFile(file, (char *)buffer + done, length.LowPart - done, &read, NULL) || !read)
			break;
		done += read;
	}
	CloseHandle(file);
	*size = done;
	return PORT_ERROR_SUCCESS;
}

/* writes a file in place, whole, and flushes it (upstream v0.9.0's storage layer, port_storage_write_file_durable);
a file that could not be written whole is deleted, as the PC hosts do */
unsigned long port_host_write_file_durable(const char *path, const void *data, unsigned long size)
{
	unsigned long error = PORT_ERROR_SUCCESS;
	DWORD done = 0;
	HANDLE file;

	file = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return last_error_or_failure();
	while (done < size)
	{
		DWORD written = 0;

		if (!WriteFile(file, (const char *)data + done, size - done, &written, NULL) || !written)
		{
			error = last_error_or_failure();
			break;
		}
		done += written;
	}
	if (error == PORT_ERROR_SUCCESS && !port_xbox_FlushFileBuffers(file))
		error = last_error_or_failure();
	if (!CloseHandle(file) && error == PORT_ERROR_SUCCESS)
		error = last_error_or_failure();
	if (error != PORT_ERROR_SUCCESS)
		DeleteFileA(path);
	return error;
}

/* replaces a file whole: written to a temporary name, flushed, then renamed
over the old one (nxdk's MoveFileA does not replace, so the old one goes
first) */
unsigned long port_host_write_file_atomic(const char *path, const void *data, unsigned long size)
{
	char temporary[PORT_STORAGE_PATH];
	unsigned long length = (unsigned long)strlen(path);
	unsigned long error = PORT_ERROR_SUCCESS;
	DWORD done = 0;
	HANDLE file;

	if (length + 5 > sizeof(temporary))
		return PORT_ERROR_GEN_FAILURE;
	memcpy(temporary, path, length);
	memcpy(temporary + length, ".tmp", 5);
	file = CreateFileA(temporary, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
	if (file == INVALID_HANDLE_VALUE)
		return last_error_or_failure();
	while (done < size)
	{
		DWORD written = 0;

		if (!WriteFile(file, (const char *)data + done, size - done, &written, NULL) || !written)
		{
			error = last_error_or_failure();
			break;
		}
		done += written;
	}
	if (error == PORT_ERROR_SUCCESS && !port_xbox_FlushFileBuffers(file))
		error = last_error_or_failure();
	if (!CloseHandle(file) && error == PORT_ERROR_SUCCESS)
		error = last_error_or_failure();
	if (error == PORT_ERROR_SUCCESS)
	{
		DeleteFileA(path);
		if (!MoveFileA(temporary, path))
			error = last_error_or_failure();
	}
	if (error != PORT_ERROR_SUCCESS)
		DeleteFileA(temporary);
	return error;
}

unsigned long port_host_rename_file(const char *from, const char *to)
{
	DeleteFileA(to);
	return MoveFileA(from, to) ? PORT_ERROR_SUCCESS : last_error_or_failure();
}

/* opened by no one else while the handle stays open: the lock lasts as long
as the game runs */
unsigned long port_host_lock_file(const char *path)
{
	HANDLE file = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

	return file == INVALID_HANDLE_VALUE ? last_error_or_failure() : PORT_ERROR_SUCCESS;
}

unsigned long port_host_remove_file(const char *path)
{
	return DeleteFileA(path) ? PORT_ERROR_SUCCESS : last_error_or_failure();
}

unsigned long port_host_remove_directory(const char *path)
{
	return RemoveDirectoryA(path) ? PORT_ERROR_SUCCESS : last_error_or_failure();
}

unsigned long port_host_list_directory(const char *path, int (*visit)(void *context, const char *name, int is_directory),
	void *context)
{
	char pattern[PORT_STORAGE_PATH];
	WIN32_FIND_DATAA entry;
	HANDLE find;

	if (!join(pattern, path, "*"))
		return PORT_ERROR_GEN_FAILURE;
	find = FindFirstFileA(pattern, &entry);
	if (find == INVALID_HANDLE_VALUE)
	{
		DWORD error = GetLastError();

		/* the directory exists and is empty (a drive root has no . entry) */
		if (error == ERROR_FILE_NOT_FOUND || error == ERROR_NO_MORE_FILES)
			return PORT_ERROR_SUCCESS;
		return error ? error : PORT_ERROR_GEN_FAILURE;
	}
	do
	{
		if (dot_entry(entry.cFileName))
			continue;
		if (!visit(context, entry.cFileName, (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0))
			break;
	} while (FindNextFileA(find, &entry));
	FindClose(find);
	return PORT_ERROR_SUCCESS;
}

unsigned long port_host_disk_space(const char *path, unsigned long long *total, unsigned long long *available)
{
	ULARGE_INTEGER free_to_caller, total_bytes, free_bytes;
	char root[4] = { path[0], ':', '\\', 0 };

	if (!GetDiskFreeSpaceExA(path[0] && path[1] == ':' ? root : path, &free_to_caller, &total_bytes, &free_bytes))
		return last_error_or_failure();
	*total = total_bytes.QuadPart;
	*available = free_to_caller.QuadPart;
	return PORT_ERROR_SUCCESS;
}

/* streamed files: a file is its handle */
unsigned long port_host_open_read(const char *path, void **file, unsigned long long *size)
{
	HANDLE handle;
	LARGE_INTEGER length;

	*file = NULL;
	*size = 0;
	handle = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	if (handle == INVALID_HANDLE_VALUE)
		return last_error_or_failure();
	if (!GetFileSizeEx(handle, &length))
	{
		unsigned long error = last_error_or_failure();

		CloseHandle(handle);
		return error;
	}
	*file = handle;
	*size = (unsigned long long)length.QuadPart;
	return PORT_ERROR_SUCCESS;
}

unsigned long port_host_read_at(void *file, unsigned long long offset, void *buffer, unsigned long size)
{
	unsigned long done = 0;

	while (done < size)
	{
		unsigned int read = 0;
		unsigned int error = port_file_transfer_at(file, (char *)buffer + done, size - done, offset + done, 0, &read);

		if (error)
			return error == PORT_ERROR_HANDLE_EOF ? PORT_ERROR_HANDLE_EOF : error;
		if (!read)
			return PORT_ERROR_HANDLE_EOF;
		done += read;
	}
	return PORT_ERROR_SUCCESS;
}

unsigned long port_host_create(const char *path, void **file)
{
	HANDLE handle = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);

	*file = NULL;
	if (handle == INVALID_HANDLE_VALUE)
		return last_error_or_failure();
	*file = handle;
	return PORT_ERROR_SUCCESS;
}

unsigned long port_host_write(void *file, const void *data, unsigned long size)
{
	unsigned long done = 0;

	while (done < size)
	{
		DWORD written = 0;

		if (!WriteFile(file, (const char *)data + done, size - done, &written, NULL) || !written)
			return last_error_or_failure();
		done += written;
	}
	return PORT_ERROR_SUCCESS;
}

unsigned long port_host_close(void *file, int flush)
{
	unsigned long error = PORT_ERROR_SUCCESS;

	if (flush && !port_xbox_FlushFileBuffers(file))
		error = last_error_or_failure();
	if (!CloseHandle(file) && flush && error == PORT_ERROR_SUCCESS)
		error = last_error_or_failure();
	return error;
}
