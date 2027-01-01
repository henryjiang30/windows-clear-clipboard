// Clipboard History Cleaner
// Native Win32 GUI (C++). One job: remove every clipboard record.
//   - Windows clipboard history (the Win+V list)
//   - the clipboard content itself (same as Settings > Clipboard > Clear)
// No background process: the program exits when the window is closed.

#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <roapi.h>
#include <winstring.h>
#include <stdlib.h>
#include <string>
#include <vector>

// ---------------------------------------------------------------------------
// Minimal WinRT ABI declarations (vtable order taken from the Windows SDK)
// ---------------------------------------------------------------------------
namespace abi {

struct IClipboardHistoryItem;
struct IDataPackageView;
struct IClipboardHistoryItemsResult;

template <class T> struct IAsyncOperation : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE put_Completed(void* handler) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Completed(void** result) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetResults(T* result) = 0;
};

struct IAsyncInfoAbi : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Id(UINT32* id) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Status(INT32* status) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ErrorCode(HRESULT* err) = 0;
    virtual HRESULT STDMETHODCALLTYPE Cancel() = 0;
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};

template <class T> struct IVectorView : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetAt(UINT32 index, T* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(UINT32* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE IndexOf(T value, UINT32* index, boolean* found) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMany(UINT32 startIndex, UINT32 itemsLength, T* items, UINT32* result) = 0;
};

struct IClipboardHistoryItem : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Id(HSTRING* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Timestamp(UINT64* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Content(IDataPackageView** value) = 0;
};

struct IClipboardHistoryItemsResult : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Status(INT32* value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Items(IVectorView<IClipboardHistoryItem*>** value) = 0;
};

struct IClipboardStatics2 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE GetHistoryItemsAsync(IAsyncOperation<IClipboardHistoryItemsResult*>** operation) = 0;
    virtual HRESULT STDMETHODCALLTYPE ClearHistory(boolean* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE DeleteItemFromHistory(IClipboardHistoryItem* item, boolean* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetHistoryItemAsContent(IClipboardHistoryItem* item, INT32* status) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsHistoryEnabled(boolean* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE IsRoamingEnabled(boolean* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetContentWithOptions(IUnknown* content, IUnknown* options, boolean* result) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_HistoryChanged(void* handler, UINT64* token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_HistoryChanged(UINT64 token) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_RoamingEnabledChanged(void* handler, UINT64* token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_RoamingEnabledChanged(UINT64 token) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_HistoryEnabledChanged(void* handler, UINT64* token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_HistoryEnabledChanged(UINT64 token) = 0;
};

static const GUID IID_Statics2 = {0xd2ac1b6a, 0xd29f, 0x554b, {0xb3, 0x03, 0xf0, 0x45, 0x23, 0x45, 0xfe, 0x02}};
static const GUID IID_AsyncInfo = {0x00000036, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

} // namespace abi

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static HINSTANCE g_inst;
static HWND g_main, g_status, g_lblHist, g_lblClip;
static HWND g_valHist, g_valClip, g_hint;
static HWND g_btnClear, g_btnRefresh, g_btnClose;
static HFONT g_font, g_fontBold;
static HBRUSH g_bgBrush;
static int g_dpi = 96;
static bool g_busy = false;

#define IDC_CLEAR    1001
#define IDC_REFRESH  1002
#define IDC_CLOSE    1003
#define IDC_STATUSH  1010
#define IDC_LABEL0   1011
#define IDC_VALUE0   1012
#define IDC_LABEL1   1013
#define IDC_VALUE1   1014
#define IDC_HINT     1017
#define WM_APP_LOAD  (WM_APP + 1)

static int S(int v) { return MulDiv(v, g_dpi, 96); }

static HSTRING MakeHString(const wchar_t* s) {
    HSTRING h = NULL;
    WindowsCreateString(s, (UINT32)wcslen(s), &h);
    return h;
}

// Waits for a WinRT async operation by polling IAsyncInfo while pumping messages.
template <class T>
static HRESULT WaitOperation(abi::IAsyncOperation<T>* op, T* out) {
    if (!op) return E_POINTER;
    abi::IAsyncInfoAbi* info = NULL;
    HRESULT hr = op->QueryInterface(abi::IID_AsyncInfo, (void**)&info);
    if (FAILED(hr) || !info) {
        op->Release();
        return FAILED(hr) ? hr : E_FAIL;
    }
    DWORD start = GetTickCount();
    hr = S_OK;
    for (;;) {
        INT32 status = 0;
        if (FAILED(info->get_Status(&status))) { hr = E_FAIL; break; }
        if (status != 0) {
            if (status == 3) {
                HRESULT ec = E_FAIL;
                info->get_ErrorCode(&ec);
                hr = ec;
            }
            break;
        }
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (GetTickCount() - start > 20000) { hr = HRESULT_FROM_WIN32(ERROR_TIMEOUT); break; }
        Sleep(5);
    }
    info->Release();
    if (SUCCEEDED(hr)) hr = op->GetResults(out);
    op->Release();
    if (SUCCEEDED(hr) && !*out) hr = E_POINTER;
    return hr;
}

static abi::IClipboardStatics2* GetClipboardStatics() {
    static HSTRING cls = NULL;
    if (!cls) cls = MakeHString(L"Windows.ApplicationModel.DataTransfer.Clipboard");
    abi::IClipboardStatics2* st = NULL;
    HRESULT hr = RoGetActivationFactory(cls, abi::IID_Statics2, (void**)&st);
    if (FAILED(hr)) return NULL;
    return st;
}

static std::wstring MakePreview(const std::wstring& text) {
    std::wstring out;
    bool lastSpace = false;
    for (size_t i = 0; i < text.size(); i++) {
        wchar_t c = text[i];
        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
        if (c == L' ') {
            if (lastSpace) continue;
            lastSpace = true;
        } else {
            lastSpace = false;
        }
        out.push_back(c);
    }
    size_t a = out.find_first_not_of(L' ');
    if (a == std::wstring::npos) return L"";
    size_t b = out.find_last_not_of(L' ');
    out = out.substr(a, b - a + 1);
    if (out.size() > 200) {
        out.resize(199);
        out += L"\u2026";
    }
    return out;
}

// ---------------------------------------------------------------------------
// What is on the clipboard right now
// ---------------------------------------------------------------------------
static std::wstring DescribeClipboard() {
    bool opened = false;
    for (int i = 0; i < 6 && !opened; i++) {
        opened = OpenClipboard(g_main) != FALSE;
        if (!opened) Sleep(20);
    }
    if (!opened) return L"(clipboard is busy with another application)";

    std::wstring out;
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        HDROP drop = (HDROP)GetClipboardData(CF_HDROP);
        if (drop) {
            UINT n = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
            std::wstring files;
            UINT shown = 0;
            for (UINT k = 0; k < n && k < 3; k++) {
                wchar_t path[1024];
                path[0] = 0;
                DragQueryFileW(drop, k, path, 1024);
                if (!path[0]) continue;
                if (!files.empty()) files += L";  ";
                files += path;
                shown++;
            }
            if (!files.empty()) {
                out = (n == 1) ? L"File  " : L"Files  ";
                out += files;
                if (n > shown) {
                    wchar_t more[64];
                    swprintf(more, 64, L"   (+%u more)", n - shown);
                    out += more;
                }
            }
        }
        if (out.empty()) out = L"Files";
    } else if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            const wchar_t* p = (const wchar_t*)GlobalLock(h);
            if (p) {
                out = L"Text  ";
                out += MakePreview(p);
                GlobalUnlock(h);
            }
        }
        if (out.size() <= 6) out = L"Text  (empty)";
    } else if (IsClipboardFormatAvailable(CF_DIB) || IsClipboardFormatAvailable(CF_BITMAP)) {
        out = L"Image";
    } else {
        out = EnumClipboardFormats(0) ? L"(other format)" : L"(empty)";
    }
    CloseClipboard();
    return out;
}

// ---------------------------------------------------------------------------
// Windows clipboard history
// ---------------------------------------------------------------------------
static int CountHistoryItems(abi::IClipboardStatics2* st) {
    if (!st) return -1;
    abi::IAsyncOperation<abi::IClipboardHistoryItemsResult*>* op = NULL;
    if (FAILED(st->GetHistoryItemsAsync(&op)) || !op) return -1;
    abi::IClipboardHistoryItemsResult* res = NULL;
    HRESULT hr = WaitOperation<abi::IClipboardHistoryItemsResult*>(op, &res);
    if (FAILED(hr) || !res) return -1;
    INT32 status = -1;
    res->get_Status(&status);
    int count = 0;
    if (status == 0) {   // Success
        abi::IVectorView<abi::IClipboardHistoryItem*>* items = NULL;
        UINT32 n = 0;
        if (SUCCEEDED(res->get_Items(&items)) && items) {
            items->get_Size(&n);
            items->Release();
        }
        count = (int)n;
    }
    res->Release();
    return count;
}

// The Win+V switch lives here; the WinRT API has no setter for it.
static bool SetHistorySwitch(DWORD value) {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Clipboard", 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return false;
    DWORD v = value;
    LONG r = RegSetValueExW(key, L"EnableClipboardHistory", 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
    RegCloseKey(key);
    return r == ERROR_SUCCESS;
}

static bool ClearCurrentClipboard() {
    for (int i = 0; i < 12; i++) {
        if (OpenClipboard(g_main)) {
            BOOL ok = EmptyClipboard();
            CloseClipboard();
            return ok != FALSE;
        }
        Sleep(50);
    }
    return false;
}

// ---------------------------------------------------------------------------
// State read-out
// ---------------------------------------------------------------------------
struct State {
    bool historyEnabled;
    int historyItems;      // -1 = could not read
    int historyStatus;     // 0 success, 1 access denied, 2 disabled, -1 error
    std::wstring clipboard;
};

static State ReadState() {
    State s;
    s.historyEnabled = false;
    s.historyItems = 0;
    s.historyStatus = -1;

    abi::IClipboardStatics2* st = GetClipboardStatics();
    if (st) {
        boolean enabled = 0;
        st->IsHistoryEnabled(&enabled);
        s.historyEnabled = enabled != 0;
        if (s.historyEnabled) {
            abi::IAsyncOperation<abi::IClipboardHistoryItemsResult*>* op = NULL;
            if (SUCCEEDED(st->GetHistoryItemsAsync(&op)) && op) {
                abi::IClipboardHistoryItemsResult* res = NULL;
                HRESULT hr = WaitOperation<abi::IClipboardHistoryItemsResult*>(op, &res);
                if (SUCCEEDED(hr) && res) {
                    INT32 status = -1;
                    res->get_Status(&status);
                    s.historyStatus = status;
                    if (status == 0) {
                        abi::IVectorView<abi::IClipboardHistoryItem*>* items = NULL;
                        UINT32 n = 0;
                        if (SUCCEEDED(res->get_Items(&items)) && items) {
                            items->get_Size(&n);
                            items->Release();
                        }
                        s.historyItems = (int)n;
                    }
                    res->Release();
                } else {
                    s.historyItems = -1;
                }
            } else {
                s.historyItems = -1;
            }
        } else {
            s.historyStatus = 2;
        }
        st->Release();
    }
    s.clipboard = DescribeClipboard();
    return s;
}

static void ShowState(const State& s) {
    wchar_t buf[512];
    if (!s.historyEnabled)
        wcscpy(buf, L"turned off (Win+V is off)");
    else if (s.historyItems < 0)
        swprintf(buf, 512, L"could not be read");
    else if (s.historyStatus == 1)
        swprintf(buf, 512, L"busy - another application is using the clipboard");
    else
        swprintf(buf, 512, L"%d item%ls", s.historyItems, s.historyItems == 1 ? L"" : L"s");
    SetWindowTextW(g_valHist, buf);

    SetWindowTextW(g_valClip, s.clipboard.c_str());
}

static void SetStatus(const wchar_t* text) { SetWindowTextW(g_status, text); }

// ---------------------------------------------------------------------------
// Actions
// ---------------------------------------------------------------------------
static void DoRefresh() {
    if (g_busy) return;
    g_busy = true;
    HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT));
    State s = ReadState();
    ShowState(s);
    SetCursor(old);
    g_busy = false;
}

static void DoClearAll() {
    if (g_busy) return;
    g_busy = true;
    SetStatus(L"Working...");

    State before = ReadState();

    // ---- 1. Windows clipboard history ----
    bool histOk = true;
    bool tempSwitched = false;
    int wiped = 0;
    {
        abi::IClipboardStatics2* st = GetClipboardStatics();
        if (!st) {
            histOk = false;
        } else {
            boolean enabled = 0;
            st->IsHistoryEnabled(&enabled);
            if (!enabled) {
                // ClearHistory() reports success but changes nothing while the Win+V
                // switch is off, so turn it on for the length of this call and put it
                // back exactly as it was afterwards.
                if (SetHistorySwitch(1)) {
                    for (int i = 0; i < 40; i++) {
                        Sleep(50);
                        boolean on = 0;
                        st->IsHistoryEnabled(&on);
                        if (on) { tempSwitched = true; break; }
                    }
                }
            }
            wiped = CountHistoryItems(st);
            if (wiped < 0) wiped = 0;
            boolean ok = 0;
            HRESULT hr = st->ClearHistory(&ok);
            histOk = SUCCEEDED(hr) && ok != 0;
            int left = CountHistoryItems(st);
            if (left > 0) histOk = false;
            if (tempSwitched) SetHistorySwitch(0);
            st->Release();
        }
    }

    // ---- 2. the clipboard content itself ----
    bool clipOk = ClearCurrentClipboard();

    // ---- report ----
    State after = ReadState();
    ShowState(after);

    std::wstring msg;
    if (histOk && clipOk) {
        if (wiped == 0) {
            msg = L"Cleared: the current clipboard.";
        } else {
            wchar_t buf[220];
            swprintf(buf, 220, L"Cleared: %d history item%ls and the current clipboard.",
                     wiped, wiped == 1 ? L"" : L"s");
            msg = buf;
        }
        if (tempSwitched) msg += L"  (history was off: switched on for the wipe, then off again)";
    } else {
        msg = L"Not everything could be cleared:";
        if (!histOk) msg += L" [clipboard history]";
        if (!clipOk) msg += L" [current clipboard - another application is holding it]";
    }
    SetStatus(msg.c_str());
    g_busy = false;
}

static void DoClearWithConfirm() {
    if (g_busy) return;
    State s = ReadState();
    wchar_t histText[128];
    if (!s.historyEnabled)
        swprintf(histText, 128, L"turned off");
    else if (s.historyItems < 0)
        swprintf(histText, 128, L"could not be read");
    else
        swprintf(histText, 128, L"%d item%ls", s.historyItems, s.historyItems == 1 ? L"" : L"s");
    wchar_t question[700];
    swprintf(question, 700,
             L"Clear all clipboard data?\n\n"
             L"Windows clipboard history:  %ls\n"
             L"Clipboard right now:        %ls\n\n"
             L"This cannot be undone.",
             histText, s.clipboard.c_str());
    if (MessageBoxW(g_main, question, L"Clear All Clipboard Data", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES)
        return;
    DoClearAll();
}

// ---------------------------------------------------------------------------
// Window
// ---------------------------------------------------------------------------
static void Layout(HWND hwnd) {
    RECT rc;
    GetClientRect(hwnd, &rc);
    int margin = S(14);
    int labelW = S(196);
    int rowH = S(24);
    int btnH = S(28);
    int y = margin;

    MoveWindow(g_hint, margin, y, rc.right - 2 * margin, S(38), TRUE);
    y += S(46);

    HWND labels[2] = {g_lblHist, g_lblClip};
    HWND values[2] = {g_valHist, g_valClip};
    for (int i = 0; i < 2; i++) {
        MoveWindow(labels[i], margin, y + S(2), labelW, rowH, TRUE);
        MoveWindow(values[i], margin + labelW, y, rc.right - 2 * margin - labelW, rowH, TRUE);
        y += rowH;
    }

    int btnY = rc.bottom - margin - btnH;
    int x = rc.right - margin;
    x -= S(92);
    MoveWindow(g_btnClose, x, btnY, S(92), btnH, TRUE);
    x -= S(8) + S(96);
    MoveWindow(g_btnRefresh, x, btnY, S(96), btnH, TRUE);

    int clearW = S(230);
    MoveWindow(g_btnClear, margin, btnY, clearW, btnH, TRUE);

    MoveWindow(g_status, margin, btnY - S(26), rc.right - 2 * margin, S(22), TRUE);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_main = hwnd;
        g_font = CreateFontW(-MulDiv(9, g_dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                             L"Segoe UI");
        g_fontBold = CreateFontW(-MulDiv(12, g_dpi, 96), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                                 L"Segoe UI");

        g_hint = CreateWindowExW(0, L"STATIC", L"Removes the Windows clipboard history (Win+V) and the clipboard\n"
                                                 L"content itself - the same as Settings > Clipboard > Clear.",
                                 WS_CHILD | WS_VISIBLE, 0, 0, 10, 10, hwnd, (HMENU)IDC_HINT, g_inst, NULL);
        g_lblHist = CreateWindowExW(0, L"STATIC", L"Windows clipboard history:", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                    0, 0, 10, 10, hwnd, (HMENU)IDC_LABEL0, g_inst, NULL);
        g_valHist = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                    0, 0, 10, 10, hwnd, (HMENU)IDC_VALUE0, g_inst, NULL);
        g_lblClip = CreateWindowExW(0, L"STATIC", L"Clipboard right now:", WS_CHILD | WS_VISIBLE | SS_LEFT,
                                    0, 0, 10, 10, hwnd, (HMENU)IDC_LABEL1, g_inst, NULL);
        g_valClip = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                    0, 0, 10, 10, hwnd, (HMENU)IDC_VALUE1, g_inst, NULL);
        g_status = CreateWindowExW(0, L"STATIC", L"Ready.", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                   0, 0, 10, 10, hwnd, (HMENU)IDC_STATUSH, g_inst, NULL);

        g_btnClear = CreateWindowExW(0, L"BUTTON", L"Clear All Clipboard Data",
                                     WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                     0, 0, 10, 10, hwnd, (HMENU)IDC_CLEAR, g_inst, NULL);
        g_btnRefresh = CreateWindowExW(0, L"BUTTON", L"Refresh", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                       0, 0, 10, 10, hwnd, (HMENU)IDC_REFRESH, g_inst, NULL);
        g_btnClose = CreateWindowExW(0, L"BUTTON", L"Close", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                     0, 0, 10, 10, hwnd, (HMENU)IDC_CLOSE, g_inst, NULL);

        HWND kids[] = {g_hint, g_lblHist, g_valHist, g_lblClip, g_valClip,
                       g_status, g_btnClear, g_btnRefresh, g_btnClose};
        for (int i = 0; i < (int)(sizeof(kids) / sizeof(kids[0])); i++)
            SendMessageW(kids[i], WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(g_btnClear, WM_SETFONT, (WPARAM)g_fontBold, TRUE);

        PostMessageW(hwnd, WM_APP_LOAD, 0, 0);
        return 0;
    }
    case WM_APP_LOAD:
        DoRefresh();
        return 0;
    case WM_SIZE:
        Layout(hwnd);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lp;
        RECT r = {0, 0, S(600), S(176)};
        AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
        mmi->ptMinTrackSize.x = r.right - r.left;
        mmi->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        return (LRESULT)g_bgBrush;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDC_CLEAR: DoClearWithConfirm(); return 0;
        case IDC_REFRESH:
            DoRefresh();
            SetStatus(L"Refreshed.");
            return 0;
        case IDC_CLOSE: DestroyWindow(hwnd); return 0;
        }
        break;
    case WM_DESTROY:
        if (g_font) { DeleteObject(g_font); g_font = NULL; }
        if (g_fontBold) { DeleteObject(g_fontBold); g_fontBold = NULL; }
        if (g_bgBrush) { DeleteObject(g_bgBrush); g_bgBrush = NULL; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int show) {
    g_inst = inst;

    HDC screen = GetDC(NULL);
    g_dpi = GetDeviceCaps(screen, LOGPIXELSY);
    ReleaseDC(NULL, screen);
    if (g_dpi <= 0) g_dpi = 96;

    HRESULT hrRo = RoInitialize(RO_INIT_SINGLETHREADED);
    if (FAILED(hrRo)) CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    g_bgBrush = CreateSolidBrush(RGB(255, 255, 255));

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = g_bgBrush;
    wc.lpszClassName = L"ClipboardCleanerWnd";
    wc.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wc.hIconSm = LoadIconW(NULL, IDI_APPLICATION);
    RegisterClassExW(&wc);

    RECT rc = {0, 0, S(700), S(184)};
    DWORD style = WS_OVERLAPPEDWINDOW;
    AdjustWindowRectEx(&rc, style, FALSE, 0);
    g_main = CreateWindowExW(0, wc.lpszClassName, L"Clipboard History Cleaner", style,
                             CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                             NULL, NULL, inst, NULL);
    if (!g_main) return 1;
    ShowWindow(g_main, show);
    UpdateWindow(g_main);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(g_main, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return 0;
}
