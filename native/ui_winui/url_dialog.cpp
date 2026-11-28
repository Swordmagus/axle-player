#include "url_dialog.h"
#include "../src/media_address.h"
#include <algorithm>
#include <dwmapi.h>
#include <cwctype>

namespace media {
namespace {
constexpr wchar_t className[] = L"MediaPlayerProject.MediaUrlDialog";
constexpr int editId = 101;
constexpr int maximumLength = 8192;

struct State {
  HWND edit = nullptr;
  HWND owner = nullptr;
  HWND label = nullptr;
  HBRUSH background = nullptr;
  HFONT font = nullptr;
  UINT dpi = 96;
  std::wstring value;
  bool accepted = false;
  bool highContrast = false;
  bool ownerWasEnabled = false;
  bool ownerRestored = false;
};

bool highContrastMode() {
  HIGHCONTRASTW contrast{}; contrast.cbSize=sizeof(contrast);
  return !SystemParametersInfoW(SPI_GETHIGHCONTRAST,sizeof(contrast),&contrast,0) ||
         (contrast.dwFlags&HCF_HIGHCONTRASTON)!=0;
}

void drawButton(DRAWITEMSTRUCT const& item,bool contrast,UINT dpi) {
  const auto dc=item.hDC;
  const auto saved=SaveDC(dc);
  if (!saved) return;
  const bool disabled=(item.itemState&ODS_DISABLED)!=0, down=(item.itemState&ODS_SELECTED)!=0;
  const auto fill=contrast ? GetSysColor(COLOR_BTNFACE) : down ? RGB(42,42,42) :
                  (item.itemState&ODS_HOTLIGHT) ? RGB(62,62,62) : RGB(51,51,51);
  const auto edge=contrast ? GetSysColor(COLOR_BTNTEXT) : item.CtlID==IDOK ? RGB(164,164,164) : RGB(104,104,104);
  SelectObject(dc,GetStockObject(DC_BRUSH)); SetDCBrushColor(dc,fill);
  SelectObject(dc,GetStockObject(DC_PEN)); SetDCPenColor(dc,edge);
  const auto r=item.rcItem;
  Rectangle(dc,r.left,r.top,r.right,r.bottom);
  wchar_t label[32]{};
  GetWindowTextW(item.hwndItem,label,int(std::size(label)));
  SelectObject(dc,reinterpret_cast<HFONT>(SendMessageW(item.hwndItem,WM_GETFONT,0,0)));
  SetBkMode(dc,TRANSPARENT);
  SetTextColor(dc,disabled ? GetSysColor(COLOR_GRAYTEXT) : contrast ? GetSysColor(COLOR_BTNTEXT) : RGB(245,245,245));
  auto text=r;
  if (down) OffsetRect(&text,1,1);
  DrawTextW(dc,label,-1,&text,DT_CENTER|DT_SINGLELINE|DT_VCENTER|((item.itemState&ODS_NOACCEL)?DT_HIDEPREFIX:0));
  if ((item.itemState&ODS_FOCUS) && !(item.itemState&ODS_NOFOCUSRECT)) {
    auto focus=r;
    const int inset=std::max(2,MulDiv(3,dpi,96));
    InflateRect(&focus,-inset,-inset); DrawFocusRect(dc,&focus);
  }
  RestoreDC(dc,saved);
}

void restoreOwner(State &state) {
  if (state.ownerWasEnabled && !state.ownerRestored && IsWindow(state.owner)) {
    EnableWindow(state.owner, TRUE);
    state.ownerRestored = true;
  }
}

void dismiss(HWND window, State &state) {
  bool wasForeground = GetForegroundWindow() == window;
  restoreOwner(state);
  DestroyWindow(window);
  if (wasForeground && state.ownerWasEnabled && IsWindow(state.owner))
    SetActiveWindow(state.owner);
}

std::wstring trimmed(std::wstring value) {
  auto whitespace = [](wchar_t c) { return std::iswspace(c) != 0; };
  auto first = std::find_if_not(value.begin(), value.end(), whitespace);
  if (first == value.end())
    return {};
  auto last = std::find_if_not(value.rbegin(), value.rend(), whitespace).base();
  return {first, last};
}

LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM wp, LPARAM lp) {
  auto state = reinterpret_cast<State *>(GetWindowLongPtrW(window, GWLP_USERDATA));
  if (message == WM_NCCREATE) {
    state = static_cast<State *>(reinterpret_cast<CREATESTRUCTW *>(lp)->lpCreateParams);
    SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
  }
  if (!state)
    return DefWindowProcW(window, message, wp, lp);
  switch (message) {
  case WM_CREATE: {
    auto px = [&](int value) { return MulDiv(value, state->dpi, 96); };
    state->font = CreateFontW(-px(14), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                             L"Segoe UI");
    HINSTANCE instance = reinterpret_cast<CREATESTRUCTW *>(lp)->hInstance;
    HWND label = state->label = CreateWindowW(L"STATIC", L"Paste a media address:", WS_CHILD | WS_VISIBLE, px(20), px(15),
                               px(540), px(25), window, nullptr, instance, nullptr);
    state->edit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, px(20), px(46),
                                  px(540), px(29), window, reinterpret_cast<HMENU>(editId), instance,
                                  nullptr);
    HWND open = CreateWindowW(L"BUTTON", L"Open", WS_CHILD | WS_VISIBLE | WS_TABSTOP | (state->background ? BS_OWNERDRAW : BS_DEFPUSHBUTTON),
                              px(370), px(96), px(90), px(32), window, reinterpret_cast<HMENU>(IDOK),
                              instance, nullptr);
    HWND cancel = CreateWindowW(L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP | (state->background ? BS_OWNERDRAW : BS_PUSHBUTTON), px(470), px(96),
                                px(90), px(32), window, reinterpret_cast<HMENU>(IDCANCEL), instance,
                                nullptr);
    if (!label || !state->edit || !open || !cancel) return -1;
    if (state->background) {
      // The edit frame can use the system theme; push buttons keep their native input and draw in WM_DRAWITEM.
      if (auto ux=LoadLibraryExW(L"uxtheme.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        using SetTheme=HRESULT(WINAPI*)(HWND,LPCWSTR,LPCWSTR);
        if (auto setTheme=reinterpret_cast<SetTheme>(GetProcAddress(ux,"SetWindowTheme")))
          setTheme(state->edit,L"DarkMode_Explorer",nullptr);
        FreeLibrary(ux);
      }
    }
    for (HWND control : {label, state->edit, open, cancel})
      SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(state->font), TRUE);
    SendMessageW(state->edit, EM_SETLIMITTEXT, maximumLength, 0);
    return 0;
  }
  case WM_DPICHANGED: {
    if (!lp || !HIWORD(wp)) return 0;
    state->dpi=HIWORD(wp);
    const auto suggested=*reinterpret_cast<RECT const*>(lp);
    SetWindowPos(window,nullptr,suggested.left,suggested.top,suggested.right-suggested.left,
                 suggested.bottom-suggested.top,SWP_NOZORDER|SWP_NOACTIVATE);
    HFONT font=CreateFontW(-MulDiv(14,state->dpi,96),0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    auto place=[&](HWND control,int x,int y,int width,int height) {
      MoveWindow(control,MulDiv(x,state->dpi,96),MulDiv(y,state->dpi,96),MulDiv(width,state->dpi,96),MulDiv(height,state->dpi,96),TRUE);
      if (font) SendMessageW(control,WM_SETFONT,reinterpret_cast<WPARAM>(font),TRUE);
    };
    place(state->label,20,15,540,25); place(state->edit,20,46,540,29);
    place(GetDlgItem(window,IDOK),370,96,90,32); place(GetDlgItem(window,IDCANCEL),470,96,90,32);
    if (font) { if (state->font) DeleteObject(state->font); state->font=font; }
    return 0;
  }
  case WM_SETTINGCHANGE:
  case WM_SYSCOLORCHANGE:
    state->highContrast=highContrastMode();
    RedrawWindow(window,nullptr,nullptr,RDW_INVALIDATE|RDW_ERASE|RDW_ALLCHILDREN);
    break;
  case WM_DRAWITEM:
    if (lp && state->background && (wp==IDOK || wp==IDCANCEL)) {
      drawButton(*reinterpret_cast<DRAWITEMSTRUCT const*>(lp),state->highContrast,state->dpi);
      return TRUE;
    }
    break;
  case WM_ERASEBKGND:
    if (state->background && !state->highContrast) {
      RECT client{}; GetClientRect(window,&client);
      return FillRect(reinterpret_cast<HDC>(wp),&client,state->background)!=0;
    }
    break;
  case WM_CTLCOLOREDIT:
  case WM_CTLCOLORSTATIC:
    if (state->background && !state->highContrast) {
      auto dc=reinterpret_cast<HDC>(wp);
      SetTextColor(dc,RGB(245,245,245)); SetBkColor(dc,RGB(32,32,32));
      return reinterpret_cast<LRESULT>(state->background);
    }
    break;
  case WM_COMMAND:
    if (LOWORD(wp) == IDOK) {
      int length = std::clamp(GetWindowTextLengthW(state->edit), 0, maximumLength);
      std::wstring value(static_cast<size_t>(length) + 1, L'\0');
      int copied = GetWindowTextW(state->edit, value.data(), length + 1);
      value.resize(std::max(0, copied));
      value = trimmed(std::move(value));
      if (!isNetworkMediaUrl(value)) {
        SetWindowTextW(state->label,L"Enter a valid media address, such as https://example.com/video.mp4.");
        SetFocus(state->edit);
        return 0;
      }
      state->value = std::move(value);
      state->accepted = true;
      dismiss(window, *state);
      return 0;
    }
    if (LOWORD(wp) == IDCANCEL) {
      dismiss(window, *state);
      return 0;
    }
    break;
  case WM_CLOSE:
    dismiss(window, *state);
    return 0;
  case WM_NCDESTROY:
    if (state->font)
      DeleteObject(state->font);
    state->font = nullptr;
    SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    break;
  }
  return DefWindowProcW(window, message, wp, lp);
}
} // namespace

std::wstring chooseMediaUrl(HWND owner,bool dark) {
  HINSTANCE instance = GetModuleHandleW(nullptr);
  WNDCLASSW klass{};
  klass.lpfnWndProc = procedure;
  klass.hInstance = instance;
  klass.lpszClassName = className;
  klass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  klass.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
    return {};
  if (owner && !IsWindow(owner))
    owner = nullptr;
  State state;
  state.owner = owner;
  state.ownerWasEnabled = owner && IsWindowEnabled(owner);
  state.dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
  if (!state.dpi)
    state.dpi = 96;
  DWORD style = WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_CLIPCHILDREN;
  RECT size{0, 0, MulDiv(580, state.dpi, 96), MulDiv(148, state.dpi, 96)};
  AdjustWindowRectExForDpi(&size, style, FALSE, WS_EX_DLGMODALFRAME, state.dpi);
  MONITORINFO monitor{};
  monitor.cbSize = sizeof(monitor);
  if (!GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTOPRIMARY), &monitor) &&
      !SystemParametersInfoW(SPI_GETWORKAREA,0,&monitor.rcWork,0)) return {};
  RECT center = monitor.rcWork;
  if (owner)
    GetWindowRect(owner, &center);
  int width = size.right - size.left, height = size.bottom - size.top;
  int x = (center.left + center.right - width) / 2, y = (center.top + center.bottom - height) / 2;
  x = std::clamp(x, static_cast<int>(monitor.rcWork.left),
                 std::max(static_cast<int>(monitor.rcWork.left), static_cast<int>(monitor.rcWork.right) - width));
  y = std::clamp(y, static_cast<int>(monitor.rcWork.top),
                 std::max(static_cast<int>(monitor.rcWork.top), static_cast<int>(monitor.rcWork.bottom) - height));
  state.highContrast=highContrastMode();
  struct Brush { HBRUSH value{}; ~Brush(){ if (value) DeleteObject(value); } } background;
  if (dark && !state.highContrast)
    state.background=background.value=CreateSolidBrush(RGB(32,32,32));
  HWND window = CreateWindowExW(WS_EX_DLGMODALFRAME, className, L"Open media address", style, x, y, width,
                                 height, owner, nullptr, instance, &state);
  if (!window)
    return {};
  if (state.background) {
    auto dwm=GetModuleHandleW(L"dwmapi.dll");
    auto set=dwm ? reinterpret_cast<decltype(&DwmSetWindowAttribute)>(GetProcAddress(dwm,"DwmSetWindowAttribute")) : nullptr;
    BOOL on=TRUE;
    if (set) set(window,DWMWA_USE_IMMERSIVE_DARK_MODE,&on,sizeof(on));
  }
  bool enableOwner = state.ownerWasEnabled;
  HWND previousFocus = GetFocus();
  if (enableOwner)
    EnableWindow(owner, FALSE);
  ShowWindow(window, SW_SHOW);
  SetFocus(state.edit);
  bool quitReceived = false;
  int quitCode = 0;
  while (IsWindow(window)) {
    MSG message{};
    BOOL result = GetMessageW(&message, nullptr, 0, 0);
    if (result <= 0) {
      quitReceived = result == 0;
      quitCode = static_cast<int>(message.wParam);
      break;
    }
    bool dialogMessage = message.hwnd == window || IsChild(window, message.hwnd);
    if (dialogMessage && message.message == WM_KEYDOWN &&
        (message.wParam == VK_RETURN || message.wParam == VK_ESCAPE)) {
      if (message.lParam & (LPARAM{1}<<30)) continue;
      const bool cancel = message.wParam == VK_ESCAPE || message.hwnd == GetDlgItem(window, IDCANCEL);
      SendMessageW(window, WM_COMMAND, cancel ? IDCANCEL : IDOK, 0);
    } else if (!IsDialogMessageW(window, &message)) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
  }
  bool restoreFocus = GetForegroundWindow() == owner || GetForegroundWindow() == window;
  if (IsWindow(window))
    DestroyWindow(window); // Never leave a callback pointing at the stack State.
  restoreOwner(state);
  if (!quitReceived && restoreFocus && IsWindow(previousFocus))
    SetFocus(previousFocus);
  if (quitReceived)
    PostQuitMessage(quitCode);
  return !quitReceived && state.accepted ? state.value : std::wstring{};
}
} // namespace media
