/*
 * k60cam_reg.cpp - Register/Unregister/Verify Redmi K60 Pro Native Windows 11 Cameras
 *
 * Commands:
 *   k60cam_reg.exe register    - Register COM DLL + create 4 Windows 11 System Virtual Cameras
 *   k60cam_reg.exe unregister  - Remove all 4 Windows 11 Virtual Cameras
 *   k60cam_reg.exe list        - Enumerate all Windows MF video capture cameras
 *   k60cam_reg.exe test <idx> [frames=20] [out.nv12]
 *                              - Open camera via official Windows MF SourceReader (FrameServer!),
 *                                capture live NV12 frames, verify FPS + IKsControl, save NV12!
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ole2.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <vector>

#include "k60cam_mf_defs.h"

struct CamDef {
    const CLSID   *clsid;
    const wchar_t *name;
    bool           isFront;
};

static const CamDef g_Cams[] = {
    { &CLSID_K60Cam_IMX800,  L"Redmi K60 Pro Rear Main (IMX800)",        false },
    { &CLSID_K60Cam_OV16A1Q, L"Redmi K60 Pro Front (OV16A1Q)",           true  },
    { &CLSID_K60Cam_OV08D10, L"Redmi K60 Pro Rear Ultra-Wide (OV08D10)", false },
    { &CLSID_K60Cam_OV02B10, L"Redmi K60 Pro Rear Macro (OV02B10)",      false },
};

/* Build ACPI _PLD v2 20-byte buffer with UserVisible=1, Panel=Front(4)/Back(5), and Rotation (0/90/180/270 CW) */
static void MakePld(uint8_t pld[20], bool isFront, uint32_t rotDeg) {
    memset(pld, 0, 20);
    pld[0] = 0x82; /* Revision 2, IgnoreColor=1 */
    /* Byte 8: bit 0 = UserVisible(1), bits [5:3] = Panel (4=Front, 5=Back) */
    uint8_t panel = isFront ? 4U : 5U;
    pld[8] = (uint8_t)(0x01U | (panel << 3));
    /* Byte 14 bits [6:3] (bits 115..118) = Rotation: 0=0deg, 2=90deg, 4=180deg, 6=270deg CW */
    uint8_t rotCode = 0U;
    switch (rotDeg % 360U) {
        case 90U:  rotCode = 2U; break;
        case 180U: rotCode = 4U; break;
        case 270U: rotCode = 6U; break;
        default:   rotCode = 0U; break;
    }
    pld[14] = (uint8_t)((rotCode & 0x0FU) << 3);
}

static int DoRegister(bool remove, uint32_t rearRotDeg, uint32_t frontRotDeg, bool externalMode) {
    typedef HRESULT (STDAPICALLTYPE *PFN_Reg)();
    HMODULE hDll = LoadLibraryW(L"C:\\K60CamHal\\K60CamSource.dll");
    if (!remove) {
        if (!hDll) {
            printf("LoadLibrary(C:\\K60CamHal\\K60CamSource.dll) failed: err=%lu\n", GetLastError());
            return 1;
        }
        auto fn = (PFN_Reg)GetProcAddress(hDll, "DllRegisterServer");
        if (fn) {
            HRESULT hr = fn();
            printf("COM DllRegisterServer: hr=0x%08lx\n", (unsigned long)hr);
            if (FAILED(hr)) {
                FreeLibrary(hDll);
                return 1;
            }
        }
    }

    HMODULE hMfsg = LoadLibraryW(L"mfsensorgroup.dll");
    if (!hMfsg) {
        printf("LoadLibrary(mfsensorgroup.dll) failed: err=%lu\n", GetLastError());
        if (hDll) FreeLibrary(hDll);
        return 1;
    }
    auto pfnCreate = (PFN_MFCreateVirtualCamera)GetProcAddress(hMfsg, "MFCreateVirtualCamera");
    if (!pfnCreate) {
        printf("GetProcAddress(MFCreateVirtualCamera) failed!\n");
        FreeLibrary(hMfsg);
        if (hDll) FreeLibrary(hDll);
        return 1;
    }

    static const K60_DEVPROPKEY kContainerId = {
        { 0x8C7ED206, 0x3F8A, 0x4827, { 0xB3, 0xAB, 0xAE, 0x9E, 0x1F, 0xAE, 0xFC, 0x6C } }, 2
    };
    static const K60_DEVPROPKEY kInLocal = {
        { 0x8C7ED206, 0x3F8A, 0x4827, { 0xB3, 0xAB, 0xAE, 0x9E, 0x1F, 0xAE, 0xFC, 0x6C } }, 4
    };

    int errs = 0;
    for (int i = 0; i < 4; i++) {
        wchar_t clsidStr[64];
        StringFromGUID2(*g_Cams[i].clsid, clsidStr, 64);
        K60_IMFVirtualCamera *vcam = nullptr;
        GUID cat = K60_KSCATEGORY_VIDEO_CAMERA;
        HRESULT hr = pfnCreate(K60_MFVirtualCameraType_SoftwareCameraSource,
                               K60_MFVirtualCameraLifetime_System,
                               K60_MFVirtualCameraAccess_AllUsers,
                               g_Cams[i].name,
                               clsidStr,
                               &cat, 1,
                               &vcam);
        if (FAILED(hr) || !vcam) {
            printf("  [%d] MFCreateVirtualCamera(%ls) FAILED hr=0x%08lx\n", i, g_Cams[i].name, (unsigned long)hr);
            errs++;
            continue;
        }
        if (remove) {
            /* Call Remove() directly without Start() while COM registration is still intact */
            hr = vcam->Remove();
            printf("  [%d] Remove(%ls): hr=0x%08lx\n", i, g_Cams[i].name, (unsigned long)hr);
            if (FAILED(hr)) errs++;
        } else if (externalMode) {
            GUID cid = { 0xA60C2000UL + (ULONG)i, 0x8550, 0x4B60, { 0x90, 0x10, 0x53, 0x4F, 0x43, 0x52, 0x41, 0x54 } };
            BYTE inLoc = 0;
            HRESULT hr1 = vcam->AddProperty(&kContainerId, 0x0000000DUL, (const BYTE *)&cid, sizeof(cid));
            HRESULT hr2 = vcam->AddProperty(&kInLocal, 0x00000011UL, &inLoc, sizeof(inLoc));
            hr = vcam->Start(nullptr);
            printf("  [%d] Start(%ls) [EXTERNAL cid=0x%08lx loc=0x%08lx]: hr=0x%08lx\n",
                   i, g_Cams[i].name, (unsigned long)hr1, (unsigned long)hr2, (unsigned long)hr);
            if (FAILED(hr)) errs++;
        } else {
            uint32_t rotDeg = g_Cams[i].isFront ? frontRotDeg : rearRotDeg;
            uint8_t pld[20];
            MakePld(pld, g_Cams[i].isFront, rotDeg);
            /* DEVPROP_TYPE_BINARY = 0x00001003 */
            HRESULT phr = vcam->AddProperty(&K60_DEVPKEY_Device_PhysicalDeviceLocation, 0x00001003UL, pld, sizeof(pld));
            hr = vcam->Start(nullptr);
            printf("  [%d] Start(%ls) [%s rot=%udeg pld8=0x%02x pld14=0x%02x addProp=0x%08lx]: hr=0x%08lx\n",
                   i, g_Cams[i].name, g_Cams[i].isFront ? "FRONT" : "BACK",
                   rotDeg, pld[8], pld[14], (unsigned long)phr, (unsigned long)hr);
            if (FAILED(hr)) errs++;
        }
        vcam->Release();
    }

    if (remove && hDll) {
        auto fn = (PFN_Reg)GetProcAddress(hDll, "DllUnregisterServer");
        if (fn) {
            HRESULT hr = fn();
            printf("COM DllUnregisterServer: hr=0x%08lx\n", (unsigned long)hr);
            if (FAILED(hr)) errs++;
        }
    }
    FreeLibrary(hMfsg);
    if (hDll) FreeLibrary(hDll);
    return errs ? 1 : 0;
}

static void PrintPldBuf(const char *tag, DWORD cr, const uint8_t *pld, ULONG pldSz) {
    if (cr == 0 && pldSz >= 16) {
        uint8_t userVis = pld[8] & 1U;
        uint8_t panel   = (pld[8] >> 3) & 7U;
        uint8_t rotCode = (pld[14] >> 3) & 0x0FU;
        const char *panelStr = (panel == 4) ? "FRONT" : ((panel == 5) ? "BACK" : "OTHER");
        printf("    %s(%lu B): UserVis=%u Panel=%u(%s) Rot=%u(%udeg) [0]=0x%02x [8]=0x%02x [14]=0x%02x\n",
               tag, (unsigned long)pldSz, userVis, panel, panelStr, rotCode, rotCode * 45U, pld[0], pld[8], pld[14]);
    } else {
        printf("    %s: not set (cr=0x%lx sz=%lu)\n", tag, (unsigned long)cr, (unsigned long)pldSz);
    }
}

static int DoPldOp(bool writeDevNode, bool clearPld, uint32_t rearRotDeg, uint32_t frontRotDeg) {
    HMODULE hCm = LoadLibraryW(L"cfgmgr32.dll");
    if (!hCm) { printf("LoadLibrary(cfgmgr32.dll) failed\n"); return 1; }
    typedef DWORD (WINAPI *PFN_GetListSize)(ULONG *, LPGUID, LPCWSTR, ULONG);
    typedef DWORD (WINAPI *PFN_GetList)(LPGUID, LPCWSTR, LPWSTR, ULONG, ULONG);
    typedef DWORD (WINAPI *PFN_GetIfProp)(LPCWSTR, const K60_DEVPROPKEY *, ULONG *, BYTE *, ULONG *, ULONG);
    typedef DWORD (WINAPI *PFN_SetIfProp)(LPCWSTR, const K60_DEVPROPKEY *, ULONG, const BYTE *, ULONG, ULONG);
    typedef DWORD (WINAPI *PFN_LocateDev)(DWORD *, LPWSTR, ULONG);
    typedef DWORD (WINAPI *PFN_GetDevProp)(DWORD, const K60_DEVPROPKEY *, ULONG *, BYTE *, ULONG *, ULONG);
    typedef DWORD (WINAPI *PFN_SetDevProp)(DWORD, const K60_DEVPROPKEY *, ULONG, const BYTE *, ULONG, ULONG);

    auto pSize    = (PFN_GetListSize)GetProcAddress(hCm, "CM_Get_Device_Interface_List_SizeW");
    auto pList    = (PFN_GetList)GetProcAddress(hCm, "CM_Get_Device_Interface_ListW");
    auto pGetIf   = (PFN_GetIfProp)GetProcAddress(hCm, "CM_Get_Device_Interface_PropertyW");
    auto pSetIf   = (PFN_SetIfProp)GetProcAddress(hCm, "CM_Set_Device_Interface_PropertyW");
    auto pLocate  = (PFN_LocateDev)GetProcAddress(hCm, "CM_Locate_DevNodeW");
    auto pGetDev  = (PFN_GetDevProp)GetProcAddress(hCm, "CM_Get_DevNode_PropertyW");
    auto pSetDev  = (PFN_SetDevProp)GetProcAddress(hCm, "CM_Set_DevNode_PropertyW");
    if (!pSize || !pList || !pGetIf || !pLocate || !pGetDev) { printf("Missing cfgmgr32 exports\n"); return 1; }

    GUID cat = K60_KSCATEGORY_VIDEO_CAMERA;
    ULONG sz = 0;
    if (pSize(&sz, &cat, nullptr, 0) != 0 || sz == 0) {
        printf("No KSCATEGORY_VIDEO_CAMERA interfaces found\n");
        return 1;
    }
    wchar_t *buf = (wchar_t *)calloc(sz, sizeof(wchar_t));
    if (!buf) return 1;
    if (pList(&cat, nullptr, buf, sz, 0) != 0) { free(buf); return 1; }

    static const K60_DEVPROPKEY kFriendlyName = {
        { 0x026E516E, 0xB814, 0x414B, { 0x83, 0xCD, 0x85, 0x6D, 0x6F, 0xEF, 0x48, 0x22 } }, 2
    };
    static const K60_DEVPROPKEY kInstanceId = {
        { 0x78C34FC8, 0x104A, 0x4ACA, { 0x9E, 0xA4, 0x52, 0x4D, 0x52, 0x99, 0x6E, 0x57 } }, 256
    };
    int idx = 0;
    for (const wchar_t *p = buf; *p; p += wcslen(p) + 1, idx++) {
        wchar_t fname[256] = L"(unknown)";
        ULONG pt = 0, cb = sizeof(fname);
        pGetIf(p, &kFriendlyName, &pt, (BYTE *)fname, &cb, 0);

        wchar_t instId[256] = L"";
        cb = sizeof(instId); pt = 0;
        pGetIf(p, &kInstanceId, &pt, (BYTE *)instId, &cb, 0);

        DWORD devInst = 0;
        DWORD locCr = instId[0] ? pLocate(&devInst, instId, 0) : 0xFFFFFFFFUL;
        bool isFront = (wcsstr(fname, L"Front") != nullptr);

        if (writeDevNode) {
            if (clearPld) {
                if (pSetIf) pSetIf(p, &K60_DEVPKEY_Device_PhysicalDeviceLocation, 0 /*EMPTY*/, nullptr, 0, 0);
                if (locCr == 0 && pSetDev) pSetDev(devInst, &K60_DEVPKEY_Device_PhysicalDeviceLocation, 0, nullptr, 0, 0);
            } else {
                uint8_t pld[20];
                MakePld(pld, isFront, isFront ? frontRotDeg : rearRotDeg);
                DWORD crIf  = pSetIf ? pSetIf(p, &K60_DEVPKEY_Device_PhysicalDeviceLocation, 0x00001003UL, pld, sizeof(pld), 0) : 99;
                DWORD crDev = (locCr == 0 && pSetDev) ? pSetDev(devInst, &K60_DEVPKEY_Device_PhysicalDeviceLocation, 0x00001003UL, pld, sizeof(pld), 0) : 99;
                printf("[%d] SET %s rot=%u -> setIf=0x%lx setDev=0x%lx\n",
                       idx, isFront ? "FRONT" : "BACK", isFront ? frontRotDeg : rearRotDeg,
                       (unsigned long)crIf, (unsigned long)crDev);
            }
        }

        printf("[%d] %ls\n    inst=%ls\n", idx, fname, instId);
        uint8_t pld[32] = {0}; ULONG pldSz = sizeof(pld), pldType = 0;
        DWORD cr = pGetIf(p, &K60_DEVPKEY_Device_PhysicalDeviceLocation, &pldType, pld, &pldSz, 0);
        PrintPldBuf("IF_PLD ", cr, pld, pldSz);
        if (locCr == 0) {
            memset(pld, 0, sizeof(pld)); pldSz = sizeof(pld); pldType = 0;
            cr = pGetDev(devInst, &K60_DEVPKEY_Device_PhysicalDeviceLocation, &pldType, pld, &pldSz, 0);
            PrintPldBuf("DEV_PLD", cr, pld, pldSz);
        }
    }
    free(buf);
    return 0;
}

static int DoList() {
    IMFAttributes *attrs = nullptr;
    IMFActivate **devs = nullptr;
    UINT32 count = 0;
    MFCreateAttributes(&attrs, 1);
    attrs->SetGUID(K60_MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, K60_MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    HRESULT hr = MFEnumDeviceSources(attrs, &devs, &count);
    attrs->Release();
    if (FAILED(hr)) { printf("MFEnumDeviceSources failed hr=0x%08lx\n", (unsigned long)hr); return 1; }
    printf("Found %u Windows video capture device(s):\n", count);
    for (UINT32 i = 0; i < count; i++) {
        WCHAR *name = nullptr; UINT32 len = 0;
        devs[i]->GetAllocatedString(K60_MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len);
        printf("  [%u] %ls\n", i, name ? name : L"(unnamed)");
        if (name) CoTaskMemFree(name);
        devs[i]->Release();
    }
    CoTaskMemFree(devs);
    return 0;
}

static int DoTest(UINT32 idx, int nFrames, const char *outPath, UINT32 wantW = 0) {
    IMFAttributes *attrs = nullptr;
    IMFActivate **devs = nullptr;
    UINT32 count = 0;
    MFCreateAttributes(&attrs, 1);
    attrs->SetGUID(K60_MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, K60_MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    HRESULT hr = MFEnumDeviceSources(attrs, &devs, &count);
    attrs->Release();
    if (FAILED(hr) || idx >= count) {
        printf("Device index %u not found (count=%u, hr=0x%08lx)\n", idx, count, (unsigned long)hr);
        return 1;
    }

    WCHAR *name = nullptr; UINT32 len = 0;
    devs[idx]->GetAllocatedString(K60_MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &len);
    printf("[MF TEST] Opening [%u] %ls via Windows FrameServer...\n", idx, name ? name : L"");
    if (name) CoTaskMemFree(name);

    IMFMediaSource *src = nullptr;
    hr = devs[idx]->ActivateObject(IID_IMFMediaSource, (void **)&src);
    for (UINT32 i = 0; i < count; i++) devs[i]->Release();
    CoTaskMemFree(devs);
    if (FAILED(hr) || !src) { printf("ActivateObject failed hr=0x%08lx\n", (unsigned long)hr); return 1; }

    /* Verify IKsControl (Exposure, Focus, WhiteBalance, Brightness/EV, ISO/Gain) through FrameServer! */
    IKsControl *ks = nullptr;
    if (SUCCEEDED(src->QueryInterface(K60_IID_IKsControl, (void **)&ks)) && ks) {
        KSPROPERTY prop; memset(&prop, 0, sizeof(prop));
        ULONG br = 0;
        prop.Set = K60_PROPSETID_VIDCAP_CAMERACONTROL;
        prop.Id = KSPROPERTY_CAMERACONTROL_EXPOSURE;
        prop.Flags = KSPROPERTY_TYPE_GET;
        KSPROPERTY_CAMERACONTROL_S cval; memset(&cval, 0, sizeof(cval));
        HRESULT khr = ks->KsProperty(&prop, sizeof(prop), &cval, sizeof(cval), &br);
        printf("  [IKsControl] Exposure GET hr=0x%08lx val=%ld flags=0x%lx\n", (unsigned long)khr, cval.Value, cval.Flags);

        prop.Id = KSPROPERTY_CAMERACONTROL_FOCUS;
        khr = ks->KsProperty(&prop, sizeof(prop), &cval, sizeof(cval), &br);
        printf("  [IKsControl] Focus    GET hr=0x%08lx val=%ld flags=0x%lx\n", (unsigned long)khr, cval.Value, cval.Flags);
        if (SUCCEEDED(khr)) {
            /* Test manual focus SET(600) -> GET -> restore AUTO */
            cval.Value = 600; cval.Flags = KSPROPERTY_CAMERACONTROL_FLAGS_MANUAL;
            prop.Flags = KSPROPERTY_TYPE_SET;
            HRESULT shr = ks->KsProperty(&prop, sizeof(prop), &cval, sizeof(cval), &br);
            prop.Flags = KSPROPERTY_TYPE_GET;
            khr = ks->KsProperty(&prop, sizeof(prop), &cval, sizeof(cval), &br);
            printf("  [IKsControl] Focus SET(600)->GET hr=0x%08lx/0x%08lx val=%ld flags=0x%lx\n",
                   (unsigned long)shr, (unsigned long)khr, cval.Value, cval.Flags);
            cval.Flags = KSPROPERTY_CAMERACONTROL_FLAGS_AUTO;
            prop.Flags = KSPROPERTY_TYPE_SET;
            ks->KsProperty(&prop, sizeof(prop), &cval, sizeof(cval), &br);
        }

        prop.Set = K60_PROPSETID_VIDCAP_VIDEOPROCAMP;
        KSPROPERTY_VIDEOPROCAMP_S vval; memset(&vval, 0, sizeof(vval));
        prop.Id = KSPROPERTY_VIDEOPROCAMP_WHITEBALANCE; prop.Flags = KSPROPERTY_TYPE_GET;
        khr = ks->KsProperty(&prop, sizeof(prop), &vval, sizeof(vval), &br);
        printf("  [IKsControl] WB       GET hr=0x%08lx val=%ldK flags=0x%lx\n", (unsigned long)khr, vval.Value, vval.Flags);
        prop.Id = KSPROPERTY_VIDEOPROCAMP_GAIN; prop.Flags = KSPROPERTY_TYPE_GET;
        khr = ks->KsProperty(&prop, sizeof(prop), &vval, sizeof(vval), &br);
        printf("  [IKsControl] Gain/ISO GET hr=0x%08lx val=%ld flags=0x%lx\n", (unsigned long)khr, vval.Value, vval.Flags);
        prop.Id = KSPROPERTY_VIDEOPROCAMP_BRIGHTNESS; prop.Flags = KSPROPERTY_TYPE_GET;
        khr = ks->KsProperty(&prop, sizeof(prop), &vval, sizeof(vval), &br);
        printf("  [IKsControl] EV/Brt   GET hr=0x%08lx val=%ld flags=0x%lx\n", (unsigned long)khr, vval.Value, vval.Flags);
        ks->Release();
    }

    IMFSourceReader *reader = nullptr;
    hr = MFCreateSourceReaderFromMediaSource(src, nullptr, &reader);
    if (FAILED(hr) || !reader) {
        printf("MFCreateSourceReaderFromMediaSource failed hr=0x%08lx\n", (unsigned long)hr);
        src->Shutdown(); src->Release();
        return 1;
    }

    if (wantW > 0) {
        for (DWORD ti = 0; ; ti++) {
            IMFMediaType *mt = nullptr;
            if (FAILED(reader->GetNativeMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, ti, &mt)) || !mt) break;
            UINT32 tw = 0, th = 0;
            MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &tw, &th);
            if (tw == wantW || th == wantW) {
                reader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mt);
                mt->Release();
                break;
            }
            mt->Release();
        }
    }

    IMFMediaType *curMt = nullptr;
    UINT32 w = 0, h = 0;
    if (SUCCEEDED(reader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_VIDEO_STREAM, &curMt))) {
        MFGetAttributeSize(curMt, MF_MT_FRAME_SIZE, &w, &h);
        curMt->Release();
    }
    printf("  [SourceReader] Active NV12 stream: %ux%u\n", w, h);

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    t0.QuadPart = 0; t1.QuadPart = 0;
    int got = 0;
    BYTE *lastBuf = nullptr;
    DWORD lastLen = 0;

    for (int f = 0; f < nFrames; f++) {
        DWORD sidx = 0, flags = 0;
        LONGLONG ts = 0;
        IMFSample *sample = nullptr;
        hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &sidx, &flags, &ts, &sample);
        if (FAILED(hr)) { printf("  ReadSample(%d) FAILED hr=0x%08lx\n", f, (unsigned long)hr); break; }
        if (!sample) continue;
        if (got == 0) QueryPerformanceCounter(&t0);
        QueryPerformanceCounter(&t1);
        got++;

        IMFMediaBuffer *mb = nullptr;
        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&mb))) {
            BYTE *p = nullptr; DWORD curLen = 0;
            if (SUCCEEDED(mb->Lock(&p, nullptr, &curLen))) {
                if (f == nFrames - 1 || f == 0) {
                    uint64_t sumY = 0;
                    uint32_t yBytes = w * h;
                    for (uint32_t i = 0; i < yBytes && i < curLen; i += 4) sumY += p[i];
                    double meanY = yBytes ? (double)sumY / (double)(yBytes / 4) : 0.0;
                    printf("  frame#%02d len=%lu ts=%lld meanY=%.1f\n", f, (unsigned long)curLen, (long long)ts, meanY);
                }
                if (outPath && curLen > 0) {
                    if (lastLen < curLen) { free(lastBuf); lastBuf = (BYTE *)malloc(curLen); }
                    if (lastBuf) { memcpy(lastBuf, p, curLen); lastLen = curLen; }
                }
                mb->Unlock();
            }
            mb->Release();
        }
        sample->Release();
    }

    if (got >= 2 && t1.QuadPart > t0.QuadPart) {
        double sec = (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
        printf("[MF RESULT] %d NV12 frames in %.3f s -> %.2f FPS\n", got, sec, (double)(got - 1) / sec);
    }
    if (outPath && lastBuf && lastLen > 0) {
        FILE *fp = fopen(outPath, "wb");
        if (fp) { fwrite(lastBuf, 1, lastLen, fp); fclose(fp); printf("[SAVE] wrote %lu NV12 bytes to %s\n", (unsigned long)lastLen, outPath); }
    }
    free(lastBuf);
    reader->Release();
    src->Shutdown();
    src->Release();
    return (got > 0) ? 0 : 1;
}

static int DoDispInfo() {
    DISPLAY_DEVICEW dd; memset(&dd, 0, sizeof(dd)); dd.cb = sizeof(dd);
    for (DWORD i = 0; EnumDisplayDevicesW(NULL, i, &dd, 0); i++) {
        if (!(dd.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP)) continue;
        DEVMODEW dm; memset(&dm, 0, sizeof(dm)); dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsExW(dd.DeviceName, ENUM_CURRENT_SETTINGS, &dm, 0)) {
            const char *ori = (dm.dmDisplayOrientation == 0) ? "0(DEFAULT)"
                            : (dm.dmDisplayOrientation == 1) ? "90(DMDO_90)"
                            : (dm.dmDisplayOrientation == 2) ? "180(DMDO_180)"
                            : (dm.dmDisplayOrientation == 3) ? "270(DMDO_270)" : "?";
            printf("Display[%lu]: %ls (%ls) flags=0x%lx pos=(%ld,%ld) cur=%lux%lu ori=%s\n",
                   i, dd.DeviceName, dd.DeviceString, dd.StateFlags,
                   dm.dmPosition.x, dm.dmPosition.y,
                   dm.dmPelsWidth, dm.dmPelsHeight, ori);
        }
        memset(&dd, 0, sizeof(dd)); dd.cb = sizeof(dd);
    }
    /* Also query physical native mode via QueryDisplayConfig */
    UINT32 numPaths = 0, numModes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &numPaths, &numModes) == ERROR_SUCCESS && numPaths > 0) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(numPaths);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(numModes);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &numPaths, paths.data(), &numModes, modes.data(), NULL) == ERROR_SUCCESS) {
            for (UINT32 p = 0; p < numPaths; p++) {
                printf("ActivePath[%u]: rot=%u (1=ID,2=90,3=180,4=270) scaling=%u srcIdx=%u tgtIdx=%u\n",
                       p, (unsigned)paths[p].targetInfo.rotation, (unsigned)paths[p].targetInfo.scaling,
                       paths[p].sourceInfo.modeInfoIdx, paths[p].targetInfo.modeInfoIdx);
                UINT32 ti = paths[p].targetInfo.modeInfoIdx;
                if (ti < numModes && modes[ti].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_TARGET) {
                    auto &a = modes[ti].targetMode.targetVideoSignalInfo.activeSize;
                    printf("  TargetNativeActiveSize: %ux%u\n", a.cx, a.cy);
                }
                UINT32 si = paths[p].sourceInfo.modeInfoIdx;
                if (si < numModes && modes[si].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
                    auto &s = modes[si].sourceMode;
                    printf("  SourceDesktopSize:      %ux%u at (%ld,%ld)\n", s.width, s.height, s.position.x, s.position.y);
                }
            }
        }
    }
    return 0;
}

static int DoSnap(const char *outBmp) {
    SetProcessDPIAware();
    int w = GetSystemMetrics(SM_CXSCREEN);
    int h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) { printf("GetSystemMetrics failed %dx%d\n", w, h); return 1; }
    HDC hScr = GetDC(NULL);
    HDC hMem = CreateCompatibleDC(hScr);
    HBITMAP hBmp = CreateCompatibleBitmap(hScr, w, h);
    HGDIOBJ old = SelectObject(hMem, hBmp);
    BitBlt(hMem, 0, 0, w, h, hScr, 0, 0, SRCCOPY);
    SelectObject(hMem, old);

    /* Uniform 2x downscale when large so aspect ratio is always preserved */
    int div = (w > 1600 || h > 1600) ? 2 : 1;
    int dw = w / div;
    int dh = h / div;
    HDC hSmall = CreateCompatibleDC(hScr);
    HBITMAP hSmallBmp = CreateCompatibleBitmap(hScr, dw, dh);
    HGDIOBJ old2 = SelectObject(hSmall, hSmallBmp);
    SetStretchBltMode(hSmall, HALFTONE);
    old = SelectObject(hMem, hBmp);
    StretchBlt(hSmall, 0, 0, dw, dh, hMem, 0, 0, w, h, SRCCOPY);
    SelectObject(hMem, old);
    SelectObject(hSmall, old2);

    BITMAPINFOHEADER bi; memset(&bi, 0, sizeof(bi));
    bi.biSize = sizeof(bi);
    bi.biWidth = dw;
    bi.biHeight = -dh; /* top-down */
    bi.biPlanes = 1;
    bi.biBitCount = 24;
    bi.biCompression = BI_RGB;
    uint32_t stride = ((dw * 3U + 3U) & ~3U);
    uint32_t imgSz = stride * (uint32_t)dh;
    std::vector<uint8_t> pixels(imgSz);
    GetDIBits(hSmall, hSmallBmp, 0, dh, pixels.data(), (BITMAPINFO *)&bi, DIB_RGB_COLORS);

    BITMAPFILEHEADER bf; memset(&bf, 0, sizeof(bf));
    bf.bfType = 0x4D42;
    bf.bfOffBits = sizeof(bf) + sizeof(bi);
    bf.bfSize = bf.bfOffBits + imgSz;
    FILE *fp = fopen(outBmp, "wb");
    if (fp) {
        fwrite(&bf, 1, sizeof(bf), fp);
        fwrite(&bi, 1, sizeof(bi), fp);
        fwrite(pixels.data(), 1, imgSz, fp);
        fclose(fp);
        printf("[SNAP] %dx%d -> %dx%d saved to %s (%lu B)\n", w, h, dw, dh, outBmp, (unsigned long)bf.bfSize);
    }
    DeleteObject(hSmallBmp); DeleteDC(hSmall);
    DeleteObject(hBmp); DeleteDC(hMem);
    ReleaseDC(NULL, hScr);
    return fp ? 0 : 1;
}

struct K60_IInspectable : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetIids(ULONG *, IID **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetTrustLevel(int *) = 0;
};
struct K60_IAsyncInfo : public K60_IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Id(UINT32 *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(int *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ErrorCode(HRESULT *) = 0;
    virtual HRESULT STDMETHODCALLTYPE Cancel(void) = 0;
    virtual HRESULT STDMETHODCALLTYPE Close(void) = 0;
};
struct K60_IEnclosureLocation : public K60_IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_InDock(BYTE *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_InLid(BYTE *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Panel(int *) = 0;
};
struct K60_IEnclosureLocation2 : public K60_IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_RotationAngleInDegreesClockwise(UINT32 *) = 0;
};
struct K60_IDeviceInformation : public K60_IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Id(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Name(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_IsEnabled(BYTE *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_IsDefault(BYTE *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_EnclosureLocation(K60_IEnclosureLocation **) = 0;
};
struct K60_IVectorView : public K60_IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetAt(UINT32, K60_IDeviceInformation **) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(UINT32 *) = 0;
};
struct K60_IAsyncOp : public K60_IInspectable {
    virtual HRESULT STDMETHODCALLTYPE put_Completed(void *) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Completed(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(K60_IVectorView **) = 0;
};
struct K60_IDeviceInformationStatics : public K60_IInspectable {
    virtual HRESULT STDMETHODCALLTYPE CreateFromIdAsync(void *, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateFromIdAsyncAdditionalProperties(void *, void *, void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE FindAllAsync(void **) = 0;
    virtual HRESULT STDMETHODCALLTYPE FindAllAsyncDeviceClass(int, K60_IAsyncOp **) = 0;
};

static int DoWinRtCheck() {
    HMODULE hCb = LoadLibraryW(L"combase.dll");
    if (!hCb) { printf("LoadLibrary(combase.dll) failed\n"); return 1; }
    typedef HRESULT (WINAPI *PFN_RoInit)(int);
    typedef HRESULT (WINAPI *PFN_WinCreateStr)(LPCWSTR, UINT32, void **);
    typedef HRESULT (WINAPI *PFN_WinDelStr)(void *);
    typedef PCWSTR  (WINAPI *PFN_WinGetBuf)(void *, UINT32 *);
    typedef HRESULT (WINAPI *PFN_RoGetAct)(void *, REFIID, void **);
    auto pRoInit  = (PFN_RoInit)GetProcAddress(hCb, "RoInitialize");
    auto pMkStr   = (PFN_WinCreateStr)GetProcAddress(hCb, "WindowsCreateString");
    auto pDelStr  = (PFN_WinDelStr)GetProcAddress(hCb, "WindowsDeleteString");
    auto pGetBuf  = (PFN_WinGetBuf)GetProcAddress(hCb, "WindowsGetStringRawBuffer");
    auto pGetAct  = (PFN_RoGetAct)GetProcAddress(hCb, "RoGetActivationFactory");
    if (!pRoInit || !pMkStr || !pDelStr || !pGetBuf || !pGetAct) { printf("Missing combase exports\n"); return 1; }

    pRoInit(1 /*RO_INIT_MULTITHREADED*/);
    static const IID IID_DevInfoStatics = { 0xC17F100E, 0x3A46, 0x4A78, { 0x80, 0x13, 0x76, 0x9D, 0xC9, 0xB9, 0x73, 0x90 } };
    static const IID IID_AsyncInfo      = { 0x00000036, 0x0000, 0x0000, { 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46 } };
    static const IID IID_Encl2          = { 0x2885995B, 0xE07D, 0x485D, { 0x8A, 0x9E, 0xBD, 0xF2, 0x9A, 0xEF, 0x4F, 0x66 } };

    const wchar_t *clsName = L"Windows.Devices.Enumeration.DeviceInformation";
    void *hCls = nullptr;
    pMkStr(clsName, (UINT32)wcslen(clsName), &hCls);
    K60_IDeviceInformationStatics *stat = nullptr;
    HRESULT hr = pGetAct(hCls, IID_DevInfoStatics, (void **)&stat);
    pDelStr(hCls);
    if (FAILED(hr) || !stat) { printf("RoGetActivationFactory failed hr=0x%08lx\n", (unsigned long)hr); return 1; }

    K60_IAsyncOp *op = nullptr;
    hr = stat->FindAllAsyncDeviceClass(4 /*DeviceClass::VideoCapture*/, &op);
    if (FAILED(hr) || !op) { printf("FindAllAsyncDeviceClass failed hr=0x%08lx\n", (unsigned long)hr); stat->Release(); return 1; }

    K60_IAsyncInfo *ai = nullptr;
    if (SUCCEEDED(op->QueryInterface(IID_AsyncInfo, (void **)&ai)) && ai) {
        int st = 0;
        for (int i = 0; i < 200; i++) {
            ai->get_Status(&st);
            if (st != 0) break;
            Sleep(20);
        }
        ai->Release();
    }

    K60_IVectorView *vec = nullptr;
    hr = op->GetResults(&vec);
    if (SUCCEEDED(hr) && vec) {
        UINT32 n = 0;
        vec->get_Size(&n);
        printf("[WinRT DeviceInformation] Found %u VideoCapture device(s):\n", n);
        const char *panels[] = { "Unknown", "Front", "Back", "Top", "Bottom", "Left", "Right" };
        for (UINT32 i = 0; i < n; i++) {
            K60_IDeviceInformation *di = nullptr;
            if (FAILED(vec->GetAt(i, &di)) || !di) continue;
            void *hName = nullptr;
            di->get_Name(&hName);
            UINT32 nl = 0;
            const wchar_t *name = hName ? pGetBuf(hName, &nl) : L"(null)";
            K60_IEnclosureLocation *el = nullptr;
            di->get_EnclosureLocation(&el);
            if (el) {
                BYTE inDock = 0, inLid = 0; int panel = 0; UINT32 rot = 0xFFFFFFFFU;
                el->get_InDock(&inDock); el->get_InLid(&inLid); el->get_Panel(&panel);
                K60_IEnclosureLocation2 *el2 = nullptr;
                if (SUCCEEDED(el->QueryInterface(IID_Encl2, (void **)&el2)) && el2) {
                    el2->get_RotationAngleInDegreesClockwise(&rot);
                    el2->Release();
                }
                const char *ps = (panel >= 0 && panel <= 6) ? panels[panel] : "?";
                printf("  [%u] EnclosureLocation: Panel=%d(%s) RotationCW=%u InDock=%u InLid=%u | name=",
                       i, panel, ps, rot, (unsigned)inDock, (unsigned)inLid);
                for (const wchar_t *q = name; *q && *q < 128; q++) putchar((char)*q);
                putchar('\n');
                el->Release();
            } else {
                printf("  [%u] EnclosureLocation: NULL | name=", i);
                for (const wchar_t *q = name; *q && *q < 128; q++) putchar((char)*q);
                putchar('\n');
            }
            if (hName) pDelStr(hName);
            di->Release();
        }
        vec->Release();
    } else {
        printf("GetResults failed hr=0x%08lx\n", (unsigned long)hr);
    }
    op->Release();
    stat->Release();
    return 0;
}

static int DoSetContainer(bool external) {
    HMODULE hCm = LoadLibraryW(L"cfgmgr32.dll");
    if (!hCm) return 1;
    typedef DWORD (WINAPI *PFN_GetListSize)(ULONG *, LPGUID, LPCWSTR, ULONG);
    typedef DWORD (WINAPI *PFN_GetList)(LPGUID, LPCWSTR, LPWSTR, ULONG, ULONG);
    typedef DWORD (WINAPI *PFN_GetIfProp)(LPCWSTR, const K60_DEVPROPKEY *, ULONG *, BYTE *, ULONG *, ULONG);
    typedef DWORD (WINAPI *PFN_SetIfProp)(LPCWSTR, const K60_DEVPROPKEY *, ULONG, const BYTE *, ULONG, ULONG);
    typedef DWORD (WINAPI *PFN_LocateDev)(DWORD *, LPWSTR, ULONG);
    typedef DWORD (WINAPI *PFN_SetDevProp)(DWORD, const K60_DEVPROPKEY *, ULONG, const BYTE *, ULONG, ULONG);
    auto pSize   = (PFN_GetListSize)GetProcAddress(hCm, "CM_Get_Device_Interface_List_SizeW");
    auto pList   = (PFN_GetList)GetProcAddress(hCm, "CM_Get_Device_Interface_ListW");
    auto pGetIf  = (PFN_GetIfProp)GetProcAddress(hCm, "CM_Get_Device_Interface_PropertyW");
    auto pSetIf  = (PFN_SetIfProp)GetProcAddress(hCm, "CM_Set_Device_Interface_PropertyW");
    auto pLocate = (PFN_LocateDev)GetProcAddress(hCm, "CM_Locate_DevNodeW");
    auto pSetDev = (PFN_SetDevProp)GetProcAddress(hCm, "CM_Set_DevNode_PropertyW");
    if (!pSize || !pList || !pGetIf || !pLocate || !pSetDev) return 1;

    GUID cat = K60_KSCATEGORY_VIDEO_CAMERA;
    ULONG sz = 0;
    if (pSize(&sz, &cat, nullptr, 0) != 0 || sz == 0) return 1;
    wchar_t *buf = (wchar_t *)calloc(sz, sizeof(wchar_t));
    if (!buf) return 1;
    if (pList(&cat, nullptr, buf, sz, 0) != 0) { free(buf); return 1; }

    static const K60_DEVPROPKEY kInstanceId = {
        { 0x78C34FC8, 0x104A, 0x4ACA, { 0x9E, 0xA4, 0x52, 0x4D, 0x52, 0x99, 0x6E, 0x57 } }, 256
    };
    static const K60_DEVPROPKEY kContainerId = {
        { 0x8C7ED206, 0x3F8A, 0x4827, { 0xB3, 0xAB, 0xAE, 0x9E, 0x1F, 0xAE, 0xFC, 0x6C } }, 2
    };
    static const K60_DEVPROPKEY kInLocal = {
        { 0x8C7ED206, 0x3F8A, 0x4827, { 0xB3, 0xAB, 0xAE, 0x9E, 0x1F, 0xAE, 0xFC, 0x6C } }, 4
    };
    int idx = 0;
    for (const wchar_t *p = buf; *p; p += wcslen(p) + 1, idx++) {
        wchar_t instId[256] = L"";
        ULONG pt = 0, cb = sizeof(instId);
        pGetIf(p, &kInstanceId, &pt, (BYTE *)instId, &cb, 0);
        DWORD devInst = 0;
        if (!instId[0] || pLocate(&devInst, instId, 0) != 0) continue;

        GUID cid = external
            ? GUID{ 0xA60C2000UL + (ULONG)idx, 0x8550, 0x4B60, { 0x90, 0x10, 0x53, 0x4F, 0x43, 0x52, 0x41, 0x54 } }
            : GUID{ 0x00000000UL, 0x0000, 0x0000, { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF } };
        BYTE inLoc = external ? 0 : 0xFF; /* DEVPROP_FALSE=0, DEVPROP_TRUE=-1 */
        DWORD cr1 = pSetDev(devInst, &kContainerId, 0x0000000DUL /*GUID*/, (const BYTE *)&cid, sizeof(cid), 0);
        DWORD cr2 = pSetDev(devInst, &kInLocal, 0x00000011UL /*BOOLEAN*/, &inLoc, sizeof(inLoc), 0);
        DWORD cr3 = pSetIf ? pSetIf(p, &kContainerId, 0x0000000DUL, (const BYTE *)&cid, sizeof(cid), 0) : 99;
        DWORD cr4 = pSetIf ? pSetIf(p, &kInLocal, 0x00000011UL, &inLoc, sizeof(inLoc), 0) : 99;
        if (external) {
            if (pSetIf) pSetIf(p, &K60_DEVPKEY_Device_PhysicalDeviceLocation, 0, nullptr, 0, 0);
            pSetDev(devInst, &K60_DEVPKEY_Device_PhysicalDeviceLocation, 0, nullptr, 0, 0);
        }
        printf("[%d] %s container: devCid=0x%lx devLoc=0x%lx ifCid=0x%lx ifLoc=0x%lx\n",
               idx, external ? "EXT" : "LOCAL", (unsigned long)cr1, (unsigned long)cr2, (unsigned long)cr3, (unsigned long)cr4);
    }
    free(buf);
    return 0;
}

static int DoExtTest(UINT32 idx) {
    IMFAttributes *attrs = nullptr;
    IMFActivate **devs = nullptr;
    UINT32 count = 0;
    MFCreateAttributes(&attrs, 1);
    attrs->SetGUID(K60_MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, K60_MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
    HRESULT hr = MFEnumDeviceSources(attrs, &devs, &count);
    attrs->Release();
    if (FAILED(hr) || idx >= count) { printf("Device %u not found\n", idx); return 1; }
    IMFMediaSource *src = nullptr;
    hr = devs[idx]->ActivateObject(IID_IMFMediaSource, (void **)&src);
    for (UINT32 i = 0; i < count; i++) devs[i]->Release();
    CoTaskMemFree(devs);
    if (FAILED(hr) || !src) { printf("ActivateObject failed hr=0x%08lx\n", (unsigned long)hr); return 1; }

    K60_IMFExtendedCameraController *ecc = nullptr;
    IMFGetService *gs = nullptr;
    if (SUCCEEDED(src->QueryInterface(IID_IMFGetService, (void **)&gs)) && gs) {
        hr = gs->GetService(GUID_NULL, K60_IID_IMFExtendedCameraController, (void **)&ecc);
        printf("GetService(GUID_NULL, IMFExtendedCameraController): hr=0x%08lx ecc=%p\n", (unsigned long)hr, (void *)ecc);
        gs->Release();
    }
    if (!ecc) {
        hr = src->QueryInterface(K60_IID_IMFExtendedCameraController, (void **)&ecc);
        printf("QI(IMFExtendedCameraController): hr=0x%08lx ecc=%p\n", (unsigned long)hr, (void *)ecc);
    }
    if (ecc) {
        struct { ULONG id; const char *name; } ids[] = {
            { 8,  "TORCHMODE" },        { 9,  "FLASHMODE" },
            { 11, "WHITEBALANCEMODE" }, { 12, "EXPOSUREMODE" }, { 13, "FOCUSMODE" },
            { 16, "EVCOMPENSATION" },   { 20, "FOCUSSTATE" },   { 21, "ROI_CONFIGCAPS" },
            { 22, "ROI_ISPCONTROL" },   { 26, "ISO_ADVANCED" }
        };
        for (auto &it : ids) {
            K60_IMFExtendedCameraControl *ctl = nullptr;
            HRESULT chr = ecc->GetExtendedCameraControl(0xFFFFFFFFUL, it.id, &ctl);
            if (SUCCEEDED(chr) && ctl) {
                ULONGLONG cap = ctl->GetCapabilities();
                ULONGLONG flg = ctl->GetFlags();
                BYTE *pl = nullptr; ULONG plSz = 0;
                HRESULT lhr = ctl->LockPayload(&pl, &plSz);
                if (SUCCEEDED(lhr)) ctl->UnlockPayload();
                printf("  [OK]   id=%2lu %-16s cap=0x%llx flg=0x%llx payload=%luB\n", it.id, it.name, cap, flg, plSz);
                ctl->Release();
            } else {
                printf("  [FAIL] id=%2lu %-16s hr=0x%08lx\n", it.id, it.name, (unsigned long)chr);
            }
        }
        ecc->Release();
    }
    src->Shutdown();
    src->Release();
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        puts("Usage: k60cam_reg.exe <register [rearRot=90] [frontRot=270] | unregister | list | pld | setpld <rearRot> <frontRot> | clearpld | setext | setlocal | winrt | disp | snap <out.bmp> | test <idx> [frames] [out.nv12]>");
        return 2;
    }
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_FULL);

    int rc = 0;
    if (strcmp(argv[1], "register") == 0) {
        uint32_t rearRot  = (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 0) : 90U;
        uint32_t frontRot = (argc >= 4) ? (uint32_t)strtoul(argv[3], NULL, 0) : 0U;
        rc = DoRegister(false, rearRot, frontRot, false);
        if (rc == 0) (void)DoPldOp(true, false, rearRot, frontRot);
    } else if (strcmp(argv[1], "register_ext") == 0) {
        rc = DoRegister(false, 0, 0, true);
    } else if (strcmp(argv[1], "unregister") == 0) {
        rc = DoRegister(true, 0, 0, false);
    } else if (strcmp(argv[1], "list") == 0) {
        rc = DoList();
    } else if (strcmp(argv[1], "pld") == 0) {
        rc = DoPldOp(false, false, 0, 0);
    } else if (strcmp(argv[1], "setpld") == 0 && argc >= 4) {
        rc = DoPldOp(true, false, (uint32_t)strtoul(argv[2], NULL, 0), (uint32_t)strtoul(argv[3], NULL, 0));
    } else if (strcmp(argv[1], "clearpld") == 0) {
        rc = DoPldOp(true, true, 0, 0);
    } else if (strcmp(argv[1], "setext") == 0) {
        rc = DoSetContainer(true);
    } else if (strcmp(argv[1], "setlocal") == 0) {
        rc = DoSetContainer(false);
    } else if (strcmp(argv[1], "winrt") == 0) {
        rc = DoWinRtCheck();
    } else if (strcmp(argv[1], "disp") == 0) {
        rc = DoDispInfo();
    } else if (strcmp(argv[1], "snap") == 0 && argc >= 3) {
        rc = DoSnap(argv[2]);
    } else if (strcmp(argv[1], "click") == 0 && argc >= 4) {
        SetProcessDPIAware();
        int cx = atoi(argv[2]), cy = atoi(argv[3]);
        SetCursorPos(cx, cy);
        Sleep(80);
        mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
        Sleep(40);
        mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
        printf("[CLICK] (%d,%d)\n", cx, cy);
        rc = 0;
    } else if (strcmp(argv[1], "ext") == 0 && argc >= 3) {
        rc = DoExtTest((UINT32)strtoul(argv[2], NULL, 0));
    } else if (strcmp(argv[1], "test1080") == 0 && argc >= 3) {
        UINT32 idx = (UINT32)strtoul(argv[2], NULL, 0);
        int n = (argc >= 4) ? atoi(argv[3]) : 60;
        const char *out = (argc >= 5) ? argv[4] : nullptr;
        rc = DoTest(idx, n, out, 1080U);
    } else if (strcmp(argv[1], "test") == 0 && argc >= 3) {
        UINT32 idx = (UINT32)strtoul(argv[2], NULL, 0);
        int n = (argc >= 4) ? atoi(argv[3]) : 20;
        const char *out = (argc >= 5) ? argv[4] : nullptr;
        rc = DoTest(idx, n, out);
    } else {
        puts("Unknown command");
        rc = 2;
    }

    MFShutdown();
    CoUninitialize();
    return rc;
}
