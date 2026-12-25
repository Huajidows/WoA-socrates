#pragma once
/*
 * k60cam_mf_defs.h - Windows 11 Media Foundation Virtual Camera & Extended Camera Control definitions
 * Verified verbatim against Windows 11 SDK 10.0.22621.0 (mfvirtualcamera.h, mfapi.h, ksmedia.h).
 */
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfobjects.h>
#include <mferror.h>
#include <ks.h>
#include <ksmedia.h>
#include <ksproxy.h>
#include <initguid.h>

/* ============================================================================
 * 4 Unique CLSIDs for Redmi K60 Pro Built-in Cameras (served by K60CamSource.dll)
 * ========================================================================== */
// {A60C0001-8550-4B60-9001-534F43524154} -> Rear Main IMX800 (50MP, AF)
DEFINE_GUID(CLSID_K60Cam_IMX800,
    0xA60C0001, 0x8550, 0x4B60, 0x90, 0x01, 0x53, 0x4F, 0x43, 0x52, 0x41, 0x54);
// {A60C0002-8550-4B60-9002-534F43524154} -> Front OV16A1Q (16MP)
DEFINE_GUID(CLSID_K60Cam_OV16A1Q,
    0xA60C0002, 0x8550, 0x4B60, 0x90, 0x02, 0x53, 0x4F, 0x43, 0x52, 0x41, 0x54);
// {A60C0003-8550-4B60-9003-534F43524154} -> Rear Ultra-Wide OV08D10 (8MP)
DEFINE_GUID(CLSID_K60Cam_OV08D10,
    0xA60C0003, 0x8550, 0x4B60, 0x90, 0x03, 0x53, 0x4F, 0x43, 0x52, 0x41, 0x54);
// {A60C0004-8550-4B60-9004-534F43524154} -> Rear Macro OV02B10 (2MP)
DEFINE_GUID(CLSID_K60Cam_OV02B10,
    0xA60C0004, 0x8550, 0x4B60, 0x90, 0x04, 0x53, 0x4F, 0x43, 0x52, 0x41, 0x54);

/* ============================================================================
 * Windows 11 FrameServer / Device Stream / Virtual Camera GUIDs
 * ========================================================================== */
#ifndef KSCATEGORY_VIDEO_CAMERA_DEFINED
#define KSCATEGORY_VIDEO_CAMERA_DEFINED
DEFINE_GUID(K60_KSCATEGORY_VIDEO_CAMERA,
    0xE5323777, 0xF976, 0x4F5B, 0x9B, 0x55, 0xB9, 0x46, 0x99, 0xC4, 0x6E, 0x44);
#endif

DEFINE_GUID(K60_PINNAME_VIDEO_CAPTURE,
    0xFB6C4281, 0x0353, 0x11D1, 0x90, 0x5F, 0x00, 0x00, 0xC0, 0xCC, 0x16, 0xBA);
DEFINE_GUID(K60_PINNAME_IMAGE,
    0x38A0CD98, 0xD49B, 0x4CE8, 0xB4, 0x8A, 0x34, 0x46, 0x67, 0xA1, 0x78, 0x30);

/* MF_DEVICESTREAM_* attributes required by Windows 11 FrameServer */
DEFINE_GUID(K60_MF_DEVICESTREAM_STREAM_CATEGORY,
    0x2939E7B8, 0xA62E, 0x4579, 0xB6, 0x74, 0xD4, 0x07, 0x3D, 0xFA, 0xBB, 0xBA);
DEFINE_GUID(K60_MF_DEVICESTREAM_STREAM_ID,
    0x11BD5120, 0xD124, 0x446B, 0x88, 0xE6, 0x17, 0x06, 0x02, 0x57, 0xFF, 0xF9);
DEFINE_GUID(K60_MF_DEVICESTREAM_FRAMESERVER_SHARED,
    0x1CB378E9, 0xB279, 0x41D4, 0xAF, 0x97, 0x34, 0xA2, 0x43, 0xE6, 0x83, 0x20);
DEFINE_GUID(K60_MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES,
    0x17145FD1, 0x1B2B, 0x423C, 0x80, 0x01, 0x2B, 0x68, 0x33, 0xED, 0x35, 0x88);
DEFINE_GUID(K60_MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
    0xC60AC5FE, 0x252A, 0x478F, 0xA0, 0xEF, 0xBC, 0x8F, 0xA5, 0xF7, 0xCA, 0xD3);
DEFINE_GUID(K60_MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID,
    0x8AC3587A, 0x4AE7, 0x42D8, 0x99, 0xE0, 0x0A, 0x60, 0x13, 0xEE, 0xF9, 0x0F);
DEFINE_GUID(K60_MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME,
    0x60D0E559, 0x52F8, 0x4FA2, 0xBB, 0xCE, 0xAC, 0xDB, 0x34, 0xA8, 0xEC, 0x01);

/* KS Property Sets for Camera Control, VideoProcAmp, Extended Camera Control */
DEFINE_GUID(K60_PROPSETID_VIDCAP_CAMERACONTROL,
    0xC6E13370, 0x30AC, 0x11D0, 0xA1, 0x8C, 0x00, 0xA0, 0xC9, 0x11, 0x89, 0x56);
DEFINE_GUID(K60_PROPSETID_VIDCAP_VIDEOPROCAMP,
    0xC6E13360, 0x30AC, 0x11D0, 0xA1, 0x8C, 0x00, 0xA0, 0xC9, 0x11, 0x89, 0x56);
DEFINE_GUID(K60_PROPSETID_VIDCAP_VIDEOCONTROL,
    0x6A2E0670, 0x28E4, 0x11D0, 0xA1, 0x8C, 0x00, 0xA0, 0xC9, 0x11, 0x89, 0x56);
DEFINE_GUID(K60_KSPROPERTYSETID_ExtendedCameraControl,
    0x1CB79112, 0xC0D2, 0x4213, 0x9C, 0xA6, 0xCD, 0x4F, 0xDB, 0x92, 0x79, 0x72);
DEFINE_GUID(K60_KSEVENTSETID_ExtendedCameraControl,
    0x571C92C9, 0x13A2, 0x47E3, 0xA6, 0x49, 0xD2, 0xA7, 0x78, 0x16, 0x63, 0x84);

/* PROPSETID_VIDCAP_VIDEOCONTROL IDs, Flags & Structs (verified against Win11 SDK 26100 ksmedia.h) */
#define K60_KSPROP_VIDCTRL_CAPS                 0UL
#define K60_KSPROP_VIDCTRL_MODE                 3UL
#define K60_VIDCTRL_FLAG_EXTERNAL_TRIGGER_EN    0x0004UL
#define K60_VIDCTRL_FLAG_TRIGGER                0x0008UL
#define K60_VIDCTRL_FLAG_INDEPENDENT_IMAGE_PIN  0x0040UL

typedef struct {
    KSPROPERTY Property;
    ULONG      StreamIndex;
    ULONG      VideoControlCaps;
} K60_KSPROP_VIDCTRL_CAPS_S;

typedef struct {
    KSPROPERTY Property;
    ULONG      StreamIndex;
    LONG       Mode;
} K60_KSPROP_VIDCTRL_MODE_S;

/* Extended Camera Control IDs & Flags (verified verbatim against Win11 SDK 26100 ksmedia.h) */
#define K60_EXT_TORCHMODE          8UL
#define K60_EXT_FLASHMODE          9UL
#define K60_EXT_WHITEBALANCEMODE   11UL
#define K60_EXT_EXPOSUREMODE       12UL
#define K60_EXT_FOCUSMODE          13UL
#define K60_EXT_EVCOMPENSATION     16UL
#define K60_EXT_FOCUSSTATE         20UL
#define K60_EXT_ROI_CONFIGCAPS     21UL
#define K60_EXT_ROI_ISPCONTROL     22UL
#define K60_EXT_ISO_ADVANCED       26UL

#define K60_EXT_CAPS_ASYNCCONTROL  0x8000000000000000ULL /* KSCAMERA_EXTENDEDPROP_CAPS_ASYNCCONTROL */
#define K60_EXT_CAPS_CANCELLABLE   0x4000000000000000ULL /* KSCAMERA_EXTENDEDPROP_CAPS_CANCELLABLE */
#define K60_EXT_FLAG_CANCELOP      0x8000000000000000ULL /* KSCAMERA_EXTENDEDPROP_FLAG_CANCELOPERATION */
#define K60_EXT_FLAG_AUTO          0x0000000000000001ULL /* KSCAMERA_EXTENDEDPROP_VIDEOPROCFLAG_AUTO */
#define K60_EXT_FLAG_MANUAL        0x0000000000000002ULL /* KSCAMERA_EXTENDEDPROP_VIDEOPROCFLAG_MANUAL */
#define K60_EXT_FLAG_LOCK          0x0000000000000004ULL /* KSCAMERA_EXTENDEDPROP_VIDEOPROCFLAG_LOCK */
#define K60_EXT_FOCUS_CONTINUOUS   0x0000000000000100ULL /* KSCAMERA_EXTENDEDPROP_FOCUS_CONTINUOUS */
#define K60_EXT_FOCUS_REGIONBASED  0x0000000000001000ULL /* KSCAMERA_EXTENDEDPROP_FOCUS_REGIONBASED */
#define K60_EXT_FOCUS_RANGE_FULL   0x0000000000040000ULL /* KSCAMERA_EXTENDEDPROP_FOCUS_RANGE_FULLRANGE */
#define K60_EXT_ISO_AUTO           0x0000000000000001ULL /* KSCAMERA_EXTENDEDPROP_ISO_AUTO */
#define K60_EXT_ISO_MANUAL         0x0080000000000000ULL /* KSCAMERA_EXTENDEDPROP_ISO_MANUAL */
#define K60_EXT_WB_TEMPERATURE     1UL                   /* KSCAMERA_EXTENDEDPROP_WHITEBALANCE_TEMPERATURE */
#define K60_EXT_FOCUS_STATE_SEARCHING 2UL                /* KSCAMERA_EXTENDEDPROP_FOCUSSTATE_SEARCHING */
#define K60_EXT_FOCUS_STATE_FOCUSED   3UL                /* KSCAMERA_EXTENDEDPROP_FOCUSSTATE_FOCUSED */
#define K60_EXT_EV_STEP_SIXTH      0x0000000000000001ULL /* KSCAMERA_EXTENDEDPROP_EVCOMP_SIXTHSTEP */
#define K60_EXT_TORCH_OFF          0x0000000000000000ULL
#define K60_EXT_TORCH_ON           0x0000000000000001ULL
#define K60_EXT_TORCH_ADJ_POWER    0x0000000000000002ULL
#define K60_EXT_FLASH_OFF          0x0000000000000000ULL
#define K60_EXT_FLASH_ON           0x0000000000000001ULL
#define K60_EXT_FLASH_AUTO         0x0000000000000004ULL
#define K60_EXT_FLASH_SINGLEFLASH  0x0000000000000020ULL

typedef struct {
    ULONG     Version;
    ULONG     PinId;
    ULONG     Size;
    ULONG     Result;
    ULONGLONG Flags;
    ULONGLONG Capability;
} K60_EXTPROP_HEADER;

typedef struct {
    union {
        double    dbl;
        ULONGLONG ull;
        ULONG     ul;
        ULARGE_INTEGER ratio;
        LONG      l;
        LONGLONG  ll;
    } Value;
} K60_EXTPROP_VALUE;

typedef struct {
    ULONG             Mode;
    LONG              Min;
    LONG              Max;
    LONG              Step;
    K60_EXTPROP_VALUE VideoProc;
    ULONGLONG         Reserved;
} K60_EXTPROP_VIDEOPROCSETTING;

typedef struct {
    K60_EXTPROP_HEADER           Header;
    K60_EXTPROP_VIDEOPROCSETTING Setting;
} K60_EXTPROP_VP_PAYLOAD;

typedef struct {
    ULONG     Mode;
    LONG      Min;
    LONG      Max;
    LONG      Value;
    ULONGLONG Reserved;
} K60_EXTPROP_EVCOMP;

typedef struct {
    K60_EXTPROP_HEADER           Header;
    K60_EXTPROP_EVCOMP           Ev;
} K60_EXTPROP_EV_PAYLOAD;

typedef struct {
    K60_EXTPROP_HEADER           Header;
    K60_EXTPROP_VALUE            Value;
} K60_EXTPROP_VAL_PAYLOAD;

/* Extended ROI DDI structs (verified verbatim against Win11 SDK 22621 ksmedia.h L6382-6433) */
typedef struct {
    ULONG     Size;
    ULONG     ConfigCapCount;
    ULONGLONG Reserved;
} K60_EXTPROP_ROI_CONFIGCAPSHEADER;

typedef struct {
    ULONG     ControlId;
    ULONG     MaxNumberOfROIs;
    ULONGLONG Capability;
} K60_EXTPROP_ROI_CONFIGCAPS;

typedef struct {
    ULONG     Size;
    ULONG     ControlCount;
    ULONGLONG Reserved;
} K60_EXTPROP_ROI_ISPCONTROLHEADER;

typedef struct {
    ULONG     ControlId;
    ULONG     ROICount;
    ULONG     Result;
    ULONG     Reserved;
} K60_EXTPROP_ROI_ISPCONTROL;

typedef struct {
    RECT      Region;                /* Q31 normalized [0 .. 0x7FFFFFFF] */
    ULONGLONG Flags;
    LONG      Weight;
    LONG      RegionOfInterestType;
} K60_EXTPROP_ROI_INFO;

typedef struct {
    K60_EXTPROP_ROI_INFO ROIInfo;
    ULONGLONG            Reserved;
} K60_EXTPROP_ROI_ENTRY;

/* ============================================================================
 * Windows 11 MFCreateVirtualCamera / IMFVirtualCamera ABI (from Win11 SDK 22621)
 * ========================================================================== */
typedef enum {
    K60_MFVirtualCameraType_SoftwareCameraSource = 0
} K60_MFVirtualCameraType;

typedef enum {
    K60_MFVirtualCameraLifetime_Session = 0,
    K60_MFVirtualCameraLifetime_System  = 1
} K60_MFVirtualCameraLifetime;

typedef enum {
    K60_MFVirtualCameraAccess_CurrentUser = 0,
    K60_MFVirtualCameraAccess_AllUsers    = 1
} K60_MFVirtualCameraAccess;

typedef struct {
    GUID  fmtid;
    ULONG pid;
} K60_DEVPROPKEY;

/* DEVPKEY_Device_PhysicalDeviceLocation / Panel location for Windows Camera Front/Back switch! */
/* {540B947E-8B40-45BC-A8A2-6A0B894CBDA2}, 9 = DEVPKEY_Device_PhysicalDeviceLocation (PLD buffer) */
static const K60_DEVPROPKEY K60_DEVPKEY_Device_PhysicalDeviceLocation = {
    { 0x540B947E, 0x8B40, 0x45BC, { 0xA8, 0xA2, 0x6A, 0x0B, 0x89, 0x4C, 0xBD, 0xA2 } }, 9
};

struct K60_IMFCameraSyncObject;

// {1C08A864-EF6C-4C75-AF59-5F2D68DA9563}
DEFINE_GUID(IID_K60_IMFVirtualCamera,
    0x1C08A864, 0xEF6C, 0x4C75, 0xAF, 0x59, 0x5F, 0x2D, 0x68, 0xDA, 0x95, 0x63);

// {C5BC37D6-75C7-46A1-A132-81B5F723C20F}
DEFINE_GUID(IID_K60_IMFMediaStream2,
    0xC5BC37D6, 0x75C7, 0x46A1, 0xA1, 0x32, 0x81, 0xB5, 0xF7, 0x23, 0xC2, 0x0F);

// {28F54685-06FD-11D2-B27A-00A0C9223196}
DEFINE_GUID(K60_IID_IKsControl,
    0x28F54685, 0x06FD, 0x11D2, 0xB2, 0x7A, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96);

// {36EBDC44-B12C-441B-89F4-08B2F41A9CFC}
DEFINE_GUID(K60_MF_DEVICEMFT_SENSORPROFILE_COLLECTION,
    0x36EBDC44, 0xB12C, 0x441B, 0x89, 0xF4, 0x08, 0xB2, 0xF4, 0x1A, 0x9C, 0xFC);

// {B4894D81-62B7-4EEC-8740-80658C4A9D3E}
DEFINE_GUID(K60_KSCAMERAPROFILE_Legacy,
    0xB4894D81, 0x62B7, 0x4EEC, 0x87, 0x40, 0x80, 0x65, 0x8C, 0x4A, 0x9D, 0x3E);

// {F0273718-4A4D-4AC5-A15D-305EB5E90667}
DEFINE_GUID(K60_MF_VIRTUALCAMERA_PROVIDE_ASSOCIATED_CAMERA_SOURCES,
    0xF0273718, 0x4A4D, 0x4AC5, 0xA1, 0x5D, 0x30, 0x5E, 0xB5, 0xE9, 0x06, 0x67);

// {DA62B958-3A38-4A97-BD27-149C640C0771}
DEFINE_GUID(K60_IID_IMFSampleAllocatorControl,
    0xDA62B958, 0x3A38, 0x4A97, 0xBD, 0x27, 0x14, 0x9C, 0x64, 0x0C, 0x07, 0x71);

// {C380465D-2271-428C-9B83-ECEA3B4A85C1} MF_MT_VIDEO_ROTATION
DEFINE_GUID(K60_MF_MT_VIDEO_ROTATION,
    0xC380465D, 0x2271, 0x428C, 0x9B, 0x83, 0xEC, 0xEA, 0x3B, 0x4A, 0x85, 0xC1);

// {B91EBFEE-CA03-4AF4-8A82-A31752F4A0FC}
DEFINE_GUID(K60_IID_IMFExtendedCameraController,
    0xB91EBFEE, 0xCA03, 0x4AF4, 0x8A, 0x82, 0xA3, 0x17, 0x52, 0xF4, 0xA0, 0xFC);

#ifdef __cplusplus
struct K60_IMFExtendedCameraControl : public IUnknown {
    virtual ULONGLONG STDMETHODCALLTYPE GetCapabilities(void) = 0;
    virtual HRESULT   STDMETHODCALLTYPE SetFlags(ULONGLONG ulFlags) = 0;
    virtual ULONGLONG STDMETHODCALLTYPE GetFlags(void) = 0;
    virtual HRESULT   STDMETHODCALLTYPE LockPayload(BYTE **ppPayload, ULONG *pulPayload) = 0;
    virtual HRESULT   STDMETHODCALLTYPE UnlockPayload(void) = 0;
    virtual HRESULT   STDMETHODCALLTYPE CommitSettings(void) = 0;
};

struct K60_IMFExtendedCameraController : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetExtendedCameraControl(DWORD dwStreamIndex, ULONG ulPropertyId, K60_IMFExtendedCameraControl **ppControl) = 0;
};
typedef struct {
    GUID   Type;
    UINT32 Index;
    UINT32 Unused;
} K60_SENSORPROFILEID;

struct K60_IMFSensorProfile : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetProfileId(K60_SENSORPROFILEID *pId) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddProfileFilter(UINT32 StreamId, LPCWSTR wzFilterSetString) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsMediaTypeSupported(UINT32 StreamId, IMFMediaType *pMediaType, BOOL *pfSupported) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddBlockedControl(LPCWSTR wzBlockedControl) = 0;
};

struct K60_IMFSensorProfileCollection : public IUnknown {
    virtual DWORD   STDMETHODCALLTYPE GetProfileCount(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProfile(DWORD Index, K60_IMFSensorProfile **ppProfile) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddProfile(K60_IMFSensorProfile *pProfile) = 0;
    virtual HRESULT STDMETHODCALLTYPE FindProfile(K60_SENSORPROFILEID *ProfileId, K60_IMFSensorProfile **ppProfile) = 0;
    virtual void    STDMETHODCALLTYPE RemoveProfileByIndex(DWORD Index) = 0;
    virtual void    STDMETHODCALLTYPE RemoveProfile(K60_SENSORPROFILEID *ProfileId) = 0;
};

typedef HRESULT (WINAPI *PFN_MFCreateSensorProfileCollection)(K60_IMFSensorProfileCollection **ppCol);
typedef HRESULT (WINAPI *PFN_MFCreateSensorProfile)(REFGUID ProfileType, UINT32 ProfileIndex, LPCWSTR Constraints, K60_IMFSensorProfile **ppProfile);

typedef enum {
    K60_MFSampleAllocatorUsage_UsesProvidedAllocator        = 0,
    K60_MFSampleAllocatorUsage_UsesCustomAllocator          = 1,
    K60_MFSampleAllocatorUsage_DoesNotUseProvidedAllocator  = 2
} K60_MFSampleAllocatorUsage;

struct K60_IMFSampleAllocatorControl : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetDefaultAllocator(DWORD dwOutputStreamID, IUnknown *pAllocator) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAllocatorUsage(DWORD dwOutputStreamID, DWORD *pdwInputStreamID, K60_MFSampleAllocatorUsage *peUsage) = 0;
};

typedef enum {
    K60_MF_STREAM_STATE_STOPPED = 0,
    K60_MF_STREAM_STATE_PAUSED  = 1,
    K60_MF_STREAM_STATE_RUNNING = 2
} K60_MF_STREAM_STATE;

struct K60_IMFMediaStream2 : public IMFMediaStream {
    virtual HRESULT STDMETHODCALLTYPE SetStreamState(K60_MF_STREAM_STATE value) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetStreamState(K60_MF_STREAM_STATE *value) = 0;
};
struct K60_IMFVirtualCamera : public IMFAttributes {
    virtual HRESULT STDMETHODCALLTYPE AddDeviceSourceInfo(LPCWSTR DeviceSourceInfo) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddProperty(const K60_DEVPROPKEY *pKey, ULONG Type, const BYTE *pbData, ULONG cbData) = 0;
    virtual HRESULT STDMETHODCALLTYPE AddRegistryEntry(LPCWSTR EntryName, LPCWSTR SubkeyPath, DWORD dwRegType, const BYTE *pbData, ULONG cbData) = 0;
    virtual HRESULT STDMETHODCALLTYPE Start(IMFAsyncCallback *pCallback) = 0;
    virtual HRESULT STDMETHODCALLTYPE Stop(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE Remove(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMediaSource(IMFMediaSource **ppMediaSource) = 0;
    virtual HRESULT STDMETHODCALLTYPE SendCameraProperty(REFGUID propertySet, ULONG propertyId, ULONG propertyFlags, void *propertyPayload, ULONG propertyPayloadLength, void *data, ULONG dataLength, ULONG *dataWritten) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateSyncEvent(REFGUID kseventSet, ULONG kseventId, ULONG kseventFlags, HANDLE eventHandle, K60_IMFCameraSyncObject **cameraSyncObject) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateSyncSemaphore(REFGUID kseventSet, ULONG kseventId, ULONG kseventFlags, HANDLE semaphoreHandle, LONG semaphoreAdjustment, K60_IMFCameraSyncObject **cameraSyncObject) = 0;
    virtual HRESULT STDMETHODCALLTYPE Shutdown(void) = 0;
};

typedef HRESULT (WINAPI *PFN_MFCreateVirtualCamera)(
    K60_MFVirtualCameraType type,
    K60_MFVirtualCameraLifetime lifetime,
    K60_MFVirtualCameraAccess access,
    LPCWSTR friendlyName,
    LPCWSTR sourceId,
    const GUID *categories,
    ULONG categoryCount,
    K60_IMFVirtualCamera **virtualCamera
);
#endif
