#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>

// Exynos S3C2410/Exynos7870 I2C registers (0x13840000)
#define I2CCON_OFFSET       0x00
#define I2CSTAT_OFFSET      0x04
#define I2CADD_OFFSET       0x08
#define I2CDS_OFFSET        0x0C
#define I2CLC_OFFSET        0x10

#define I2C_CON_ACK_EN      (1 << 7)
#define I2C_CON_CLK_DIV512  (1 << 6)
#define I2C_CON_IRQ_EN      (1 << 5)
#define I2C_CON_IRQ_PEND    (1 << 4)
#define I2C_CON_SCALE_MASK  0x0F

#define I2C_STAT_RX_MODE    (2 << 6)
#define I2C_STAT_TX_MODE    (3 << 6)
#define I2C_STAT_START      (1 << 5)
#define I2C_STAT_BUSY       (1 << 5)
#define I2C_STAT_TXRX_EN    (1 << 4)
#define I2C_STAT_LAST_BIT   (1 << 0)

#define I2C_LC_FILTER_EN    (1 << 2)
#define I2C_LC_DELAY_3      0x03

// MELFAS MMS400 I2C definitions
#define MMS_I2C_ADDR        0x48
#define MMS_REG_EVENT_R0    0x0F
#define MMS_REG_EVENT_INFO  0x10
#define MMS_REG_EVENT_DATA  0x11
#define MMS_MAX_CONTACTS    10
#define MMS_PACKET_SIZE     6

#define SCREEN_MAX_X        720
#define SCREEN_MAX_Y        1280

typedef struct _TOUCH_CONTACT {
    BOOLEAN Active;
    USHORT  X;
    USHORT  Y;
} TOUCH_CONTACT;

typedef struct _DEVICE_CONTEXT {
    PUCHAR          I2cBase;
    SIZE_T          I2cLength;
    VHFHANDLE       VhfHandle;
    WDFTIMER        PollTimer;
    WDFWORKITEM     PollWorkItem;
    WDFSPINLOCK     I2cLock;
    TOUCH_CONTACT   Contacts[MMS_MAX_CONTACTS];
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, GetDeviceContext)

#pragma pack(push, 1)
typedef struct _HID_TOUCH_SLOT {
    UCHAR   Status;     // Bit 0: Tip Switch, Bit 1: Confidence
    UCHAR   ContactId;
    USHORT  X;
    USHORT  Y;
} HID_TOUCH_SLOT;

typedef struct _HID_TOUCH_REPORT {
    UCHAR           ReportId;
    HID_TOUCH_SLOT  Slots[MMS_MAX_CONTACTS];
    UCHAR           ContactCount;
} HID_TOUCH_REPORT;
#pragma pack(pop)

// Standard Windows Precision/Multi-Touch HID Report Descriptor (720x1280, 10 fingers)
static const UCHAR g_TouchReportDescriptor[] = {
    0x05, 0x0D,        // Usage Page (Digitizer)
    0x09, 0x04,        // Usage (Touch Screen)
    0xA1, 0x01,        // Collection (Application)
    0x85, 0x01,        //   Report ID (1)
    // Repeat 10 finger collections
    0x09, 0x22, 0xA1, 0x02, 0x09, 0x42, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xD0, 0x02, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0xD0, 0x02, 0x81, 0x02, 0x26, 0x00, 0x05, 0x46, 0x00, 0x05, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x42, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xD0, 0x02, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0xD0, 0x02, 0x81, 0x02, 0x26, 0x00, 0x05, 0x46, 0x00, 0x05, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x42, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xD0, 0x02, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0xD0, 0x02, 0x81, 0x02, 0x26, 0x00, 0x05, 0x46, 0x00, 0x05, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x42, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xD0, 0x02, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0xD0, 0x02, 0x81, 0x02, 0x26, 0x00, 0x05, 0x46, 0x00, 0x05, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x42, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xD0, 0x02, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0xD0, 0x02, 0x81, 0x02, 0x26, 0x00, 0x05, 0x46, 0x00, 0x05, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x42, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xD0, 0x02, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0xD0, 0x02, 0x81, 0x02, 0x26, 0x00, 0x05, 0x46, 0x00, 0x05, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x42, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xD0, 0x02, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0xD0, 0x02, 0x81, 0x02, 0x26, 0x00, 0x05, 0x46, 0x00, 0x05, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x42, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xD0, 0x02, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0xD0, 0x02, 0x81, 0x02, 0x26, 0x00, 0x05, 0x46, 0x00, 0x05, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x42, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xD0, 0x02, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0xD0, 0x02, 0x81, 0x02, 0x26, 0x00, 0x05, 0x46, 0x00, 0x05, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D, 0x09, 0x22, 0xA1, 0x02, 0x09, 0x42, 0x09, 0x47, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, 0x95, 0x06, 0x81, 0x03, 0x75, 0x08, 0x09, 0x51, 0x95, 0x01, 0x81, 0x02, 0x05, 0x01, 0x26, 0xD0, 0x02, 0x75, 0x10, 0x55, 0x0E, 0x65, 0x11, 0x09, 0x30, 0x35, 0x00, 0x46, 0xD0, 0x02, 0x81, 0x02, 0x26, 0x00, 0x05, 0x46, 0x00, 0x05, 0x09, 0x31, 0x81, 0x02, 0xC0,
    0x05, 0x0D,        // Usage Page (Digitizer)
    0x09, 0x54,        // Usage (Contact Count)
    0x75, 0x08,        // Report Size (8)
    0x95, 0x01,        // Report Count (1)
    0x15, 0x00,        // Logical Minimum (0)
    0x25, 0x0A,        // Logical Maximum (10)
    0x81, 0x02,        // Input (Data, Var, Abs)
    0x09, 0x55,        // Usage (Contact Count Maximum)
    0xB1, 0x02,        // Feature (Data, Var, Abs)
    0xC0               // End Collection
};

static __inline ULONG I2cRead32(PDEVICE_CONTEXT Ctx, ULONG Offset) {
    return READ_REGISTER_ULONG((PULONG)(Ctx->I2cBase + Offset));
}

static __inline VOID I2cWrite32(PDEVICE_CONTEXT Ctx, ULONG Offset, ULONG Val) {
    WRITE_REGISTER_ULONG((PULONG)(Ctx->I2cBase + Offset), Val);
}

static BOOLEAN I2cWaitPending(PDEVICE_CONTEXT Ctx) {
    for (ULONG i = 0; i < 5000; i++) {
        if (I2cRead32(Ctx, I2CCON_OFFSET) & I2C_CON_IRQ_PEND) {
            return TRUE;
        }
        KeStallExecutionProcessor(2);
    }
    return FALSE;
}

static VOID I2cClearPending(PDEVICE_CONTEXT Ctx, BOOLEAN Ack) {
    ULONG con = I2cRead32(Ctx, I2CCON_OFFSET);
    if (Ack) {
        con |= I2C_CON_ACK_EN;
    } else {
        con &= ~I2C_CON_ACK_EN;
    }
    con &= ~I2C_CON_IRQ_PEND;
    I2cWrite32(Ctx, I2CCON_OFFSET, con);
}

static VOID I2cStop(PDEVICE_CONTEXT Ctx, BOOLEAN IsRead) {
    ULONG stat = IsRead ? I2C_STAT_RX_MODE : I2C_STAT_TX_MODE;
    I2cWrite32(Ctx, I2CSTAT_OFFSET, stat | I2C_STAT_TXRX_EN);
    I2cClearPending(Ctx, FALSE);
    for (ULONG i = 0; i < 1000; i++) {
        if (!(I2cRead32(Ctx, I2CSTAT_OFFSET) & I2C_STAT_BUSY)) {
            break;
        }
        KeStallExecutionProcessor(2);
    }
    I2cWrite32(Ctx, I2CSTAT_OFFSET, 0);
}

static BOOLEAN I2cReadReg(PDEVICE_CONTEXT Ctx, UCHAR SlaveAddr, const UCHAR *Reg, ULONG RegLen, PUCHAR Buf, ULONG BufLen) {
    BOOLEAN ok = FALSE;
    WdfSpinLockAcquire(Ctx->I2cLock);

    // Ensure bus idle
    for (ULONG i = 0; i < 1000; i++) {
        if (!(I2cRead32(Ctx, I2CSTAT_OFFSET) & I2C_STAT_BUSY)) {
            break;
        }
        KeStallExecutionProcessor(2);
    }

    // Write phase (register address)
    I2cWrite32(Ctx, I2CCON_OFFSET, I2C_CON_ACK_EN | I2C_CON_IRQ_EN | 0x07);
    I2cWrite32(Ctx, I2CLC_OFFSET, I2C_LC_FILTER_EN | I2C_LC_DELAY_3);
    I2cWrite32(Ctx, I2CDS_OFFSET, (ULONG)(SlaveAddr << 1));
    I2cWrite32(Ctx, I2CSTAT_OFFSET, I2C_STAT_TX_MODE | I2C_STAT_START | I2C_STAT_TXRX_EN);

    if (!I2cWaitPending(Ctx)) goto out_tx;
    if (I2cRead32(Ctx, I2CSTAT_OFFSET) & I2C_STAT_LAST_BIT) goto out_tx;

    for (ULONG i = 0; i < RegLen; i++) {
        I2cWrite32(Ctx, I2CDS_OFFSET, Reg[i]);
        I2cClearPending(Ctx, TRUE);
        if (!I2cWaitPending(Ctx)) goto out_tx;
        if (I2cRead32(Ctx, I2CSTAT_OFFSET) & I2C_STAT_LAST_BIT) goto out_tx;
    }

    // Repeated START for Read phase
    I2cWrite32(Ctx, I2CDS_OFFSET, (ULONG)((SlaveAddr << 1) | 1));
    I2cWrite32(Ctx, I2CSTAT_OFFSET, I2C_STAT_RX_MODE | I2C_STAT_START | I2C_STAT_TXRX_EN);
    I2cClearPending(Ctx, TRUE);

    if (!I2cWaitPending(Ctx)) goto out_rx;
    if (I2cRead32(Ctx, I2CSTAT_OFFSET) & I2C_STAT_LAST_BIT) goto out_rx;

    for (ULONG i = 0; i < BufLen; i++) {
        BOOLEAN ack = (i + 1 < BufLen);
        I2cClearPending(Ctx, ack);
        if (!I2cWaitPending(Ctx)) goto out_rx;
        Buf[i] = (UCHAR)(I2cRead32(Ctx, I2CDS_OFFSET) & 0xFF);
    }

    ok = TRUE;

out_rx:
    I2cStop(Ctx, TRUE);
    WdfSpinLockRelease(Ctx->I2cLock);
    return ok;

out_tx:
    I2cStop(Ctx, FALSE);
    WdfSpinLockRelease(Ctx->I2cLock);
    return FALSE;
}

static VOID SubmitHidReport(PDEVICE_CONTEXT Ctx) {
    HID_TOUCH_REPORT report;
    HID_XFER_PACKET packet;
    UCHAR count = 0;

    RtlZeroMemory(&report, sizeof(report));
    report.ReportId = 1;

    for (UCHAR i = 0; i < MMS_MAX_CONTACTS; i++) {
        if (Ctx->Contacts[i].Active) {
            report.Slots[count].Status = 0x03; // Tip Switch | Confidence
            report.Slots[count].ContactId = i;
            report.Slots[count].X = Ctx->Contacts[i].X;
            report.Slots[count].Y = Ctx->Contacts[i].Y;
            count++;
        }
    }
    report.ContactCount = count;

    packet.reportBuffer = (PUCHAR)&report;
    packet.reportBufferLen = sizeof(report);
    packet.reportId = 1;

    VhfReadReportSubmit(Ctx->VhfHandle, &packet);
}

static VOID PollWorkItemFunc(WDFWORKITEM WorkItem) {
    WDFDEVICE device = (WDFDEVICE)WdfWorkItemGetParentObject(WorkItem);
    PDEVICE_CONTEXT ctx = GetDeviceContext(device);

    UCHAR regInfo[2] = { MMS_REG_EVENT_R0, MMS_REG_EVENT_INFO };
    UCHAR sz = 0;
    if (!I2cReadReg(ctx, MMS_I2C_ADDR, regInfo, 2, &sz, 1)) {
        return;
    }

    sz &= 0x7F;
    if (sz == 0 || sz > 64) {
        return;
    }

    UCHAR regData[2] = { MMS_REG_EVENT_R0, MMS_REG_EVENT_DATA };
    UCHAR buf[64];
    if (!I2cReadReg(ctx, MMS_I2C_ADDR, regData, 2, buf, sz)) {
        return;
    }

    BOOLEAN changed = FALSE;
    for (ULONG i = 0; i + MMS_PACKET_SIZE <= sz; i += MMS_PACKET_SIZE) {
        PUCHAR p = &buf[i];
        if ((p[0] & 0x80) == 0) {
            continue;
        }
        UCHAR id = p[0] & 0x1F;
        if (id >= MMS_MAX_CONTACTS) {
            continue;
        }
        BOOLEAN down = (p[0] & 0x40) != 0;
        USHORT x = (USHORT)(((p[1] & 0x0F) << 8) | p[2]);
        USHORT y = (USHORT)((((p[1] >> 4) & 0x0F) << 8) | p[3]);
        if (x > SCREEN_MAX_X) x = SCREEN_MAX_X;
        if (y > SCREEN_MAX_Y) y = SCREEN_MAX_Y;

        ctx->Contacts[id].Active = down;
        ctx->Contacts[id].X = x;
        ctx->Contacts[id].Y = y;
        changed = TRUE;
    }

    if (changed) {
        SubmitHidReport(ctx);
    }
}

static VOID PollTimerFunc(WDFTIMER Timer) {
    WDFDEVICE device = (WDFDEVICE)WdfTimerGetParentObject(Timer);
    PDEVICE_CONTEXT ctx = GetDeviceContext(device);
    WdfWorkItemEnqueue(ctx->PollWorkItem);
}

static VOID EvtVhfGetFeature(
    PVOID VhfClientContext,
    VHFOPERATIONHANDLE VhfOperationHandle,
    PVOID VhfOperationContext,
    PHID_XFER_PACKET HidTransferPacket
) {
    UNREFERENCED_PARAMETER(VhfClientContext);
    UNREFERENCED_PARAMETER(VhfOperationContext);

    if (HidTransferPacket->reportId == 1 && HidTransferPacket->reportBufferLen >= 2) {
        HidTransferPacket->reportBuffer[0] = 1;
        HidTransferPacket->reportBuffer[1] = MMS_MAX_CONTACTS;
        VhfAsyncOperationComplete(VhfOperationHandle, STATUS_SUCCESS);
        return;
    }
    VhfAsyncOperationComplete(VhfOperationHandle, STATUS_INVALID_DEVICE_REQUEST);
}

static NTSTATUS EvtDevicePrepareHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesRaw, WDFCMRESLIST ResourcesTranslated) {
    UNREFERENCED_PARAMETER(ResourcesRaw);
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);

    ULONG count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (ULONG i = 0; i < count; i++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc->Type == CmResourceTypeMemory) {
            ctx->I2cLength = desc->u.Memory.Length;
            ctx->I2cBase = (PUCHAR)MmMapIoSpaceEx(desc->u.Memory.Start, ctx->I2cLength, PAGE_READWRITE | PAGE_NOCACHE);
            break;
        }
    }

    if (!ctx->I2cBase) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    VHF_CONFIG vhfConfig;
    VHF_CONFIG_INIT(&vhfConfig, WdfDeviceWdmGetDeviceObject(Device), sizeof(g_TouchReportDescriptor), (PUCHAR)g_TouchReportDescriptor);
    vhfConfig.VhfClientContext = ctx;
    vhfConfig.OperationContextSize = 0;
    vhfConfig.EvtVhfAsyncOperationGetFeature = EvtVhfGetFeature;
    vhfConfig.VendorID = 0x04E8;
    vhfConfig.ProductID = 0x7870;
    vhfConfig.VersionNumber = 0x0001;

    NTSTATUS status = VhfCreate(&vhfConfig, &ctx->VhfHandle);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    return VhfStart(ctx->VhfHandle);
}

static NTSTATUS EvtDeviceReleaseHardware(WDFDEVICE Device, WDFCMRESLIST ResourcesTranslated) {
    UNREFERENCED_PARAMETER(ResourcesTranslated);
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);

    if (ctx->VhfHandle) {
        VhfDelete(ctx->VhfHandle, TRUE);
        ctx->VhfHandle = NULL;
    }
    if (ctx->I2cBase) {
        MmUnmapIoSpace(ctx->I2cBase, ctx->I2cLength);
        ctx->I2cBase = NULL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState) {
    UNREFERENCED_PARAMETER(PreviousState);
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);
    WdfTimerStart(ctx->PollTimer, WDF_REL_TIMEOUT_IN_MS(10));
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDeviceD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState) {
    UNREFERENCED_PARAMETER(TargetState);
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);
    WdfTimerStop(ctx->PollTimer, TRUE);
    WdfWorkItemFlush(ctx->PollWorkItem);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtDriverDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit) {
    UNREFERENCED_PARAMETER(Driver);

    WDF_PNPPOWER_EVENT_CALLBACKS pnpCallbacks;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpCallbacks);
    pnpCallbacks.EvtDevicePrepareHardware = EvtDevicePrepareHardware;
    pnpCallbacks.EvtDeviceReleaseHardware = EvtDeviceReleaseHardware;
    pnpCallbacks.EvtDeviceD0Entry = EvtDeviceD0Entry;
    pnpCallbacks.EvtDeviceD0Exit = EvtDeviceD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpCallbacks);

    WDF_OBJECT_ATTRIBUTES devAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, DEVICE_CONTEXT);

    WDFDEVICE device;
    NTSTATUS status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    PDEVICE_CONTEXT ctx = GetDeviceContext(device);
    WDF_OBJECT_ATTRIBUTES lockAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
    lockAttrs.ParentObject = device;
    status = WdfSpinLockCreate(&lockAttrs, &ctx->I2cLock);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_WORKITEM_CONFIG workItemConfig;
    WDF_WORKITEM_CONFIG_INIT(&workItemConfig, PollWorkItemFunc);
    WDF_OBJECT_ATTRIBUTES workItemAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&workItemAttrs);
    workItemAttrs.ParentObject = device;
    status = WdfWorkItemCreate(&workItemConfig, &workItemAttrs, &ctx->PollWorkItem);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    WDF_TIMER_CONFIG timerConfig;
    WDF_TIMER_CONFIG_INIT_PERIODIC(&timerConfig, PollTimerFunc, 10);
    WDF_OBJECT_ATTRIBUTES timerAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT(&timerAttrs);
    timerAttrs.ParentObject = device;
    return WdfTimerCreate(&timerConfig, &timerAttrs, &ctx->PollTimer);
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath) {
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, EvtDriverDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
}
