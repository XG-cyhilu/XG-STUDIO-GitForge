#include <windows.h>
#include <wrl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <string>
#include <memory>
#include <fstream>
#include <mutex>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"
#include "bridge.h"
#include "git_engine.h"

using namespace Microsoft::WRL;

namespace {
    HWND g_hwnd = nullptr;
    ComPtr<ICoreWebView2Controller> g_controller;
    ComPtr<ICoreWebView2> g_webview;
    std::unique_ptr<gitforge::Bridge> g_bridge;

    const wchar_t kWindowClass[] = L"GitForgeWindow";
    const wchar_t kWindowTitle[] = L"GitForge - 中文 Git 客户端";
    const wchar_t kVirtualHost[] = L"app";
}

static std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring out(len - 1, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &out[0], len);
    return out;
}

// 诊断日志：写入 exe 同目录 diag.log（便于排查白屏等问题）
static void log_diag(const std::string& s) {
    static std::mutex m;
    std::lock_guard<std::mutex> lk(m);
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    size_t pos = p.find_last_of(L"\\/");
    std::wstring dir = p.substr(0, pos + 1);
    std::string path;
    int len = WideCharToMultiByte(CP_UTF8, 0, dir.c_str(), -1, nullptr, 0, nullptr, nullptr);
    path.resize(len - 1);
    WideCharToMultiByte(CP_UTF8, 0, dir.c_str(), -1, &path[0], len, nullptr, nullptr);
    path += "diag.log";
    std::ofstream f(path, std::ios::app);
    if (f.good()) f << s << std::endl;
}

// exe 所在目录（宽字符，末尾带反斜杠）
static std::wstring exe_dir() {
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    size_t pos = p.find_last_of(L"\\/");
    return p.substr(0, pos + 1);
}

// 前端资源目录（exe 同目录 frontend/）
static std::wstring frontend_dir() {
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    size_t pos = p.find_last_of(L"\\/");
    return p.substr(0, pos + 1) + L"frontend";
}

// 用户数据目录（%LOCALAPPDATA%\GitForge）
static std::wstring user_data_dir() {
    wchar_t buf[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, buf))) {
        return std::wstring(buf) + L"\\GitForge";
    }
    return L"";
}

static void resize_webview() {
    if (!g_controller) return;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    g_controller->put_Bounds(rc);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            resize_webview();
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

// WebView2 环境创建完成的回调
static HRESULT OnEnvironmentCreated(HRESULT result, ICoreWebView2Environment* env) {
    if (FAILED(result) || !env) return result;

    std::wstring fdir = frontend_dir();
    {
        std::string fd;
        int len = WideCharToMultiByte(CP_UTF8, 0, fdir.c_str(), -1, nullptr, 0, nullptr, nullptr);
        fd.resize(len - 1);
        WideCharToMultiByte(CP_UTF8, 0, fdir.c_str(), -1, &fd[0], len, nullptr, nullptr);
        log_diag("[diag] frontend_dir=" + fd);
    }

    auto controller_handler = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
        [fdir](HRESULT hr, ICoreWebView2Controller* controller) -> HRESULT {
            if (FAILED(hr) || !controller) return hr;

            g_controller = controller;
            g_controller->get_CoreWebView2(&g_webview);

            // 设置前端资源虚拟主机映射（ICoreWebView2_3 是 WebView 主对象的接口）
            ComPtr<ICoreWebView2_3> wv3;
            HRESULT hrQI = g_webview->QueryInterface(IID_PPV_ARGS(&wv3));
            log_diag("[diag] QI ICoreWebView2_3 hr=" + std::to_string(hrQI));
            if (SUCCEEDED(hrQI)) {
                HRESULT hrMap = wv3->SetVirtualHostNameToFolderMapping(
                    kVirtualHost, fdir.c_str(),
                    COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                log_diag("[diag] SetVirtualHostNameToFolderMapping hr=" + std::to_string(hrMap));
            }

            // 设置
            ComPtr<ICoreWebView2Settings> settings;
            g_webview->get_Settings(&settings);
            if (settings) {
                settings->put_IsScriptEnabled(TRUE);
                settings->put_AreDefaultScriptDialogsEnabled(TRUE);
                settings->put_AreDevToolsEnabled(TRUE);
            }

            // 初始化桥
            g_bridge = std::make_unique<gitforge::Bridge>(
                [](const std::string& s) {
                    if (g_webview) {
                        g_webview->PostWebMessageAsJson(utf8_to_wide(s).c_str());
                    }
                });

            // 接收前端消息
            g_webview->add_WebMessageReceived(
                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                    [](ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                        LPWSTR msg = nullptr;
                        if (SUCCEEDED(args->TryGetWebMessageAsString(&msg)) && msg && g_bridge) {
                            int len = WideCharToMultiByte(CP_UTF8, 0, msg, -1, nullptr, 0, nullptr, nullptr);
                            std::string text(len - 1, 0);
                            WideCharToMultiByte(CP_UTF8, 0, msg, -1, &text[0], len, nullptr, nullptr);
                            g_bridge->handleMessage(text);
                        }
                        if (msg) CoTaskMemFree(msg);
                        return S_OK;
                    }).Get(),
                nullptr);

            // 加载 GitForge 配置里的凭据
            auto cfg = gitforge::Bridge::loadAppConfig();
            if (cfg.contains("github")) {
                gitforge::g_credentials.username = cfg["github"].value("username", "");
                gitforge::g_credentials.token = cfg["github"].value("token", "");
            }
            if (cfg.contains("baseDir")) {
                gitforge::GitEngine::baseDir = cfg["baseDir"].get<std::string>();
            }

            resize_webview();
            ShowWindow(g_hwnd, SW_SHOW);
            UpdateWindow(g_hwnd);

            // 诊断：导航完成事件，检查页面加载与前端渲染状态
            g_webview->add_NavigationCompleted(
                Callback<ICoreWebView2NavigationCompletedEventHandler>(
                    [](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                        BOOL ok = FALSE;
                        args->get_IsSuccess(&ok);
                        if (!ok) {
                            COREWEBVIEW2_WEB_ERROR_STATUS st;
                            args->get_WebErrorStatus(&st);
                            log_diag("[diag] NavigationCompleted FAILED status=" + std::to_string((int)st));
                            return S_OK;
                        }
                        log_diag("[diag] NavigationCompleted OK");

                        // 记录窗口与 WebView2 显示状态
                        RECT cr = {0}; GetClientRect(g_hwnd, &cr);
                        RECT wr = {0}; GetWindowRect(g_hwnd, &wr);
                        RECT vb = {0}; if (g_controller) g_controller->get_Bounds(&vb);
                        log_diag("[diag] clientRect=" + std::to_string(cr.right - cr.left) + "x" + std::to_string(cr.bottom - cr.top)
                            + " windowRect=" + std::to_string(wr.left) + "," + std::to_string(wr.top) + "," + std::to_string(wr.right) + "," + std::to_string(wr.bottom)
                            + " visible=" + std::to_string(IsWindowVisible(g_hwnd))
                            + " webviewBounds=" + std::to_string(vb.right - vb.left) + "x" + std::to_string(vb.bottom - vb.top));

                        // 截取 WebView2 实际渲染画面
                        std::wstring shotPath = exe_dir() + L"preview.png";
                        IStream* pStream = nullptr;
                        HRESULT hrStream = SHCreateStreamOnFileW(shotPath.c_str(),
                            STGM_CREATE | STGM_WRITE | STGM_SHARE_EXCLUSIVE, &pStream);
                        if (SUCCEEDED(hrStream)) {
                            sender->CapturePreview(COREWEBVIEW2_CAPTURE_PREVIEW_IMAGE_FORMAT_PNG, pStream,
                                Callback<ICoreWebView2CapturePreviewCompletedHandler>(
                                    [pStream](HRESULT hr) -> HRESULT {
                                        pStream->Release();
                                        log_diag("[diag] CapturePreview hr=" + std::to_string(hr));
                                        return S_OK;
                                    }).Get());
                        } else {
                            log_diag("[diag] SHCreateStreamOnFileW failed hr=" + std::to_string(hrStream));
                        }

                        std::wstring js = LR"JS(
                            (function(){
                                var app = document.getElementById('app');
                                return JSON.stringify({
                                    vue: (typeof Vue),
                                    webview: !!(window.chrome && window.chrome.webview),
                                    appChildren: app ? app.children.length : -1,
                                    appDisplay: app ? getComputedStyle(app).display : 'none',
                                    bodyText: document.body ? document.body.innerText.substring(0, 80) : '',
                                    errs: (window.__jsErrors || [])
                                });
                            })()
                        )JS";
                        sender->ExecuteScript(js.c_str(),
                            Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
                                [](HRESULT hr, LPCWSTR result) -> HRESULT {
                                    if (SUCCEEDED(hr) && result) {
                                        int len = WideCharToMultiByte(CP_UTF8, 0, result, -1, nullptr, 0, nullptr, nullptr);
                                        std::string s(len - 1, 0);
                                        WideCharToMultiByte(CP_UTF8, 0, result, -1, &s[0], len, nullptr, nullptr);
                                        log_diag("[diag] frontend state: " + s);
                                    } else {
                                        log_diag("[diag] ExecuteScript failed hr=" + std::to_string(hr));
                                    }
                                    return S_OK;
                                }).Get());
                        return S_OK;
                    }).Get(),
                nullptr);

            g_webview->Navigate(L"https://app/index.html");
            return S_OK;
        });

    env->CreateCoreWebView2Controller(g_hwnd, controller_handler.Get());
    return S_OK;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    SetProcessDPIAware();

    // 单实例检测：避免多个实例共享 WebView2 用户数据目录导致白屏
    HANDLE hSingle = CreateMutexW(nullptr, TRUE, L"GitForge_SingleInstance");
    if (hSingle && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND prev = FindWindowW(kWindowClass, nullptr);
        if (prev) {
            ShowWindow(prev, SW_RESTORE);
            SetForegroundWindow(prev);
        }
        CloseHandle(hSingle);
        return 0;
    }

    // 注册窗口类
    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kWindowClass;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassExW(&wc);

    // 创建窗口
    RECT rc = {0, 0, 1200, 800};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowExW(0, kWindowClass, kWindowTitle, WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInstance, nullptr);
    if (!g_hwnd) return 1;

    // 创建 WebView2 环境
    ComPtr<ICoreWebView2EnvironmentOptions> options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (options) {
        options->put_Language(L"zh-CN");
        // 兼容老显卡/老驱动（Intel HD 4000、NVS 5400M 等）：
        // 1) 禁用 GPU 硬件加速，改用软件渲染，避免 GPU 合成上屏失败；
        // 2) 关闭 CalculateNativeWinOcclusion，避免 Chromium 误判窗口被遮挡
        //    而不上屏渲染（表现为离屏渲染正常、但窗口白屏）。
        options->put_AdditionalBrowserArguments(
            L"--disable-gpu --disable-gpu-compositing --disable-features=CalculateNativeWinOcclusion");
    }

    auto env_handler = Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [](HRESULT hr, ICoreWebView2Environment* env) -> HRESULT {
            return OnEnvironmentCreated(hr, env);
        });

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, user_data_dir().c_str(), options.Get(), env_handler.Get());
    if (FAILED(hr)) {
        MessageBoxW(nullptr, L"WebView2 初始化失败，请确认已安装 WebView2 运行时。", L"错误", MB_ICONERROR);
        return 1;
    }

    // 消息循环
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return (int)msg.wParam;
}
