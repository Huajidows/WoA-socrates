/* SPDX-License-Identifier: MIT
 *
 * GoodixFodOverlay.c - Windows Hello under-display optical fingerprint
 * illumination overlay + LocalSystem service for Redmi K60 Pro (socrates).
 *
 * Architecture (adapted from frost-1256/spacewar-fingerprint's MIT-licensed
 * SpacewarFodOverlay.cxx, simplified to poll the WBDI FOD control device):
 *
 *   GoodixFodOverlay.exe --service   LocalSystem service (Session 0)
 *      └─ duplicate LocalSystem token -> TokenSessionId = active console
 *         session, TokenUIAccess = 1 -> CreateProcessAsUser --broker
 *   GoodixFodOverlay.exe --broker    in the user session
 *      └─ polls \\.\GoodixFodCtrl, launches --ui on the active input
 *         desktop (WinSta0\Default or WinSta0\Winlogon)
 *   GoodixFodOverlay.exe --ui <pid>  layered topmost window at the FOD
 *      └─ shows a dark translucent target badge while a capture is armed;
 *         on WM_POINTERDOWN (or mouse down) it immediately paints a pure
 *         white disc over the optical sensor, waits 60 ms for the panel to
 *         settle, then sends IOCTL_GOODIX_FOD_TRIGGER (carrying the seq of
 *         the ARMED state) so the driver captures exactly one image for this
 *         finger press.  On finger-up it draws the target again and sends
 *         CANCEL for a trigger the worker has not consumed yet.  Touches are
 *         consumed so the lock screen curtain does not swallow them.
 *         (a4; a3's persistent white disc was reverted at the user's request:
 *         Android lights the FOD area only while a finger is down.)
 *
 * No CRT: the executable is linked freestanding with hand-written import
 * libraries and has its own entry point (GoodixFodEntry).
 */

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <winioctl.h>
#include <winuser.h>
#include <ntddvdeo.h>
#include <stdint.h>
#include <stddef.h>
#include "GoodixFodAbi.h"

/* ------------------------------------------------------------------ strings */

static size_t wlen(const wchar_t *s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static void wcopy(wchar_t *dst, size_t cap, const wchar_t *src) {
    size_t i = 0;
    if (!dst || cap == 0) return;
    while (src && src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static void wappend(wchar_t *dst, size_t cap, const wchar_t *src) {
    size_t n = wlen(dst);
    size_t i = 0;
    if (!dst || cap == 0) return;
    while (src && src[i] && n + 1 < cap) { dst[n++] = src[i++]; }
    dst[n] = 0;
}

static void wappend_char(wchar_t *dst, size_t cap, wchar_t c) {
    size_t n = wlen(dst);
    if (!dst || cap == 0 || n + 1 >= cap) return;
    dst[n] = c;
    dst[n + 1] = 0;
}

static void wappend_u32(wchar_t *dst, size_t cap, uint32_t v) {
    wchar_t tmp[16];
    int n = 0;
    if (v == 0) { tmp[n++] = L'0'; }
    else while (v && n < 15) { tmp[n++] = (wchar_t)(L'0' + (v % 10U)); v /= 10U; }
    while (n > 0) wappend_char(dst, cap, tmp[--n]);
}

static int weq(const wchar_t *a, const wchar_t *b) {
    if (!a || !b) return 0;
    while (*a && *b) { if (*a != *b) return 0; a++; b++; }
    return *a == *b;
}

static size_t alen(const char *s) {
    size_t n = 0;
    while (s && s[n]) n++;
    return n;
}

static void acopy(char *dst, size_t cap, const char *src) {
    size_t i = 0;
    if (!dst || cap == 0) return;
    while (src && src[i] && i + 1 < cap) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

static void aappend(char *dst, size_t cap, const char *src) {
    size_t n = alen(dst);
    size_t i = 0;
    if (!dst || cap == 0) return;
    while (src && src[i] && n + 1 < cap) { dst[n++] = src[i++]; }
    dst[n] = 0;
}

static void aappend_u32(char *dst, size_t cap, uint32_t v) {
    char tmp[16];
    int n = 0;
    if (v == 0) { tmp[n++] = '0'; }
    else while (v && n < 15) { tmp[n++] = (char)('0' + (v % 10U)); v /= 10U; }
    while (n > 0) aappend(dst, cap, (char[]){ tmp[--n], 0 });
}

static void aappend_hex(char *dst, size_t cap, uint32_t v) {
    static const char kHex[] = "0123456789ABCDEF";
    char tmp[16];
    int n = 0;
    if (v == 0) { tmp[n++] = '0'; }
    else while (v && n < 15) { tmp[n++] = kHex[v & 0xFU]; v >>= 4; }
    while (n > 0) aappend(dst, cap, (char[]){ tmp[--n], 0 });
}

/* Stack probe emitted by the compiler for large frames.  ARM64 Windows passes
 * the frame size in x15 (in 16-byte units); the caller subtracts it from sp
 * after we return, so probe every page from the new stack bottom up to sp. */
__attribute__((naked)) void __chkstk(void) {
    __asm__ volatile(
        "lsl x16, x15, #4\n"
        "mov x9, sp\n"
        "sub x16, x9, x16\n"
        "mov x17, x16\n"
        "1:\n"
        "str xzr, [x17]\n"
        "add x17, x17, #4096\n"
        "cmp x17, x9\n"
        "b.lo 1b\n"
        "ret\n");
}

/* Freestanding CRT bits the compiler may emit. */
void *memcpy(void *dst, const void *src, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    unsigned char *d = (unsigned char *)dst;
    while (n--) *d++ = (unsigned char)c;
    return dst;
}

/* ---------------------------------------------------------------- logging */

static const wchar_t kLogPath[] = L"C:\\Users\\Public\\socrates_fod.log";

static void log_write(const char *s) {
    HANDLE h = CreateFileW(kLogPath, FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        (void)WriteFile(h, s, (DWORD)alen(s), &wr, NULL);
        CloseHandle(h);
    }
    OutputDebugStringA(s);
}

static void log_line(const char *msg) {
    SYSTEMTIME st;
    char line[640];
    line[0] = 0;
    GetLocalTime(&st);
    if (st.wHour < 10) aappend(line, sizeof(line), "0");
    aappend_u32(line, sizeof(line), st.wHour);
    aappend(line, sizeof(line), ":");
    if (st.wMinute < 10) aappend(line, sizeof(line), "0");
    aappend_u32(line, sizeof(line), st.wMinute);
    aappend(line, sizeof(line), ":");
    if (st.wSecond < 10) aappend(line, sizeof(line), "0");
    aappend_u32(line, sizeof(line), st.wSecond);
    aappend(line, sizeof(line), " [GoodixFod] ");
    aappend(line, sizeof(line), msg);
    aappend(line, sizeof(line), "\r\n");
    log_write(line);
}

static void log_kv(const char *prefix, uint32_t v) {
    char body[512];
    body[0] = 0;
    aappend(body, sizeof(body), prefix);
    aappend_u32(body, sizeof(body), v);
    log_line(body);
}

static void log_kv2(const char *prefix, uint32_t v1, uint32_t v2) {
    char body[512];
    body[0] = 0;
    aappend(body, sizeof(body), prefix);
    aappend_u32(body, sizeof(body), v1);
    aappend(body, sizeof(body), "/");
    aappend_u32(body, sizeof(body), v2);
    log_line(body);
}

static void log_error(const char *prefix, uint32_t err) {
    char body[512];
    body[0] = 0;
    aappend(body, sizeof(body), prefix);
    aappend(body, sizeof(body), " err=0x");
    aappend_hex(body, sizeof(body), err);
    log_line(body);
}

/* -------------------------------------------------------------- utilities */

static BOOL get_self_path(wchar_t *out, size_t cap) {
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)cap);
    if (n == 0 || n >= (DWORD)cap) return FALSE;
    out[cap - 1] = 0;
    return TRUE;
}

static int split_cmdline(const wchar_t *cmd, wchar_t tokens[][64], int max_tokens) {
    int argc = 0;
    const wchar_t *p = cmd;
    if (!p) return 0;
    while (*p && argc < max_tokens) {
        while (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n') p++;
        if (!*p) break;
        size_t n = 0;
        if (*p == L'"') {
            p++;
            while (*p && *p != L'"') {
                if (n + 1 < 63) tokens[argc][n++] = *p;
                p++;
            }
            if (*p == L'"') p++;
        } else {
            while (*p && *p != L' ' && *p != L'\t' && *p != L'\r' && *p != L'\n') {
                if (n + 1 < 63) tokens[argc][n++] = *p;
                p++;
            }
        }
        tokens[argc][n] = 0;
        argc++;
    }
    return argc;
}

static uint32_t parse_u32(const wchar_t *s) {
    uint32_t v = 0;
    if (!s) return 0;
    while (*s >= L'0' && *s <= L'9') { v = v * 10U + (uint32_t)(*s - L'0'); s++; }
    return v;
}

static BOOL enable_privilege(HANDLE hToken, const wchar_t *name) {
    LUID luid;
    TOKEN_PRIVILEGES tp;
    if (!LookupPrivilegeValueW(NULL, name, &luid)) return FALSE;
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Luid = luid;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    if (!AdjustTokenPrivileges(hToken, FALSE, &tp, 0, NULL, NULL)) return FALSE;
    return GetLastError() == ERROR_SUCCESS;
}

static void sanitize_desktop(const wchar_t *raw, wchar_t *out, size_t cap) {
    wchar_t name[80];
    size_t n = 0;
    const wchar_t *p = raw ? raw : L"";
    if (n + 8 < 80 && p[0] == L'W' && p[1] == L'i' && p[2] == L'n' && p[3] == L'S' &&
        p[4] == L't' && p[5] == L'a' && p[6] == L'0' && p[7] == L'\\') p += 8;
    while (*p && n + 1 < 79) {
        wchar_t c = *p;
        if (!((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') ||
              (c >= L'0' && c <= L'9') || c == L'_' || c == L'-' || c == L'.')) {
            name[0] = 0;
            n = 0;
            break;
        }
        name[n++] = c;
        p++;
    }
    name[n] = 0;
    if (n == 0 || (n == 1 && name[0] == L'.') ||
        (n == 2 && name[0] == L'.' && name[1] == L'.')) {
        wcopy(out, cap, L"WinSta0\\Default");
        return;
    }
    wcopy(out, cap, L"WinSta0\\");
    wappend(out, cap, name);
}

static BOOL query_active_desktop(wchar_t *out, size_t cap) {
    HDESK h = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    wchar_t raw[128];
    raw[0] = 0;
    BOOL ok = FALSE;
    if (h) {
        DWORD needed = 0;
        if (GetUserObjectInformationW(h, UOI_NAME, raw, sizeof(raw) - sizeof(wchar_t), &needed)) ok = TRUE;
        CloseDesktop(h);
    }
    sanitize_desktop(ok ? raw : L"", out, cap);
    return ok;
}

/* ------------------------------------------------------------ service mode */

static const wchar_t kServiceName[] = L"GoodixFodOverlay";

static SERVICE_STATUS_HANDLE g_svc_status_handle;
static SERVICE_STATUS g_svc_status;
static HANDLE g_svc_stop_event;

static void svc_report(DWORD state, DWORD exit_code, DWORD wait_hint) {
    static DWORD checkpoint = 1;
    if (!g_svc_status_handle) return;
    g_svc_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_svc_status.dwCurrentState = state;
    g_svc_status.dwWin32ExitCode = exit_code;
    g_svc_status.dwServiceSpecificExitCode = 0;
    g_svc_status.dwWaitHint = wait_hint;
    g_svc_status.dwControlsAccepted = (state == SERVICE_RUNNING)
        ? (SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN | SERVICE_ACCEPT_SESSIONCHANGE) : 0;
    if (state == SERVICE_RUNNING || state == SERVICE_STOPPED) {
        g_svc_status.dwCheckPoint = 0;
    } else {
        g_svc_status.dwCheckPoint = checkpoint++;
    }
    SetServiceStatus(g_svc_status_handle, &g_svc_status);
}

static DWORD WINAPI svc_ctrl_handler(DWORD control, DWORD event_type, LPVOID event_data, LPVOID context) {
    (void)event_type; (void)event_data; (void)context;
    switch (control) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        svc_report(SERVICE_STOP_PENDING, NO_ERROR, 4000);
        if (g_svc_stop_event) SetEvent(g_svc_stop_event);
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        SetServiceStatus(g_svc_status_handle, &g_svc_status);
        return NO_ERROR;
    case SERVICE_CONTROL_SESSIONCHANGE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

static BOOL launch_broker_in_session(const wchar_t *self_exe, DWORD session_id, HANDLE *out_proc) {
    HANDLE h_self_tok = NULL;
    HANDLE h_dup_tok = NULL;
    *out_proc = NULL;

    if (!OpenProcessToken(GetCurrentProcess(),
                          TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ADJUST_PRIVILEGES, &h_self_tok)) {
        log_error("service OpenProcessToken failed", GetLastError());
        return FALSE;
    }
    (void)enable_privilege(h_self_tok, L"SeTcbPrivilege");
    (void)enable_privilege(h_self_tok, L"SeAssignPrimaryTokenPrivilege");
    (void)enable_privilege(h_self_tok, L"SeIncreaseQuotaPrivilege");

    if (!DuplicateTokenEx(h_self_tok, MAXIMUM_ALLOWED, NULL, SecurityIdentification,
                          TokenPrimary, &h_dup_tok)) {
        log_error("service DuplicateTokenEx failed", GetLastError());
        CloseHandle(h_self_tok);
        return FALSE;
    }
    CloseHandle(h_self_tok);

    if (!SetTokenInformation(h_dup_tok, TokenSessionId, &session_id, sizeof(session_id))) {
        log_error("service SetTokenInformation(session) failed", GetLastError());
        CloseHandle(h_dup_tok);
        return FALSE;
    }
    {
        DWORD ui_access = 1;
        if (!SetTokenInformation(h_dup_tok, TokenUIAccess, &ui_access, sizeof(ui_access))) {
            log_error("service SetTokenInformation(UIAccess) failed", GetLastError());
        }
    }

    {
        wchar_t cmd[1024];
        STARTUPINFOW si;
        PROCESS_INFORMATION pi;
        cmd[0] = 0;
        wappend(cmd, 1024, L"\"");
        wappend(cmd, 1024, self_exe);
        wappend(cmd, 1024, L"\" --broker");
        memset(&si, 0, sizeof(si));
        si.cb = sizeof(si);
        si.lpDesktop = (LPWSTR)L"WinSta0\\Default";
        memset(&pi, 0, sizeof(pi));
        if (!CreateProcessAsUserW(h_dup_tok, self_exe, cmd, NULL, NULL, FALSE,
                                  CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
            log_error("service CreateProcessAsUser(--broker) failed", GetLastError());
            CloseHandle(h_dup_tok);
            return FALSE;
        }
        CloseHandle(pi.hThread);
        *out_proc = pi.hProcess;
    }
    CloseHandle(h_dup_tok);
    return TRUE;
}

static void WINAPI svc_main(DWORD argc, LPWSTR *argv) {
    (void)argc; (void)argv;
    wchar_t self_exe[1024];
    HANDLE h_broker = NULL;
    DWORD broker_session = 0xFFFFFFFFU;
    g_svc_status_handle = RegisterServiceCtrlHandlerExW(kServiceName, svc_ctrl_handler, NULL);
    if (!g_svc_status_handle) return;
    svc_report(SERVICE_START_PENDING, NO_ERROR, 3000);
    g_svc_stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_svc_stop_event) {
        svc_report(SERVICE_STOPPED, GetLastError(), 0);
        return;
    }
    if (!get_self_path(self_exe, 1024)) {
        CloseHandle(g_svc_stop_event);
        g_svc_stop_event = NULL;
        svc_report(SERVICE_STOPPED, ERROR_PATH_NOT_FOUND, 0);
        return;
    }
    svc_report(SERVICE_RUNNING, NO_ERROR, 0);
    log_line("service started");

    while (WaitForSingleObject(g_svc_stop_event, 0) != WAIT_OBJECT_0) {
        DWORD active = WTSGetActiveConsoleSessionId();
        if (active == 0 || active == 0xFFFFFFFFU) {
            if (h_broker) {
                TerminateProcess(h_broker, 0);
                CloseHandle(h_broker);
                h_broker = NULL;
                broker_session = 0xFFFFFFFFU;
            }
            WaitForSingleObject(g_svc_stop_event, 500);
            continue;
        }
        if (h_broker && active != broker_session) {
            TerminateProcess(h_broker, 0);
            CloseHandle(h_broker);
            h_broker = NULL;
            broker_session = 0xFFFFFFFFU;
        }
        if (h_broker && WaitForSingleObject(h_broker, 0) == WAIT_OBJECT_0) {
            CloseHandle(h_broker);
            h_broker = NULL;
            broker_session = 0xFFFFFFFFU;
        }
        if (!h_broker) {
            if (launch_broker_in_session(self_exe, active, &h_broker)) {
                broker_session = active;
                log_kv("service launched broker in session ", active);
            }
        }
        WaitForSingleObject(g_svc_stop_event, 500);
    }

    if (h_broker) {
        TerminateProcess(h_broker, 0);
        WaitForSingleObject(h_broker, 1000);
        CloseHandle(h_broker);
    }
    CloseHandle(g_svc_stop_event);
    g_svc_stop_event = NULL;
    svc_report(SERVICE_STOPPED, NO_ERROR, 0);
    log_line("service stopped");
}

/* ------------------------------------------------------------ broker mode */

static HANDLE open_fod_device(void) {
    return CreateFileW(GOODIX_FOD_CTRL_USER_PATH, GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
}

static BOOL spawn_ui(const wchar_t *self_exe, const wchar_t *desktop, HANDLE *out_proc) {
    wchar_t cmd[1024];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    cmd[0] = 0;
    wappend(cmd, 1024, L"\"");
    wappend(cmd, 1024, self_exe);
    wappend(cmd, 1024, L"\" --ui ");
    wappend_u32(cmd, 1024, (uint32_t)GetCurrentProcessId());
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.lpDesktop = (LPWSTR)desktop;
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessW(self_exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        log_error("broker CreateProcess(--ui) failed", GetLastError());
        return FALSE;
    }
    CloseHandle(pi.hThread);
    *out_proc = pi.hProcess;
    return TRUE;
}

static void stop_ui(HANDLE *ui_proc, BOOL terminate) {
    if (*ui_proc) {
        if (terminate) {
            TerminateProcess(*ui_proc, 0);
            WaitForSingleObject(*ui_proc, 500);
        }
        CloseHandle(*ui_proc);
        *ui_proc = NULL;
    }
}


/* ---------------------------------------- Adreno740 Hardware FOD LHBM / HBM */

#define TOPAZGPU_ESC_MAGIC           0x55504754u
#define TOPAZGPU_NR_VERSION          0x1000u
#define TOPAZGPU_NR_SOCRATES_FOD_HBM 0x10f0u
#define SOCRATES_FOD_HBM_OFF         0u
#define SOCRATES_FOD_HBM_LHBM_1000   1u
#define SOCRATES_FOD_HBM_GLOBAL_0FFF 2u

typedef uint32_t GF_D3DKMT_HANDLE;
typedef struct {
    GF_D3DKMT_HANDLE hAdapter;
    LUID AdapterLuid;
    uint32_t NumOfSources;
    int32_t bPresentMoveRegionsPreferred;
} GF_D3DKMT_ADAPTERINFO;
typedef struct {
    uint32_t NumAdapters;
    GF_D3DKMT_ADAPTERINFO *pAdapters;
} GF_D3DKMT_ENUMADAPTERS2;
typedef struct {
    GF_D3DKMT_HANDLE hAdapter;
    uint32_t Type;
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
} GF_D3DKMT_QUERYADAPTERINFO;
typedef struct {
    GF_D3DKMT_HANDLE hAdapter;
} GF_D3DKMT_CLOSEADAPTER;
typedef struct {
    GF_D3DKMT_HANDLE hAdapter;
    GF_D3DKMT_HANDLE hDevice;
    uint32_t Type;
    uint32_t Flags;
    void *pPrivateDriverData;
    uint32_t PrivateDriverDataSize;
    GF_D3DKMT_HANDLE hContext;
} GF_D3DKMT_ESCAPE;

typedef int32_t (WINAPI *PFN_GF_ENUMADAPTERS2)(GF_D3DKMT_ENUMADAPTERS2 *);
typedef int32_t (WINAPI *PFN_GF_QUERYADAPTERINFO)(const GF_D3DKMT_QUERYADAPTERINFO *);
typedef int32_t (WINAPI *PFN_GF_ESCAPE)(const GF_D3DKMT_ESCAPE *);
typedef int32_t (WINAPI *PFN_GF_CLOSEADAPTER)(const GF_D3DKMT_CLOSEADAPTER *);

typedef struct {
    int32_t major, minor, patch;
    char name[16];
} GF_TOPAZ_VERSION;

typedef struct {
    uint32_t mode;
    uint32_t timeout_ms;
    uint32_t applied;
    uint32_t ok_packets;
} GF_TOPAZ_FOD_HBM;

typedef struct {
    uint32_t magic;
    uint32_t nr;
    uint32_t size;
    int32_t  ret;
    uint8_t  data[1024];
} GF_TOPAZ_ESCAPE;

static PFN_GF_ENUMADAPTERS2    g_pEnumAdapters2 = NULL;
static PFN_GF_QUERYADAPTERINFO g_pQueryAdapterInfo = NULL;
static PFN_GF_ESCAPE           g_pEscape = NULL;
static PFN_GF_CLOSEADAPTER     g_pCloseAdapter = NULL;
static GF_D3DKMT_HANDLE        g_adreno_adapter = 0;
static BOOL                    g_adreno_probed = FALSE;
static BOOL                    g_adreno_hbm_supported = FALSE;
static BOOL                    g_adreno_hbm_active = FALSE;
static uint32_t                g_hbm_pref_mode = SOCRATES_FOD_HBM_LHBM_1000;

static uint32_t query_hbm_pref_mode(void) {
    HKEY hk = NULL;
    DWORD val = SOCRATES_FOD_HBM_LHBM_1000, ty = 0, cb = sizeof(val);
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SYSTEM\\CurrentControlSet\\Services\\GoodixFodOverlay\\Parameters",
                      0, KEY_READ, &hk) == ERROR_SUCCESS) {
        if (RegQueryValueExW(hk, L"HbmMode", NULL, &ty, (BYTE *)&val, &cb) == ERROR_SUCCESS &&
            ty == REG_DWORD && val <= SOCRATES_FOD_HBM_GLOBAL_0FFF) {
            RegCloseKey(hk);
            return (uint32_t)val;
        }
        RegCloseKey(hk);
    }
    return SOCRATES_FOD_HBM_LHBM_1000;
}

static void adreno_hbm_init(void) {
    HMODULE gdi;
    GF_D3DKMT_ADAPTERINFO infos[16];
    GF_D3DKMT_ENUMADAPTERS2 ea;
    uint32_t i;
    if (g_adreno_probed) return;
    g_adreno_probed = TRUE;
    g_hbm_pref_mode = query_hbm_pref_mode();
    if (g_hbm_pref_mode == SOCRATES_FOD_HBM_OFF) {
        log_line("Adreno FOD HBM disabled by registry HbmMode=0; using LCD fallback");
        return;
    }
    gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi) gdi = LoadLibraryW(L"gdi32.dll");
    if (!gdi) return;
    g_pEnumAdapters2 = (PFN_GF_ENUMADAPTERS2)(void *)GetProcAddress(gdi, "D3DKMTEnumAdapters2");
    g_pQueryAdapterInfo = (PFN_GF_QUERYADAPTERINFO)(void *)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
    g_pEscape = (PFN_GF_ESCAPE)(void *)GetProcAddress(gdi, "D3DKMTEscape");
    g_pCloseAdapter = (PFN_GF_CLOSEADAPTER)(void *)GetProcAddress(gdi, "D3DKMTCloseAdapter");
    if (!g_pEnumAdapters2 || !g_pQueryAdapterInfo || !g_pEscape || !g_pCloseAdapter) return;

    memset(infos, 0, sizeof(infos));
    ea.NumAdapters = 16;
    ea.pAdapters = infos;
    if (g_pEnumAdapters2(&ea) < 0 || ea.NumAdapters == 0) return;
    for (i = 0; i < ea.NumAdapters; i++) {
        uint32_t atype = 0;
        GF_D3DKMT_QUERYADAPTERINFO qi;
        GF_TOPAZ_ESCAPE esc;
        GF_D3DKMT_ESCAPE de;
        qi.hAdapter = infos[i].hAdapter;
        qi.Type = 15u; /* KMTQAITYPE_ADAPTERTYPE */
        qi.pPrivateDriverData = &atype;
        qi.PrivateDriverDataSize = sizeof(atype);
        if (g_pQueryAdapterInfo(&qi) >= 0 && (atype & 1u) != 0u) {
            memset(&esc, 0, sizeof(esc));
            esc.magic = TOPAZGPU_ESC_MAGIC;
            esc.nr = TOPAZGPU_NR_VERSION;
            esc.size = sizeof(GF_TOPAZ_VERSION);
            memset(&de, 0, sizeof(de));
            de.hAdapter = infos[i].hAdapter;
            de.pPrivateDriverData = &esc;
            de.PrivateDriverDataSize = sizeof(esc);
            if (g_pEscape(&de) >= 0 && esc.ret == 0) {
                GF_TOPAZ_VERSION *v = (GF_TOPAZ_VERSION *)esc.data;
                if (v->name[0] == 'm' && v->name[1] == 's' && v->name[2] == 'm' && !g_adreno_adapter) {
                    /* Probe 0x10F0 with mode=0 (no-op OFF) to check KMD support */
                    GF_TOPAZ_FOD_HBM *fh;
                    memset(&esc, 0, sizeof(esc));
                    esc.magic = TOPAZGPU_ESC_MAGIC;
                    esc.nr = TOPAZGPU_NR_SOCRATES_FOD_HBM;
                    esc.size = sizeof(GF_TOPAZ_FOD_HBM);
                    fh = (GF_TOPAZ_FOD_HBM *)esc.data;
                    fh->mode = SOCRATES_FOD_HBM_OFF;
                    if (g_pEscape(&de) >= 0 && esc.ret == 0) {
                        g_adreno_adapter = infos[i].hAdapter;
                        g_adreno_hbm_supported = TRUE;
                        log_kv2("Adreno FOD HBM ready: pref/okPkts=", g_hbm_pref_mode, fh->ok_packets);
                        continue;
                    }
                }
            }
        }
        {
            GF_D3DKMT_CLOSEADAPTER ca;
            ca.hAdapter = infos[i].hAdapter;
            g_pCloseAdapter(&ca);
        }
    }
    if (!g_adreno_hbm_supported) {
        log_line("Adreno FOD HBM escape not available; falling back to \\\\.\\LCD boost");
    }
}

static void adreno_hbm_reset_adapter(void) {
    if (g_adreno_adapter && g_pCloseAdapter) {
        GF_D3DKMT_CLOSEADAPTER ca;
        ca.hAdapter = g_adreno_adapter;
        g_pCloseAdapter(&ca);
    }
    g_adreno_adapter = 0;
    g_adreno_probed = FALSE;
    g_adreno_hbm_supported = FALSE;
}

static BOOL adreno_hbm_set(uint32_t mode, uint32_t timeout_ms) {
    for (int attempt = 0; attempt < 2; attempt++) {
        GF_TOPAZ_ESCAPE esc;
        GF_D3DKMT_ESCAPE de;
        GF_TOPAZ_FOD_HBM *fh;
        int32_t nt;
        adreno_hbm_init();
        if (!g_adreno_hbm_supported || !g_adreno_adapter || !g_pEscape) return FALSE;
        if (mode == SOCRATES_FOD_HBM_OFF && !g_adreno_hbm_active) return TRUE;
        memset(&esc, 0, sizeof(esc));
        esc.magic = TOPAZGPU_ESC_MAGIC;
        esc.nr = TOPAZGPU_NR_SOCRATES_FOD_HBM;
        esc.size = sizeof(GF_TOPAZ_FOD_HBM);
        fh = (GF_TOPAZ_FOD_HBM *)esc.data;
        fh->mode = mode;
        fh->timeout_ms = timeout_ms;
        memset(&de, 0, sizeof(de));
        de.hAdapter = g_adreno_adapter;
        de.pPrivateDriverData = &esc;
        de.PrivateDriverDataSize = sizeof(esc);
        nt = g_pEscape(&de);
        if (nt >= 0 && esc.ret == 0) {
            g_adreno_hbm_active = (fh->applied != 0u);
            return TRUE;
        }
        if (nt < 0 && attempt == 0) {
            adreno_hbm_reset_adapter();
            continue;
        }
        return FALSE;
    }
    return FALSE;
}

/* ----------------------------------------------------- LCD brightness boost */

static BOOL g_bright_boosted = FALSE;
static BOOL g_bright_fail_logged = FALSE;
static uint64_t g_bright_retry_at = 0;
static DISPLAY_BRIGHTNESS g_bright_saved;

/* Failures are retried at most every 2 s and logged once, otherwise a
 * platform without \\.\LCD would flood socrates_fod.log every 80 ms. */
static void brightness_fail(const char *what) {
    DWORD err = GetLastError();
    g_bright_retry_at = GetTickCount64() + 2000ULL;
    if (!g_bright_fail_logged) {
        log_error(what, err);
        g_bright_fail_logged = TRUE;
    }
}

static void brightness_boost(void) {
    HANDLE h;
    DWORD bytes = 0;
    DISPLAY_BRIGHTNESS cur, setv;
    adreno_hbm_init();
    if (g_adreno_hbm_supported) return; /* Hardware LHBM/HBM activates only on finger-down */
    if (g_bright_boosted) return;
    if (GetTickCount64() < g_bright_retry_at) return;
    h = CreateFileW(L"\\\\.\\LCD", GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        brightness_fail("brightness: open \\\\.\\LCD failed");
        return;
    }
    memset(&cur, 0, sizeof(cur));
    if (!DeviceIoControl(h, IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS, NULL, 0,
                         &cur, sizeof(cur), &bytes, NULL) || bytes < sizeof(cur)) {
        brightness_fail("brightness: query failed");
        CloseHandle(h);
        return;
    }
    g_bright_saved = cur;
    memset(&setv, 0, sizeof(setv));
    setv.ucDisplayPolicy = DISPLAYPOLICY_BOTH;
    setv.ucACBrightness = 100;
    setv.ucDCBrightness = 100;
    if (!DeviceIoControl(h, IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS, &setv, sizeof(setv),
                         NULL, 0, &bytes, NULL)) {
        brightness_fail("brightness: set 100 failed");
        CloseHandle(h);
        return;
    }
    g_bright_boosted = TRUE;
    log_kv2("brightness boosted: saved AC/DC=", cur.ucACBrightness, cur.ucDCBrightness);
    CloseHandle(h);
}

static void brightness_restore(void) {
    HANDLE h;
    DWORD bytes = 0;
    DISPLAY_BRIGHTNESS setv;
    (void)adreno_hbm_set(SOCRATES_FOD_HBM_OFF, 0u);
    if (!g_bright_boosted) return;
    g_bright_boosted = FALSE;
    h = CreateFileW(L"\\\\.\\LCD", GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    setv = g_bright_saved;
    setv.ucDisplayPolicy = DISPLAYPOLICY_BOTH;
    (void)DeviceIoControl(h, IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS, &setv, sizeof(setv),
                          NULL, 0, &bytes, NULL);
    log_kv2("brightness restored AC/DC=", setv.ucACBrightness, setv.ucDCBrightness);
    CloseHandle(h);
}

static void run_broker(void) {
    wchar_t self_exe[1024];
    HANDLE h_dev = INVALID_HANDLE_VALUE;
    HANDLE h_ui = NULL;
    wchar_t ui_desktop[64];
    uint64_t disarm_deadline = 0;
    uint64_t last_desktop_check = 0;
    uint64_t next_spawn_retry = 0;
    ui_desktop[0] = 0;

    if (!get_self_path(self_exe, 1024)) return;
    log_line("GoodixFod broker started (finger-down white + trigger + brightness boost)");

    for (;;) {
        if (h_dev == INVALID_HANDLE_VALUE) {
            h_dev = open_fod_device();
            if (h_dev == INVALID_HANDLE_VALUE) {
                stop_ui(&h_ui, TRUE);
                brightness_restore();
                Sleep(500);
                continue;
            }
        }
        {
            GOODIX_FOD_STATE st;
            DWORD bytes = 0;
            memset(&st, 0, sizeof(st));
            if (!DeviceIoControl(h_dev, IOCTL_GOODIX_FOD_GET_STATE, NULL, 0,
                                 &st, sizeof(st), &bytes, NULL) || bytes < sizeof(st)) {
                log_error("broker GET_STATE failed", GetLastError());
                CloseHandle(h_dev);
                h_dev = INVALID_HANDLE_VALUE;
                stop_ui(&h_ui, TRUE);
                brightness_restore();
                Sleep(500);
                continue;
            }
            if (st.armed != 0) {
                uint64_t now = GetTickCount64();
                disarm_deadline = 0;
                brightness_boost();
                if (h_ui && WaitForSingleObject(h_ui, 0) == WAIT_OBJECT_0) {
                    CloseHandle(h_ui);
                    h_ui = NULL;
                }
                if (!h_ui || now - last_desktop_check >= 200ULL) {
                    wchar_t active[64];
                    (void)query_active_desktop(active, 64);
                    last_desktop_check = now;
                    if (!h_ui || !weq(active, ui_desktop)) {
                        stop_ui(&h_ui, TRUE);
                        if (now >= next_spawn_retry) {
                            if (spawn_ui(self_exe, active, &h_ui)) {
                                wcopy(ui_desktop, 64, active);
                                log_kv("broker spawned UI (armed)=", st.armed);
                            } else {
                                next_spawn_retry = now + 1000ULL;
                            }
                        }
                    }
                }
            } else {
                if (h_ui) {
                    uint64_t now = GetTickCount64();
                    if (disarm_deadline == 0) disarm_deadline = now + 500ULL;
                    if (WaitForSingleObject(h_ui, 0) == WAIT_OBJECT_0) {
                        CloseHandle(h_ui);
                        h_ui = NULL;
                        disarm_deadline = 0;
                        brightness_restore();
                    } else if (now >= disarm_deadline) {
                        stop_ui(&h_ui, TRUE);
                        disarm_deadline = 0;
                        brightness_restore();
                        log_line("broker stopped UI (disarmed)");
                    }
                } else {
                    disarm_deadline = 0;
                    brightness_restore();
                }
            }
        }
        Sleep(80);
    }
}

/* --------------------------------------------------------------- UI mode */

static const wchar_t kUiClass[] = L"GoodixFodOverlayWindowClass";
static const wchar_t kUiTitle[] = L"Goodix FOD illumination";

static const uint32_t kPanelNativeW = 1440U;
static const uint32_t kPanelNativeH = 3200U;
static const uint32_t kFodNativeX = 720U;   /* FOD area [596,2758]+[248,248] -> centre */
static const uint32_t kFodNativeY = 2882U;
static const uint32_t kFodBaseIdleR = 140U;
static const uint32_t kFodBaseIllumR = 180U;
static const uint32_t kFodBaseHitR = 200U;
static const uint32_t kFodBaseWin = 460U;

typedef struct {
    int centerX, centerY;
    int winX, winY, winSize;
    int idleR, illumR, hitR;
} FodPlacement;

typedef struct {
    HDC hdc;
    HBITMAP bmp;
    HGDIOBJ old_bmp;
    uint32_t *pixels;
    int size;
} DibSurface;

typedef struct {
    HWND hwnd;
    HANDLE h_dev;
    HANDLE h_parent;
    FodPlacement placement;
    DibSurface surface;
    GOODIX_FOD_STATE state;
    BOOL have_state;
    BOOL visible;
    BOOL finger_down;
    BOOL trigger_sent;
    BOOL pointer_active;
    UINT32 pointer_id;
    uint64_t finger_down_tick;
    uint64_t last_poll;
    uint64_t last_topmost;
    uint32_t poll_failures;
    uint32_t last_state_seq;
    uint32_t last_armed;
    uint32_t last_feedback;
} UiCtx;

static int round_even_min(int v, int minv) {
    if (v < minv) v = minv;
    if (v & 1) v++;
    return v;
}

static FodPlacement compute_placement(DWORD pelsW, DWORD pelsH, DWORD orientation) {
    FodPlacement p;
    uint32_t minDim;
    int scalePct;
    int cx, cy;
    uint32_t cx_num = kPanelNativeW / 2U;
    uint32_t cy_num = kFodNativeY;
    uint32_t x_num = kPanelNativeW, y_num = kPanelNativeH;
    if (pelsW == 0 || pelsH == 0) { pelsW = kPanelNativeW; pelsH = kPanelNativeH; orientation = DMDO_DEFAULT; }
    switch (orientation) {
    case DMDO_90:
        cx_num = kPanelNativeH - kFodNativeY; cy_num = kPanelNativeW / 2U;
        x_num = kPanelNativeH; y_num = kPanelNativeW;
        break;
    case DMDO_180:
        cx_num = kPanelNativeW / 2U; cy_num = kPanelNativeH - kFodNativeY;
        break;
    case DMDO_270:
        cx_num = kFodNativeY; cy_num = (kPanelNativeW / 2U);
        x_num = kPanelNativeH; y_num = kPanelNativeW;
        break;
    default:
        break;
    }
    cx = (int)((uint64_t)cx_num * pelsW / x_num);
    cy = (int)((uint64_t)cy_num * pelsH / y_num);
    minDim = (pelsW < pelsH) ? (DWORD)pelsW : (DWORD)pelsH;
    scalePct = (int)((uint64_t)minDim * 100ULL / kPanelNativeW);
    if (scalePct < 25) scalePct = 25;
    if (scalePct > 300) scalePct = 300;
    adreno_hbm_init();
    {
        uint32_t idleBase  = (g_adreno_hbm_supported && g_hbm_pref_mode == SOCRATES_FOD_HBM_LHBM_1000) ? 110U : kFodBaseIdleR;
        uint32_t illumBase = (g_adreno_hbm_supported && g_hbm_pref_mode == SOCRATES_FOD_HBM_LHBM_1000) ? 124U : kFodBaseIllumR;
        p.idleR = (int)((idleBase * (uint32_t)scalePct + 50U) / 100U);
        p.illumR = (int)((illumBase * (uint32_t)scalePct + 50U) / 100U);
    }
    p.hitR = (int)((kFodBaseHitR * (uint32_t)scalePct + 50U) / 100U);
    p.winSize = round_even_min((int)((kFodBaseWin * (uint32_t)scalePct + 50U) / 100U), 96);
    p.centerX = cx;
    p.centerY = cy;
    p.winX = cx - p.winSize / 2;
    p.winY = cy - p.winSize / 2;
    return p;
}

static FodPlacement query_placement(void) {
    DEVMODEW dm;
    memset(&dm, 0, sizeof(dm));
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &dm)) {
        return compute_placement(dm.dmPelsWidth, dm.dmPelsHeight, dm.dmDisplayOrientation);
    }
    return compute_placement(0, 0, DMDO_DEFAULT);
}

static BOOL dib_ensure(DibSurface *d, int size) {
    BITMAPINFO bmi;
    void *bits = NULL;
    if (size <= 0) return FALSE;
    if (d->hdc && d->bmp && d->pixels && d->size == size) return TRUE;
    if (d->hdc) {
        if (d->old_bmp) SelectObject(d->hdc, d->old_bmp);
        if (d->bmp) DeleteObject(d->bmp);
        DeleteDC(d->hdc);
        memset(d, 0, sizeof(*d));
    }
    d->hdc = CreateCompatibleDC(NULL);
    if (!d->hdc) return FALSE;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = size;
    bmi.bmiHeader.biHeight = -size;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    d->bmp = CreateDIBSection(d->hdc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!d->bmp || !bits) {
        DeleteDC(d->hdc);
        memset(d, 0, sizeof(*d));
        return FALSE;
    }
    d->old_bmp = SelectObject(d->hdc, d->bmp);
    d->pixels = (uint32_t *)bits;
    d->size = size;
    return TRUE;
}

static void render_ui(UiCtx *ctx) {
    int w, cx2, cy2;
    int r_illum2, r_badge2, r_inner2;
    uint32_t *px;
    int x, y;
    HDC screen_dc;
    POINT dst, src;
    SIZE sz;
    BLENDFUNCTION bf;

    if (!ctx->visible) return;
    w = ctx->placement.winSize;
    if (!dib_ensure(&ctx->surface, w)) return;
    px = ctx->surface.pixels;
    memset(px, 0, (size_t)w * (size_t)w * 4U);

    cx2 = w;         /* twice the centre (w/2) */
    cy2 = w;
    r_illum2 = ctx->placement.illumR * 2;
    r_badge2 = ctx->placement.idleR * 2;
    r_inner2 = (ctx->placement.idleR * 62 / 100) * 2;

    for (y = 0; y < w; y++) {
        int64_t dy2 = (int64_t)(2 * y + 1 - cy2);
        uint32_t *row = px + (size_t)y * (size_t)w;
        for (x = 0; x < w; x++) {
            int64_t dx2 = (int64_t)(2 * x + 1 - cx2);
            int64_t d2 = dx2 * dx2 + dy2 * dy2;
            if (ctx->finger_down) {
                if (d2 <= (int64_t)r_illum2 * r_illum2) row[x] = 0xFFFFFFFFU;
            } else {
                if (d2 <= (int64_t)r_badge2 * r_badge2) {
                    int64_t inner = (int64_t)(r_badge2 - 8) * (r_badge2 - 8);
                    int64_t ring = (int64_t)(r_badge2 - 2) * (r_badge2 - 2);
                    if (d2 >= inner && d2 <= ring) {
                        row[x] = 0xFFFFFFFFU;             /* white ring, alpha 255 */
                    } else if (d2 <= (int64_t)r_inner2 * r_inner2 &&
                               d2 >= (int64_t)(r_inner2 - 10) * (r_inner2 - 10)) {
                        row[x] = 0xFFFFFFFFU;             /* inner target ring */
                    } else {
                        row[x] = 0xCC0A0C0EU;             /* premultiplied dark glass */
                    }
                }
            }
        }
    }

    screen_dc = GetDC(NULL);
    if (!screen_dc) return;
    dst.x = ctx->placement.winX;
    dst.y = ctx->placement.winY;
    src.x = 0;
    src.y = 0;
    sz.cx = w;
    sz.cy = w;
    memset(&bf, 0, sizeof(bf));
    bf.BlendOp = AC_SRC_OVER;
    bf.SourceConstantAlpha = 255;
    bf.AlphaFormat = AC_SRC_ALPHA;
    (void)UpdateLayeredWindow(ctx->hwnd, screen_dc, &dst, &sz, ctx->surface.hdc, &src, 0, &bf, ULW_ALPHA);
    ReleaseDC(NULL, screen_dc);
}

static void show_ui(UiCtx *ctx, BOOL show) {
    if (!ctx || !ctx->hwnd) return;
    if (show == ctx->visible) return;
    if (show) {
        ctx->visible = TRUE;
        SetWindowPos(ctx->hwnd, HWND_TOPMOST, ctx->placement.winX, ctx->placement.winY,
                     ctx->placement.winSize, ctx->placement.winSize,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        ShowWindow(ctx->hwnd, SW_SHOWNOACTIVATE);
        render_ui(ctx);
        log_line("UI shown");
    } else {
        ctx->visible = FALSE;
        ctx->finger_down = FALSE;
        ctx->trigger_sent = FALSE;
        ctx->pointer_active = FALSE;
        ctx->pointer_id = 0;
        (void)adreno_hbm_set(SOCRATES_FOD_HBM_OFF, 0u);
        ShowWindow(ctx->hwnd, SW_HIDE);
        log_line("UI hidden");
    }
}

static void disable_touch_feedback(HWND hwnd) {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    typedef BOOL (WINAPI *PfnSetWindowFeedbackSetting)(HWND, FEEDBACK_TYPE, DWORD, UINT32, const VOID *);
    PfnSetWindowFeedbackSetting fn = NULL;
    BOOL disable = FALSE;
    static const FEEDBACK_TYPE ids[] = {
        FEEDBACK_TOUCH_CONTACTVISUALIZATION, FEEDBACK_PEN_BARRELVISUALIZATION,
        FEEDBACK_PEN_TAP, FEEDBACK_PEN_DOUBLETAP, FEEDBACK_PEN_PRESSANDHOLD,
        FEEDBACK_PEN_RIGHTTAP, FEEDBACK_TOUCH_TAP, FEEDBACK_TOUCH_DOUBLETAP,
        FEEDBACK_TOUCH_PRESSANDHOLD, FEEDBACK_TOUCH_RIGHTTAP, FEEDBACK_GESTURE_PRESSANDTAP
    };
    size_t i;
    if (!u32) return;
    fn = (PfnSetWindowFeedbackSetting)(void *)GetProcAddress(u32, "SetWindowFeedbackSetting");
    if (!fn) return;
    for (i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        (void)fn(hwnd, ids[i], 0, (UINT32)sizeof(disable), &disable);
    }
}

static BOOL hit_test_ui(const UiCtx *ctx, int local_x, int local_y) {
    int half = ctx->placement.winSize / 2;
    int64_t dx = (int64_t)local_x - half;
    int64_t dy = (int64_t)local_y - half;
    int64_t r = ctx->placement.hitR;
    return (dx * dx + dy * dy) <= (r * r);
}

static void fod_cancel_trigger(UiCtx *ctx) {
    DWORD bytes = 0;
    if (ctx->h_dev == INVALID_HANDLE_VALUE) return;
    if (!DeviceIoControl(ctx->h_dev, IOCTL_GOODIX_FOD_CANCEL, NULL, 0, NULL, 0, &bytes, NULL)) {
        /* not fatal: the worker may already have consumed the trigger */
        log_error("UI cancel trigger failed", GetLastError());
    }
}

static void finger_down_ui(UiCtx *ctx) {
    if (!ctx->visible || !ctx->have_state || ctx->state.armed == 0) return;
    if (!ctx->finger_down) {
        ctx->finger_down = TRUE;
        ctx->trigger_sent = FALSE;
        ctx->finger_down_tick = GetTickCount64();
        render_ui(ctx);
        if (g_adreno_hbm_supported) {
            BOOL hok = adreno_hbm_set(g_hbm_pref_mode, 4000u);
            log_kv2("UI finger down -> Adreno FOD HBM mode/ok=", g_hbm_pref_mode, hok ? 1u : 0u);
        } else {
            log_line("UI finger down -> white illumination");
        }
    }
}

static void finger_up_ui(UiCtx *ctx) {
    if (ctx->finger_down) {
        ctx->finger_down = FALSE;
        if (ctx->trigger_sent) {
            fod_cancel_trigger(ctx);
            ctx->trigger_sent = FALSE;
        }
        (void)adreno_hbm_set(SOCRATES_FOD_HBM_OFF, 0u);
        render_ui(ctx);
        log_line("UI finger up");
    }
}

static void poll_ui_state(UiCtx *ctx) {
    GOODIX_FOD_STATE st;
    DWORD bytes = 0;
    if (ctx->h_dev == INVALID_HANDLE_VALUE) {
        ctx->h_dev = open_fod_device();
        if (ctx->h_dev == INVALID_HANDLE_VALUE) {
            ctx->poll_failures++;
            if (ctx->poll_failures > 60 && ctx->h_parent) PostQuitMessage(0);
            return;
        }
    }
    memset(&st, 0, sizeof(st));
    if (!DeviceIoControl(ctx->h_dev, IOCTL_GOODIX_FOD_GET_STATE, NULL, 0,
                         &st, sizeof(st), &bytes, NULL) || bytes < sizeof(st)) {
        CloseHandle(ctx->h_dev);
        ctx->h_dev = INVALID_HANDLE_VALUE;
        ctx->poll_failures++;
        return;
    }
    ctx->poll_failures = 0;
    ctx->have_state = TRUE;
    if (st.armed != ctx->last_armed) {
        log_kv2("UI state armed/purpose=", st.armed, st.purpose);
        ctx->last_armed = st.armed;
    }
    if (st.feedback != ctx->last_feedback) ctx->last_feedback = st.feedback;
    if (st.seq != ctx->last_state_seq) ctx->last_state_seq = st.seq;
    ctx->state = st;
    if (st.armed != 0) {
        if (!ctx->visible) show_ui(ctx, TRUE);
    } else {
        if (ctx->visible) show_ui(ctx, FALSE);
    }
}

static LRESULT CALLBACK ui_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    UiCtx *ctx;
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    ctx = (UiCtx *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        ValidateRect(hwnd, NULL);
        return 0;
    case WM_DISPLAYCHANGE:
        if (ctx) {
            ctx->placement = query_placement();
            if (ctx->visible) {
                SetWindowPos(hwnd, HWND_TOPMOST, ctx->placement.winX, ctx->placement.winY,
                             ctx->placement.winSize, ctx->placement.winSize,
                             SWP_NOACTIVATE | SWP_SHOWWINDOW);
                render_ui(ctx);
            }
        }
        return 0;
    case WM_TIMER:
        if (ctx && wp == 1) {
            uint64_t now = GetTickCount64();
            ctx->last_poll = now;
            if (ctx->h_parent && WaitForSingleObject(ctx->h_parent, 0) == WAIT_OBJECT_0) {
                PostQuitMessage(0);
                return 0;
            }
            poll_ui_state(ctx);
            /* a4: Android-like FOD: the white disc is lit immediately on finger-down;
             * after 60 ms of settle (so the panel is bright for the capture) tell the
             * driver "finger is down, capture now".  Must use the seq of the ARMED
             * state just polled: the driver rejects stale triggers. */
            if (ctx->visible && ctx->finger_down && !ctx->trigger_sent &&
                ctx->have_state && ctx->state.armed != 0 &&
                ctx->state.feedback == GOODIX_FOD_FB_ARMED &&
                now - ctx->finger_down_tick >= 70ULL) {
                GOODIX_FOD_TRIGGER_IN tin;
                DWORD tbytes = 0;
                BOOL tok;
                memset(&tin, 0, sizeof(tin));
                tin.seq = ctx->state.seq;
                tok = (ctx->h_dev != INVALID_HANDLE_VALUE) &&
                      DeviceIoControl(ctx->h_dev, IOCTL_GOODIX_FOD_TRIGGER,
                                      &tin, sizeof(tin), NULL, 0, &tbytes, NULL);
                ctx->trigger_sent = TRUE;
                if (tok)
                    log_kv2("UI trigger sent seq/state=", tin.seq, ctx->state.feedback);
                else
                    log_kv2("UI trigger failed err/seq=", GetLastError(), tin.seq);
            }
            if (ctx->visible && now - ctx->last_topmost >= 400ULL) {
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                ctx->last_topmost = now;
            }
        }
        return 0;
    case WM_POINTERDOWN:
        if (ctx) {
            UINT32 pid = GET_POINTERID_WPARAM(wp);
            POINT pt;
            pt.x = (short)LOWORD(lp);
            pt.y = (short)HIWORD(lp);
            ScreenToClient(hwnd, &pt);
            if (!ctx->pointer_active && hit_test_ui(ctx, pt.x, pt.y)) {
                ctx->pointer_active = TRUE;
                ctx->pointer_id = pid;
                finger_down_ui(ctx);
            }
        }
        return 0;
    case WM_POINTERUPDATE:
        return 0;
    case WM_POINTERUP:
    case WM_POINTERCAPTURECHANGED:
        if (ctx && ctx->pointer_active) {
            UINT32 pid = GET_POINTERID_WPARAM(wp);
            if (msg == WM_POINTERCAPTURECHANGED || pid == ctx->pointer_id) {
                ctx->pointer_active = FALSE;
                ctx->pointer_id = 0;
                finger_up_ui(ctx);
            }
        }
        return 0;
    case WM_LBUTTONDOWN:
        if (ctx && !ctx->pointer_active) {
            int x = (short)LOWORD(lp);
            int y = (short)HIWORD(lp);
            if (hit_test_ui(ctx, x, y)) {
                SetCapture(hwnd);
                finger_down_ui(ctx);
            }
        }
        return 0;
    case WM_LBUTTONUP:
        if (ctx && !ctx->pointer_active) {
            if (GetCapture() == hwnd) ReleaseCapture();
            finger_up_ui(ctx);
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (ctx && !ctx->pointer_active) finger_up_ui(ctx);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static void enable_dpi_awareness(void) {
    HMODULE u32 = GetModuleHandleW(L"user32.dll");
    if (u32) {
        typedef BOOL (WINAPI *PfnSetContext)(DPI_AWARENESS_CONTEXT);
        typedef BOOL (WINAPI *PfnSetDpiAware)(void);
        PfnSetContext f1 = (PfnSetContext)(void *)GetProcAddress(u32, "SetProcessDpiAwarenessContext");
        if (f1) {
            if (f1(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) return;
        }
        {
            PfnSetDpiAware f2 = (PfnSetDpiAware)(void *)GetProcAddress(u32, "SetProcessDPIAware");
            if (f2) (void)f2();
        }
    }
}

static int run_ui(uint32_t parent_pid) {
    UiCtx ctx;
    WNDCLASSEXW wc;
    HWND hwnd;
    HMODULE hinst;
    MSG msg;

    memset(&ctx, 0, sizeof(ctx));
    ctx.h_dev = INVALID_HANDLE_VALUE;
    ctx.last_armed = 0xFFFFFFFFU;
    ctx.last_feedback = 0xFFFFFFFFU;
    ctx.last_state_seq = 0xFFFFFFFFU;
    if (parent_pid) {
        ctx.h_parent = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
        if (!ctx.h_parent) return 1;
    }
    enable_dpi_awareness();
    ctx.placement = query_placement();

    hinst = GetModuleHandleW(NULL);
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = 0;
    wc.lpfnWndProc = ui_wndproc;
    wc.hInstance = hinst;
    wc.lpszClassName = kUiClass;
    if (!RegisterClassExW(&wc)) {
        log_error("UI RegisterClassExW failed", GetLastError());
        if (ctx.h_parent) CloseHandle(ctx.h_parent);
        return 1;
    }
    hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                           kUiClass, kUiTitle, WS_POPUP,
                           ctx.placement.winX, ctx.placement.winY,
                           ctx.placement.winSize, ctx.placement.winSize,
                           NULL, NULL, hinst, &ctx);
    if (!hwnd) {
        log_error("UI CreateWindowExW failed", GetLastError());
        if (ctx.h_parent) CloseHandle(ctx.h_parent);
        return 1;
    }
    ctx.hwnd = hwnd;
    disable_touch_feedback(hwnd);
    log_kv2("GoodixFod UI started placement win/center=", (uint32_t)ctx.placement.winSize,
            (uint32_t)((ctx.placement.centerX << 16) | (ctx.placement.centerY & 0xFFFF)));
    SetTimer(hwnd, 1, 60, NULL);
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (ctx.h_dev != INVALID_HANDLE_VALUE) CloseHandle(ctx.h_dev);
    if (ctx.h_parent) CloseHandle(ctx.h_parent);
    if (ctx.surface.hdc) {
        if (ctx.surface.old_bmp) SelectObject(ctx.surface.hdc, ctx.surface.old_bmp);
        if (ctx.surface.bmp) DeleteObject(ctx.surface.bmp);
        DeleteDC(ctx.surface.hdc);
    }
    log_line("UI exited");
    return 0;
}

/* -------------------------------------------------------------- entry point */

void GoodixFodEntry(void) {
    wchar_t cmd[1024];
    wchar_t tokens[8][64];
    int argc;
    const wchar_t *mode = NULL;

    cmd[0] = 0;
    wcopy(cmd, 1024, GetCommandLineW());
    argc = split_cmdline(cmd, tokens, 8);
    if (argc >= 2) mode = tokens[1];

    if (mode && weq(mode, L"--service")) {
        SERVICE_TABLE_ENTRYW table[2];
        table[0].lpServiceName = (LPWSTR)kServiceName;
        table[0].lpServiceProc = svc_main;
        table[1].lpServiceName = NULL;
        table[1].lpServiceProc = NULL;
        if (!StartServiceCtrlDispatcherW(table)) {
            log_error("StartServiceCtrlDispatcherW failed", GetLastError());
        }
    } else if (mode && weq(mode, L"--broker")) {
        run_broker();
    } else if (mode && weq(mode, L"--ui")) {
        uint32_t pid = (argc >= 3) ? parse_u32(tokens[2]) : 0;
        (void)run_ui(pid);
    } else {
        log_line("GoodixFodOverlay: run as service (--service), broker (--broker) or UI (--ui <pid>)");
    }
    ExitProcess(0);
}
