#pragma once
/*
 * win_nt_min.h - Freestanding minimal Windows ARM64 kernel definitions for
 * Clang/LLD cross-compilation on macOS/Linux without a local WDK installation.
 */
#include <stdint.h>
#include <stddef.h>

typedef uint8_t   BOOLEAN;
typedef uint8_t   UCHAR, *PUCHAR;
typedef uint16_t  USHORT, *PUSHORT, WCHAR, *PWCHAR;
typedef uint32_t  ULONG, *PULONG, UINT32, DWORD;
typedef int32_t   LONG, *PLONG, NTSTATUS;
typedef uint64_t  ULONG64, ULONGLONG, SIZE_T, *PSIZE_T, ULONG_PTR, KAFFINITY;
typedef int64_t   LONGLONG, LONG_PTR;
typedef void      VOID, *PVOID;
typedef PVOID     HANDLE, *PHANDLE;
typedef UCHAR     KIRQL, *PKIRQL;
typedef LONG      KPRIORITY;
typedef ULONG_PTR KSPIN_LOCK, *PKSPIN_LOCK;

#ifndef TRUE
#define TRUE  ((BOOLEAN)1)
#define FALSE ((BOOLEAN)0)
#endif

#define NT_SUCCESS(Status) (((NTSTATUS)(Status)) >= 0)
#define STATUS_SUCCESS                ((NTSTATUS)0x00000000L)
#define STATUS_PENDING                ((NTSTATUS)0x00000103L)
#define STATUS_UNSUCCESSFUL           ((NTSTATUS)0xC0000001L)
#define STATUS_NOT_IMPLEMENTED        ((NTSTATUS)0xC0000002L)
#define STATUS_INVALID_PARAMETER      ((NTSTATUS)0xC000000DL)
#define STATUS_NO_SUCH_DEVICE         ((NTSTATUS)0xC000000EL)
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#define STATUS_BUFFER_TOO_SMALL       ((NTSTATUS)0xC0000023L)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define STATUS_NOT_SUPPORTED          ((NTSTATUS)0xC00000BBL)
#define STATUS_IO_TIMEOUT             ((NTSTATUS)0xC00000B5L)
#define STATUS_CANCELLED              ((NTSTATUS)0xC0000120L)
#define STATUS_DEVICE_BUSY            ((NTSTATUS)0x80000011L)
#define STATUS_DEVICE_NOT_READY       ((NTSTATUS)0xC00000A3L)

#define IRP_MJ_CREATE                 0x00
#define IRP_MJ_CLOSE                  0x02
#define IRP_MJ_READ                   0x03
#define IRP_MJ_WRITE                  0x04
#define IRP_MJ_DEVICE_CONTROL         0x0E
#define IRP_MJ_INTERNAL_DEVICE_CONTROL 0x0F
#define IRP_MJ_SHUTDOWN               0x10
#define FILE_NO_INTERMEDIATE_BUFFERING 0x00000008UL
#define FILE_NON_DIRECTORY_FILE        0x00000040UL
#define IRP_MN_WAIT_WAKE                0x00U
#define IRP_MN_SET_POWER                0x02U
#define IRP_MN_QUERY_POWER              0x03U
#define SystemPowerState                0U
#define DevicePowerState                1U
#define PowerDeviceD0                   1U
#define PowerDeviceD3                   4U
#define IRP_MJ_POWER                  0x16
#define IRP_MJ_SYSTEM_CONTROL         0x17
#define IRP_MJ_PNP                    0x1B
#define IRP_MJ_MAXIMUM_FUNCTION       0x1B

#define IRP_MN_START_DEVICE           0x00
#define IRP_MN_REMOVE_DEVICE          0x02
#define IRP_MN_STOP_DEVICE            0x04
#define IRP_MN_SURPRISE_REMOVAL       0x17
#define IRP_MN_QUERY_CAPABILITIES     0x09

#define FILE_DEVICE_UNKNOWN           0x00000022
#define FILE_DEVICE_KEYBOARD          0x0000000B
#define FILE_DEVICE_MOUSE             0x0000000F
#define FILE_DEVICE_BATTERY           0x00000029
#define FILE_DEVICE_HID               0x0000000B
#define FILE_DEVICE_SECURE_OPEN       0x00000100
#define DO_BUFFERED_IO                0x00000004
#define DO_DIRECT_IO                  0x00000010
#define DO_POWER_PAGABLE              0x00002000
#define DO_DEVICE_INITIALIZING        0x00000080

#define IO_NO_INCREMENT               0
#define KernelMode                    0
#define Executive                     0
#define NotificationEvent             0
#define SynchronizationEvent          1
#define MmNonCached                   0
#define MmCached                      1
#define MmWriteCombined               2
#define POOL_FLAG_NON_PAGED           0x0000000000000040ULL

typedef union _LARGE_INTEGER {
    struct { ULONG LowPart; LONG HighPart; };
    LONGLONG QuadPart;
} LARGE_INTEGER, *PLARGE_INTEGER, PHYSICAL_ADDRESS, *PPHYSICAL_ADDRESS;

typedef struct _UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    PWCHAR Buffer;
} UNICODE_STRING, *PUNICODE_STRING;

typedef struct _LIST_ENTRY {
    struct _LIST_ENTRY *Flink;
    struct _LIST_ENTRY *Blink;
} LIST_ENTRY, *PLIST_ENTRY;

typedef struct _DISPATCHER_HEADER {
    UCHAR Type;
    UCHAR Absolute;
    UCHAR Size;
    UCHAR Inserted;
    LONG  SignalState;
    LIST_ENTRY WaitListHead;
} DISPATCHER_HEADER;

typedef struct _KEVENT {
    DISPATCHER_HEADER Header;
} KEVENT, *PKEVENT;

typedef struct _IO_STATUS_BLOCK {
    union { NTSTATUS Status; PVOID Pointer; };
    ULONG_PTR Information;
} IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;

typedef struct _DRIVER_OBJECT DRIVER_OBJECT, *PDRIVER_OBJECT;
typedef struct _DEVICE_OBJECT DEVICE_OBJECT, *PDEVICE_OBJECT;
typedef struct _IRP IRP, *PIRP;

typedef struct _IO_STACK_LOCATION {
    UCHAR MajorFunction;
    UCHAR MinorFunction;
    UCHAR Flags;
    UCHAR Control;
    ULONG Pad0;
    union {
        struct { ULONG SystemContext; ULONG PadP0; ULONG Type; ULONG PadP1; ULONG State; ULONG PadP2; ULONG ShutdownType; } Power;
        struct {
            ULONG OutputBufferLength;
            ULONG Pad1;
            ULONG InputBufferLength;
            ULONG Pad2;
            ULONG IoControlCode;
            ULONG Pad3;
            PVOID Type3InputBuffer;
        } DeviceIoControl;
        struct { PVOID Argument1; PVOID Argument2; PVOID Argument3; PVOID Argument4; } Others;
    } Parameters;
    PDEVICE_OBJECT DeviceObject;
    PVOID FileObject;
    PVOID CompletionRoutine;
    PVOID Context;
} IO_STACK_LOCATION, *PIO_STACK_LOCATION;

struct __declspec(align(16)) _IRP {
    USHORT Type;
    USHORT Size;
    ULONG  Pad0;
    PVOID  MdlAddress;
    ULONG  Flags;
    ULONG  Pad1;
    union { PVOID MasterIrp; PVOID SystemBuffer; } AssociatedIrp;
    LIST_ENTRY ThreadListEntry;
    IO_STATUS_BLOCK IoStatus;
    UCHAR  RequestorMode;
    BOOLEAN PendingReturned;
    UCHAR  StackCount;
    UCHAR  CurrentLocation;
    BOOLEAN Cancel;
    KIRQL  CancelIrql;
    UCHAR  ApcEnvironment;
    UCHAR  AllocationFlags;
    PVOID  UserIosb;
    PKEVENT UserEvent;
    UCHAR  Overlay[16];
    PVOID  CancelRoutine;
    PVOID  UserBuffer;
    struct {
        PVOID DriverContext[4];
        PVOID Thread;
        PVOID AuxiliaryBuffer;
        LIST_ENTRY ListEntry;
        PIO_STACK_LOCATION CurrentStackLocation;
        PVOID OriginalFileObject;
    } Tail;
};

typedef NTSTATUS (*PDRIVER_DISPATCH)(PDEVICE_OBJECT, PIRP);
typedef VOID     (*PDRIVER_UNLOAD)(PDRIVER_OBJECT);
typedef NTSTATUS (*PDRIVER_ADD_DEVICE)(PDRIVER_OBJECT, PDEVICE_OBJECT);
typedef VOID     (*PKSTART_ROUTINE)(PVOID);

typedef struct _DRIVER_EXTENSION {
    PDRIVER_OBJECT DriverObject;
    PDRIVER_ADD_DEVICE AddDevice;
    ULONG Count;
    UNICODE_STRING ServiceKeyName;
} DRIVER_EXTENSION, *PDRIVER_EXTENSION;

struct _DRIVER_OBJECT {
    USHORT Type;
    USHORT Size;
    ULONG  Pad0;
    PDEVICE_OBJECT DeviceObject;
    ULONG  Flags;
    ULONG  Pad1;
    PVOID  DriverStart;
    ULONG  DriverSize;
    ULONG  Pad2;
    PVOID  DriverSection;
    PDRIVER_EXTENSION DriverExtension;
    UNICODE_STRING DriverName;
    PUNICODE_STRING HardwareDatabase;
    PVOID  FastIoDispatch;
    PVOID  DriverInit;
    PVOID  DriverStartIo;
    PDRIVER_UNLOAD DriverUnload;
    PDRIVER_DISPATCH MajorFunction[IRP_MJ_MAXIMUM_FUNCTION + 1];
};

struct _DEVICE_OBJECT {
    USHORT Type;
    USHORT Size;
    LONG   ReferenceCount;
    PDRIVER_OBJECT DriverObject;
    PDEVICE_OBJECT NextDevice;
    PDEVICE_OBJECT AttachedDevice;
    PIRP   CurrentIrp;
    PVOID  Timer;
    ULONG  Flags;
    ULONG  Characteristics;
    PVOID  Vpb;
    PVOID  DeviceExtension;
    ULONG  DeviceType;
    UCHAR  StackSize;
};

static inline PIO_STACK_LOCATION IoGetCurrentIrpStackLocation(PIRP Irp) {
    return Irp->Tail.CurrentStackLocation;
}

static inline VOID IoSkipCurrentIrpStackLocation(PIRP Irp) {
    Irp->CurrentLocation++;
    Irp->Tail.CurrentStackLocation++;
}

#define NTAPI
#define DLLIMPORT __declspec(dllimport)

typedef struct _OBJECT_ATTRIBUTES {
    ULONG           Length;
    ULONG           Pad0;
    HANDLE          RootDirectory;
    PUNICODE_STRING ObjectName;
    ULONG           Attributes;
    ULONG           Pad1;
    PVOID           SecurityDescriptor;
    PVOID           SecurityQualityOfService;
} OBJECT_ATTRIBUTES, *POBJECT_ATTRIBUTES;

#define OBJ_PERMANENT                 0x00000010UL
#define OBJ_CASE_INSENSITIVE          0x00000040UL
#define OBJ_KERNEL_HANDLE             0x00000200UL
#define GENERIC_READ                  0x80000000UL
#define GENERIC_WRITE                 0x40000000UL
#define FILE_READ_DATA                0x00000001UL
#define FILE_WRITE_DATA               0x00000002UL
#define FILE_APPEND_DATA              0x00000004UL
#define SYNCHRONIZE                   0x00100000UL
#define FILE_ATTRIBUTE_NORMAL         0x00000080UL
#define FILE_SHARE_READ               0x00000001UL
#define FILE_SHARE_WRITE              0x00000002UL
#define FILE_SHARE_DELETE             0x00000004UL
#define FILE_OPEN                     0x00000001UL
#define FILE_OVERWRITE_IF             0x00000005UL
#define FILE_OPEN_IF                  0x00000003UL
#define FILE_SYNCHRONOUS_IO_NONALERT  0x00000020UL
#define FILE_WRITE_THROUGH            0x00000002UL
#define FileStandardInformation       5UL

typedef struct _FILE_STANDARD_INFORMATION {
    LARGE_INTEGER AllocationSize;
    LARGE_INTEGER EndOfFile;
    ULONG         NumberOfLinks;
    BOOLEAN       DeletePending;
    BOOLEAN       Directory;
    USHORT        Pad0;
} FILE_STANDARD_INFORMATION, *PFILE_STANDARD_INFORMATION;

static inline VOID InitializeObjectAttributes(POBJECT_ATTRIBUTES p, PUNICODE_STRING n, ULONG a, HANDLE r, PVOID s) {
    p->Length = sizeof(OBJECT_ATTRIBUTES);
    p->Pad0 = 0;
    p->RootDirectory = r;
    p->ObjectName = n;
    p->Attributes = a;
    p->Pad1 = 0;
    p->SecurityDescriptor = s;
    p->SecurityQualityOfService = NULL;
}

DLLIMPORT PVOID    NTAPI MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, ULONG CacheType);
DLLIMPORT VOID     NTAPI MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes);
DLLIMPORT PVOID    NTAPI MmAllocateContiguousMemorySpecifyCache(SIZE_T NumberOfBytes, PHYSICAL_ADDRESS LowestAcceptableAddress, PHYSICAL_ADDRESS HighestAcceptableAddress, PHYSICAL_ADDRESS BoundaryAddressMultiple, ULONG CacheType);
DLLIMPORT VOID     NTAPI MmFreeContiguousMemory(PVOID BaseAddress);
DLLIMPORT VOID     NTAPI MmFreeContiguousMemorySpecifyCache(PVOID BaseAddress, SIZE_T NumberOfBytes, ULONG CacheType);
DLLIMPORT PHYSICAL_ADDRESS NTAPI MmGetPhysicalAddress(PVOID BaseAddress);
DLLIMPORT NTSTATUS NTAPI ZwCreateFile(PHANDLE FileHandle, ULONG DesiredAccess, POBJECT_ATTRIBUTES ObjectAttributes, PIO_STATUS_BLOCK IoStatusBlock, PLARGE_INTEGER AllocationSize, ULONG FileAttributes, ULONG ShareAccess, ULONG CreateDisposition, ULONG CreateOptions, PVOID EaBuffer, ULONG EaLength);
DLLIMPORT NTSTATUS NTAPI ZwReadFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset, PULONG Key);
DLLIMPORT NTSTATUS NTAPI ZwWriteFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset, PULONG Key);
DLLIMPORT NTSTATUS NTAPI ZwDeviceIoControlFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, ULONG IoControlCode, PVOID InputBuffer, ULONG InputBufferLength, PVOID OutputBuffer, ULONG OutputBufferLength);
DLLIMPORT NTSTATUS NTAPI ZwFlushBuffersFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock);
DLLIMPORT NTSTATUS NTAPI IoRegisterShutdownNotification(PDEVICE_OBJECT DeviceObject);
DLLIMPORT VOID     NTAPI IoUnregisterShutdownNotification(PDEVICE_OBJECT DeviceObject);
typedef struct _FILE_DIRECTORY_INFORMATION {
    ULONG         NextEntryOffset;
    ULONG         FileIndex;
    LARGE_INTEGER CreationTime;
    LARGE_INTEGER LastAccessTime;
    LARGE_INTEGER LastWriteTime;
    LARGE_INTEGER ChangeTime;
    LARGE_INTEGER EndOfFile;
    LARGE_INTEGER AllocationSize;
    ULONG         FileAttributes;
    ULONG         FileNameLength;
    WCHAR         FileName[1];
} FILE_DIRECTORY_INFORMATION, *PFILE_DIRECTORY_INFORMATION;

#define FileDirectoryInformation 1U

DLLIMPORT NTSTATUS NTAPI ZwQueryInformationFile(HANDLE FileHandle, PIO_STATUS_BLOCK IoStatusBlock, PVOID FileInformation, ULONG Length, ULONG FileInformationClass);
DLLIMPORT NTSTATUS NTAPI ZwQueryDirectoryFile(HANDLE FileHandle, HANDLE Event, PVOID ApcRoutine, PVOID ApcContext, PIO_STATUS_BLOCK IoStatusBlock, PVOID FileInformation, ULONG Length, ULONG FileInformationClass, BOOLEAN ReturnSingleEntry, PUNICODE_STRING FileName, BOOLEAN RestartScan);
DLLIMPORT VOID     NTAPI KeStallExecutionProcessor(ULONG MicroSeconds);
DLLIMPORT NTSTATUS NTAPI KeDelayExecutionThread(UCHAR WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Interval);
DLLIMPORT NTSTATUS NTAPI KeWaitForSingleObject(PVOID Object, ULONG WaitReason, UCHAR WaitMode, BOOLEAN Alertable, PLARGE_INTEGER Timeout);
DLLIMPORT VOID     NTAPI KeInitializeEvent(PKEVENT Event, ULONG Type, BOOLEAN State);
DLLIMPORT LONG     NTAPI KeSetEvent(PKEVENT Event, KPRIORITY Increment, BOOLEAN Wait);
DLLIMPORT VOID     NTAPI KeInitializeSpinLock(PKSPIN_LOCK SpinLock);
DLLIMPORT KIRQL    NTAPI KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK SpinLock);
DLLIMPORT VOID     NTAPI KeReleaseSpinLock(PKSPIN_LOCK SpinLock, KIRQL NewIrql);
DLLIMPORT LARGE_INTEGER NTAPI KeQueryPerformanceCounter(PLARGE_INTEGER PerformanceFrequency);
DLLIMPORT NTSTATUS NTAPI PsCreateSystemThread(PHANDLE ThreadHandle, ULONG DesiredAccess, PVOID ObjectAttributes, HANDLE ProcessHandle, PVOID ClientId, PKSTART_ROUTINE StartRoutine, PVOID StartContext);
DLLIMPORT NTSTATUS NTAPI PsTerminateSystemThread(NTSTATUS ExitStatus);
DLLIMPORT NTSTATUS NTAPI ObReferenceObjectByHandle(HANDLE Handle, ULONG DesiredAccess, PVOID ObjectType, UCHAR AccessMode, PVOID *Object, PVOID HandleInformation);
DLLIMPORT VOID     NTAPI ObfDereferenceObject(PVOID Object);
DLLIMPORT NTSTATUS NTAPI IoCreateDevice(PDRIVER_OBJECT DriverObject, ULONG DeviceExtensionSize, PUNICODE_STRING DeviceName, ULONG DeviceType, ULONG DeviceCharacteristics, BOOLEAN Exclusive, PDEVICE_OBJECT *DeviceObject);
DLLIMPORT VOID     NTAPI IoDeleteDevice(PDEVICE_OBJECT DeviceObject);
DLLIMPORT NTSTATUS NTAPI IoCreateSymbolicLink(PUNICODE_STRING SymbolicLinkName, PUNICODE_STRING DeviceName);
DLLIMPORT NTSTATUS NTAPI IoDeleteSymbolicLink(PUNICODE_STRING SymbolicLinkName);
DLLIMPORT PDEVICE_OBJECT NTAPI IoAttachDeviceToDeviceStack(PDEVICE_OBJECT SourceDevice, PDEVICE_OBJECT TargetDevice);
DLLIMPORT VOID     NTAPI IoDetachDevice(PDEVICE_OBJECT TargetDevice);
DLLIMPORT NTSTATUS NTAPI IofCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
DLLIMPORT VOID     NTAPI IofCompleteRequest(PIRP Irp, UCHAR PriorityBoost);
DLLIMPORT NTSTATUS NTAPI PoCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
DLLIMPORT VOID     NTAPI PoStartNextPowerIrp(PIRP Irp);
typedef NTSTATUS (*PPOWER_SETTING_CALLBACK)(const void *SettingGuid, PVOID Value, ULONG ValueLength, PVOID Context);
DLLIMPORT NTSTATUS NTAPI PoRegisterPowerSettingCallback(PDEVICE_OBJECT DeviceObject, const void *SettingGuid, PPOWER_SETTING_CALLBACK Callback, PVOID Context, PVOID *Handle);
DLLIMPORT NTSTATUS NTAPI PoUnregisterPowerSettingCallback(PVOID Handle);
DLLIMPORT VOID     NTAPI RtlInitUnicodeString(PUNICODE_STRING DestinationString, const WCHAR *SourceString);
DLLIMPORT NTSTATUS NTAPI ZwClose(HANDLE Handle);
typedef struct _CALLBACK_OBJECT *PCALLBACK_OBJECT;
typedef VOID (*PCALLBACK_FUNCTION)(PVOID CallbackContext, PVOID Argument1, PVOID Argument2);
DLLIMPORT NTSTATUS NTAPI ExCreateCallback(PCALLBACK_OBJECT *CallbackObject, POBJECT_ATTRIBUTES ObjectAttributes, BOOLEAN Create, BOOLEAN AllowMultipleCallbacks);
DLLIMPORT PVOID    NTAPI ExRegisterCallback(PCALLBACK_OBJECT CallbackObject, PCALLBACK_FUNCTION CallbackFunction, PVOID CallbackContext);
DLLIMPORT VOID     NTAPI ExUnregisterCallback(PVOID CallbackRegistration);
DLLIMPORT VOID     NTAPI ExNotifyCallback(PVOID CallbackObject, PVOID Argument1, PVOID Argument2);
DLLIMPORT PVOID    NTAPI ExAllocatePool2(ULONG64 Flags, SIZE_T NumberOfBytes, ULONG Tag);
DLLIMPORT VOID     NTAPI ExFreePoolWithTag(PVOID P, ULONG Tag);

#define IoCallDriver(dev, irp)       IofCallDriver((dev), (irp))
#define IoCompleteRequest(irp, prio) IofCompleteRequest((irp), (prio))
#define ObDereferenceObject(obj)     ObfDereferenceObject((obj))

static inline uint32_t mmio_read32(volatile void *base, uint32_t off) {
    uint32_t v = *(volatile uint32_t *)((const uint8_t *)base + off);
    __asm__ volatile("dsb ld" ::: "memory");
    return v;
}

static inline void mmio_write32(volatile void *base, uint32_t off, uint32_t val) {
    __asm__ volatile("dsb st" ::: "memory");
    *(volatile uint32_t *)((uint8_t *)base + off) = val;
}
