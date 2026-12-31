/* SPDX-License-Identifier: Apache-2.0 */
/*
 * GoodixFod.h - Shared WBDI + vendor IOCTL + WinBio ABI definitions
 * for Redmi K60 Pro (socrates, SM8550, Goodix optical FOD).
 *
 * Compatible with both kernel-mode WDM (win_nt_min.h) and user-mode Win32.
 */
#ifndef GOODIX_FOD_H
#define GOODIX_FOD_H

#include <stdint.h>
#include <stddef.h>

#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((uint32_t)(DeviceType) << 16) | ((uint32_t)(Access) << 14) | ((uint32_t)(Function) << 2) | (uint32_t)(Method))
#endif

#ifndef METHOD_BUFFERED
#define METHOD_BUFFERED 0u
#endif
#ifndef FILE_ANY_ACCESS
#define FILE_ANY_ACCESS 0u
#endif
#ifndef FILE_DEVICE_BIOMETRIC
#define FILE_DEVICE_BIOMETRIC 0x00000044u
#endif

/* Standard WBDI IOCTLs (winbio_ioctl.h) */
#define IOCTL_BIOMETRIC_GET_ATTRIBUTES    CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x001u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_RESET             CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x002u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_CALIBRATE         CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x003u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_GET_SENSOR_STATUS CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x004u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_CAPTURE_DATA      CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x005u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_UPDATE_FIRMWARE   CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x006u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BIOMETRIC_GET_SUPPORTED_ALGORITHMS CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x007u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Vendor IOCTLs between WinShengFpcEngine.dll and WinShengFpc.sys (matches WinFPC FpcVendor.h) */
#define IOCTL_BFP_GET_SENSOR_INFO         CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x800u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BFP_BEGIN_ENROLL            CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x801u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BFP_UPDATE_ENROLL           CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x802u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BFP_COMMIT_ENROLL           CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x803u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BFP_DISCARD_ENROLL          CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x804u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BFP_IDENTIFY                CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x805u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BFP_VALIDATE_CAPTURE        CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x806u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BFP_ENUMERATE               CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x807u, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BFP_REMOVE_FINGER           CTL_CODE(FILE_DEVICE_BIOMETRIC, 0x808u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* GUID_DEVINTERFACE_BIOMETRIC_READER = {E2B5183A-99EA-4CC3-AD6B-80CA8D715B80} */
typedef struct _WS_GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
} WS_GUID;

static const WS_GUID kGuidDevInterfaceBiometricReader = {
    0xE2B5183Au, 0x99EAu, 0x4CC3u, { 0xAD, 0x6B, 0x80, 0xCA, 0x8D, 0x71, 0x5B, 0x80 }
};

/* SocratesFpCaptureFormat = {53C0A7F2-2F8C-4C1A-9B6D-534F43524154} */
static const WS_GUID kBfpCaptureFormat = {
    0x53C0A7F2u, 0x2F8Cu, 0x4C1Au, { 0x9B, 0x6D, 0x53, 0x4F, 0x43, 0x52, 0x41, 0x54 }
};

/* Standard WINBIO constants */
#define WINBIO_TYPE_FINGERPRINT            0x00000008u
#define WINBIO_SENSOR_BASIC_MODE           0x00000001u
#define WINBIO_SUBTYPE_NO_INFORMATION      0x00u
#define WINBIO_SUBTYPE_ANY                 0xFFu

#define WINBIO_CAPABILITY_SENSOR           0x00000001u
#define WINBIO_CAPABILITY_MATCHING         0x00000002u
#define WINBIO_CAPABILITY_DATABASE         0x00000004u
#define WINBIO_CAPABILITY_PROCESSING       0x00000008u

#define WINBIO_SENSOR_ACCEPT               1u
#define WINBIO_SENSOR_REJECT               2u
#define WINBIO_SENSOR_READY                3u
#define WINBIO_SENSOR_BUSY                 4u
#define WINBIO_SENSOR_NOT_CALIBRATED       5u
#define WINBIO_SENSOR_FAILURE              6u

#define WINBIO_NO_PURPOSE_AVAILABLE        0x00u
#define WINBIO_PURPOSE_VERIFY              0x01u
#define WINBIO_PURPOSE_IDENTIFY            0x02u
#define WINBIO_PURPOSE_ENROLL              0x04u
#define WINBIO_PURPOSE_ENROLL_FOR_VERIFICATION 0x08u
#define WINBIO_PURPOSE_ENROLL_FOR_IDENTIFICATION 0x10u

#define WINBIO_DATA_FLAG_RAW               0x20u
#define WINBIO_DATA_FLAG_PROCESSED         0x80u
#define WINBIO_DATA_FLAG_OPTION_MASK_PRESENT 0x08u

#define WINBIO_FP_TOO_HIGH                 1u
#define WINBIO_FP_TOO_LOW                  2u
#define WINBIO_FP_TOO_LEFT                 3u
#define WINBIO_FP_TOO_RIGHT                4u
#define WINBIO_FP_TOO_FAST                 5u
#define WINBIO_FP_TOO_SLOW                 6u
#define WINBIO_FP_POOR_QUALITY             7u
#define WINBIO_FP_TOO_SKEWED               8u
#define WINBIO_FP_TOO_SHORT                9u
#define WINBIO_FP_MERGE_FAILURE            10u

/* Standard WINBIO HRESULTs */
#define WS_S_OK                            ((int32_t)0x00000000L)
#define WS_E_INVALIDARG                    ((int32_t)0x80070057L)
#define WS_E_OUTOFMEMORY                   ((int32_t)0x8007000EL)
#define WS_E_NOTIMPL                       ((int32_t)0x80004001L)
#define WS_WINBIO_I_MORE_DATA              ((int32_t)0x00090001L)
#define WS_WINBIO_E_UNSUPPORTED_FACTOR     ((int32_t)0x80098001L)
#define WS_WINBIO_E_INVALID_UNIT           ((int32_t)0x80098002L)
#define WS_WINBIO_E_UNKNOWN_ID             ((int32_t)0x80098003L)
#define WS_WINBIO_E_CANCELED               ((int32_t)0x80098004L)
#define WS_WINBIO_E_NO_MATCH               ((int32_t)0x80098005L)
#define WS_WINBIO_E_CAPTURE_ABORTED        ((int32_t)0x80098006L)
#define WS_WINBIO_E_ENROLLMENT_IN_PROGRESS ((int32_t)0x80098007L)
#define WS_WINBIO_E_BAD_CAPTURE            ((int32_t)0x80098008L)
#define WS_WINBIO_E_INVALID_CONTROL_CODE   ((int32_t)0x80098009L)
#define WS_WINBIO_E_DATA_COLLECTION_IN_PROGRESS ((int32_t)0x8009800BL)
#define WS_WINBIO_E_UNSUPPORTED_DATA_FORMAT ((int32_t)0x8009800CL)
#define WS_WINBIO_E_UNSUPPORTED_DATA_TYPE  ((int32_t)0x8009800DL)
#define WS_WINBIO_E_UNSUPPORTED_PURPOSE    ((int32_t)0x8009800EL)
#define WS_WINBIO_E_INVALID_DEVICE_STATE   ((int32_t)0x8009800FL)
#define WS_WINBIO_E_DEVICE_BUSY            ((int32_t)0x80098010L)
#define WS_WINBIO_E_DATABASE_CANT_CREATE   ((int32_t)0x80098011L)
#define WS_WINBIO_E_DATABASE_NO_SUCH_RECORD ((int32_t)0x8009801BL)
#define WS_WINBIO_E_DATABASE_NO_RESULTS    ((int32_t)0x8009801FL)
#define WS_WINBIO_E_DATABASE_NO_MORE_RECORDS ((int32_t)0x80098020L)
#define WS_WINBIO_E_DUPLICATE_ENROLLMENT   ((int32_t)0x8009801CL)
#define WS_WINBIO_E_DEVICE_FAILURE         ((int32_t)0x80098036L)

#define WINBIO_MAX_STRING_LEN              256u
#define WINBIO_BIR_FIELD_BIOMETRIC_TYPE        0x0040u
#define WINBIO_BIR_FIELD_BIOMETRIC_SUBTYPE     0x0080u
#define WINBIO_BIR_FIELD_CBEFF_HEADER_VERSION  0x0100u
#define WINBIO_BIR_FIELD_PATRON_HEADER_VERSION 0x0200u
#define WINBIO_BIR_FIELD_BIOMETRIC_PURPOSE     0x0400u
#define WINBIO_BIR_FIELD_QUALITY               0x1000u
#define BFP_ENROLL_SAMPLES                     15u

/* Exact Windows SDK winbio_types.h / winbio_ioctl.h binary layouts */
typedef struct _WS_WINBIO_VERSION {
    uint32_t MajorVersion;
    uint32_t MinorVersion;
} WS_WINBIO_VERSION;

typedef struct _WS_WINBIO_REGISTERED_FORMAT {
    uint16_t Owner;
    uint16_t Type;
} WS_WINBIO_REGISTERED_FORMAT;

typedef struct _WS_WINBIO_BIR_DATA {
    uint32_t Size;
    uint32_t Offset;
} WS_WINBIO_BIR_DATA;

typedef struct _WS_WINBIO_BIR {
    WS_WINBIO_BIR_DATA HeaderBlock;
    WS_WINBIO_BIR_DATA StandardDataBlock;
    WS_WINBIO_BIR_DATA VendorDataBlock;
    WS_WINBIO_BIR_DATA SignatureBlock;
} WS_WINBIO_BIR;

typedef struct _WS_WINBIO_BIR_HEADER {
    uint16_t ValidFields;
    uint8_t  HeaderVersion;
    uint8_t  PatronHeaderVersion;
    uint8_t  DataFlags;
    uint32_t Type;
    uint8_t  Subtype;
    uint8_t  Purpose;
    uint8_t  DataQuality;
    int64_t  CreationDate;
    struct {
        int64_t BeginDate;
        int64_t EndDate;
    } ValidityPeriod;
    WS_WINBIO_REGISTERED_FORMAT BiometricDataFormat;
    WS_WINBIO_REGISTERED_FORMAT ProductId;
} WS_WINBIO_BIR_HEADER;

typedef struct _WS_WINBIO_SENSOR_ATTRIBUTES {
    uint32_t          PayloadSize;
    int32_t           WinBioHresult;
    WS_WINBIO_VERSION WinBioVersion;
    uint32_t          SensorType;
    uint32_t          SensorSubType;
    uint32_t          Capabilities;
    uint16_t          ManufacturerName[WINBIO_MAX_STRING_LEN];
    uint16_t          ModelName[WINBIO_MAX_STRING_LEN];
    uint16_t          SerialNumber[WINBIO_MAX_STRING_LEN];
    WS_WINBIO_VERSION FirmwareVersion;
    uint32_t          SupportedFormatEntries;
    WS_WINBIO_REGISTERED_FORMAT SupportedFormat[1];
} WS_WINBIO_SENSOR_ATTRIBUTES;

typedef struct _WS_WINBIO_BLANK_PAYLOAD {
    uint32_t PayloadSize;
    int32_t  WinBioHresult;
} WS_WINBIO_BLANK_PAYLOAD;

typedef struct _WS_WINBIO_DIAGNOSTICS {
    uint32_t PayloadSize;
    int32_t  WinBioHresult;
    uint32_t SensorStatus;
    uint32_t VendorDiagnosticsSize;
    uint8_t  VendorDiagnostics[1];
} WS_WINBIO_DIAGNOSTICS;

typedef struct _WS_WINBIO_CALIBRATION_INFO {
    uint32_t PayloadSize;
    int32_t  WinBioHresult;
    uint32_t CalibrationDataSize;
    uint8_t  CalibrationData[1];
} WS_WINBIO_CALIBRATION_INFO;

typedef struct _WS_WINBIO_CAPTURE_PARAMETERS {
    uint32_t PayloadSize;
    uint8_t  Purpose;
    WS_WINBIO_REGISTERED_FORMAT Format;
    WS_GUID  VendorFormat;
    uint8_t  Flags;
} WS_WINBIO_CAPTURE_PARAMETERS;

typedef struct _WS_WINBIO_CAPTURE_DATA {
    uint32_t PayloadSize;
    int32_t  WinBioHresult;
    uint32_t SensorStatus;
    uint32_t RejectDetail;
    uint32_t CaptureDataSize; /* WINBIO_DATA.Size */
    uint8_t  CaptureDataBytes[1]; /* WINBIO_DATA.Data (BFP_CAPTURE_BIR follows) */
} WS_WINBIO_CAPTURE_DATA;

/* Packed vendor structs (matching FpcVendor.h) */
#pragma pack(push, 1)

#define BFP_MAX_DATABASE_BYTES (8u * 1024u * 1024u)
#define BFP_MAX_CANDIDATES     25u
#define BFP_MAX_ENUM_FINGERS   10u
#define SOC_MAX_FINGERS        5u

typedef struct _BFP_CAPTURE_TOKEN {
    uint32_t PayloadSize;
    uint32_t Purpose;
    WS_GUID  Nonce;
} BFP_CAPTURE_TOKEN;

typedef struct _BFP_CAPTURE_BIR {
    WS_WINBIO_BIR        Bir;
    WS_WINBIO_BIR_HEADER Header;
    BFP_CAPTURE_TOKEN    Token;
} BFP_CAPTURE_BIR;

typedef struct _BFP_SENSOR_INFO {
    uint32_t PayloadSize;
    uint32_t Width;
    uint32_t Height;
    uint32_t MaxEnrollments;
} BFP_SENSOR_INFO;

typedef struct _BFP_BEGIN_ENROLL {
    uint32_t PayloadSize;
    uint32_t SubFactor;
} BFP_BEGIN_ENROLL;

typedef struct _BFP_ENROLL_STATUS {
    uint32_t PayloadSize;
    uint32_t Remaining;
    uint32_t TemplateId;
    uint32_t FingerId;
    int32_t  WinBioHresult;
    uint32_t RejectDetail;
} BFP_ENROLL_STATUS;

typedef struct _BFP_ENROLL_COMMIT {
    uint32_t PayloadSize;
    uint32_t TemplateId;
    uint32_t FingerId;
    uint32_t DatabaseBytes;
} BFP_ENROLL_COMMIT;

#define BFP_MATCH_FLAG_ALLOW_PRUNE 0x00000001u

typedef struct _BFP_MATCH_REQUEST {
    BFP_CAPTURE_TOKEN Token;
    uint32_t          CandidateCount;
    uint32_t          Flags;
} BFP_MATCH_REQUEST;

typedef struct _BFP_MATCH_CANDIDATE {
    uint32_t FingerId;
    uint32_t DatabaseBytes;
} BFP_MATCH_CANDIDATE;

typedef struct _BFP_IDENTIFY_RESULT {
    uint32_t PayloadSize;
    uint32_t Matched;
    uint32_t FingerId;
    uint32_t TemplateId;
    uint32_t CandidateIndex;
    uint32_t RejectDetail;
} BFP_IDENTIFY_RESULT;

typedef struct _BFP_ENROLLMENT_RECORD {
    uint32_t TemplateId;
    uint32_t FingerId;
} BFP_ENROLLMENT_RECORD;

/* WBF TemplateBlob written by IOCTL_BFP_COMMIT_ENROLL and read back by
 * GoodixFodEngine.dll when reconciling WBF storage against the Goodix TA. */
#define SOC_ENROLL_MAGIC   0x53465031u /* 'SFP1' */
#define SOC_ENROLL_VERSION 1u

typedef struct _SOC_ENROLL_MARKER {
    uint32_t Magic;
    uint32_t Group;
    uint32_t FingerId;
    uint32_t Version;
} SOC_ENROLL_MARKER;

typedef struct _BFP_ENUMERATE_OUT {
    uint32_t PayloadSize;
    int32_t  WinBioHresult;
    uint32_t GfError;
    uint32_t Count;
    uint32_t Gids[BFP_MAX_ENUM_FINGERS];
    uint32_t Fids[BFP_MAX_ENUM_FINGERS];
} BFP_ENUMERATE_OUT;

typedef struct _BFP_REMOVE_FINGER_IN {
    uint32_t PayloadSize;
    uint32_t GroupId;
    uint32_t FingerId;
} BFP_REMOVE_FINGER_IN;

typedef struct _BFP_REMOVE_FINGER_OUT {
    uint32_t PayloadSize;
    int32_t  WinBioHresult;
    uint32_t GfError;
} BFP_REMOVE_FINGER_OUT;

#pragma pack(pop)

_Static_assert(sizeof(WS_WINBIO_BLANK_PAYLOAD) == 8, "RESET ABI");
_Static_assert(sizeof(WS_WINBIO_DIAGNOSTICS) == 20, "diagnostics ABI");
_Static_assert(sizeof(WS_WINBIO_BIR_HEADER) == 48, "BIR header ABI");
_Static_assert(sizeof(WS_WINBIO_CAPTURE_PARAMETERS) == 32, "capture parameters ABI");
_Static_assert(offsetof(WS_WINBIO_CAPTURE_DATA, CaptureDataBytes) == 20, "capture ABI");
_Static_assert(sizeof(BFP_CAPTURE_BIR) == 104, "capture BIR ABI");
_Static_assert(sizeof(BFP_ENROLL_STATUS) == 24, "update ABI");
_Static_assert(sizeof(BFP_ENROLL_COMMIT) == 16, "commit ABI");
_Static_assert(sizeof(SOC_ENROLL_MARKER) == 16, "enroll marker ABI");
_Static_assert(sizeof(BFP_ENUMERATE_OUT) == 96, "enumerate ABI");
_Static_assert(sizeof(BFP_REMOVE_FINGER_IN) == 12, "remove input ABI");
_Static_assert(sizeof(BFP_REMOVE_FINGER_OUT) == 12, "remove output ABI");

#endif /* GOODIX_FOD_H */
