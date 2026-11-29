#include "bridge.h"

#ifndef interface
#define interface struct
#endif
#include <WebView2.h>
#include "WebView2EnvironmentOptions.h"
#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <wrl.h>

#include <string>

using namespace Microsoft::WRL;

namespace {

ICoreWebView2Controller* g_controller = nullptr;
ICoreWebView2* g_webview = nullptr;

std::wstring ExeDirectory() {
    wchar_t path[MAX_PATH * 2] = {0};
    GetModuleFileNameW(nullptr, path, MAX_PATH * 2);
    std::wstring full(path);
    size_t slash = full.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : full.substr(0, slash);
}

void ResizeWebView(HWND hwnd) {
    if (!g_controller) return;
    RECT bounds{};
    GetClientRect(hwnd, &bounds);
    g_controller->put_Bounds(bounds);
}

std::string WideToUtf8(const std::wstring& text) {
    if (text.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), out.data(), len, nullptr, nullptr);
    return out;
}

bool SystemUsesDarkTheme() {
    HKEY key = nullptr;
    DWORD value = 1;
    DWORD size = sizeof(value);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0,
                      KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr, (LPBYTE)&value, &size);
        RegCloseKey(key);
    }
    return value == 0;
}

void ApplyTitleBarTheme(HWND hwnd) {
    BOOL dark = SystemUsesDarkTheme() ? TRUE : FALSE;
    // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE（Win10 2004+），19 为旧版本
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
    DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
}

void InitializeWebView(HWND hwnd) {
    std::wstring frontend = ExeDirectory() + L"\\frontend";
    std::wstring userData = ExeDirectory() + L"\\WebView2Data";

    // 中文语言 + 关闭多余的 Edge 浮层，减少老机器上的白屏概率
    ComPtr<ICoreWebView2EnvironmentOptions> options = Make<CoreWebView2EnvironmentOptions>();
    if (options) {
        options->put_Language(L"zh-CN");
        options->put_AdditionalBrowserArguments(
            L"--disable-features=msWebOOUI,msPdfOOUI,msSmartScreenProtection");
    }

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, userData.c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [hwnd, frontend](HRESULT result, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(result) || !env) {
                    MessageBoxW(hwnd,
                                L"WebView2 运行时初始化失败。\n请安装 Microsoft Edge WebView2 Runtime 后重试。",
                                L"GitForge", MB_ICONERROR);
                    return result;
                }
                env->CreateCoreWebView2Controller(
                    hwnd,
                    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                        [hwnd, frontend](HRESULT res, ICoreWebView2Controller* controller) -> HRESULT {
                            if (FAILED(res) || !controller) {
                                MessageBoxW(hwnd, L"创建 WebView2 失败。", L"GitForge", MB_ICONERROR);
                                return res;
                            }
                            g_controller = controller;
                            g_controller->AddRef();
                            g_controller->put_IsVisible(TRUE);
                            g_controller->get_CoreWebView2(&g_webview);
                            ResizeWebView(hwnd);

                            ICoreWebView2Settings* settings = nullptr;
                            if (g_webview && SUCCEEDED(g_webview->get_Settings(&settings)) && settings) {
                                settings->put_IsStatusBarEnabled(FALSE);
                                settings->put_AreDefaultContextMenusEnabled(TRUE);
                                settings->put_AreDevToolsEnabled(TRUE);
                                settings->Release();
                            }

                            ICoreWebView2_3* webview3 = nullptr;
                            if (g_webview &&
                                SUCCEEDED(g_webview->QueryInterface(IID_PPV_ARGS(&webview3))) && webview3) {
                                webview3->SetVirtualHostNameToFolderMapping(
                                    L"gitforge.local", frontend.c_str(),
                                    COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                                webview3->Release();
                            }

                            if (g_webview) {
                                EventRegistrationToken token{};
                                g_webview->add_WebMessageReceived(
                                    Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                                        [](ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args)
                                            -> HRESULT {
                                            LPWSTR json = nullptr;
                                            if (SUCCEEDED(args->get_WebMessageAsJson(&json)) && json) {
                                                gitforge::Bridge::Get().HandleMessage(json, sender);
                                                CoTaskMemFree(json);
                                            }
                                            return S_OK;
                                        })
                                        .Get(),
                                    &token);
                                g_webview->Navigate(L"https://gitforge.local/index.html");
                            }

                            ResizeWebView(hwnd);
                            return S_OK;
                        })
                        .Get());
                return S_OK;
            })
            .Get());
    (void)hr;
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_SIZE:
            ResizeWebView(hwnd);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
            info->ptMinTrackSize.x = 960;
            info->ptMinTrackSize.y = 640;
            return 0;
        }
        case WM_DESTROY:
            if (g_controller) {
                g_controller->Close();
                g_controller->Release();
                g_controller = nullptr;
            }
            if (g_webview) {
                g_webview->Release();
                g_webview = nullptr;
            }
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

} // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int showCommand) {
    // 单实例：两个实例共用 WebView2 用户数据目录会白屏
    HANDLE single = CreateMutexW(nullptr, TRUE, L"GitForge_SingleInstance");
    if (single && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND prev = FindWindowW(L"GitForgeWindow", nullptr);
        if (prev) {
            ShowWindow(prev, SW_RESTORE);
            SetForegroundWindow(prev);
        }
        CloseHandle(single);
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        MessageBoxW(nullptr, L"COM 初始化失败。", L"GitForge", MB_ICONERROR);
        return 1;
    }
    OleInitialize(nullptr);

    gitforge::Bridge::Get().Initialize();

    // 支持 "GitForge.exe <仓库目录>" 直接打开
    int argc = 0;
    PWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1) {
        gitforge::Bridge::Get().SetStartupRepo(WideToUtf8(argv[1]));
    }
    if (argv) LocalFree(argv);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"GitForgeWindow";
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, L"GitForgeWindow", L"GitForge — 中文 Git 客户端",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1280, 820, nullptr, nullptr,
                                instance, nullptr);
    if (!hwnd) {
        MessageBoxW(nullptr, L"创建主窗口失败。", L"GitForge", MB_ICONERROR);
        return 1;
    }

    gitforge::Bridge::Get().SetOwnerWindow(hwnd);
    ApplyTitleBarTheme(hwnd);
    InitializeWebView(hwnd);

    ShowWindow(hwnd, showCommand == SW_HIDE ? SW_SHOW : showCommand);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return 0;
}
