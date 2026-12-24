/*
 * XBOXKRNL.H (RXDK compatibility wrapper)
 *
 * Isolates stock Xbox XDK 5849 kernel imports so port/xbox/src/*.c and
 * port/xbox/render/*.c compile cleanly against RXDK without touching the
 * shared NXDK code paths.
 *
 * Every function/data import below was verified against:
 *   C:\Program Files (x86)\RXDK\xbox\lib\xboxkrnl.lib
 */
#ifndef HALO3_RXDK_XBOXKRNL_H
#define HALO3_RXDK_XBOXKRNL_H

#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0500
#endif

#include <xtl.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Basic NT types --------------------------------------------------- */
#ifndef _NTDEF_
#define _NTDEF_
typedef LONG NTSTATUS;
#endif

#ifndef NT_SUCCESS
#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#endif

#ifndef STATUS_SUCCESS
#define STATUS_SUCCESS ((NTSTATUS)0x00000000L)
#endif
#ifndef STATUS_PENDING
#define STATUS_PENDING ((NTSTATUS)0x00000103L)
#endif
#ifndef STATUS_TIMEOUT
#define STATUS_TIMEOUT ((NTSTATUS)0x00000102L)
#endif
#ifndef STATUS_END_OF_FILE
#define STATUS_END_OF_FILE ((NTSTATUS)0xC0000011L)
#endif
#ifndef STATUS_NO_MORE_FILES
#define STATUS_NO_MORE_FILES ((NTSTATUS)0x80000006L)
#endif
#ifndef STATUS_OBJECT_NAME_NOT_FOUND
#define STATUS_OBJECT_NAME_NOT_FOUND ((NTSTATUS)0xC0000034L)
#endif
#ifndef STATUS_OBJECT_NAME_COLLISION
#define STATUS_OBJECT_NAME_COLLISION ((NTSTATUS)0xC0000035L)
#endif

#ifndef NTAPI
#define NTAPI __stdcall
#endif
#ifndef XBSYSAPI
#define XBSYSAPI __declspec(dllimport)
#endif
#ifndef FASTCALL
#define FASTCALL __fastcall
#endif

typedef UCHAR KIRQL;
typedef KIRQL *PKIRQL;
typedef CCHAR KPROCESSOR_MODE;
typedef LONG KPRIORITY;

#define PASSIVE_LEVEL  0
#define APC_LEVEL      1
#define DISPATCH_LEVEL 2

#define KernelMode 0
#define UserMode   1

#ifndef EXCEPTION_UNWINDING
#define EXCEPTION_UNWINDING   0x02
#endif
#ifndef EXCEPTION_EXIT_UNWIND
#define EXCEPTION_EXIT_UNWIND 0x04
#endif

#ifndef WaitAll
#define WaitAll 0
#define WaitAny 1
#endif

#ifndef MAXRAM
#define MAXRAM 0x03FFFFFFUL
#endif

#ifndef PAGE_NOACCESS
#define PAGE_NOACCESS          0x01
#endif
#ifndef PAGE_READONLY
#define PAGE_READONLY          0x02
#endif
#ifndef PAGE_READWRITE
#define PAGE_READWRITE         0x04
#endif
#ifndef PAGE_EXECUTE_READWRITE
#define PAGE_EXECUTE_READWRITE 0x40
#endif
#ifndef PAGE_GUARD
#define PAGE_GUARD             0x100
#endif
#ifndef PAGE_NOCACHE
#define PAGE_NOCACHE           0x200
#endif
#ifndef PAGE_WRITECOMBINE
#define PAGE_WRITECOMBINE      0x400
#endif

#ifndef OBJ_CASE_INSENSITIVE
#define OBJ_CASE_INSENSITIVE   0x00000040L
#endif

/* File creation / disposition flags */
#ifndef FILE_SUPERSEDE
#define FILE_SUPERSEDE           0x00000000
#define FILE_OPEN                0x00000001
#define FILE_CREATE              0x00000002
#define FILE_OPEN_IF             0x00000003
#define FILE_OVERWRITE           0x00000004
#define FILE_OVERWRITE_IF        0x00000005
#endif

#ifndef FILE_DIRECTORY_FILE
#define FILE_DIRECTORY_FILE             0x00000001
#define FILE_WRITE_THROUGH              0x00000002
#define FILE_SEQUENTIAL_ONLY            0x00000004
#define FILE_NO_INTERMEDIATE_BUFFERING  0x00000008
#define FILE_SYNCHRONOUS_IO_ALERT       0x00000010
#define FILE_SYNCHRONOUS_IO_NONALERT    0x00000020
#define FILE_NON_DIRECTORY_FILE         0x00000040
#define FILE_RANDOM_ACCESS              0x00000800
#endif

#ifndef FILE_OPENED
#define FILE_SUPERSEDED     0x00000000
#define FILE_OPENED         0x00000001
#define FILE_CREATED        0x00000002
#define FILE_OVERWRITTEN    0x00000003
#define FILE_EXISTS         0x00000004
#define FILE_DOES_NOT_EXIST 0x00000005
#endif

#ifndef FILE_SHARE_READ
#define FILE_SHARE_READ   0x00000001
#define FILE_SHARE_WRITE  0x00000002
#define FILE_SHARE_DELETE 0x00000004
#endif

#ifndef SYNCHRONIZE
#define SYNCHRONIZE 0x00100000L
#endif

/* Xbox hardware flags */
#define XBOX_HW_FLAG_INTERNAL_USB_HUB 0x00000001
#define XBOX_HW_FLAG_DEVKIT_KERNEL    0x00000002
#define XBOX_HW_FLAG_CHIHIRO          0x00000004
#define XBOX_HW_FLAG_ARCADE           0x00000008

/* EEPROM / Non-volatile setting indices (XC_VIDEO_FLAGS_* are defined by xbox.h) */
#define XC_TIMEZONE         0x01
#define XC_USE_TZ           0x02
#define XC_TIMEZONE_STD     0x03
#define XC_TIMEZONE_DLT     0x04
#define XC_LANGUAGE         0x07
#define XC_VIDEO_FLAGS      0x08
#define XC_AUDIO_FLAGS      0x09

/* HalReturnToFirmware routines */
typedef enum _FIRMWARE_REENTRY {
    HalHaltRoutine = 0,
    HalRebootRoutine = 1,
    HalQuickRebootRoutine = 2,
    HalKdRebootRoutine = 3,
    HalFatalErrorRebootRoutine = 4,
    HalMaximumRoutine = 5
} FIRMWARE_REENTRY;

/* ---- Kernel string / object / IO structs ------------------------------ */
typedef struct _STRING {
    USHORT Length;
    USHORT MaximumLength;
    PCHAR  Buffer;
} STRING, *PSTRING, ANSI_STRING, *PANSI_STRING, OBJECT_STRING, *POBJECT_STRING;

#ifndef InitializeObjectAttributes
#define InitializeObjectAttributes(p, n, a, r, s) { \
    (p)->RootDirectory = (r);                       \
    (p)->Attributes = (a);                          \
    (p)->ObjectName = (n);                          \
}
#endif

#ifndef RtlInitObjectString
#define RtlInitObjectString(s, b) RtlInitAnsiString((PANSI_STRING)(s), (b))
#endif

typedef struct _OBJECT_ATTRIBUTES {
    HANDLE        RootDirectory;
    POBJECT_STRING ObjectName;
    ULONG         Attributes;
} OBJECT_ATTRIBUTES, *POBJECT_ATTRIBUTES;

typedef struct _IO_STATUS_BLOCK {
    union {
        NTSTATUS Status;
        PVOID    Pointer;
    };
    ULONG_PTR Information;
} IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;

typedef VOID (NTAPI *PIO_APC_ROUTINE)(
    PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock,
    ULONG Reserved);

typedef enum _FILE_INFORMATION_CLASS {
    FileDirectoryInformation = 1,
    FileBasicInformation = 4,
    FileStandardInformation = 5,
    FileInternalInformation = 6,
    FileEaInformation = 7,
    FileAccessInformation = 8,
    FileNameInformation = 9,
    FileRenameInformation = 10,
    FileLinkInformation = 11,
    FileNamesInformation = 12,
    FileDispositionInformation = 13,
    FilePositionInformation = 14,
    FileFullEaInformation = 15,
    FileModeInformation = 16,
    FileAlignmentInformation = 17,
    FileAllInformation = 18,
    FileAllocationInformation = 19,
    FileEndOfFileInformation = 20,
    FileCompletionInformation = 30,
    FileNetworkOpenInformation = 34,
    FileMaximumInformation = 40
} FILE_INFORMATION_CLASS;

typedef struct _FILE_END_OF_FILE_INFORMATION {
    LARGE_INTEGER EndOfFile;
} FILE_END_OF_FILE_INFORMATION, *PFILE_END_OF_FILE_INFORMATION;

typedef struct _FILE_DISPOSITION_INFORMATION {
    BOOLEAN DeleteFile;
} FILE_DISPOSITION_INFORMATION, *PFILE_DISPOSITION_INFORMATION;

typedef struct _FILE_POSITION_INFORMATION {
    LARGE_INTEGER CurrentByteOffset;
} FILE_POSITION_INFORMATION, *PFILE_POSITION_INFORMATION;

typedef struct _FILE_COMPLETION_INFORMATION {
    HANDLE Port;
    PVOID  Key;
} FILE_COMPLETION_INFORMATION, *PFILE_COMPLETION_INFORMATION;

typedef struct _FILE_NETWORK_OPEN_INFORMATION {
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    ULONG         FileAttributes;
} FILE_NETWORK_OPEN_INFORMATION, *PFILE_NETWORK_OPEN_INFORMATION;

typedef struct _MM_STATISTICS {
    ULONG Length;
    ULONG TotalPhysicalPages;
    ULONG AvailablePages;
    ULONG VirtualMemoryBytesCommitted;
    ULONG VirtualMemoryBytesReserved;
    ULONG CachePagesCommitted;
    ULONG PoolPagesCommitted;
    ULONG StackPagesCommitted;
    ULONG ImagePagesCommitted;
} MM_STATISTICS, *PMM_STATISTICS;

typedef struct _XBOX_KRNL_VERSION {
    USHORT Major;
    USHORT Minor;
    USHORT Build;
    USHORT Qfe;
} XBOX_KRNL_VERSION, *PXBOX_KRNL_VERSION;

typedef struct _XBOX_HARDWARE_INFO {
    ULONG Flags;
    UCHAR GpuRevision;
    UCHAR McpRevision;
    UCHAR Unknown[2];
} XBOX_HARDWARE_INFO, *PXBOX_HARDWARE_INFO;

#ifndef _LAUNCH_DATA_DEFINED
#define _LAUNCH_DATA_DEFINED
typedef struct _LAUNCH_DATA_HEADER {
    DWORD dwLaunchDataType;
    DWORD dwTitleId;
    CHAR  szLaunchPath[520];
    DWORD dwFlags;
} LAUNCH_DATA_HEADER, *PLAUNCH_DATA_HEADER;

typedef struct _LAUNCH_DATA_PAGE {
    LAUNCH_DATA_HEADER Header;
    UCHAR              Pad[492];
    UCHAR              LaunchData[3072];
} LAUNCH_DATA_PAGE, *PLAUNCH_DATA_PAGE;
#endif

typedef struct _HAL_SHUTDOWN_REGISTRATION *PHAL_SHUTDOWN_REGISTRATION;
typedef VOID (NTAPI *PHAL_SHUTDOWN_NOTIFICATION)(PHAL_SHUTDOWN_REGISTRATION ShutdownRegistration);

typedef struct _HAL_SHUTDOWN_REGISTRATION {
    PHAL_SHUTDOWN_NOTIFICATION NotificationRoutine;
    LONG                       Priority;
    LIST_ENTRY                 ListEntry;
} HAL_SHUTDOWN_REGISTRATION;

/* ---- Xbox 5849 KPROCESS / KTHREAD / ETHREAD (verified offsets) -------- */
typedef struct _KPROCESS {
    LIST_ENTRY ReadyListHead;          /* 0x00 */
    LIST_ENTRY ThreadListHead;         /* 0x08 */
    ULONG      StackCount;             /* 0x10 */
    LONG       ThreadQuantum;          /* 0x14 */
    CCHAR      BasePriority;           /* 0x18 */
    BOOLEAN    DisableBoost;           /* 0x19 */
    BOOLEAN    DisableQuantum;         /* 0x1A */
    UCHAR      Pad;                    /* 0x1B */
} KPROCESS, *PKPROCESS;

typedef struct _KAPC_STATE {
    LIST_ENTRY ApcListHead[2];         /* 0x00 */
    PKPROCESS  Process;                /* 0x10 */
    BOOLEAN    KernelApcInProgress;    /* 0x14 */
    BOOLEAN    KernelApcPending;       /* 0x15 */
    BOOLEAN    UserApcPending;         /* 0x16 */
    BOOLEAN    Pad;                    /* 0x17 */
} KAPC_STATE, *PKAPC_STATE;

typedef struct _KTHREAD {
    UCHAR      Header[0x10];           /* 0x00 DISPATCHER_HEADER */
    LIST_ENTRY MutantListHead;         /* 0x10 */
    ULONG      KernelTime;             /* 0x18 */
    PVOID      StackBase;              /* 0x1C */
    PVOID      StackLimit;             /* 0x20 */
    PVOID      KernelStack;            /* 0x24 */
    PVOID      TlsData;                /* 0x28 */
    UCHAR      State;                  /* 0x2C */
    BOOLEAN    Alerted[2];             /* 0x2D */
    BOOLEAN    Alertable;              /* 0x2F */
    UCHAR      NpxState;               /* 0x30 */
    CHAR       Saturation;             /* 0x31 */
    CCHAR      Priority;               /* 0x32 */
    BOOLEAN    EnableStackSwap;        /* 0x33 */
    KAPC_STATE ApcState;               /* 0x34 (ends at 0x4C) */
    ULONG      ContextSwitches;        /* 0x4C */
    LONG       WaitStatus;             /* 0x50 */
    KIRQL      WaitIrql;               /* 0x54 */
    CHAR       WaitMode;               /* 0x55 */
    BOOLEAN    WaitNext;               /* 0x56 */
    UCHAR      WaitReason;             /* 0x57 */
    PVOID      WaitBlockList;          /* 0x58 */
    LIST_ENTRY WaitListEntry;          /* 0x5C */
    ULONG      WaitTime;               /* 0x64 */
    ULONG      Pad68;                  /* 0x68 */
    LONG       Quantum;                /* 0x6C */
    UCHAR      Pad70[0xE4 - 0x70];     /* 0x70 */
    LIST_ENTRY ThreadListEntry;        /* 0xE4 */
} KTHREAD, *PKTHREAD;

typedef struct _ETHREAD {
    KTHREAD    Tcb;
    UCHAR      Pad1[0x10];
    PVOID      StartAddress;
} ETHREAD, *PETHREAD;

/* ---- Kernel data imports ---------------------------------------------- */
XBSYSAPI extern XBOX_KRNL_VERSION  XboxKrnlVersion;
XBSYSAPI extern XBOX_HARDWARE_INFO XboxHardwareInfo;
XBSYSAPI extern UCHAR              XboxHDKey[16];
/* xboxkrnl.exe exports the OBJECT_STRING struct directly, so _XeImageFileName in the
 * IAT already holds POBJECT_STRING (plain extern matches xapilib.lib codegen). */
extern POBJECT_STRING              XeImageFileName;
XBSYSAPI extern PLAUNCH_DATA_PAGE  LaunchDataPage;
XBSYSAPI extern volatile ULONG     KeTickCount;

/* ---- Kernel function imports ------------------------------------------ */
XBSYSAPI NTSTATUS NTAPI IoCreateSymbolicLink(POBJECT_STRING SymbolicLinkName, POBJECT_STRING DeviceName);
XBSYSAPI NTSTATUS NTAPI IoDeleteSymbolicLink(POBJECT_STRING SymbolicLinkName);

XBSYSAPI PVOID NTAPI MmAllocateContiguousMemoryEx(SIZE_T NumberOfBytes, ULONG_PTR LowestAcceptableAddress,
    ULONG_PTR HighestAcceptableAddress, ULONG_PTR Alignment, ULONG Protect);
XBSYSAPI VOID NTAPI MmFreeContiguousMemory(PVOID BaseAddress);
XBSYSAPI ULONG_PTR NTAPI MmGetPhysicalAddress(PVOID BaseAddress);
XBSYSAPI VOID NTAPI KeStallExecutionProcessor(ULONG MicroSeconds);
XBSYSAPI PVOID NTAPI MmAllocateSystemMemory(ULONG NumberOfBytes, ULONG Protect);
XBSYSAPI VOID NTAPI MmLockUnlockBufferPages(PVOID BaseAddress, SIZE_T NumberOfBytes, BOOLEAN UnlockPages);
XBSYSAPI NTSTATUS NTAPI MmQueryStatistics(PMM_STATISTICS MemoryStatistics);
XBSYSAPI BOOLEAN NTAPI MmIsAddressValid(PVOID VirtualAddress);
XBSYSAPI ULONG NTAPI MmQueryAllocationSize(PVOID BaseAddress);
XBSYSAPI VOID NTAPI MmPersistContiguousMemory(PVOID BaseAddress, SIZE_T NumberOfBytes, BOOLEAN Persist);
XBSYSAPI VOID NTAPI MmSetAddressProtect(PVOID BaseAddress, ULONG NumberOfBytes, ULONG NewProtect);
XBSYSAPI ULONG NTAPI MmQueryAddressProtect(PVOID VirtualAddress);
XBSYSAPI PVOID NTAPI MmDbgAllocateMemory(SIZE_T NumberOfBytes, ULONG Protect);
XBSYSAPI VOID NTAPI MmDbgFreeMemory(PVOID BaseAddress, SIZE_T NumberOfBytes);

XBSYSAPI NTSTATUS NTAPI NtAllocateVirtualMemory(PVOID *BaseAddress, ULONG ZeroBits, PSIZE_T RegionSize,
    ULONG AllocationType, ULONG Protect);
XBSYSAPI NTSTATUS NTAPI NtFreeVirtualMemory(PVOID *BaseAddress, PSIZE_T RegionSize, ULONG FreeType);
XBSYSAPI NTSTATUS NTAPI NtProtectVirtualMemory(PVOID *BaseAddress, PSIZE_T RegionSize, ULONG NewProtect,
    PULONG OldProtect);
XBSYSAPI NTSTATUS NTAPI NtOpenFile(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
    PIO_STATUS_BLOCK IoStatusBlock, ULONG ShareAccess, ULONG OpenOptions);
XBSYSAPI NTSTATUS NTAPI NtCreateFile(PHANDLE FileHandle, ACCESS_MASK DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes,
    PIO_STATUS_BLOCK IoStatusBlock, PLARGE_INTEGER AllocationSize, ULONG FileAttributes,
    ULONG ShareAccess, ULONG CreateDisposition, ULONG CreateOptions);
XBSYSAPI NTSTATUS NTAPI NtClose(HANDLE Handle);
XBSYSAPI NTSTATUS NTAPI NtReadFile(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset);
XBSYSAPI NTSTATUS NTAPI NtWriteFile(HANDLE FileHandle, HANDLE Event, PIO_APC_ROUTINE ApcRoutine, PVOID ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset);
XBSYSAPI NTSTATUS NTAPI NtFlushBuffersFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock);
XBSYSAPI NTSTATUS NTAPI NtSetInformationFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FileInformation, ULONG Length, FILE_INFORMATION_CLASS FileInformationClass);
XBSYSAPI NTSTATUS NTAPI NtQueryInformationFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock,
    PVOID FileInformation, ULONG Length, FILE_INFORMATION_CLASS FileInformationClass);
XBSYSAPI NTSTATUS NTAPI NtCreateSemaphore(PHANDLE SemaphoreHandle, POBJECT_ATTRIBUTES ObjectAttributes,
    LONG InitialCount, LONG MaximumCount);
XBSYSAPI NTSTATUS NTAPI NtReleaseSemaphore(HANDLE SemaphoreHandle, LONG ReleaseCount, PLONG PreviousCount);
XBSYSAPI NTSTATUS NTAPI NtCreateIoCompletion(PHANDLE IoCompletionHandle, ACCESS_MASK DesiredAccess,
    POBJECT_ATTRIBUTES ObjectAttributes, ULONG Count);
XBSYSAPI NTSTATUS NTAPI NtRemoveIoCompletion(HANDLE IoCompletionHandle, PVOID *KeyContext, PVOID *ApcContext,
    PIO_STATUS_BLOCK IoStatusBlock, PLARGE_INTEGER Timeout);
XBSYSAPI NTSTATUS NTAPI NtWaitForSingleObject(HANDLE Handle, BOOLEAN Alertable, PLARGE_INTEGER Timeout);
XBSYSAPI NTSTATUS NTAPI NtWaitForSingleObjectEx(HANDLE Handle, KPROCESSOR_MODE WaitMode, BOOLEAN Alertable,
    PLARGE_INTEGER Timeout);
XBSYSAPI NTSTATUS NTAPI NtWaitForMultipleObjectsEx(ULONG Count, PHANDLE Handles, ULONG WaitType,
    KPROCESSOR_MODE WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout);
XBSYSAPI NTSTATUS NTAPI NtYieldExecution(VOID);

XBSYSAPI VOID NTAPI HalRegisterShutdownNotification(PHAL_SHUTDOWN_REGISTRATION ShutdownRegistration, BOOLEAN Register);
XBSYSAPI VOID NTAPI HalReadWritePCISpace(ULONG BusNumber, ULONG SlotNumber, ULONG RegisterNumber,
    PVOID Buffer, ULONG Length, BOOLEAN WritePCISpace);
XBSYSAPI VOID NTAPI HalReturnToFirmware(FIRMWARE_REENTRY Routine);
XBSYSAPI LONG NTAPI HalWriteSMBusValue(UCHAR SlaveAddress, UCHAR CommandCode, BOOLEAN WriteWordValue, ULONG DataValue);
XBSYSAPI LONG NTAPI HalReadSMBusValue(UCHAR SlaveAddress, UCHAR CommandCode, BOOLEAN ReadWordValue, PULONG DataValue);

XBSYSAPI ULONGLONG NTAPI KeQueryPerformanceCounter(VOID);
XBSYSAPI ULONGLONG NTAPI KeQueryPerformanceFrequency(VOID);
XBSYSAPI VOID NTAPI KeQuerySystemTime(PLARGE_INTEGER CurrentTime);
XBSYSAPI PKTHREAD NTAPI KeGetCurrentThread(VOID);
XBSYSAPI KIRQL NTAPI KeGetCurrentIrql(VOID);
XBSYSAPI NTSTATUS NTAPI KeDelayExecutionThread(KPROCESSOR_MODE WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Interval);
XBSYSAPI KIRQL FASTCALL KfRaiseIrql(KIRQL NewIrql);
XBSYSAPI VOID FASTCALL KfLowerIrql(KIRQL NewIrql);
XBSYSAPI LONG NTAPI KeSetBasePriorityThread(PKTHREAD Thread, LONG Increment);
XBSYSAPI ULONG __cdecl DbgPrint(const char *Format, ...);
static __inline KIRQL KeRaiseIrqlToDpcLevel(void) { return KfRaiseIrql(DISPATCH_LEVEL); }

XBSYSAPI VOID NTAPI RtlInitAnsiString(PANSI_STRING DestinationString, LPCSTR SourceString);
XBSYSAPI VOID NTAPI RtlInitializeCriticalSection(PRTL_CRITICAL_SECTION CriticalSection);
XBSYSAPI VOID NTAPI RtlEnterCriticalSection(PRTL_CRITICAL_SECTION CriticalSection);
XBSYSAPI VOID NTAPI RtlLeaveCriticalSection(PRTL_CRITICAL_SECTION CriticalSection);
XBSYSAPI ULONG NTAPI RtlNtStatusToDosError(NTSTATUS Status);

XBSYSAPI NTSTATUS NTAPI ExQueryNonVolatileSetting(ULONG ValueIndex, PULONG Type, PVOID Value,
    ULONG ValueLength, PULONG ResultLength);
XBSYSAPI NTSTATUS NTAPI AvSetDisplayMode(PVOID RegisterBase, ULONG Step, ULONG Mode, ULONG Format,
    ULONG Pitch, ULONG FrameBuffer);
XBSYSAPI LONG NTAPI AvSendTVEncoderOption(PVOID RegisterBase, ULONG Option, ULONG Param, PULONG Result);
XBSYSAPI PVOID NTAPI AvGetSavedDataAddress(VOID);
XBSYSAPI VOID NTAPI AvSetSavedDataAddress(PVOID Address);

#ifdef __cplusplus
}
#endif

#endif /* HALO3_RXDK_XBOXKRNL_H */
