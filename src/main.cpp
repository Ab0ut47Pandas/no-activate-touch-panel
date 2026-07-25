#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <strsafe.h>
#include <psapi.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

#ifndef WM_POINTERACTIVATE
#define WM_POINTERACTIVATE 0x024B
#endif

#ifndef PA_NOACTIVATE
#define PA_NOACTIVATE 3
#endif

namespace {

constexpr int kPanelWidth = 520;
constexpr int kPanelHeight = 560;
constexpr int kTimerId = 1;
constexpr UINT_PTR kFlashTimerId = 2;

enum class ButtonId {
    TestAction,
    SendF13,
    LaunchNotepad,
    InjectTouch,
    Exit,
    None
};

struct Button {
    ButtonId id;
    RECT rect;
    const wchar_t* label;
};

struct ForegroundInfo {
    HWND hwnd = nullptr;
    std::wstring title;
    std::wstring exe;
};

struct PanelState {
    HWND hwnd = nullptr;
    HINSTANCE instance = nullptr;
    std::wstring exeDir;
    std::ofstream log;
    int testCounter = 0;
    int totalButtonPresses = 0;
    bool panelEverActive = false;
    bool foregroundChangedDuringPress = false;
    std::wstring lastInputType = L"None";
    std::wstring lastButtonPressed = L"None";
    std::wstring lastActionResult = L"None";
    ULONGLONG lastPointerTick = 0;
    DWORD activePointerId = 0;
    ButtonId pressedButton = ButtonId::None;
    std::wstring pressedInputType;
    POINT pressedClientPoint{};
    ForegroundInfo foregroundBeforePress;
    std::array<Button, 5> buttons{};
};

struct FocusState {
    HWND hwnd = nullptr;
    HWND edit = nullptr;
    HWND keyLabel = nullptr;
    HWND activeLabel = nullptr;
    HWND flashBox = nullptr;
    int keyCount = 0;
    bool f13Flash = false;
};

PanelState g_panel;
FocusState g_focus;
WNDPROC g_oldEditProc = nullptr;

std::wstring ToWide(const std::string& value) {
    if (value.empty()) {
        return L"";
    }
    int needed = MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, nullptr, 0);
    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, out.data(), needed);
    return out;
}

std::string ToUtf8(const std::wstring& value) {
    if (value.empty()) {
        return "";
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.c_str(), -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring NowIsoLocal() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buffer[64]{};
    StringCchPrintfW(buffer, ARRAYSIZE(buffer), L"%04u-%02u-%02u %02u:%02u:%02u.%03u",
                     st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
                     st.wMilliseconds);
    return buffer;
}

std::wstring HwndString(HWND hwnd) {
    wchar_t buffer[32]{};
    StringCchPrintfW(buffer, ARRAYSIZE(buffer), L"0x%p", hwnd);
    return buffer;
}

std::wstring QuoteCsv(const std::wstring& value) {
    std::wstring out = L"\"";
    for (wchar_t ch : value) {
        if (ch == L'"') {
            out += L"\"\"";
        } else if (ch == L'\r' || ch == L'\n') {
            out += L' ';
        } else {
            out += ch;
        }
    }
    out += L"\"";
    return out;
}

std::wstring GetExecutableDirectory() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
    std::wstring fullPath = path;
    size_t slash = fullPath.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : fullPath.substr(0, slash);
}

std::wstring GetWindowTitle(HWND hwnd) {
    if (!hwnd) {
        return L"(none)";
    }
    int length = GetWindowTextLengthW(hwnd);
    if (length <= 0) {
        return L"(untitled)";
    }
    std::wstring title(static_cast<size_t>(length + 1), L'\0');
    GetWindowTextW(hwnd, title.data(), length + 1);
    title.resize(static_cast<size_t>(length));
    return title;
}

std::wstring GetProcessExe(HWND hwnd) {
    if (!hwnd) {
        return L"(none)";
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) {
        return L"(unknown)";
    }

    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) {
        return L"(access denied)";
    }

    wchar_t path[MAX_PATH]{};
    DWORD size = ARRAYSIZE(path);
    std::wstring result = L"(unknown)";
    if (QueryFullProcessImageNameW(process, 0, path, &size)) {
        result = path;
    }
    CloseHandle(process);
    return result;
}

ForegroundInfo GetForegroundInfo() {
    ForegroundInfo info;
    info.hwnd = GetForegroundWindow();
    info.title = GetWindowTitle(info.hwnd);
    info.exe = GetProcessExe(info.hwnd);
    return info;
}

std::wstring ButtonName(ButtonId id) {
    switch (id) {
    case ButtonId::TestAction: return L"Test Action";
    case ButtonId::SendF13: return L"Send F13";
    case ButtonId::LaunchNotepad: return L"Launch Notepad";
    case ButtonId::InjectTouch: return L"Inject Touch";
    case ButtonId::Exit: return L"Exit";
    case ButtonId::None: return L"None";
    }
    return L"Unknown";
}

ButtonId HitTestButton(POINT pt) {
    for (const Button& button : g_panel.buttons) {
        if (PtInRect(&button.rect, pt)) {
            return button.id;
        }
    }
    return ButtonId::None;
}

POINT CenterOfButtonScreen(ButtonId id) {
    for (const Button& button : g_panel.buttons) {
        if (button.id == id) {
            POINT pt{ (button.rect.left + button.rect.right) / 2,
                      (button.rect.top + button.rect.bottom) / 2 };
            ClientToScreen(g_panel.hwnd, &pt);
            return pt;
        }
    }
    return POINT{};
}

void AppendLog(const std::wstring& inputType,
               POINT pt,
               ButtonId button,
               const ForegroundInfo& before,
               const ForegroundInfo& after,
               const std::wstring& result) {
    if (!g_panel.log.is_open()) {
        return;
    }

    bool changed = before.hwnd != after.hwnd;
    g_panel.log
        << ToUtf8(QuoteCsv(NowIsoLocal())) << ','
        << ToUtf8(QuoteCsv(inputType)) << ','
        << pt.x << ','
        << pt.y << ','
        << ToUtf8(QuoteCsv(ButtonName(button))) << ','
        << ToUtf8(QuoteCsv(HwndString(before.hwnd))) << ','
        << ToUtf8(QuoteCsv(HwndString(after.hwnd))) << ','
        << ToUtf8(QuoteCsv(before.title)) << ','
        << ToUtf8(QuoteCsv(after.title)) << ','
        << ToUtf8(QuoteCsv(before.exe)) << ','
        << ToUtf8(QuoteCsv(after.exe)) << ','
        << (g_panel.panelEverActive ? "true" : "false") << ','
        << (changed ? "true" : "false") << ','
        << ToUtf8(QuoteCsv(result))
        << "\n";
    g_panel.log.flush();
}

void LayoutPanelButtons() {
    int left = 24;
    int right = kPanelWidth - 24;
    int top = 40;
    int height = 62;
    int gap = 14;
    const std::array<const wchar_t*, 5> labels{
        L"Test Action",
        L"Send F13",
        L"Launch Notepad",
        L"Inject Touch",
        L"Exit"
    };
    const std::array<ButtonId, 5> ids{
        ButtonId::TestAction,
        ButtonId::SendF13,
        ButtonId::LaunchNotepad,
        ButtonId::InjectTouch,
        ButtonId::Exit
    };
    for (size_t i = 0; i < g_panel.buttons.size(); ++i) {
        int y = top + static_cast<int>(i) * (height + gap);
        g_panel.buttons[i] = Button{ ids[i], RECT{left, y, right, y + height}, labels[i] };
    }
}

std::wstring SendF13() {
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_F13;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = VK_F13;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    UINT sent = SendInput(2, inputs, sizeof(INPUT));
    if (sent == 2) {
        return L"Sent VK_F13 with SendInput";
    }
    wchar_t buffer[128]{};
    StringCchPrintfW(buffer, ARRAYSIZE(buffer), L"SendInput failed, sent %u of 2, error %lu", sent, GetLastError());
    return buffer;
}

std::wstring LaunchNotepad() {
    HINSTANCE result = ShellExecuteW(nullptr, L"open", L"notepad.exe", nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) > 32) {
        return L"Launched notepad.exe; the launched application may intentionally take focus";
    }
    wchar_t buffer[128]{};
    StringCchPrintfW(buffer, ARRAYSIZE(buffer), L"ShellExecute notepad.exe failed with code %Id",
                     reinterpret_cast<INT_PTR>(result));
    return buffer;
}

std::wstring InjectTouchAtTestAction() {
    POINT screen = CenterOfButtonScreen(ButtonId::TestAction);
    if (!InitializeTouchInjection(1, TOUCH_FEEDBACK_DEFAULT)) {
        wchar_t buffer[128]{};
        StringCchPrintfW(buffer, ARRAYSIZE(buffer), L"InitializeTouchInjection failed, error %lu", GetLastError());
        return buffer;
    }

    POINTER_TOUCH_INFO contact{};
    contact.pointerInfo.pointerType = PT_TOUCH;
    contact.pointerInfo.pointerId = 1;
    contact.pointerInfo.ptPixelLocation = screen;
    contact.pointerInfo.pointerFlags = POINTER_FLAG_DOWN | POINTER_FLAG_INRANGE | POINTER_FLAG_INCONTACT;
    contact.touchFlags = TOUCH_FLAG_NONE;
    contact.touchMask = TOUCH_MASK_CONTACTAREA | TOUCH_MASK_ORIENTATION | TOUCH_MASK_PRESSURE;
    contact.rcContact = RECT{ screen.x - 4, screen.y - 4, screen.x + 4, screen.y + 4 };
    contact.orientation = 90;
    contact.pressure = 32000;

    if (!InjectTouchInput(1, &contact)) {
        wchar_t buffer[128]{};
        StringCchPrintfW(buffer, ARRAYSIZE(buffer), L"InjectTouchInput DOWN failed, error %lu", GetLastError());
        return buffer;
    }

    contact.pointerInfo.pointerFlags = POINTER_FLAG_UP;
    if (!InjectTouchInput(1, &contact)) {
        wchar_t buffer[128]{};
        StringCchPrintfW(buffer, ARRAYSIZE(buffer), L"InjectTouchInput UP failed, error %lu", GetLastError());
        return buffer;
    }

    return L"Injected synthetic touch at Test Action center";
}

std::wstring RunAction(ButtonId id) {
    switch (id) {
    case ButtonId::TestAction:
        ++g_panel.testCounter;
        return L"Incremented Test Action counter";
    case ButtonId::SendF13:
        return SendF13();
    case ButtonId::LaunchNotepad:
        return LaunchNotepad();
    case ButtonId::InjectTouch:
        return InjectTouchAtTestAction();
    case ButtonId::Exit:
        PostMessageW(g_panel.hwnd, WM_CLOSE, 0, 0);
        return L"Requested panel exit";
    case ButtonId::None:
        return L"No button selected";
    }
    return L"Unknown action";
}

void ProcessPanelButton(ButtonId id, const std::wstring& inputType, POINT clientPt) {
    if (id == ButtonId::None) {
        return;
    }

    ForegroundInfo before = GetForegroundInfo();
    std::wstring result = RunAction(id);
    ForegroundInfo after = GetForegroundInfo();

    g_panel.foregroundBeforePress = before;
    g_panel.foregroundChangedDuringPress = before.hwnd != after.hwnd;
    g_panel.lastInputType = inputType;
    g_panel.lastButtonPressed = ButtonName(id);
    g_panel.lastActionResult = result;
    ++g_panel.totalButtonPresses;

    AppendLog(inputType, clientPt, id, before, after, result);
    InvalidateRect(g_panel.hwnd, nullptr, TRUE);
}

void BeginPanelPress(ButtonId id, const std::wstring& inputType, POINT clientPt) {
    g_panel.pressedButton = id;
    g_panel.pressedInputType = inputType;
    g_panel.pressedClientPoint = clientPt;
    g_panel.foregroundBeforePress = GetForegroundInfo();
    InvalidateRect(g_panel.hwnd, nullptr, FALSE);
}

void EndPanelPress(ButtonId id, const std::wstring& inputType, POINT clientPt) {
    if (id == g_panel.pressedButton && id != ButtonId::None) {
        ProcessPanelButton(id, inputType, clientPt);
    }
    g_panel.pressedButton = ButtonId::None;
    InvalidateRect(g_panel.hwnd, nullptr, FALSE);
}

void DrawTextLine(HDC dc, int x, int& y, const std::wstring& text) {
    TextOutW(dc, x, y, text.c_str(), static_cast<int>(text.size()));
    y += 22;
}

void PaintPanel(HWND hwnd) {
    PAINTSTRUCT ps{};
    HDC dc = BeginPaint(hwnd, &ps);
    RECT client{};
    GetClientRect(hwnd, &client);

    HBRUSH bg = CreateSolidBrush(RGB(28, 32, 36));
    FillRect(dc, &client, bg);
    DeleteObject(bg);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(235, 238, 240));

    HFONT titleFont = CreateFontW(22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HFONT bodyFont = CreateFontW(17, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    HFONT oldFont = static_cast<HFONT>(SelectObject(dc, titleFont));
    TextOutW(dc, 24, 12, L"No-Activate Touch Panel", 24);
    SelectObject(dc, bodyFont);

    for (const Button& button : g_panel.buttons) {
        COLORREF color = button.id == g_panel.pressedButton ? RGB(80, 116, 142) : RGB(48, 58, 66);
        HBRUSH brush = CreateSolidBrush(color);
        FillRect(dc, &button.rect, brush);
        DeleteObject(brush);
        HBRUSH border = CreateSolidBrush(RGB(130, 150, 160));
        FrameRect(dc, &button.rect, border);
        DeleteObject(border);

        RECT textRect = button.rect;
        SetTextColor(dc, RGB(250, 252, 253));
        DrawTextW(dc, button.label, -1, &textRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    ForegroundInfo fg = GetForegroundInfo();
    bool panelActive = GetForegroundWindow() == hwnd || GetActiveWindow() == hwnd;
    if (panelActive) {
        g_panel.panelEverActive = true;
    }

    int y = 416;
    SetTextColor(dc, RGB(215, 224, 230));
    DrawTextLine(dc, 24, y, L"Foreground title: " + fg.title);
    DrawTextLine(dc, 24, y, L"Foreground exe: " + fg.exe);
    DrawTextLine(dc, 24, y, L"Panel active: " + std::wstring(panelActive ? L"YES" : L"no"));
    DrawTextLine(dc, 24, y, L"Last input: " + g_panel.lastInputType + L" | Last button: " + g_panel.lastButtonPressed);
    DrawTextLine(dc, 24, y, L"Presses: " + std::to_wstring(g_panel.totalButtonPresses) +
        L" | Test counter: " + std::to_wstring(g_panel.testCounter) +
        L" | Foreground changed: " + std::wstring(g_panel.foregroundChangedDuringPress ? L"YES" : L"no"));

    SelectObject(dc, oldFont);
    DeleteObject(titleFont);
    DeleteObject(bodyFont);
    EndPaint(hwnd, &ps);
}

std::wstring PointerInputType(WPARAM wParam) {
    UINT32 pointerId = GET_POINTERID_WPARAM(wParam);
    POINTER_INPUT_TYPE pointerType{};
    if (GetPointerType(pointerId, &pointerType)) {
        switch (pointerType) {
        case PT_TOUCH: return L"Pointer touch";
        case PT_PEN: return L"Pointer pen";
        case PT_MOUSE: return L"Pointer mouse";
        case PT_TOUCHPAD: return L"Pointer touchpad";
        default: break;
        }
    }
    return L"Pointer unknown";
}

LRESULT CALLBACK PanelWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        SetTimer(hwnd, kTimerId, 500, nullptr);
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_POINTERACTIVATE:
        return PA_NOACTIVATE;
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE) {
            g_panel.panelEverActive = true;
        }
        return 0;
    case WM_POINTERDOWN: {
        UINT32 pointerId = GET_POINTERID_WPARAM(wParam);
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd, &pt);
        g_panel.activePointerId = pointerId;
        g_panel.lastPointerTick = GetTickCount64();
        BeginPanelPress(HitTestButton(pt), PointerInputType(wParam), pt);
        return 0;
    }
    case WM_POINTERUPDATE:
        g_panel.lastPointerTick = GetTickCount64();
        g_panel.lastInputType = PointerInputType(wParam) + L" update";
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_POINTERUP: {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd, &pt);
        g_panel.lastPointerTick = GetTickCount64();
        EndPanelPress(HitTestButton(pt), PointerInputType(wParam), pt);
        g_panel.activePointerId = 0;
        return 0;
    }
    case WM_LBUTTONDOWN: {
        if (GetTickCount64() - g_panel.lastPointerTick < 500) {
            return 0;
        }
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        BeginPanelPress(HitTestButton(pt), L"Mouse", pt);
        return 0;
    }
    case WM_LBUTTONUP: {
        if (GetTickCount64() - g_panel.lastPointerTick < 500) {
            return 0;
        }
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        EndPanelPress(HitTestButton(pt), L"Mouse", pt);
        return 0;
    }
    case WM_TIMER:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_PAINT:
        PaintPanel(hwnd);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (g_panel.log.is_open()) {
            g_panel.log.close();
        }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void UpdateFocusLabels() {
    if (!g_focus.hwnd) {
        return;
    }
    std::wstring keys = L"Keypress count: " + std::to_wstring(g_focus.keyCount);
    SetWindowTextW(g_focus.keyLabel, keys.c_str());
    bool active = GetForegroundWindow() == g_focus.hwnd || GetActiveWindow() == g_focus.hwnd;
    SetWindowTextW(g_focus.activeLabel, active ? L"Active: YES" : L"Active: no");
    InvalidateRect(g_focus.flashBox, nullptr, TRUE);
}

void CountFocusKey(WPARAM key) {
    ++g_focus.keyCount;
    if (key == VK_F13) {
        g_focus.f13Flash = true;
        SetTimer(g_focus.hwnd, kFlashTimerId, 700, nullptr);
    }
    UpdateFocusLabels();
}

LRESULT CALLBACK FocusEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN) {
        CountFocusKey(wParam);
    }
    return CallWindowProcW(g_oldEditProc, hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK FlashBoxProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        HBRUSH brush = CreateSolidBrush(g_focus.f13Flash ? RGB(50, 190, 90) : RGB(70, 70, 70));
        FillRect(dc, &rc, brush);
        DeleteObject(brush);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        DrawTextW(dc, g_focus.f13Flash ? L"F13 received" : L"Waiting for F13", -1, &rc,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK FocusWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        HINSTANCE instance = reinterpret_cast<LPCREATESTRUCTW>(lParam)->hInstance;
        CreateWindowW(L"STATIC", L"FocusTestWindow", WS_CHILD | WS_VISIBLE,
                      20, 16, 180, 24, hwnd, nullptr, instance, nullptr);
        g_focus.activeLabel = CreateWindowW(L"STATIC", L"Active: no", WS_CHILD | WS_VISIBLE,
                                            220, 16, 160, 24, hwnd, nullptr, instance, nullptr);
        g_focus.keyLabel = CreateWindowW(L"STATIC", L"Keypress count: 0", WS_CHILD | WS_VISIBLE,
                                         20, 54, 220, 24, hwnd, nullptr, instance, nullptr);
        g_focus.edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                       WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_LEFT | ES_MULTILINE |
                                           ES_AUTOVSCROLL | WS_VSCROLL,
                                       20, 90, 560, 190, hwnd, reinterpret_cast<HMENU>(1001),
                                       instance, nullptr);
        g_oldEditProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(g_focus.edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(FocusEditProc)));
        g_focus.flashBox = CreateWindowW(L"FocusFlashBox", L"", WS_CHILD | WS_VISIBLE,
                                         20, 300, 560, 72, hwnd, nullptr, instance, nullptr);
        SetTimer(hwnd, kTimerId, 250, nullptr);
        PostMessageW(hwnd, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(g_focus.edit), TRUE);
        return 0;
    }
    case WM_SETFOCUS:
        SetFocus(g_focus.edit);
        UpdateFocusLabels();
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE) {
            SetFocus(g_focus.edit);
        }
        UpdateFocusLabels();
        return 0;
    case WM_KEYDOWN:
        CountFocusKey(wParam);
        return 0;
    case WM_TIMER:
        if (wParam == kFlashTimerId) {
            g_focus.f13Flash = false;
            KillTimer(hwnd, kFlashTimerId);
        }
        UpdateFocusLabels();
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool RegisterPanelClass(HINSTANCE instance) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = instance;
    wc.lpfnWndProc = PanelWndProc;
    wc.lpszClassName = L"NoActivateTouchPanel";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    return RegisterClassExW(&wc) != 0;
}

bool RegisterFocusClasses(HINSTANCE instance) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.hInstance = instance;
    wc.lpfnWndProc = FocusWndProc;
    wc.lpszClassName = L"FocusTestWindow";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    if (!RegisterClassExW(&wc)) {
        return false;
    }

    WNDCLASSEXW flash{};
    flash.cbSize = sizeof(flash);
    flash.hInstance = instance;
    flash.lpfnWndProc = FlashBoxProc;
    flash.lpszClassName = L"FocusFlashBox";
    flash.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    flash.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    return RegisterClassExW(&flash) != 0;
}

void OpenPanelLog() {
    std::wstring logPath = g_panel.exeDir + L"\\NoActivateTouchPanel.log.csv";
    g_panel.log.open(ToUtf8(logPath), std::ios::out | std::ios::app);
    if (g_panel.log.tellp() == 0) {
        g_panel.log
            << "Timestamp,InputMessageType,ClientX,ClientY,ButtonSelected,"
            << "ForegroundHwndBefore,ForegroundHwndAfter,ForegroundTitleBefore,ForegroundTitleAfter,"
            << "ForegroundExeBefore,ForegroundExeAfter,PanelEverBecameActive,ForegroundChangedDuringPress,ActionResult\n";
    }
}

int RunPanel(HINSTANCE instance, bool topmost) {
    g_panel.instance = instance;
    g_panel.exeDir = GetExecutableDirectory();
    LayoutPanelButtons();
    OpenPanelLog();

    if (!RegisterPanelClass(instance)) {
        MessageBoxW(nullptr, L"Could not register panel window class.", L"NoActivateTouchPanel", MB_ICONERROR);
        return 1;
    }

    DWORD exStyle = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    if (topmost) {
        exStyle |= WS_EX_TOPMOST;
    }

    g_panel.hwnd = CreateWindowExW(exStyle, L"NoActivateTouchPanel", L"No-Activate Touch Panel",
                                   WS_POPUP, 80, 80, kPanelWidth, kPanelHeight,
                                   nullptr, nullptr, instance, nullptr);
    if (!g_panel.hwnd) {
        MessageBoxW(nullptr, L"Could not create panel window.", L"NoActivateTouchPanel", MB_ICONERROR);
        return 1;
    }

    ShowWindow(g_panel.hwnd, SW_SHOWNOACTIVATE);
    UpdateWindow(g_panel.hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

int RunFocusTestWindow(HINSTANCE instance) {
    if (!RegisterFocusClasses(instance)) {
        MessageBoxW(nullptr, L"Could not register focus test classes.", L"FocusTestWindow", MB_ICONERROR);
        return 1;
    }

    g_focus.hwnd = CreateWindowExW(0, L"FocusTestWindow", L"FocusTestWindow",
                                   WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                   660, 100, 640, 450, nullptr, nullptr, instance, nullptr);
    if (!g_focus.hwnd) {
        MessageBoxW(nullptr, L"Could not create FocusTestWindow.", L"FocusTestWindow", MB_ICONERROR);
        return 1;
    }

    ShowWindow(g_focus.hwnd, SW_SHOWNORMAL);
    UpdateWindow(g_focus.hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

bool HasArg(const std::wstring& commandLine, const std::wstring& arg) {
    return commandLine.find(arg) != std::wstring::npos;
}

} // namespace

int APIENTRY wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    std::wstring commandLine = GetCommandLineW();

    if (HasArg(commandLine, L"--focus-test")) {
        return RunFocusTestWindow(instance);
    }

    bool topmost = !HasArg(commandLine, L"--notopmost");
    return RunPanel(instance, topmost);
}
