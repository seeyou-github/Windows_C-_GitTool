#include "MainWindow.h"

#include "DarkTheme.h"
#include "ResourceIds.h"

#include <commctrl.h>
#include <gdiplus.h>
#include <objidl.h>
#include <richedit.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#include <windowsx.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <unordered_map>
#include <cwctype>

namespace {

constexpr wchar_t kMainWindowClass[] = L"GitVisualToolMainWindow";
constexpr wchar_t kDarkScrollBarClass[] = L"GitVisualToolDarkScrollBar";
constexpr wchar_t kCommitDetailWindowClass[] = L"GitVisualToolCommitDetailWindow";
constexpr wchar_t kDiffContentWindowClass[] = L"GitVisualToolDiffContentWindow";
constexpr wchar_t kCommitComposeWindowClass[] = L"GitVisualToolCommitComposeWindow";
constexpr wchar_t kRevertConflictWindowClass[] = L"GitVisualToolRevertConflictWindow";
constexpr wchar_t kRevertMessageWindowClass[] = L"GitVisualToolRevertMessageWindow";
constexpr wchar_t kSquashComposeWindowClass[] = L"GitVisualToolSquashComposeWindow";
constexpr wchar_t kCloneWindowClass[] = L"GitVisualToolCloneWindow";
constexpr wchar_t kDeleteBranchWindowClass[] = L"GitVisualToolDeleteBranchWindow";
constexpr wchar_t kConfirmWindowClass[] = L"GitVisualToolConfirmWindow";
constexpr UINT WM_APP_GIT_COMMAND_DONE = WM_APP + 1;
constexpr UINT WM_APP_COMMITS_REFRESH_DONE = WM_APP + 2;
constexpr UINT WM_APP_GIT_COMMAND_OUTPUT = WM_APP + 3;
constexpr UINT WM_APP_INITIAL_REFRESH = WM_APP + 4;
constexpr UINT WM_APP_INITIALIZE_UI = WM_APP + 5;
constexpr UINT WM_APP_RENDER_DIFF_CONTENT = WM_APP + 6;
constexpr UINT WM_APP_DIFF_ROWS_READY = WM_APP + 7;
constexpr UINT WM_APP_DIFF_CONTENT_READY = WM_APP + 8;
constexpr UINT_PTR kLogFlushTimerId = 1;
constexpr UINT_PTR kCommitSearchAnimTimerId = 2;
constexpr UINT_PTR kCommitSearchDebounceTimerId = 3;
constexpr UINT_PTR kCommitPagerLoadingTimerId = 4;
constexpr int kCommitPagerLoadingTimerMs = 80;
constexpr int kCommitPagerSpinnerLeft = 28;
constexpr int kCommitSearchBarHeight = 34;
constexpr int kCommitSearchAnimStep = 6;
constexpr int kCommitSearchDebounceMs = 300;
constexpr int kToolbarHeight = 58;
constexpr int kPadding = 12;
constexpr int kLeftPanelWidth = 380;
constexpr int kLogHeight = 220;
constexpr int kMinWindowWidth = 1231;
constexpr int kMinWindowHeight = 820;
constexpr int kLogScrollBarWidth = 14;
constexpr int kStatusBarHeight = 32;
constexpr size_t kMaxLogChars = 200000;
constexpr size_t kLogTrimTargetChars = 150000;
constexpr int kCommitPageSize = 50;
constexpr int kPagerActionNext = 1;
constexpr int kPagerActionLast = 2;
constexpr int kCommitPageToLast = -2;
constexpr int kCommitPagerHeight = 30;
constexpr int kCommitPagerGap = 4;
constexpr int kCommitPagerItemGap = 6;
constexpr int kCommitPagerComboWidth = 96;
constexpr UINT_PTR kPagerComboSubclassId = 101;
constexpr UINT_PTR kPagerPopupSubclassId = 102;
constexpr UINT_PTR kPagerBarSubclassId = 103;
constexpr UINT_PTR kCommitSearchEditSubclassId = 104;
HFONT g_menuFont = nullptr;
constexpr COLORREF kMenuBackground = RGB(242, 242, 242);
constexpr COLORREF kMenuHoverBackground = RGB(228, 228, 228);
constexpr COLORREF kMenuText = RGB(40, 40, 40);
constexpr COLORREF kLogDefaultText = RGB(170, 176, 184);
std::unique_ptr<Gdiplus::Bitmap> g_githubBitmap;
HICON g_githubIcon = nullptr;

std::wstring SelectFolderLegacy(HWND owner, const std::wstring& title) {
    BROWSEINFOW info{};
    info.hwndOwner = owner;
    info.lpszTitle = title.c_str();
    info.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;

    PIDLIST_ABSOLUTE itemId = SHBrowseForFolderW(&info);
    if (itemId == nullptr) {
        return L"";
    }

    wchar_t pathBuffer[MAX_PATH] = {};
    SHGetPathFromIDListW(itemId, pathBuffer);
    CoTaskMemFree(itemId);
    return pathBuffer;
}

std::wstring SelectFolderModern(HWND owner, const std::wstring& title,
                                const std::wstring& initialPath = L"") {
    IFileOpenDialog* dialog = nullptr;
    HRESULT result = CoCreateInstance(
        CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(result) || dialog == nullptr) {
        return SelectFolderLegacy(owner, title);
    }

    dialog->SetTitle(title.c_str());

    DWORD options = 0;
    result = dialog->GetOptions(&options);
    if (SUCCEEDED(result)) {
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }

    if (!initialPath.empty()) {
        IShellItem* initialFolder = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(initialPath.c_str(), nullptr, IID_PPV_ARGS(&initialFolder))) &&
            initialFolder != nullptr) {
            dialog->SetFolder(initialFolder);
            initialFolder->Release();
        }
    }

    std::wstring selectedPath;
    result = dialog->Show(owner);
    if (SUCCEEDED(result)) {
        IShellItem* selectedItem = nullptr;
        if (SUCCEEDED(dialog->GetResult(&selectedItem)) && selectedItem != nullptr) {
            PWSTR fileSystemPath = nullptr;
            if (SUCCEEDED(selectedItem->GetDisplayName(SIGDN_FILESYSPATH, &fileSystemPath)) &&
                fileSystemPath != nullptr) {
                selectedPath = fileSystemPath;
                CoTaskMemFree(fileSystemPath);
            }
            selectedItem->Release();
        }
    }

    dialog->Release();
    return selectedPath;
}

int CompareStringsIgnoreCase(const std::wstring& left, const std::wstring& right) {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) - CSTR_EQUAL;
}

std::wstring BaseNameFromPath(const std::wstring& path);

std::vector<std::wstring> BuildSortedProjectList(const std::vector<std::wstring>& projects,
                                                 ProjectSortMode sortMode) {
    std::vector<std::wstring> sorted = projects;
    if (sortMode == ProjectSortMode::Name) {
        std::stable_sort(sorted.begin(), sorted.end(), [](const std::wstring& left, const std::wstring& right) {
            const std::wstring leftName = BaseNameFromPath(left);
            const std::wstring rightName = BaseNameFromPath(right);
            const int byName = CompareStringsIgnoreCase(leftName, rightName);
            if (byName != 0) {
                return byName < 0;
            }
            return CompareStringsIgnoreCase(left, right) < 0;
        });
    }
    return sorted;
}

void PaintMainWindowBackground(HDC dc, const RECT& rect, bool paintedStatusVisible,
                               const RECT& statusTextRect, const std::wstring& paintedStatusText,
                               HFONT uiFont) {
    FillRect(dc, &rect, DarkTheme::WindowBrush());

    RECT leftRect{0, 0, kLeftPanelWidth + kPadding, rect.bottom};
    FillRect(dc, &leftRect, DarkTheme::PanelBrush());

    HPEN pen = CreatePen(PS_SOLID, 1, DarkTheme::BorderColor());
    HGDIOBJ oldPen = SelectObject(dc, pen);
    MoveToEx(dc, kLeftPanelWidth + kPadding, 0, nullptr);
    LineTo(dc, kLeftPanelWidth + kPadding, rect.bottom);
    SelectObject(dc, oldPen);
    DeleteObject(pen);

    if (paintedStatusVisible) {
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, DarkTheme::TextColor());
        HGDIOBJ oldFont = nullptr;
        if (uiFont != nullptr) {
            oldFont = SelectObject(dc, uiFont);
        }
        RECT textRect = statusTextRect;
        DrawTextW(dc, paintedStatusText.c_str(), -1, &textRect,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (oldFont != nullptr) {
            SelectObject(dc, oldFont);
        }
    }
}

darkui::Theme BuildDarkUiTheme(int fontHeight = -18, bool monospace = false) {
    darkui::Theme theme;
    theme.background = DarkTheme::WindowBackground();
    theme.panel = DarkTheme::PanelBackground();
    theme.button = DarkTheme::ControlBackground();
    theme.buttonHover = DarkTheme::AccentBackground();
    theme.buttonHot = DarkTheme::AccentBackground();
    theme.buttonDisabled = RGB(52, 56, 64);
    theme.buttonDisabledText = RGB(124, 130, 140);
    theme.border = DarkTheme::BorderColor();
    theme.text = DarkTheme::TextColor();
    theme.mutedText = RGB(156, 164, 174);
    theme.arrow = RGB(156, 164, 174);
    theme.popupItem = DarkTheme::ControlBackground();
    theme.popupItemHot = DarkTheme::AccentBackground();
    theme.popupAccentItem = DarkTheme::AccentBackground();
    theme.popupAccentItemHot = RGB(82, 90, 104);
    theme.editBackground = DarkTheme::ControlBackground();
    theme.editText = DarkTheme::TextColor();
    theme.editPlaceholder = RGB(142, 149, 160);
    theme.tableBackground = DarkTheme::ControlBackground();
    theme.tableText = DarkTheme::TextColor();
    theme.tableHeaderBackground = DarkTheme::PanelBackground();
    theme.tableHeaderText = DarkTheme::TextColor();
    theme.tableGrid = DarkTheme::BorderColor();
    theme.progressBackground = DarkTheme::WindowBackground();
    theme.progressTrack = DarkTheme::ControlBackground();
    theme.progressFill = RGB(76, 175, 80);
    theme.progressText = DarkTheme::TextColor();
    theme.scrollBarBackground = DarkTheme::WindowBackground();
    theme.scrollBarTrack = RGB(33, 36, 42);
    theme.scrollBarThumb = RGB(82, 90, 102);
    theme.scrollBarThumbHot = RGB(100, 108, 122);
    theme.uiFont.height = fontHeight;
    theme.uiFont.family = monospace ? L"Consolas" : L"Segoe UI";
    theme.uiFont.monospace = monospace;
    theme.scrollBarThickness = kLogScrollBarWidth;
    return theme;
}

darkui::Theme BuildToolbarTheme() {
    darkui::Theme theme = BuildDarkUiTheme(-22);
    theme.toolbarHeight = 54;
    theme.itemHeight = (theme.itemHeight * 3) / 2;
    theme.textPadding = 6;
    theme.toolbarItem = RGB(46, 50, 58);
    theme.toolbarItemHot = RGB(58, 64, 74);
    theme.toolbarItemActive = RGB(72, 80, 92);
    return theme;
}

darkui::Theme BuildDangerButtonTheme() {
    darkui::Theme theme = BuildDarkUiTheme();
    theme.button = RGB(92, 34, 38);
    theme.buttonHover = RGB(120, 42, 47);
    theme.buttonHot = RGB(146, 52, 58);
    theme.buttonDisabled = RGB(66, 40, 42);
    theme.buttonDisabledText = RGB(132, 118, 120);
    return theme;
}

bool TryParseGitProgressLine(const std::wstring& rawLine, int* percent, std::wstring* label) {
    std::wstring line = rawLine;
    const wchar_t* whitespace = L" \t\r\n";
    const size_t begin = line.find_first_not_of(whitespace);
    if (begin == std::wstring::npos) {
        return false;
    }
    const size_t end = line.find_last_not_of(whitespace);
    line = line.substr(begin, end - begin + 1);
    if (line.empty()) {
        return false;
    }

    const std::wstring prefixes[] = {
        L"Receiving objects:",
        L"Resolving deltas:",
        L"Compressing objects:",
        L"Writing objects:"
    };

    bool matched = false;
    for (const auto& prefix : prefixes) {
        if (line.size() >= prefix.size() &&
            std::equal(prefix.begin(), prefix.end(), line.begin())) {
            if (label != nullptr) {
                *label = prefix.substr(0, prefix.size() - 1);
            }
            matched = true;
            break;
        }
    }
    if (!matched) {
        return false;
    }

    const size_t percentPos = line.find(L'%');
    if (percentPos == std::wstring::npos) {
        return false;
    }

    size_t numberEnd = percentPos;
    size_t numberBegin = numberEnd;
    while (numberBegin > 0 && iswdigit(line[numberBegin - 1])) {
        --numberBegin;
    }
    if (numberBegin == numberEnd) {
        return false;
    }

    const int value = _wtoi(line.substr(numberBegin, numberEnd - numberBegin).c_str());
    if (percent != nullptr) {
        *percent = std::clamp(value, 0, 100);
    }
    return true;
}

std::wstring LowercaseCopy(const std::wstring& value) {
    std::wstring result = value;
    std::transform(result.begin(), result.end(), result.begin(), towlower);
    return result;
}

std::wstring Trim(const std::wstring& value) {
    const wchar_t* whitespace = L" \t\r\n";
    const size_t begin = value.find_first_not_of(whitespace);
    if (begin == std::wstring::npos) {
        return L"";
    }
    const size_t end = value.find_last_not_of(whitespace);
    return value.substr(begin, end - begin + 1);
}

std::wstring BaseNameFromPath(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

bool StartsWith(const std::wstring& value, const std::wstring& prefix) {
    return value.size() >= prefix.size() &&
           std::equal(prefix.begin(), prefix.end(), value.begin());
}

std::wstring NormalizeGitHubRemoteUrl(const std::wstring& remoteUrl) {
    std::wstring url = Trim(remoteUrl);
    if (url.empty()) {
        return L"";
    }

    const std::wstring suffix = L".git";
    if (url.size() > suffix.size() &&
        url.compare(url.size() - suffix.size(), suffix.size(), suffix) == 0) {
        url.erase(url.size() - suffix.size());
    }

    std::wstring pathPart;
    if (StartsWith(url, L"git@github.com:")) {
        pathPart = url.substr(15);
    } else if (StartsWith(url, L"ssh://git@github.com/")) {
        pathPart = url.substr(21);
    } else if (StartsWith(url, L"https://github.com/")) {
        pathPart = url.substr(19);
    } else if (StartsWith(url, L"http://github.com/")) {
        pathPart = url.substr(18);
    } else {
        return L"";
    }

    while (!pathPart.empty() && (pathPart.front() == L'/' || pathPart.front() == L'\\')) {
        pathPart.erase(pathPart.begin());
    }
    if (pathPart.empty()) {
        return L"";
    }
    return L"https://github.com/" + pathPart;
}

std::wstring DeriveRepositoryNameFromUrl(const std::wstring& remoteUrl) {
    std::wstring value = Trim(remoteUrl);
    if (value.empty()) {
        return L"";
    }
    while (!value.empty() && (value.back() == L'/' || value.back() == L'\\')) {
        value.pop_back();
    }
    const size_t pos = value.find_last_of(L"/:");
    std::wstring name = pos == std::wstring::npos ? value : value.substr(pos + 1);
    const std::wstring suffix = L".git";
    if (name.size() > suffix.size() &&
        name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
        name.erase(name.size() - suffix.size());
    }
    return name;
}

std::wstring BuildGitCommandText(const std::vector<std::wstring>& args) {
    std::wstring text = L"git";
    for (const auto& arg : args) {
        text += L" ";
        text += arg;
    }
    return text;
}

std::wstring NormalizeCloneRepositoryInput(const std::wstring& rawInput) {
    std::wstring value = Trim(rawInput);
    if (value.empty()) {
        return L"";
    }

    const std::wstring gitClonePrefix = L"git clone ";
    if (value.size() >= gitClonePrefix.size()) {
        std::wstring lower = value;
        std::transform(lower.begin(), lower.end(), lower.begin(), towlower);
        if (lower.compare(0, gitClonePrefix.size(), gitClonePrefix) == 0) {
            value = Trim(value.substr(gitClonePrefix.size()));
        }
    }

    std::wstringstream stream(value);
    std::vector<std::wstring> tokens;
    std::wstring token;
    while (stream >> token) {
        tokens.push_back(token);
    }

    if (tokens.empty()) {
        return L"";
    }

    if (tokens.size() == 1) {
        return tokens.front();
    }

    size_t index = 0;
    if (_wcsicmp(tokens[0].c_str(), L"git") == 0) {
        ++index;
    }
    if (index < tokens.size() && _wcsicmp(tokens[index].c_str(), L"clone") == 0) {
        ++index;
    }
    while (index < tokens.size() && !tokens[index].empty() && tokens[index][0] == L'-') {
        ++index;
    }

    return index < tokens.size() ? tokens[index] : tokens.back();
}

Gdiplus::Bitmap* GetGitHubBitmap() {
    if (!g_githubBitmap) {
        HRSRC resource = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_GITHUB_IMAGE), RT_RCDATA);
        if (resource == nullptr) {
            return nullptr;
        }
        HGLOBAL loaded = LoadResource(nullptr, resource);
        if (loaded == nullptr) {
            return nullptr;
        }
        const DWORD size = SizeofResource(nullptr, resource);
        const void* data = LockResource(loaded);
        if (data == nullptr || size == 0) {
            return nullptr;
        }

        HGLOBAL buffer = GlobalAlloc(GMEM_MOVEABLE, size);
        if (buffer == nullptr) {
            return nullptr;
        }
        void* memory = GlobalLock(buffer);
        if (memory == nullptr) {
            GlobalFree(buffer);
            return nullptr;
        }
        CopyMemory(memory, data, size);
        GlobalUnlock(buffer);

        IStream* stream = nullptr;
        if (CreateStreamOnHGlobal(buffer, TRUE, &stream) != S_OK || stream == nullptr) {
            GlobalFree(buffer);
            return nullptr;
        }

        std::unique_ptr<Gdiplus::Bitmap> bitmap(Gdiplus::Bitmap::FromStream(stream));
        stream->Release();
        if (bitmap && bitmap->GetLastStatus() == Gdiplus::Ok) {
            g_githubBitmap = std::move(bitmap);
        }
    }
    return g_githubBitmap.get();
}

HICON GetGitHubIcon() {
    if (g_githubIcon == nullptr) {
        if (auto* bitmap = GetGitHubBitmap(); bitmap != nullptr) {
            bitmap->GetHICON(&g_githubIcon);
        }
    }
    return g_githubIcon;
}

std::unique_ptr<Gdiplus::Bitmap> g_searchBitmap;
HICON g_searchIcon = nullptr;

// Draws the toolbar search (magnifier) icon at runtime so it keeps the same
// style and color as the toolbar text without needing an image resource.
HICON GetSearchIcon() {
    if (g_searchIcon == nullptr) {
        auto bitmap = std::make_unique<Gdiplus::Bitmap>(32, 32, PixelFormat32bppARGB);
        Gdiplus::Graphics graphics(bitmap.get());
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Pen pen(Gdiplus::Color(255, 210, 214, 220), 2.8f);
        pen.SetStartCap(Gdiplus::LineCapRound);
        pen.SetEndCap(Gdiplus::LineCapRound);
        graphics.DrawEllipse(&pen, 5.5f, 5.5f, 13.0f, 13.0f);
        graphics.DrawLine(&pen, 17.0f, 17.0f, 25.5f, 25.5f);
        bitmap->GetHICON(&g_searchIcon);
        g_searchBitmap = std::move(bitmap);
    }
    return g_searchIcon;
}

void ReleaseSharedGdiPlusResources() {
    if (g_githubIcon != nullptr) {
        DestroyIcon(g_githubIcon);
        g_githubIcon = nullptr;
    }
    g_githubBitmap.reset();
    if (g_searchIcon != nullptr) {
        DestroyIcon(g_searchIcon);
        g_searchIcon = nullptr;
    }
    g_searchBitmap.reset();
}

COLORREF MapAnsiColor(int code, COLORREF fallback) {
    switch (code) {
    case 30: return RGB(80, 80, 80);
    case 31: return RGB(220, 95, 95);
    case 32: return RGB(120, 200, 120);
    case 33: return RGB(220, 190, 110);
    case 34: return RGB(110, 160, 240);
    case 35: return RGB(200, 130, 220);
    case 36: return RGB(100, 200, 210);
    case 37: return RGB(220, 220, 220);
    case 90: return RGB(120, 120, 120);
    case 91: return RGB(255, 120, 120);
    case 92: return RGB(140, 230, 140);
    case 93: return RGB(240, 210, 120);
    case 94: return RGB(130, 180, 255);
    case 95: return RGB(225, 160, 255);
    case 96: return RGB(130, 220, 230);
    case 97: return RGB(245, 245, 245);
    default: return fallback;
    }
}

void SetListViewColumn(HWND listView, int index, int width, const std::wstring& text) {
    LVCOLUMNW column{};
    column.mask = LVCF_WIDTH | LVCF_TEXT | LVCF_SUBITEM;
    column.cx = width;
    column.pszText = const_cast<LPWSTR>(text.c_str());
    column.iSubItem = index;
    ListView_InsertColumn(listView, index, &column);
}

void FreeProjectListItemData(HWND listView) {
    const int count = ListView_GetItemCount(listView);
    for (int i = 0; i < count; ++i) {
        LVITEMW item{};
        item.mask = LVIF_PARAM;
        item.iItem = i;
        if (ListView_GetItem(listView, &item) && item.lParam != 0) {
            delete reinterpret_cast<std::wstring*>(item.lParam);
        }
    }
}

bool IsOwnerDrawButtonId(UINT id) {
    return id == IDC_BTN_ADD_FOLDER ||
           id == IDC_BTN_CLONE ||
           id == IDC_BTN_SORT_NAME ||
           id == IDC_BTN_SORT_ADDED ||
           id == IDC_BTN_STATUS ||
           id == IDC_BTN_COMMIT ||
           id == IDC_BTN_PUSH ||
           id == IDC_BTN_PULL ||
           id == IDC_BTN_FETCH ||
           id == IDC_BTN_BRANCH ||
           id == IDC_BTN_REMOTE ||
           id == IDC_BTN_OTHER ||
           id == IDC_BTN_OPEN_GITHUB ||
           id == IDC_BTN_STOP;
}

void DrawOwnerDrawButton(const DRAWITEMSTRUCT* dis) {
    RECT rect = dis->rcItem;
    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    COLORREF background = DarkTheme::ControlBackground();
    if (disabled) {
        background = DarkTheme::PanelBackground();
    } else if ((dis->itemState & ODS_SELECTED) != 0) {
        background = DarkTheme::AccentBackground();
    }

    HBRUSH brush = CreateSolidBrush(background);
    FillRect(dis->hDC, &rect, brush);
    DeleteObject(brush);

    HPEN pen = CreatePen(PS_SOLID, 1, DarkTheme::BorderColor());
    HGDIOBJ oldPen = SelectObject(dis->hDC, pen);
    HGDIOBJ oldBrush = SelectObject(dis->hDC, GetStockObject(HOLLOW_BRUSH));
    Rectangle(dis->hDC, rect.left, rect.top, rect.right, rect.bottom);
    SelectObject(dis->hDC, oldBrush);
    SelectObject(dis->hDC, oldPen);
    DeleteObject(pen);

    if (dis->CtlID == IDC_BTN_OPEN_GITHUB) {
        if (auto* bitmap = GetGitHubBitmap(); bitmap != nullptr) {
            Gdiplus::Graphics graphics(dis->hDC);
            graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
            const int buttonHeight = rect.bottom - rect.top;
            const int iconSize = std::max(1, buttonHeight - 2);
            const int x = rect.left + ((rect.right - rect.left) - iconSize) / 2;
            const int y = rect.top + ((rect.bottom - rect.top) - iconSize) / 2;
            graphics.DrawImage(bitmap, x, y, iconSize, iconSize);
        }
        return;
    }

    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, disabled ? RGB(112, 118, 126) : DarkTheme::TextColor());

    wchar_t text[256] = {};
    GetWindowTextW(dis->hwndItem, text, 256);
    DrawTextW(dis->hDC, text, -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void DrawDangerMenuItem(const DRAWITEMSTRUCT* dis) {
    RECT rect = dis->rcItem;
    COLORREF background = (dis->itemState & ODS_SELECTED) ? kMenuHoverBackground : kMenuBackground;
    HBRUSH brush = CreateSolidBrush(background);
    FillRect(dis->hDC, &rect, brush);
    DeleteObject(brush);

    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, RGB(190, 48, 48));
    HGDIOBJ oldFont = nullptr;
    if (g_menuFont != nullptr) {
        oldFont = SelectObject(dis->hDC, g_menuFont);
    }

    MENUITEMINFOW menuInfo{};
    menuInfo.cbSize = sizeof(menuInfo);
    menuInfo.fMask = MIIM_STRING;
    wchar_t text[128] = {};
    menuInfo.dwTypeData = text;
    menuInfo.cch = static_cast<UINT>(std::size(text));
    GetMenuItemInfoW(reinterpret_cast<HMENU>(dis->hwndItem), dis->itemID, FALSE, &menuInfo);

    rect.left += 18;
    rect.top += 6;
    rect.right -= 18;
    rect.bottom -= 6;
    DrawTextW(dis->hDC, text, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    if (oldFont != nullptr) {
        SelectObject(dis->hDC, oldFont);
    }
}

void DrawNormalMenuItem(const DRAWITEMSTRUCT* dis) {
    RECT rect = dis->rcItem;
    COLORREF background = (dis->itemState & ODS_SELECTED) ? kMenuHoverBackground : kMenuBackground;
    HBRUSH brush = CreateSolidBrush(background);
    FillRect(dis->hDC, &rect, brush);
    DeleteObject(brush);

    SetBkMode(dis->hDC, TRANSPARENT);
    SetTextColor(dis->hDC, kMenuText);
    HGDIOBJ oldFont = nullptr;
    if (g_menuFont != nullptr) {
        oldFont = SelectObject(dis->hDC, g_menuFont);
    }

    MENUITEMINFOW menuInfo{};
    menuInfo.cbSize = sizeof(menuInfo);
    menuInfo.fMask = MIIM_STRING;
    wchar_t text[128] = {};
    menuInfo.dwTypeData = text;
    menuInfo.cch = static_cast<UINT>(std::size(text));
    GetMenuItemInfoW(reinterpret_cast<HMENU>(dis->hwndItem), dis->itemID, FALSE, &menuInfo);

    rect.left += 18;
    rect.top += 6;
    rect.right -= 18;
    rect.bottom -= 6;
    DrawTextW(dis->hDC, text, -1, &rect, DT_SINGLELINE | DT_VCENTER | DT_LEFT);
    if (oldFont != nullptr) {
        SelectObject(dis->hDC, oldFont);
    }
}

void InsertOwnerDrawMenuItem(HMENU menu, UINT id, const wchar_t* text, UINT position) {
    MENUITEMINFOW item{};
    item.cbSize = sizeof(item);
    item.fMask = MIIM_ID | MIIM_FTYPE | MIIM_STRING;
    item.fType = MFT_OWNERDRAW;
    item.wID = id;
    item.dwTypeData = const_cast<LPWSTR>(text);
    InsertMenuItemW(menu, position, TRUE, &item);
}

int GetVisibleLogLines(HWND edit, HFONT font) {
    RECT rect{};
    GetClientRect(edit, &rect);
    HDC dc = GetDC(edit);
    HGDIOBJ oldFont = SelectObject(dc, font);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, oldFont);
    ReleaseDC(edit, dc);
    const int clientHeight = static_cast<int>(rect.bottom - rect.top);
    const int lineHeight = std::max(1, static_cast<int>(tm.tmHeight));
    return std::max(1, clientHeight / lineHeight);
}

std::string WideToUtf8(const std::wstring& text) {
    if (text.empty()) {
        return {};
    }

    const int size = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), utf8.data(), size, nullptr, nullptr);
    return utf8;
}

bool WriteUtf8TextFile(const std::wstring& filePath, const std::wstring& text) {
    std::ofstream output(filePath.c_str(), std::ios::binary | std::ios::trunc);
    if (!output.is_open()) {
        return false;
    }
    const std::string utf8 = WideToUtf8(text);
    output.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    return output.good();
}

void AddListViewRowsPadding(HWND listView, int count) {
    if (count <= 0) {
        return;
    }

    LVITEMW item{};
    item.mask = LVIF_TEXT;
    item.iSubItem = 0;
    item.pszText = const_cast<LPWSTR>(L" ");

    const int startIndex = ListView_GetItemCount(listView);
    for (int i = 0; i < count; ++i) {
        item.iItem = startIndex + i;
        ListView_InsertItem(listView, &item);
    }
    ListView_DeleteItem(listView, startIndex);
}

struct PromptDialogState {
    std::wstring title;
    std::wstring prompt;
    std::wstring text;
    bool multiline = false;
    bool accepted = false;
    WNDPROC editProc = nullptr;
};

struct AsyncGitCommandState {
    HWND hwnd = nullptr;
    std::wstring repoPath;
    std::vector<std::vector<std::wstring>> preCommands;
    std::vector<std::wstring> args;
    bool refreshCommitsAfter = true;
    std::wstring cleanupFilePath;
    std::vector<std::wstring> extraCleanupFilePaths;
    std::wstring postSuccessProjectPath;
    HANDLE cancelEvent = nullptr;
    GitCommandResult result;
};

void DeleteCleanupFiles(
    const std::wstring& primary,
    const std::vector<std::wstring>& extras) {
    if (!primary.empty()) {
        DeleteFileW(primary.c_str());
    }
    for (const std::wstring& path : extras) {
        if (!path.empty()) {
            DeleteFileW(path.c_str());
        }
    }
}

struct AsyncGitOutputState {
    std::wstring text;
};

struct AsyncCommitRefreshState {
    HWND hwnd = nullptr;
    std::wstring repoPath;
    int limit = 50;
    int pageAfterLoad = -1;
    unsigned long long token = 0;
    HANDLE cancelEvent = nullptr;
    std::vector<CommitInfo> previousCommits;
    std::vector<CommitInfo> commits;
};

struct DiffDisplayLine;
struct DiffRenderResult;

struct DiffContentWindowState {
    std::wstring title;
    std::wstring beforeTitle;
    std::wstring afterTitle;
    std::wstring repoPath;
    std::wstring beforeRevision;
    std::wstring afterRevision;
    std::wstring beforePath;
    std::wstring afterPath;
    std::wstring cacheCommitHash;
    std::wstring cacheDiffKey;
    std::wstring beforeContent;
    std::wstring afterContent;
    HWND beforeLabel = nullptr;
    HWND afterLabel = nullptr;
    HWND toggleButton = nullptr;
    HWND beforeEdit = nullptr;
    HWND afterEdit = nullptr;
    HFONT uiFont = nullptr;
    HFONT codeFont = nullptr;
    WNDPROC beforeEditProc = nullptr;
    WNDPROC afterEditProc = nullptr;
    CacheDatabase* cacheDatabase = nullptr;
    std::vector<DiffDisplayLine> allRows;
    std::vector<DiffDisplayLine> hiddenRows;
    bool hideSame = false;
    bool syncingScroll = false;
    bool afterUsesWorkingTree = false;
    bool contentLoaded = false;
    bool allRowsReady = false;
    bool hiddenRowsReady = false;
    unsigned long long loadToken = 0;
    unsigned long long renderToken = 0;
    size_t renderIndex = 0;
    DiffRenderResult* activeRender = nullptr;
};

struct CommitDetailWindowState {
    CacheDatabase* cacheDatabase = nullptr;
    std::wstring repoPath;
    std::wstring commitHash;
    std::wstring title;
    std::wstring summary;
    std::vector<CommitFileDiff> diffs;
    HWND summaryEdit = nullptr;
    HWND fileList = nullptr;
    HFONT uiFont = nullptr;
    HFONT codeFont = nullptr;
};

struct CommitComposeWindowState {
    HWND parent = nullptr;
    std::wstring title;
    std::wstring repoPath;
    std::wstring message;
    std::vector<CommitFileDiff> diffs;
    std::vector<bool> checked;
    std::vector<std::wstring> selectedPaths;
    std::vector<std::wstring> selectedCommitPaths;
    HWND fileList = nullptr;
    HWND selectAllButton = nullptr;
    HWND messageEdit = nullptr;
    HWND resetButton = nullptr;
    HWND okButton = nullptr;
    HWND cancelButton = nullptr;
    darkui::Button selectAllButtonControl;
    darkui::Button resetButtonControl;
    darkui::Button okButtonControl;
    darkui::Button cancelButtonControl;
    HWND hintLabel = nullptr;
    HWND messageLabel = nullptr;
    HFONT uiFont = nullptr;
    HFONT codeFont = nullptr;
    WNDPROC editProc = nullptr;
    bool initializingChecks = false;
    bool selectAllActive = false;
    bool accepted = false;
};

struct RevertConflictWindowState {
    HWND parent = nullptr;
    std::wstring repoPath;
    std::wstring commitHash;
    std::vector<GitConflictFile> files;
    size_t selectedIndex = 0;
    HWND fileList = nullptr;
    HWND oldLabel = nullptr;
    HWND resultLabel = nullptr;
    HWND newLabel = nullptr;
    HWND oldEdit = nullptr;
    HWND resultEdit = nullptr;
    HWND newEdit = nullptr;
    HWND continueButton = nullptr;
    HWND abortButton = nullptr;
    HWND refreshButton = nullptr;
    darkui::Button continueButtonControl;
    darkui::Button abortButtonControl;
    darkui::Button refreshButtonControl;
    HFONT uiFont = nullptr;
    HFONT codeFont = nullptr;
    WNDPROC oldEditProc = nullptr;
    WNDPROC resultEditProc = nullptr;
    WNDPROC newEditProc = nullptr;
    bool syncingScroll = false;
    bool accepted = false;
    bool aborted = false;
};

struct RevertMessageWindowState {
    HWND parent = nullptr;
    std::wstring title;
    std::wstring prompt;
    std::wstring message;
    HWND promptLabel = nullptr;
    HWND messageEdit = nullptr;
    HWND okButton = nullptr;
    HWND cancelButton = nullptr;
    darkui::Button okButtonControl;
    darkui::Button cancelButtonControl;
    HFONT uiFont = nullptr;
    HFONT codeFont = nullptr;
    WNDPROC editProc = nullptr;
    bool accepted = false;
};

struct SquashComposeWindowState {
    HWND parent = nullptr;
    std::wstring title;
    std::wstring repoPath;
    std::wstring message;
    std::vector<CommitInfo> commits;
    std::vector<bool> checked;
    int selectedCount = 0;
    HWND commitList = nullptr;
    HWND selectAllButton = nullptr;
    HWND messageEdit = nullptr;
    HWND okButton = nullptr;
    HWND cancelButton = nullptr;
    darkui::Button selectAllButtonControl;
    darkui::Button okButtonControl;
    darkui::Button cancelButtonControl;
    HWND hintLabel = nullptr;
    HWND messageLabel = nullptr;
    HFONT uiFont = nullptr;
    WNDPROC editProc = nullptr;
    bool accepted = false;
};

struct CloneWindowState {
    HWND parent = nullptr;
    std::wstring title = L"clone";
    std::wstring repoUrl;
    std::wstring targetDirectory;
    darkui::Edit urlEditControl;
    darkui::Edit pathEditControl;
    darkui::Button browseButtonControl;
    darkui::Button okButtonControl;
    darkui::Button cancelButtonControl;
    HWND urlLabel = nullptr;
    HWND urlEdit = nullptr;
    HWND pathLabel = nullptr;
    HWND pathEdit = nullptr;
    HWND browseButton = nullptr;
    HWND okButton = nullptr;
    HWND cancelButton = nullptr;
    HFONT uiFont = nullptr;
    bool accepted = false;
};

struct DeleteBranchWindowState {
    HWND parent = nullptr;
    std::wstring selectedBranch;
    std::vector<std::wstring> branches;
    std::wstring hintText = L"Select a local branch to delete";
    std::wstring actionButtonText = L"Delete";
    darkui::Button deleteButtonControl;
    darkui::Button cancelButtonControl;
    HWND hintLabel = nullptr;
    HWND branchList = nullptr;
    HWND deleteButton = nullptr;
    HWND cancelButton = nullptr;
    HFONT uiFont = nullptr;
    bool accepted = false;
};

struct ConfirmWindowState {
    HWND parent = nullptr;
    std::wstring title;
    std::wstring message;
    darkui::Button confirmButtonControl;
    darkui::Button cancelButtonControl;
    HWND messageLabel = nullptr;
    HWND confirmButton = nullptr;
    HWND cancelButton = nullptr;
    HFONT uiFont = nullptr;
    bool accepted = false;
};

void UpdateCommitComposeOkState(CommitComposeWindowState* state) {
    if (state == nullptr || state->okButton == nullptr) {
        return;
    }
    const bool hasChecked = std::any_of(state->checked.begin(), state->checked.end(), [](bool value) { return value; });
    EnableWindow(state->okButton, hasChecked ? TRUE : FALSE);
}

void UpdateCommitComposeResetState(CommitComposeWindowState* state) {
    if (state == nullptr || state->resetButton == nullptr) {
        return;
    }
    const bool hasChecked = std::any_of(state->checked.begin(), state->checked.end(), [](bool value) { return value; });
    EnableWindow(state->resetButton, hasChecked ? TRUE : FALSE);
}

void UpdateCommitComposeSelectAllButton(CommitComposeWindowState* state) {
    if (state == nullptr || state->selectAllButton == nullptr) {
        return;
    }
    SetWindowTextW(state->selectAllButton, state->selectAllActive ? L"\u53d6\u6d88\u5168\u9009" : L"\u5168\u9009");
}

void UpdateSquashComposeOkState(SquashComposeWindowState* state) {
    if (state == nullptr || state->okButton == nullptr) {
        return;
    }

    int selectedCount = 0;
    bool foundGap = false;
    bool invalidSelection = false;
    for (size_t i = 0; i < state->checked.size(); ++i) {
        if (state->checked[i]) {
            if (foundGap) {
                invalidSelection = true;
                break;
            }
            ++selectedCount;
        } else if (selectedCount > 0) {
            foundGap = true;
        }
    }

    state->selectedCount = invalidSelection ? 0 : selectedCount;
    EnableWindow(state->okButton, (!invalidSelection && selectedCount >= 2) ? TRUE : FALSE);
}

void UpdateSquashComposeMessageFromSelection(SquashComposeWindowState* state) {
    if (state == nullptr || state->messageEdit == nullptr) {
        return;
    }

    std::wstring text;
    bool first = true;
    for (size_t i = 0; i < state->commits.size() && i < state->checked.size(); ++i) {
        if (!state->checked[i]) {
            continue;
        }
        if (!first) {
            text += L"\r\n";
        }
        text += state->commits[i].message;
        first = false;
    }

    state->message = text;
    SetWindowTextW(state->messageEdit, text.c_str());
}

std::wstring BuildSquashCommitLabel(const CommitInfo& commit) {
    std::wstring label = commit.hash;
    label += L"  ";
    label += commit.date;
    label += L"  ";
    label += commit.message;
    return label;
}

std::vector<std::wstring> GetCommitComposeSelectedPaths(const CommitComposeWindowState* state) {
    std::vector<std::wstring> selectedPaths;
    if (state == nullptr) {
        return selectedPaths;
    }

    for (size_t i = 0; i < state->diffs.size() && i < state->checked.size(); ++i) {
        if (!state->checked[i]) {
            continue;
        }

        const CommitFileDiff& diff = state->diffs[i];
        if (diff.status == L'R') {
            if (!diff.oldPath.empty()) {
                selectedPaths.push_back(diff.oldPath);
            }
            if (!diff.newPath.empty() && diff.newPath != diff.oldPath) {
                selectedPaths.push_back(diff.newPath);
            }
            continue;
        }

        const std::wstring& path = diff.status == L'D' ? diff.oldPath : diff.patchPath;
        if (!path.empty()) {
            selectedPaths.push_back(path);
        }
    }
    return selectedPaths;
}

std::vector<std::wstring> GetCommitComposeCommitPaths(const CommitComposeWindowState* state) {
    std::vector<std::wstring> commitPaths;
    if (state == nullptr) {
        return commitPaths;
    }

    for (size_t i = 0; i < state->diffs.size() && i < state->checked.size(); ++i) {
        if (!state->checked[i]) {
            continue;
        }

        const CommitFileDiff& diff = state->diffs[i];
        if (diff.indexStatus == L'A' && diff.workTreeStatus == L'D') {
            continue;
        }
        if (diff.status == L'R') {
            if (!diff.oldPath.empty()) {
                commitPaths.push_back(diff.oldPath);
            }
            if (!diff.newPath.empty() && diff.newPath != diff.oldPath) {
                commitPaths.push_back(diff.newPath);
            }
            continue;
        }

        const std::wstring& path = diff.status == L'D' ? diff.oldPath : diff.patchPath;
        if (!path.empty()) {
            commitPaths.push_back(path);
        }
    }
    return commitPaths;
}

void ReloadCommitComposeFileList(CommitComposeWindowState* state) {
    if (state == nullptr || state->fileList == nullptr) {
        return;
    }

    state->diffs = GitRunner::GetWorkingTreeDiffs(state->repoPath);
    state->checked.assign(state->diffs.size(), true);
    state->selectedPaths.clear();
    state->selectedCommitPaths.clear();
    state->initializingChecks = true;
    ListView_DeleteAllItems(state->fileList);
    for (size_t i = 0; i < state->diffs.size(); ++i) {
        LVITEMW item{};
        item.mask = LVIF_TEXT | LVIF_PARAM;
        item.iItem = static_cast<int>(i);
        std::wstring label;
        label += state->diffs[i].status;
        label += L"  ";
        label += state->diffs[i].path;
        item.pszText = const_cast<LPWSTR>(label.c_str());
        item.lParam = static_cast<LPARAM>(i);
        ListView_InsertItem(state->fileList, &item);
        ListView_SetCheckState(state->fileList, static_cast<int>(i), TRUE);
    }
    state->initializingChecks = false;
    state->selectAllActive = !state->diffs.empty();
    UpdateCommitComposeSelectAllButton(state);
    UpdateCommitComposeOkState(state);
    UpdateCommitComposeResetState(state);
}

constexpr UINT kCommitComposeMenuOpenFolder = 4310;
constexpr UINT kCommitComposeMenuDeleteFile = 4311;

std::wstring GetCommitComposeContextRelativePath(const CommitFileDiff& diff) {
    if (!diff.patchPath.empty()) {
        return diff.patchPath;
    }
    if (diff.status == L'D' && !diff.oldPath.empty()) {
        return diff.oldPath;
    }
    if (!diff.newPath.empty()) {
        return diff.newPath;
    }
    if (!diff.oldPath.empty()) {
        return diff.oldPath;
    }
    return diff.path;
}

std::wstring BuildCommitComposeFullPath(const std::wstring& repoPath, const std::wstring& relativePath) {
    std::wstring relative = relativePath;
    std::replace(relative.begin(), relative.end(), L'/', L'\\');
    std::wstring full = repoPath;
    if (!full.empty() && full.back() != L'\\' && full.back() != L'/') {
        full += L'\\';
    }
    full += relative;
    return full;
}

void OpenCommitComposeContainingFolder(HWND owner, const std::wstring& repoPath, const CommitFileDiff& diff) {
    const std::wstring relative = GetCommitComposeContextRelativePath(diff);
    if (!relative.empty()) {
        const std::wstring full = BuildCommitComposeFullPath(repoPath, relative);
        std::error_code ec;
        if (std::filesystem::exists(full, ec)) {
            std::wstring params = L"/select,\"";
            params += full;
            params += L"\"";
            ShellExecuteW(owner, L"open", L"explorer.exe", params.c_str(), nullptr, SW_SHOWNORMAL);
            return;
        }
        const std::filesystem::path parent = std::filesystem::path(full).parent_path();
        if (!parent.empty()) {
            ShellExecuteW(owner, L"open", parent.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
    }
    if (!repoPath.empty()) {
        ShellExecuteW(owner, L"open", repoPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void DeleteCommitComposeNewFile(HWND owner, CommitComposeWindowState* state, int index) {
    if (state == nullptr || index < 0 || index >= static_cast<int>(state->diffs.size())) {
        return;
    }
    const CommitFileDiff diff = state->diffs[static_cast<size_t>(index)];
    if (diff.status != L'A') {
        return;
    }
    const std::wstring relative = GetCommitComposeContextRelativePath(diff);
    if (relative.empty()) {
        return;
    }
    const std::wstring full = BuildCommitComposeFullPath(state->repoPath, relative);
    std::wstring confirm = L"确定要删除新增文件吗？\r\n\r\n";
    confirm += relative;
    if (MessageBoxW(owner, confirm.c_str(), L"删除文件", MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }

    std::error_code ec;
    const std::filesystem::path target(full);
    if (std::filesystem::exists(target, ec)) {
        if (std::filesystem::is_directory(target, ec)) {
            std::filesystem::remove_all(target, ec);
        } else {
            std::filesystem::remove(target, ec);
        }
        if (ec) {
            MessageBoxW(owner, L"删除文件失败。", L"删除文件", MB_ICONERROR);
            return;
        }
    }

    if (diff.indexStatus == L'A') {
        GitRunner::RunGitCommand(state->repoPath, {L"rm", L"--cached", L"--", relative});
    }

    ReloadCommitComposeFileList(state);
}

void ShowCommitComposeFileContextMenu(HWND hwnd, CommitComposeWindowState* state, LPARAM lParam) {
    if (state == nullptr || state->fileList == nullptr || state->diffs.empty()) {
        return;
    }

    POINT screenPoint{};
    if (lParam == -1) {
        GetCursorPos(&screenPoint);
    } else {
        screenPoint.x = GET_X_LPARAM(lParam);
        screenPoint.y = GET_Y_LPARAM(lParam);
    }

    POINT clientPoint = screenPoint;
    ScreenToClient(state->fileList, &clientPoint);
    LVHITTESTINFO hit{};
    hit.pt = clientPoint;
    const int hitIndex = ListView_HitTest(state->fileList, &hit);
    int index = hitIndex >= 0 ? hitIndex : ListView_GetNextItem(state->fileList, -1, LVNI_SELECTED);
    if (index < 0 || index >= static_cast<int>(state->diffs.size())) {
        return;
    }

    ListView_SetItemState(
        state->fileList, index, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetSelectionMark(state->fileList, index);

    const bool isNewFile = state->diffs[static_cast<size_t>(index)].status == L'A';
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    AppendMenuW(menu, MF_STRING, kCommitComposeMenuOpenFolder, L"打开文件所在文件夹");
    if (isNewFile) {
        AppendMenuW(menu, MF_STRING, kCommitComposeMenuDeleteFile, L"删除此文件");
    }

    const int command = TrackPopupMenu(
        menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPoint.x, screenPoint.y, 0, hwnd, nullptr);
    DestroyMenu(menu);

    if (command == static_cast<int>(kCommitComposeMenuOpenFolder)) {
        OpenCommitComposeContainingFolder(hwnd, state->repoPath, state->diffs[static_cast<size_t>(index)]);
    } else if (command == static_cast<int>(kCommitComposeMenuDeleteFile)) {
        DeleteCommitComposeNewFile(hwnd, state, index);
    }
}

bool ShowDarkConfirmDialog(HWND parent, HINSTANCE instance, HFONT uiFont, const std::wstring& title, const std::wstring& message, const std::wstring& confirmText) {
    auto* state = new ConfirmWindowState();
    state->parent = parent;
    state->title = title;
    state->message = message;
    state->uiFont = uiFont;

    RECT parentRect{};
    GetWindowRect(parent, &parentRect);
    const int width = 460;
    const int height = 190;
    const int x = parentRect.left + ((parentRect.right - parentRect.left) - width) / 2;
    const int y = parentRect.top + ((parentRect.bottom - parentRect.top) - height) / 2;

    EnableWindow(parent, FALSE);
    HWND dialog = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kConfirmWindowClass,
        title.c_str(),
        WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE,
        x, y, width, height,
        nullptr, nullptr, instance, state);
    if (dialog == nullptr) {
        EnableWindow(parent, TRUE);
        delete state;
        return false;
    }

    SetWindowTextW(state->confirmButton, confirmText.c_str());

    MSG msg{};
    while (IsWindow(dialog) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    const bool accepted = state->accepted;
    delete state;
    return accepted;
}

COLORREF GetCommitStatusColor(wchar_t status) {
    switch (status) {
    case L'A':
        return RGB(112, 196, 118);
    case L'D':
        return RGB(136, 142, 153);
    case L'R':
        return RGB(234, 176, 76);
    case L'M':
    default:
        return RGB(224, 108, 117);
    }
}

std::wstring BuildCommitFileLabel(const CommitFileDiff& diff) {
    std::wstring label;
    label += diff.status;
    label += L"  ";
    label += diff.path;
    return label;
}

void ConfigureRichEditColors(HWND edit, HFONT font, COLORREF background, COLORREF textColor) {
    if (edit == nullptr) {
        return;
    }

    SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    SendMessageW(edit, EM_SETBKGNDCOLOR, 0, background);

    CHARFORMAT2W format{};
    format.cbSize = sizeof(format);
    format.dwMask = CFM_COLOR;
    format.crTextColor = textColor;
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_ALL, reinterpret_cast<LPARAM>(&format));
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&format));
}

void ShowDiffWindow(
    HWND owner,
    const std::wstring& title,
    const std::wstring& beforeContent,
    const std::wstring& afterContent,
    HFONT uiFont,
    HFONT codeFont) {
    auto* diffState = new DiffContentWindowState();
    diffState->title = title;
    diffState->beforeTitle = L"Before";
    diffState->afterTitle = L"After";
    diffState->beforeContent = beforeContent.empty() ? L"(empty)" : beforeContent;
    diffState->afterContent = afterContent.empty() ? L"(empty)" : afterContent;
    diffState->contentLoaded = true;
    diffState->uiFont = uiFont;
    diffState->codeFont = codeFont != nullptr ? codeFont : uiFont;

    RECT rc{};
    if (owner != nullptr && IsWindow(owner)) {
        GetWindowRect(owner, &rc);
    } else {
        rc = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }
    const int width = ((rc.right - rc.left) * 9) / 10;
    const int height = ((rc.bottom - rc.top) * 9) / 10;
    const int x = rc.left + ((rc.right - rc.left) - width) / 2;
    const int y = rc.top + ((rc.bottom - rc.top) - height) / 2;
    HWND diffWindow = CreateWindowExW(
        0, kDiffContentWindowClass, diffState->title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_MAXIMIZEBOX | WS_THICKFRAME,
        x, y, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), diffState);
    if (diffWindow == nullptr) {
        delete diffState;
    }
}

void ShowDiffWindowAsync(
    HWND owner,
    const std::wstring& title,
    const std::wstring& repoPath,
    const std::wstring& beforeRevision,
    const std::wstring& beforePath,
    const std::wstring& afterRevision,
    const std::wstring& afterPath,
    bool afterUsesWorkingTree,
    HFONT uiFont,
    HFONT codeFont,
    CacheDatabase* cacheDatabase = nullptr,
    const std::wstring& cacheCommitHash = L"",
    const std::wstring& cacheDiffKey = L"") {
    auto* diffState = new DiffContentWindowState();
    diffState->title = title;
    diffState->beforeTitle = L"Before";
    diffState->afterTitle = L"After";
    diffState->repoPath = repoPath;
    diffState->beforeRevision = beforeRevision;
    diffState->afterRevision = afterRevision;
    diffState->beforePath = beforePath;
    diffState->afterPath = afterPath;
    diffState->afterUsesWorkingTree = afterUsesWorkingTree;
    diffState->cacheDatabase = cacheDatabase;
    diffState->cacheCommitHash = cacheCommitHash;
    diffState->cacheDiffKey = cacheDiffKey;
    diffState->uiFont = uiFont;
    diffState->codeFont = codeFont != nullptr ? codeFont : uiFont;

    RECT rc{};
    if (owner != nullptr && IsWindow(owner)) {
        GetWindowRect(owner, &rc);
    } else {
        rc = RECT{0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
    }
    const int width = ((rc.right - rc.left) * 9) / 10;
    const int height = ((rc.bottom - rc.top) * 9) / 10;
    const int x = rc.left + ((rc.right - rc.left) - width) / 2;
    const int y = rc.top + ((rc.bottom - rc.top) - height) / 2;
    HWND diffWindow = CreateWindowExW(
        0, kDiffContentWindowClass, diffState->title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_MAXIMIZEBOX | WS_THICKFRAME,
        x, y, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), diffState);
    if (diffWindow == nullptr) {
        delete diffState;
    }
}

struct DiffDisplayLine {
    int beforeLineNumber = 0;
    std::wstring beforeText;
    COLORREF beforeTextColor = DarkTheme::TextColor();
    COLORREF beforeBackground = DarkTheme::ControlBackground();
    int afterLineNumber = 0;
    std::wstring afterText;
    COLORREF afterTextColor = DarkTheme::TextColor();
    COLORREF afterBackground = DarkTheme::ControlBackground();
    bool same = false;
    bool placeholder = false;
};

std::vector<std::wstring> SplitTextLines(const std::wstring& text) {
    std::vector<std::wstring> lines;
    std::wstringstream stream(text);
    std::wstring line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == L'\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }
    if (lines.empty() && !text.empty()) {
        lines.push_back(text);
    }
    return lines;
}

void AppendLcsMatchesRange(
    const std::vector<std::wstring>& beforeLines,
    int beforeStart,
    int beforeEnd,
    const std::vector<std::wstring>& afterLines,
    int afterStart,
    int afterEnd,
    std::vector<std::pair<int, int>>& matches) {
    const size_t beforeCount = static_cast<size_t>(std::max(0, beforeEnd - beforeStart));
    const size_t afterCount = static_cast<size_t>(std::max(0, afterEnd - afterStart));
    if (beforeCount == 0 || afterCount == 0) {
        return;
    }

    std::vector<int> table((beforeCount + 1) * (afterCount + 1), 0);
    auto at = [&](size_t i, size_t j) -> int& {
        return table[i * (afterCount + 1) + j];
    };

    for (int i = static_cast<int>(beforeCount) - 1; i >= 0; --i) {
        for (int j = static_cast<int>(afterCount) - 1; j >= 0; --j) {
            if (beforeLines[static_cast<size_t>(beforeStart + i)] ==
                afterLines[static_cast<size_t>(afterStart + j)]) {
                at(static_cast<size_t>(i), static_cast<size_t>(j)) =
                    1 + at(static_cast<size_t>(i + 1), static_cast<size_t>(j + 1));
            } else {
                at(static_cast<size_t>(i), static_cast<size_t>(j)) = std::max(
                    at(static_cast<size_t>(i + 1), static_cast<size_t>(j)),
                    at(static_cast<size_t>(i), static_cast<size_t>(j + 1)));
            }
        }
    }

    size_t i = 0;
    size_t j = 0;
    while (i < beforeCount && j < afterCount) {
        if (beforeLines[static_cast<size_t>(beforeStart) + i] ==
            afterLines[static_cast<size_t>(afterStart) + j]) {
            matches.emplace_back(
                beforeStart + static_cast<int>(i),
                afterStart + static_cast<int>(j));
            ++i;
            ++j;
        } else if (at(i + 1, j) >= at(i, j + 1)) {
            ++i;
        } else {
            ++j;
        }
    }
}

std::vector<std::pair<int, int>> BuildUniqueAnchors(
    const std::vector<std::wstring>& beforeLines,
    int beforeStart,
    int beforeEnd,
    const std::vector<std::wstring>& afterLines,
    int afterStart,
    int afterEnd) {
    struct LineInfo {
        int count = 0;
        int index = -1;
    };

    std::unordered_map<std::wstring, LineInfo> beforeMap;
    std::unordered_map<std::wstring, LineInfo> afterMap;
    beforeMap.reserve(static_cast<size_t>(std::max(0, beforeEnd - beforeStart)));
    afterMap.reserve(static_cast<size_t>(std::max(0, afterEnd - afterStart)));

    for (int i = beforeStart; i < beforeEnd; ++i) {
        auto& info = beforeMap[beforeLines[static_cast<size_t>(i)]];
        if (info.count == 0) {
            info.index = i;
        }
        ++info.count;
    }
    for (int i = afterStart; i < afterEnd; ++i) {
        auto& info = afterMap[afterLines[static_cast<size_t>(i)]];
        if (info.count == 0) {
            info.index = i;
        }
        ++info.count;
    }

    std::vector<std::pair<int, int>> candidates;
    candidates.reserve(beforeMap.size());
    for (const auto& entry : beforeMap) {
        if (entry.second.count != 1) {
            continue;
        }
        const auto afterIt = afterMap.find(entry.first);
        if (afterIt == afterMap.end() || afterIt->second.count != 1) {
            continue;
        }
        candidates.emplace_back(entry.second.index, afterIt->second.index);
    }

    if (candidates.empty()) {
        return {};
    }

    std::sort(candidates.begin(), candidates.end());

    std::vector<int> tails;
    std::vector<int> tailIndices;
    std::vector<int> previous(candidates.size(), -1);
    tails.reserve(candidates.size());
    tailIndices.reserve(candidates.size());

    for (size_t i = 0; i < candidates.size(); ++i) {
        const int afterIndex = candidates[i].second;
        const auto it = std::lower_bound(tails.begin(), tails.end(), afterIndex);
        const int position = static_cast<int>(it - tails.begin());
        if (it == tails.end()) {
            tails.push_back(afterIndex);
            tailIndices.push_back(static_cast<int>(i));
        } else {
            *it = afterIndex;
            tailIndices[static_cast<size_t>(position)] = static_cast<int>(i);
        }
        if (position > 0) {
            previous[i] = tailIndices[static_cast<size_t>(position - 1)];
        }
    }

    std::vector<std::pair<int, int>> anchors;
    for (int current = tailIndices.empty() ? -1 : tailIndices.back();
         current >= 0;
         current = previous[static_cast<size_t>(current)]) {
        anchors.push_back(candidates[static_cast<size_t>(current)]);
    }
    std::reverse(anchors.begin(), anchors.end());
    return anchors;
}

void ComputeLineMatchesRecursive(
    const std::vector<std::wstring>& beforeLines,
    int beforeStart,
    int beforeEnd,
    const std::vector<std::wstring>& afterLines,
    int afterStart,
    int afterEnd,
    std::vector<std::pair<int, int>>& matches) {
    while (beforeStart < beforeEnd &&
           afterStart < afterEnd &&
           beforeLines[static_cast<size_t>(beforeStart)] == afterLines[static_cast<size_t>(afterStart)]) {
        matches.emplace_back(beforeStart, afterStart);
        ++beforeStart;
        ++afterStart;
    }

    int suffixLength = 0;
    while ((beforeStart + suffixLength) < beforeEnd &&
           (afterStart + suffixLength) < afterEnd &&
           beforeLines[static_cast<size_t>(beforeEnd - suffixLength - 1)] ==
               afterLines[static_cast<size_t>(afterEnd - suffixLength - 1)]) {
        ++suffixLength;
    }

    beforeEnd -= suffixLength;
    afterEnd -= suffixLength;

    const size_t beforeCount = static_cast<size_t>(std::max(0, beforeEnd - beforeStart));
    const size_t afterCount = static_cast<size_t>(std::max(0, afterEnd - afterStart));
    if (beforeCount == 0 || afterCount == 0) {
        for (int i = 0; i < suffixLength; ++i) {
            matches.emplace_back(beforeEnd + i, afterEnd + i);
        }
        return;
    }

    if ((beforeCount * afterCount) <= 400000) {
        AppendLcsMatchesRange(beforeLines, beforeStart, beforeEnd, afterLines, afterStart, afterEnd, matches);
    } else {
        const std::vector<std::pair<int, int>> anchors = BuildUniqueAnchors(
            beforeLines, beforeStart, beforeEnd, afterLines, afterStart, afterEnd);
        if (!anchors.empty()) {
            int currentBefore = beforeStart;
            int currentAfter = afterStart;
            for (const auto& anchor : anchors) {
                ComputeLineMatchesRecursive(
                    beforeLines, currentBefore, anchor.first,
                    afterLines, currentAfter, anchor.second,
                    matches);
                matches.push_back(anchor);
                currentBefore = anchor.first + 1;
                currentAfter = anchor.second + 1;
            }
            ComputeLineMatchesRecursive(
                beforeLines, currentBefore, beforeEnd,
                afterLines, currentAfter, afterEnd,
                matches);
        }
    }

    for (int i = 0; i < suffixLength; ++i) {
        matches.emplace_back(beforeEnd + i, afterEnd + i);
    }
}

std::vector<std::pair<int, int>> ComputeLineMatches(
    const std::vector<std::wstring>& beforeLines,
    const std::vector<std::wstring>& afterLines) {
    std::vector<std::pair<int, int>> matches;
    if (beforeLines.empty() || afterLines.empty()) {
        return matches;
    }

    ComputeLineMatchesRecursive(
        beforeLines, 0, static_cast<int>(beforeLines.size()),
        afterLines, 0, static_cast<int>(afterLines.size()),
        matches);
    return matches;
}

void AppendDiffChangedRows(
    std::vector<DiffDisplayLine>& rows,
    const std::vector<std::wstring>& beforeLines,
    const std::vector<std::wstring>& afterLines,
    int beforeStart,
    int beforeEnd,
    int afterStart,
    int afterEnd) {
    const int span = std::max(beforeEnd - beforeStart, afterEnd - afterStart);
    for (int i = 0; i < span; ++i) {
        DiffDisplayLine row;
        const bool hasBefore = (beforeStart + i) < beforeEnd;
        const bool hasAfter = (afterStart + i) < afterEnd;

        if (hasBefore) {
            row.beforeLineNumber = beforeStart + i + 1;
            row.beforeText = beforeLines[static_cast<size_t>(beforeStart + i)];
        }
        if (hasAfter) {
            row.afterLineNumber = afterStart + i + 1;
            row.afterText = afterLines[static_cast<size_t>(afterStart + i)];
        }

        if (hasBefore && hasAfter) {
            row.beforeBackground = RGB(73, 44, 46);
            row.afterBackground = RGB(38, 73, 47);
            row.beforeTextColor = RGB(240, 210, 210);
            row.afterTextColor = RGB(214, 239, 214);
        } else if (hasBefore) {
            row.beforeBackground = RGB(73, 44, 46);
            row.beforeTextColor = RGB(240, 210, 210);
            row.afterBackground = DarkTheme::PanelBackground();
            row.afterTextColor = RGB(120, 120, 120);
        } else if (hasAfter) {
            row.beforeBackground = DarkTheme::PanelBackground();
            row.beforeTextColor = RGB(120, 120, 120);
            row.afterBackground = RGB(38, 73, 47);
            row.afterTextColor = RGB(214, 239, 214);
        }
        rows.push_back(row);
    }
}

std::vector<DiffDisplayLine> BuildDiffDisplayLines(
    const std::wstring& beforeContent,
    const std::wstring& afterContent,
    bool hideSame) {
    const std::vector<std::wstring> beforeLines = SplitTextLines(beforeContent);
    const std::vector<std::wstring> afterLines = SplitTextLines(afterContent);
    const std::vector<std::pair<int, int>> matches = ComputeLineMatches(beforeLines, afterLines);

    std::vector<DiffDisplayLine> rows;
    int beforeIndex = 0;
    int afterIndex = 0;
    for (const auto& match : matches) {
        AppendDiffChangedRows(rows, beforeLines, afterLines, beforeIndex, match.first, afterIndex, match.second);

        DiffDisplayLine sameRow;
        sameRow.same = true;
        sameRow.beforeLineNumber = match.first + 1;
        sameRow.afterLineNumber = match.second + 1;
        sameRow.beforeText = beforeLines[static_cast<size_t>(match.first)];
        sameRow.afterText = afterLines[static_cast<size_t>(match.second)];
        sameRow.beforeBackground = DarkTheme::ControlBackground();
        sameRow.afterBackground = DarkTheme::ControlBackground();
        sameRow.beforeTextColor = RGB(190, 196, 204);
        sameRow.afterTextColor = RGB(190, 196, 204);
        rows.push_back(sameRow);

        beforeIndex = match.first + 1;
        afterIndex = match.second + 1;
    }
    AppendDiffChangedRows(
        rows, beforeLines, afterLines,
        beforeIndex, static_cast<int>(beforeLines.size()),
        afterIndex, static_cast<int>(afterLines.size()));

    if (!hideSame) {
        return rows;
    }

    std::vector<DiffDisplayLine> filtered;
    size_t index = 0;
    while (index < rows.size()) {
        if (!rows[index].same) {
            filtered.push_back(rows[index]);
            ++index;
            continue;
        }

        size_t end = index;
        while (end < rows.size() && rows[end].same) {
            ++end;
        }

        DiffDisplayLine placeholder;
        placeholder.placeholder = true;
        placeholder.same = true;
        placeholder.beforeText = L"... same lines hidden ...";
        placeholder.afterText = L"... same lines hidden ...";
        placeholder.beforeTextColor = RGB(138, 145, 156);
        placeholder.afterTextColor = RGB(138, 145, 156);
        placeholder.beforeBackground = DarkTheme::PanelBackground();
        placeholder.afterBackground = DarkTheme::PanelBackground();
        filtered.push_back(placeholder);
        index = end;
    }
    return filtered;
}

std::wstring FormatDiffDisplayLine(int lineNumber, const std::wstring& text, bool placeholder) {
    if (placeholder) {
        return L"      | " + text;
    }

    wchar_t buffer[32] = {};
    if (lineNumber > 0) {
        swprintf_s(buffer, L"%5d | ", lineNumber);
    } else {
        wcscpy_s(buffer, L"      | ");
    }
    return std::wstring(buffer) + text;
}

struct DiffRenderRequest {
    HWND hwnd = nullptr;
    unsigned long long token = 0;
    std::wstring beforeContent;
    std::wstring afterContent;
    ULONGLONG startTick = 0;
};

struct DiffRenderResult {
    unsigned long long token = 0;
    std::vector<DiffDisplayLine> rows;
    int preferredTopLine = 0;
    ULONGLONG startTick = 0;
};

struct DiffContentLoadRequest {
    HWND hwnd = nullptr;
    unsigned long long token = 0;
    std::wstring repoPath;
    std::wstring beforeRevision;
    std::wstring afterRevision;
    std::wstring beforePath;
    std::wstring afterPath;
    bool afterUsesWorkingTree = false;
    ULONGLONG startTick = 0;
};

struct DiffContentLoadResult {
    unsigned long long token = 0;
    std::wstring beforeContent;
    std::wstring afterContent;
    ULONGLONG startTick = 0;
};

void AppendRichEditLine(HWND edit, const std::wstring& text, COLORREF textColor, COLORREF backgroundColor) {
    CHARRANGE range{-1, -1};
    SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));

    CHARFORMAT2W format{};
    format.cbSize = sizeof(format);
    format.dwMask = CFM_COLOR | CFM_BACKCOLOR;
    format.crTextColor = textColor;
    format.crBackColor = backgroundColor;
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&format));
    SendMessageW(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
}

void ScrollDiffEditorToLine(HWND edit, int lineIndex) {
    if (edit == nullptr) {
        return;
    }

    SendMessageW(edit, EM_SETSEL, 0, 0);
    if (lineIndex > 0) {
        SendMessageW(edit, EM_LINESCROLL, 0, lineIndex);
    }
}

DWORD WINAPI AsyncDiffRenderThread(LPVOID param) {
    std::unique_ptr<DiffRenderRequest> request(reinterpret_cast<DiffRenderRequest*>(param));
    if (request == nullptr) {
        return 0;
    }

    auto* result = new DiffRenderResult();
    result->token = request->token;
    result->startTick = request->startTick;
    result->rows = BuildDiffDisplayLines(request->beforeContent, request->afterContent, false);
    result->preferredTopLine = 0;

    if (!PostMessageW(request->hwnd, WM_APP_DIFF_ROWS_READY, 0, reinterpret_cast<LPARAM>(result))) {
        delete result;
    }
    return 0;
}

DWORD WINAPI AsyncDiffContentLoadThread(LPVOID param) {
    std::unique_ptr<DiffContentLoadRequest> request(reinterpret_cast<DiffContentLoadRequest*>(param));
    if (request == nullptr) {
        return 0;
    }

    auto* result = new DiffContentLoadResult();
    result->token = request->token;
    result->startTick = request->startTick;
    if (!request->beforeRevision.empty() && !request->beforePath.empty()) {
        result->beforeContent = GitRunner::GetFileContentAtRevision(
            request->repoPath, request->beforeRevision, request->beforePath);
    }
    if (!request->afterPath.empty()) {
        if (request->afterUsesWorkingTree) {
            const std::filesystem::path repoRootPath(request->repoPath);
            result->afterContent = GitRunner::ReadWorkingTreeFile(
                (repoRootPath / std::filesystem::path(request->afterPath)).wstring());
        } else if (!request->afterRevision.empty()) {
            result->afterContent = GitRunner::GetFileContentAtRevision(
                request->repoPath, request->afterRevision, request->afterPath);
        }
    }

    if (!PostMessageW(request->hwnd, WM_APP_DIFF_CONTENT_READY, 0, reinterpret_cast<LPARAM>(result))) {
        delete result;
    }
    return 0;
}

std::vector<DiffDisplayLine> FilterDiffDisplayLines(const std::vector<DiffDisplayLine>& rows) {
    std::vector<DiffDisplayLine> filtered;
    size_t index = 0;
    while (index < rows.size()) {
        if (!rows[index].same) {
            filtered.push_back(rows[index]);
            ++index;
            continue;
        }

        size_t end = index;
        while (end < rows.size() && rows[end].same) {
            ++end;
        }

        DiffDisplayLine placeholder;
        placeholder.placeholder = true;
        placeholder.same = true;
        placeholder.beforeText = L"... same lines hidden ...";
        placeholder.afterText = L"... same lines hidden ...";
        placeholder.beforeTextColor = RGB(138, 145, 156);
        placeholder.afterTextColor = RGB(138, 145, 156);
        placeholder.beforeBackground = DarkTheme::PanelBackground();
        placeholder.afterBackground = DarkTheme::PanelBackground();
        filtered.push_back(placeholder);
        index = end;
    }
    return filtered;
}

void StartAsyncDiffContentLoad(HWND hwnd, DiffContentWindowState* state) {
    if (hwnd == nullptr || state == nullptr || state->beforeEdit == nullptr || state->afterEdit == nullptr) {
        return;
    }

    ++state->loadToken;
    state->contentLoaded = false;
    state->allRowsReady = false;
    state->hiddenRowsReady = false;
    state->allRows.clear();
    state->hiddenRows.clear();
    state->renderIndex = 0;
    if (state->activeRender != nullptr) {
        delete state->activeRender;
        state->activeRender = nullptr;
    }

    SendMessageW(state->beforeEdit, WM_SETREDRAW, TRUE, 0);
    SendMessageW(state->afterEdit, WM_SETREDRAW, TRUE, 0);
    SetWindowTextW(state->beforeEdit, L"Loading diff...");
    SetWindowTextW(state->afterEdit, L"Loading diff...");
    InvalidateRect(state->beforeEdit, nullptr, TRUE);
    InvalidateRect(state->afterEdit, nullptr, TRUE);

    auto* request = new DiffContentLoadRequest();
    request->hwnd = hwnd;
    request->token = state->loadToken;
    request->repoPath = state->repoPath;
    request->beforeRevision = state->beforeRevision;
    request->afterRevision = state->afterRevision;
    request->beforePath = state->beforePath;
    request->afterPath = state->afterPath;
    request->afterUsesWorkingTree = state->afterUsesWorkingTree;
    request->startTick = GetTickCount64();

    const HANDLE thread = CreateThread(nullptr, 0, AsyncDiffContentLoadThread, request, 0, nullptr);
    if (thread == nullptr) {
        delete request;
        SetWindowTextW(state->beforeEdit, L"Failed to load diff.");
        SetWindowTextW(state->afterEdit, L"Failed to load diff.");
        return;
    }
    CloseHandle(thread);
}

void StartAsyncDiffRender(HWND hwnd, DiffContentWindowState* state) {
    if (hwnd == nullptr || state == nullptr || state->beforeEdit == nullptr || state->afterEdit == nullptr) {
        return;
    }

    ++state->renderToken;
    state->renderIndex = 0;
    if (state->activeRender != nullptr) {
        delete state->activeRender;
        state->activeRender = nullptr;
    }

    SendMessageW(state->beforeEdit, WM_SETREDRAW, TRUE, 0);
    SendMessageW(state->afterEdit, WM_SETREDRAW, TRUE, 0);
    SetWindowTextW(state->beforeEdit, L"Loading diff...");
    SetWindowTextW(state->afterEdit, L"Loading diff...");
    InvalidateRect(state->beforeEdit, nullptr, TRUE);
    InvalidateRect(state->afterEdit, nullptr, TRUE);

    auto* request = new DiffRenderRequest();
    request->hwnd = hwnd;
    request->token = state->renderToken;
    request->beforeContent = state->beforeContent;
    request->afterContent = state->afterContent;
    request->startTick = GetTickCount64();

    const HANDLE thread = CreateThread(nullptr, 0, AsyncDiffRenderThread, request, 0, nullptr);
    if (thread == nullptr) {
        delete request;
        SetWindowTextW(state->beforeEdit, L"Failed to start diff render.");
        SetWindowTextW(state->afterEdit, L"Failed to start diff render.");
        return;
    }
    CloseHandle(thread);
}

const std::vector<DiffDisplayLine>* GetVisibleDiffRows(DiffContentWindowState* state) {
    if (state == nullptr || !state->allRowsReady) {
        return nullptr;
    }
    if (!state->hideSame) {
        return &state->allRows;
    }
    if (!state->hiddenRowsReady) {
        state->hiddenRows = FilterDiffDisplayLines(state->allRows);
        state->hiddenRowsReady = true;
    }
    return &state->hiddenRows;
}

void RenderDiffEditors(DiffContentWindowState* state) {
    if (state == nullptr || state->beforeEdit == nullptr || state->afterEdit == nullptr) {
        return;
    }

    const std::vector<DiffDisplayLine>* rowsPtr = GetVisibleDiffRows(state);
    if (rowsPtr == nullptr) {
        return;
    }

    constexpr size_t kDiffRenderChunkSize = 200;
    const std::vector<DiffDisplayLine>& rows = *rowsPtr;
    const size_t endIndex = std::min(state->renderIndex + kDiffRenderChunkSize, rows.size());
    for (size_t i = state->renderIndex; i < endIndex; ++i) {
        const auto& row = rows[i];
        AppendRichEditLine(
            state->beforeEdit,
            FormatDiffDisplayLine(row.beforeLineNumber, row.beforeText, row.placeholder) + L"\r\n",
            row.beforeTextColor,
            row.beforeBackground);
        AppendRichEditLine(
            state->afterEdit,
            FormatDiffDisplayLine(row.afterLineNumber, row.afterText, row.placeholder) + L"\r\n",
            row.afterTextColor,
            row.afterBackground);
    }
    state->renderIndex = endIndex;

    if (state->renderIndex < rows.size()) {
        PostMessageW(GetParent(state->beforeEdit), WM_APP_RENDER_DIFF_CONTENT, 0, 0);
        return;
    }

    ScrollDiffEditorToLine(state->beforeEdit, 0);
    ScrollDiffEditorToLine(state->afterEdit, 0);
    SendMessageW(state->beforeEdit, WM_SETREDRAW, TRUE, 0);
    SendMessageW(state->afterEdit, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(state->beforeEdit, nullptr, TRUE);
    InvalidateRect(state->afterEdit, nullptr, TRUE);

}

void SyncDiffEditors(DiffContentWindowState* state, HWND sourceEdit) {
    if (state == nullptr || state->syncingScroll || state->beforeEdit == nullptr || state->afterEdit == nullptr) {
        return;
    }

    HWND targetEdit = sourceEdit == state->beforeEdit ? state->afterEdit : state->beforeEdit;
    const int sourceLine = static_cast<int>(SendMessageW(sourceEdit, EM_GETFIRSTVISIBLELINE, 0, 0));
    const int targetLine = static_cast<int>(SendMessageW(targetEdit, EM_GETFIRSTVISIBLELINE, 0, 0));
    const int delta = sourceLine - targetLine;
    if (delta == 0) {
        return;
    }

    state->syncingScroll = true;
    SendMessageW(targetEdit, EM_LINESCROLL, 0, delta);
    state->syncingScroll = false;
}

LRESULT CALLBACK DiffEditProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    HWND parent = GetParent(hwnd);
    auto* state = reinterpret_cast<DiffContentWindowState*>(GetWindowLongPtrW(parent, GWLP_USERDATA));
    WNDPROC originalProc = nullptr;
    if (state != nullptr) {
        originalProc = hwnd == state->beforeEdit ? state->beforeEditProc : state->afterEditProc;
    }
    if (originalProc == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    const LRESULT result = CallWindowProcW(originalProc, hwnd, message, wParam, lParam);
    if (state != nullptr) {
        switch (message) {
        case WM_MOUSEWHEEL:
        case WM_VSCROLL:
        case WM_KEYDOWN:
            SyncDiffEditors(state, hwnd);
            break;
        default:
            break;
        }
    }
    return result;
}

void SyncRevertConflictEditors(RevertConflictWindowState* state, HWND sourceEdit) {
    if (state == nullptr || state->syncingScroll) {
        return;
    }

    HWND edits[] = {state->oldEdit, state->resultEdit, state->newEdit};
    const int sourceLine = static_cast<int>(SendMessageW(sourceEdit, EM_GETFIRSTVISIBLELINE, 0, 0));
    state->syncingScroll = true;
    for (HWND edit : edits) {
        if (edit == nullptr || edit == sourceEdit) {
            continue;
        }
        const int targetLine = static_cast<int>(SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
        const int delta = sourceLine - targetLine;
        if (delta != 0) {
            SendMessageW(edit, EM_LINESCROLL, 0, delta);
        }
    }
    state->syncingScroll = false;
}

LRESULT CALLBACK RevertConflictEditProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    HWND parent = GetParent(hwnd);
    auto* state = reinterpret_cast<RevertConflictWindowState*>(GetWindowLongPtrW(parent, GWLP_USERDATA));
    WNDPROC originalProc = nullptr;
    if (state != nullptr) {
        if (hwnd == state->oldEdit) {
            originalProc = state->oldEditProc;
        } else if (hwnd == state->resultEdit) {
            originalProc = state->resultEditProc;
        } else if (hwnd == state->newEdit) {
            originalProc = state->newEditProc;
        }
    }
    if (originalProc == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    const LRESULT result = CallWindowProcW(originalProc, hwnd, message, wParam, lParam);
    if (state != nullptr) {
        switch (message) {
        case WM_MOUSEWHEEL:
        case WM_VSCROLL:
        case WM_KEYDOWN:
            SyncRevertConflictEditors(state, hwnd);
            break;
        default:
            break;
        }
    }
    return result;
}

std::wstring GetRichEditText(HWND edit) {
    const int length = GetWindowTextLengthW(edit);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    if (length > 0) {
        GetWindowTextW(edit, text.data(), length + 1);
    }
    text.resize(static_cast<size_t>(length));
    return text;
}

bool TextContainsConflictMarkers(const std::wstring& text) {
    return text.find(L"<<<<<<<") != std::wstring::npos ||
           text.find(L"=======") != std::wstring::npos ||
           text.find(L">>>>>>>") != std::wstring::npos;
}

bool IsConflictMarkerLine(const std::wstring& line) {
    return line.rfind(L"<<<<<<<", 0) == 0 ||
           line.rfind(L"=======", 0) == 0 ||
           line.rfind(L">>>>>>>", 0) == 0;
}

std::unordered_map<std::wstring, int> BuildLineFrequencyMap(const std::wstring& text) {
    std::unordered_map<std::wstring, int> frequency;
    for (const auto& line : SplitTextLines(text)) {
        ++frequency[line];
    }
    return frequency;
}

void ClearRichEdit(HWND edit) {
    if (edit == nullptr) {
        return;
    }
    SetWindowTextW(edit, L"");
    SendMessageW(edit, EM_SETMODIFY, FALSE, 0);
}

std::wstring BuildConflictWorkTreePath(const RevertConflictWindowState* state) {
    if (state == nullptr || state->selectedIndex >= state->files.size()) {
        return L"";
    }
    return (std::filesystem::path(state->repoPath) /
            std::filesystem::path(state->files[state->selectedIndex].path)).wstring();
}

void RefreshRevertConflictFileList(RevertConflictWindowState* state) {
    if (state == nullptr || state->fileList == nullptr) {
        return;
    }

    state->files = GitRunner::GetUnmergedFiles(state->repoPath);
    if (state->selectedIndex >= state->files.size()) {
        state->selectedIndex = 0;
    }

    ListBox_ResetContent(state->fileList);
    for (const auto& file : state->files) {
        ListBox_AddString(state->fileList, file.path.c_str());
    }
    if (!state->files.empty()) {
        ListBox_SetCurSel(state->fileList, static_cast<int>(state->selectedIndex));
    }
}

void LoadSelectedRevertConflictFile(RevertConflictWindowState* state) {
    if (state == nullptr || state->selectedIndex >= state->files.size()) {
        SetWindowTextW(state->oldEdit, L"");
        SetWindowTextW(state->resultEdit, L"");
        SetWindowTextW(state->newEdit, L"");
        return;
    }

    const GitConflictFile& file = state->files[state->selectedIndex];
    const std::wstring oldContent = GitRunner::GetFileContentAtRevision(
        state->repoPath, state->commitHash + L"^", file.path);
    const std::wstring newContent = GitRunner::GetFileContentAtRevision(
        state->repoPath, state->commitHash, file.path);
    const std::wstring resultContent = GitRunner::ReadWorkingTreeFile(BuildConflictWorkTreePath(state));

    state->syncingScroll = true;
    ClearRichEdit(state->oldEdit);
    ClearRichEdit(state->resultEdit);
    ClearRichEdit(state->newEdit);
    ConfigureRichEditColors(state->oldEdit, state->codeFont, DarkTheme::ControlBackground(), RGB(190, 196, 204));
    ConfigureRichEditColors(state->resultEdit, state->codeFont, DarkTheme::ControlBackground(), RGB(190, 196, 204));
    ConfigureRichEditColors(state->newEdit, state->codeFont, DarkTheme::ControlBackground(), RGB(190, 196, 204));

    const std::vector<DiffDisplayLine> rows = BuildDiffDisplayLines(oldContent, newContent, false);
    const std::vector<std::wstring> resultLines = SplitTextLines(resultContent);
    const auto oldLineFrequency = BuildLineFrequencyMap(oldContent);
    const auto newLineFrequency = BuildLineFrequencyMap(newContent);
    const size_t rowCount = std::max(rows.size(), resultLines.size());
    for (size_t i = 0; i < rowCount; ++i) {
        if (i < rows.size()) {
            const auto& row = rows[i];
            AppendRichEditLine(
                state->oldEdit,
                row.beforeText + L"\r\n",
                row.same ? RGB(190, 196, 204) : RGB(245, 196, 202),
                row.same ? DarkTheme::ControlBackground() : RGB(49, 33, 35));
            AppendRichEditLine(
                state->newEdit,
                row.afterText + L"\r\n",
                row.same ? RGB(190, 196, 204) : RGB(245, 196, 202),
                row.same ? DarkTheme::ControlBackground() : RGB(49, 33, 35));
        } else {
            AppendRichEditLine(state->oldEdit, L"\r\n", RGB(120, 120, 120), DarkTheme::PanelBackground());
            AppendRichEditLine(state->newEdit, L"\r\n", RGB(120, 120, 120), DarkTheme::PanelBackground());
        }

        if (i < resultLines.size()) {
            const bool marker = IsConflictMarkerLine(resultLines[i]);
            const auto oldIt = oldLineFrequency.find(resultLines[i]);
            const auto newIt = newLineFrequency.find(resultLines[i]);
            const bool appearsInBothSides =
                oldIt != oldLineFrequency.end() &&
                newIt != newLineFrequency.end() &&
                oldIt->second > 0 &&
                newIt->second > 0;
            const bool changed = marker || !appearsInBothSides;
            AppendRichEditLine(
                state->resultEdit,
                resultLines[i] + L"\r\n",
                marker ? RGB(245, 196, 202) : (changed ? RGB(202, 242, 208) : RGB(190, 196, 204)),
                marker ? RGB(49, 33, 35) : (changed ? RGB(28, 49, 34) : DarkTheme::ControlBackground()));
        } else {
            AppendRichEditLine(state->resultEdit, L"\r\n", RGB(120, 120, 120), DarkTheme::PanelBackground());
        }
    }

    SendMessageW(state->resultEdit, EM_SETMODIFY, FALSE, 0);
    state->syncingScroll = false;
    ScrollDiffEditorToLine(state->oldEdit, 0);
    ScrollDiffEditorToLine(state->resultEdit, 0);
    ScrollDiffEditorToLine(state->newEdit, 0);
}

bool SaveSelectedRevertConflictFile(RevertConflictWindowState* state, HWND owner) {
    const std::wstring filePath = BuildConflictWorkTreePath(state);
    if (filePath.empty()) {
        return true;
    }

    const std::wstring text = GetRichEditText(state->resultEdit);
    if (TextContainsConflictMarkers(text)) {
        MessageBoxW(owner, L"Resolve all conflict markers in the middle editor before continuing.",
                    L"git revert", MB_ICONWARNING);
        return false;
    }

    if (!WriteUtf8TextFile(filePath, text)) {
        MessageBoxW(owner, L"Failed to save merged result.",
                    L"git revert", MB_ICONERROR);
        return false;
    }

    const GitCommandResult addResult = GitRunner::RunGitCommand(
        state->repoPath, {L"add", L"--", state->files[state->selectedIndex].path});
    if (!addResult.success) {
        MessageBoxW(owner, addResult.output.c_str(), L"git add", MB_ICONERROR);
        return false;
    }
    return true;
}

void RenderRevertConflictEditors(RevertConflictWindowState* state) {
    if (state == nullptr) {
        return;
    }
    ConfigureRichEditColors(state->oldEdit, state->codeFont, DarkTheme::ControlBackground(), RGB(190, 196, 204));
    ConfigureRichEditColors(state->resultEdit, state->codeFont, DarkTheme::ControlBackground(), RGB(190, 196, 204));
    ConfigureRichEditColors(state->newEdit, state->codeFont, DarkTheme::ControlBackground(), RGB(190, 196, 204));
}

LRESULT CALLBACK RevertConflictWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<RevertConflictWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = reinterpret_cast<RevertConflictWindowState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        DarkTheme::ApplyTitleBar(hwnd);

        state->fileList = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | LBS_NOTIFY | WS_VSCROLL,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(4301), cs->hInstance, nullptr);
        state->oldLabel = CreateWindowExW(0, L"STATIC", L"Old commit",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->resultLabel = CreateWindowExW(0, L"STATIC", L"Merge result",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->newLabel = CreateWindowExW(0, L"STATIC", L"New commit",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->oldEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY |
                ES_NOHIDESEL | WS_VSCROLL | WS_HSCROLL,
            0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->resultEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN |
                ES_NOHIDESEL | WS_VSCROLL | WS_HSCROLL | WS_TABSTOP,
            0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->newEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY |
                ES_NOHIDESEL | WS_VSCROLL | WS_HSCROLL,
            0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->continueButtonControl.Create(hwnd, 4302, L"Continue", BuildDarkUiTheme());
        state->abortButtonControl.Create(hwnd, 4303, L"Abort", BuildDangerButtonTheme());
        state->refreshButtonControl.Create(hwnd, 4304, L"Refresh", BuildDarkUiTheme());
        state->continueButton = state->continueButtonControl.hwnd();
        state->abortButton = state->abortButtonControl.hwnd();
        state->refreshButton = state->refreshButtonControl.hwnd();

        SendMessageW(state->fileList, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        SendMessageW(state->oldLabel, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        SendMessageW(state->resultLabel, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        SendMessageW(state->newLabel, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        RenderRevertConflictEditors(state);
        DarkTheme::ApplyDarkControlTheme(state->fileList);
        DarkTheme::ApplyDarkControlTheme(state->oldEdit);
        DarkTheme::ApplyDarkControlTheme(state->resultEdit);
        DarkTheme::ApplyDarkControlTheme(state->newEdit);
        state->oldEditProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(state->oldEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(RevertConflictEditProc)));
        state->resultEditProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(state->resultEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(RevertConflictEditProc)));
        state->newEditProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(state->newEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(RevertConflictEditProc)));
        RefreshRevertConflictFileList(state);
        LoadSelectedRevertConflictFile(state);
        return 0;
    }
    case WM_SIZE:
        if (state != nullptr) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int padding = 12;
            const int listWidth = 260;
            const int buttonHeight = 32;
            const int labelHeight = 24;
            const int gap = 10;
            const int bottomTop = rc.bottom - padding - buttonHeight;
            const int editorsLeft = padding + listWidth + gap;
            const int editorsWidth = rc.right - editorsLeft - padding;
            const int columnWidth = (editorsWidth - gap * 2) / 3;
            const int labelTop = padding;
            const int editTop = padding + labelHeight + 6;
            const int editHeight = bottomTop - editTop - gap;
            MoveWindow(state->fileList, padding, padding, listWidth, bottomTop - padding - gap, TRUE);
            MoveWindow(state->oldLabel, editorsLeft, labelTop, columnWidth, labelHeight, TRUE);
            MoveWindow(state->resultLabel, editorsLeft + columnWidth + gap, labelTop, columnWidth, labelHeight, TRUE);
            MoveWindow(state->newLabel, editorsLeft + (columnWidth + gap) * 2, labelTop, columnWidth, labelHeight, TRUE);
            MoveWindow(state->oldEdit, editorsLeft, editTop, columnWidth, editHeight, TRUE);
            MoveWindow(state->resultEdit, editorsLeft + columnWidth + gap, editTop, columnWidth, editHeight, TRUE);
            MoveWindow(state->newEdit, editorsLeft + (columnWidth + gap) * 2, editTop, columnWidth, editHeight, TRUE);
            MoveWindow(state->continueButton, rc.right - padding - 120, bottomTop, 120, buttonHeight, TRUE);
            MoveWindow(state->abortButton, rc.right - padding - 250, bottomTop, 120, buttonHeight, TRUE);
            MoveWindow(state->refreshButton, rc.right - padding - 380, bottomTop, 120, buttonHeight, TRUE);
        }
        return 0;
    case WM_COMMAND:
        if (state != nullptr && LOWORD(wParam) == 4301 && HIWORD(wParam) == LBN_SELCHANGE) {
            if (SendMessageW(state->resultEdit, EM_GETMODIFY, 0, 0) != 0) {
                const int saveResult = MessageBoxW(
                    hwnd,
                    L"Save the current merge result before switching files?",
                    L"git revert",
                    MB_ICONQUESTION | MB_YESNOCANCEL);
                if (saveResult == IDCANCEL) {
                    ListBox_SetCurSel(state->fileList, static_cast<int>(state->selectedIndex));
                    return 0;
                }
                if (saveResult == IDYES && !SaveSelectedRevertConflictFile(state, hwnd)) {
                    ListBox_SetCurSel(state->fileList, static_cast<int>(state->selectedIndex));
                    return 0;
                }
            }
            const int index = static_cast<int>(SendMessageW(state->fileList, LB_GETCURSEL, 0, 0));
            if (index >= 0 && static_cast<size_t>(index) < state->files.size()) {
                state->selectedIndex = static_cast<size_t>(index);
                LoadSelectedRevertConflictFile(state);
            }
            return 0;
        }
        if (state != nullptr && LOWORD(wParam) == 4304) {
            RefreshRevertConflictFileList(state);
            LoadSelectedRevertConflictFile(state);
            return 0;
        }
        if (state != nullptr && LOWORD(wParam) == 4303) {
            state->aborted = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (state != nullptr && LOWORD(wParam) == 4302) {
            if (!SaveSelectedRevertConflictFile(state, hwnd)) {
                return 0;
            }
            RefreshRevertConflictFileList(state);
            if (!state->files.empty()) {
                LoadSelectedRevertConflictFile(state);
                MessageBoxW(hwnd, L"Current file was marked resolved. Resolve the remaining files.",
                            L"git revert", MB_ICONINFORMATION);
                return 0;
            }
            state->accepted = true;
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, DarkTheme::WindowBrush());
        return 1;
    }
    case WM_CLOSE:
        if (state != nullptr) {
            state->aborted = true;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (state != nullptr && state->parent != nullptr && IsWindow(state->parent)) {
            EnableWindow(state->parent, TRUE);
            SetForegroundWindow(state->parent);
        }
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK RevertMessageEditProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    HWND parent = GetParent(hwnd);
    auto* state = reinterpret_cast<RevertMessageWindowState*>(GetWindowLongPtrW(parent, GWLP_USERDATA));
    if (state == nullptr || state->editProc == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    if (message == WM_KEYDOWN && wParam == VK_RETURN && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
        SendMessageW(parent, WM_COMMAND, IDOK, 0);
        return 0;
    }

    return CallWindowProcW(state->editProc, hwnd, message, wParam, lParam);
}

LRESULT CALLBACK RevertMessageWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<RevertMessageWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = reinterpret_cast<RevertMessageWindowState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        DarkTheme::ApplyTitleBar(hwnd);

        state->promptLabel = CreateWindowExW(
            0, L"STATIC", state->prompt.c_str(),
            WS_CHILD | WS_VISIBLE,
            0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->messageEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, state->message.c_str(),
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN |
                WS_VSCROLL | WS_TABSTOP,
            0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->okButtonControl.Create(hwnd, IDOK, L"OK", BuildDarkUiTheme());
        state->cancelButtonControl.Create(hwnd, IDCANCEL, L"Cancel", BuildDarkUiTheme());
        state->okButton = state->okButtonControl.hwnd();
        state->cancelButton = state->cancelButtonControl.hwnd();

        SendMessageW(state->promptLabel, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        ConfigureRichEditColors(
            state->messageEdit,
            state->codeFont,
            DarkTheme::ControlBackground(),
            DarkTheme::TextColor());
        DarkTheme::ApplyDarkControlTheme(state->messageEdit);
        SendMessageW(state->messageEdit, EM_SETLIMITTEXT, 8192, 0);
        state->editProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(state->messageEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(RevertMessageEditProc)));
        SetFocus(state->messageEdit);
        return 0;
    }
    case WM_SIZE:
        if (state != nullptr) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int padding = 14;
            const int labelHeight = 24;
            const int buttonHeight = 34;
            const int buttonWidth = 110;
            const int gap = 10;
            const int buttonTop = rc.bottom - padding - buttonHeight;
            const int editTop = padding + labelHeight + 8;
            const int editHeight = buttonTop - editTop - gap;
            MoveWindow(state->promptLabel, padding, padding, rc.right - padding * 2, labelHeight, TRUE);
            MoveWindow(state->messageEdit, padding, editTop, rc.right - padding * 2, editHeight, TRUE);
            MoveWindow(state->cancelButton, rc.right - padding - buttonWidth, buttonTop, buttonWidth, buttonHeight, TRUE);
            MoveWindow(state->okButton, rc.right - padding - buttonWidth * 2 - gap, buttonTop, buttonWidth, buttonHeight, TRUE);
        }
        return 0;
    case WM_COMMAND:
        if (state != nullptr && LOWORD(wParam) == IDOK) {
            state->message = GetRichEditText(state->messageEdit);
            state->accepted = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, DarkTheme::WindowBrush());
        return 1;
    }
    case WM_DESTROY:
        if (state != nullptr && state->parent != nullptr && IsWindow(state->parent)) {
            EnableWindow(state->parent, TRUE);
            SetForegroundWindow(state->parent);
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK PromptEditProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    HWND dialog = GetParent(hwnd);
    auto* state = reinterpret_cast<PromptDialogState*>(GetWindowLongPtrW(dialog, GWLP_USERDATA));
    if (state == nullptr || state->editProc == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    if (message == WM_GETDLGCODE) {
        return CallWindowProcW(state->editProc, hwnd, message, wParam, lParam) | DLGC_WANTALLKEYS;
    }

    return CallWindowProcW(state->editProc, hwnd, message, wParam, lParam);
}

LRESULT CALLBACK CommitComposeEditProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    HWND parent = GetParent(hwnd);
    auto* state = reinterpret_cast<CommitComposeWindowState*>(GetWindowLongPtrW(parent, GWLP_USERDATA));
    if (state == nullptr || state->editProc == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    if (message == WM_GETDLGCODE) {
        return CallWindowProcW(state->editProc, hwnd, message, wParam, lParam) | DLGC_WANTALLKEYS;
    }

    return CallWindowProcW(state->editProc, hwnd, message, wParam, lParam);
}

LRESULT CALLBACK SquashComposeEditProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    HWND parent = GetParent(hwnd);
    auto* state = reinterpret_cast<SquashComposeWindowState*>(GetWindowLongPtrW(parent, GWLP_USERDATA));
    if (state == nullptr || state->editProc == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    if (message == WM_GETDLGCODE) {
        return DLGC_WANTALLKEYS | DLGC_WANTCHARS | DLGC_HASSETSEL;
    }

    return CallWindowProcW(state->editProc, hwnd, message, wParam, lParam);
}

std::wstring FormatCommitSummary(const std::wstring& rawDetails) {
    std::vector<std::wstring> parts;
    size_t start = 0;
    while (start <= rawDetails.size()) {
        const size_t pos = rawDetails.find(L'\x001f', start);
        if (pos == std::wstring::npos) {
            parts.push_back(rawDetails.substr(start));
            break;
        }
        parts.push_back(rawDetails.substr(start, pos - start));
        start = pos + 1;
    }

    const std::wstring hash = parts.size() > 0 ? Trim(parts[0]) : L"";
    const std::wstring commitBy = parts.size() > 1 ? Trim(parts[1]) : L"";
    const std::wstring commitDate = parts.size() > 2 ? Trim(parts[2]) : L"";
    std::wstring message = parts.size() > 3 ? parts[3] : L"";
    message = Trim(message);
    std::wstringstream messageStream(message);
    std::wstring formattedMessage;
    std::wstring line;
    bool firstLine = true;
    while (std::getline(messageStream, line)) {
        if (!line.empty() && line.back() == L'\r') {
            line.pop_back();
        }
        if (line.empty()) {
            continue;
        }
        if (!firstLine) {
            formattedMessage += L"\r\n";
        }
        formattedMessage += L"\t" + line;
        firstLine = false;
    }
    if (formattedMessage.empty()) {
        formattedMessage = L"\t";
    }

    std::wstringstream stream;
    stream << L"commit id: " << hash << L"\r\n"
           << L"Commit:     " << commitBy << L"\r\n"
           << L"CommitDate: " << commitDate << L"\r\n"
           << L"message:\r\n\r\n"
           << formattedMessage;
    return stream.str();
}

LRESULT CALLBACK DiffContentWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<DiffContentWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = reinterpret_cast<DiffContentWindowState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        DarkTheme::ApplyTitleBar(hwnd);

        state->beforeLabel = CreateWindowExW(
            0, L"STATIC", state->beforeTitle.c_str(),
            WS_CHILD | WS_VISIBLE,
            0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->afterLabel = CreateWindowExW(
            0, L"STATIC", state->afterTitle.c_str(),
            WS_CHILD | WS_VISIBLE,
            0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->toggleButton = CreateWindowExW(
            0, L"BUTTON", L"Hide Same",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(4201), cs->hInstance, nullptr);
        state->beforeEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY |
                ES_NOHIDESEL | WS_VSCROLL | WS_HSCROLL,
            0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->afterEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, L"",
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY |
                ES_NOHIDESEL | WS_VSCROLL | WS_HSCROLL,
            0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);

        ConfigureRichEditColors(
            state->beforeEdit,
            state->codeFont,
            DarkTheme::ControlBackground(),
            DarkTheme::TextColor());
        ConfigureRichEditColors(
            state->afterEdit,
            state->codeFont,
            DarkTheme::ControlBackground(),
            DarkTheme::TextColor());
        SendMessageW(state->beforeLabel, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        SendMessageW(state->afterLabel, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        SendMessageW(state->toggleButton, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        DarkTheme::ApplyDarkControlTheme(state->beforeEdit);
        DarkTheme::ApplyDarkControlTheme(state->afterEdit);
        DarkTheme::DisableVisualTheme(state->toggleButton);
        state->beforeEditProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(state->beforeEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(DiffEditProc)));
        state->afterEditProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(state->afterEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(DiffEditProc)));
        if (state->contentLoaded) {
            StartAsyncDiffRender(hwnd, state);
        } else {
            StartAsyncDiffContentLoad(hwnd, state);
        }
        return 0;
    }
    case WM_SIZE:
        if (state != nullptr && state->beforeEdit != nullptr && state->afterEdit != nullptr) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int padding = 12;
            const int labelHeight = 24;
            const int columnGap = 12;
            const int buttonWidth = 120;
            const int contentTop = padding + labelHeight + 8 + 28 + 8;
            const int contentHeight = rc.bottom - contentTop - padding;
            const int columnWidth = (rc.right - padding * 2 - columnGap) / 2;
            MoveWindow(state->beforeLabel, padding, padding, columnWidth, labelHeight, TRUE);
            MoveWindow(state->afterLabel, padding + columnWidth + columnGap, padding, columnWidth, labelHeight, TRUE);
            MoveWindow(state->toggleButton, rc.right - padding - buttonWidth, padding + labelHeight + 4, buttonWidth, 24, TRUE);
            MoveWindow(state->beforeEdit, padding, contentTop, columnWidth, contentHeight, TRUE);
            MoveWindow(state->afterEdit, padding + columnWidth + columnGap, contentTop, columnWidth, contentHeight, TRUE);
        }
        return 0;
    case WM_COMMAND:
        if (state != nullptr && LOWORD(wParam) == 4201) {
            state->hideSame = (SendMessageW(state->toggleButton, BM_GETCHECK, 0, 0) == BST_CHECKED);
            if (state->allRowsReady) {
                state->renderIndex = 0;
                SendMessageW(state->beforeEdit, WM_SETREDRAW, FALSE, 0);
                SendMessageW(state->afterEdit, WM_SETREDRAW, FALSE, 0);
                SetWindowTextW(state->beforeEdit, L"");
                SetWindowTextW(state->afterEdit, L"");
                PostMessageW(hwnd, WM_APP_RENDER_DIFF_CONTENT, 0, 0);
            }
            return 0;
        }
        break;
    case WM_APP_DIFF_CONTENT_READY:
        if (state != nullptr) {
            std::unique_ptr<DiffContentLoadResult> result(reinterpret_cast<DiffContentLoadResult*>(lParam));
            if (result != nullptr && result->token == state->loadToken) {
                state->beforeContent = result->beforeContent.empty() ? L"(empty)" : result->beforeContent;
                state->afterContent = result->afterContent.empty() ? L"(empty)" : result->afterContent;
                state->contentLoaded = true;
                if (state->cacheDatabase != nullptr &&
                    !state->cacheCommitHash.empty() &&
                    !state->cacheDiffKey.empty()) {
                    state->cacheDatabase->PutDiffContent(
                        state->repoPath,
                        state->cacheCommitHash,
                        state->cacheDiffKey,
                        state->beforeContent,
                        state->afterContent);
                }
                StartAsyncDiffRender(hwnd, state);
            }
            return 0;
        }
        break;
    case WM_APP_DIFF_ROWS_READY:
        if (state != nullptr) {
            std::unique_ptr<DiffRenderResult> result(reinterpret_cast<DiffRenderResult*>(lParam));
            if (result != nullptr && result->token == state->renderToken) {
                state->allRows = std::move(result->rows);
                state->allRowsReady = true;
                state->hiddenRows.clear();
                state->hiddenRowsReady = false;
                state->renderIndex = 0;
                SendMessageW(state->beforeEdit, WM_SETREDRAW, FALSE, 0);
                SendMessageW(state->afterEdit, WM_SETREDRAW, FALSE, 0);
                SetWindowTextW(state->beforeEdit, L"");
                SetWindowTextW(state->afterEdit, L"");
                PostMessageW(hwnd, WM_APP_RENDER_DIFF_CONTENT, 0, 0);
            }
            return 0;
        }
        break;
    case WM_APP_RENDER_DIFF_CONTENT:
        if (state != nullptr) {
            RenderDiffEditors(state);
            return 0;
        }
        break;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        if (state != nullptr &&
            (reinterpret_cast<HWND>(lParam) == state->beforeLabel ||
             reinterpret_cast<HWND>(lParam) == state->afterLabel ||
             reinterpret_cast<HWND>(lParam) == state->toggleButton)) {
            SetTextColor(dc, DarkTheme::TextColor());
            SetBkColor(dc, DarkTheme::WindowBackground());
            return reinterpret_cast<LRESULT>(DarkTheme::WindowBrush());
        }
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, DarkTheme::WindowBrush());
        return 1;
    }
    case WM_DESTROY: {
        HWND owner = GetWindow(hwnd, GW_OWNER);
        if (owner != nullptr && IsWindow(owner)) {
            ShowWindow(owner, SW_SHOW);
            SetWindowPos(owner, HWND_TOP, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            SetForegroundWindow(owner);
            SetActiveWindow(owner);
        }
        if (state != nullptr && state->activeRender != nullptr) {
            delete state->activeRender;
            state->activeRender = nullptr;
        }
        delete state;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK CommitComposeWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<CommitComposeWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = reinterpret_cast<CommitComposeWindowState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        DarkTheme::ApplyTitleBar(hwnd);

        state->hintLabel = CreateWindowExW(
            0, L"STATIC", L"Select files to stage, then double-click a diff file to compare.",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->selectAllButtonControl.Create(hwnd, 4303, L"\u5168\u9009", BuildDarkUiTheme());
        state->selectAllButton = state->selectAllButtonControl.hwnd();
        state->messageLabel = CreateWindowExW(
            0, L"STATIC", L"Commit Message",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->fileList = CreateWindowExW(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(4301), cs->hInstance, nullptr);
        state->messageEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, state->message.c_str(),
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN |
                WS_VSCROLL | WS_TABSTOP,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(4302), cs->hInstance, nullptr);
        state->resetButtonControl.Create(hwnd, 4304, L"Reset", BuildDarkUiTheme());
        state->resetButton = state->resetButtonControl.hwnd();
        state->okButtonControl.Create(hwnd, IDOK, L"OK", BuildDarkUiTheme());
        state->okButton = state->okButtonControl.hwnd();
        state->cancelButtonControl.Create(hwnd, IDCANCEL, L"Cancel", BuildDarkUiTheme());
        state->cancelButton = state->cancelButtonControl.hwnd();

        SendMessageW(state->hintLabel, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        SendMessageW(state->messageLabel, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        SendMessageW(state->fileList, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        ConfigureRichEditColors(
            state->messageEdit,
            state->uiFont,
            DarkTheme::ControlBackground(),
            DarkTheme::TextColor());
        DarkTheme::ApplyDarkControlTheme(state->fileList);
        DarkTheme::ApplyDarkControlTheme(state->messageEdit);
        ListView_SetExtendedListViewStyle(
            state->fileList,
            LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_CHECKBOXES);
        ListView_SetBkColor(state->fileList, DarkTheme::ControlBackground());
        ListView_SetTextBkColor(state->fileList, DarkTheme::ControlBackground());
        ListView_SetTextColor(state->fileList, DarkTheme::TextColor());
        SetListViewColumn(state->fileList, 0, 200, L"Files");
        state->editProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(state->messageEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(CommitComposeEditProc)));

        state->initializingChecks = true;
        state->checked.assign(state->diffs.size(), true);
        for (size_t i = 0; i < state->diffs.size(); ++i) {
            LVITEMW item{};
            item.mask = LVIF_TEXT | LVIF_PARAM;
            item.iItem = static_cast<int>(i);
            const std::wstring label = BuildCommitFileLabel(state->diffs[i]);
            item.pszText = const_cast<LPWSTR>(label.c_str());
            item.lParam = static_cast<LPARAM>(i);
            ListView_InsertItem(state->fileList, &item);
            ListView_SetCheckState(state->fileList, static_cast<int>(i), TRUE);
        }
        state->initializingChecks = false;
        state->selectAllActive = !state->diffs.empty();
        UpdateCommitComposeSelectAllButton(state);
        UpdateCommitComposeOkState(state);
        UpdateCommitComposeResetState(state);
        SetFocus(state->messageEdit);
        return 0;
    }
    case WM_SIZE:
        if (state != nullptr) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int padding = 12;
            const int footerHeight = 34;
            const int labelHeight = 24;
            const int columnGap = 12;
            const int topRowHeight = 30;
            const int leftWidth = (rc.right - padding * 2 - columnGap) * 38 / 100;
            const int rightX = padding + leftWidth + columnGap;
            const int rightWidth = rc.right - rightX - padding;
            const int contentTop = padding + topRowHeight + 6;
            const int contentHeight = rc.bottom - contentTop - padding * 2 - footerHeight;
            const int selectAllWidth = 112;

            MoveWindow(state->hintLabel, padding, padding, leftWidth - selectAllWidth - 8, labelHeight, TRUE);
            MoveWindow(state->selectAllButton, padding + leftWidth - selectAllWidth, padding, selectAllWidth, topRowHeight, TRUE);
            MoveWindow(state->messageLabel, rightX, padding, rightWidth, labelHeight, TRUE);
            MoveWindow(state->fileList, padding, contentTop, leftWidth, contentHeight, TRUE);
            MoveWindow(state->messageEdit, rightX, contentTop, rightWidth, contentHeight, TRUE);
            MoveWindow(state->resetButton, padding, rc.bottom - padding - footerHeight, 96, footerHeight, TRUE);
            MoveWindow(state->cancelButton, rc.right - padding - 96, rc.bottom - padding - footerHeight, 96, footerHeight, TRUE);
            MoveWindow(state->okButton, rc.right - padding - 96 - 104, rc.bottom - padding - footerHeight, 96, footerHeight, TRUE);
            ListView_SetColumnWidth(state->fileList, 0, std::max(180, leftWidth - 24));
        }
        return 0;
    case WM_NOTIFY: {
        auto* header = reinterpret_cast<NMHDR*>(lParam);
        if (state != nullptr && header != nullptr && header->hwndFrom == state->fileList) {
            if (header->code == LVN_ITEMCHANGED) {
                if (state->initializingChecks) {
                    return 0;
                }
                const int count = ListView_GetItemCount(state->fileList);
                bool allChecked = count > 0;
                for (int i = 0; i < count && i < static_cast<int>(state->checked.size()); ++i) {
                    state->checked[i] = ListView_GetCheckState(state->fileList, i) != FALSE;
                    if (!state->checked[i]) {
                        allChecked = false;
                    }
                }
                state->selectAllActive = allChecked;
                UpdateCommitComposeSelectAllButton(state);
                UpdateCommitComposeOkState(state);
                UpdateCommitComposeResetState(state);
                return 0;
            }
            if (header->code == NM_DBLCLK) {
                const int index = ListView_GetNextItem(state->fileList, -1, LVNI_SELECTED);
                if (index >= 0 && index < static_cast<int>(state->diffs.size())) {
                    const CommitFileDiff& diff = state->diffs[index];
                    const std::wstring beforePath = diff.status == L'A'
                        ? L""
                        : (diff.status == L'R' ? diff.oldPath : diff.patchPath);
                    const std::wstring afterPath = diff.status == L'D'
                        ? L""
                        : (diff.status == L'R' ? diff.newPath : diff.patchPath);

                    ShowDiffWindowAsync(
                        hwnd,
                        L"Diff - " + BuildCommitFileLabel(diff),
                        state->repoPath,
                        beforePath.empty() ? L"" : L"HEAD",
                        beforePath,
                        L"",
                        afterPath,
                        true,
                        state->uiFont,
                        state->codeFont);
                }
                return 0;
            }
            if (header->code == NM_CUSTOMDRAW) {
                auto* draw = reinterpret_cast<NMLVCUSTOMDRAW*>(lParam);
                if (draw->nmcd.dwDrawStage == CDDS_PREPAINT) {
                    return CDRF_NOTIFYITEMDRAW;
                }
                if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                    const size_t itemIndex = static_cast<size_t>(draw->nmcd.dwItemSpec);
                    if (itemIndex < state->diffs.size()) {
                        draw->clrText = GetCommitStatusColor(state->diffs[itemIndex].status);
                    } else {
                        draw->clrText = DarkTheme::TextColor();
                    }
                    draw->clrTextBk = DarkTheme::ControlBackground();
                    return CDRF_DODEFAULT;
                }
            }
        }
        break;
    }
    case WM_CONTEXTMENU:
        if (state != nullptr && reinterpret_cast<HWND>(wParam) == state->fileList) {
            ShowCommitComposeFileContextMenu(hwnd, state, lParam);
            return 0;
        }
        break;
    case WM_COMMAND:
        if (LOWORD(wParam) == 4303 && state != nullptr) {
            const int count = ListView_GetItemCount(state->fileList);
            state->selectAllActive = !state->selectAllActive;
            for (int i = 0; i < count; ++i) {
                ListView_SetCheckState(state->fileList, i, state->selectAllActive ? TRUE : FALSE);
                if (i < static_cast<int>(state->checked.size())) {
                    state->checked[i] = state->selectAllActive;
                }
            }
            UpdateCommitComposeSelectAllButton(state);
            UpdateCommitComposeOkState(state);
            UpdateCommitComposeResetState(state);
            return 0;
        }
        if (LOWORD(wParam) == 4304 && state != nullptr) {
            if (!ShowDarkConfirmDialog(
                    hwnd,
                    reinterpret_cast<HINSTANCE>(GetWindowLongPtrW(hwnd, GWLP_HINSTANCE)),
                    state->uiFont,
                    L"Confirm Reset",
                    L"Reset the checked files to HEAD?\r\n\r\nThis will discard their current working tree and staged changes.",
                    L"Reset")) {
                return 0;
            }

            std::vector<std::wstring> restorePaths;
            std::vector<std::wstring> removePaths;
            for (size_t i = 0; i < state->diffs.size() && i < state->checked.size(); ++i) {
                if (!state->checked[i]) {
                    continue;
                }

                const CommitFileDiff& diff = state->diffs[i];
                if (diff.status == L'A') {
                    if (!diff.patchPath.empty()) {
                        removePaths.push_back(diff.patchPath);
                    }
                    continue;
                }

                if (diff.status == L'R') {
                    if (!diff.oldPath.empty()) {
                        restorePaths.push_back(diff.oldPath);
                    }
                    if (!diff.newPath.empty() && diff.newPath != diff.oldPath) {
                        restorePaths.push_back(diff.newPath);
                    }
                    continue;
                }

                const std::wstring& path = diff.status == L'D' ? diff.oldPath : diff.patchPath;
                if (!path.empty()) {
                    restorePaths.push_back(path);
                }
            }

            bool success = true;
            std::wstring output;
            if (!restorePaths.empty()) {
                std::vector<std::wstring> args = {L"restore", L"--source=HEAD", L"--staged", L"--worktree", L"--"};
                args.insert(args.end(), restorePaths.begin(), restorePaths.end());
                const GitCommandResult result = GitRunner::RunGitCommand(state->repoPath, args);
                success = result.success;
                output += result.output;
            }
            if (success && !removePaths.empty()) {
                std::vector<std::wstring> args = {L"clean", L"-f", L"--"};
                args.insert(args.end(), removePaths.begin(), removePaths.end());
                const GitCommandResult result = GitRunner::RunGitCommand(state->repoPath, args);
                success = result.success;
                output += result.output;
            }

            if (!success) {
                const std::wstring details = output.empty() ? L"Failed to reset selected files to HEAD." : output;
                MessageBoxW(hwnd, details.c_str(), state->title.c_str(), MB_ICONERROR);
                return 0;
            }

            ReloadCommitComposeFileList(state);
            return 0;
        }
        if (LOWORD(wParam) == IDOK && state != nullptr) {
            const int length = GetWindowTextLengthW(state->messageEdit);
            std::wstring text(static_cast<size_t>(length), L'\0');
            if (length > 0) {
                std::vector<wchar_t> buffer(static_cast<size_t>(length) + 1, L'\0');
                GetWindowTextW(state->messageEdit, buffer.data(), length + 1);
                text.assign(buffer.data());
            }
            state->selectedPaths = GetCommitComposeSelectedPaths(state);
            state->selectedCommitPaths = GetCommitComposeCommitPaths(state);
            if (state->selectedPaths.empty()) {
                UpdateCommitComposeOkState(state);
                return 0;
            }
            state->message = text;
            state->accepted = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, DarkTheme::WindowBrush());
        return 1;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (state != nullptr && state->parent != nullptr && IsWindow(state->parent)) {
            EnableWindow(state->parent, TRUE);
            SetForegroundWindow(state->parent);
            SetActiveWindow(state->parent);
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK SquashComposeWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<SquashComposeWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = reinterpret_cast<SquashComposeWindowState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        DarkTheme::ApplyTitleBar(hwnd);

        state->hintLabel = CreateWindowExW(
            0, L"STATIC", L"合并最近的未 push 提交，只能从最新提交开始连续选择。",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->selectAllButton = CreateWindowExW(
            0, L"BUTTON", L"全选",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(4403), cs->hInstance, nullptr);
        state->messageLabel = CreateWindowExW(
            0, L"STATIC", L"新提交信息",
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->commitList = CreateWindowExW(
            0, WC_LISTVIEWW, L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(4401), cs->hInstance, nullptr);
        state->messageEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, state->message.c_str(),
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_TABSTOP,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(4402), cs->hInstance, nullptr);
        state->okButtonControl.Create(hwnd, IDOK, L"OK", BuildDarkUiTheme());
        state->okButton = state->okButtonControl.hwnd();
        state->cancelButtonControl.Create(hwnd, IDCANCEL, L"Cancel", BuildDarkUiTheme());
        state->cancelButton = state->cancelButtonControl.hwnd();

        SendMessageW(state->hintLabel, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        SendMessageW(state->selectAllButton, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        SendMessageW(state->messageLabel, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        SendMessageW(state->commitList, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        ConfigureRichEditColors(state->messageEdit, state->uiFont, DarkTheme::ControlBackground(), DarkTheme::TextColor());
        DarkTheme::ApplyDarkControlTheme(state->commitList);
        DarkTheme::ApplyDarkControlTheme(state->messageEdit);
        ListView_SetExtendedListViewStyle(
            state->commitList,
            LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_CHECKBOXES);
        ListView_SetBkColor(state->commitList, DarkTheme::ControlBackground());
        ListView_SetTextBkColor(state->commitList, DarkTheme::ControlBackground());
        ListView_SetTextColor(state->commitList, DarkTheme::TextColor());
        SetListViewColumn(state->commitList, 0, 240, L"Commits");
        state->editProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(state->messageEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(SquashComposeEditProc)));

        state->checked.assign(state->commits.size(), false);
        for (size_t i = 0; i < state->commits.size(); ++i) {
            LVITEMW item{};
            item.mask = LVIF_TEXT | LVIF_PARAM;
            item.iItem = static_cast<int>(i);
            const std::wstring label = BuildSquashCommitLabel(state->commits[i]);
            item.pszText = const_cast<LPWSTR>(label.c_str());
            item.lParam = static_cast<LPARAM>(i);
            ListView_InsertItem(state->commitList, &item);
            ListView_SetCheckState(state->commitList, static_cast<int>(i), FALSE);
        }

        UpdateSquashComposeOkState(state);
        UpdateSquashComposeMessageFromSelection(state);
        SetFocus(state->messageEdit);
        return 0;
    }
    case WM_SIZE:
        if (state != nullptr) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int padding = 12;
            const int footerHeight = 34;
            const int labelHeight = 24;
            const int columnGap = 12;
            const int topRowHeight = 30;
            const int leftWidth = (rc.right - padding * 2 - columnGap) * 6 / 10;
            const int rightX = padding + leftWidth + columnGap;
            const int rightWidth = rc.right - rightX - padding;
            const int contentTop = padding + labelHeight + 6;
            const int contentHeight = rc.bottom - contentTop - padding * 3 - footerHeight - topRowHeight;
            const int selectAllWidth = 112;

            MoveWindow(state->hintLabel, padding, padding, leftWidth, labelHeight, TRUE);
            MoveWindow(state->messageLabel, rightX, padding, rightWidth, labelHeight, TRUE);
            MoveWindow(state->commitList, padding, contentTop, leftWidth, contentHeight, TRUE);
            MoveWindow(state->messageEdit, rightX, contentTop, rightWidth, contentHeight, TRUE);
            MoveWindow(state->selectAllButton, padding, rc.bottom - padding - footerHeight, selectAllWidth, footerHeight, TRUE);
            MoveWindow(state->cancelButton, rc.right - padding - 96, rc.bottom - padding - footerHeight, 96, footerHeight, TRUE);
            MoveWindow(state->okButton, rc.right - padding - 96 - 104, rc.bottom - padding - footerHeight, 96, footerHeight, TRUE);
            ListView_SetColumnWidth(state->commitList, 0, std::max(220, leftWidth - 24));
        }
        return 0;
    case WM_NOTIFY: {
        auto* header = reinterpret_cast<NMHDR*>(lParam);
        if (state != nullptr && header != nullptr && header->hwndFrom == state->commitList) {
            if (header->code == LVN_ITEMCHANGED) {
                const int count = ListView_GetItemCount(state->commitList);
                for (int i = 0; i < count && i < static_cast<int>(state->checked.size()); ++i) {
                    state->checked[i] = ListView_GetCheckState(state->commitList, i) != FALSE;
                }
                UpdateSquashComposeOkState(state);
                UpdateSquashComposeMessageFromSelection(state);
                return 0;
            }
            if (header->code == NM_CUSTOMDRAW) {
                auto* draw = reinterpret_cast<NMLVCUSTOMDRAW*>(lParam);
                if (draw->nmcd.dwDrawStage == CDDS_PREPAINT) {
                    return CDRF_NOTIFYITEMDRAW;
                }
                if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                    draw->clrText = DarkTheme::TextColor();
                    draw->clrTextBk = DarkTheme::ControlBackground();
                    return CDRF_DODEFAULT;
                }
            }
        }
        break;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == 4403 && state != nullptr) {
            const int count = ListView_GetItemCount(state->commitList);
            bool shouldSelectAll = false;
            for (int i = 0; i < count; ++i) {
                if (!ListView_GetCheckState(state->commitList, i)) {
                    shouldSelectAll = true;
                    break;
                }
            }
            for (int i = 0; i < count; ++i) {
                ListView_SetCheckState(state->commitList, i, shouldSelectAll ? TRUE : FALSE);
                if (i < static_cast<int>(state->checked.size())) {
                    state->checked[i] = shouldSelectAll;
                }
            }
            UpdateSquashComposeOkState(state);
            UpdateSquashComposeMessageFromSelection(state);
            return 0;
        }
        if (LOWORD(wParam) == IDOK && state != nullptr) {
            const int length = GetWindowTextLengthW(state->messageEdit);
            std::wstring text(static_cast<size_t>(length), L'\0');
            if (length > 0) {
                std::vector<wchar_t> buffer(static_cast<size_t>(length) + 1, L'\0');
                GetWindowTextW(state->messageEdit, buffer.data(), length + 1);
                text.assign(buffer.data());
            }
            state->message = text;
            state->accepted = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, DarkTheme::WindowBrush());
        return 1;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (state != nullptr && state->parent != nullptr && IsWindow(state->parent)) {
            EnableWindow(state->parent, TRUE);
            SetForegroundWindow(state->parent);
            SetActiveWindow(state->parent);
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK CloneWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<CloneWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = reinterpret_cast<CloneWindowState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        DarkTheme::ApplyTitleBar(hwnd);

        state->urlLabel = CreateWindowExW(0, L"STATIC", L"Repository URL", WS_CHILD | WS_VISIBLE,
                                          0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->urlEditControl.Create(
            hwnd, 4501, state->repoUrl, BuildDarkUiTheme(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL);
        state->urlEdit = state->urlEditControl.hwnd();
        state->pathLabel = CreateWindowExW(0, L"STATIC", L"Save To", WS_CHILD | WS_VISIBLE,
                                           0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->pathEditControl.Create(
            hwnd, 4502, state->targetDirectory, BuildDarkUiTheme(),
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL | ES_READONLY);
        state->pathEdit = state->pathEditControl.hwnd();
        state->browseButtonControl.Create(hwnd, 4503, L"Browse", BuildDarkUiTheme());
        state->browseButton = state->browseButtonControl.hwnd();
        state->okButtonControl.Create(hwnd, IDOK, L"OK", BuildDarkUiTheme());
        state->okButton = state->okButtonControl.hwnd();
        state->cancelButtonControl.Create(hwnd, IDCANCEL, L"Cancel", BuildDarkUiTheme());
        state->cancelButton = state->cancelButtonControl.hwnd();

        HWND controls[] = {state->urlLabel, state->urlEdit, state->pathLabel, state->pathEdit,
                           state->browseButton, state->okButton, state->cancelButton};
        for (HWND control : controls) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        }
        SetFocus(state->urlEditControl.edit_hwnd());
        return 0;
    }
    case WM_SIZE:
        if (state != nullptr) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int padding = 12;
            const int labelHeight = 20;
            const int editHeight = 28;
            const int buttonHeight = 32;
            const int browseWidth = 92;
            const int footerY = rc.bottom - padding - buttonHeight;
            const int contentWidth = rc.right - padding * 2;
            MoveWindow(state->urlLabel, padding, padding, contentWidth, labelHeight, TRUE);
            MoveWindow(state->urlEdit, padding, padding + labelHeight + 4, contentWidth, editHeight, TRUE);
            MoveWindow(state->pathLabel, padding, padding + 64, contentWidth, labelHeight, TRUE);
            MoveWindow(state->pathEdit, padding, padding + 64 + labelHeight + 4, contentWidth - browseWidth - 8, editHeight, TRUE);
            MoveWindow(state->browseButton, rc.right - padding - browseWidth, padding + 64 + labelHeight + 4, browseWidth, editHeight, TRUE);
            MoveWindow(state->cancelButton, rc.right - padding - 96, footerY, 96, buttonHeight, TRUE);
            MoveWindow(state->okButton, rc.right - padding - 200, footerY, 96, buttonHeight, TRUE);
        }
        return 0;
    case WM_COMMAND:
        if (state != nullptr && LOWORD(wParam) == 4503) {
            const std::wstring selectedPath =
                SelectFolderModern(hwnd, L"Select clone destination", state->targetDirectory);
            if (!selectedPath.empty()) {
                state->targetDirectory = selectedPath;
                state->pathEditControl.SetText(state->targetDirectory);
            }
            return 0;
        }
        if (state != nullptr && LOWORD(wParam) == IDOK) {
            state->repoUrl = state->urlEditControl.GetText();
            state->targetDirectory = state->pathEditControl.GetText();
            state->accepted = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::WindowBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::WindowBrush());
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, DarkTheme::WindowBrush());
        return 1;
    }
    case WM_DESTROY:
        if (state != nullptr && state->parent != nullptr && IsWindow(state->parent)) {
            EnableWindow(state->parent, TRUE);
            SetForegroundWindow(state->parent);
            SetActiveWindow(state->parent);
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK DeleteBranchWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<DeleteBranchWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = reinterpret_cast<DeleteBranchWindowState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        DarkTheme::ApplyTitleBar(hwnd);

        state->hintLabel = CreateWindowExW(0, L"STATIC", state->hintText.c_str(),
                                           WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->branchList = CreateWindowExW(0, L"LISTBOX", L"",
                                            WS_CHILD | WS_VISIBLE | WS_TABSTOP | LBS_NOTIFY | WS_VSCROLL,
                                            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(4601), cs->hInstance, nullptr);
        state->deleteButtonControl.Create(hwnd, IDOK, state->actionButtonText.c_str(), BuildDarkUiTheme());
        state->deleteButton = state->deleteButtonControl.hwnd();
        state->cancelButtonControl.Create(hwnd, IDCANCEL, L"Cancel", BuildDarkUiTheme());
        state->cancelButton = state->cancelButtonControl.hwnd();

        HWND controls[] = {state->hintLabel, state->branchList, state->deleteButton, state->cancelButton};
        for (HWND control : controls) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        }

        for (const auto& branch : state->branches) {
            SendMessageW(state->branchList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(branch.c_str()));
        }
        if (!state->branches.empty()) {
            SendMessageW(state->branchList, LB_SETCURSEL, 0, 0);
        }
        DarkTheme::ApplyDarkControlTheme(state->branchList);
        return 0;
    }
    case WM_SIZE:
        if (state != nullptr) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int padding = 12;
            const int buttonHeight = 32;
            MoveWindow(state->hintLabel, padding, padding, rc.right - padding * 2, 22, TRUE);
            MoveWindow(state->branchList, padding, 40, rc.right - padding * 2, rc.bottom - 40 - padding * 2 - buttonHeight, TRUE);
            MoveWindow(state->cancelButton, rc.right - padding - 96, rc.bottom - padding - buttonHeight, 96, buttonHeight, TRUE);
            MoveWindow(state->deleteButton, rc.right - padding - 200, rc.bottom - padding - buttonHeight, 96, buttonHeight, TRUE);
        }
        return 0;
    case WM_COMMAND:
        if (state != nullptr && LOWORD(wParam) == IDOK) {
            const int index = static_cast<int>(SendMessageW(state->branchList, LB_GETCURSEL, 0, 0));
            if (index >= 0 && index < static_cast<int>(state->branches.size())) {
                state->selectedBranch = state->branches[index];
                state->accepted = true;
                DestroyWindow(hwnd);
            }
            return 0;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, DarkTheme::WindowBrush());
        return 1;
    }
    case WM_DESTROY:
        if (state != nullptr && state->parent != nullptr && IsWindow(state->parent)) {
            EnableWindow(state->parent, TRUE);
            SetForegroundWindow(state->parent);
            SetActiveWindow(state->parent);
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK CommitDetailWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<CommitDetailWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = reinterpret_cast<CommitDetailWindowState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        DarkTheme::ApplyTitleBar(hwnd);

        state->summaryEdit = CreateWindowExW(
            WS_EX_CLIENTEDGE, MSFTEDIT_CLASS, state->summary.c_str(),
            WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY |
                ES_NOHIDESEL | WS_VSCROLL,
            0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->fileList = CreateWindowExW(
            WS_EX_CLIENTEDGE, L"LISTBOX", L"",
            WS_CHILD | WS_VISIBLE | LBS_NOTIFY | LBS_OWNERDRAWFIXED | WS_VSCROLL,
            0, 0, 0, 0, hwnd, reinterpret_cast<HMENU>(4101), cs->hInstance, nullptr);

        ConfigureRichEditColors(
            state->summaryEdit,
            state->uiFont,
            DarkTheme::ControlBackground(),
            DarkTheme::TextColor());
        SendMessageW(state->fileList, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        DarkTheme::ApplyDarkControlTheme(state->summaryEdit);
        DarkTheme::DisableVisualTheme(state->fileList);

        for (size_t i = 0; i < state->diffs.size(); ++i) {
            const int itemIndex = static_cast<int>(SendMessageW(
                state->fileList, LB_ADDSTRING, 0,
                reinterpret_cast<LPARAM>(BuildCommitFileLabel(state->diffs[i]).c_str())));
            SendMessageW(state->fileList, LB_SETITEMDATA, itemIndex, static_cast<LPARAM>(i));
        }
        return 0;
    }
    case WM_SIZE:
        if (state != nullptr) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int padding = 12;
            const int topHeight = (rc.bottom - rc.top) * 38 / 100;
            const int bottomTop = padding + topHeight + padding;
            const int bottomHeight = rc.bottom - bottomTop - padding;
            MoveWindow(state->summaryEdit, padding, padding, rc.right - padding * 2, topHeight, TRUE);
            MoveWindow(state->fileList, padding, bottomTop, rc.right - padding * 2, bottomHeight, TRUE);
        }
        return 0;
    case WM_COMMAND:
        if (state != nullptr && reinterpret_cast<HWND>(lParam) == state->fileList) {
            if (HIWORD(wParam) == LBN_DBLCLK) {
                const int index = static_cast<int>(SendMessageW(state->fileList, LB_GETCURSEL, 0, 0));
                if (index >= 0 && index < static_cast<int>(state->diffs.size())) {
                    const CommitFileDiff& diff = state->diffs[index];
                    std::wstring beforeContent;
                    std::wstring afterContent;
                    const std::wstring diffKey = diff.path;
                    const bool hasCachedContent = state->cacheDatabase->GetDiffContent(
                        state->repoPath, state->commitHash, diffKey, &beforeContent, &afterContent);

                    if (hasCachedContent) {
                        ShowDiffWindow(
                            hwnd,
                            L"Diff - " + BuildCommitFileLabel(diff),
                            beforeContent,
                            afterContent,
                            state->uiFont,
                            state->codeFont);
                    } else {
                        const std::wstring parentRevision = state->commitHash + L"^";
                        const std::wstring beforePath = diff.status == L'A'
                            ? L""
                            : (diff.status == L'R' ? diff.oldPath : diff.patchPath);
                        const std::wstring afterPath = diff.status == L'D'
                            ? L""
                            : (diff.status == L'R' ? diff.newPath : diff.patchPath);
                        ShowDiffWindowAsync(
                            hwnd,
                            L"Diff - " + BuildCommitFileLabel(diff),
                            state->repoPath,
                            beforePath.empty() ? L"" : parentRevision,
                            beforePath,
                            afterPath.empty() ? L"" : state->commitHash,
                            afterPath,
                            false,
                            state->uiFont,
                            state->codeFont,
                            state->cacheDatabase,
                            state->commitHash,
                            diffKey);
                    }
                }
                return 0;
            }
            return 0;
        }
        break;
    case WM_DRAWITEM: {
        const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
        if (state != nullptr && dis != nullptr && dis->hwndItem == state->fileList) {
            RECT rect = dis->rcItem;
            const bool selected = (dis->itemState & ODS_SELECTED) != 0;
            HBRUSH brush = CreateSolidBrush(selected ? DarkTheme::AccentBackground() : DarkTheme::ControlBackground());
            FillRect(dis->hDC, &rect, brush);
            DeleteObject(brush);

            if (dis->itemID != static_cast<UINT>(-1) && dis->itemID < state->diffs.size()) {
                SetBkMode(dis->hDC, TRANSPARENT);
                SetTextColor(dis->hDC, GetCommitStatusColor(state->diffs[dis->itemID].status));
                HGDIOBJ oldFont = SelectObject(dis->hDC, state->uiFont);
                rect.left += 16;
                DrawTextW(
                    dis->hDC,
                    BuildCommitFileLabel(state->diffs[dis->itemID]).c_str(),
                    -1,
                    &rect,
                    DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS);
                SelectObject(dis->hDC, oldFont);
            }
            return TRUE;
        }
        break;
    }
    case WM_MEASUREITEM: {
        auto* mis = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (state != nullptr && mis != nullptr && mis->CtlType == ODT_LISTBOX) {
            mis->itemHeight = 34;
            return TRUE;
        }
        break;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, DarkTheme::WindowBrush());
        return 1;
    }
    case WM_DESTROY: {
        HWND owner = GetWindow(hwnd, GW_OWNER);
        if (owner != nullptr && IsWindow(owner)) {
            ShowWindow(owner, SW_SHOW);
            SetWindowPos(owner, HWND_TOP, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            SetForegroundWindow(owner);
            SetActiveWindow(owner);
        }
        delete state;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    }
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK ConfirmWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<ConfirmWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_CREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        state = reinterpret_cast<ConfirmWindowState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        DarkTheme::ApplyTitleBar(hwnd);

        state->messageLabel = CreateWindowExW(
            0, L"STATIC", state->message.c_str(),
            WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, nullptr, cs->hInstance, nullptr);
        state->confirmButtonControl.Create(hwnd, IDOK, L"Confirm", BuildDangerButtonTheme());
        state->confirmButton = state->confirmButtonControl.hwnd();
        state->cancelButtonControl.Create(hwnd, IDCANCEL, L"Cancel", BuildDarkUiTheme());
        state->cancelButton = state->cancelButtonControl.hwnd();

        HWND controls[] = {state->messageLabel, state->confirmButton, state->cancelButton};
        for (HWND control : controls) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(state->uiFont), TRUE);
        }
        return 0;
    }
    case WM_SIZE:
        if (state != nullptr) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int padding = 16;
            const int buttonHeight = 34;
            MoveWindow(state->messageLabel, padding, padding, rc.right - padding * 2, 78, TRUE);
            MoveWindow(state->cancelButton, rc.right - padding - 96, rc.bottom - padding - buttonHeight, 96, buttonHeight, TRUE);
            MoveWindow(state->confirmButton, rc.right - padding - 200, rc.bottom - padding - buttonHeight, 96, buttonHeight, TRUE);
        }
        return 0;
    case WM_COMMAND:
        if (state != nullptr && LOWORD(wParam) == IDOK) {
            state->accepted = true;
            DestroyWindow(hwnd);
            return 0;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            DestroyWindow(hwnd);
            return 0;
        }
        break;
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, DarkTheme::WindowBrush());
        return 1;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (state != nullptr && state->parent != nullptr && IsWindow(state->parent)) {
            EnableWindow(state->parent, TRUE);
            SetForegroundWindow(state->parent);
            SetActiveWindow(state->parent);
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

INT_PTR CALLBACK PromptDialogProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<PromptDialogState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_INITDIALOG: {
        state = reinterpret_cast<PromptDialogState*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
        SetWindowTextW(hwnd, state->title.c_str());
        SetDlgItemTextW(hwnd, 1001, state->prompt.c_str());
        SetDlgItemTextW(hwnd, 1002, state->text.c_str());
        SendDlgItemMessageW(hwnd, 1002, EM_SETLIMITTEXT, 8192, 0);
        HWND parent = GetParent(hwnd);
        if (parent != nullptr) {
            RECT parentRect{};
            RECT dialogRect{};
            GetWindowRect(parent, &parentRect);
            GetWindowRect(hwnd, &dialogRect);
            const int dialogWidth = dialogRect.right - dialogRect.left;
            const int dialogHeight = dialogRect.bottom - dialogRect.top;
            const int x = parentRect.left + ((parentRect.right - parentRect.left) - dialogWidth) / 2;
            const int y = parentRect.top + ((parentRect.bottom - parentRect.top) - dialogHeight) / 2;
            SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOZORDER | SWP_NOSIZE);
        }
        if (state->multiline) {
            HWND edit = GetDlgItem(hwnd, 1002);
            state->editProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(PromptEditProc)));
            SendMessageW(hwnd, DM_SETDEFID, 0, 0);
            SetFocus(edit);
            return FALSE;
        }
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == IDOK && state != nullptr) {
            wchar_t buffer[1024] = {};
            GetDlgItemTextW(hwnd, 1002, buffer, 1024);
            state->text = buffer;
            state->accepted = true;
            EndDialog(hwnd, IDOK);
            return TRUE;
        }
        if (LOWORD(wParam) == IDCANCEL) {
            EndDialog(hwnd, IDCANCEL);
            return TRUE;
        }
        break;
    default:
        break;
    }
    return FALSE;
}

std::vector<BYTE> BuildPromptDialogTemplate(bool multiline) {
    std::vector<BYTE> bytes(2048, 0);
    auto* dlg = reinterpret_cast<DLGTEMPLATE*>(bytes.data());
    dlg->style = WS_POPUP | WS_BORDER | WS_SYSMENU | DS_MODALFRAME | WS_CAPTION | DS_SETFONT;
    dlg->cdit = 4;
    dlg->x = 10;
    dlg->y = 10;
    dlg->cx = multiline ? 260 : 220;
    dlg->cy = multiline ? 130 : 80;

    WORD* cursor = reinterpret_cast<WORD*>(dlg + 1);
    *cursor++ = 0;
    *cursor++ = 0;
    *cursor++ = 0;
    *cursor++ = 9;
    const wchar_t fontName[] = L"Segoe UI";
    for (wchar_t ch : fontName) {
        *cursor++ = ch;
    }

    auto alignToDword = [&cursor]() {
        ULONG_PTR value = reinterpret_cast<ULONG_PTR>(cursor);
        value = (value + 3) & ~static_cast<ULONG_PTR>(3);
        cursor = reinterpret_cast<WORD*>(value);
    };

    auto addControl = [&cursor, &alignToDword](
                          DWORD style, short x, short y, short cx, short cy,
                          WORD id, WORD classAtom, const wchar_t* text) {
        alignToDword();
        auto* item = reinterpret_cast<DLGITEMTEMPLATE*>(cursor);
        item->style = style;
        item->x = x;
        item->y = y;
        item->cx = cx;
        item->cy = cy;
        item->id = id;
        cursor = reinterpret_cast<WORD*>(item + 1);
        *cursor++ = 0xFFFF;
        *cursor++ = classAtom;
        while (*text != L'\0') {
            *cursor++ = *text++;
        }
        *cursor++ = 0;
        *cursor++ = 0;
    };

    if (multiline) {
        addControl(WS_CHILD | WS_VISIBLE, 8, 8, 236, 10, 1001, 0x0082, L"Prompt");
        addControl(WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_VSCROLL | WS_TABSTOP,
                   8, 24, 236, 62, 1002, 0x0081, L"");
        addControl(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 108, 96, 60, 14, IDOK, 0x0080, L"OK");
        addControl(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 184, 96, 60, 14, IDCANCEL, 0x0080, L"Cancel");
    } else {
        addControl(WS_CHILD | WS_VISIBLE, 8, 8, 200, 10, 1001, 0x0082, L"Prompt");
        addControl(WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, 8, 24, 200, 14, 1002, 0x0081, L"");
        addControl(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, 72, 48, 60, 14, IDOK, 0x0080, L"OK");
        addControl(WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 148, 48, 60, 14, IDCANCEL, 0x0080, L"Cancel");
    }

    bytes.resize(reinterpret_cast<BYTE*>(cursor) - bytes.data());
    return bytes;
}

}  // namespace

MainWindow::MainWindow() = default;

void MainWindow::ReleaseSharedResources() {
    ReleaseSharedGdiPlusResources();
}

bool MainWindow::Create(HINSTANCE instance, int nCmdShow) {
    instance_ = instance;
    projectStore_.Load();
    cacheDatabase_.SetPath(GetExecutableDirectory() + L"\\GitVisualTool.cache.db");
    cacheDatabase_.Load();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWindow::WindowProc;
    wc.hInstance = instance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = DarkTheme::WindowBrush();
    wc.lpszClassName = kMainWindowClass;
    wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_APP_ICON));
    wc.hIconSm = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_APP_ICON));
    RegisterClassExW(&wc);

    WNDCLASSEXW scrollClass{};
    scrollClass.cbSize = sizeof(scrollClass);
    scrollClass.lpfnWndProc = MainWindow::LogScrollBarProc;
    scrollClass.hInstance = instance_;
    scrollClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    scrollClass.hbrBackground = DarkTheme::PanelBrush();
    scrollClass.lpszClassName = kDarkScrollBarClass;
    RegisterClassExW(&scrollClass);

    WNDCLASSEXW detailClass{};
    detailClass.cbSize = sizeof(detailClass);
    detailClass.lpfnWndProc = CommitDetailWindowProc;
    detailClass.hInstance = instance_;
    detailClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    detailClass.hbrBackground = DarkTheme::WindowBrush();
    detailClass.lpszClassName = kCommitDetailWindowClass;
    RegisterClassExW(&detailClass);

    WNDCLASSEXW diffClass{};
    diffClass.cbSize = sizeof(diffClass);
    diffClass.lpfnWndProc = DiffContentWindowProc;
    diffClass.hInstance = instance_;
    diffClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    diffClass.hbrBackground = DarkTheme::WindowBrush();
    diffClass.lpszClassName = kDiffContentWindowClass;
    RegisterClassExW(&diffClass);

    WNDCLASSEXW composeClass{};
    composeClass.cbSize = sizeof(composeClass);
    composeClass.lpfnWndProc = CommitComposeWindowProc;
    composeClass.hInstance = instance_;
    composeClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    composeClass.hbrBackground = DarkTheme::WindowBrush();
    composeClass.lpszClassName = kCommitComposeWindowClass;
    RegisterClassExW(&composeClass);

    WNDCLASSEXW revertConflictClass{};
    revertConflictClass.cbSize = sizeof(revertConflictClass);
    revertConflictClass.lpfnWndProc = RevertConflictWindowProc;
    revertConflictClass.hInstance = instance_;
    revertConflictClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    revertConflictClass.hbrBackground = DarkTheme::WindowBrush();
    revertConflictClass.lpszClassName = kRevertConflictWindowClass;
    RegisterClassExW(&revertConflictClass);

    WNDCLASSEXW revertMessageClass{};
    revertMessageClass.cbSize = sizeof(revertMessageClass);
    revertMessageClass.lpfnWndProc = RevertMessageWindowProc;
    revertMessageClass.hInstance = instance_;
    revertMessageClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    revertMessageClass.hbrBackground = DarkTheme::WindowBrush();
    revertMessageClass.lpszClassName = kRevertMessageWindowClass;
    RegisterClassExW(&revertMessageClass);

    WNDCLASSEXW confirmClass{};
    confirmClass.cbSize = sizeof(confirmClass);
    confirmClass.lpfnWndProc = ConfirmWindowProc;
    confirmClass.hInstance = instance_;
    confirmClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    confirmClass.hbrBackground = DarkTheme::WindowBrush();
    confirmClass.lpszClassName = kConfirmWindowClass;
    RegisterClassExW(&confirmClass);

    WNDCLASSEXW squashClass{};
    squashClass.cbSize = sizeof(squashClass);
    squashClass.lpfnWndProc = SquashComposeWindowProc;
    squashClass.hInstance = instance_;
    squashClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    squashClass.hbrBackground = DarkTheme::WindowBrush();
    squashClass.lpszClassName = kSquashComposeWindowClass;
    RegisterClassExW(&squashClass);

    WNDCLASSEXW cloneClass{};
    cloneClass.cbSize = sizeof(cloneClass);
    cloneClass.lpfnWndProc = CloneWindowProc;
    cloneClass.hInstance = instance_;
    cloneClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cloneClass.hbrBackground = DarkTheme::WindowBrush();
    cloneClass.lpszClassName = kCloneWindowClass;
    RegisterClassExW(&cloneClass);

    WNDCLASSEXW deleteBranchClass{};
    deleteBranchClass.cbSize = sizeof(deleteBranchClass);
    deleteBranchClass.lpfnWndProc = DeleteBranchWindowProc;
    deleteBranchClass.hInstance = instance_;
    deleteBranchClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    deleteBranchClass.hbrBackground = DarkTheme::WindowBrush();
    deleteBranchClass.lpszClassName = kDeleteBranchWindowClass;
    RegisterClassExW(&deleteBranchClass);

    const int windowWidth = std::max(projectStore_.GetWindowWidth(), kMinWindowWidth);
    const int windowHeight = std::max(projectStore_.GetWindowHeight(), kMinWindowHeight);
    const RECT centeredRect = CalculateCenteredWindowRect(windowWidth, windowHeight);

    hwnd_ = CreateWindowExW(
        0,
        kMainWindowClass,
        LoadStringResource(IDS_APP_TITLE).c_str(),
        WS_OVERLAPPEDWINDOW,
        centeredRect.left,
        centeredRect.top,
        centeredRect.right - centeredRect.left,
        centeredRect.bottom - centeredRect.top,
        nullptr,
        nullptr,
        instance_,
        this);

    if (hwnd_ == nullptr) {
        return false;
    }

    HICON largeIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_APP_ICON));
    HICON smallIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_APP_ICON));
    if (largeIcon != nullptr) {
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(largeIcon));
    }
    if (smallIcon != nullptr) {
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    }

    PrepareInitialShow();
    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
    return true;
}

LRESULT CALLBACK MainWindow::WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    MainWindow* self = nullptr;
    if (message == WM_NCCREATE) {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<MainWindow*>(createStruct->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    return self != nullptr ? self->HandleMessage(message, wParam, lParam)
                           : DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK MainWindow::LogEditProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA));
    if (self != nullptr && self->defaultLogEditProc_ != nullptr) {
        if (message == WM_MOUSEWHEEL) {
            const LRESULT result = CallWindowProcW(self->defaultLogEditProc_, hwnd, message, wParam, lParam);
            self->UpdateLogScrollBar();
            return result;
        }
        const LRESULT result = CallWindowProcW(self->defaultLogEditProc_, hwnd, message, wParam, lParam);
        switch (message) {
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_LBUTTONUP:
        case WM_SIZE:
            self->UpdateLogScrollBar();
            break;
        default:
            break;
        }
        return result;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK MainWindow::LogScrollBarProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(GetParent(hwnd), GWLP_USERDATA));
    if (self == nullptr) {
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    auto calcThumbRect = [self, hwnd]() {
        RECT client{};
        GetClientRect(hwnd, &client);

        RECT thumb = client;
        const int lineCount = std::max(1, static_cast<int>(SendMessageW(self->logEdit_, EM_GETLINECOUNT, 0, 0)));
        const int visibleLines = GetVisibleLogLines(self->logEdit_, self->logFont_ != nullptr ? self->logFont_ : self->uiFont_);
        const int maxPos = std::max(0, lineCount - visibleLines);
        const int trackHeight = std::max(1, static_cast<int>(client.bottom - client.top));
        const int thumbHeight = std::max(28, (visibleLines * trackHeight) / std::max(visibleLines, lineCount));
        const int firstLine = static_cast<int>(SendMessageW(self->logEdit_, EM_GETFIRSTVISIBLELINE, 0, 0));
        const int travel = std::max(0, trackHeight - thumbHeight);
        const int thumbTop = (maxPos > 0) ? ((firstLine * travel) / maxPos) : 0;

        thumb.top = thumbTop;
        thumb.bottom = thumbTop + thumbHeight;
        return thumb;
    };

    switch (message) {
    case WM_LBUTTONDOWN: {
        SetFocus(self->logEdit_);
        SetCapture(hwnd);
        self->logScrollDragging_ = true;

        RECT thumb = calcThumbRect();
        const int mouseY = static_cast<int>(GET_Y_LPARAM(lParam));
        if (mouseY >= thumb.top && mouseY <= thumb.bottom) {
            self->logScrollDragOffsetY_ = mouseY - thumb.top;
        } else {
            self->logScrollDragOffsetY_ = thumb.bottom > thumb.top ? (thumb.bottom - thumb.top) / 2 : 0;
        }
        SendMessageW(hwnd, WM_MOUSEMOVE, 0, lParam);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (self->logScrollDragging_) {
            RECT client{};
            GetClientRect(hwnd, &client);
            RECT thumb = calcThumbRect();
            const int thumbHeight = std::max(1, static_cast<int>(thumb.bottom - thumb.top));
            const int trackHeight = std::max(1, static_cast<int>(client.bottom - client.top));
            const int travel = std::max(1, trackHeight - thumbHeight);
            const int mouseY = static_cast<int>(GET_Y_LPARAM(lParam));
            const int thumbTop = std::clamp(mouseY - self->logScrollDragOffsetY_, 0, travel);

            const int lineCount = std::max(1, static_cast<int>(SendMessageW(self->logEdit_, EM_GETLINECOUNT, 0, 0)));
            const int visibleLines = GetVisibleLogLines(self->logEdit_, self->logFont_ != nullptr ? self->logFont_ : self->uiFont_);
            const int maxPos = std::max(0, lineCount - visibleLines);
            const int target = (travel > 0) ? ((thumbTop * maxPos) / travel) : 0;
            self->ScrollLogToPosition(target);
            return 0;
        }
        break;
    case WM_LBUTTONUP:
        if (self->logScrollDragging_) {
            self->logScrollDragging_ = false;
            ReleaseCapture();
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        self->logScrollDragging_ = false;
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT client{};
        GetClientRect(hwnd, &client);

        HBRUSH trackBrush = CreateSolidBrush(RGB(33, 36, 42));
        FillRect(dc, &client, trackBrush);
        DeleteObject(trackBrush);

        RECT thumb = calcThumbRect();
        HBRUSH thumbBrush = CreateSolidBrush(self->logScrollDragging_ ? RGB(100, 108, 122) : RGB(82, 90, 102));
        FillRect(dc, &thumb, thumbBrush);
        DeleteObject(thumbBrush);
        EndPaint(hwnd, &ps);
        return 0;
    }
    default:
        break;
    }

    return DefWindowProcW(hwnd, message, wParam, lParam);
}

namespace {

void ScrollPagePopupList(HWND list, int delta) {
    const int step = delta > 0 ? -3 : 3;
    const int count = static_cast<int>(SendMessageW(list, LB_GETCOUNT, 0, 0));
    if (count <= 0) {
        return;
    }
    const int top = static_cast<int>(SendMessageW(list, LB_GETTOPINDEX, 0, 0));
    const int newTop = std::clamp(top + step, 0, count - 1);
    SendMessageW(list, LB_SETTOPINDEX, static_cast<WPARAM>(newTop), 0);
}

}  // namespace

LRESULT MainWindow::CommitPagerBarProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                                       UINT_PTR subclassId, DWORD_PTR refData) {
    auto* self = reinterpret_cast<MainWindow*>(refData);
    if (self == nullptr) {
        return DefSubclassProc(hwnd, message, wParam, lParam);
    }

    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT client{};
        GetClientRect(hwnd, &client);
        FillRect(dc, &client, DarkTheme::WindowBrush());

        HFONT font = self->uiFont_ != nullptr ? self->uiFont_
                                              : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        HFONT oldFont = static_cast<HFONT>(SelectObject(dc, font));
        SetBkMode(dc, TRANSPARENT);

        const COLORREF normalFill = DarkTheme::PanelBackground();
        const COLORREF normalBorder = DarkTheme::BorderColor();
        const COLORREF normalText = RGB(178, 184, 192);
        const COLORREF hoverFill = DarkTheme::ControlBackground();
        const COLORREF hoverBorder = RGB(100, 108, 122);
        const COLORREF hoverText = DarkTheme::TextColor();
        const COLORREF currentFill = RGB(84, 92, 106);
        const COLORREF currentBorder = RGB(112, 120, 134);
        const COLORREF currentText = RGB(245, 247, 250);
        const COLORREF mutedText = RGB(140, 146, 156);

        const int itemTop = 3;
        const int itemBottom = client.bottom - 3;
        int x = 0;
        for (int i = 0; i < static_cast<int>(self->commitPagerItems_.size()); ++i) {
            const CommitPagerItem& item = self->commitPagerItems_[i];
            const int width = item.isPage
                                  ? self->commitPagerButtonWidth_
                                  : (item.action != 0 ? self->commitPagerActionWidth_
                                                      : self->commitPagerEllipsisWidth_);
            RECT itemRect{x, itemTop, x + width, itemBottom};
            if (itemRect.right > client.right) {
                break;  // clip items that no longer fit
            }
            if (item.isPage || item.action != 0) {
                const bool spinning =
                    item.action == kPagerActionLast && self->commitPagerLastLoading_;
                const bool current = item.isPage && item.page == self->commitPage_ + 1;
                const bool hover = i == self->pagerHoverIndex_;
                const COLORREF fill = spinning ? RGB(70, 78, 92)
                    : (current ? currentFill : (hover ? hoverFill : normalFill));
                const COLORREF border = spinning ? currentBorder
                    : (current ? currentBorder : (hover ? hoverBorder : normalBorder));
                const COLORREF text = spinning ? hoverText
                    : (current ? currentText : (hover ? hoverText : normalText));
                HBRUSH brush = CreateSolidBrush(fill);
                HPEN pen = CreatePen(PS_SOLID, 1, border);
                HBRUSH oldBrush = static_cast<HBRUSH>(SelectObject(dc, brush));
                HPEN oldPen = static_cast<HPEN>(SelectObject(dc, pen));
                RoundRect(dc, itemRect.left, itemRect.top, itemRect.right, itemRect.bottom, 8, 8);
                SelectObject(dc, oldBrush);
                SelectObject(dc, oldPen);
                DeleteObject(brush);
                DeleteObject(pen);
                if (spinning) {
                    // 8 个点绕圈，亮头按时间顺时针移动（一圈约 640ms，无需逐帧状态）
                    static const POINT kSpinnerOffsets[] = {
                        {0, -7}, {5, -5}, {7, 0}, {5, 5},
                        {0, 7}, {-5, 5}, {-7, 0}, {-5, -5}
                    };
                    constexpr int kSpinnerDots = 8;
                    const int frame = static_cast<int>(
                        (GetTickCount64() / kCommitPagerLoadingTimerMs) % kSpinnerDots);
                    const int cx = itemRect.left + 15;
                    const int cy = (itemRect.top + itemRect.bottom) / 2;
                    for (int d = 0; d < kSpinnerDots; ++d) {
                        const int age = (frame - d + kSpinnerDots) % kSpinnerDots;
                        const int shade = 235 - age * 24;
                        HBRUSH dotBrush = CreateSolidBrush(RGB(shade, shade + 2, shade + 6));
                        HBRUSH oldDotBrush = static_cast<HBRUSH>(SelectObject(dc, dotBrush));
                        const int px = cx + kSpinnerOffsets[d].x;
                        const int py = cy + kSpinnerOffsets[d].y;
                        Ellipse(dc, px - 2, py - 2, px + 2, py + 2);
                        SelectObject(dc, oldDotBrush);
                        DeleteObject(dotBrush);
                    }
                    RECT textRect = itemRect;
                    textRect.left += kCommitPagerSpinnerLeft;
                    SetTextColor(dc, text);
                    DrawTextW(dc, L"读取中", 3, &textRect,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                } else {
                    SetTextColor(dc, text);
                    const std::wstring label =
                        item.isPage ? std::to_wstring(item.page)
                                    : (item.action == kPagerActionNext ? L"下一页" : L"尾页");
                    DrawTextW(dc, label.c_str(), static_cast<int>(label.size()), &itemRect,
                              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }
            } else {
                SetTextColor(dc, mutedText);
                DrawTextW(dc, L"…", 1, &itemRect,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            x = itemRect.right + kCommitPagerItemGap;
        }

        SelectObject(dc, oldFont);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        const int index = self->HitTestCommitPagerItem(GET_X_LPARAM(lParam));
        if (index >= 0 && index < static_cast<int>(self->commitPagerItems_.size())) {
            // 取副本：后续刷新会重建 commitPagerItems_，不能持有其引用
            const CommitPagerItem item = self->commitPagerItems_[index];
            if (item.isPage) {
                self->SetCommitPage(item.page - 1);
            } else if (item.action == kPagerActionNext) {
                // 只多读一页，加载完成后跳到新读出来的那一页
                if (!self->commitPagerLastLoading_) {
                    const int nextPage = std::max(1, self->commitPageCount_);
                    self->RefreshCommitList((nextPage + 1) * kCommitPageSize, nextPage);
                }
            } else if (item.action == kPagerActionLast) {
                // 尾页：全部读取并跳到最后一页；读取期间按钮显示动画且不接受重复点击
                if (!self->commitPagerLastLoading_) {
                    self->RefreshCommitList(-1, kCommitPageToLast);
                }
            }
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        const int index = self->HitTestCommitPagerItem(GET_X_LPARAM(lParam));
        const bool hoverable = index >= 0 &&
                               index < static_cast<int>(self->commitPagerItems_.size()) &&
                               (self->commitPagerItems_[index].isPage ||
                                self->commitPagerItems_[index].action != 0);
        const int newHover = hoverable ? index : -1;
        if (newHover != self->pagerHoverIndex_) {
            self->pagerHoverIndex_ = newHover;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (!self->pagerBarTracking_) {
            TRACKMOUSEEVENT track{};
            track.cbSize = sizeof(track);
            track.dwFlags = TME_LEAVE;
            track.hwndTrack = hwnd;
            if (TrackMouseEvent(&track)) {
                self->pagerBarTracking_ = true;
            }
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        self->pagerBarTracking_ = false;
        if (self->pagerHoverIndex_ != -1) {
            self->pagerHoverIndex_ = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEWHEEL: {
        const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        if (delta != 0) {
            self->SetCommitPage(self->commitPage_ + (delta > 0 ? -1 : 1));
        }
        return 0;
    }
    default:
        break;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

LRESULT MainWindow::CommitSearchEditProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                                         UINT_PTR subclassId, DWORD_PTR refData) {
    auto* self = reinterpret_cast<MainWindow*>(refData);
    if (self != nullptr) {
        switch (message) {
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                self->SetCommitSearchVisible(false);
                return 0;
            }
            if (wParam == VK_RETURN) {
                KillTimer(self->hwnd_, kCommitSearchDebounceTimerId);
                self->ExecuteCommitSearch();
                return 0;
            }
            break;
        case WM_CHAR:
            if (wParam == L'\r' || wParam == L'\n') {
                return 0;  // suppress the default beep when pressing Enter
            }
            break;
        default:
            break;
        }
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

LRESULT MainWindow::CommitPagerComboProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                                         UINT_PTR subclassId, DWORD_PTR refData) {
    auto* self = reinterpret_cast<MainWindow*>(refData);
    if (self != nullptr && message == WM_MOUSEWHEEL) {
        const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        if (delta != 0) {
            const HWND popupList = self->commitPagerComboControl_.popup_list();
            if (popupList != nullptr && IsWindowVisible(popupList)) {
                ScrollPagePopupList(popupList, delta);
            } else {
                self->SetCommitPage(self->commitPage_ + (delta > 0 ? -1 : 1));
            }
        }
        return 0;
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

LRESULT MainWindow::CommitPagerPopupListProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                                             UINT_PTR subclassId, DWORD_PTR refData) {
    auto* self = reinterpret_cast<MainWindow*>(refData);
    if (self != nullptr) {
        switch (message) {
        case WM_MOUSEWHEEL: {
            const int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            if (delta != 0) {
                ScrollPagePopupList(hwnd, delta);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            // Clicking the already-selected page does not raise LBN_SELCHANGE;
            // close the popup so it behaves like a regular dropdown.
            RECT client{};
            GetClientRect(hwnd, &client);
            const POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (PtInRect(&client, pt)) {
                const int selected = static_cast<int>(SendMessageW(hwnd, LB_GETCURSEL, 0, 0));
                if (selected >= 0 && selected == self->commitPagerComboControl_.GetSelection()) {
                    ShowWindow(GetParent(hwnd), SW_HIDE);
                }
            }
            break;
        }
        default:
            break;
        }
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

DWORD WINAPI MainWindow::AsyncGitCommandThread(LPVOID param) {
    auto* state = reinterpret_cast<AsyncGitCommandState*>(param);
    if (state == nullptr) {
        return 0;
    }

    std::wstring pendingOutput;
    ULONGLONG lastFlushTick = GetTickCount64();

    auto flushOutput = [&]() {
        if (pendingOutput.empty()) {
            return;
        }
        auto* outputState = new AsyncGitOutputState();
        outputState->text.swap(pendingOutput);
        if (!PostMessageW(state->hwnd, WM_APP_GIT_COMMAND_OUTPUT, 0, reinterpret_cast<LPARAM>(outputState))) {
            delete outputState;
        }
    };

    auto postOutput = [&](const std::wstring& text) {
        pendingOutput += text;
        const ULONGLONG now = GetTickCount64();
        if (pendingOutput.size() >= 4096 || (now - lastFlushTick) >= 80) {
            flushOutput();
            lastFlushTick = now;
        }
    };

    for (const auto& preCommand : state->preCommands) {
        state->result = GitRunner::RunGitCommand(state->repoPath, preCommand, state->cancelEvent, postOutput);
        flushOutput();
        if (!state->result.success || state->result.cancelled) {
            DeleteCleanupFiles(state->cleanupFilePath, state->extraCleanupFilePaths);
            if (!PostMessageW(state->hwnd, WM_APP_GIT_COMMAND_DONE, 0, reinterpret_cast<LPARAM>(state))) {
                if (state->cancelEvent != nullptr) {
                    CloseHandle(state->cancelEvent);
                    state->cancelEvent = nullptr;
                }
                delete state;
            }
            return 0;
        }
    }

    state->result = GitRunner::RunGitCommand(state->repoPath, state->args, state->cancelEvent, postOutput);
    flushOutput();
    DeleteCleanupFiles(state->cleanupFilePath, state->extraCleanupFilePaths);
    if (!PostMessageW(state->hwnd, WM_APP_GIT_COMMAND_DONE, 0, reinterpret_cast<LPARAM>(state))) {
        if (state->cancelEvent != nullptr) {
            CloseHandle(state->cancelEvent);
            state->cancelEvent = nullptr;
        }
        delete state;
    }
    return 0;
}

DWORD WINAPI MainWindow::AsyncCommitRefreshThread(LPVOID param) {
    auto* state = reinterpret_cast<AsyncCommitRefreshState*>(param);
    if (state == nullptr) {
        return 0;
    }

    MainWindow* self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(state->hwnd, GWLP_USERDATA));
    if (self != nullptr) {
        state->commits = GitRunner::GetRecentCommits(state->repoPath, state->limit, state->cancelEvent);
        if (state->cancelEvent == nullptr || WaitForSingleObject(state->cancelEvent, 0) != WAIT_OBJECT_0) {
            self->cacheDatabase_.PutCommitList(state->repoPath, state->commits);
        }
    }
    if (!PostMessageW(state->hwnd, WM_APP_COMMITS_REFRESH_DONE, 0, reinterpret_cast<LPARAM>(state))) {
        if (state->cancelEvent != nullptr) {
            CloseHandle(state->cancelEvent);
            state->cancelEvent = nullptr;
        }
        delete state;
    }
    return 0;
}

LRESULT MainWindow::HandleMessage(UINT message, WPARAM wParam, LPARAM lParam) {
    switch (message) {
    case WM_CREATE:
        DarkTheme::ApplyTitleBar(hwnd_);
        PostMessageW(hwnd_, WM_APP_INITIALIZE_UI, 0, 0);
        return 0;
    case WM_APP_INITIALIZE_UI:
        CreateControls();
        ApplyFonts();
        {
            RECT rect{};
            GetClientRect(hwnd_, &rect);
            LayoutControls(rect.right - rect.left, rect.bottom - rect.top);
        }
        ClearLog();
        LoadProjectsIntoList();
        ShowControls();
        FinalizeInitialShow();
        PostMessageW(hwnd_, WM_APP_INITIAL_REFRESH, 0, 0);
        return 0;
    case WM_APP_INITIAL_REFRESH:
        RefreshCurrentRepository();
        return 0;
    case WM_SIZE:
        if (addFolderButton_ != nullptr) {
            LayoutControls(LOWORD(lParam), HIWORD(lParam));
        }
        return 0;
    case WM_APP_COMMITS_REFRESH_DONE: {
        auto* state = reinterpret_cast<AsyncCommitRefreshState*>(lParam);
        if (state != nullptr) {
            const HANDLE completedCancelEvent = state->cancelEvent;
            if (currentCommitRefreshThread_ != nullptr &&
                completedCancelEvent != nullptr &&
                completedCancelEvent == currentCommitRefreshCancelEvent_) {
                CloseHandle(currentCommitRefreshThread_);
                currentCommitRefreshThread_ = nullptr;
            }
            if (completedCancelEvent != nullptr) {
                if (completedCancelEvent == currentCommitRefreshCancelEvent_) {
                    currentCommitRefreshCancelEvent_ = nullptr;
                    currentCommitRefreshPath_.clear();
                }
                CloseHandle(completedCancelEvent);
                state->cancelEvent = nullptr;
            }
            if (state->token == commitRefreshToken_ && state->repoPath == GetSelectedProjectPath()) {
                if (!CommitRepository::AreCommitListsEqual(state->previousCommits, state->commits)) {
                    PopulateCommitList(state->commits);
                }
                // 读取量少于请求量说明已经到仓库末尾；全量读取同样视为已读完
                commitListFullyLoaded_ =
                    state->limit < 0 ||
                    (state->limit > 0 &&
                     state->commits.size() < static_cast<size_t>(state->limit));
                int targetPage = -1;
                if (state->pageAfterLoad == kCommitPageToLast) {
                    targetPage = commitPageCount_ > 0 ? commitPageCount_ - 1 : -1;
                } else if (state->pageAfterLoad >= 0) {
                    targetPage = std::min(state->pageAfterLoad,
                                          std::max(0, commitPageCount_ - 1));
                }
                if (targetPage >= 0) {
                    SetCommitPage(targetPage);
                }
                UpdateCommitPager();  // 重排并重绘「下一页 / 尾页」按钮
            }
            if (state->token == commitRefreshToken_) {
                SetCommitPagerLastLoading(false);  // 本次读取结束，收起按钮上的读取动画
            }
            delete state;
        }
        return 0;
    }
    case WM_APP_GIT_COMMAND_OUTPUT: {
        auto* state = reinterpret_cast<AsyncGitOutputState*>(lParam);
        if (state != nullptr) {
            pendingCommandOutput_ += state->text;
            if (!commandOutputFlushScheduled_) {
                SetTimer(hwnd_, kLogFlushTimerId, 50, nullptr);
                commandOutputFlushScheduled_ = true;
            }
            delete state;
        }
        return 0;
    }
    case WM_APP_GIT_COMMAND_DONE: {
        auto* state = reinterpret_cast<AsyncGitCommandState*>(lParam);
        if (state != nullptr) {
            commandRunning_ = false;
            if (currentCommandThread_ != nullptr) {
                CloseHandle(currentCommandThread_);
                currentCommandThread_ = nullptr;
            }
            HANDLE completedCancelEvent = state->cancelEvent;
            if (currentCancelEvent_ != nullptr) {
                CloseHandle(currentCancelEvent_);
                currentCancelEvent_ = nullptr;
            }
            SetCommandUiState(false, state->result.cancelled ? L"Cancelled" : L"Ready");
            FlushPendingCommandOutput();
            AppendCommandResult(state->result);

            const bool isPlainPushCommand =
                state->args.size() == 1 && state->args[0] == L"push";
            const bool needsUpstreamPrompt =
                isPlainPushCommand &&
                !state->result.success &&
                !state->result.cancelled &&
                state->result.output.find(L"has no upstream branch") != std::wstring::npos;

            if (needsUpstreamPrompt) {
                const std::wstring currentBranch = GitRunner::GetCurrentBranch(state->repoPath);
                if (!currentBranch.empty()) {
                    std::wstring prompt =
                        L"The current branch has no upstream branch.\n\n"
                        L"Do you want to run:\n"
                        L"git push --set-upstream origin refs/heads/" + currentBranch + L"\n";
                    if (MessageBoxW(
                            hwnd_,
                            prompt.c_str(),
                            LoadStringResource(IDS_APP_TITLE).c_str(),
                            MB_ICONQUESTION | MB_YESNO) == IDYES) {
                        RunSimpleCommand(
                            {L"push", L"--set-upstream", L"origin", L"refs/heads/" + currentBranch},
                            true);
                        if (completedCancelEvent != nullptr && completedCancelEvent != currentCancelEvent_) {
                            state->cancelEvent = nullptr;
                        }
                        delete state;
                        return 0;
                    }
                }
            }

            const std::wstring selectedPath = GetSelectedProjectPath();
            if (state->result.success && !state->postSuccessProjectPath.empty()) {
                if (!projectStore_.Contains(state->postSuccessProjectPath)) {
                    projectStore_.AddProject(state->postSuccessProjectPath);
                    projectStore_.Save();
                    LoadProjectsIntoList();
                }
                SelectProjectByPath(state->postSuccessProjectPath);
                RefreshCurrentRepository();
            }
            if (selectedPath == state->repoPath) {
                if (state->refreshCommitsAfter) {
                    RefreshCommitList();
                }
            } else if (state->refreshCommitsAfter) {
                RefreshCommitList();
            }

            if (completedCancelEvent != nullptr && completedCancelEvent != currentCancelEvent_) {
                state->cancelEvent = nullptr;
            }
            delete state;
        }
        return 0;
    }
    case WM_TIMER:
        if (wParam == kLogFlushTimerId) {
            KillTimer(hwnd_, kLogFlushTimerId);
            commandOutputFlushScheduled_ = false;
            FlushPendingCommandOutput();
            return 0;
        }
        if (wParam == kCommitSearchDebounceTimerId) {
            KillTimer(hwnd_, kCommitSearchDebounceTimerId);
            ExecuteCommitSearch();
            return 0;
        }
        if (wParam == kCommitSearchAnimTimerId) {
            if (commitSearchAnimHeight_ < commitSearchAnimTarget_) {
                commitSearchAnimHeight_ =
                    std::min(commitSearchAnimTarget_, commitSearchAnimHeight_ + kCommitSearchAnimStep);
            } else if (commitSearchAnimHeight_ > commitSearchAnimTarget_) {
                commitSearchAnimHeight_ =
                    std::max(commitSearchAnimTarget_, commitSearchAnimHeight_ - kCommitSearchAnimStep);
            }
            RECT rect{};
            GetClientRect(hwnd_, &rect);
            LayoutControls(rect.right - rect.left, rect.bottom - rect.top);
            if (commitSearchAnimHeight_ == commitSearchAnimTarget_) {
                KillTimer(hwnd_, kCommitSearchAnimTimerId);
                if (commitSearchAnimTarget_ == 0) {
                    commitSearchVisible_ = false;
                    if (commitSearchEdit_ != nullptr) {
                        ShowWindow(commitSearchEdit_, SW_HIDE);
                    }
                }
            }
            return 0;
        }
        if (wParam == kCommitPagerLoadingTimerId) {
            if (!commitPagerLastLoading_) {
                KillTimer(hwnd_, kCommitPagerLoadingTimerId);
            } else if (commitPagerBar_ != nullptr) {
                InvalidateRect(commitPagerBar_, nullptr, FALSE);
            }
            return 0;
        }
        break;
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize.x = kMinWindowWidth;
        info->ptMinTrackSize.y = kMinWindowHeight;
        return 0;
    }
    case WM_VSCROLL:
        if (reinterpret_cast<HWND>(lParam) == logScrollBar_) {
            switch (LOWORD(wParam)) {
            case SB_THUMBPOSITION:
            case SB_THUMBTRACK:
            case SB_LINEUP:
            case SB_LINEDOWN:
            case SB_PAGEUP:
            case SB_PAGEDOWN:
            case SB_TOP:
            case SB_BOTTOM:
                ScrollLogToPosition(HIWORD(wParam));
                return 0;
            default:
                break;
            }
        }
        break;
    case WM_DRAWITEM: {
        const auto* dis = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
        if (dis != nullptr && IsOwnerDrawButtonId(dis->CtlID)) {
            DrawOwnerDrawButton(dis);
            return TRUE;
        }
        if (dis != nullptr && dis->CtlType == ODT_MENU && dis->itemID == IDM_COMMIT_RESET_HARD) {
            DrawDangerMenuItem(dis);
            return TRUE;
        }
        if (dis != nullptr && dis->CtlType == ODT_MENU && dis->itemID == IDM_COMMIT_RESET_SOFT) {
            DrawNormalMenuItem(dis);
            return TRUE;
        }
        if (dis != nullptr && dis->CtlType == ODT_MENU && dis->itemID == IDM_COMMIT_EDIT_MESSAGE) {
            DrawNormalMenuItem(dis);
            return TRUE;
        }
        if (dis != nullptr && dis->CtlType == ODT_MENU && dis->itemID == IDM_COMMIT_COPY_HASH) {
            DrawNormalMenuItem(dis);
            return TRUE;
        }
        if (dis != nullptr && dis->CtlType == ODT_MENU && dis->itemID == IDM_COMMIT_REVERT) {
            DrawNormalMenuItem(dis);
            return TRUE;
        }
        if (dis != nullptr && dis->CtlType == ODT_MENU && dis->itemID == IDM_COMMIT_REAPPLY) {
            DrawNormalMenuItem(dis);
            return TRUE;
        }
        break;
    }
    case WM_MEASUREITEM: {
        auto* mis = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (mis != nullptr && mis->CtlType == ODT_MENU &&
            (mis->itemID == IDM_COMMIT_RESET_HARD ||
             mis->itemID == IDM_COMMIT_RESET_SOFT ||
             mis->itemID == IDM_COMMIT_EDIT_MESSAGE ||
             mis->itemID == IDM_COMMIT_COPY_HASH ||
             mis->itemID == IDM_COMMIT_REVERT ||
             mis->itemID == IDM_COMMIT_REAPPLY)) {
            mis->itemWidth = 320;
            mis->itemHeight = 52;
            return TRUE;
        }
        break;
    }
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_BTN_ADD_FOLDER:
            AddFolder();
            return 0;
        case IDC_BTN_CLONE:
            RunClone();
            return 0;
        case IDC_BTN_SORT_NAME:
            SetProjectSortMode(ProjectSortMode::Name);
            return 0;
        case IDC_BTN_SORT_ADDED:
            SetProjectSortMode(ProjectSortMode::AddedTime);
            return 0;
        case IDC_BTN_STATUS:
            RunSimpleCommand({L"status", L"--short", L"--branch"}, true);
            return 0;
        case IDC_COMBO_PAGE:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                const int selected = commitPagerComboControl_.GetSelection();
                if (selected >= 0) {
                    SetCommitPage(selected);
                }
            }
            return 0;
        case IDC_BTN_SEARCH:
            ToggleCommitSearch();
            return 0;
        case IDC_EDIT_COMMIT_SEARCH:
            if (HIWORD(wParam) == EN_CHANGE) {
                KillTimer(hwnd_, kCommitSearchDebounceTimerId);
                SetTimer(hwnd_, kCommitSearchDebounceTimerId, kCommitSearchDebounceMs, nullptr);
            }
            return 0;
        case IDC_BTN_COMMIT:
            RunCommit();
            return 0;
        case IDC_BTN_PUSH:
            RunSimpleCommand({L"push"}, true);
            return 0;
        case IDC_BTN_PULL:
            RunSimpleCommand({L"pull"}, true);
            return 0;
        case IDC_BTN_FETCH:
            RunSimpleCommand({L"fetch", L"--all"}, true);
            return 0;
        case IDC_BTN_OPEN_GITHUB:
            OpenCurrentGitHubRepo();
            return 0;
        case IDC_BTN_STOP:
            if (commandRunning_ && currentCancelEvent_ != nullptr) {
                stopRequested_ = true;
                SetEvent(currentCancelEvent_);
                baseStatusText_ = L"Stopping...";
                paintedStatusText_ = baseStatusText_;
                paintedStatusVisible_ = true;
                RefreshStatusLabelVisual();
            }
            return 0;
        case IDM_PROJECT_REMOVE:
            RemoveSelectedProject();
            return 0;
        case IDM_PROJECT_OPEN_EXPLORER:
            OpenSelectedInExplorer();
            return 0;
        case IDM_PROJECT_OPEN_TERMINAL:
            OpenSelectedInTerminal();
            return 0;
        case IDM_PROJECT_REFRESH:
            RefreshCurrentRepository();
            return 0;
        case IDM_PROJECT_GIT_INIT:
            RunGitInit(GetSelectedProjectPath());
            return 0;
        case IDM_REMOTE_SHOW:
            RunSimpleCommand({L"remote", L"-v"}, false);
            return 0;
        case IDM_REMOTE_SET_ORIGIN:
            HandleRemoteMenuCommand(LOWORD(wParam));
            return 0;
        case IDM_OTHER_PUSH_FORCE: {
            const int confirmResult = MessageBoxW(
                hwnd_,
                LoadStringResource(IDS_MSG_FORCE_PUSH_WARN).c_str(),
                LoadStringResource(IDS_MSG_FORCE_PUSH_TITLE).c_str(),
                MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2);
            if (confirmResult != IDOK) {
                return 0;
            }
            const std::wstring path = GetSelectedProjectPath();
            const std::wstring currentBranch = Trim(GitRunner::GetCurrentBranch(path));
            if (currentBranch.empty()) {
                MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_BRANCH_EMPTY).c_str(),
                            LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
                return 0;
            }
            // 用 refs/heads/ 前缀消歧：分支与 tag 同名时裸分支名会匹配多个 ref
            RunSimpleCommand({L"push", L"origin", L"refs/heads/" + currentBranch, L"--force"}, true);
            return 0;
        }
        case IDM_OTHER_GC_PRUNE: {
            const int confirmResult = MessageBoxW(
                hwnd_,
                LoadStringResource(IDS_MSG_GC_PRUNE_WARN).c_str(),
                LoadStringResource(IDS_MSG_FORCE_PUSH_TITLE).c_str(),
                MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2);
            if (confirmResult != IDOK) {
                return 0;
            }
            // 先清空 reflog，成功后才 gc --prune=now，让不可达对象立即被回收
            RunSimpleCommand(
                {L"gc", L"--prune=now"}, false, L"",
                {{L"reflog", L"expire", L"--expire=now", L"--all"}});
            return 0;
        }
        case IDM_COMMIT_RESET_HARD:
        case IDM_COMMIT_RESET_SOFT:
        case IDM_COMMIT_EDIT_MESSAGE:
        case IDM_COMMIT_COPY_HASH:
        case IDM_COMMIT_REVERT:
        case IDM_COMMIT_REAPPLY:
            HandleCommitMenuCommand(LOWORD(wParam));
            return 0;
        default:
            if (LOWORD(wParam) == IDM_BRANCH_CREATE ||
                LOWORD(wParam) == IDM_BRANCH_PUSH_LOCAL ||
                LOWORD(wParam) == IDM_BRANCH_RENAME ||
                LOWORD(wParam) == IDM_BRANCH_SWITCH ||
                LOWORD(wParam) == IDM_BRANCH_SQUASH ||
                LOWORD(wParam) == IDM_BRANCH_DELETE ||
                (LOWORD(wParam) >= IDM_BRANCH_BASE && LOWORD(wParam) < IDM_BRANCH_BASE + 200)) {
                HandleBranchMenuCommand(LOWORD(wParam));
                return 0;
            }
            break;
        }
        break;
    case WM_NOTIFY: {
        auto* header = reinterpret_cast<LPNMHDR>(lParam);
        if (header->idFrom == IDC_LIST_PROJECTS && header->code == NM_RCLICK) {
            POINT point{};
            GetCursorPos(&point);
            ShowProjectContextMenu(point);
            return 0;
        }
        if (header->idFrom == IDC_LIST_COMMITS && header->code == NM_RCLICK) {
            POINT point{};
            GetCursorPos(&point);
            ShowCommitContextMenu(point);
            return 0;
        }
        if (header->idFrom == IDC_LIST_COMMITS && header->code == NM_DBLCLK) {
            ShowCommitDetails();
            return 0;
        }
        if (header->idFrom == IDC_LIST_PROJECTS && header->code == LVN_ITEMCHANGED) {
            auto* info = reinterpret_cast<NMLISTVIEW*>(lParam);
            if (!suppressProjectSelectionRefresh_ && (info->uNewState & LVIS_SELECTED) != 0) {
                RefreshCurrentRepository();
            }
            return 0;
        }
        if (header->idFrom == IDC_LIST_COMMITS && header->code == NM_CUSTOMDRAW) {
            auto* draw = reinterpret_cast<LPNMLVCUSTOMDRAW>(lParam);
            if (draw->nmcd.dwDrawStage == CDDS_PREPAINT) {
                return CDRF_NOTIFYITEMDRAW;
            }
            if (draw->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                draw->clrText = DarkTheme::TextColor();
                draw->clrTextBk = DarkTheme::ControlBackground();
                return CDRF_NEWFONT;
            }
        }
        if (header->code == NM_CUSTOMDRAW &&
            (header->hwndFrom == ListView_GetHeader(projectList_) ||
             header->hwndFrom == ListView_GetHeader(commitList_))) {
            auto* draw = reinterpret_cast<LPNMCUSTOMDRAW>(lParam);
            if (draw->dwDrawStage == CDDS_PREPAINT) {
                return CDRF_NOTIFYITEMDRAW;
            }
            if (draw->dwDrawStage == CDDS_ITEMPREPAINT) {
                HBRUSH brush = CreateSolidBrush(DarkTheme::PanelBackground());
                FillRect(draw->hdc, &draw->rc, brush);
                DeleteObject(brush);
                SetTextColor(draw->hdc, DarkTheme::TextColor());
                SetBkMode(draw->hdc, TRANSPARENT);
                return CDRF_DODEFAULT;
            }
        }
        break;
    }
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, DarkTheme::TextColor());
        SetBkColor(dc, DarkTheme::ControlBackground());
        return reinterpret_cast<LRESULT>(DarkTheme::ControlBrush());
    }
    case WM_ERASEBKGND:
    {
        HDC dc = reinterpret_cast<HDC>(wParam);
        RECT rect{};
        GetClientRect(hwnd_, &rect);
        PaintMainWindowBackground(dc, rect, paintedStatusVisible_, statusTextRect_, paintedStatusText_, uiFont_);
        return 1;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd_, &ps);
        RECT rect{};
        GetClientRect(hwnd_, &rect);
        PaintMainWindowBackground(dc, rect, paintedStatusVisible_, statusTextRect_, paintedStatusText_, uiFont_);
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_DESTROY:
        PersistWindowSize();
        projectStore_.Save();
        StopAsyncWork();
        if (branchToolbarMenu_ != nullptr) {
            DestroyMenu(branchToolbarMenu_);
            branchToolbarMenu_ = nullptr;
        }
        if (remoteToolbarMenu_ != nullptr) {
            DestroyMenu(remoteToolbarMenu_);
            remoteToolbarMenu_ = nullptr;
        }
        if (otherToolbarMenu_ != nullptr) {
            DestroyMenu(otherToolbarMenu_);
            otherToolbarMenu_ = nullptr;
        }
        if (commitContextMenu_ != nullptr) {
            DestroyMenu(commitContextMenu_);
            commitContextMenu_ = nullptr;
        }
        FreeProjectListItemData(projectList_);
        if (uiFont_ != nullptr) {
            DeleteObject(uiFont_);
            uiFont_ = nullptr;
        }
        if (projectListFont_ != nullptr) {
            DeleteObject(projectListFont_);
            projectListFont_ = nullptr;
        }
        if (commitListFont_ != nullptr) {
            DeleteObject(commitListFont_);
            commitListFont_ = nullptr;
        }
        if (logFont_ != nullptr) {
            DeleteObject(logFont_);
            logFont_ = nullptr;
        }
        if (menuFont_ != nullptr) {
            DeleteObject(menuFont_);
            menuFont_ = nullptr;
            g_menuFont = nullptr;
        }
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd_, message, wParam, lParam);
}

void MainWindow::CreateControls() {
    const darkui::Theme uiTheme = BuildDarkUiTheme();
    addFolderButtonControl_.Create(hwnd_, IDC_BTN_ADD_FOLDER, L"", uiTheme, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW);
    cloneButtonControl_.Create(hwnd_, IDC_BTN_CLONE, L"", uiTheme, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW);
    sortNameButtonControl_.Create(hwnd_, IDC_BTN_SORT_NAME, L"", uiTheme, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW);
    sortAddedButtonControl_.Create(hwnd_, IDC_BTN_SORT_ADDED, L"", uiTheme, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW);
    addFolderButton_ = addFolderButtonControl_.hwnd();
    cloneButton_ = cloneButtonControl_.hwnd();
    sortNameButton_ = sortNameButtonControl_.hwnd();
    sortAddedButton_ = sortAddedButtonControl_.hwnd();
    commandToolbarControl_.Create(hwnd_, 5002, BuildToolbarTheme(), WS_CHILD | WS_TABSTOP);
    commandToolbar_ = commandToolbarControl_.hwnd();
    projectList_ = CreateWindowExW(0, WC_LISTVIEWW, L"",
                                   WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER,
                                    0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_LIST_PROJECTS), instance_, nullptr);
    commitList_ = CreateWindowExW(0, WC_LISTVIEWW, L"",
                                  WS_CHILD | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER,
                                   0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_LIST_COMMITS), instance_, nullptr);
    logEdit_ = CreateWindowExW(0, MSFTEDIT_CLASS, L"",
                                WS_CHILD | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
                                0, 0, 0, 0, hwnd_, reinterpret_cast<HMENU>(IDC_EDIT_LOG), instance_, nullptr);
    logScrollBarControl_.Create(hwnd_, 5001, true, BuildDarkUiTheme(), WS_CHILD | WS_TABSTOP);
    logScrollBar_ = logScrollBarControl_.hwnd();
    buttonStatus_ = nullptr;
    buttonCommit_ = nullptr;
    buttonPush_ = nullptr;
    buttonPull_ = nullptr;
    buttonFetch_ = nullptr;
    buttonBranch_ = nullptr;
    buttonRemote_ = nullptr;
    buttonOpenGitHub_ = nullptr;
    stopButtonControl_.Create(hwnd_, IDC_BTN_STOP, L"Stop", uiTheme, WS_CHILD | WS_TABSTOP | BS_OWNERDRAW);
    stopButton_ = stopButtonControl_.hwnd();
    progressBarControl_.Create(hwnd_, IDC_PROGRESS_GIT, BuildDarkUiTheme(), WS_CHILD);
    progressBar_ = progressBarControl_.hwnd();
    commitPagerBar_ = CreateWindowExW(0, L"STATIC", L"",
                                      WS_CHILD | SS_LEFT | SS_NOTIFY,
                                      0, 0, 0, 0, hwnd_, nullptr, instance_, nullptr);
    SetWindowSubclass(commitPagerBar_, MainWindow::CommitPagerBarProc, kPagerBarSubclassId,
                      reinterpret_cast<DWORD_PTR>(this));
    commitPagerComboControl_.Create(hwnd_, IDC_COMBO_PAGE, uiTheme,
                                    WS_CHILD | WS_TABSTOP | BS_OWNERDRAW);
    commitPagerCombo_ = commitPagerComboControl_.hwnd();
    SetWindowSubclass(commitPagerCombo_, MainWindow::CommitPagerComboProc, kPagerComboSubclassId,
                      reinterpret_cast<DWORD_PTR>(this));
    if (commitPagerComboControl_.popup_list() != nullptr) {
        SetWindowSubclass(commitPagerComboControl_.popup_list(), MainWindow::CommitPagerPopupListProc,
                          kPagerPopupSubclassId, reinterpret_cast<DWORD_PTR>(this));
    }
    commitSearchEditControl_.Create(hwnd_, IDC_EDIT_COMMIT_SEARCH, L"", BuildDarkUiTheme(),
                                    WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL);
    commitSearchEdit_ = commitSearchEditControl_.hwnd();
    commitSearchEditControl_.SetCueBanner(L"Search commits (id / author / date / message)");
    commitSearchEditControl_.SetCornerRadius(6);
    if (commitSearchEditControl_.edit_hwnd() != nullptr) {
        SetWindowSubclass(commitSearchEditControl_.edit_hwnd(), MainWindow::CommitSearchEditProc,
                          kCommitSearchEditSubclassId, reinterpret_cast<DWORD_PTR>(this));
    }
    ShowWindow(commitSearchEdit_, SW_HIDE);

    ListView_SetExtendedListViewStyle(projectList_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetExtendedListViewStyle(commitList_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    DarkTheme::DisableVisualTheme(projectList_);
    DarkTheme::ApplyDarkControlTheme(projectList_);
    DarkTheme::DisableVisualTheme(commitList_);
    DarkTheme::ApplyDarkControlTheme(commitList_);
    DarkTheme::ApplyDarkControlTheme(logEdit_);
    ListView_SetBkColor(projectList_, DarkTheme::ControlBackground());
    ListView_SetTextBkColor(projectList_, DarkTheme::ControlBackground());
    ListView_SetTextColor(projectList_, DarkTheme::TextColor());
    ListView_SetBkColor(commitList_, DarkTheme::ControlBackground());
    ListView_SetTextBkColor(commitList_, DarkTheme::ControlBackground());
    ListView_SetTextColor(commitList_, DarkTheme::TextColor());
    SetListViewColumn(projectList_, 0, 340, L"Repositories");
    SetListViewColumn(commitList_, 0, 90, LoadStringResource(IDS_COL_HASH));
    SetListViewColumn(commitList_, 1, 582, LoadStringResource(IDS_COL_MESSAGE));
    SetListViewColumn(commitList_, 2, 120, LoadStringResource(IDS_COL_DATE));

    AddListViewRowsPadding(projectList_, 11);
    AddListViewRowsPadding(commitList_, 16);

    defaultLogEditProc_ = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        logEdit_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(MainWindow::LogEditProc)));
    SendMessageW(logEdit_, EM_SETBKGNDCOLOR, 0, DarkTheme::ControlBackground());
    ShowScrollBar(logEdit_, SB_VERT, FALSE);

    SetButtonText(IDC_BTN_ADD_FOLDER, IDS_BTN_ADD_FOLDER);
    SetButtonText(IDC_BTN_CLONE, IDS_BTN_CLONE);
    SetButtonText(IDC_BTN_SORT_NAME, IDS_BTN_SORT_NAME);
    SetButtonText(IDC_BTN_SORT_ADDED, IDS_BTN_SORT_ADDED);
    UpdateProjectSortButtons();
    RefreshCommandToolbar(false);
    progressBarControl_.SetRange(0, 100);
    progressBarControl_.SetValue(0);
    progressBarControl_.SetShowPercentage(false);
    progressBarControl_.SetSurfaceColor(DarkTheme::WindowBackground());
    ShowWindow(progressBar_, SW_HIDE);
    EnableWindow(stopButton_, FALSE);
    UpdateWindowTitle();
    UpdateCommandButtonsEnabled(false);
}

void MainWindow::ShowControls() {
    HWND controls[] = {
        addFolderButton_, cloneButton_, sortNameButton_, sortAddedButton_,
        commandToolbar_, projectList_, commitList_, logEdit_, logScrollBar_,
        stopButton_
    };
    for (HWND control : controls) {
        ShowWindow(control, SW_SHOW);
    }
    ShowWindow(progressBar_, SW_HIDE);
    ShowScrollBar(logEdit_, SB_VERT, FALSE);
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
}

void MainWindow::StopAsyncWork() {
    if (currentCommitRefreshCancelEvent_ != nullptr) {
        SetEvent(currentCommitRefreshCancelEvent_);
    }
    if (currentCancelEvent_ != nullptr) {
        SetEvent(currentCancelEvent_);
    }
    if (currentCommitRefreshThread_ != nullptr) {
        WaitForSingleObject(currentCommitRefreshThread_, 5000);
        CloseHandle(currentCommitRefreshThread_);
        currentCommitRefreshThread_ = nullptr;
    }
    currentCommitRefreshCancelEvent_ = nullptr;
    currentCommitRefreshPath_.clear();
    if (currentCommandThread_ != nullptr) {
        WaitForSingleObject(currentCommandThread_, 5000);
        CloseHandle(currentCommandThread_);
        currentCommandThread_ = nullptr;
    }
    currentCancelEvent_ = nullptr;

    MSG msg{};
    while (PeekMessageW(&msg, hwnd_, WM_APP_GIT_COMMAND_DONE, WM_APP_GIT_COMMAND_OUTPUT, PM_REMOVE)) {
        switch (msg.message) {
        case WM_APP_GIT_COMMAND_DONE: {
            auto* state = reinterpret_cast<AsyncGitCommandState*>(msg.lParam);
            if (state != nullptr) {
                if (state->cancelEvent != nullptr) {
                    CloseHandle(state->cancelEvent);
                }
                delete state;
            }
            break;
        }
        case WM_APP_GIT_COMMAND_OUTPUT:
            delete reinterpret_cast<AsyncGitOutputState*>(msg.lParam);
            break;
        case WM_APP_COMMITS_REFRESH_DONE: {
            auto* state = reinterpret_cast<AsyncCommitRefreshState*>(msg.lParam);
            if (state != nullptr) {
                if (state->cancelEvent != nullptr) {
                    CloseHandle(state->cancelEvent);
                }
                delete state;
            }
            break;
        }
        default:
            break;
        }
    }
}

void MainWindow::SetCommandUiState(bool running, const std::wstring& statusText) {
    const std::wstring text = statusText.empty() ? (running ? L"Running..." : L"Ready") : statusText;
    baseStatusText_ = text;
    if (running) {
        stopRequested_ = false;
        pendingCommandLineBuffer_.clear();
        if (progressBar_ != nullptr) {
            progressBarControl_.SetValue(0);
            ShowWindow(progressBar_, SW_HIDE);
        }
    }
    paintedStatusText_ = text;
    paintedStatusVisible_ = (text != L"Ready");
    RefreshStatusLabelVisual();
    if (!running) {
        stopRequested_ = false;
        cloneProgressEnabled_ = false;
        ResetGitProgress();
    }
    UpdateCommandButtonsEnabled(running);
    if (stopButton_ != nullptr) {
        EnableWindow(stopButton_, running ? TRUE : FALSE);
    }
}

void MainWindow::RefreshStatusLabelVisual() {
    if (hwnd_ == nullptr) {
        return;
    }
    InvalidateRect(hwnd_, &statusTextRect_, TRUE);
    RedrawWindow(hwnd_, &statusTextRect_, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
}

void MainWindow::RefreshCommandToolbar(bool running) {
    if (commandToolbar_ == nullptr) {
        return;
    }

    const bool hasSelectedGitRepo = !running && selectedRepositoryStateKnown_ && selectedRepositoryIsGit_;
    if (branchToolbarMenu_ != nullptr) {
        DestroyMenu(branchToolbarMenu_);
        branchToolbarMenu_ = nullptr;
    }
    if (remoteToolbarMenu_ != nullptr) {
        DestroyMenu(remoteToolbarMenu_);
        remoteToolbarMenu_ = nullptr;
    }
    if (otherToolbarMenu_ != nullptr) {
        DestroyMenu(otherToolbarMenu_);
        otherToolbarMenu_ = nullptr;
    }
    branchToolbarMenu_ = BuildBranchToolbarMenu(hasSelectedGitRepo);
    remoteToolbarMenu_ = BuildRemoteToolbarMenu();
    otherToolbarMenu_ = BuildOtherToolbarMenu();

    std::vector<darkui::ToolbarItem> items;
    items.push_back({LoadStringResource(IDS_BTN_STATUS), IDC_BTN_STATUS, nullptr, nullptr, 0, false, false, running, false, false, false});
    items.push_back({LoadStringResource(IDS_BTN_COMMIT), IDC_BTN_COMMIT, nullptr, nullptr, 0, false, false, running, false, false, false});
    items.push_back({LoadStringResource(IDS_BTN_PUSH), IDC_BTN_PUSH, nullptr, nullptr, 0, false, false, running, false, false, false});
    items.push_back({LoadStringResource(IDS_BTN_PULL), IDC_BTN_PULL, nullptr, nullptr, 0, false, false, running, false, false, false});
    items.push_back({LoadStringResource(IDS_BTN_FETCH), IDC_BTN_FETCH, nullptr, nullptr, 0, false, false, running, false, false, false});
    items.push_back({LoadStringResource(IDS_BTN_BRANCH), IDC_BTN_BRANCH, nullptr, branchToolbarMenu_, 0, false, false, !hasSelectedGitRepo, false, false, true});
    items.push_back({LoadStringResource(IDS_BTN_REMOTE), IDC_BTN_REMOTE, nullptr, remoteToolbarMenu_, 0, false, false, !hasSelectedGitRepo, false, false, true});
    items.push_back({LoadStringResource(IDS_BTN_OTHER), IDC_BTN_OTHER, nullptr, otherToolbarMenu_, 0, false, false, !hasSelectedGitRepo, false, false, true});
    darkui::ToolbarItem githubItem;
    githubItem.text = L"GitHub";
    githubItem.commandId = IDC_BTN_OPEN_GITHUB;
    githubItem.icon = GetGitHubIcon();
    githubItem.disabled = !hasSelectedGitRepo;
    githubItem.alignRight = true;
    githubItem.iconOnly = true;
    items.push_back(githubItem);
    darkui::ToolbarItem searchItem;
    searchItem.text = L"Search";
    searchItem.commandId = IDC_BTN_SEARCH;
    searchItem.icon = GetSearchIcon();
    searchItem.alignRight = true;
    searchItem.iconOnly = true;
    items.push_back(searchItem);
    commandToolbarControl_.SetItems(items);
}

void MainWindow::UpdateCommandButtonsEnabled(bool running) {
    EnableWindow(cloneButton_, running ? FALSE : TRUE);
    RefreshCommandToolbar(running);
}

void MainWindow::UpdateSelectedRepositoryState(
    const std::wstring& path,
    bool known,
    bool isGitRepository) {
    const std::wstring selectedPath = GetSelectedProjectPath();
    if (path != selectedPath) {
        return;
    }
    selectedRepositoryStateKnown_ = known;
    selectedRepositoryIsGit_ = known && isGitRepository;
}

HMENU MainWindow::BuildBranchToolbarMenu(bool enabled) {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return nullptr;
    }

    UINT stateFlags = enabled ? MF_STRING : (MF_STRING | MF_GRAYED);
    AppendMenuW(menu, stateFlags, IDM_BRANCH_CREATE, L"+ Create Branch");
    AppendMenuW(menu, stateFlags, IDM_BRANCH_PUSH_LOCAL, L"Push Local Branch");
    AppendMenuW(menu, stateFlags, IDM_BRANCH_RENAME, L"Rename Current Branch");
    AppendMenuW(menu, stateFlags, IDM_BRANCH_SWITCH, L"Switch Branch");
    AppendMenuW(menu, stateFlags, IDM_BRANCH_SQUASH, L"Squash Local Commits");
    AppendMenuW(menu, stateFlags, IDM_BRANCH_DELETE, L"Delete Branch");
    return menu;
}

HMENU MainWindow::BuildRemoteToolbarMenu() {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return nullptr;
    }
    AppendMenuW(menu, MF_STRING, IDM_REMOTE_SHOW, L"Show Remotes");
    AppendMenuW(menu, MF_STRING, IDM_REMOTE_SET_ORIGIN, L"Set Origin");
    return menu;
}

HMENU MainWindow::BuildOtherToolbarMenu() {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return nullptr;
    }
    AppendMenuW(menu, MF_STRING, IDM_OTHER_PUSH_FORCE, LoadStringResource(IDS_MENU_PUSH_FORCE).c_str());
    AppendMenuW(menu, MF_STRING, IDM_OTHER_GC_PRUNE, LoadStringResource(IDS_MENU_GC_PRUNE).c_str());
    return menu;
}

void MainWindow::LayoutControls(int width, int height) {
    const int rightX = kLeftPanelWidth + kPadding * 2;
    const int rightWidth = width - rightX - kPadding;
    const int contentTop = kToolbarHeight + kPadding;
    const int contentBottom = height - kPadding - kStatusBarHeight - kPadding;
    const int totalContentHeight = contentBottom - contentTop;
    const int splitGap = kPadding;
    const int paneHeight = (totalContentHeight - splitGap) / 2;

    const int leftButtonsGap = 8;
    const int leftButtonsWidth = kLeftPanelWidth - kPadding;
    const int addButtonWidth = (leftButtonsWidth - leftButtonsGap) / 2;
    const int cloneButtonWidth = leftButtonsWidth - addButtonWidth - leftButtonsGap;
    const int sortButtonHeight = 30;
    const int sortTop = height - kPadding - sortButtonHeight;
    const int projectListTop = 54;
    const int projectListHeight = std::max(120, sortTop - projectListTop - 8);
    const int sortButtonGap = 8;
    const int sortButtonWidth = (leftButtonsWidth - sortButtonGap) / 2;
    MoveWindow(addFolderButton_, kPadding, kPadding, addButtonWidth, 34, TRUE);
    MoveWindow(cloneButton_, kPadding + addButtonWidth + leftButtonsGap, kPadding, cloneButtonWidth, 34, TRUE);
    MoveWindow(projectList_, kPadding, projectListTop, kLeftPanelWidth - kPadding, projectListHeight, TRUE);
    MoveWindow(sortNameButton_, kPadding, sortTop, sortButtonWidth, sortButtonHeight, TRUE);
    MoveWindow(sortAddedButton_, kPadding + sortButtonWidth + sortButtonGap, sortTop,
               sortButtonWidth, sortButtonHeight, TRUE);
    UpdateProjectListColumnWidth(kLeftPanelWidth - kPadding);

    MoveWindow(commandToolbar_, rightX, kPadding, rightWidth, 48, TRUE);

    const bool pagerVisible = commitPageCount_ >= 1;
    const int pagerStrip = pagerVisible ? (kCommitPagerHeight + kCommitPagerGap) : 0;
    const int searchStrip =
        commitSearchVisible_ ? (commitSearchAnimHeight_ + kCommitPagerGap) : 0;
    MoveWindow(commitList_, rightX, contentTop + searchStrip, rightWidth,
               paneHeight - pagerStrip - searchStrip, TRUE);
    UpdateCommitListColumnWidths(rightWidth);
    if (commitSearchVisible_ && commitSearchEdit_ != nullptr) {
        MoveWindow(commitSearchEdit_, rightX, contentTop, rightWidth, commitSearchAnimHeight_, TRUE);
    }
    if (pagerVisible && commitPagerBar_ != nullptr) {
        const int pagerTop = contentTop + paneHeight - kCommitPagerHeight;
        LayoutCommitPagerItems(rightWidth);
        MoveWindow(commitPagerBar_, rightX, pagerTop, commitPagerBarWidth_, kCommitPagerHeight, TRUE);
        if (commitPagerCompressed_ && commitPagerCombo_ != nullptr) {
            MoveWindow(commitPagerCombo_, rightX + commitPagerBarWidth_ + kCommitPagerItemGap,
                       pagerTop, kCommitPagerComboWidth, kCommitPagerHeight, TRUE);
            ShowWindow(commitPagerCombo_, SW_SHOW);
        } else if (commitPagerCombo_ != nullptr) {
            ShowWindow(commitPagerCombo_, SW_HIDE);
        }
        SyncCommitPagerCombo();
        InvalidateRect(commitPagerBar_, nullptr, TRUE);
    } else if (commitPagerCombo_ != nullptr) {
        ShowWindow(commitPagerCombo_, SW_HIDE);
    }
    const int logTop = contentTop + paneHeight + splitGap;
    MoveWindow(logEdit_, rightX, logTop, rightWidth - kLogScrollBarWidth, paneHeight, TRUE);
    MoveWindow(logScrollBar_, rightX + rightWidth - kLogScrollBarWidth, logTop, kLogScrollBarWidth, paneHeight, TRUE);
    const int statusTop = contentBottom + kPadding;
    const int stopWidth = 92;
    const int progressWidth = std::max(220, rightWidth / 2);
    const int progressHeight = 18;
    const int statusWidth = rightWidth - stopWidth - progressWidth - 24;
    statusTextRect_.left = rightX;
    statusTextRect_.top = statusTop;
    statusTextRect_.right = rightX + std::max(120, statusWidth);
    statusTextRect_.bottom = statusTop + kStatusBarHeight;
    MoveWindow(progressBar_, rightX + std::max(120, statusWidth) + 12,
               statusTop + (kStatusBarHeight - progressHeight) / 2,
               progressWidth, progressHeight, TRUE);
    MoveWindow(stopButton_, rightX + rightWidth - stopWidth, statusTop, stopWidth, kStatusBarHeight, TRUE);
    UpdateLogScrollBar();
}

void MainWindow::UpdateProjectListColumnWidth(int listWidth) {
    const int safeWidth = std::max(120, listWidth - 24);
    ListView_SetColumnWidth(projectList_, 0, safeWidth);
}

void MainWindow::UpdateCommitListColumnWidths(int listWidth) {
    if (commitList_ == nullptr) {
        return;
    }

    const int safeWidth = std::max(320, listWidth - 4);
    const int hashWidth = 110;
    const int dateWidth = 210;
    const int messageWidth = std::max(180, safeWidth - hashWidth - dateWidth - 24);

    ListView_SetColumnWidth(commitList_, 0, hashWidth);
    ListView_SetColumnWidth(commitList_, 1, messageWidth);
    ListView_SetColumnWidth(commitList_, 2, dateWidth);
}

void MainWindow::UpdateLogScrollBar() {
    if (logEdit_ == nullptr || logScrollBar_ == nullptr) {
        return;
    }
    ShowScrollBar(logEdit_, SB_VERT, FALSE);
    const int lineCount = std::max(1, static_cast<int>(SendMessageW(logEdit_, EM_GETLINECOUNT, 0, 0)));
    const int visibleLines = GetVisibleLogLines(logEdit_, logFont_ != nullptr ? logFont_ : uiFont_);
    const int maxPos = std::max(0, lineCount - visibleLines);
    const int firstLine = static_cast<int>(SendMessageW(logEdit_, EM_GETFIRSTVISIBLELINE, 0, 0));
    logScrollBarControl_.SetRange(0, maxPos);
    logScrollBarControl_.SetPageSize(visibleLines);
    logScrollBarControl_.SetValue(firstLine);
}

void MainWindow::ScrollLogToPosition(int position) {
    const int current = static_cast<int>(SendMessageW(logEdit_, EM_GETFIRSTVISIBLELINE, 0, 0));
    const int delta = position - current;
    if (delta != 0) {
        SendMessageW(logEdit_, EM_LINESCROLL, 0, delta);
        UpdateLogScrollBar();
    }
}

void MainWindow::ApplyFonts() {
    uiFont_ = CreateFontW(-18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                          DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    projectListFont_ = CreateFontW(-22, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                    CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    commitListFont_ = CreateFontW(-21, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    logFont_ = CreateFontW(-22, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Consolas");
    menuFont_ = CreateFontW(-24, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    g_menuFont = menuFont_;
    HWND controls[] = {addFolderButton_, cloneButton_, sortNameButton_, sortAddedButton_,
                       commitList_, logEdit_, stopButton_,
                       buttonStatus_, buttonCommit_, buttonPush_,
                       buttonPull_, buttonFetch_, buttonBranch_, buttonRemote_, buttonOpenGitHub_};
    for (HWND control : controls) {
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);
    }
    SendMessageW(projectList_, WM_SETFONT, reinterpret_cast<WPARAM>(projectListFont_), TRUE);
    SendMessageW(commitList_, WM_SETFONT, reinterpret_cast<WPARAM>(commitListFont_), TRUE);
    SendMessageW(logEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(logFont_), TRUE);

    SendMessageW(ListView_GetHeader(projectList_), WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);
    SendMessageW(ListView_GetHeader(commitList_), WM_SETFONT, reinterpret_cast<WPARAM>(uiFont_), TRUE);
}

void MainWindow::UpdateProjectSortButtons() {
    const ProjectSortMode sortMode = GetProjectSortMode();
    if (sortNameButton_ != nullptr) {
        EnableWindow(sortNameButton_, sortMode != ProjectSortMode::Name);
        InvalidateRect(sortNameButton_, nullptr, TRUE);
    }
    if (sortAddedButton_ != nullptr) {
        EnableWindow(sortAddedButton_, sortMode != ProjectSortMode::AddedTime);
        InvalidateRect(sortAddedButton_, nullptr, TRUE);
    }
}

void MainWindow::LoadProjectsIntoList() {
    suppressProjectSelectionRefresh_ = true;
    FreeProjectListItemData(projectList_);
    ListView_DeleteAllItems(projectList_);
    int index = 0;
    const std::vector<std::wstring> sortedProjects =
        BuildSortedProjectList(projectStore_.GetProjects(), GetProjectSortMode());
    for (const std::wstring& path : sortedProjects) {
        LVITEMW item{};
        item.mask = LVIF_TEXT | LVIF_PARAM;
        std::wstring label = BaseNameFromPath(path);
        item.iItem = index++;
        item.pszText = label.data();
        item.lParam = reinterpret_cast<LPARAM>(new std::wstring(path));
        ListView_InsertItem(projectList_, &item);
    }

    const int projectCount = ListView_GetItemCount(projectList_);
    if (projectCount == 1) {
        ListView_SetItemState(projectList_, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(projectList_, 0, FALSE);
    } else if (!projectStore_.GetLastProject().empty()) {
        SelectProjectByPath(projectStore_.GetLastProject());
        if (ListView_GetNextItem(projectList_, -1, LVNI_SELECTED) < 0 && projectCount > 0) {
            ListView_SetItemState(projectList_, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(projectList_, 0, FALSE);
        }
    } else if (projectCount > 0) {
        ListView_SetItemState(projectList_, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(projectList_, 0, FALSE);
    }
    suppressProjectSelectionRefresh_ = false;
}

void MainWindow::RefreshCurrentRepository() {
    const std::wstring path = GetSelectedProjectPath();
    if (path.empty()) {
        ListView_DeleteAllItems(commitList_);
        UpdateWindowTitle();
        ClearLog();
        currentProjectPath_.clear();
        selectedRepositoryStateKnown_ = false;
        selectedRepositoryIsGit_ = false;
        UpdateCommandButtonsEnabled(commandRunning_);
        return;
    }

    if (currentProjectPath_ != path) {
        currentProjectPath_ = path;
        ClearLog();
    }

    UpdateSelectedRepositoryState(path, false, false);
    projectStore_.SetLastProject(path);
    projectStore_.Save();
    UpdateWindowTitle();
    const bool isGitRepository = GitRunner::IsGitRepository(path);
    UpdateSelectedRepositoryState(path, true, isGitRepository);
    UpdateCommandButtonsEnabled(commandRunning_);

    if (!isGitRepository) {
        ShowCommitPlaceholder(LoadStringResource(IDS_MSG_NOT_GIT_REPO_HINT));
        return;
    }

    RefreshCommitList();
}

void MainWindow::RefreshCommitList(int limit, int pageAfterLoad) {
    const std::wstring path = GetSelectedProjectPath();
    if (path.empty()) {
        ListView_DeleteAllItems(commitList_);
        return;
    }

    if (!selectedRepositoryStateKnown_ || !selectedRepositoryIsGit_) {
        ShowCommitPlaceholder(LoadStringResource(IDS_MSG_NOT_GIT_REPO_HINT));
        return;
    }

    // 进入仓库 / 常规刷新（status 等）一律只读第一页；只有点「下一页」「尾页」才增量或全量读取
    if (path != commitListRepoPath_) {
        commitListRepoPath_ = path;
        limit = kCommitPageSize;
        pageAfterLoad = 0;
        commitListFullyLoaded_ = false;
    } else if (limit == 0) {
        limit = kCommitPageSize;
        pageAfterLoad = 0;
        // 是否还有更多交给本次读取结果判定，避免刷新时按钮闪现
    }
    if (pageAfterLoad == 0) {
        commitPage_ = 0;
    }

    const auto cachedCommits = cacheDatabase_.GetCommitList(path, limit);
    if (!cachedCommits.empty()) {
        PopulateCommitList(cachedCommits);
    } else {
        ShowCommitPlaceholder(L"Loading commits...");
    }

    // 「下一页 / 尾页」是更大的读取请求，应取代仍在进行的第一页读取
    const bool expandRequest = pageAfterLoad > 0 || pageAfterLoad == kCommitPageToLast;
    if (!expandRequest &&
        currentCommitRefreshThread_ != nullptr &&
        currentCommitRefreshCancelEvent_ != nullptr &&
        currentCommitRefreshPath_ == path &&
        WaitForSingleObject(currentCommitRefreshThread_, 0) == WAIT_TIMEOUT) {
        return;
    }

    CancelCommitRefresh();

    auto* state = new AsyncCommitRefreshState();
    state->hwnd = hwnd_;
    state->repoPath = path;
    state->limit = limit;
    state->pageAfterLoad = pageAfterLoad;
    state->token = ++commitRefreshToken_;
    state->previousCommits = cachedCommits;
    state->cancelEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (state->cancelEvent == nullptr) {
        delete state;
        return;
    }

    currentCommitRefreshCancelEvent_ = state->cancelEvent;
    currentCommitRefreshPath_ = path;

    const HANDLE thread = CreateThread(
        nullptr, 0, MainWindow::AsyncCommitRefreshThread, state, 0, nullptr);
    if (thread == nullptr) {
        CloseHandle(state->cancelEvent);
        delete state;
        currentCommitRefreshCancelEvent_ = nullptr;
        currentCommitRefreshPath_.clear();
        return;
    }
    currentCommitRefreshThread_ = thread;
    if (pageAfterLoad == kCommitPageToLast) {
        SetCommitPagerLastLoading(true);
    }
}

void MainWindow::CancelCommitRefresh() {
    // 旧请求一旦作废，按钮上的读取动画也要一起收起（包括命令发起时的取消）
    SetCommitPagerLastLoading(false);
    const bool hadRefresh =
        currentCommitRefreshCancelEvent_ != nullptr || currentCommitRefreshThread_ != nullptr;
    if (currentCommitRefreshCancelEvent_ != nullptr) {
        SetEvent(currentCommitRefreshCancelEvent_);
    }
    if (currentCommitRefreshThread_ != nullptr) {
        CloseHandle(currentCommitRefreshThread_);
        currentCommitRefreshThread_ = nullptr;
    }
    currentCommitRefreshCancelEvent_ = nullptr;
    currentCommitRefreshPath_.clear();
    if (hadRefresh) {
        ++commitRefreshToken_;
    }
}

void MainWindow::PopulateCommitList(const std::vector<CommitInfo>& commits) {
    allCommits_ = commits;
    if (commitSearchActive_) {
        ExecuteCommitSearch();  // re-run the current query against the fresh list
    } else {
        RefreshCommitDisplay();
    }
}

void MainWindow::RefreshCommitDisplay() {
    commitDisplayList_ = commitSearchActive_ ? &searchResults_ : &allCommits_;
    const size_t total = commitDisplayList_->size();
    commitPageCount_ = static_cast<int>((total + kCommitPageSize - 1) / kCommitPageSize);
    if (commitPage_ >= commitPageCount_) {
        commitPage_ = std::max(0, commitPageCount_ - 1);
    }
    UpdateCommitPager();
    ApplyCommitPage();
}

void MainWindow::ExecuteCommitSearch() {
    if (commitSearchEditControl_.hwnd() == nullptr) {
        return;
    }
    const std::wstring query = Trim(commitSearchEditControl_.GetText());
    commitSearchQuery_ = query;
    searchResults_.clear();
    if (!query.empty()) {
        const std::wstring needle = LowercaseCopy(query);
        auto matches = [&needle](const std::wstring& text) {
            return LowercaseCopy(text).find(needle) != std::wstring::npos;
        };
        for (const CommitInfo& commit : allCommits_) {
            if (matches(commit.hash) || matches(commit.fullHash) ||
                matches(commit.author) || matches(commit.date) ||
                matches(commit.message) || matches(commit.body)) {
                searchResults_.push_back(commit);
            }
        }
    }
    commitSearchActive_ = !query.empty();
    commitPage_ = 0;
    RefreshCommitDisplay();
}

void MainWindow::ToggleCommitSearch() {
    SetCommitSearchVisible(commitSearchEdit_ != nullptr && !commitSearchVisible_);
}

void MainWindow::SetCommitSearchVisible(bool visible) {
    if (commitSearchEdit_ == nullptr) {
        return;
    }
    if (visible) {
        commitSearchVisible_ = true;
        if (commitSearchAnimHeight_ == 0) {
            ShowWindow(commitSearchEdit_, SW_SHOW);
        }
        commitSearchAnimTarget_ = kCommitSearchBarHeight;
        SetTimer(hwnd_, kCommitSearchAnimTimerId, 16, nullptr);
        if (commitSearchEditControl_.edit_hwnd() != nullptr) {
            SetFocus(commitSearchEditControl_.edit_hwnd());
        }
        return;
    }
    // Closing: restore the full commit list right away so it slides back in
    // underneath the collapsing search box.
    KillTimer(hwnd_, kCommitSearchDebounceTimerId);
    commitSearchQuery_.clear();
    searchResults_.clear();
    commitSearchActive_ = false;
    commitPage_ = 0;
    if (commitSearchEditControl_.hwnd() != nullptr) {
        commitSearchEditControl_.SetText(L"");
    }
    if (commitSearchEditControl_.edit_hwnd() != nullptr) {
        SetFocus(hwnd_);
    }
    commitSearchAnimTarget_ = 0;
    SetTimer(hwnd_, kCommitSearchAnimTimerId, 16, nullptr);
    RefreshCommitDisplay();
}

void MainWindow::ApplyCommitPage() {
    ListView_DeleteAllItems(commitList_);
    const std::vector<CommitInfo>* display =
        commitDisplayList_ != nullptr ? commitDisplayList_ : &allCommits_;
    const size_t start = static_cast<size_t>(std::max(0, commitPage_)) * kCommitPageSize;
    const size_t end = std::min(start + static_cast<size_t>(kCommitPageSize), display->size());
    for (size_t i = start; i < end; ++i) {
        const int row = static_cast<int>(i - start);
        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = row;
        item.pszText = const_cast<LPWSTR>((*display)[i].hash.c_str());
        ListView_InsertItem(commitList_, &item);
        ListView_SetItemText(commitList_, row, 1, const_cast<LPWSTR>((*display)[i].message.c_str()));
        ListView_SetItemText(commitList_, row, 2, const_cast<LPWSTR>((*display)[i].date.c_str()));
    }
    if (display->empty() && commitSearchActive_) {
        ShowCommitPlaceholderRow(L"No matching commits");
    }
}

void MainWindow::SetCommitPage(int page) {
    if (commitPageCount_ <= 0) {
        return;
    }
    page = std::clamp(page, 0, commitPageCount_ - 1);
    if (page == commitPage_) {
        return;
    }
    commitPage_ = page;
    ApplyCommitPage();
    LayoutCommitPagerItems(commitPagerAvailWidth_);
    if (commitPagerBar_ != nullptr) {
        InvalidateRect(commitPagerBar_, nullptr, FALSE);
    }
    commitPagerComboControl_.SetSelection(commitPage_, false);
}

void MainWindow::UpdateCommitPager() {
    const bool visible = commitPageCount_ >= 1;
    if (commitPagerBar_ != nullptr) {
        ShowWindow(commitPagerBar_, visible ? SW_SHOW : SW_HIDE);
    }
    if (visible && hwnd_ != nullptr && addFolderButton_ != nullptr) {
        RECT rect{};
        GetClientRect(hwnd_, &rect);
        LayoutControls(rect.right - rect.left, rect.bottom - rect.top);
    } else if (commitPagerCombo_ != nullptr) {
        ShowWindow(commitPagerCombo_, SW_HIDE);
    }
}

void MainWindow::SetCommitPagerLastLoading(bool loading) {
    if (commitPagerLastLoading_ == loading) {
        return;
    }
    commitPagerLastLoading_ = loading;
    if (hwnd_ != nullptr) {
        if (loading) {
            SetTimer(hwnd_, kCommitPagerLoadingTimerId, kCommitPagerLoadingTimerMs, nullptr);
        } else {
            KillTimer(hwnd_, kCommitPagerLoadingTimerId);
        }
    }
    if (commitPagerBar_ != nullptr) {
        InvalidateRect(commitPagerBar_, nullptr, FALSE);
    }
}

void MainWindow::LayoutCommitPagerItems(int availWidth) {
    commitPagerAvailWidth_ = availWidth;
    commitPagerItems_.clear();
    commitPagerCompressed_ = false;
    commitPagerBarWidth_ = 0;
    const int pageCount = commitPageCount_;
    if (pageCount <= 0 || commitPagerBar_ == nullptr) {
        return;
    }

    HDC dc = GetDC(commitPagerBar_);
    HFONT oldFont = uiFont_ != nullptr ? static_cast<HFONT>(SelectObject(dc, uiFont_)) : nullptr;
    const std::wstring lastLabel = std::to_wstring(pageCount);
    SIZE extent{};
    GetTextExtentPoint32W(dc, lastLabel.c_str(), static_cast<int>(lastLabel.size()), &extent);
    commitPagerButtonWidth_ = std::max(36, static_cast<int>(extent.cx) + 18);
    GetTextExtentPoint32W(dc, L"…", 1, &extent);
    commitPagerEllipsisWidth_ = std::max(22, static_cast<int>(extent.cx) + 14);
    SIZE nextExtent{};
    SIZE lastExtent{};
    SIZE loadingExtent{};
    GetTextExtentPoint32W(dc, L"下一页", 3, &nextExtent);
    GetTextExtentPoint32W(dc, L"尾页", 2, &lastExtent);
    GetTextExtentPoint32W(dc, L"读取中", 3, &loadingExtent);
    const int actionLabelWidth =
        std::max(static_cast<int>(nextExtent.cx),
                 std::max(static_cast<int>(lastExtent.cx), static_cast<int>(loadingExtent.cx)));
    // 尾页读取动画要在文字左侧画 spinner，统一预留出它的位置
    commitPagerActionWidth_ = std::max(52, actionLabelWidth + 20 + kCommitPagerSpinnerLeft);
    if (oldFont != nullptr) {
        SelectObject(dc, oldFont);
    }
    ReleaseDC(commitPagerBar_, dc);

    // 只读到第一页时，页码控件只列出「已读取页数」，右侧再挂「下一页」「尾页」
    const bool showActions = !commitListFullyLoaded_ && !commitSearchActive_;
    const int actionsWidth =
        showActions ? 2 * (commitPagerActionWidth_ + kCommitPagerItemGap) : 0;

    const int allItemsWidth =
        pageCount * (commitPagerButtonWidth_ + kCommitPagerItemGap) - kCommitPagerItemGap +
        actionsWidth;
    if (allItemsWidth <= availWidth) {
        // Everything fits: show every page button and no dropdown.
        for (int p = 1; p <= pageCount; ++p) {
            commitPagerItems_.push_back({true, p});
        }
        if (showActions) {
            commitPagerItems_.push_back({false, 0, kPagerActionNext});
            commitPagerItems_.push_back({false, 0, kPagerActionLast});
        }
        commitPagerBarWidth_ = availWidth;
        return;
    }

    commitPagerCompressed_ = true;
    const int comboReserve = kCommitPagerComboWidth + kCommitPagerItemGap;
    const int barAvail = std::max(commitPagerButtonWidth_ * 2, availWidth - comboReserve);
    commitPagerBarWidth_ = barAvail;

    const int fixedWidth = commitPagerButtonWidth_ * 2 + commitPagerEllipsisWidth_ * 2 +
                           actionsWidth + kCommitPagerItemGap * 4;
    int windowCount = (barAvail - fixedWidth + kCommitPagerItemGap) /
                      (commitPagerButtonWidth_ + kCommitPagerItemGap);
    windowCount = std::clamp(windowCount, 1, std::max(1, pageCount - 2));

    const int current = commitPage_ + 1;
    int windowStart = current - (windowCount - 1) / 2;
    int windowEnd = windowStart + windowCount - 1;
    if (windowStart < 2) {
        windowStart = 2;
        windowEnd = windowStart + windowCount - 1;
    }
    if (windowEnd > pageCount - 1) {
        windowEnd = pageCount - 1;
        windowStart = windowEnd - windowCount + 1;
    }
    windowStart = std::max(windowStart, 2);
    windowEnd = std::min(windowEnd, pageCount - 1);
    if (windowStart == 3) {
        --windowStart;  // only page 2 hidden → show it instead of an ellipsis
    }
    if (windowEnd == pageCount - 2) {
        ++windowEnd;  // same on the right side
    }

    commitPagerItems_.push_back({true, 1});
    if (windowStart > 2) {
        commitPagerItems_.push_back({false, 0});
    }
    for (int p = windowStart; p <= windowEnd; ++p) {
        commitPagerItems_.push_back({true, p});
    }
    if (windowEnd < pageCount - 1) {
        commitPagerItems_.push_back({false, 0});
    }
    commitPagerItems_.push_back({true, pageCount});
    if (showActions) {
        commitPagerItems_.push_back({false, 0, kPagerActionNext});
        commitPagerItems_.push_back({false, 0, kPagerActionLast});
    }
}

void MainWindow::SyncCommitPagerCombo() {
    if (commitPagerComboControl_.hwnd() == nullptr || commitPageCount_ <= 0) {
        return;
    }
    if (commitPagerComboControl_.GetCount() != static_cast<size_t>(commitPageCount_)) {
        std::vector<darkui::ComboItem> pages;
        pages.reserve(static_cast<size_t>(commitPageCount_));
        for (int i = 1; i <= commitPageCount_; ++i) {
            darkui::ComboItem item;
            item.text = std::to_wstring(i);
            pages.push_back(std::move(item));
        }
        commitPagerComboControl_.SetItems(pages);
    }
    commitPagerComboControl_.SetSelection(std::clamp(commitPage_, 0, commitPageCount_ - 1), false);
}

int MainWindow::HitTestCommitPagerItem(int x) const {
    int cursor = 0;
    for (size_t i = 0; i < commitPagerItems_.size(); ++i) {
        const CommitPagerItem& item = commitPagerItems_[i];
        const int width = item.isPage
                              ? commitPagerButtonWidth_
                              : (item.action != 0 ? commitPagerActionWidth_
                                                  : commitPagerEllipsisWidth_);
        if (x >= cursor && x < cursor + width) {
            return static_cast<int>(i);
        }
        cursor += width + kCommitPagerItemGap;
    }
    return -1;
}

void MainWindow::ShowCommitPlaceholder(const std::wstring& message) {
    allCommits_.clear();
    searchResults_.clear();
    commitSearchActive_ = false;
    commitSearchQuery_.clear();
    commitDisplayList_ = &allCommits_;
    KillTimer(hwnd_, kCommitSearchDebounceTimerId);
    commitPageCount_ = 0;
    commitPage_ = 0;
    UpdateCommitPager();
    ListView_DeleteAllItems(commitList_);

    LVITEMW item{};
    item.mask = LVIF_TEXT;
    item.iItem = 0;
    std::wstring dash = L"-";
    item.pszText = dash.data();
    ListView_InsertItem(commitList_, &item);

    std::wstring text = message;
    ListView_SetItemText(commitList_, 0, 1, text.data());
}

void MainWindow::ShowCommitPlaceholderRow(const std::wstring& message) {
    ListView_DeleteAllItems(commitList_);

    LVITEMW item{};
    item.mask = LVIF_TEXT;
    item.iItem = 0;
    std::wstring dash = L"-";
    item.pszText = dash.data();
    ListView_InsertItem(commitList_, &item);

    std::wstring text = message;
    ListView_SetItemText(commitList_, 0, 1, text.data());
}

void MainWindow::ClearLog() {
    if (commandOutputFlushScheduled_) {
        KillTimer(hwnd_, kLogFlushTimerId);
        commandOutputFlushScheduled_ = false;
    }
    pendingCommandOutput_.clear();
    pendingCommandLineBuffer_.clear();
    currentCommandOutputColor_ = kLogDefaultText;
    SetWindowTextW(logEdit_, L"");
    UpdateLogScrollBar();
}

void MainWindow::AppendLog(const std::wstring& text) {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    std::wstringstream stream;
    stream << L"["
           << (st.wHour < 10 ? L"0" : L"") << st.wHour << L":"
           << (st.wMinute < 10 ? L"0" : L"") << st.wMinute << L":"
           << (st.wSecond < 10 ? L"0" : L"") << st.wSecond << L"] "
           << text << L"\r\n";

    AppendLogRichText(stream.str(), kLogDefaultText);
}

void MainWindow::AppendLogRichText(const std::wstring& text, COLORREF color) {
    SendMessageW(logEdit_, WM_SETREDRAW, FALSE, 0);
    const LRESULT currentLength = SendMessageW(logEdit_, WM_GETTEXTLENGTH, 0, 0);
    if (currentLength > static_cast<LRESULT>(kMaxLogChars)) {
        const size_t trimChars = static_cast<size_t>(currentLength) - kLogTrimTargetChars;
        CHARRANGE trimRange{};
        trimRange.cpMin = 0;
        trimRange.cpMax = static_cast<LONG>(trimChars);
        SendMessageW(logEdit_, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&trimRange));
        SendMessageW(logEdit_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
    }

    CHARRANGE range{-1, -1};
    SendMessageW(logEdit_, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));

    CHARFORMAT2W format{};
    format.cbSize = sizeof(format);
    format.dwMask = CFM_COLOR;
    format.crTextColor = color;
    SendMessageW(logEdit_, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&format));
    SendMessageW(logEdit_, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
    SendMessageW(logEdit_, WM_VSCROLL, MAKEWPARAM(SB_BOTTOM, 0), 0);
    SendMessageW(logEdit_, EM_SCROLLCARET, 0, 0);
    SendMessageW(logEdit_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(logEdit_, nullptr, FALSE);
    UpdateLogScrollBar();
}

void MainWindow::AppendCommandOutputChunk(const std::wstring& text) {
    std::wstring rawBuffer = pendingCommandLineBuffer_;
    pendingCommandLineBuffer_.clear();
    std::wstring visibleBuffer;

    auto flushVisible = [this, &visibleBuffer]() {
        if (!visibleBuffer.empty()) {
            AppendLogRichText(visibleBuffer, currentCommandOutputColor_);
            visibleBuffer.clear();
        }
    };

    auto handleCompletedLine = [this, &visibleBuffer, &flushVisible](std::wstring line) {
        int percent = 0;
        std::wstring label;
        if (cloneProgressEnabled_ && TryParseGitProgressLine(line, &percent, &label)) {
            flushVisible();
            if (!stopRequested_ && progressBar_ != nullptr) {
                ShowWindow(progressBar_, SW_SHOW);
                progressBarControl_.SetValue(percent);
            }
            if (!stopRequested_) {
                std::wstring status = label + L" " + std::to_wstring(percent) + L"%";
                paintedStatusText_ = status;
                paintedStatusVisible_ = true;
                RefreshStatusLabelVisual();
            }
            return;
        }

        if (progressBar_ != nullptr && IsWindowVisible(progressBar_) && Trim(line).empty()) {
            return;
        }

        visibleBuffer += line;
        visibleBuffer += L"\r\n";
    };

    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t ch = text[i];
        if (ch == L'\x001b' && i + 1 < text.size() && text[i + 1] == L'[') {
            i += 2;
            std::wstring codeText;
            while (i < text.size() && text[i] != L'm') {
                codeText += text[i];
                ++i;
            }

            std::wstringstream codeStream(codeText);
            std::wstring segment;
            while (std::getline(codeStream, segment, L';')) {
                if (segment.empty()) {
                    continue;
                }
                const int code = _wtoi(segment.c_str());
                if (code == 0 || code == 39) {
                    currentCommandOutputColor_ = kLogDefaultText;
                } else {
                    currentCommandOutputColor_ = MapAnsiColor(code, currentCommandOutputColor_);
                }
            }
            continue;
        }

        if (ch == L'\r') {
            if (i + 1 >= text.size() || text[i + 1] != L'\n') {
                handleCompletedLine(rawBuffer);
                rawBuffer.clear();
            }
            continue;
        }

        if (ch == L'\n') {
            handleCompletedLine(rawBuffer);
            rawBuffer.clear();
            continue;
        }

        rawBuffer.push_back(ch);
    }

    flushVisible();
    pendingCommandLineBuffer_ = rawBuffer;
}

void MainWindow::FlushPendingCommandOutput() {
    if (pendingCommandOutput_.empty()) {
        return;
    }
    std::wstring text;
    text.swap(pendingCommandOutput_);
    AppendCommandOutputChunk(text);
}

void MainWindow::ResetGitProgress() {
    pendingCommandLineBuffer_.clear();
    if (progressBar_ != nullptr) {
        progressBarControl_.SetValue(0);
        ShowWindow(progressBar_, SW_HIDE);
    }
    paintedStatusText_ = baseStatusText_;
    paintedStatusVisible_ = (baseStatusText_ != L"Ready");
    RefreshStatusLabelVisual();
}

void MainWindow::AppendCommandResult(const GitCommandResult& result) {
    if (!result.outputStreamed) {
        AppendLog(L"$ " + result.commandLine);
        if (!result.output.empty()) {
            currentCommandOutputColor_ = kLogDefaultText;
            AppendCommandOutputChunk(result.output);
        }
    }
    currentCommandOutputColor_ = kLogDefaultText;
    if (result.cancelled) {
        AppendLog(L"Command cancelled.");
    } else {
        AppendLog(result.success ? L"Command completed." : L"Command failed.");
    }
}

void MainWindow::SelectProjectByPath(const std::wstring& path) {
    const int count = ListView_GetItemCount(projectList_);
    for (int i = 0; i < count; ++i) {
        LVITEMW item{};
        item.mask = LVIF_PARAM;
        item.iItem = i;
        if (ListView_GetItem(projectList_, &item) && item.lParam != 0) {
            const auto* itemPath = reinterpret_cast<const std::wstring*>(item.lParam);
            if (*itemPath == path) {
                ListView_SetItemState(projectList_, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                ListView_EnsureVisible(projectList_, i, FALSE);
                return;
            }
        }
    }
}

std::wstring MainWindow::GetSelectedProjectPath() const {
    const int index = ListView_GetNextItem(projectList_, -1, LVNI_SELECTED);
    if (index < 0) {
        return L"";
    }

    LVITEMW item{};
    item.mask = LVIF_PARAM;
    item.iItem = index;
    if (ListView_GetItem(projectList_, &item) && item.lParam != 0) {
        return *reinterpret_cast<const std::wstring*>(item.lParam);
    }
    return L"";
}

std::wstring MainWindow::GetSelectedCommitHash() const {
    const int index = ListView_GetNextItem(commitList_, -1, LVNI_SELECTED);
    if (index < 0) {
        return L"";
    }

    wchar_t buffer[256] = {};
    ListView_GetItemText(commitList_, index, 0, buffer, 256);
    return buffer;
}

std::wstring MainWindow::GetSelectedProjectDisplayName() const {
    const std::wstring path = GetSelectedProjectPath();
    return path.empty() ? LoadStringResource(IDS_APP_TITLE) : BaseNameFromPath(path);
}

ProjectSortMode MainWindow::GetProjectSortMode() const {
    return projectStore_.GetProjectSortMode();
}

void MainWindow::SetProjectSortMode(ProjectSortMode mode) {
    if (projectStore_.GetProjectSortMode() == mode) {
        UpdateProjectSortButtons();
        return;
    }
    const std::wstring selectedPath = GetSelectedProjectPath();
    projectStore_.SetProjectSortMode(mode);
    projectStore_.Save();
    LoadProjectsIntoList();
    if (!selectedPath.empty()) {
        SelectProjectByPath(selectedPath);
    }
    UpdateProjectSortButtons();
}

void MainWindow::AddFolder() {
    const std::wstring title = LoadStringResource(IDS_MSG_ADD_REPO_TITLE);
    const std::wstring repoPath = SelectFolderModern(hwnd_, title);
    if (repoPath.empty()) {
        return;
    }
    if (projectStore_.Contains(repoPath)) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_PROJECT_EXISTS).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }
    if (!projectStore_.AddProject(repoPath) || !projectStore_.Save()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_ADD_FOLDER_FAIL).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONERROR);
        return;
    }

    LoadProjectsIntoList();
    SelectProjectByPath(repoPath);
    RefreshCurrentRepository();
}

void MainWindow::RemoveSelectedProject() {
    const std::wstring path = GetSelectedProjectPath();
    if (path.empty()) {
        return;
    }
    if (MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_REMOVE_REPO).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONQUESTION | MB_YESNO) != IDYES) {
        return;
    }
    projectStore_.RemoveProject(path);
    projectStore_.Save();
    cacheDatabase_.RemoveRepository(path);
    LoadProjectsIntoList();
    RefreshCurrentRepository();
}

void MainWindow::ShowProjectContextMenu(POINT screenPoint) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, IDM_PROJECT_GIT_INIT, L"git init");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_PROJECT_REMOVE, LoadStringResource(IDS_MENU_REMOVE).c_str());
    AppendMenuW(menu, MF_STRING, IDM_PROJECT_OPEN_EXPLORER, LoadStringResource(IDS_MENU_OPEN_EXPLORER).c_str());
    AppendMenuW(menu, MF_STRING, IDM_PROJECT_OPEN_TERMINAL, LoadStringResource(IDS_MENU_OPEN_TERMINAL).c_str());
    AppendMenuW(menu, MF_STRING, IDM_PROJECT_REFRESH, LoadStringResource(IDS_MENU_REFRESH).c_str());
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, screenPoint.x, screenPoint.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
}

void MainWindow::ShowCommitContextMenu(POINT screenPoint) {
    const std::wstring hash = GetSelectedCommitHash();
    if (hash.empty()) {
        return;
    }

    if (commitContextMenu_ != nullptr) {
        DestroyMenu(commitContextMenu_);
        commitContextMenu_ = nullptr;
    }

    commitContextMenu_ = CreatePopupMenu();
    UINT insertIndex = 0;
    if (CanEditSelectedCommitMessage()) {
        InsertOwnerDrawMenuItem(commitContextMenu_, IDM_COMMIT_EDIT_MESSAGE, L"edit commit message", insertIndex++);
    }
    InsertOwnerDrawMenuItem(commitContextMenu_, IDM_COMMIT_COPY_HASH, L"copy commit hash", insertIndex++);
    InsertOwnerDrawMenuItem(commitContextMenu_, IDM_COMMIT_REVERT, L"git revert", insertIndex++);
    InsertOwnerDrawMenuItem(commitContextMenu_, IDM_COMMIT_REAPPLY, L"Reapply", insertIndex++);
    InsertOwnerDrawMenuItem(commitContextMenu_, IDM_COMMIT_RESET_HARD, L"git reset here (Hard)", insertIndex++);
    InsertOwnerDrawMenuItem(commitContextMenu_, IDM_COMMIT_RESET_SOFT, L"git reset here (Soft)", insertIndex++);
    TrackPopupMenu(commitContextMenu_, TPM_RIGHTBUTTON, screenPoint.x, screenPoint.y, 0, hwnd_, nullptr);
}

void MainWindow::ShowCommitDetails() {
    const std::wstring repoPath = GetSelectedProjectPath();
    const std::wstring hash = GetSelectedCommitHash();
    if (repoPath.empty() || hash.empty() || !GitRunner::IsGitRepository(repoPath)) {
        return;
    }

    auto* state = new CommitDetailWindowState();
    state->cacheDatabase = &cacheDatabase_;
    state->repoPath = repoPath;
    state->commitHash = hash;
    state->title = L"Commit Details - " + hash;
    if (!cacheDatabase_.GetCommitDetail(repoPath, hash, &state->summary, &state->diffs)) {
        state->summary = FormatCommitSummary(GitRunner::GetCommitDetails(repoPath, hash));
        state->diffs = GitRunner::GetCommitFileDiffs(repoPath, hash, false);
        cacheDatabase_.PutCommitDetail(repoPath, hash, state->summary, state->diffs);
    }
    state->uiFont = uiFont_;
    state->codeFont = logFont_;

    RECT mainRect{};
    GetWindowRect(hwnd_, &mainRect);
    const int width = ((mainRect.right - mainRect.left) * 9) / 10;
    const int height = ((mainRect.bottom - mainRect.top) * 9) / 10;
    const int x = mainRect.left + ((mainRect.right - mainRect.left) - width) / 2;
    const int y = mainRect.top + ((mainRect.bottom - mainRect.top) - height) / 2;

    HWND detail = CreateWindowExW(
        0,
        kCommitDetailWindowClass,
        state->title.c_str(),
        WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_MAXIMIZEBOX | WS_THICKFRAME,
        x, y, width, height,
        nullptr, nullptr, instance_, state);

    if (detail == nullptr) {
        delete state;
    }
}

void MainWindow::OpenSelectedInExplorer() {
    const std::wstring path = GetSelectedProjectPath();
    if (!path.empty()) {
        ShellExecuteW(hwnd_, L"open", L"explorer.exe", path.c_str(), nullptr, SW_SHOWNORMAL);
    }
}

void MainWindow::OpenSelectedInTerminal() {
    const std::wstring path = GetSelectedProjectPath();
    if (!path.empty()) {
        std::wstring parameters = L"/K cd /d \"" + path + L"\"";
        ShellExecuteW(hwnd_, L"open", L"cmd.exe", parameters.c_str(), nullptr, SW_SHOWNORMAL);
    }
}

std::wstring MainWindow::GetGitHubWebUrlForRepo(const std::wstring& repoPath) const {
    if (repoPath.empty() || !GitRunner::IsGitRepository(repoPath)) {
        return L"";
    }

    const GitCommandResult result = GitRunner::RunGitCommand(repoPath, {L"remote", L"get-url", L"origin"});
    if (!result.success) {
        return L"";
    }
    return NormalizeGitHubRemoteUrl(result.output);
}

void MainWindow::OpenCurrentGitHubRepo() {
    const std::wstring url = GetGitHubWebUrlForRepo(GetSelectedProjectPath());
    const std::wstring targetUrl = url.empty() ? L"https://github.com/new" : url;
    ShellExecuteW(hwnd_, L"open", targetUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void MainWindow::StartAsyncGitCommand(
    const std::wstring& repoPath,
    const std::vector<std::wstring>& args,
    bool refreshCommitsAfter,
    const std::wstring& cleanupFilePath,
    const std::vector<std::vector<std::wstring>>& preCommands,
    const std::vector<std::wstring>& extraCleanupFilePaths) {
    auto* state = new AsyncGitCommandState();
    state->hwnd = hwnd_;
    state->repoPath = repoPath;
    state->preCommands = preCommands;
    state->args = args;
    state->refreshCommitsAfter = refreshCommitsAfter;
    state->cleanupFilePath = cleanupFilePath;
    state->extraCleanupFilePaths = extraCleanupFilePaths;
    state->cancelEvent = currentCancelEvent_;

    const HANDLE thread = CreateThread(
        nullptr, 0, MainWindow::AsyncGitCommandThread, state, 0, nullptr);
    if (thread == nullptr) {
        DeleteCleanupFiles(cleanupFilePath, extraCleanupFilePaths);
        delete state;
        commandRunning_ = false;
        if (currentCancelEvent_ != nullptr) {
            CloseHandle(currentCancelEvent_);
            currentCancelEvent_ = nullptr;
        }
        SetCommandUiState(false, L"Ready");
        MessageBoxW(hwnd_, L"Failed to start background git task.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONERROR);
        return;
    }
    currentCommandThread_ = thread;
}

void MainWindow::RunSimpleCommand(
    const std::vector<std::wstring>& args,
    bool refreshCommitsAfter,
    const std::wstring& cleanupFilePath,
    const std::vector<std::vector<std::wstring>>& preCommands,
    const std::vector<std::wstring>& extraCleanupFilePaths) {
    const std::wstring path = GetSelectedProjectPath();
    if (path.empty()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_SELECT_REPO).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }
    if (commandRunning_) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_COMMAND_RUNNING).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    if (refreshCommitsAfter) {
        CancelCommitRefresh();
    }
    commandRunning_ = true;
    cloneProgressEnabled_ = false;
    stopRequested_ = false;
    currentCancelEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (currentCancelEvent_ == nullptr) {
        commandRunning_ = false;
        MessageBoxW(hwnd_, L"Failed to create cancel event.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONERROR);
        return;
    }
    SetCommandUiState(true, L"Running...");
    AppendLog(L"Running git command in background...");
    currentCommandOutputColor_ = kLogDefaultText;
    AppendLog(L"$ " + BuildGitCommandText(args));
    StartAsyncGitCommand(path, args, refreshCommitsAfter, cleanupFilePath, preCommands, extraCleanupFilePaths);
}

void MainWindow::RunGitInit(const std::wstring& requestedPath) {
    std::wstring repoPath = requestedPath;
    if (repoPath.empty()) {
        std::wstring title = LoadStringResource(IDS_MSG_INIT_REPO_TITLE);
        repoPath = SelectFolderModern(hwnd_, title);
    }

    if (repoPath.empty()) {
        return;
    }

    if (GitRunner::IsGitRepository(repoPath)) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_ALREADY_GIT_REPO).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    const std::filesystem::path folder(repoPath);
    const std::filesystem::path gitIgnorePath = folder / L".gitignore";
    if (!std::filesystem::exists(gitIgnorePath)) {
        std::wofstream output(gitIgnorePath.c_str(), std::ios::trunc);
        if (!output.is_open()) {
            MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_INIT_GITIGNORE_FAILED).c_str(),
                        LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONERROR);
            return;
        }

        const auto& lines = projectStore_.GetGitIgnoreTemplateLines();
        for (size_t i = 0; i < lines.size(); ++i) {
            output << lines[i];
            if (i + 1 < lines.size()) {
                output << L"\n";
            }
        }
        output.close();
        AppendLog(LoadStringResource(IDS_MSG_INIT_GITIGNORE_CREATED));
    }

    const GitCommandResult result = GitRunner::RunGitCommand(repoPath, {L"init"});
    AppendCommandResult(result);
    if (!result.success) {
        return;
    }

    if (!projectStore_.Contains(repoPath)) {
        projectStore_.AddProject(repoPath);
        projectStore_.Save();
        LoadProjectsIntoList();
    }
    SelectProjectByPath(repoPath);
    RefreshCurrentRepository();
    MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_INIT_SUCCESS).c_str(),
                LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
}

void MainWindow::RunClone() {
    if (commandRunning_) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_COMMAND_RUNNING).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    auto* state = new CloneWindowState();
    state->parent = hwnd_;
    state->uiFont = uiFont_;
    wchar_t cwd[MAX_PATH] = {};
    GetCurrentDirectoryW(MAX_PATH, cwd);
    state->targetDirectory = cwd;

    RECT parentRect{};
    GetWindowRect(hwnd_, &parentRect);
    const int width = 680;
    const int height = 210;
    const int x = parentRect.left + ((parentRect.right - parentRect.left) - width) / 2;
    const int y = parentRect.top + ((parentRect.bottom - parentRect.top) - height) / 2;

    EnableWindow(hwnd_, FALSE);
    HWND dialog = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kCloneWindowClass,
        L"clone",
        WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE,
        x, y, width, height,
        nullptr, nullptr, instance_, state);
    if (dialog == nullptr) {
        EnableWindow(hwnd_, TRUE);
        delete state;
        return;
    }

    MSG msg{};
    while (IsWindow(dialog) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    const bool accepted = state->accepted;
    const std::wstring repoUrl = NormalizeCloneRepositoryInput(state->repoUrl);
    const std::wstring targetDirectory = Trim(state->targetDirectory);
    delete state;

    if (!accepted) {
        return;
    }
    if (repoUrl.empty() || targetDirectory.empty()) {
        MessageBoxW(hwnd_, L"Repository URL and save location cannot be empty.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
        return;
    }

    commandRunning_ = true;
    cloneProgressEnabled_ = true;
    stopRequested_ = false;
    currentCancelEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (currentCancelEvent_ == nullptr) {
        commandRunning_ = false;
        MessageBoxW(hwnd_, L"Failed to create cancel event.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONERROR);
        return;
    }

    SetCommandUiState(true, L"Running...");
    AppendLog(L"Running git command in background...");
    currentCommandOutputColor_ = kLogDefaultText;
    AppendLog(L"$ " + BuildGitCommandText({L"clone", L"--progress", repoUrl}));

    const std::wstring repoName = DeriveRepositoryNameFromUrl(repoUrl);
    auto* commandState = new AsyncGitCommandState();
    commandState->hwnd = hwnd_;
    commandState->repoPath = targetDirectory;
    commandState->args = {L"clone", L"--progress", repoUrl};
    commandState->refreshCommitsAfter = false;
    commandState->cleanupFilePath.clear();
    commandState->cancelEvent = currentCancelEvent_;
    if (!repoName.empty()) {
        commandState->postSuccessProjectPath = (std::filesystem::path(targetDirectory) / repoName).wstring();
    }

    const HANDLE thread = CreateThread(nullptr, 0, MainWindow::AsyncGitCommandThread, commandState, 0, nullptr);
    if (thread == nullptr) {
        delete commandState;
        commandRunning_ = false;
        CloseHandle(currentCancelEvent_);
        currentCancelEvent_ = nullptr;
        SetCommandUiState(false, L"Ready");
        MessageBoxW(hwnd_, L"Failed to start background git task.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONERROR);
        return;
    }
    currentCommandThread_ = thread;
}

void MainWindow::RunCommit() {
    bool accepted = false;
    const std::wstring path = GetSelectedProjectPath();
    std::vector<std::wstring> selectedAddPaths;
    std::vector<std::wstring> selectedCommitPaths;
    const std::wstring message = Trim(PromptForCommitMessage(
        path, &selectedAddPaths, &selectedCommitPaths, &accepted));
    if (!accepted) {
        return;
    }
    if (message.empty()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_COMMIT_EMPTY).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
        return;
    }
    if (selectedAddPaths.empty()) {
        MessageBoxW(hwnd_, L"Select at least one file to commit.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
        return;
    }
    if (selectedCommitPaths.empty()) {
        MessageBoxW(hwnd_, L"The selected files do not leave any committable path after staging.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
        return;
    }

    wchar_t tempPath[MAX_PATH] = {};
    wchar_t tempFile[MAX_PATH] = {};
    wchar_t addSpecFile[MAX_PATH] = {};
    wchar_t commitSpecFile[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tempPath);
    if (GetTempFileNameW(tempPath, L"gcm", 0, tempFile) == 0 ||
        GetTempFileNameW(tempPath, L"gps", 0, addSpecFile) == 0 ||
        GetTempFileNameW(tempPath, L"gps", 0, commitSpecFile) == 0) {
        DeleteCleanupFiles(tempFile, {addSpecFile, commitSpecFile});
        MessageBoxW(hwnd_, L"Failed to create temporary files for commit.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONERROR);
        return;
    }

    const std::string utf8 = WideToUtf8(message);
    {
        std::ofstream output(tempFile, std::ios::binary | std::ios::trunc);
        output.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    }

    // 用 NUL 分隔的 UTF-8 路径列表代替命令行参数，避免 Windows 命令行长度上限。
    auto writePathspecFile = [](const wchar_t* file, const std::vector<std::wstring>& paths) -> bool {
        std::ofstream output(file, std::ios::binary | std::ios::trunc);
        if (!output.is_open()) {
            return false;
        }
        for (const std::wstring& path : paths) {
            if (path.empty()) {
                continue;
            }
            const std::string utf8Path = WideToUtf8(path);
            output.write(utf8Path.data(), static_cast<std::streamsize>(utf8Path.size()));
            output.put('\0');
        }
        return output.good();
    };
    if (!writePathspecFile(addSpecFile, selectedAddPaths) ||
        !writePathspecFile(commitSpecFile, selectedCommitPaths)) {
        DeleteCleanupFiles(tempFile, {addSpecFile, commitSpecFile});
        MessageBoxW(hwnd_, L"Failed to write temporary path list for commit.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONERROR);
        return;
    }

    const std::wstring addPathspecArg = L"--pathspec-from-file=" + std::wstring(addSpecFile);
    const std::wstring commitPathspecArg = L"--pathspec-from-file=" + std::wstring(commitSpecFile);
    std::vector<std::wstring> addCommand = {L"add", L"-A", addPathspecArg, L"--pathspec-file-nul"};
    std::vector<std::wstring> commitCommand = {
        L"commit", L"-F", tempFile, commitPathspecArg, L"--pathspec-file-nul"};
    RunSimpleCommand(commitCommand, true, tempFile, {addCommand}, {addSpecFile, commitSpecFile});
}

bool MainWindow::ShowRevertConflictWindow(const std::wstring& repoPath, const std::wstring& commitHash) {
    auto* state = new RevertConflictWindowState();
    state->parent = hwnd_;
    state->repoPath = repoPath;
    state->commitHash = commitHash;
    state->files = GitRunner::GetUnmergedFiles(repoPath);
    state->uiFont = uiFont_;
    state->codeFont = logFont_;

    if (state->files.empty()) {
        delete state;
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_REVERT_NO_CONFLICTS).c_str(),
                    LoadStringResource(IDS_MSG_REVERT_TITLE).c_str(), MB_ICONINFORMATION);
        return false;
    }

    RECT parentRect{};
    GetWindowRect(hwnd_, &parentRect);
    const int width = std::max(1180, static_cast<int>((parentRect.right - parentRect.left) * 9 / 10));
    const int height = std::max(720, static_cast<int>((parentRect.bottom - parentRect.top) * 9 / 10));
    const int x = parentRect.left + ((parentRect.right - parentRect.left) - width) / 2;
    const int y = parentRect.top + ((parentRect.bottom - parentRect.top) - height) / 2;

    EnableWindow(hwnd_, FALSE);
    HWND dialog = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kRevertConflictWindowClass,
        L"git revert conflicts",
        WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE | WS_THICKFRAME,
        x, y, width, height,
        nullptr, nullptr, instance_, state);
    if (dialog == nullptr) {
        EnableWindow(hwnd_, TRUE);
        delete state;
        return false;
    }

    MSG msg{};
    while (IsWindow(dialog) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    const bool accepted = state->accepted;
    const bool aborted = state->aborted;
    delete state;

    if (aborted) {
        const int result = MessageBoxW(
            hwnd_,
            LoadStringResource(IDS_MSG_REVERT_ABORT_CONFIRM).c_str(),
            LoadStringResource(IDS_MSG_REVERT_TITLE).c_str(),
            MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2);
        if (result == IDYES) {
            AppendCommandResult(GitRunner::RunGitCommand(repoPath, {L"revert", L"--abort"}));
            RefreshCommitList();
        }
        return false;
    }

    return accepted;
}

void MainWindow::RunRevertSelectedCommit(const std::wstring& hash) {
    const std::wstring path = GetSelectedProjectPath();
    if (path.empty() || hash.empty()) {
        return;
    }
    if (commandRunning_) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_COMMAND_RUNNING).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    const GitCommandResult statusResult = GitRunner::RunGitCommand(path, {L"status", L"--porcelain"});
    if (!statusResult.success) {
        AppendCommandResult(statusResult);
        return;
    }
    if (!Trim(statusResult.output).empty()) {
        MessageBoxW(hwnd_, L"Commit or stash working tree changes before running git revert.",
                    LoadStringResource(IDS_MSG_REVERT_TITLE).c_str(), MB_ICONWARNING);
        return;
    }

    AppendLog(L"$ " + BuildGitCommandText({L"revert", L"--no-commit", hash}));
    GitCommandResult revertResult = GitRunner::RunGitCommand(path, {L"revert", L"--no-commit", hash});
    AppendCommandResult(revertResult);
    if (!revertResult.success) {
        const auto conflicts = GitRunner::GetUnmergedFiles(path);
        if (conflicts.empty()) {
            MessageBoxW(hwnd_, revertResult.output.c_str(),
                        LoadStringResource(IDS_MSG_REVERT_TITLE).c_str(), MB_ICONERROR);
            return;
        }

        if (!ShowRevertConflictWindow(path, hash)) {
            return;
        }

        AppendLog(L"$ " + BuildGitCommandText({L"-c", L"core.editor=true", L"revert", L"--continue"}));
        GitCommandResult continueResult = GitRunner::RunGitCommand(
            path, {L"-c", L"core.editor=true", L"revert", L"--continue"});
        AppendCommandResult(continueResult);
        if (!continueResult.success) {
            MessageBoxW(hwnd_, continueResult.output.c_str(),
                        LoadStringResource(IDS_MSG_REVERT_TITLE).c_str(), MB_ICONERROR);
            return;
        }
        RefreshCommitList();
        RefreshCurrentRepository();
        return;
    }

    bool accepted = false;
    const std::wstring defaultMessage = GitRunner::GetRevertCommitMessage(path, hash);
    const std::wstring message = PromptForRevertMessage(
        LoadStringResource(IDS_MSG_REVERT_TITLE),
        LoadStringResource(IDS_MSG_REVERT_PROMPT),
        defaultMessage,
        &accepted);
    if (!accepted) {
        AppendCommandResult(GitRunner::RunGitCommand(path, {L"reset", L"--hard", L"HEAD"}));
        RefreshCurrentRepository();
        return;
    }
    if (Trim(message).empty()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_COMMIT_EMPTY).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
        AppendCommandResult(GitRunner::RunGitCommand(path, {L"reset", L"--hard", L"HEAD"}));
        RefreshCurrentRepository();
        return;
    }

    wchar_t tempPath[MAX_PATH] = {};
    wchar_t tempFile[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tempPath);
    GetTempFileNameW(tempPath, L"gcm", 0, tempFile);
    if (!WriteUtf8TextFile(tempFile, message)) {
        MessageBoxW(hwnd_, L"Failed to write revert commit message.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONERROR);
        AppendCommandResult(GitRunner::RunGitCommand(path, {L"reset", L"--hard", L"HEAD"}));
        return;
    }

    RunSimpleCommand({L"commit", L"-F", tempFile}, true, tempFile);
}

void MainWindow::RunReapplySelectedCommit(const std::wstring& hash) {
    const std::wstring path = GetSelectedProjectPath();
    if (path.empty() || hash.empty()) {
        return;
    }
    if (commandRunning_) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_COMMAND_RUNNING).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    const GitCommandResult statusResult = GitRunner::RunGitCommand(path, {L"status", L"--porcelain"});
    if (!statusResult.success) {
        AppendCommandResult(statusResult);
        return;
    }
    if (!Trim(statusResult.output).empty()) {
        MessageBoxW(hwnd_, L"Commit or stash working tree changes before running Reapply.",
                    LoadStringResource(IDS_MSG_REVERT_TITLE).c_str(), MB_ICONWARNING);
        return;
    }

    RunRevertSelectedCommit(hash);
}

void MainWindow::RunSquashLocalCommits() {
    const std::wstring path = GetSelectedProjectPath();
    if (path.empty()) {
        return;
    }

    auto commits = GitRunner::GetUnpushedCommits(path, 100);
    if (commits.size() < 2) {
        MessageBoxW(hwnd_, L"At least two local unpushed commits are required to squash.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    auto* state = new SquashComposeWindowState();
    state->parent = hwnd_;
    state->title = L"Squash Local Commits";
    state->repoPath = path;
    state->commits = std::move(commits);
    state->uiFont = uiFont_;

    RECT parentRect{};
    GetWindowRect(hwnd_, &parentRect);
    const int width = std::max(980, static_cast<int>((parentRect.right - parentRect.left) * 8 / 10));
    const int height = std::max(620, static_cast<int>((parentRect.bottom - parentRect.top) * 8 / 10));
    const int x = parentRect.left + ((parentRect.right - parentRect.left) - width) / 2;
    const int y = parentRect.top + ((parentRect.bottom - parentRect.top) - height) / 2;

    EnableWindow(hwnd_, FALSE);
    HWND dialog = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kSquashComposeWindowClass,
        state->title.c_str(),
        WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE | WS_THICKFRAME,
        x, y, width, height,
        nullptr, nullptr, instance_, state);
    if (dialog == nullptr) {
        EnableWindow(hwnd_, TRUE);
        delete state;
        return;
    }

    MSG msg{};
    while (IsWindow(dialog) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    const bool accepted = state->accepted;
    const int selectedCount = state->selectedCount;
    const std::wstring message = Trim(state->message);
    delete state;

    if (!accepted) {
        return;
    }
    if (selectedCount < 2) {
        MessageBoxW(hwnd_, L"Select at least two latest commits to squash.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
        return;
    }
    if (message.empty()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_COMMIT_EMPTY).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
        return;
    }

    wchar_t tempPath[MAX_PATH] = {};
    wchar_t tempFile[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tempPath);
    GetTempFileNameW(tempPath, L"gcm", 0, tempFile);
    const std::string utf8 = WideToUtf8(message);
    {
        std::ofstream output(tempFile, std::ios::binary | std::ios::trunc);
        output.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    }

    const std::wstring resetTarget = L"HEAD~" + std::to_wstring(selectedCount);
    RunSimpleCommand(
        {L"commit", L"-F", tempFile},
        true,
        tempFile,
        {{L"reset", L"--soft", resetTarget}});
}

void MainWindow::RunDeleteBranch() {
    const std::wstring path = GetSelectedProjectPath();
    cachedBranches_ = GitRunner::GetLocalBranches(path);
    const std::wstring currentBranch = GitRunner::GetCurrentBranch(path);
    std::vector<std::wstring> branches;
    for (const auto& branch : cachedBranches_) {
        if (branch != currentBranch) {
            branches.push_back(branch);
        }
    }

    if (branches.empty()) {
        MessageBoxW(hwnd_, L"No deletable local branches are available.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    auto* state = new DeleteBranchWindowState();
    state->parent = hwnd_;
    state->branches = std::move(branches);
    state->uiFont = uiFont_;

    RECT parentRect{};
    GetWindowRect(hwnd_, &parentRect);
    const int width = 520;
    const int height = 380;
    const int x = parentRect.left + ((parentRect.right - parentRect.left) - width) / 2;
    const int y = parentRect.top + ((parentRect.bottom - parentRect.top) - height) / 2;

    EnableWindow(hwnd_, FALSE);
    HWND dialog = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kDeleteBranchWindowClass,
        L"Delete Branch",
        WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE,
        x, y, width, height,
        nullptr, nullptr, instance_, state);
    if (dialog == nullptr) {
        EnableWindow(hwnd_, TRUE);
        delete state;
        return;
    }

    MSG msg{};
    while (IsWindow(dialog) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    const bool accepted = state->accepted;
    const std::wstring branchName = state->selectedBranch;
    delete state;

    if (!accepted || branchName.empty()) {
        return;
    }

    // 仅当远程跟踪引用存在时才推送删除，避免本地未推送过的分支因远程删除失败而卡住
    std::vector<std::vector<std::wstring>> deletePreCommands;
    const std::wstring remoteRef = L"origin/" + branchName;
    const GitCommandResult remoteCheck =
        GitRunner::RunGitCommand(path, {L"branch", L"-r", L"--list", remoteRef});
    if (remoteCheck.success && !remoteCheck.output.empty()) {
        deletePreCommands.push_back({L"push", L"origin", L"--delete", L"refs/heads/" + branchName});
    }
    deletePreCommands.push_back({L"branch", L"-D", branchName});

    RunSimpleCommand({L"fetch", L"--prune", L"origin"}, true, L"", deletePreCommands);
}

void MainWindow::RunPushLocalBranch() {
    const std::wstring path = GetSelectedProjectPath();
    if (path.empty()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_SELECT_REPO).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    std::vector<std::wstring> branches = GitRunner::GetUnpushedBranches(path);
    if (branches.empty()) {
        MessageBoxW(hwnd_, L"No local branches need to be pushed to origin.",
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    auto* state = new DeleteBranchWindowState();
    state->parent = hwnd_;
    state->branches = std::move(branches);
    state->hintText = L"Select a local branch to push to origin";
    state->actionButtonText = L"Push";
    state->uiFont = uiFont_;

    RECT parentRect{};
    GetWindowRect(hwnd_, &parentRect);
    const int width = 520;
    const int height = 380;
    const int x = parentRect.left + ((parentRect.right - parentRect.left) - width) / 2;
    const int y = parentRect.top + ((parentRect.bottom - parentRect.top) - height) / 2;

    EnableWindow(hwnd_, FALSE);
    HWND dialog = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kDeleteBranchWindowClass,
        L"Push Local Branch",
        WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE,
        x, y, width, height,
        nullptr, nullptr, instance_, state);
    if (dialog == nullptr) {
        EnableWindow(hwnd_, TRUE);
        delete state;
        return;
    }

    MSG msg{};
    while (IsWindow(dialog) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    const bool accepted = state->accepted;
    const std::wstring branchName = state->selectedBranch;
    delete state;

    if (!accepted || branchName.empty()) {
        return;
    }

    RunSimpleCommand({L"push", L"-u", L"origin", L"refs/heads/" + branchName}, true);
}

void MainWindow::ShowBranchMenu() {
    const std::wstring path = GetSelectedProjectPath();
    if (path.empty()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_SELECT_REPO).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    cachedBranches_ = GitRunner::GetLocalBranches(path);
    if (cachedBranches_.empty()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_NO_BRANCHES).c_str(),
                    LoadStringResource(IDS_MSG_BRANCH_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    const std::wstring currentBranch = GitRunner::GetCurrentBranch(path);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, IDM_BRANCH_CREATE, L"+ Create Branch");
    AppendMenuW(menu, MF_STRING, IDM_BRANCH_PUSH_LOCAL, L"Push Local Branch");
    AppendMenuW(menu, MF_STRING, IDM_BRANCH_RENAME, L"Rename Current Branch");
    AppendMenuW(menu, MF_STRING, IDM_BRANCH_SQUASH, L"Squash Local Commits");
    AppendMenuW(menu, MF_STRING, IDM_BRANCH_DELETE, L"Delete Branch");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    for (size_t i = 0; i < cachedBranches_.size(); ++i) {
        UINT flags = MF_STRING;
        if (cachedBranches_[i] == currentBranch) {
            flags |= MF_CHECKED;
        }
        AppendMenuW(menu, flags, IDM_BRANCH_BASE + static_cast<UINT>(i), cachedBranches_[i].c_str());
    }

    POINT point{};
    GetCursorPos(&point);
    TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN, point.x, point.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
}

void MainWindow::ShowBranchSwitchMenu() {
    const std::wstring path = GetSelectedProjectPath();
    if (path.empty()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_SELECT_REPO).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    cachedBranches_ = GitRunner::GetLocalBranches(path);
    if (cachedBranches_.empty()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_NO_BRANCHES).c_str(),
                    LoadStringResource(IDS_MSG_BRANCH_TITLE).c_str(), MB_ICONINFORMATION);
        return;
    }

    const std::wstring currentBranch = GitRunner::GetCurrentBranch(path);
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }
    for (size_t i = 0; i < cachedBranches_.size(); ++i) {
        UINT flags = MF_STRING;
        if (cachedBranches_[i] == currentBranch) {
            flags |= MF_CHECKED;
        }
        AppendMenuW(menu, flags, IDM_BRANCH_BASE + static_cast<UINT>(i), cachedBranches_[i].c_str());
    }

    POINT point{};
    GetCursorPos(&point);
    TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN, point.x, point.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
}

void MainWindow::HandleBranchMenuCommand(UINT commandId) {
    if (commandId == IDM_BRANCH_CREATE) {
        bool accepted = false;
        const std::wstring branchName = Trim(PromptForText(
            IDS_MSG_BRANCH_TITLE, IDS_MSG_BRANCH_PROMPT, L"", false, &accepted));
        if (!accepted) {
            return;
        }
        if (branchName.empty()) {
            MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_BRANCH_EMPTY).c_str(),
                        LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
            return;
        }
        RunSimpleCommand({L"checkout", L"-b", branchName}, true);
        return;
    }

    if (commandId == IDM_BRANCH_PUSH_LOCAL) {
        RunPushLocalBranch();
        return;
    }

    if (commandId == IDM_BRANCH_RENAME) {
        const std::wstring currentBranch = GitRunner::GetCurrentBranch(GetSelectedProjectPath());
        bool accepted = false;
        const std::wstring branchName = Trim(PromptForText(
            IDS_MSG_BRANCH_TITLE, IDS_MSG_BRANCH_PROMPT, currentBranch, false, &accepted));
        if (!accepted) {
            return;
        }
        if (branchName.empty()) {
            MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_BRANCH_EMPTY).c_str(),
                        LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
            return;
        }
        // 重命名成功后推送到 origin，用 -u 重新建立 upstream 跟踪（旧名跟踪已失效）
        RunSimpleCommand({L"push", L"-u", L"origin", L"refs/heads/" + branchName}, true, L"",
                         {{L"branch", L"-m", branchName}});
        return;
    }

    if (commandId == IDM_BRANCH_SWITCH) {
        ShowBranchSwitchMenu();
        return;
    }

    if (commandId == IDM_BRANCH_SQUASH) {
        RunSquashLocalCommits();
        return;
    }

    if (commandId == IDM_BRANCH_DELETE) {
        RunDeleteBranch();
        return;
    }

    const size_t index = commandId - IDM_BRANCH_BASE;
    if (index < cachedBranches_.size()) {
        RunSimpleCommand({L"checkout", cachedBranches_[index]}, true);
    }
}

void MainWindow::ShowRemoteMenu() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, IDM_REMOTE_SHOW, L"Show Remotes");
    AppendMenuW(menu, MF_STRING, IDM_REMOTE_SET_ORIGIN, L"Set Origin");
    POINT point{};
    GetCursorPos(&point);
    TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN, point.x, point.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);
}

void MainWindow::HandleRemoteMenuCommand(UINT) {
    const std::wstring path = GetSelectedProjectPath();
    std::wstring initialValue;
    const GitCommandResult getResult = GitRunner::RunGitCommand(path, {L"remote", L"get-url", L"origin"});
    if (getResult.success) {
        initialValue = Trim(getResult.output);
    }

    bool accepted = false;
    const std::wstring remoteUrl = Trim(PromptForText(
        IDS_MSG_REMOTE_TITLE, IDS_MSG_REMOTE_PROMPT, initialValue, false, &accepted));
    if (!accepted) {
        return;
    }
    if (remoteUrl.empty()) {
        MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_REMOTE_EMPTY).c_str(),
                    LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
        return;
    }

    if (getResult.success) {
        AppendCommandResult(GitRunner::RunGitCommand(path, {L"remote", L"set-url", L"origin", remoteUrl}));
    } else {
        AppendCommandResult(GitRunner::RunGitCommand(path, {L"remote", L"add", L"origin", remoteUrl}));
    }
    MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_REMOTE_UPDATED).c_str(),
                LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
}

bool MainWindow::CanEditSelectedCommitMessage() const {
    const std::wstring path = GetSelectedProjectPath();
    const std::wstring selectedHash = GetSelectedCommitHash();
    if (path.empty() || selectedHash.empty()) {
        return false;
    }

    const GitCommandResult headResult = GitRunner::RunGitCommand(path, {L"rev-parse", L"HEAD"});
    if (!headResult.success) {
        return false;
    }

    const std::wstring headHash = Trim(headResult.output);
    if (headHash.empty() || selectedHash != headHash.substr(0, std::min(selectedHash.size(), headHash.size()))) {
        return false;
    }

    const GitCommandResult upstreamResult = GitRunner::RunGitCommand(path, {L"rev-parse", L"--abbrev-ref", L"@{upstream}"});
    if (!upstreamResult.success) {
        return true;
    }

    const GitCommandResult aheadResult = GitRunner::RunGitCommand(path, {L"rev-list", L"--count", L"@{upstream}..HEAD"});
    if (!aheadResult.success) {
        return false;
    }

    return _wtoi(Trim(aheadResult.output).c_str()) > 0;
}

void MainWindow::HandleCommitMenuCommand(UINT commandId) {
    const std::wstring hash = GetSelectedCommitHash();
    if (hash.empty()) {
        return;
    }

    if (commandId == IDM_COMMIT_COPY_HASH) {
        if (OpenClipboard(hwnd_)) {
            EmptyClipboard();
            const size_t bytes = (hash.size() + 1) * sizeof(wchar_t);
            HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (memory != nullptr) {
                void* locked = GlobalLock(memory);
                if (locked != nullptr) {
                    memcpy(locked, hash.c_str(), bytes);
                    GlobalUnlock(memory);
                    SetClipboardData(CF_UNICODETEXT, memory);
                    memory = nullptr;
                }
            }
            if (memory != nullptr) {
                GlobalFree(memory);
            }
            CloseClipboard();
        }
        return;
    }

    if (commandId == IDM_COMMIT_REVERT) {
        RunRevertSelectedCommit(hash);
        return;
    }

    if (commandId == IDM_COMMIT_REAPPLY) {
        RunReapplySelectedCommit(hash);
        return;
    }

    if (commandId == IDM_COMMIT_EDIT_MESSAGE) {
        if (!CanEditSelectedCommitMessage()) {
            MessageBoxW(hwnd_, L"Only the latest local unpushed commit can be edited.",
                        LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONINFORMATION);
            return;
        }

        const std::wstring path = GetSelectedProjectPath();
        const GitCommandResult currentMessageResult = GitRunner::RunGitCommand(path, {L"log", L"-1", L"--format=%B", L"HEAD"});
        const std::wstring currentMessage = currentMessageResult.success ? Trim(currentMessageResult.output) : L"";
        bool accepted = false;
        const std::wstring newMessage = PromptForText(
            IDS_MSG_COMMIT_TITLE, IDS_MSG_COMMIT_PROMPT, currentMessage, true, &accepted);
        if (!accepted) {
            return;
        }
        if (Trim(newMessage).empty()) {
            MessageBoxW(hwnd_, LoadStringResource(IDS_MSG_COMMIT_EMPTY).c_str(),
                        LoadStringResource(IDS_APP_TITLE).c_str(), MB_ICONWARNING);
            return;
        }

        wchar_t tempPath[MAX_PATH] = {};
        wchar_t tempFile[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tempPath);
        GetTempFileNameW(tempPath, L"gcm", 0, tempFile);

        const std::string utf8 = WideToUtf8(newMessage);
        {
            std::ofstream output(tempFile, std::ios::binary | std::ios::trunc);
            output.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
        }

        RunSimpleCommand({L"commit", L"--amend", L"-F", tempFile}, true, tempFile);
        return;
    }

    if (commandId == IDM_COMMIT_RESET_HARD) {
        const int result = MessageBoxW(
            hwnd_,
            L"Dangerous operation.\nThis will discard current branch modifications.\n\nContinue with git reset --hard?",
            L"Warning",
            MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2);
        if (result != IDYES) {
            return;
        }
        RunSimpleCommand({L"reset", L"--hard", hash}, true);
        return;
    }

    if (commandId == IDM_COMMIT_RESET_SOFT) {
        RunSimpleCommand({L"reset", L"--soft", hash}, true);
    }
}

void MainWindow::SetButtonText(int controlId, int stringId) {
    SetWindowTextW(GetDlgItem(hwnd_, controlId), LoadStringResource(stringId).c_str());
}

void MainWindow::SetWindowTextFromString(int stringId) {
    SetWindowTextW(hwnd_, LoadStringResource(stringId).c_str());
}

void MainWindow::UpdateWindowTitle() {
    SetWindowTextW(hwnd_, LoadStringResource(IDS_APP_TITLE).c_str());
}

std::wstring MainWindow::PromptForCommitMessage(
    const std::wstring& repoPath,
    std::vector<std::wstring>* selectedAddPaths,
    std::vector<std::wstring>* selectedCommitPaths,
    bool* accepted) {
    auto* state = new CommitComposeWindowState();
    state->parent = hwnd_;
    state->title = LoadStringResource(IDS_MSG_COMMIT_TITLE);
    state->repoPath = repoPath;
    state->diffs = GitRunner::GetWorkingTreeDiffs(repoPath);
    state->uiFont = uiFont_;
    state->codeFont = logFont_;

    RECT parentRect{};
    GetWindowRect(hwnd_, &parentRect);
    const int width = std::max(960, static_cast<int>((parentRect.right - parentRect.left) * 8 / 10));
    const int height = std::max(620, static_cast<int>((parentRect.bottom - parentRect.top) * 8 / 10));
    const int x = parentRect.left + ((parentRect.right - parentRect.left) - width) / 2;
    const int y = parentRect.top + ((parentRect.bottom - parentRect.top) - height) / 2;

    EnableWindow(hwnd_, FALSE);
    HWND dialog = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kCommitComposeWindowClass,
        state->title.c_str(),
        WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE | WS_THICKFRAME,
        x, y, width, height,
        nullptr, nullptr, instance_, state);
    if (dialog == nullptr) {
        EnableWindow(hwnd_, TRUE);
        delete state;
        if (accepted != nullptr) {
            *accepted = false;
        }
        return L"";
    }

    MSG msg{};
    while (IsWindow(dialog) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    const bool wasAccepted = state->accepted;
    const std::wstring text = state->message;
    const std::vector<std::wstring> addPaths = state->selectedPaths;
    const std::vector<std::wstring> commitPaths = state->selectedCommitPaths;
    if (accepted != nullptr) {
        *accepted = wasAccepted;
    }
    if (selectedAddPaths != nullptr) {
        *selectedAddPaths = wasAccepted ? addPaths : std::vector<std::wstring>{};
    }
    if (selectedCommitPaths != nullptr) {
        *selectedCommitPaths = wasAccepted ? commitPaths : std::vector<std::wstring>{};
    }
    delete state;
    return wasAccepted ? text : L"";
}

std::wstring MainWindow::PromptForRevertMessage(
    const std::wstring& title,
    const std::wstring& prompt,
    const std::wstring& initialValue,
    bool* accepted) {
    auto* state = new RevertMessageWindowState();
    state->parent = hwnd_;
    state->title = title;
    state->prompt = prompt;
    state->message = initialValue;
    state->uiFont = uiFont_;
    state->codeFont = logFont_;

    RECT parentRect{};
    GetWindowRect(hwnd_, &parentRect);
    const int width = std::max(760, static_cast<int>((parentRect.right - parentRect.left) * 6 / 10));
    const int height = std::max(420, static_cast<int>((parentRect.bottom - parentRect.top) * 5 / 10));
    const int x = parentRect.left + ((parentRect.right - parentRect.left) - width) / 2;
    const int y = parentRect.top + ((parentRect.bottom - parentRect.top) - height) / 2;

    EnableWindow(hwnd_, FALSE);
    HWND dialog = CreateWindowExW(
        WS_EX_DLGMODALFRAME,
        kRevertMessageWindowClass,
        state->title.c_str(),
        WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_VISIBLE | WS_THICKFRAME,
        x, y, width, height,
        nullptr, nullptr, instance_, state);
    if (dialog == nullptr) {
        EnableWindow(hwnd_, TRUE);
        delete state;
        if (accepted != nullptr) {
            *accepted = false;
        }
        return L"";
    }

    MSG msg{};
    while (IsWindow(dialog) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    const bool wasAccepted = state->accepted;
    const std::wstring text = state->message;
    if (accepted != nullptr) {
        *accepted = wasAccepted;
    }
    delete state;
    return wasAccepted ? text : L"";
}

std::wstring MainWindow::PromptForText(
    int titleId,
    int promptId,
    const std::wstring& initialValue,
    bool multiline,
    bool* accepted) {
    PromptDialogState state;
    state.title = LoadStringResource(titleId);
    state.prompt = LoadStringResource(promptId);
    state.text = initialValue;
    state.multiline = multiline;

    std::vector<BYTE> dialogTemplate = BuildPromptDialogTemplate(multiline);
    DialogBoxIndirectParamW(instance_, reinterpret_cast<DLGTEMPLATE*>(dialogTemplate.data()),
                            hwnd_, PromptDialogProc, reinterpret_cast<LPARAM>(&state));
    if (accepted != nullptr) {
        *accepted = state.accepted;
    }
    return state.accepted ? state.text : L"";
}

std::wstring MainWindow::LoadStringResource(int resourceId) const {
    wchar_t buffer[512] = {};
    LoadStringW(instance_, resourceId, buffer, 512);
    return buffer;
}

std::wstring MainWindow::GetExecutableDirectory() const {
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring fullPath = path;
    const size_t pos = fullPath.find_last_of(L"\\/");
    return pos == std::wstring::npos ? L"." : fullPath.substr(0, pos);
}

RECT MainWindow::CalculateCenteredWindowRect(int width, int height) const {
    const int x = std::max(0, (GetSystemMetrics(SM_CXSCREEN) - width) / 2);
    const int y = std::max(0, (GetSystemMetrics(SM_CYSCREEN) - height) / 2);
    return RECT{x, y, x + width, y + height};
}

void MainWindow::PrepareInitialShow() {
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    if ((exStyle & WS_EX_LAYERED) == 0) {
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, exStyle | WS_EX_LAYERED);
    }
    SetLayeredWindowAttributes(hwnd_, 0, 0, LWA_ALPHA);
    initialShowPrepared_ = true;
}

void MainWindow::FinalizeInitialShow() {
    if (!initialShowPrepared_) {
        return;
    }
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN | RDW_UPDATENOW);
    UpdateWindow(hwnd_);
    SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
    initialShowPrepared_ = false;
}

void MainWindow::PersistWindowSize() {
    RECT rect{};
    if (GetWindowRect(hwnd_, &rect)) {
        projectStore_.SetWindowSize(rect.right - rect.left, rect.bottom - rect.top);
    }
}
