/*
 * socrates_adsp_drv.c - Minimal Pure-C WDM PnP Driver for Redmi K60 Pro (socrates, SM8550)
 *
 * Binds ACPI\SHNG0002 (AUD0) to boot SM8550 ADSP via SCM PAS (adsp_dtb + adsp),
 * connect the hardware IPCC LPASS GLink+SMP2P interrupt (GSIV 0x105),
 * run QRTR Service Locator + PMIC_RTR_ADSP_APPS Battmgr + UCSI 1.2/2.0 PPM,
 * and publish live battery/charging snapshots over \Callback\WinShengBattmgr to QcomPower.
 */
#include <ntddk.h>
#include "qcom_aud_hw.h"

typedef struct _SOCRATES_ADSP_EXT {
    PDEVICE_OBJECT LowerDevice;
    PDEVICE_OBJECT Pdo;
    IO_REMOVE_LOCK RemoveLock;
    QCOM_AUD_HW   *Hw;
    BOOLEAN        Started;
} SOCRATES_ADSP_EXT;

static NTSTATUS SyncForwardCompletion(PDEVICE_OBJECT DevObj, PIRP Irp, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(DevObj);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS ForwardIrpSync(PDEVICE_OBJECT Lower, PIRP Irp)
{
    KEVENT evt;
    NTSTATUS st;
    KeInitializeEvent(&evt, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, SyncForwardCompletion, &evt, TRUE, TRUE, TRUE);
    st = IoCallDriver(Lower, Irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&evt, Executive, KernelMode, FALSE, NULL);
        st = Irp->IoStatus.Status;
    }
    return st;
}

static VOID StopHwIfActive(SOCRATES_ADSP_EXT *ext)
{
    if (ext && ext->Hw) {
        QCOM_AUD_HW *hw = ext->Hw;
        ext->Hw = NULL;
        ext->Started = FALSE;
        QcomAudHwDestroy(hw);
    }
}

static NTSTATUS DispatchPnp(PDEVICE_OBJECT DevObj, PIRP Irp)
{
    SOCRATES_ADSP_EXT *ext = (SOCRATES_ADSP_EXT *)DevObj->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS st;

    st = IoAcquireRemoveLock(&ext->RemoveLock, Irp);
    if (!NT_SUCCESS(st)) {
        Irp->IoStatus.Status = st;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return st;
    }

    switch (sp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        st = ForwardIrpSync(ext->LowerDevice, Irp);
        if (NT_SUCCESS(st)) {
            if (!ext->Hw) {
                st = QcomAudHwCreate(&ext->Hw);
                if (NT_SUCCESS(st) && ext->Hw) {
                    ext->Started = TRUE;
                    PCM_RESOURCE_LIST tr = sp->Parameters.StartDevice.AllocatedResourcesTranslated;
                    if (tr && tr->Count > 0U) {
                        PCM_PARTIAL_RESOURCE_LIST prl = &tr->List[0].PartialResourceList;
                        for (ULONG i = 0U; i < prl->Count; i++) {
                            if (prl->PartialDescriptors[i].Type == CmResourceTypeInterrupt) {
                                (VOID)QcomAudHwAttachIpccIrq(ext->Hw, &prl->PartialDescriptors[i]);
                                break;
                            }
                        }
                    }
                }
            }
        }
        Irp->IoStatus.Status = st;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        IoReleaseRemoveLock(&ext->RemoveLock, Irp);
        return st;

    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        st = IoCallDriver(ext->LowerDevice, Irp);
        IoReleaseRemoveLock(&ext->RemoveLock, Irp);
        return st;

    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        StopHwIfActive(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        st = IoCallDriver(ext->LowerDevice, Irp);
        IoReleaseRemoveLock(&ext->RemoveLock, Irp);
        return st;

    case IRP_MN_REMOVE_DEVICE:
        IoReleaseRemoveLockAndWait(&ext->RemoveLock, Irp);
        StopHwIfActive(ext);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        st = IoCallDriver(ext->LowerDevice, Irp);
        IoDetachDevice(ext->LowerDevice);
        IoDeleteDevice(DevObj);
        return st;

    default:
        IoSkipCurrentIrpStackLocation(Irp);
        st = IoCallDriver(ext->LowerDevice, Irp);
        IoReleaseRemoveLock(&ext->RemoveLock, Irp);
        return st;
    }
}

static NTSTATUS DispatchPower(PDEVICE_OBJECT DevObj, PIRP Irp)
{
    SOCRATES_ADSP_EXT *ext = (SOCRATES_ADSP_EXT *)DevObj->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(ext->LowerDevice, Irp);
}

static NTSTATUS DispatchSystemControl(PDEVICE_OBJECT DevObj, PIRP Irp)
{
    SOCRATES_ADSP_EXT *ext = (SOCRATES_ADSP_EXT *)DevObj->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(ext->LowerDevice, Irp);
}

static NTSTATUS DispatchCreateClose(PDEVICE_OBJECT DevObj, PIRP Irp)
{
    UNREFERENCED_PARAMETER(DevObj);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS AddDevice(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT fdo = NULL;
    SOCRATES_ADSP_EXT *ext;
    NTSTATUS st = IoCreateDevice(DriverObject, sizeof(SOCRATES_ADSP_EXT), NULL,
                                 FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &fdo);
    if (!NT_SUCCESS(st)) {
        return st;
    }
    ext = (SOCRATES_ADSP_EXT *)fdo->DeviceExtension;
    RtlZeroMemory(ext, sizeof(*ext));
    ext->Pdo = Pdo;
    IoInitializeRemoveLock(&ext->RemoveLock, QCOM_AUDIO_TAG, 0, 0);
    ext->LowerDevice = IoAttachDeviceToDeviceStack(fdo, Pdo);
    if (!ext->LowerDevice) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }
    fdo->Flags |= DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

static VOID DriverUnload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    UNREFERENCED_PARAMETER(RegistryPath);
    DriverObject->DriverExtension->AddDevice = AddDevice;
    DriverObject->DriverUnload = DriverUnload;
    DriverObject->MajorFunction[IRP_MJ_PNP]            = DispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER]          = DispatchPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = DispatchSystemControl;
    DriverObject->MajorFunction[IRP_MJ_CREATE]         = DispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = DispatchCreateClose;
    return STATUS_SUCCESS;
}
