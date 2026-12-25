/*
 * K60CamSource.cpp - Redmi K60 Pro (SM8550) Windows 11 Native Virtual Camera COM MediaSource
 *
 * Loaded on-demand by Windows 11 FrameServer (svchost.exe -k Camera).
 * Serves all 4 physical Redmi K60 Pro cameras via 4 registered CLSIDs:
 *   - Sensor 0: IMX800  (Rear Main 50MP, 3-trio C-PHY, DW9825A VCM AF)
 *   - Sensor 1: OV16A1Q (Front 16MP, 4-lane D-PHY)
 *   - Sensor 2: OV08D10 (Rear Ultra-Wide 8MP, 2-lane D-PHY)
 *   - Sensor 3: OV02B10 (Rear Macro 2MP, 1-lane D-PHY)
 *
 * Implements IMFActivate + IMFMediaSourceEx + IMFMediaStream2 + IMFGetService + IKsControl
 * with real-time Soft-ISP (RAW10 BGGR -> NV12), Closed-Loop AE, Gray-World AWB, and CDAF AF.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ole2.h>
#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include <vector>
#include <deque>
#include <atomic>

#include "k60camhal_ioctl.h"
#include "k60cam_mf_defs.h"
#include "k60cam_isp.h"

static HMODULE g_hModule = NULL;
static std::atomic<long> g_DllRefs{0};

static void CamLog(const char *fmt, ...) {
    FILE *fp = fopen("C:\\K60CamHal\\source.log", "a");
    if (!fp) return;
    SYSTEMTIME st; GetLocalTime(&st);
    fprintf(fp, "[%02u:%02u:%02u.%03u pid=%lu] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentProcessId());
    va_list ap; va_start(ap, fmt);
    vfprintf(fp, fmt, ap);
    va_end(ap);
    fprintf(fp, "\n");
    fclose(fp);
}

static bool ClsidToSensorId(REFCLSID clsid, uint32_t *outId) {
    if (IsEqualCLSID(clsid, CLSID_K60Cam_IMX800))  { *outId = K60CAM_SENSOR_IMX800;  return true; }
    if (IsEqualCLSID(clsid, CLSID_K60Cam_OV16A1Q)) { *outId = K60CAM_SENSOR_OV16A1Q; return true; }
    if (IsEqualCLSID(clsid, CLSID_K60Cam_OV08D10)) { *outId = K60CAM_SENSOR_OV08D10; return true; }
    if (IsEqualCLSID(clsid, CLSID_K60Cam_OV02B10)) { *outId = K60CAM_SENSOR_OV02B10; return true; }
    return false;
}

static uint32_t ReadRegDword(const char *valName, uint32_t defVal) {
    HKEY hk = NULL;
    DWORD v = defVal, sz = sizeof(v), t = 0;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "SOFTWARE\\K60CamHal", 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        if (RegQueryValueExA(hk, valName, NULL, &t, (BYTE *)&v, &sz) == ERROR_SUCCESS && t == REG_DWORD) {
            defVal = v;
        }
        RegCloseKey(hk);
    }
    return defVal;
}

static HRESULT CreateNv12MediaType(uint32_t w, uint32_t h, uint32_t fps, IMFMediaType **ppType, uint32_t mtRot = 0U) {
    IMFMediaType *mt = nullptr;
    HRESULT hr = MFCreateMediaType(&mt);
    if (FAILED(hr)) return hr;
    mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    mt->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE);
    mt->SetUINT32(MF_MT_FIXED_SIZE_SAMPLES, TRUE);
    uint32_t sampleSize = (w * h * 3U) / 2U;
    mt->SetUINT32(MF_MT_SAMPLE_SIZE, sampleSize);
    mt->SetUINT32(MF_MT_DEFAULT_STRIDE, w);
    MFSetAttributeSize(mt, MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(mt, MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(mt, MF_MT_FRAME_RATE_RANGE_MIN, fps, 1);
    MFSetAttributeRatio(mt, MF_MT_FRAME_RATE_RANGE_MAX, fps, 1);
    MFSetAttributeRatio(mt, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    mt->SetUINT32(MF_MT_AVG_BITRATE, sampleSize * fps * 8U);
    mt->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT601);
    mt->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    if (mtRot == 90U || mtRot == 180U || mtRot == 270U) {
        mt->SetUINT32(K60_MF_MT_VIDEO_ROTATION, mtRot);
    }
    *ppType = mt;
    return S_OK;
}

class CK60MediaSource;

/* ============================================================================
 * CK60MediaStream (K60_IMFMediaStream2 + IMFMediaStream)
 * ========================================================================== */
class CK60MediaStream final : public K60_IMFMediaStream2 {
    std::atomic<long> m_ref{1};
    CRITICAL_SECTION  m_cs;
    CK60MediaSource  *m_parent;
    IMFStreamDescriptor *m_sd;
    IMFMediaEventQueue  *m_eq;
    K60_MF_STREAM_STATE  m_state;
    bool              m_shutdown;
    bool              m_active;
    uint32_t          m_streamId;

    /* Pending RequestSample tokens serviced by worker thread */
    std::deque<IUnknown *> m_tokens;
    HANDLE            m_tokenEvent;
    HANDLE            m_stopEvent;
    HANDLE            m_thread;

    uint32_t          m_outW;
    uint32_t          m_outH;

public:
    CK60MediaStream(CK60MediaSource *parent, IMFStreamDescriptor *sd, uint32_t streamId, uint32_t w, uint32_t h)
        : m_parent(parent), m_sd(sd), m_eq(nullptr), m_state(K60_MF_STREAM_STATE_STOPPED),
          m_shutdown(false), m_active(false), m_streamId(streamId),
          m_tokenEvent(NULL), m_stopEvent(NULL), m_thread(NULL), m_outW(w), m_outH(h) {
        g_DllRefs++;
        InitializeCriticalSection(&m_cs);
        if (m_sd) m_sd->AddRef();
        MFCreateEventQueue(&m_eq);
        m_tokenEvent = CreateEventW(NULL, FALSE, FALSE, NULL);
        m_stopEvent  = CreateEventW(NULL, TRUE, FALSE, NULL);
    }

    ~CK60MediaStream() {
        StopWorker();
        if (m_eq) { m_eq->Shutdown(); m_eq->Release(); }
        if (m_sd) m_sd->Release();
        if (m_tokenEvent) CloseHandle(m_tokenEvent);
        if (m_stopEvent) CloseHandle(m_stopEvent);
        DeleteCriticalSection(&m_cs);
        g_DllRefs--;
    }

    /* IUnknown */
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) ||
            IsEqualIID(riid, IID_IMFMediaEventGenerator) ||
            IsEqualIID(riid, IID_IMFMediaStream) ||
            IsEqualIID(riid, IID_K60_IMFMediaStream2)) {
            *ppv = static_cast<K60_IMFMediaStream2 *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        long r = --m_ref;
        if (r == 0) delete this;
        return (ULONG)r;
    }

    /* IMFMediaEventGenerator */
    HRESULT STDMETHODCALLTYPE GetEvent(DWORD dwFlags, IMFMediaEvent **ppEvent) override {
        if (m_shutdown) return MF_E_SHUTDOWN;
        return m_eq->GetEvent(dwFlags, ppEvent);
    }
    HRESULT STDMETHODCALLTYPE BeginGetEvent(IMFAsyncCallback *pCallback, IUnknown *punkState) override {
        if (m_shutdown) return MF_E_SHUTDOWN;
        return m_eq->BeginGetEvent(pCallback, punkState);
    }
    HRESULT STDMETHODCALLTYPE EndGetEvent(IMFAsyncResult *pResult, IMFMediaEvent **ppEvent) override {
        if (m_shutdown) return MF_E_SHUTDOWN;
        return m_eq->EndGetEvent(pResult, ppEvent);
    }
    HRESULT STDMETHODCALLTYPE QueueEvent(MediaEventType met, REFGUID guidExtendedType, HRESULT hrStatus, const PROPVARIANT *pvValue) override {
        if (m_shutdown) return MF_E_SHUTDOWN;
        return m_eq->QueueEventParamVar(met, guidExtendedType, hrStatus, pvValue);
    }

    /* IMFMediaStream */
    HRESULT STDMETHODCALLTYPE GetMediaSource(IMFMediaSource **ppMediaSource) override;
    HRESULT STDMETHODCALLTYPE GetStreamDescriptor(IMFStreamDescriptor **ppStreamDescriptor) override {
        if (!ppStreamDescriptor) return E_POINTER;
        if (m_shutdown) return MF_E_SHUTDOWN;
        *ppStreamDescriptor = m_sd;
        if (m_sd) m_sd->AddRef();
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE RequestSample(IUnknown *pToken) override {
        EnterCriticalSection(&m_cs);
        if (m_shutdown) { LeaveCriticalSection(&m_cs); return MF_E_SHUTDOWN; }
        if (m_state == K60_MF_STREAM_STATE_STOPPED) { LeaveCriticalSection(&m_cs); return MF_E_INVALIDREQUEST; }
        if (pToken) pToken->AddRef();
        m_tokens.push_back(pToken);
        SetEvent(m_tokenEvent);
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    /* IMFMediaStream2 */
    HRESULT STDMETHODCALLTYPE SetStreamState(K60_MF_STREAM_STATE value) override {
        bool needStart = false;
        bool needStop = false;
        EnterCriticalSection(&m_cs);
        if (m_shutdown) { LeaveCriticalSection(&m_cs); return MF_E_SHUTDOWN; }
        K60_MF_STREAM_STATE prev = m_state;
        m_state = value;
        if (value == K60_MF_STREAM_STATE_RUNNING) {
            /* Refresh current negotiated resolution from stream descriptor */
            IMFMediaTypeHandler *mth = nullptr;
            IMFMediaType *mt = nullptr;
            if (m_sd && SUCCEEDED(m_sd->GetMediaTypeHandler(&mth)) && SUCCEEDED(mth->GetCurrentMediaType(&mt))) {
                UINT32 w = 0, h = 0;
                if (SUCCEEDED(MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &w, &h)) && w >= 320 && h >= 240) {
                    m_outW = w; m_outH = h;
                }
                mt->Release();
            }
            if (mth) mth->Release();
            if (!m_thread) {
                ResetEvent(m_stopEvent);
                needStart = true;
            }
            SetEvent(m_tokenEvent);
        } else if (value == K60_MF_STREAM_STATE_STOPPED && prev != K60_MF_STREAM_STATE_STOPPED) {
            needStop = true;
        }
        LeaveCriticalSection(&m_cs);

        if (needStop) StopWorker();
        if (needStart) {
            EnterCriticalSection(&m_cs);
            if (!m_shutdown && m_state == K60_MF_STREAM_STATE_RUNNING && !m_thread) {
                m_thread = CreateThread(NULL, 0, WorkerProc, this, 0, NULL);
            }
            LeaveCriticalSection(&m_cs);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStreamState(K60_MF_STREAM_STATE *value) override {
        if (!value) return E_POINTER;
        EnterCriticalSection(&m_cs);
        *value = m_state;
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    bool IsActive() const { return m_active; }
    void SetActive(bool a) { m_active = a; }
    uint32_t GetStreamId() const { return m_streamId; }
    void StartStream(const PROPVARIANT *pStartTime, uint32_t w, uint32_t h);
    void StopStream();
    void PauseStream() {
        EnterCriticalSection(&m_cs);
        m_state = K60_MF_STREAM_STATE_PAUSED;
        if (m_eq) m_eq->QueueEventParamVar(MEStreamPaused, GUID_NULL, S_OK, nullptr);
        LeaveCriticalSection(&m_cs);
    }
    void ShutdownStream() {
        StopWorker();
        EnterCriticalSection(&m_cs);
        m_shutdown = true;
        m_state = K60_MF_STREAM_STATE_STOPPED;
        while (!m_tokens.empty()) {
            if (m_tokens.front()) m_tokens.front()->Release();
            m_tokens.pop_front();
        }
        if (m_eq) m_eq->Shutdown();
        LeaveCriticalSection(&m_cs);
    }

private:
    void StopWorker() {
        if (m_stopEvent) SetEvent(m_stopEvent);
        if (m_thread) {
            WaitForSingleObject(m_thread, 3000);
            CloseHandle(m_thread);
            m_thread = NULL;
        }
        EnterCriticalSection(&m_cs);
        while (!m_tokens.empty()) {
            if (m_tokens.front()) m_tokens.front()->Release();
            m_tokens.pop_front();
        }
        LeaveCriticalSection(&m_cs);
    }

    static DWORD WINAPI WorkerProc(LPVOID param);
    void RunWorker();
};

/* ============================================================================
 * CK60MediaSource (IMFMediaSourceEx + IMFGetService + IKsControl)
 * ========================================================================== */
class CK60MediaSource final : public IMFMediaSourceEx, public IMFGetService, public IKsControl, public K60_IMFSampleAllocatorControl {
    static constexpr int ZSL_SLOTS = 4;

    std::atomic<long> m_ref{1};
    CRITICAL_SECTION  m_cs;
    CRITICAL_SECTION  m_zslCs;
    uint32_t          m_sensorId;
    bool              m_shutdown;
    IMFMediaEventQueue *m_eq;
    IMFAttributes      *m_srcAttrs;
    IMFAttributes      *m_streamAttrs[2];
    IMFPresentationDescriptor *m_pd;
    CK60MediaStream    *m_streams[2];

    HANDLE            m_halHandle;
    K60HAL_STATUS     m_halStatus;
    K60HAL_SENSOR_CAP m_cap;
    K60IspState       m_isp;
    uint32_t          m_outW;
    uint32_t          m_outH;

    /* 4-frame ZSL RAW10 rolling history ring (zero-copy vector swap from preview stream) */
    struct ZslSlot {
        std::vector<uint8_t> raw;
        uint32_t rawOffset = 0;
        uint32_t rawBytes = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t stride = 0;
        uint32_t seq = 0;
        LONGLONG ts = 0;
    };
    ZslSlot           m_zsl[ZSL_SLOTS];
    int               m_zslHead;
    int               m_zslCount;

    /* Async Extended Camera Control event subscribers (KSEVENTSETID_ExtendedCameraControl) */
    struct ExtEventSub {
        ULONG  id;
        ULONG  notifyType;
        HANDLE handle;
        LONG   semAdjust;
        bool   oneShot;
    };
    std::vector<ExtEventSub> m_extEvents;
    bool              m_focusEventPending;

    /* Active Tap-to-Meter (AE) and Tap-to-Focus (AF) ROI state */
    bool              m_hasAeRoi;
    K60_EXTPROP_ROI_ENTRY m_aeRoi;
    bool              m_hasAfRoi;
    K60_EXTPROP_ROI_ENTRY m_afRoi;

    /* Rear PM8550 Flash / Torch state (sensors 0, 2, 3) */
    bool              m_hasFlash;
    ULONGLONG         m_flashFlags;
    ULONGLONG         m_torchFlags;
    ULONG             m_torchPower; /* 0..100 */

public:
    CK60MediaSource(uint32_t sensorId, IMFAttributes *actAttrs = nullptr)
        : m_sensorId(sensorId), m_shutdown(false), m_eq(nullptr),
          m_srcAttrs(nullptr), m_pd(nullptr),
          m_halHandle(INVALID_HANDLE_VALUE), m_outW(1280), m_outH(720),
          m_zslHead(0), m_zslCount(0),
          m_focusEventPending(false), m_hasAeRoi(false), m_hasAfRoi(false),
          m_hasFlash(sensorId != K60CAM_SENSOR_OV16A1Q),
          m_flashFlags(K60_EXT_FLASH_OFF), m_torchFlags(K60_EXT_TORCH_OFF), m_torchPower(60UL) {
        g_DllRefs++;
        m_streamAttrs[0] = m_streamAttrs[1] = nullptr;
        m_streams[0] = m_streams[1] = nullptr;
        InitializeCriticalSection(&m_cs);
        InitializeCriticalSection(&m_zslCs);
        memset(&m_halStatus, 0, sizeof(m_halStatus));
        memset(&m_cap, 0, sizeof(m_cap));
        memset(&m_isp, 0, sizeof(m_isp));
        memset(&m_aeRoi, 0, sizeof(m_aeRoi));
        memset(&m_afRoi, 0, sizeof(m_afRoi));
        InitDefaults(actAttrs);
    }

    ~CK60MediaSource() {
        Shutdown();
        for (int i = 0; i < 2; i++) {
            if (m_streams[i]) m_streams[i]->Release();
            if (m_streamAttrs[i]) m_streamAttrs[i]->Release();
        }
        if (m_pd) m_pd->Release();
        if (m_srcAttrs) m_srcAttrs->Release();
        if (m_eq) m_eq->Release();
        DeleteCriticalSection(&m_zslCs);
        DeleteCriticalSection(&m_cs);
        g_DllRefs--;
    }

    void InitDefaults(IMFAttributes *actAttrs) {
        MFCreateEventQueue(&m_eq);
        MFCreateAttributes(&m_srcAttrs, 8);
        if (actAttrs && m_srcAttrs) actAttrs->CopyAllItems(m_srcAttrs);
        m_srcAttrs->SetGUID(K60_MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, K60_MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
        m_srcAttrs->SetUINT32(K60_MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, 1);

        /* Attach mandatory KSCAMERAPROFILE_Legacy SensorProfileCollection for Windows 11 FrameServer */
        const wchar_t *dlls[3] = { L"mfsensorgroup.dll", L"mf.dll", L"mfplat.dll" };
        PFN_MFCreateSensorProfileCollection pfnCol = nullptr;
        PFN_MFCreateSensorProfile pfnProf = nullptr;
        for (int i = 0; i < 3 && (!pfnCol || !pfnProf); i++) {
            HMODULE hm = LoadLibraryW(dlls[i]);
            if (hm) {
                if (!pfnCol)  pfnCol  = (PFN_MFCreateSensorProfileCollection)GetProcAddress(hm, "MFCreateSensorProfileCollection");
                if (!pfnProf) pfnProf = (PFN_MFCreateSensorProfile)GetProcAddress(hm, "MFCreateSensorProfile");
            }
        }
        if (pfnCol && pfnProf) {
            K60_IMFSensorProfileCollection *col = nullptr;
            K60_IMFSensorProfile *prof = nullptr;
            if (SUCCEEDED(pfnCol(&col)) && col) {
                if (SUCCEEDED(pfnProf(K60_KSCAMERAPROFILE_Legacy, 0, nullptr, &prof)) && prof) {
                    prof->AddProfileFilter(0, L"((RES==;FRT<=30,1;SUT==))");
                    prof->AddProfileFilter(1, L"((RES==;FRT<=30,1;SUT==))");
                    col->AddProfile(prof);
                    prof->Release();
                }
                m_srcAttrs->SetUnknown(K60_MF_DEVICEMFT_SENSORPROFILE_COLLECTION, col);
                col->Release();
            }
        }

        MFCreateAttributes(&m_streamAttrs[0], 8);
        m_streamAttrs[0]->SetGUID(K60_MF_DEVICESTREAM_STREAM_CATEGORY, K60_PINNAME_VIDEO_CAPTURE);
        m_streamAttrs[0]->SetUINT32(K60_MF_DEVICESTREAM_STREAM_ID, 0);
        m_streamAttrs[0]->SetUINT32(K60_MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
        m_streamAttrs[0]->SetUINT32(K60_MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, 1);

        MFCreateAttributes(&m_streamAttrs[1], 8);
        m_streamAttrs[1]->SetGUID(K60_MF_DEVICESTREAM_STREAM_CATEGORY, K60_PINNAME_IMAGE);
        m_streamAttrs[1]->SetUINT32(K60_MF_DEVICESTREAM_STREAM_ID, 1);
        m_streamAttrs[1]->SetUINT32(K60_MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
        m_streamAttrs[1]->SetUINT32(K60_MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, 1);

        /* Default sensor caps (overridden from K60CamHal on Start) */
        m_cap.sensor_id = m_sensorId;
        if (m_sensorId == K60CAM_SENSOR_IMX800) {
            m_cap.min_exp_lines = 16; m_cap.max_exp_lines = 7436; m_cap.default_exp_lines = 7436;
            m_cap.min_gain_x256 = 256; m_cap.max_gain_x256 = 16384; m_cap.default_gain_x256 = 366;
            m_cap.has_vcm = 1; m_cap.max_focus_pos = 1023;
        } else if (m_sensorId == K60CAM_SENSOR_OV16A1Q) {
            m_cap.min_exp_lines = 8; m_cap.max_exp_lines = 3700; m_cap.default_exp_lines = 1800;
            m_cap.min_gain_x256 = 256; m_cap.max_gain_x256 = 3968; m_cap.default_gain_x256 = 256;
        } else if (m_sensorId == K60CAM_SENSOR_OV08D10) {
            m_cap.min_exp_lines = 16; m_cap.max_exp_lines = 4800; m_cap.default_exp_lines = 2400;
            m_cap.min_gain_x256 = 256; m_cap.max_gain_x256 = 3968; m_cap.default_gain_x256 = 768;
        } else {
            m_cap.min_exp_lines = 8; m_cap.max_exp_lines = 1200; m_cap.default_exp_lines = 800;
            m_cap.min_gain_x256 = 256; m_cap.max_gain_x256 = 3968; m_cap.default_gain_x256 = 512;
        }
        m_isp.Init(m_sensorId, m_cap.min_exp_lines, m_cap.max_exp_lines, m_cap.default_exp_lines,
                   m_cap.min_gain_x256, m_cap.max_gain_x256, m_cap.default_gain_x256, m_cap.has_vcm != 0);

        /* Expose NV12 modes:
         * - Rear cameras (Panel=BACK): Portrait-native (720x1280 / 1080x1920 / 768x1024, Soft-ISP 90deg CW)
         *   so Windows 11 Camera on K60 Pro's portrait-native OLED (1440x3200, DMDO_270) auto-rotates +270 -> 0deg 16:9!
         * - Front camera (Panel=FRONT): Landscape (1280x720 / 1920x1080 / 1024x768, 0deg) since Windows Camera
         *   only mirrors Front horizontally without applying 270deg rotation. */
        const bool isFront = (m_sensorId == K60CAM_SENSOR_OV16A1Q);
        const bool portraitMode = isFront
            ? (ReadRegDword("FrontPortraitMode", 0U) != 0U)
            : (ReadRegDword("PortraitMode", 1U) != 0U);
        uint32_t mtRot = ReadRegDword("ForceMtRotation", 0U);
        if (mtRot == 0U && (m_sensorId == K60CAM_SENSOR_OV08D10 || m_sensorId == K60CAM_SENSOR_OV02B10)) {
            mtRot = ReadRegDword("AuxRearMtRot", 0U);
        }
        IMFMediaType *types[3] = { nullptr, nullptr, nullptr };
        DWORD nTypes = 0;
        if (portraitMode) {
            CreateNv12MediaType(720, 1280, 30, &types[nTypes++], mtRot);
            if (m_sensorId != K60CAM_SENSOR_OV02B10) {
                CreateNv12MediaType(1080, 1920, 30, &types[nTypes++], mtRot);
            }
            CreateNv12MediaType(768, 1024, 30, &types[nTypes++], mtRot);
        } else {
            CreateNv12MediaType(1280, 720, 30, &types[nTypes++], mtRot);
            if (m_sensorId != K60CAM_SENSOR_OV02B10) {
                CreateNv12MediaType(1920, 1080, 30, &types[nTypes++], mtRot);
            }
            CreateNv12MediaType(1024, 768, 30, &types[nTypes++], mtRot);
        }

        /* Stream 1 (Still Photo Pin - PINNAME_IMAGE): Full native sensor resolution! */
        IMFMediaType *photoTypes[3] = { nullptr, nullptr, nullptr };
        DWORD nPhotoTypes = 0;
        uint32_t defPhotoW = 3072, defPhotoH = 4096;
        if (m_sensorId == K60CAM_SENSOR_IMX800) {
            if (portraitMode) {
                CreateNv12MediaType(3072, 4096, 30, &photoTypes[nPhotoTypes++], mtRot); /* 12.6 MP 4:3 */
                CreateNv12MediaType(2304, 4096, 30, &photoTypes[nPhotoTypes++], mtRot); /* 9.4 MP 16:9 */
                CreateNv12MediaType(1080, 1920, 30, &photoTypes[nPhotoTypes++], mtRot);
                defPhotoW = 3072; defPhotoH = 4096;
            } else {
                CreateNv12MediaType(4096, 3072, 30, &photoTypes[nPhotoTypes++], mtRot);
                CreateNv12MediaType(4096, 2304, 30, &photoTypes[nPhotoTypes++], mtRot);
                defPhotoW = 4096; defPhotoH = 3072;
            }
        } else if (m_sensorId == K60CAM_SENSOR_OV16A1Q) {
            if (portraitMode) {
                CreateNv12MediaType(1728, 2304, 30, &photoTypes[nPhotoTypes++], mtRot);
                CreateNv12MediaType(1296, 2304, 30, &photoTypes[nPhotoTypes++], mtRot);
                defPhotoW = 1728; defPhotoH = 2304;
            } else {
                CreateNv12MediaType(2304, 1728, 30, &photoTypes[nPhotoTypes++], mtRot); /* 4.0 MP 4:3 */
                CreateNv12MediaType(2304, 1296, 30, &photoTypes[nPhotoTypes++], mtRot); /* 3.0 MP 16:9 */
                defPhotoW = 2304; defPhotoH = 1728;
            }
        } else if (m_sensorId == K60CAM_SENSOR_OV08D10) {
            if (portraitMode) {
                CreateNv12MediaType(2448, 3264, 30, &photoTypes[nPhotoTypes++], mtRot); /* 8.0 MP 4:3 */
                CreateNv12MediaType(1836, 3264, 30, &photoTypes[nPhotoTypes++], mtRot); /* 6.0 MP 16:9 */
                defPhotoW = 2448; defPhotoH = 3264;
            } else {
                CreateNv12MediaType(3264, 2448, 30, &photoTypes[nPhotoTypes++], mtRot);
                CreateNv12MediaType(3264, 1836, 30, &photoTypes[nPhotoTypes++], mtRot);
                defPhotoW = 3264; defPhotoH = 2448;
            }
        } else { /* OV02B10 Macro */
            if (portraitMode) {
                CreateNv12MediaType(1200, 1600, 30, &photoTypes[nPhotoTypes++], mtRot); /* 2.0 MP 4:3 */
                CreateNv12MediaType(900,  1600, 30, &photoTypes[nPhotoTypes++], mtRot); /* 1.4 MP 16:9 */
                defPhotoW = 1200; defPhotoH = 1600;
            } else {
                CreateNv12MediaType(1600, 1200, 30, &photoTypes[nPhotoTypes++], mtRot);
                CreateNv12MediaType(1600, 900,  30, &photoTypes[nPhotoTypes++], mtRot);
                defPhotoW = 1600; defPhotoH = 1200;
            }
        }

        IMFStreamDescriptor *sds[2] = { nullptr, nullptr };
        if (SUCCEEDED(MFCreateStreamDescriptor(0, nTypes, types, &sds[0])) &&
            SUCCEEDED(MFCreateStreamDescriptor(1, nPhotoTypes, photoTypes, &sds[1]))) {
            sds[0]->SetGUID(K60_MF_DEVICESTREAM_STREAM_CATEGORY, K60_PINNAME_VIDEO_CAPTURE);
            sds[0]->SetUINT32(K60_MF_DEVICESTREAM_STREAM_ID, 0);
            sds[0]->SetUINT32(K60_MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
            sds[0]->SetUINT32(K60_MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, 1);

            sds[1]->SetGUID(K60_MF_DEVICESTREAM_STREAM_CATEGORY, K60_PINNAME_IMAGE);
            sds[1]->SetUINT32(K60_MF_DEVICESTREAM_STREAM_ID, 1);
            sds[1]->SetUINT32(K60_MF_DEVICESTREAM_FRAMESERVER_SHARED, 1);
            sds[1]->SetUINT32(K60_MF_DEVICESTREAM_ATTRIBUTE_FRAMESOURCE_TYPES, 1);

            IMFMediaTypeHandler *mth = nullptr;
            if (SUCCEEDED(sds[0]->GetMediaTypeHandler(&mth))) {
                mth->SetCurrentMediaType(types[0]);
                mth->Release();
            }
            if (SUCCEEDED(sds[1]->GetMediaTypeHandler(&mth))) {
                mth->SetCurrentMediaType(photoTypes[0]);
                mth->Release();
            }
            MFCreatePresentationDescriptor(2, sds, &m_pd);
            if (m_pd) {
                m_pd->SelectStream(0);
                m_pd->DeselectStream(1);
            }
            m_outW = portraitMode ? 720 : 1280;
            m_outH = portraitMode ? 1280 : 720;
            m_streams[0] = new CK60MediaStream(this, sds[0], 0, m_outW, m_outH);
            m_streams[1] = new CK60MediaStream(this, sds[1], 1, defPhotoW, defPhotoH);
        }
        if (sds[0]) sds[0]->Release();
        if (sds[1]) sds[1]->Release();
        for (DWORD i = 0; i < nTypes; i++) {
            if (types[i]) types[i]->Release();
        }
        for (DWORD i = 0; i < nPhotoTypes; i++) {
            if (photoTypes[i]) photoTypes[i]->Release();
        }
    }

    /* IUnknown */
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) ||
            IsEqualIID(riid, IID_IMFMediaEventGenerator) ||
            IsEqualIID(riid, IID_IMFMediaSource) ||
            IsEqualIID(riid, IID_IMFMediaSourceEx)) {
            *ppv = static_cast<IMFMediaSourceEx *>(this);
            AddRef();
            return S_OK;
        }
        if (IsEqualIID(riid, IID_IMFGetService)) {
            *ppv = static_cast<IMFGetService *>(this);
            AddRef();
            return S_OK;
        }
        if (IsEqualIID(riid, K60_IID_IKsControl)) {
            *ppv = static_cast<IKsControl *>(this);
            AddRef();
            return S_OK;
        }
        if (IsEqualIID(riid, K60_IID_IMFSampleAllocatorControl)) {
            *ppv = static_cast<K60_IMFSampleAllocatorControl *>(this);
            AddRef();
            return S_OK;
        }
        if (IsEqualIID(riid, IID_IMFAttributes) && m_srcAttrs) {
            *ppv = m_srcAttrs;
            m_srcAttrs->AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    void CopyActivateAttributes(IMFAttributes *actAttrs) {
        if (actAttrs && m_srcAttrs) actAttrs->CopyAllItems(m_srcAttrs);
    }

    /* IMFSampleAllocatorControl */
    HRESULT STDMETHODCALLTYPE SetDefaultAllocator(DWORD dwOutputStreamID, IUnknown *pAllocator) override {
        (void)dwOutputStreamID; (void)pAllocator;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAllocatorUsage(DWORD dwOutputStreamID, DWORD *pdwInputStreamID, K60_MFSampleAllocatorUsage *peUsage) override {
        (void)dwOutputStreamID;
        if (pdwInputStreamID) *pdwInputStreamID = 0;
        if (peUsage) *peUsage = K60_MFSampleAllocatorUsage_DoesNotUseProvidedAllocator;
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        long r = --m_ref;
        if (r == 0) delete this;
        return (ULONG)r;
    }

    /* IMFMediaEventGenerator */
    HRESULT STDMETHODCALLTYPE GetEvent(DWORD dwFlags, IMFMediaEvent **ppEvent) override {
        return m_shutdown ? MF_E_SHUTDOWN : m_eq->GetEvent(dwFlags, ppEvent);
    }
    HRESULT STDMETHODCALLTYPE BeginGetEvent(IMFAsyncCallback *pCallback, IUnknown *punkState) override {
        return m_shutdown ? MF_E_SHUTDOWN : m_eq->BeginGetEvent(pCallback, punkState);
    }
    HRESULT STDMETHODCALLTYPE EndGetEvent(IMFAsyncResult *pResult, IMFMediaEvent **ppEvent) override {
        return m_shutdown ? MF_E_SHUTDOWN : m_eq->EndGetEvent(pResult, ppEvent);
    }
    HRESULT STDMETHODCALLTYPE QueueEvent(MediaEventType met, REFGUID guidExtendedType, HRESULT hrStatus, const PROPVARIANT *pvValue) override {
        return m_shutdown ? MF_E_SHUTDOWN : m_eq->QueueEventParamVar(met, guidExtendedType, hrStatus, pvValue);
    }

    /* IMFMediaSource */
    HRESULT STDMETHODCALLTYPE GetCharacteristics(DWORD *pdwCharacteristics) override {
        if (!pdwCharacteristics) return E_POINTER;
        if (m_shutdown) return MF_E_SHUTDOWN;
        *pdwCharacteristics = MFMEDIASOURCE_IS_LIVE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE CreatePresentationDescriptor(IMFPresentationDescriptor **ppPD) override {
        if (!ppPD) return E_POINTER;
        if (m_shutdown || !m_pd) return MF_E_SHUTDOWN;
        return m_pd->Clone(ppPD);
    }

    HRESULT STDMETHODCALLTYPE Start(IMFPresentationDescriptor *pPD, const GUID *pguidTimeFormat, const PROPVARIANT *pvarStartPosition) override {
        (void)pguidTimeFormat;
        EnterCriticalSection(&m_cs);
        if (m_shutdown) { LeaveCriticalSection(&m_cs); return MF_E_SHUTDOWN; }

        /* Inspect all streams in presentation descriptor (Stream 0 = Preview, Stream 1 = Still Photo) */
        bool selMask[2] = { true, false };
        uint32_t reqW[2] = { m_outW, (m_sensorId == K60CAM_SENSOR_IMX800 ? 3072U : 2304U) };
        uint32_t reqH[2] = { m_outH, (m_sensorId == K60CAM_SENSOR_IMX800 ? 4096U : 1728U) };
        UINT32 reqRot = 999;

        if (pPD) {
            DWORD sdCnt = 0;
            pPD->GetStreamDescriptorCount(&sdCnt);
            selMask[0] = false; selMask[1] = false;
            for (DWORD i = 0; i < sdCnt; i++) {
                BOOL sel = FALSE;
                IMFStreamDescriptor *sd = nullptr;
                if (SUCCEEDED(pPD->GetStreamDescriptorByIndex(i, &sel, &sd)) && sd) {
                    DWORD sid = i;
                    sd->GetStreamIdentifier(&sid);
                    if (sid < 2) {
                        selMask[sid] = (sel != FALSE);
                        IMFMediaTypeHandler *mth = nullptr;
                        IMFMediaType *mt = nullptr;
                        if (SUCCEEDED(sd->GetMediaTypeHandler(&mth)) && SUCCEEDED(mth->GetCurrentMediaType(&mt))) {
                            UINT32 w = 0, h = 0;
                            if (SUCCEEDED(MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &w, &h)) && w >= 320 && h >= 240) {
                                reqW[sid] = w; reqH[sid] = h;
                            }
                            if (sid == 0) mt->GetUINT32(K60_MF_MT_VIDEO_ROTATION, &reqRot);
                            mt->Release();
                        }
                        if (mth) mth->Release();
                    }
                    sd->Release();
                }
            }
        }
        if (selMask[0]) { m_outW = reqW[0]; m_outH = reqH[0]; }
        CamLog("Start req sensor=%u sel=[%d,%d] prev=%ux%u photo=%ux%u mtRot=%u",
               m_sensorId, (int)selMask[0], (int)selMask[1], reqW[0], reqH[0], reqW[1], reqH[1], reqRot);

        /* Open K60CamHal and start hardware stream if not already active */
        if (m_halHandle == INVALID_HANDLE_VALUE) {
            m_halHandle = CreateFileA(K60HAL_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (m_halHandle == INVALID_HANDLE_VALUE) {
                DWORD err = GetLastError();
                CamLog("Start sensor=%u CreateFile(%s) FAILED err=%lu", m_sensorId, K60HAL_USER_PATH, err);
                LeaveCriticalSection(&m_cs);
                return HRESULT_FROM_WIN32(err);
            }
            K60HAL_START_REQ sreq = { m_sensorId, 0, 0, 0 };
            DWORD ret = 0;
            if (!DeviceIoControl(m_halHandle, IOCTL_K60HAL_START_STREAM, &sreq, sizeof(sreq),
                                 &m_halStatus, sizeof(m_halStatus), &ret, NULL)) {
                DWORD err = GetLastError();
                CamLog("Start sensor=%u IOCTL_START FAILED err=%lu halErr=0x%x", m_sensorId, err, m_halStatus.last_error);
                CloseHandle(m_halHandle);
                m_halHandle = INVALID_HANDLE_VALUE;
                LeaveCriticalSection(&m_cs);
                return HRESULT_FROM_WIN32(err);
            }
            CamLog("Start sensor=%u OK %ux%u -> prev=%ux%u photo=%ux%u vcm=%u",
                   m_sensorId, m_halStatus.width, m_halStatus.height, reqW[0], reqH[0], reqW[1], reqH[1], m_halStatus.vcm_ok);

            EnterCriticalSection(&m_zslCs);
            m_zslHead = 0; m_zslCount = 0;
            LeaveCriticalSection(&m_zslCs);

            m_isp.Init(m_sensorId, m_cap.min_exp_lines, m_cap.max_exp_lines, m_cap.default_exp_lines,
                       m_cap.min_gain_x256, m_cap.max_gain_x256, m_cap.default_gain_x256, m_halStatus.vcm_ok != 0);
        }

        /* Emit MENewStream / MEUpdatedStream + MESourceStarted + MEStreamStarted */
        for (int i = 0; i < 2; i++) {
            if (!m_streams[i]) continue;
            if (selMask[i]) {
                MediaEventType ev = m_streams[i]->IsActive() ? MEUpdatedStream : MENewStream;
                m_streams[i]->SetActive(true);
                m_eq->QueueEventParamUnk(ev, GUID_NULL, S_OK, static_cast<IMFMediaStream *>(m_streams[i]));
            } else if (m_streams[i]->IsActive()) {
                m_streams[i]->StopStream();
                m_streams[i]->SetActive(false);
            }
        }
        PROPVARIANT varStart; PropVariantInit(&varStart);
        if (pvarStartPosition) varStart = *pvarStartPosition;
        m_eq->QueueEventParamVar(MESourceStarted, GUID_NULL, S_OK, &varStart);
        for (int i = 0; i < 2; i++) {
            if (selMask[i] && m_streams[i]) {
                m_streams[i]->StartStream(pvarStartPosition, reqW[i], reqH[i]);
            }
        }

        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Stop() override {
        EnterCriticalSection(&m_cs);
        if (m_shutdown) { LeaveCriticalSection(&m_cs); return MF_E_SHUTDOWN; }
        for (int i = 0; i < 2; i++) {
            if (m_streams[i]) { m_streams[i]->StopStream(); m_streams[i]->SetActive(false); }
        }
        CloseHalLocked();
        if (m_eq) m_eq->QueueEventParamVar(MESourceStopped, GUID_NULL, S_OK, nullptr);
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Pause() override {
        EnterCriticalSection(&m_cs);
        if (m_shutdown) { LeaveCriticalSection(&m_cs); return MF_E_SHUTDOWN; }
        for (int i = 0; i < 2; i++) {
            if (m_streams[i] && m_streams[i]->IsActive()) m_streams[i]->PauseStream();
        }
        if (m_eq) m_eq->QueueEventParamVar(MESourcePaused, GUID_NULL, S_OK, nullptr);
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Shutdown() override {
        EnterCriticalSection(&m_cs);
        if (!m_shutdown) {
            m_shutdown = true;
            for (int i = 0; i < 2; i++) {
                if (m_streams[i]) m_streams[i]->ShutdownStream();
            }
            CloseHalLocked();
            if (m_eq) m_eq->Shutdown();
        }
        LeaveCriticalSection(&m_cs);
        return S_OK;
    }

    /* IMFMediaSourceEx */
    HRESULT STDMETHODCALLTYPE GetSourceAttributes(IMFAttributes **ppAttributes) override {
        if (!ppAttributes) return E_POINTER;
        if (m_shutdown) return MF_E_SHUTDOWN;
        *ppAttributes = m_srcAttrs;
        if (m_srcAttrs) m_srcAttrs->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStreamAttributes(DWORD dwStreamIdentifier, IMFAttributes **ppAttributes) override {
        if (!ppAttributes) return E_POINTER;
        if (m_shutdown) return MF_E_SHUTDOWN;
        if (dwStreamIdentifier >= 2) return MF_E_INVALIDSTREAMNUMBER;
        *ppAttributes = m_streamAttrs[dwStreamIdentifier];
        if (m_streamAttrs[dwStreamIdentifier]) m_streamAttrs[dwStreamIdentifier]->AddRef();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetD3DManager(IUnknown *pManager) override {
        (void)pManager;
        return S_OK; /* Software memory buffers */
    }

    /* IMFGetService */
    HRESULT STDMETHODCALLTYPE GetService(REFGUID guidService, REFIID riid, LPVOID *ppvObject) override {
        (void)guidService;
        return QueryInterface(riid, ppvObject);
    }

    /* IKsControl - Native Windows Camera Pro Mode (Exposure, ISO, WB, Focus) */
    STDMETHODIMP KsProperty(PKSPROPERTY Property, ULONG PropertyLength,
                            LPVOID PropertyData, ULONG DataLength, ULONG *BytesReturned) noexcept override {
        if (!Property || PropertyLength < sizeof(KSPROPERTY)) return E_INVALIDARG;
        if (BytesReturned) *BytesReturned = 0;
        const bool isGet = (Property->Flags & KSPROPERTY_TYPE_GET) != 0;
        const bool isSet = (Property->Flags & KSPROPERTY_TYPE_SET) != 0;
        const bool isBasic = (Property->Flags & KSPROPERTY_TYPE_BASICSUPPORT) != 0;
        const bool isDefault = (Property->Flags & KSPROPERTY_TYPE_DEFAULTVALUES) != 0;

        EnterCriticalSection(&m_cs);
        HRESULT hr = HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);

        /* 1. Standard Camera Control (Exposure, Focus) */
        if (IsEqualGUID(Property->Set, K60_PROPSETID_VIDCAP_CAMERACONTROL)) {
            if (Property->Id == KSPROPERTY_CAMERACONTROL_EXPOSURE ||
                (Property->Id == KSPROPERTY_CAMERACONTROL_FOCUS && m_cap.has_vcm)) {
                const bool isExp = (Property->Id == KSPROPERTY_CAMERACONTROL_EXPOSURE);
                if (isBasic) {
                    if (DataLength >= sizeof(ULONG) && PropertyData) {
                        *(ULONG *)PropertyData = KSPROPERTY_SUPPORT_GET | KSPROPERTY_SUPPORT_SET;
                        if (BytesReturned) *BytesReturned = sizeof(ULONG);
                        hr = S_OK;
                    } else hr = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
                } else if (isGet && DataLength >= sizeof(KSPROPERTY_CAMERACONTROL_S) && PropertyData) {
                    auto *p = (KSPROPERTY_CAMERACONTROL_S *)PropertyData;
                    if (isExp) {
                        /* Map exp_lines to log2(seconds) in [-11 .. -5] */
                        double frac = (double)m_isp.curExp / (double)m_cap.max_exp_lines;
                        double sec = frac / 30.0;
                        p->Value = (LONG)floor(log2(sec < 1e-4 ? 1e-4 : sec) + 0.5);
                        p->Flags = m_isp.autoExposure ? KSPROPERTY_CAMERACONTROL_FLAGS_AUTO : KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
                    } else {
                        p->Value = (LONG)m_isp.curFocus;
                        p->Flags = m_isp.autoFocus ? KSPROPERTY_CAMERACONTROL_FLAGS_AUTO : KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
                    }
                    p->Capabilities = KSPROPERTY_CAMERACONTROL_FLAGS_AUTO | KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
                    if (BytesReturned) *BytesReturned = sizeof(KSPROPERTY_CAMERACONTROL_S);
                    hr = S_OK;
                } else if (isSet && DataLength >= sizeof(KSPROPERTY_CAMERACONTROL_S) && PropertyData) {
                    auto *p = (KSPROPERTY_CAMERACONTROL_S *)PropertyData;
                    if (isExp) {
                        m_isp.autoExposure = (p->Flags & KSPROPERTY_CAMERACONTROL_FLAGS_AUTO) != 0;
                        if (!m_isp.autoExposure) {
                            double sec = pow(2.0, (double)p->Value);
                            uint32_t lines = (uint32_t)(sec * 30.0 * (double)m_cap.max_exp_lines + 0.5);
                            if (lines < m_cap.min_exp_lines) lines = m_cap.min_exp_lines;
                            if (lines > m_cap.max_exp_lines) lines = m_cap.max_exp_lines;
                            m_isp.curExp = lines;
                            SendHalCtrlLocked(K60HAL_CTRL_EXPOSURE, lines, 0, 0);
                        }
                    } else {
                        m_isp.autoFocus = (p->Flags & KSPROPERTY_CAMERACONTROL_FLAGS_AUTO) != 0;
                        if (m_isp.autoFocus) {
                            m_isp.TriggerAutoFocus();
                        } else {
                            uint32_t pos = (p->Value < 0) ? 0U : ((p->Value > 1023) ? 1023U : (uint32_t)p->Value);
                            m_isp.curFocus = pos;
                            m_isp.afPhase = 0;
                            SendHalCtrlLocked(K60HAL_CTRL_FOCUS, 0, 0, pos);
                        }
                    }
                    hr = S_OK;
                } else if (isDefault) {
                    hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
                }
            }
        }
        /* 2. VideoProcAmp (Brightness/EV, White Balance, Gain/ISO) */
        else if (IsEqualGUID(Property->Set, K60_PROPSETID_VIDCAP_VIDEOPROCAMP)) {
            if (Property->Id == KSPROPERTY_VIDEOPROCAMP_BRIGHTNESS ||
                Property->Id == KSPROPERTY_VIDEOPROCAMP_WHITEBALANCE ||
                Property->Id == KSPROPERTY_VIDEOPROCAMP_GAIN) {
                if (isBasic && DataLength >= sizeof(ULONG) && PropertyData) {
                    *(ULONG *)PropertyData = KSPROPERTY_SUPPORT_GET | KSPROPERTY_SUPPORT_SET;
                    if (BytesReturned) *BytesReturned = sizeof(ULONG);
                    hr = S_OK;
                } else if (isGet && DataLength >= sizeof(KSPROPERTY_VIDEOPROCAMP_S) && PropertyData) {
                    auto *p = (KSPROPERTY_VIDEOPROCAMP_S *)PropertyData;
                    if (Property->Id == KSPROPERTY_VIDEOPROCAMP_BRIGHTNESS) {
                        p->Value = m_isp.evBias;
                        p->Flags = KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
                        p->Capabilities = KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
                    } else if (Property->Id == KSPROPERTY_VIDEOPROCAMP_WHITEBALANCE) {
                        p->Value = (LONG)m_isp.manualKelvin;
                        p->Flags = m_isp.autoWb ? KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO : KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
                        p->Capabilities = KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO | KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
                    } else {
                        p->Value = (LONG)((m_isp.curGain * 100U) / 256U); /* ISO 100..6400 */
                        p->Flags = m_isp.autoExposure ? KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO : KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
                        p->Capabilities = KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO | KSPROPERTY_VIDEOPROCAMP_FLAGS_MANUAL;
                    }
                    if (BytesReturned) *BytesReturned = sizeof(KSPROPERTY_VIDEOPROCAMP_S);
                    hr = S_OK;
                } else if (isSet && DataLength >= sizeof(KSPROPERTY_VIDEOPROCAMP_S) && PropertyData) {
                    auto *p = (KSPROPERTY_VIDEOPROCAMP_S *)PropertyData;
                    if (Property->Id == KSPROPERTY_VIDEOPROCAMP_BRIGHTNESS) {
                        m_isp.evBias = (p->Value < -100) ? -100 : ((p->Value > 100) ? 100 : p->Value);
                    } else if (Property->Id == KSPROPERTY_VIDEOPROCAMP_WHITEBALANCE) {
                        m_isp.autoWb = (p->Flags & KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO) != 0;
                        if (!m_isp.autoWb) {
                            uint32_t k = (p->Value < 2800) ? 2800U : ((p->Value > 6500) ? 6500U : (uint32_t)p->Value);
                            m_isp.manualKelvin = k;
                            m_isp.UpdateManualWbGains();
                        }
                    } else {
                        m_isp.autoExposure = (p->Flags & KSPROPERTY_VIDEOPROCAMP_FLAGS_AUTO) != 0;
                        if (!m_isp.autoExposure) {
                            uint32_t g256 = (uint32_t)((p->Value < 100 ? 100 : p->Value) * 256 / 100);
                            if (g256 < m_cap.min_gain_x256) g256 = m_cap.min_gain_x256;
                            if (g256 > m_cap.max_gain_x256) g256 = m_cap.max_gain_x256;
                            m_isp.curGain = g256;
                            SendHalCtrlLocked(K60HAL_CTRL_GAIN, 0, g256, 0);
                        }
                    }
                    hr = S_OK;
                }
            }
        }
        /* 2b. VideoControl (Independent Still Image Pin capability & photo trigger) */
        else if (IsEqualGUID(Property->Set, K60_PROPSETID_VIDCAP_VIDEOCONTROL)) {
            if (Property->Id == K60_KSPROP_VIDCTRL_CAPS) {
                if (isBasic) {
                    if (DataLength >= sizeof(ULONG) && PropertyData) {
                        *(ULONG *)PropertyData = KSPROPERTY_SUPPORT_GET;
                        if (BytesReturned) *BytesReturned = sizeof(ULONG);
                        hr = S_OK;
                    } else hr = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
                } else if (isGet && DataLength >= sizeof(K60_KSPROP_VIDCTRL_CAPS_S) && PropertyData) {
                    auto *out = (K60_KSPROP_VIDCTRL_CAPS_S *)PropertyData;
                    ULONG sidx = (PropertyLength >= sizeof(K60_KSPROP_VIDCTRL_CAPS_S))
                               ? ((const K60_KSPROP_VIDCTRL_CAPS_S *)Property)->StreamIndex
                               : out->StreamIndex;
                    out->StreamIndex = sidx;
                    out->VideoControlCaps = (sidx == 1UL) ? K60_VIDCTRL_FLAG_INDEPENDENT_IMAGE_PIN : 0UL;
                    if (BytesReturned) *BytesReturned = sizeof(K60_KSPROP_VIDCTRL_CAPS_S);
                    hr = S_OK;
                }
            } else if (Property->Id == K60_KSPROP_VIDCTRL_MODE) {
                if (isBasic) {
                    if (DataLength >= sizeof(ULONG) && PropertyData) {
                        *(ULONG *)PropertyData = KSPROPERTY_SUPPORT_GET | KSPROPERTY_SUPPORT_SET;
                        if (BytesReturned) *BytesReturned = sizeof(ULONG);
                        hr = S_OK;
                    } else hr = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
                } else if (isGet && DataLength >= sizeof(K60_KSPROP_VIDCTRL_MODE_S) && PropertyData) {
                    auto *out = (K60_KSPROP_VIDCTRL_MODE_S *)PropertyData;
                    ULONG sidx = (PropertyLength >= sizeof(K60_KSPROP_VIDCTRL_MODE_S))
                               ? ((const K60_KSPROP_VIDCTRL_MODE_S *)Property)->StreamIndex
                               : out->StreamIndex;
                    out->StreamIndex = sidx;
                    out->Mode = 0;
                    if (BytesReturned) *BytesReturned = sizeof(K60_KSPROP_VIDCTRL_MODE_S);
                    hr = S_OK;
                } else if (isSet && DataLength >= sizeof(K60_KSPROP_VIDCTRL_MODE_S) && PropertyData) {
                    auto *in = (const K60_KSPROP_VIDCTRL_MODE_S *)PropertyData;
                    CamLog("VidCtrl MODE SET sensor=%u stream=%lu mode=0x%lx", m_sensorId, in->StreamIndex, (unsigned long)in->Mode);
                    hr = S_OK;
                }
            }
        }
        /* 3. Extended Camera Controls (Win11 Camera App Pro Mode + Tap-to-Focus / Tap-to-Meter ROI) */
        else if (IsEqualGUID(Property->Set, K60_KSPROPERTYSETID_ExtendedCameraControl)) {
            const ULONG id = Property->Id;
            const bool supported = (id == K60_EXT_EXPOSUREMODE ||
                                    id == K60_EXT_ISO_ADVANCED ||
                                    id == K60_EXT_WHITEBALANCEMODE ||
                                    id == K60_EXT_EVCOMPENSATION ||
                                    id == K60_EXT_ROI_CONFIGCAPS ||
                                    id == K60_EXT_ROI_ISPCONTROL ||
                                    (m_hasFlash && (id == K60_EXT_TORCHMODE || id == K60_EXT_FLASHMODE)) ||
                                    (m_cap.has_vcm && (id == K60_EXT_FOCUSMODE || id == K60_EXT_FOCUSSTATE)));
            if (supported) {
                const bool getOnly = (id == K60_EXT_FOCUSSTATE || id == K60_EXT_ROI_CONFIGCAPS);
                const ULONG roiCapCnt = m_cap.has_vcm ? 2UL : 1UL;
                const ULONG activeRoiCtrls = (m_hasAeRoi ? 1UL : 0UL) + ((m_cap.has_vcm && m_hasAfRoi) ? 1UL : 0UL);
                ULONG needSz = (ULONG)sizeof(K60_EXTPROP_VP_PAYLOAD);
                if (id == K60_EXT_FOCUSSTATE || id == K60_EXT_TORCHMODE || id == K60_EXT_FLASHMODE) {
                    needSz = (ULONG)sizeof(K60_EXTPROP_VAL_PAYLOAD);
                } else if (id == K60_EXT_EVCOMPENSATION) {
                    needSz = (ULONG)sizeof(K60_EXTPROP_EV_PAYLOAD);
                } else if (id == K60_EXT_ROI_CONFIGCAPS) {
                    needSz = (ULONG)(sizeof(K60_EXTPROP_HEADER) + sizeof(K60_EXTPROP_ROI_CONFIGCAPSHEADER)
                                     + roiCapCnt * sizeof(K60_EXTPROP_ROI_CONFIGCAPS));
                } else if (id == K60_EXT_ROI_ISPCONTROL) {
                    needSz = isSet
                           ? (ULONG)(sizeof(K60_EXTPROP_HEADER) + sizeof(K60_EXTPROP_ROI_ISPCONTROLHEADER))
                           : (ULONG)(sizeof(K60_EXTPROP_HEADER) + sizeof(K60_EXTPROP_ROI_ISPCONTROLHEADER)
                                     + activeRoiCtrls * (sizeof(K60_EXTPROP_ROI_ISPCONTROL) + sizeof(K60_EXTPROP_ROI_ENTRY)));
                }

                if (isBasic) {
                    if (DataLength >= sizeof(ULONG) && PropertyData) {
                        *(ULONG *)PropertyData = KSPROPERTY_SUPPORT_GET | (getOnly ? 0UL : KSPROPERTY_SUPPORT_SET);
                        if (BytesReturned) *BytesReturned = sizeof(ULONG);
                        hr = S_OK;
                    } else {
                        if (BytesReturned) *BytesReturned = sizeof(ULONG);
                        hr = HRESULT_FROM_WIN32(ERROR_MORE_DATA);
                    }
                } else if (isSet && getOnly) {
                    hr = HRESULT_FROM_WIN32(ERROR_NOT_SUPPORTED);
                } else if (DataLength == 0 || !PropertyData) {
                    if (BytesReturned) *BytesReturned = needSz;
                    hr = HRESULT_FROM_WIN32(ERROR_MORE_DATA);
                } else if (DataLength < needSz) {
                    if (BytesReturned) *BytesReturned = needSz;
                    hr = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
                } else if (isGet && id == K60_EXT_TORCHMODE) {
                    auto *p = (K60_EXTPROP_VAL_PAYLOAD *)PropertyData;
                    memset(p, 0, sizeof(*p));
                    p->Header.Version = 1; p->Header.PinId = 0xFFFFFFFFUL; p->Header.Size = sizeof(*p);
                    p->Header.Capability = K60_EXT_TORCH_ON | K60_EXT_TORCH_ADJ_POWER;
                    p->Header.Flags = m_torchFlags;
                    p->Value.Value.ul = m_torchPower;
                    if (BytesReturned) *BytesReturned = sizeof(*p);
                    hr = S_OK;
                } else if (isSet && id == K60_EXT_TORCHMODE) {
                    auto *p = (K60_EXTPROP_VAL_PAYLOAD *)PropertyData;
                    m_torchFlags = p->Header.Flags & (K60_EXT_TORCH_ON | K60_EXT_TORCH_ADJ_POWER);
                    if (m_torchFlags & K60_EXT_TORCH_ADJ_POWER) {
                        ULONG pwr = p->Value.Value.ul;
                        if (pwr > 100UL) pwr = 100UL;
                        m_torchPower = pwr;
                    }
                    if (m_torchFlags != K60_EXT_TORCH_OFF) {
                        uint32_t ma = 30U + (uint32_t)((m_torchPower * 220UL) / 100UL); /* 30..250 mA safe continuous */
                        SendHalFlashLocked(K60HAL_FLASH_TORCH, ma, 0U);
                        CamLog("Torch ON sensor=%u pwr=%lu%% (%u mA)", m_sensorId, m_torchPower, ma);
                    } else {
                        SendHalFlashLocked(K60HAL_FLASH_OFF, 0U, 0U);
                        CamLog("Torch OFF sensor=%u", m_sensorId);
                    }
                    hr = S_OK;
                } else if (isGet && id == K60_EXT_FLASHMODE) {
                    auto *p = (K60_EXTPROP_VAL_PAYLOAD *)PropertyData;
                    memset(p, 0, sizeof(*p));
                    p->Header.Version = 1; p->Header.PinId = 0xFFFFFFFFUL; p->Header.Size = sizeof(*p);
                    p->Header.Capability = K60_EXT_FLASH_ON | K60_EXT_FLASH_AUTO | K60_EXT_FLASH_SINGLEFLASH;
                    p->Header.Flags = m_flashFlags;
                    p->Value.Value.ul = 0;
                    if (BytesReturned) *BytesReturned = sizeof(*p);
                    hr = S_OK;
                } else if (isSet && id == K60_EXT_FLASHMODE) {
                    auto *p = (K60_EXTPROP_VAL_PAYLOAD *)PropertyData;
                    if (p->Header.Flags & K60_EXT_FLASH_ON) m_flashFlags = K60_EXT_FLASH_ON;
                    else if (p->Header.Flags & K60_EXT_FLASH_AUTO) m_flashFlags = K60_EXT_FLASH_AUTO;
                    else m_flashFlags = K60_EXT_FLASH_OFF;
                    CamLog("Flash mode sensor=%u flg=0x%llx", m_sensorId, m_flashFlags);
                    hr = S_OK;
                } else if (isGet && id == K60_EXT_EXPOSUREMODE) {
                    auto *p = (K60_EXTPROP_VP_PAYLOAD *)PropertyData;
                    memset(p, 0, sizeof(*p));
                    p->Header.Version = 1; p->Header.PinId = 0xFFFFFFFFUL; p->Header.Size = sizeof(*p);
                    p->Header.Capability = K60_EXT_CAPS_ASYNCCONTROL | K60_EXT_FLAG_AUTO | K60_EXT_FLAG_MANUAL | K60_EXT_FLAG_LOCK;
                    p->Header.Flags = m_isp.autoExposure
                                    ? (m_isp.aeLocked ? K60_EXT_FLAG_LOCK : K60_EXT_FLAG_AUTO)
                                    : K60_EXT_FLAG_MANUAL;
                    p->Setting.Mode = 0;
                    p->Setting.Min = 5000; p->Setting.Max = 333333; p->Setting.Step = 1000;
                    ULONGLONG exp100ns = (ULONGLONG)(((double)m_isp.curExp / (double)m_cap.max_exp_lines) * 333333.0);
                    if (exp100ns < 5000ULL) exp100ns = 5000ULL;
                    if (exp100ns > 333333ULL) exp100ns = 333333ULL;
                    p->Setting.VideoProc.Value.ull = exp100ns;
                    if (BytesReturned) *BytesReturned = sizeof(*p);
                    hr = S_OK;
                } else if (isSet && id == K60_EXT_EXPOSUREMODE) {
                    auto *p = (K60_EXTPROP_VP_PAYLOAD *)PropertyData;
                    if (p->Header.Flags & K60_EXT_FLAG_LOCK) {
                        m_isp.autoExposure = true;
                        m_isp.aeLocked = true;
                    } else if (p->Header.Flags & K60_EXT_FLAG_AUTO) {
                        m_isp.autoExposure = true;
                        m_isp.aeLocked = false;
                    } else {
                        m_isp.autoExposure = false;
                        m_isp.aeLocked = false;
                        if (p->Setting.VideoProc.Value.ull > 0) {
                            uint32_t lines = (uint32_t)(((double)p->Setting.VideoProc.Value.ull / 333333.0) * (double)m_cap.max_exp_lines + 0.5);
                            if (lines < m_cap.min_exp_lines) lines = m_cap.min_exp_lines;
                            if (lines > m_cap.max_exp_lines) lines = m_cap.max_exp_lines;
                            m_isp.curExp = lines;
                            SendHalCtrlLocked(K60HAL_CTRL_EXPOSURE, lines, 0, 0);
                        }
                    }
                    SignalExtEventLocked(id);
                    hr = S_OK;
                } else if (isGet && id == K60_EXT_ISO_ADVANCED) {
                    auto *p = (K60_EXTPROP_VP_PAYLOAD *)PropertyData;
                    memset(p, 0, sizeof(*p));
                    p->Header.Version = 1; p->Header.PinId = 0xFFFFFFFFUL; p->Header.Size = sizeof(*p);
                    p->Header.Capability = K60_EXT_CAPS_ASYNCCONTROL | K60_EXT_ISO_AUTO | K60_EXT_ISO_MANUAL;
                    p->Header.Flags = m_isp.autoExposure ? K60_EXT_ISO_AUTO : K60_EXT_ISO_MANUAL;
                    LONG maxIso = (LONG)((m_cap.max_gain_x256 * 100U) / 256U);
                    if (maxIso < 400) maxIso = 400;
                    p->Setting.Mode = 0;
                    p->Setting.Min = 100; p->Setting.Max = maxIso; p->Setting.Step = 50;
                    ULONG curIso = (ULONG)((m_isp.curGain * 100U) / 256U);
                    if (curIso < 100UL) curIso = 100UL;
                    if (curIso > (ULONG)maxIso) curIso = (ULONG)maxIso;
                    p->Setting.VideoProc.Value.ul = curIso;
                    if (BytesReturned) *BytesReturned = sizeof(*p);
                    hr = S_OK;
                } else if (isSet && id == K60_EXT_ISO_ADVANCED) {
                    auto *p = (K60_EXTPROP_VP_PAYLOAD *)PropertyData;
                    m_isp.autoExposure = (p->Header.Flags & K60_EXT_ISO_AUTO) != 0;
                    if (!m_isp.autoExposure && p->Setting.VideoProc.Value.ul > 0) {
                        uint32_t g256 = (uint32_t)((p->Setting.VideoProc.Value.ul * 256ULL) / 100ULL);
                        if (g256 < m_cap.min_gain_x256) g256 = m_cap.min_gain_x256;
                        if (g256 > m_cap.max_gain_x256) g256 = m_cap.max_gain_x256;
                        m_isp.curGain = g256;
                        SendHalCtrlLocked(K60HAL_CTRL_GAIN, 0, g256, 0);
                    }
                    SignalExtEventLocked(id);
                    hr = S_OK;
                } else if (isGet && id == K60_EXT_WHITEBALANCEMODE) {
                    auto *p = (K60_EXTPROP_VP_PAYLOAD *)PropertyData;
                    memset(p, 0, sizeof(*p));
                    p->Header.Version = 1; p->Header.PinId = 0xFFFFFFFFUL; p->Header.Size = sizeof(*p);
                    p->Header.Capability = K60_EXT_CAPS_ASYNCCONTROL | K60_EXT_FLAG_AUTO | K60_EXT_FLAG_MANUAL | K60_EXT_FLAG_LOCK;
                    p->Header.Flags = m_isp.autoWb ? K60_EXT_FLAG_AUTO : K60_EXT_FLAG_MANUAL;
                    p->Setting.Mode = K60_EXT_WB_TEMPERATURE;
                    p->Setting.Min = 2800; p->Setting.Max = 6500; p->Setting.Step = 100;
                    ULONG k = m_isp.manualKelvin;
                    if (k < 2800UL) k = 2800UL;
                    if (k > 6500UL) k = 6500UL;
                    p->Setting.VideoProc.Value.ul = k;
                    if (BytesReturned) *BytesReturned = sizeof(*p);
                    hr = S_OK;
                } else if (isSet && id == K60_EXT_WHITEBALANCEMODE) {
                    auto *p = (K60_EXTPROP_VP_PAYLOAD *)PropertyData;
                    if (p->Header.Flags & K60_EXT_FLAG_LOCK) {
                        m_isp.autoWb = false;
                    } else {
                        m_isp.autoWb = (p->Header.Flags & K60_EXT_FLAG_AUTO) != 0;
                        if (!m_isp.autoWb) {
                            uint32_t k = (p->Setting.VideoProc.Value.ul < 2800) ? 2800U : ((p->Setting.VideoProc.Value.ul > 6500) ? 6500U : (uint32_t)p->Setting.VideoProc.Value.ul);
                            m_isp.manualKelvin = k;
                            m_isp.UpdateManualWbGains();
                        }
                    }
                    SignalExtEventLocked(id);
                    hr = S_OK;
                } else if (isGet && id == K60_EXT_EVCOMPENSATION) {
                    auto *p = (K60_EXTPROP_EV_PAYLOAD *)PropertyData;
                    memset(p, 0, sizeof(*p));
                    p->Header.Version = 1; p->Header.PinId = 0xFFFFFFFFUL; p->Header.Size = sizeof(*p);
                    p->Header.Capability = K60_EXT_CAPS_ASYNCCONTROL | K60_EXT_EV_STEP_SIXTH;
                    p->Header.Flags = K60_EXT_EV_STEP_SIXTH;
                    p->Ev.Mode = 0;
                    p->Ev.Min = -12; p->Ev.Max = 12;
                    LONG ev = (m_isp.evBias * 12) / 100;
                    if (ev < -12) ev = -12;
                    if (ev > 12) ev = 12;
                    p->Ev.Value = ev;
                    if (BytesReturned) *BytesReturned = sizeof(*p);
                    hr = S_OK;
                } else if (isSet && id == K60_EXT_EVCOMPENSATION) {
                    auto *p = (K60_EXTPROP_EV_PAYLOAD *)PropertyData;
                    LONG ev = (p->Ev.Value * 100) / 12;
                    m_isp.evBias = (ev < -100) ? -100 : ((ev > 100) ? 100 : ev);
                    SignalExtEventLocked(id);
                    hr = S_OK;
                } else if (isGet && id == K60_EXT_FOCUSMODE) {
                    auto *p = (K60_EXTPROP_VP_PAYLOAD *)PropertyData;
                    memset(p, 0, sizeof(*p));
                    p->Header.Version = 1; p->Header.PinId = 0xFFFFFFFFUL; p->Header.Size = sizeof(*p);
                    p->Header.Capability = K60_EXT_CAPS_ASYNCCONTROL | K60_EXT_CAPS_CANCELLABLE
                                         | K60_EXT_FOCUS_CONTINUOUS | K60_EXT_FLAG_AUTO | K60_EXT_FLAG_MANUAL | K60_EXT_FLAG_LOCK
                                         | K60_EXT_FOCUS_REGIONBASED | K60_EXT_FOCUS_RANGE_FULL;
                    p->Header.Flags = m_isp.autoFocus
                                    ? (K60_EXT_FOCUS_CONTINUOUS | K60_EXT_FOCUS_RANGE_FULL)
                                    : K60_EXT_FLAG_MANUAL;
                    p->Setting.Mode = 0;
                    p->Setting.Min = 0; p->Setting.Max = 1023; p->Setting.Step = 8;
                    p->Setting.VideoProc.Value.ul = (m_isp.curFocus > 1023U) ? 1023UL : (ULONG)m_isp.curFocus;
                    if (BytesReturned) *BytesReturned = sizeof(*p);
                    hr = S_OK;
                } else if (isSet && id == K60_EXT_FOCUSMODE) {
                    auto *p = (K60_EXTPROP_VP_PAYLOAD *)PropertyData;
                    if (p->Header.Flags & K60_EXT_FLAG_CANCELOP) {
                        m_isp.afPhase = 3;
                        m_focusEventPending = false;
                        SignalExtEventLocked(id);
                    } else if (p->Header.Flags & K60_EXT_FLAG_LOCK) {
                        m_isp.autoFocus = false;
                        m_isp.afPhase = 3;
                        m_focusEventPending = false;
                        SignalExtEventLocked(id);
                    } else if (p->Header.Flags & (K60_EXT_FOCUS_CONTINUOUS | K60_EXT_FLAG_AUTO | K60_EXT_FOCUS_REGIONBASED)) {
                        m_isp.TriggerAutoFocus();
                        if (m_halHandle != INVALID_HANDLE_VALUE && (p->Header.Flags & (K60_EXT_FLAG_AUTO | K60_EXT_FOCUS_REGIONBASED))) {
                            m_focusEventPending = true;
                        } else {
                            m_focusEventPending = false;
                            SignalExtEventLocked(id);
                        }
                    } else {
                        m_isp.autoFocus = false;
                        m_isp.afPhase = 0;
                        m_focusEventPending = false;
                        uint32_t pos = (p->Setting.VideoProc.Value.ul > 1023) ? 1023U : (uint32_t)p->Setting.VideoProc.Value.ul;
                        m_isp.curFocus = pos;
                        SendHalCtrlLocked(K60HAL_CTRL_FOCUS, 0, 0, pos);
                        SignalExtEventLocked(id);
                    }
                    hr = S_OK;
                } else if (isGet && id == K60_EXT_FOCUSSTATE) {
                    auto *p = (K60_EXTPROP_VAL_PAYLOAD *)PropertyData;
                    memset(p, 0, sizeof(*p));
                    p->Header.Version = 1; p->Header.PinId = 0xFFFFFFFFUL; p->Header.Size = sizeof(*p);
                    p->Value.Value.ul = (m_isp.afPhase == 1 || m_isp.afPhase == 2)
                                      ? K60_EXT_FOCUS_STATE_SEARCHING
                                      : K60_EXT_FOCUS_STATE_FOCUSED;
                    if (BytesReturned) *BytesReturned = sizeof(*p);
                    hr = S_OK;
                } else if (isGet && id == K60_EXT_ROI_CONFIGCAPS) {
                    BYTE *base = (BYTE *)PropertyData;
                    memset(base, 0, needSz);
                    auto *hdr = (K60_EXTPROP_HEADER *)base;
                    hdr->Version = 1; hdr->PinId = 0xFFFFFFFFUL; hdr->Size = needSz;
                    auto *chdr = (K60_EXTPROP_ROI_CONFIGCAPSHEADER *)(base + sizeof(K60_EXTPROP_HEADER));
                    chdr->Size = (ULONG)(sizeof(K60_EXTPROP_ROI_CONFIGCAPSHEADER) + roiCapCnt * sizeof(K60_EXTPROP_ROI_CONFIGCAPS));
                    chdr->ConfigCapCount = roiCapCnt;
                    auto *caps = (K60_EXTPROP_ROI_CONFIGCAPS *)(base + sizeof(K60_EXTPROP_HEADER) + sizeof(K60_EXTPROP_ROI_CONFIGCAPSHEADER));
                    caps[0].ControlId = K60_EXT_EXPOSUREMODE;
                    caps[0].MaxNumberOfROIs = 1;
                    caps[0].Capability = K60_EXT_FLAG_AUTO | K60_EXT_FLAG_LOCK;
                    if (m_cap.has_vcm) {
                        caps[1].ControlId = K60_EXT_FOCUSMODE;
                        caps[1].MaxNumberOfROIs = 1;
                        caps[1].Capability = K60_EXT_FLAG_AUTO | K60_EXT_FLAG_LOCK | K60_EXT_FOCUS_CONTINUOUS
                                           | K60_EXT_FOCUS_REGIONBASED | K60_EXT_FOCUS_RANGE_FULL;
                    }
                    if (BytesReturned) *BytesReturned = needSz;
                    hr = S_OK;
                } else if (isGet && id == K60_EXT_ROI_ISPCONTROL) {
                    BYTE *base = (BYTE *)PropertyData;
                    memset(base, 0, needSz);
                    auto *hdr = (K60_EXTPROP_HEADER *)base;
                    hdr->Version = 1; hdr->PinId = 0xFFFFFFFFUL; hdr->Size = needSz;
                    hdr->Capability = K60_EXT_CAPS_ASYNCCONTROL | K60_EXT_CAPS_CANCELLABLE;
                    auto *ihdr = (K60_EXTPROP_ROI_ISPCONTROLHEADER *)(base + sizeof(K60_EXTPROP_HEADER));
                    ihdr->Size = needSz - (ULONG)sizeof(K60_EXTPROP_HEADER);
                    ihdr->ControlCount = activeRoiCtrls;
                    BYTE *cur = base + sizeof(K60_EXTPROP_HEADER) + sizeof(K60_EXTPROP_ROI_ISPCONTROLHEADER);
                    if (m_hasAeRoi) {
                        auto *ic = (K60_EXTPROP_ROI_ISPCONTROL *)cur;
                        ic->ControlId = K60_EXT_EXPOSUREMODE;
                        ic->ROICount = 1;
                        ic->Result = 0;
                        cur += sizeof(K60_EXTPROP_ROI_ISPCONTROL);
                        memcpy(cur, &m_aeRoi, sizeof(m_aeRoi));
                        cur += sizeof(m_aeRoi);
                    }
                    if (m_cap.has_vcm && m_hasAfRoi) {
                        auto *ic = (K60_EXTPROP_ROI_ISPCONTROL *)cur;
                        ic->ControlId = K60_EXT_FOCUSMODE;
                        ic->ROICount = 1;
                        ic->Result = 0;
                        cur += sizeof(K60_EXTPROP_ROI_ISPCONTROL);
                        memcpy(cur, &m_afRoi, sizeof(m_afRoi));
                    }
                    if (BytesReturned) *BytesReturned = needSz;
                    hr = S_OK;
                } else if (isSet && id == K60_EXT_ROI_ISPCONTROL) {
                    const BYTE *base = (const BYTE *)PropertyData;
                    const auto *hdr = (const K60_EXTPROP_HEADER *)base;
                    if (hdr->Flags & K60_EXT_FLAG_CANCELOP) {
                        CamLog("ROI CANCEL sensor=%u", m_sensorId);
                        SignalExtEventLocked(id);
                        hr = S_OK;
                    } else {
                    const auto *ihdr = (const K60_EXTPROP_ROI_ISPCONTROLHEADER *)(base + sizeof(K60_EXTPROP_HEADER));
                    m_hasAeRoi = false;
                    m_hasAfRoi = false;
                    m_isp.ClearAeRoi();
                    m_isp.ClearAfRoi();

                    const BYTE *cur = base + sizeof(K60_EXTPROP_HEADER) + sizeof(K60_EXTPROP_ROI_ISPCONTROLHEADER);
                    const BYTE *end = base + DataLength;
                    for (ULONG c = 0; c < ihdr->ControlCount && (size_t)(end - cur) >= sizeof(K60_EXTPROP_ROI_ISPCONTROL); c++) {
                        const auto *ic = (const K60_EXTPROP_ROI_ISPCONTROL *)cur;
                        cur += sizeof(K60_EXTPROP_ROI_ISPCONTROL);
                        const size_t entriesBytes = (size_t)ic->ROICount * sizeof(K60_EXTPROP_ROI_ENTRY);
                        if ((size_t)(end - cur) < entriesBytes) break;
                        if (ic->ROICount > 0) {
                            const auto *e0 = (const K60_EXTPROP_ROI_ENTRY *)cur;
                            const float q31 = 2147483647.0f;
                            const float x0 = (float)e0->ROIInfo.Region.left   / q31;
                            const float y0 = (float)e0->ROIInfo.Region.top    / q31;
                            const float x1 = (float)e0->ROIInfo.Region.right  / q31;
                            const float y1 = (float)e0->ROIInfo.Region.bottom / q31;
                            if (ic->ControlId == K60_EXT_EXPOSUREMODE) {
                                m_aeRoi = *e0;
                                m_hasAeRoi = true;
                                m_isp.SetAeRoi(x0, y0, x1, y1, (e0->ROIInfo.Flags & K60_EXT_FLAG_LOCK) != 0);
                                CamLog("ROI AE sensor=%u rect=[%.3f,%.3f]-[%.3f,%.3f] flg=0x%llx",
                                       m_sensorId, x0, y0, x1, y1, e0->ROIInfo.Flags);
                            } else if (ic->ControlId == K60_EXT_FOCUSMODE && m_cap.has_vcm) {
                                m_afRoi = *e0;
                                m_hasAfRoi = true;
                                m_isp.SetAfRoi(x0, y0, x1, y1);
                                CamLog("ROI AF sensor=%u rect=[%.3f,%.3f]-[%.3f,%.3f] flg=0x%llx",
                                       m_sensorId, x0, y0, x1, y1, e0->ROIInfo.Flags);
                            }
                        }
                        cur += entriesBytes;
                    }
                    if (ihdr->ControlCount == 0) {
                        CamLog("ROI CLEAR sensor=%u", m_sensorId);
                    }
                    SignalExtEventLocked(id);
                    hr = S_OK;
                    }
                }
            }
            if (isSet && SUCCEEDED(hr) && id != K60_EXT_ROI_ISPCONTROL) {
                CamLog("ExtCtrl SET sensor=%u id=%lu inLen=%lu", m_sensorId, Property->Id, DataLength);
            }
        }

        LeaveCriticalSection(&m_cs);
        return hr;
    }

    STDMETHODIMP KsMethod(PKSMETHOD, ULONG, LPVOID, ULONG, ULONG *) noexcept override {
        return HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);
    }
    STDMETHODIMP KsEvent(PKSEVENT Event, ULONG EventLength, LPVOID EventData, ULONG DataLength, ULONG *BytesReturned) noexcept override {
        if (BytesReturned) *BytesReturned = 0;
        EnterCriticalSection(&m_cs);
        HRESULT hr = HRESULT_FROM_WIN32(ERROR_SET_NOT_FOUND);

        if (!Event || EventLength == 0) {
            /* Disable all events matching EventData (or all if !EventData) */
            if (EventData && DataLength >= sizeof(KSEVENTDATA)) {
                auto *ed = (const KSEVENTDATA *)EventData;
                for (size_t i = 0; i < m_extEvents.size(); ) {
                    if (m_extEvents[i].handle == ed->EventHandle.Event) {
                        m_extEvents.erase(m_extEvents.begin() + i);
                    } else i++;
                }
            } else {
                m_extEvents.clear();
            }
            hr = S_OK;
        } else if (EventLength >= sizeof(KSEVENT) && IsEqualGUID(Event->Set, K60_KSEVENTSETID_ExtendedCameraControl)) {
            if (Event->Flags & KSEVENT_TYPE_SETSUPPORT) {
                hr = S_OK;
            } else if (Event->Flags & KSEVENT_TYPE_BASICSUPPORT) {
                if (EventData && DataLength >= sizeof(ULONG)) {
                    *(ULONG *)EventData = KSEVENT_TYPE_ENABLE;
                    if (BytesReturned) *BytesReturned = sizeof(ULONG);
                    hr = S_OK;
                } else {
                    if (BytesReturned) *BytesReturned = sizeof(ULONG);
                    hr = HRESULT_FROM_WIN32(ERROR_MORE_DATA);
                }
            } else if (Event->Flags & (KSEVENT_TYPE_ENABLE | KSEVENT_TYPE_ONESHOT | KSEVENT_TYPE_ENABLEBUFFERED)) {
                if (EventData && DataLength >= sizeof(KSEVENTDATA)) {
                    auto *ed = (const KSEVENTDATA *)EventData;
                    if (ed->NotificationType == KSEVENTF_EVENT_HANDLE || ed->NotificationType == KSEVENTF_SEMAPHORE_HANDLE) {
                        ExtEventSub sub;
                        sub.id = Event->Id;
                        sub.notifyType = ed->NotificationType;
                        sub.handle = (ed->NotificationType == KSEVENTF_EVENT_HANDLE)
                                   ? ed->EventHandle.Event
                                   : ed->SemaphoreHandle.Semaphore;
                        sub.semAdjust = (ed->NotificationType == KSEVENTF_SEMAPHORE_HANDLE)
                                      ? ed->SemaphoreHandle.Adjustment : 0;
                        sub.oneShot = (Event->Flags & KSEVENT_TYPE_ONESHOT) != 0;
                        m_extEvents.push_back(sub);
                        hr = S_OK;
                    } else {
                        hr = E_INVALIDARG;
                    }
                } else {
                    hr = HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER);
                }
            }
        }

        LeaveCriticalSection(&m_cs);
        return hr;
    }

    /* Internal bridge used by CK60MediaStream worker thread */
    bool CaptureOneNv12Frame(uint32_t *ioLastSeq, std::vector<uint8_t> &rawScratch,
                             uint8_t *dstNv12, uint32_t dstW, uint32_t dstH, LONGLONG *outTimestamp100ns) {
        HANDLE h = INVALID_HANDLE_VALUE;
        EnterCriticalSection(&m_cs);
        h = m_halHandle;
        LeaveCriticalSection(&m_cs);
        if (h == INVALID_HANDLE_VALUE) return false;

        const size_t rawScratchSz = rawScratch.size();
        K60HAL_WAIT_REQ wreq = { *ioLastSeq, 500U };
        DWORD got = 0;
        if (!DeviceIoControl(h, IOCTL_K60HAL_WAIT_FRAME, &wreq, sizeof(wreq), rawScratch.data(), (DWORD)rawScratchSz, &got, NULL)) {
            DWORD err = GetLastError();
            if (err != ERROR_OPERATION_ABORTED && err != ERROR_NOT_READY) {
                CamLog("WAIT_FRAME sensor=%u seq=%u err=%lu", m_sensorId, *ioLastSeq, err);
            }
            return false;
        }
        const K60HAL_FRAME_HDR hdr = *(const K60HAL_FRAME_HDR *)rawScratch.data();
        if (got < sizeof(hdr) || hdr.magic != 0x4630364BU) return false;
        *ioLastSeq = hdr.frame_seq;

        LONGLONG frameTs = (hdr.qpc_freq > 0)
            ? (LONGLONG)((hdr.qpc_timestamp * 10000000ULL) / hdr.qpc_freq)
            : MFGetSystemTime();

        uint32_t ctrlMask = 0, newExp = 0, newGain = 0, newFocus = 0;
        EnterCriticalSection(&m_cs);
        bool isFront = (m_sensorId == K60CAM_SENSOR_OV16A1Q);
        bool flipH = isFront && (ReadRegDword("FrontFlipH", 0U) != 0U);
        uint32_t ispRot = 0U;
        if (dstH > dstW) {
            /* Portrait-native buffer:
             * Rear (Panel=BACK, DTS roll=90):  90deg CW -> WinCam DMDO_270 (+270) = 0deg upright!
             * Front(Panel=FRONT, DTS roll=270): 270deg CW -> WinCam DMDO_270 (+90) = 0deg upright! */
            ispRot = isFront ? ReadRegDword("FrontIspRot", 270U) : ReadRegDword("RearIspRot", 90U);
        }
        int prevAfPhase = m_isp.afPhase;
        m_isp.ProcessRaw10ToNv12(rawScratch.data() + sizeof(hdr), hdr.width, hdr.height, hdr.stride,
                                 dstNv12, dstW, dstH, flipH, false,
                                 &ctrlMask, &newExp, &newGain, &newFocus, ispRot);
        if (ctrlMask != 0U) SendHalCtrlLocked(ctrlMask, newExp, newGain, newFocus);
        if (m_focusEventPending && (m_isp.afPhase == 3 || m_isp.afPhase == 0) && prevAfPhase != m_isp.afPhase) {
            m_focusEventPending = false;
            SignalExtEventLocked(K60_EXT_FOCUSMODE);
            CamLog("AF locked sensor=%u pos=%u -> signaled FOCUSMODE", m_sensorId, m_isp.curFocus);
        }
        LeaveCriticalSection(&m_cs);

        /* Zero-copy swap into 4-slot ZSL ring (eliminates 15.7 MB memcpy per video frame!) */
        if (hdr.payload_bytes > 0 && sizeof(hdr) + hdr.payload_bytes <= got) {
            EnterCriticalSection(&m_zslCs);
            ZslSlot &slot = m_zsl[m_zslHead];
            slot.raw.swap(rawScratch);
            slot.rawOffset = (uint32_t)sizeof(hdr);
            slot.rawBytes  = hdr.payload_bytes;
            slot.width     = hdr.width;
            slot.height    = hdr.height;
            slot.stride    = hdr.stride;
            slot.seq       = hdr.frame_seq;
            slot.ts        = frameTs;
            m_zslHead = (m_zslHead + 1) % ZSL_SLOTS;
            if (m_zslCount < ZSL_SLOTS) m_zslCount++;
            LeaveCriticalSection(&m_zslCs);
            if (rawScratch.size() != rawScratchSz) rawScratch.resize(rawScratchSz);
        }

        if (outTimestamp100ns) *outTimestamp100ns = frameTs;
        return true;
    }

    /* High-Resolution Still Photo Capture (Stream 1: PINNAME_IMAGE) using 4-frame ZSL RAW10 Burst NR */
    bool CaptureStillNv12Frame(uint8_t *dstNv12, uint32_t dstW, uint32_t dstH,
                               LONGLONG *outTimestamp100ns,
                               std::vector<uint8_t> burstCopy[ZSL_SLOTS],
                               std::vector<uint16_t> &rawPlane) {
        ULONGLONG t0 = GetTickCount64();
        int nFrames = 0;
        uint32_t srcW = 0, srcH = 0, srcStride = 0;
        LONGLONG latestTs = 0;

        /* Optional PM8550 Strobe Flash for Rear Still Photos (FLASH_ON, or FLASH_AUTO in dim light) */
        bool fireStrobe = false;
        EnterCriticalSection(&m_cs);
        if (m_hasFlash && m_torchFlags == K60_EXT_TORCH_OFF && m_halHandle != INVALID_HANDLE_VALUE) {
            if (m_flashFlags == K60_EXT_FLASH_ON) {
                fireStrobe = true;
            } else if (m_flashFlags == K60_EXT_FLASH_AUTO) {
                bool isDim = (m_isp.curExp >= (m_cap.max_exp_lines * 3U) / 4U && m_isp.curGain >= 768U);
                fireStrobe = isDim;
            }
        }
        if (fireStrobe) {
            SendHalFlashLocked(K60HAL_FLASH_STROBE, 600U, 500U);
        }
        LeaveCriticalSection(&m_cs);

        if (fireStrobe) {
            /* Wait ~95ms (~3 frames) so fresh flash-illuminated frames arrive in ZSL ring */
            uint32_t startSeq = 0;
            EnterCriticalSection(&m_zslCs);
            if (m_zslCount > 0) startSeq = m_zsl[(m_zslHead - 1 + ZSL_SLOTS) % ZSL_SLOTS].seq;
            LeaveCriticalSection(&m_zslCs);
            for (int w = 0; w < 18; w++) {
                Sleep(10);
                uint32_t curSeq = 0;
                EnterCriticalSection(&m_zslCs);
                if (m_zslCount > 0) curSeq = m_zsl[(m_zslHead - 1 + ZSL_SLOTS) % ZSL_SLOTS].seq;
                LeaveCriticalSection(&m_zslCs);
                if (curSeq >= startSeq + 2U) break;
            }
        }

        /* Snapshot up to 4 newest RAW10 frames from ZSL ring (use 1 fresh frame when strobe fired) */
        const int maxBurst = fireStrobe ? 1 : ZSL_SLOTS;
        EnterCriticalSection(&m_zslCs);
        int cnt = m_zslCount;
        for (int k = 0; k < cnt && k < maxBurst; k++) {
            int idx = (m_zslHead - 1 - k + ZSL_SLOTS) % ZSL_SLOTS;
            const ZslSlot &sl = m_zsl[idx];
            if (sl.rawBytes == 0 || (size_t)sl.rawOffset + sl.rawBytes > sl.raw.size()) break;
            if (k == 0) {
                srcW = sl.width; srcH = sl.height; srcStride = sl.stride; latestTs = sl.ts;
            } else if (sl.width != srcW || sl.height != srcH || sl.stride != srcStride) {
                continue;
            }
            burstCopy[nFrames].assign(sl.raw.begin() + sl.rawOffset, sl.raw.begin() + sl.rawOffset + sl.rawBytes);
            nFrames++;
        }
        LeaveCriticalSection(&m_zslCs);

        if (fireStrobe) {
            EnterCriticalSection(&m_cs);
            SendHalFlashLocked(K60HAL_FLASH_OFF, 0U, 0U);
            LeaveCriticalSection(&m_cs);
        }

        /* Fallback if photo triggered before preview pushed any ZSL frame */
        if (nFrames == 0) {
            HANDLE h = INVALID_HANDLE_VALUE;
            EnterCriticalSection(&m_cs);
            h = m_halHandle;
            LeaveCriticalSection(&m_cs);
            if (h == INVALID_HANDLE_VALUE) return false;
            size_t need = sizeof(K60HAL_FRAME_HDR) + GetRawFrameBytes();
            std::vector<uint8_t> tmp(need);
            K60HAL_WAIT_REQ wreq = { 0U, 1000U };
            DWORD got = 0;
            if (!DeviceIoControl(h, IOCTL_K60HAL_WAIT_FRAME, &wreq, sizeof(wreq), tmp.data(), (DWORD)tmp.size(), &got, NULL)) {
                return false;
            }
            const K60HAL_FRAME_HDR *hdr = (const K60HAL_FRAME_HDR *)tmp.data();
            if (got < sizeof(*hdr) || hdr->magic != 0x4630364BU) return false;
            srcW = hdr->width; srcH = hdr->height; srcStride = hdr->stride;
            latestTs = (hdr->qpc_freq > 0)
                ? (LONGLONG)((hdr->qpc_timestamp * 10000000ULL) / hdr->qpc_freq)
                : MFGetSystemTime();
            burstCopy[0].assign(tmp.begin() + sizeof(*hdr), tmp.begin() + sizeof(*hdr) + hdr->payload_bytes);
            nFrames = 1;
        }

        /* Snapshot ISP gains/LUT under lock, then run full-res burst demosaic + USM + UV denoise LOCK-FREE */
        K60IspState ispSnap;
        EnterCriticalSection(&m_cs);
        ispSnap = m_isp;
        LeaveCriticalSection(&m_cs);

        bool isFront = (m_sensorId == K60CAM_SENSOR_OV16A1Q);
        bool flipH = isFront && (ReadRegDword("FrontFlipH", 0U) != 0U);
        uint32_t ispRot = 0U;
        if (dstH > dstW) {
            ispRot = isFront ? ReadRegDword("FrontIspRot", 270U) : ReadRegDword("RearIspRot", 90U);
        }

        const uint8_t *ptrs[ZSL_SLOTS] = {};
        for (int k = 0; k < nFrames; k++) ptrs[k] = burstCopy[k].data();
        ispSnap.ProcessStillBurstToNv12(ptrs, nFrames, srcW, srcH, srcStride,
                                        dstNv12, dstW, dstH, flipH, false, ispRot, rawPlane);

        if (outTimestamp100ns) *outTimestamp100ns = latestTs ? latestTs : MFGetSystemTime();
        CamLog("PhotoPin sensor=%u %ux%u <- %ux%u burst=%d took=%llums",
               m_sensorId, dstW, dstH, srcW, srcH, nFrames, (unsigned long long)(GetTickCount64() - t0));
        return true;
    }

    uint32_t GetRawFrameBytes() const { return m_halStatus.frame_bytes ? m_halStatus.frame_bytes : (5120U * 3072U); }

private:
    void SignalExtEventLocked(ULONG id) {
        for (size_t i = 0; i < m_extEvents.size(); ) {
            auto &sub = m_extEvents[i];
            if (sub.id == id && sub.handle) {
                if (sub.notifyType == KSEVENTF_SEMAPHORE_HANDLE) {
                    ReleaseSemaphore(sub.handle, sub.semAdjust > 0 ? sub.semAdjust : 1, NULL);
                } else {
                    SetEvent(sub.handle);
                }
                if (sub.oneShot) {
                    m_extEvents.erase(m_extEvents.begin() + i);
                    continue;
                }
            }
            i++;
        }
    }

    void SendHalCtrlLocked(uint32_t mask, uint32_t exp, uint32_t gain, uint32_t focus) {
        if (m_halHandle == INVALID_HANDLE_VALUE || mask == 0U) return;
        K60HAL_CTRL_REQ creq = { mask, exp, gain, focus };
        DWORD ret = 0;
        DeviceIoControl(m_halHandle, IOCTL_K60HAL_SET_CTRL, &creq, sizeof(creq), NULL, 0, &ret, NULL);
    }

    void SendHalFlashLocked(uint32_t mode, uint32_t ma, uint32_t tms) {
        if (!m_hasFlash) return;
        HANDLE h = m_halHandle;
        bool ownH = false;
        if (h == INVALID_HANDLE_VALUE) {
            h = CreateFileA(K60HAL_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (h == INVALID_HANDLE_VALUE) return;
            ownH = true;
        }
        K60HAL_FLASH_REQ freq = { mode, ma, tms, 0U };
        K60HAL_FLASH_OUT fout;
        DWORD ret = 0;
        DeviceIoControl(h, IOCTL_K60HAL_FLASH_CTRL, &freq, sizeof(freq), &fout, sizeof(fout), &ret, NULL);
        if (ownH) CloseHandle(h);
    }

    void CloseHalLocked() {
        if (m_hasFlash && m_torchFlags != K60_EXT_TORCH_OFF) {
            m_torchFlags = K60_EXT_TORCH_OFF;
            SendHalFlashLocked(K60HAL_FLASH_OFF, 0U, 0U);
        }
        if (m_focusEventPending) {
            m_focusEventPending = false;
            SignalExtEventLocked(K60_EXT_FOCUSMODE);
        }
        if (m_halHandle != INVALID_HANDLE_VALUE) {
            DWORD ret = 0;
            DeviceIoControl(m_halHandle, IOCTL_K60HAL_STOP_STREAM, NULL, 0, NULL, 0, &ret, NULL);
            CloseHandle(m_halHandle);
            m_halHandle = INVALID_HANDLE_VALUE;
            CamLog("Stop sensor=%u closed HAL cleanly", m_sensorId);
        }
    }
};

HRESULT STDMETHODCALLTYPE CK60MediaStream::GetMediaSource(IMFMediaSource **ppMediaSource) {
    if (!ppMediaSource) return E_POINTER;
    if (m_shutdown || !m_parent) return MF_E_SHUTDOWN;
    *ppMediaSource = static_cast<IMFMediaSource *>(m_parent);
    m_parent->AddRef();
    return S_OK;
}

void CK60MediaStream::StartStream(const PROPVARIANT *pStartTime, uint32_t w, uint32_t h) {
    /* CRITICAL: If this stream is ALREADY running at the exact same resolution (e.g. FrameServer
     * called Start(sel=[1,1]) to hot-activate the Still Photo Pin while Preview Stream 0 is running),
     * DO NOT stop/restart its worker thread or discard its queued RequestSample tokens!
     * Restarting Stream 0 forces FrameServer to flush & stall for ~3 seconds on every shutter click! */
    EnterCriticalSection(&m_cs);
    bool alreadyRunningSame = (m_thread != NULL && m_state == K60_MF_STREAM_STATE_RUNNING &&
                               m_outW == w && m_outH == h);
    if (alreadyRunningSame) {
        PROPVARIANT v; PropVariantInit(&v);
        if (pStartTime) v = *pStartTime;
        if (m_eq) m_eq->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, &v);
        SetEvent(m_tokenEvent);
        LeaveCriticalSection(&m_cs);
        return;
    }
    LeaveCriticalSection(&m_cs);

    StopWorker();
    EnterCriticalSection(&m_cs);
    m_outW = w; m_outH = h;
    m_state = K60_MF_STREAM_STATE_RUNNING;
    ResetEvent(m_stopEvent);
    PROPVARIANT v; PropVariantInit(&v);
    if (pStartTime) v = *pStartTime;
    if (m_eq) m_eq->QueueEventParamVar(MEStreamStarted, GUID_NULL, S_OK, &v);
    m_thread = CreateThread(NULL, 0, WorkerProc, this, 0, NULL);
    LeaveCriticalSection(&m_cs);
}

void CK60MediaStream::StopStream() {
    StopWorker();
    EnterCriticalSection(&m_cs);
    m_state = K60_MF_STREAM_STATE_STOPPED;
    if (m_eq) m_eq->QueueEventParamVar(MEStreamStopped, GUID_NULL, S_OK, nullptr);
    LeaveCriticalSection(&m_cs);
}

DWORD WINAPI CK60MediaStream::WorkerProc(LPVOID param) {
    ((CK60MediaStream *)param)->RunWorker();
    return 0;
}

void CK60MediaStream::RunWorker() {
    HANDLE waits[2] = { m_stopEvent, m_tokenEvent };

    /* Dedicated Still Photo Pin (Stream 1: PINNAME_IMAGE) */
    if (m_streamId == 1U) {
        std::vector<uint8_t> burstCopy[4];
        std::vector<uint16_t> rawPlane;
        while (WaitForSingleObject(m_stopEvent, 0) != WAIT_OBJECT_0) {
            IUnknown *token = nullptr;
            bool hasToken = false;
            EnterCriticalSection(&m_cs);
            if (!m_tokens.empty() && m_state == K60_MF_STREAM_STATE_RUNNING) {
                token = m_tokens.front();
                m_tokens.pop_front();
                hasToken = true;
            }
            LeaveCriticalSection(&m_cs);

            if (!hasToken) {
                DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 50);
                if (wr == WAIT_OBJECT_0) break;
                continue;
            }

            const uint32_t w = m_outW, h = m_outH;
            const DWORD nv12Sz = (w * h * 3U) / 2U;
            IMFMediaBuffer *buf = nullptr;
            IMFSample *sample = nullptr;
            BYTE *dst = nullptr;
            LONGLONG ts = 0;

            if (SUCCEEDED(MFCreateMemoryBuffer(nv12Sz, &buf)) &&
                SUCCEEDED(buf->Lock(&dst, nullptr, nullptr))) {
                bool ok = m_parent->CaptureStillNv12Frame(dst, w, h, &ts, burstCopy, rawPlane);
                buf->Unlock();
                if (ok) {
                    buf->SetCurrentLength(nv12Sz);
                    if (SUCCEEDED(MFCreateSample(&sample))) {
                        sample->AddBuffer(buf);
                        sample->SetSampleTime(ts);
                        sample->SetSampleDuration(333333LL);
                        if (token) sample->SetUnknown(MFSampleExtension_Token, token);
                        EnterCriticalSection(&m_cs);
                        if (!m_shutdown && m_eq) m_eq->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample);
                        LeaveCriticalSection(&m_cs);
                        sample->Release();
                    }
                }
                buf->Release();
            }
            if (token) token->Release();
        }
        return;
    }

    /* Continuous Preview Video Capture Pin (Stream 0: PINNAME_VIDEO_CAPTURE) */
    const uint32_t rawSz = sizeof(K60HAL_FRAME_HDR) + m_parent->GetRawFrameBytes();
    std::vector<uint8_t> rawScratch(rawSz);
    std::vector<uint8_t> lastGoodNv12;
    bool hasLastGood = false;
    uint32_t lastSeq = 0;

    while (WaitForSingleObject(m_stopEvent, 0) != WAIT_OBJECT_0) {
        IUnknown *token = nullptr;
        bool hasToken = false;
        EnterCriticalSection(&m_cs);
        if (!m_tokens.empty() && m_state == K60_MF_STREAM_STATE_RUNNING) {
            token = m_tokens.front();
            m_tokens.pop_front();
            hasToken = true;
        }
        LeaveCriticalSection(&m_cs);

        if (!hasToken) {
            DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 50);
            if (wr == WAIT_OBJECT_0) break;
            continue;
        }

        const uint32_t w = m_outW, h = m_outH;
        const DWORD nv12Sz = (w * h * 3U) / 2U;
        if (lastGoodNv12.size() != nv12Sz) {
            lastGoodNv12.resize(nv12Sz);
            hasLastGood = false;
        }

        IMFMediaBuffer *buf = nullptr;
        IMFSample *sample = nullptr;
        BYTE *dst = nullptr;
        LONGLONG ts = 0;

        if (SUCCEEDED(MFCreateMemoryBuffer(nv12Sz, &buf)) &&
            SUCCEEDED(buf->Lock(&dst, nullptr, nullptr))) {
            /* NEVER drop a RequestSample token on transient WAIT_FRAME timeouts (e.g. during HAL
             * auto-recovery), because FrameServer stalls permanently if a token is never returned! */
            bool ok = false;
            int retries = 0;
            while (WaitForSingleObject(m_stopEvent, 0) != WAIT_OBJECT_0) {
                ok = m_parent->CaptureOneNv12Frame(&lastSeq, rawScratch, dst, w, h, &ts);
                if (ok) {
                    memcpy(lastGoodNv12.data(), dst, nv12Sz);
                    hasLastGood = true;
                    break;
                }
                retries++;
                if (hasLastGood && retries >= 1) {
                    /* Emit cached frame as keepalive so FrameServer never starves while HAL recovers */
                    memcpy(dst, lastGoodNv12.data(), nv12Sz);
                    ts = MFGetSystemTime();
                    ok = true;
                    break;
                }
                if (retries >= 4) break;
            }
            buf->Unlock();
            if (ok) {
                buf->SetCurrentLength(nv12Sz);
                if (SUCCEEDED(MFCreateSample(&sample))) {
                    sample->AddBuffer(buf);
                    sample->SetSampleTime(ts);
                    sample->SetSampleDuration(333333LL); /* 30 fps */
                    if (token) sample->SetUnknown(MFSampleExtension_Token, token);
                    EnterCriticalSection(&m_cs);
                    if (!m_shutdown && m_eq) m_eq->QueueEventParamUnk(MEMediaSample, GUID_NULL, S_OK, sample);
                    LeaveCriticalSection(&m_cs);
                    sample->Release();
                }
            }
            buf->Release();
        }
        if (token) token->Release();
    }
}

/* ============================================================================
 * CK60Activate (IMFActivate - activated by Windows 11 FrameServer)
 * ========================================================================== */
class CK60Activate final : public IMFActivate {
    std::atomic<long> m_ref{1};
    uint32_t          m_sensorId;
    IMFAttributes    *m_attrs;
    CK60MediaSource  *m_source;

public:
    explicit CK60Activate(uint32_t sensorId, REFCLSID clsid) : m_sensorId(sensorId), m_attrs(nullptr), m_source(nullptr) {
        g_DllRefs++;
        MFCreateAttributes(&m_attrs, 8);
        if (m_attrs) {
            m_attrs->SetGUID(MFT_TRANSFORM_CLSID_Attribute, clsid);
            m_attrs->SetUINT32(K60_MF_VIRTUALCAMERA_PROVIDE_ASSOCIATED_CAMERA_SOURCES, 1);
        }
    }
    ~CK60Activate() {
        if (m_source) m_source->Release();
        if (m_attrs) m_attrs->Release();
        g_DllRefs--;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IMFAttributes) || IsEqualIID(riid, IID_IMFActivate)) {
            *ppv = static_cast<IMFActivate *>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override {
        long r = --m_ref;
        if (r == 0) delete this;
        return (ULONG)r;
    }

    /* IMFAttributes delegation */
    HRESULT STDMETHODCALLTYPE GetItem(REFGUID k, PROPVARIANT *v) override { return m_attrs->GetItem(k, v); }
    HRESULT STDMETHODCALLTYPE GetItemType(REFGUID k, MF_ATTRIBUTE_TYPE *t) override { return m_attrs->GetItemType(k, t); }
    HRESULT STDMETHODCALLTYPE CompareItem(REFGUID k, REFPROPVARIANT v, BOOL *r) override { return m_attrs->CompareItem(k, v, r); }
    HRESULT STDMETHODCALLTYPE Compare(IMFAttributes *o, MF_ATTRIBUTES_MATCH_TYPE t, BOOL *r) override { return m_attrs->Compare(o, t, r); }
    HRESULT STDMETHODCALLTYPE GetUINT32(REFGUID k, UINT32 *v) override { return m_attrs->GetUINT32(k, v); }
    HRESULT STDMETHODCALLTYPE GetUINT64(REFGUID k, UINT64 *v) override { return m_attrs->GetUINT64(k, v); }
    HRESULT STDMETHODCALLTYPE GetDouble(REFGUID k, double *v) override { return m_attrs->GetDouble(k, v); }
    HRESULT STDMETHODCALLTYPE GetGUID(REFGUID k, GUID *v) override { return m_attrs->GetGUID(k, v); }
    HRESULT STDMETHODCALLTYPE GetStringLength(REFGUID k, UINT32 *l) override { return m_attrs->GetStringLength(k, l); }
    HRESULT STDMETHODCALLTYPE GetString(REFGUID k, LPWSTR s, UINT32 c, UINT32 *l) override { return m_attrs->GetString(k, s, c, l); }
    HRESULT STDMETHODCALLTYPE GetAllocatedString(REFGUID k, LPWSTR *s, UINT32 *l) override { return m_attrs->GetAllocatedString(k, s, l); }
    HRESULT STDMETHODCALLTYPE GetBlobSize(REFGUID k, UINT32 *s) override { return m_attrs->GetBlobSize(k, s); }
    HRESULT STDMETHODCALLTYPE GetBlob(REFGUID k, UINT8 *b, UINT32 s, UINT32 *l) override { return m_attrs->GetBlob(k, b, s, l); }
    HRESULT STDMETHODCALLTYPE GetAllocatedBlob(REFGUID k, UINT8 **b, UINT32 *l) override { return m_attrs->GetAllocatedBlob(k, b, l); }
    HRESULT STDMETHODCALLTYPE GetUnknown(REFGUID k, REFIID r, LPVOID *p) override { return m_attrs->GetUnknown(k, r, p); }
    HRESULT STDMETHODCALLTYPE SetItem(REFGUID k, REFPROPVARIANT v) override { return m_attrs->SetItem(k, v); }
    HRESULT STDMETHODCALLTYPE DeleteItem(REFGUID k) override { return m_attrs->DeleteItem(k); }
    HRESULT STDMETHODCALLTYPE DeleteAllItems() override { return m_attrs->DeleteAllItems(); }
    HRESULT STDMETHODCALLTYPE SetUINT32(REFGUID k, UINT32 v) override { return m_attrs->SetUINT32(k, v); }
    HRESULT STDMETHODCALLTYPE SetUINT64(REFGUID k, UINT64 v) override { return m_attrs->SetUINT64(k, v); }
    HRESULT STDMETHODCALLTYPE SetDouble(REFGUID k, double v) override { return m_attrs->SetDouble(k, v); }
    HRESULT STDMETHODCALLTYPE SetGUID(REFGUID k, REFGUID v) override { return m_attrs->SetGUID(k, v); }
    HRESULT STDMETHODCALLTYPE SetString(REFGUID k, LPCWSTR v) override { return m_attrs->SetString(k, v); }
    HRESULT STDMETHODCALLTYPE SetBlob(REFGUID k, const UINT8 *b, UINT32 s) override { return m_attrs->SetBlob(k, b, s); }
    HRESULT STDMETHODCALLTYPE SetUnknown(REFGUID k, IUnknown *u) override { return m_attrs->SetUnknown(k, u); }
    HRESULT STDMETHODCALLTYPE LockStore() override { return m_attrs->LockStore(); }
    HRESULT STDMETHODCALLTYPE UnlockStore() override { return m_attrs->UnlockStore(); }
    HRESULT STDMETHODCALLTYPE GetCount(UINT32 *c) override { return m_attrs->GetCount(c); }
    HRESULT STDMETHODCALLTYPE GetItemByIndex(UINT32 i, GUID *k, PROPVARIANT *v) override { return m_attrs->GetItemByIndex(i, k, v); }
    HRESULT STDMETHODCALLTYPE CopyAllItems(IMFAttributes *d) override { return m_attrs->CopyAllItems(d); }

    /* IMFActivate */
    HRESULT STDMETHODCALLTYPE ActivateObject(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (!m_source) {
            m_source = new CK60MediaSource(m_sensorId, m_attrs);
        }
        return m_source->QueryInterface(riid, ppv);
    }
    HRESULT STDMETHODCALLTYPE ShutdownObject() override {
        if (m_source) { m_source->Shutdown(); m_source->Release(); m_source = nullptr; }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DetachObject() override {
        if (m_source) { m_source->Release(); m_source = nullptr; }
        return S_OK;
    }
};

/* ============================================================================
 * COM Class Factory & DLL Entrypoints
 * ========================================================================== */
class CK60ClassFactory final : public IClassFactory {
    std::atomic<long> m_ref{1};
    uint32_t m_sensorId;
    CLSID    m_clsid;
public:
    CK60ClassFactory(uint32_t sensorId, REFCLSID clsid) : m_sensorId(sensorId), m_clsid(clsid) { g_DllRefs++; }
    ~CK60ClassFactory() { g_DllRefs--; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IClassFactory)) {
            *ppv = static_cast<IClassFactory *>(this); AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)++m_ref; }
    ULONG STDMETHODCALLTYPE Release() override { long r = --m_ref; if (r == 0) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown *pOuter, REFIID riid, void **ppv) override {
        if (pOuter) return CLASS_E_NOAGGREGATION;
        if (IsEqualIID(riid, IID_IMFMediaSource) || IsEqualIID(riid, IID_IMFMediaSourceEx)) {
            auto *src = new CK60MediaSource(m_sensorId);
            HRESULT hr = src->QueryInterface(riid, ppv);
            src->Release();
            return hr;
        }
        auto *act = new CK60Activate(m_sensorId, m_clsid);
        HRESULT hr = act->QueryInterface(riid, ppv);
        act->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL fLock) override {
        if (fLock) g_DllRefs++; else g_DllRefs--;
        return S_OK;
    }
};

static HRESULT RegisterClsid(REFCLSID clsid, const wchar_t *desc, const wchar_t *dllPath) {
    wchar_t clsidStr[64], keyPath[128];
    StringFromGUID2(clsid, clsidStr, 64);
    swprintf(keyPath, 128, L"SOFTWARE\\Classes\\CLSID\\%ls", clsidStr);
    HKEY hKey = NULL;
    if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, keyPath, 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) != ERROR_SUCCESS)
        return E_ACCESSDENIED;
    RegSetValueExW(hKey, NULL, 0, REG_SZ, (const BYTE *)desc, (DWORD)((wcslen(desc) + 1) * sizeof(wchar_t)));
    HKEY hInproc = NULL;
    if (RegCreateKeyExW(hKey, L"InprocServer32", 0, NULL, 0, KEY_WRITE, NULL, &hInproc, NULL) == ERROR_SUCCESS) {
        RegSetValueExW(hInproc, NULL, 0, REG_SZ, (const BYTE *)dllPath, (DWORD)((wcslen(dllPath) + 1) * sizeof(wchar_t)));
        const wchar_t *tm = L"Both";
        RegSetValueExW(hInproc, L"ThreadingModel", 0, REG_SZ, (const BYTE *)tm, (DWORD)((wcslen(tm) + 1) * sizeof(wchar_t)));
        RegCloseKey(hInproc);
    }
    RegCloseKey(hKey);
    return S_OK;
}

extern "C" {
BOOL WINAPI DllMain(HINSTANCE hInst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hModule = hInst;
        DisableThreadLibraryCalls(hInst);
    }
    return TRUE;
}

HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID *ppv) {
    uint32_t sid = 0;
    if (!ClsidToSensorId(rclsid, &sid)) return CLASS_E_CLASSNOTAVAILABLE;
    auto *cf = new CK60ClassFactory(sid, rclsid);
    HRESULT hr = cf->QueryInterface(riid, ppv);
    cf->Release();
    return hr;
}

HRESULT STDAPICALLTYPE DllCanUnloadNow() {
    return (g_DllRefs.load() == 0) ? S_OK : S_FALSE;
}

HRESULT STDAPICALLTYPE DllRegisterServer() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_hModule, path, MAX_PATH);
    RegisterClsid(CLSID_K60Cam_IMX800,  L"Redmi K60 Pro Rear Main (IMX800)",       path);
    RegisterClsid(CLSID_K60Cam_OV16A1Q, L"Redmi K60 Pro Front (OV16A1Q)",          path);
    RegisterClsid(CLSID_K60Cam_OV08D10, L"Redmi K60 Pro Rear Ultra-Wide (OV08D10)",path);
    RegisterClsid(CLSID_K60Cam_OV02B10, L"Redmi K60 Pro Rear Macro (OV02B10)",     path);
    return S_OK;
}

HRESULT STDAPICALLTYPE DllUnregisterServer() {
    const CLSID *list[4] = { &CLSID_K60Cam_IMX800, &CLSID_K60Cam_OV16A1Q, &CLSID_K60Cam_OV08D10, &CLSID_K60Cam_OV02B10 };
    for (int i = 0; i < 4; i++) {
        wchar_t s[64], k[128];
        StringFromGUID2(*list[i], s, 64);
        swprintf(k, 128, L"SOFTWARE\\Classes\\CLSID\\%ls", s);
        RegDeleteTreeW(HKEY_LOCAL_MACHINE, k);
    }
    return S_OK;
}
}
