#include "mp_win32.h"

#include <string.h>

/* Dynamic function pointer types (NEVER statically imported so WinXP 5.01 loads cleanly!) */
typedef BOOL (WINAPI *PFN_SetProcessDPIAware)(void);
typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
typedef UINT (WINAPI *PFN_GetDpiForSystem)(void);
typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
typedef HRESULT (WINAPI *PFN_SetWindowTheme)(HWND, LPCWSTR, LPCWSTR);
typedef LONG (WINAPI *PFN_RtlGetVersion)(OSVERSIONINFOW *);

static MpOsCaps g_caps;
static bool g_initialized = false;
static PFN_GetDpiForWindow g_get_dpi_for_window = NULL;
static PFN_GetDpiForSystem g_get_dpi_for_system = NULL;
static PFN_DwmSetWindowAttribute g_dwm_set_attr = NULL;
static PFN_SetWindowTheme g_set_window_theme = NULL;

void mp_os_init(void) {
    if (g_initialized) return;
    g_initialized = true;
    memset(&g_caps, 0, sizeof(g_caps));

    /* Detect real OS version via ntdll!RtlGetVersion (not subject to Win8.1+ GetVersionEx lie). */
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) {
        PFN_RtlGetVersion rtl_ver = (PFN_RtlGetVersion)(void *)GetProcAddress(ntdll, "RtlGetVersion");
        if (rtl_ver) {
            OSVERSIONINFOW osv;
            memset(&osv, 0, sizeof(osv));
            osv.dwOSVersionInfoSize = sizeof(osv);
            if (rtl_ver(&osv) == 0) {
                g_caps.is_vista_plus = (osv.dwMajorVersion >= 6);
                g_caps.is_win7_plus  = (osv.dwMajorVersion > 6) || (osv.dwMajorVersion == 6 && osv.dwMinorVersion >= 1);
                g_caps.is_win10_plus = (osv.dwMajorVersion >= 10);
                g_caps.is_win11_plus = (osv.dwMajorVersion >= 10 && osv.dwBuildNumber >= 22000);
            }
        }
    }

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        PFN_SetProcessDpiAwarenessContext set_ctx =
            (PFN_SetProcessDpiAwarenessContext)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        if (set_ctx) {
            /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (HANDLE)-4 */
            if (set_ctx((HANDLE)(intptr_t)-4)) {
                g_caps.has_per_monitor_dpi = true;
            }
        }
        if (!g_caps.has_per_monitor_dpi) {
            PFN_SetProcessDPIAware set_aware =
                (PFN_SetProcessDPIAware)(void *)GetProcAddress(user32, "SetProcessDPIAware");
            if (set_aware) set_aware();
        }
        g_get_dpi_for_window = (PFN_GetDpiForWindow)(void *)GetProcAddress(user32, "GetDpiForWindow");
        g_get_dpi_for_system = (PFN_GetDpiForSystem)(void *)GetProcAddress(user32, "GetDpiForSystem");
    }

    if (g_caps.is_win10_plus) {
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (dwm) {
            g_dwm_set_attr = (PFN_DwmSetWindowAttribute)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
            if (g_dwm_set_attr) g_caps.has_dark_titlebar = true;
        }
        HMODULE uxt = LoadLibraryW(L"uxtheme.dll");
        if (uxt) {
            g_set_window_theme = (PFN_SetWindowTheme)(void *)GetProcAddress(uxt, "SetWindowTheme");
        }
    }
}

const MpOsCaps *mp_os_caps(void) {
    if (!g_initialized) mp_os_init();
    return &g_caps;
}

UINT mp_os_get_dpi(HWND hwnd) {
    if (!g_initialized) mp_os_init();
    if (hwnd && g_get_dpi_for_window) {
        UINT d = g_get_dpi_for_window(hwnd);
        if (d >= 48 && d <= 480) return d;
    }
    if (g_get_dpi_for_system) {
        UINT d = g_get_dpi_for_system();
        if (d >= 48 && d <= 480) return d;
    }
    HDC hdc = GetDC(hwnd);
    UINT dpi = 96;
    if (hdc) {
        int ly = GetDeviceCaps(hdc, LOGPIXELSY);
        if (ly >= 48 && ly <= 480) dpi = (UINT)ly;
        ReleaseDC(hwnd, hdc);
    }
    return dpi;
}

int mp_os_scale(int px96, UINT dpi) {
    if (dpi == 0) dpi = 96;
    return MulDiv(px96, (int)dpi, 96);
}

bool mp_os_system_prefers_dark(void) {
    HKEY hkey = NULL;
    LONG rc = RegOpenKeyExW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        0, KEY_READ, &hkey);
    if (rc != ERROR_SUCCESS || !hkey) return false;
    DWORD val = 1, type = 0, cb = sizeof(val);
    rc = RegQueryValueExW(hkey, L"AppsUseLightTheme", NULL, &type, (LPBYTE)&val, &cb);
    RegCloseKey(hkey);
    if (rc != ERROR_SUCCESS || type != REG_DWORD) return false;
    return val == 0;
}

void mp_os_apply_dark_titlebar(HWND hwnd, bool dark) {
    if (!hwnd || !g_dwm_set_attr) return;
    BOOL use_dark = dark ? TRUE : FALSE;
    /* Try Win10 20H1+ / Win11 attribute 20, then Win10 1809/1903 attribute 19 */
    if (FAILED(g_dwm_set_attr(hwnd, 20, &use_dark, sizeof(use_dark)))) {
        g_dwm_set_attr(hwnd, 19, &use_dark, sizeof(use_dark));
    }
}

void mp_os_apply_dark_scrollbars(HWND hwnd, bool dark) {
    if (!g_initialized) mp_os_init();
    if (!hwnd || !g_set_window_theme || !g_caps.is_win10_plus) return;
    g_set_window_theme(hwnd, dark ? L"DarkMode_Explorer" : L"Explorer", NULL);
}

bool mp_os_get_exe_dir(wchar_t *out, size_t cap) {
    if (!out || cap < 4) return false;
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)cap);
    if (n == 0 || n >= cap) { out[0] = L'\0'; return false; }
    while (n > 0 && out[n - 1] != L'\\' && out[n - 1] != L'/') n--;
    if (n > 1 && !(n == 3 && out[1] == L':')) n--;
    out[n] = L'\0';
    return n > 0;
}
