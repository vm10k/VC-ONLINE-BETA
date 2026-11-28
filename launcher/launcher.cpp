#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <gdiplus.h>
#include <string>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

using namespace Gdiplus;

static HINSTANCE g_hInst = NULL;
static HWND g_hWnd = NULL;
static HWND g_hNick = NULL;
static HWND g_hHost = NULL;
static HWND g_hBtnHost = NULL;
static HWND g_hBtnJoin = NULL;

static ULONG_PTR g_gdiplusToken;
static std::wstring g_gameDir;
static bool g_hasVc = false;

// Theme Colors from index.html
static const Color cBg(255, 0, 0, 0);                 // #000000
static const Color cCamo(255, 110, 110, 126);         // #6e6e7e
static const Color cPink(255, 255, 141, 246);         // #ff8df6
static const Color cGreen(255, 31, 142, 80);          // #1f8e50
static const Color cYellow(255, 255, 219, 0);         // #ffdb00
static const Color cWhite(255, 255, 255, 255);
static const Color cDark(255, 20, 20, 25);

static std::wstring IniPath() {
    return g_gameDir + L"vccoop-joueur.ini";
}

static void SaveSettings() {
    wchar_t nick[64] = {0}, host[128] = {0};
    GetWindowTextW(g_hNick, nick, 64);
    GetWindowTextW(g_hHost, host, 128);
    WritePrivateProfileStringW(L"VCCoop", L"Pseudo", nick, IniPath().c_str());
    WritePrivateProfileStringW(L"VCCoop", L"Adresse", host, IniPath().c_str());
}

static void LaunchGame(const std::wstring &extraArgs) {
    SaveSettings();
    if (!g_hasVc) {
        MessageBoxW(g_hWnd, L"gta-vc.exe (v1.0) not found in this folder!\nPlease place this launcher in your GTA Vice City directory.", L"Error", MB_ICONERROR);
        return;
    }

    std::wstring cmd = L"\"" + g_gameDir + L"gta-vc.exe\" " + extraArgs;
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = { 0 };

    if (CreateProcessW(NULL, (LPWSTR)cmd.c_str(), NULL, NULL, FALSE, 0, NULL, g_gameDir.c_str(), &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        PostQuitMessage(0);
    } else {
        MessageBoxW(g_hWnd, L"Failed to launch gta-vc.exe!", L"Error", MB_ICONERROR);
    }
}

LRESULT CALLBACK WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        // Load existing settings
        wchar_t nick[64] = L"Tommy", host[128] = L"127.0.0.1:51213";
        GetPrivateProfileStringW(L"VCCoop", L"Pseudo", L"Tommy", nick, 64, IniPath().c_str());
        GetPrivateProfileStringW(L"VCCoop", L"Adresse", L"127.0.0.1:51213", host, 128, IniPath().c_str());

        // Custom Inputs
        g_hNick = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", nick, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            120, 240, 320, 32, hWnd, (HMENU)101, g_hInst, NULL);

        g_hHost = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", host, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
            120, 320, 320, 32, hWnd, (HMENU)102, g_hInst, NULL);

        g_hBtnHost = CreateWindowW(L"BUTTON", L"HOST GAME", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            120, 390, 150, 48, hWnd, (HMENU)201, g_hInst, NULL);

        g_hBtnJoin = CreateWindowW(L"BUTTON", L"JOIN GAME", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            290, 390, 150, 48, hWnd, (HMENU)202, g_hInst, NULL);

        HFONT hFont = CreateFontW(18, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Arial");
        SendMessageW(g_hNick, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(g_hHost, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(g_hBtnHost, WM_SETFONT, (WPARAM)hFont, TRUE);
        SendMessageW(g_hBtnJoin, WM_SETFONT, (WPARAM)hFont, TRUE);
        break;
    }

    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == 201) {
            // HOST GAME
            LaunchGame(L"-vccoop hote");
        } else if (id == 202) {
            // JOIN GAME
            wchar_t host[128] = { 0 };
            GetWindowTextW(g_hHost, host, 128);
            LaunchGame(std::wstring(L"-vccoop invite ") + host);
        }
        break;
    }

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC hdc = (HDC)wParam;
        SetTextColor(hdc, RGB(255, 255, 255));
        SetBkColor(hdc, RGB(20, 20, 25));
        static HBRUSH hbr = CreateSolidBrush(RGB(20, 20, 25));
        return (LRESULT)hbr;
    }

    case WM_CTLCOLORBTN: {
        HDC hdc = (HDC)wParam;
        SetTextColor(hdc, RGB(255, 141, 246));
        SetBkColor(hdc, RGB(31, 142, 80));
        static HBRUSH hbrBtn = CreateSolidBrush(RGB(255, 141, 246));
        return (LRESULT)hbrBtn;
    }

    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);
        Graphics g(hdc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);

        // Background (#000000)
        SolidBrush bg(cBg);
        g.FillRectangle(&bg, 0, 0, 880, 540);

        // Angled Grey Polygon (#6e6e7e) matching index.html
        PointF poly[4] = {
            PointF(30, 25),
            PointF(850, 45),
            PointF(820, 510),
            PointF(40, 490)
        };
        SolidBrush camo(cCamo);
        g.FillPolygon(&camo, poly, 4);

        Pen border(cPink, 2.0f);
        g.DrawPolygon(&border, poly, 4);

        // Title: Vice City
        FontFamily ffPricedown(L"Arial");
        Font fTitle(&ffPricedown, 38, FontStyleBold, UnitPixel);
        Font fSub(&ffPricedown, 14, FontStyleBold, UnitPixel);
        Font fLabel(&ffPricedown, 13, FontStyleBold, UnitPixel);

        SolidBrush pink(cPink);
        SolidBrush white(cWhite);
        SolidBrush green(cGreen);
        SolidBrush yellow(cYellow);

        g.DrawString(L"Vice City", -1, &fTitle, PointF(115, 60), &white);

        // "Online" Tag
        PointF tagPoly[4] = { PointF(290, 82), PointF(390, 82), PointF(375, 110), PointF(280, 110) };
        g.FillPolygon(&green, tagPoly, 4);
        g.DrawString(L"ONLINE", -1, &fSub, PointF(295, 87), &white);

        // 10-PLAYER CO-OP Banner
        g.DrawString(L"10-PLAYER MULTIPLAYER STORY CO-OP", -1, &fSub, PointF(120, 140), &pink);

        // Labels
        g.DrawString(L"PLAYER NICKNAME", -1, &fLabel, PointF(120, 218), &white);
        g.DrawString(L"SERVER IP : PORT", -1, &fLabel, PointF(120, 298), &white);

        // Status
        if (g_hasVc) {
            g.DrawString(L"gta-vc.exe v1.0 [READY]", -1, &fLabel, PointF(120, 460), &green);
        } else {
            g.DrawString(L"gta-vc.exe NOT FOUND!", -1, &fLabel, PointF(120, 460), &pink);
        }

        // Author Signature: DEVELOPED BY vm10k (from index.html)
        g.DrawString(L"DEVELOPED BY", -1, &fLabel, PointF(640, 450), &white);
        Font fAuthor(&ffPricedown, 24, FontStyleBold, UnitPixel);
        g.DrawString(L"vm10k", -1, &fAuthor, PointF(640, 468), &pink);

        EndPaint(hWnd, &ps);
        break;
    }

    case WM_DESTROY:
        SaveSettings();
        PostQuitMessage(0);
        break;

    default:
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }
    return 0;
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
    g_hInst = hInst;

    // Locate Game Directory
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(NULL, path, MAX_PATH);
    wchar_t *slash = wcsrchr(path, L'\\');
    if (slash) *(slash + 1) = L'\0';
    g_gameDir = path;

    // Check if gta-vc.exe exists
    DWORD attr = GetFileAttributesW((g_gameDir + L"gta-vc.exe").c_str());
    g_hasVc = (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));

    GdiplusStartupInput gdiSI;
    GdiplusStartup(&g_gdiplusToken, &gdiSI, NULL);

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"ViceCityOnlineLauncher";

    RegisterClassExW(&wc);

    g_hWnd = CreateWindowExW(0, wc.lpszClassName, L"Vice City Online",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 880, 540, NULL, NULL, hInst, NULL);

    ShowWindow(g_hWnd, nCmdShow);
    UpdateWindow(g_hWnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(g_gdiplusToken);
    return (int)msg.wParam;
}
