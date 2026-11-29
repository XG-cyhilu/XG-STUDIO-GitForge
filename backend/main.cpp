#include <windows.h>
#include <wrl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <string>
#include <memory>
#include <fstream>
#include <functional>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"
#include "bridge.h"
#include "git_engine.h"

using namespace Microsoft::WRL;

namespace {
    HWND g_hwnd = nullptr;
    ComPtr<ICoreWebView2Environment> g_env;
    ComPtr<ICoreWebView2Controller> g_controller;
    ComPtr<ICoreWebView2> g_webview;
    std::unique_ptr<gitforge::Bridge> g_bridge;

    const wchar_t kWindowClass[] = L"GitForgeWindow";
    const wchar_t kWindowTitle[] = L"GitForge - 中文 Git 客户端";
    const wchar_t kHostOrigin[] = L"https://gitforge.local/";
}

static std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring out(len - 1, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &out[0], len);
    return out;
}

// 前端资源目录（exe 同目录 frontend/）
static std::wstring frontend_dir() {
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring p(exe);
    size_t pos = p.find_last_of(L"\\/");
    return p.substr(0, pos + 1) + L"frontend";
}

static const wchar_t* mime_for(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return L"application/octet-stream";
    std::wstring ext = path.substr(dot + 1);
    for (auto& ch : ext) ch = towlower(ch);
    if (ext == L"html" || ext == L"htm") return L"text/html; charset=utf-8";
    if (ext == L"css") return L"text/css; charset=utf-8";
    if (ext == L"js") return L"text/javascript; charset=utf-8";
    if (ext == L"json") return L"application/json; charset=utf-8";
    if (ext == L"svg") return L"image/svg+xml";
    if (ext == L"png") return L"image/png";
    if (ext == L"jpg" || ext == L"jpeg") return L"image/jpeg";
    if (ext == L"ico") return L"image/x-icon";
    if (ext == L"woff2") return L"font/woff2";
    return L"application/octet-stream";
}

// 从磁盘读取 frontend 文件并响应 WebView2 请求（替代虚拟主机映射，规避其在新运行时上的上屏 bug）
static HRESULT respond_asset(ICoreWebView2WebResourceRequestedEventArgs* args, int status,
                             const wchar_t* reason, const wchar_t* mime, const void* data, size_t size) {
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size ? size : 1);
    if (!mem) return E_OUTOFMEMORY;
    void* dst = GlobalLock(mem);
    if (size) memcpy(dst, data, size);
    GlobalUnlock(mem);

    IStream* stream = nullptr;
    HRESULT hr = CreateStreamOnHGlobal(mem, TRUE, &stream);
    if (FAILED(hr)) { GlobalFree(mem); return hr; }

    std::wstring headers = std::wstring(L"Content-Type: ") + mime +
                           L"\r\nCache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n";
    ComPtr<ICoreWebView2WebResourceResponse> response;
    hr = g_env->CreateWebResourceResponse(stream, status, reason, headers.c_str(), &response);
    stream->Release();
    if (FAILED(hr)) return hr;
    return args->put_Response(response.Get());
}

static HRESULT serve_asset(ICoreWebView2WebResourceRequestedEventArgs* args) {
    ComPtr<ICoreWebView2WebResourceRequest> request;
    args->get_Request(&request);
    if (!request) return E_FAIL;

    LPWSTR rawUri = nullptr;
    request->get_Uri(&rawUri);
    std::wstring uri = rawUri ? rawUri : L"";
    CoTaskMemFree(rawUri);

    std::wstring relative = L"index.html";
    if (uri.rfind(kHostOrigin, 0) == 0) relative = uri.substr(wcslen(kHostOrigin));
    size_t cut = relative.find_first_of(L"?#");
    if (cut != std::wstring::npos) relative = relative.substr(0, cut);
    if (relative.empty() || relative == L"/") relative = L"index.html";
    if (relative[0] == L'/') relative.erase(0, 1);

    std::wstring fullpath = frontend_dir() + L"\\" + relative;
    for (auto& ch : fullpath) if (ch == L'/') ch = L'\\';
    std::ifstream f(fullpath, std::ios::binary);
    if (!f.good()) {
        const char* body = "404";
        return respond_asset(args, 404, L"Not Found", L"text/plain; charset=utf-8", body, 3);
    }
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return respond_asset(args, 200, L"OK", mime_for(relative), content.data(), content.size());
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
    g_controller->put_Bounds(RECT{0, 0, rc.right - rc.left, rc.bottom - rc.top});
}

// 文件夹选择对话框（必须在 UI 线程执行，IFileOpenDialog 需要消息泵）
static std::wstring pick_folder_ui() {
    std::wstring result;
    IFileOpenDialog* pfd = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd));
    if (SUCCEEDED(hr)) {
        pfd->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        hr = pfd->Show(g_hwnd);
        if (SUCCEEDED(hr)) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(pfd->GetResult(&item))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    result = path;
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        pfd->Release();
    }
    return result;
}

#define WM_PICK_FOLDER (WM_APP + 100)

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SIZE:
            resize_webview();
            return 0;
        case WM_PICK_FOLDER: {
            auto* ctx = reinterpret_cast<std::function<void(std::wstring)>*>(lp);
            if (ctx) {
                std::wstring result = pick_folder_ui();
                (*ctx)(result);
                delete ctx;
            }
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

// 异步选择文件夹：把完成回调投递到 UI 线程消息循环中执行（不阻塞 WebView2 回调）
static void pick_folder_async(std::function<void(std::wstring)> cb) {
    auto* ctx = new std::function<void(std::wstring)>(std::move(cb));
    if (!PostMessageW(g_hwnd, WM_PICK_FOLDER, 0, reinterpret_cast<LPARAM>(ctx))) {
        delete ctx;
    }
}

// WebView2 环境创建完成的回调
static HRESULT OnEnvironmentCreated(HRESULT result, ICoreWebView2Environment* env) {
    if (FAILED(result) || !env) return result;
    g_env = env;

    auto controller_handler = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
        [](HRESULT hr, ICoreWebView2Controller* controller) -> HRESULT {
            if (FAILED(hr) || !controller) return hr;

            g_controller = controller;
            g_controller->get_CoreWebView2(&g_webview);

            // 设置
            ComPtr<ICoreWebView2Settings> settings;
            g_webview->get_Settings(&settings);
            if (settings) {
                settings->put_IsScriptEnabled(TRUE);
                settings->put_IsWebMessageEnabled(TRUE);
                settings->put_AreDefaultScriptDialogsEnabled(TRUE);
                settings->put_AreDevToolsEnabled(TRUE);
            }
            g_controller->put_IsVisible(TRUE);

            // 用 WebResourceRequested 拦截提供前端资源（替代虚拟主机映射）
            g_webview->AddWebResourceRequestedFilter(L"https://gitforge.local/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
            g_webview->add_WebResourceRequested(
                Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                    [](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                        return serve_asset(args);
                    }).Get(),
                nullptr);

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

            g_webview->Navigate(L"https://gitforge.local/index.html");
            return S_OK;
        });

    env->CreateCoreWebView2Controller(g_hwnd, controller_handler.Get());
    return S_OK;
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE, LPSTR, int nCmdShow) {
    // Per-Monitor DPI 感知（与 WebView2 的 DPI 语义一致，避免 125% 缩放下渲染帧画到窗口外导致白屏）
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        SetProcessDPIAware();
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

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

    // 创建窗口（按实际 DPI 缩放尺寸）
    DWORD dpi = GetDpiForSystem();
    RECT rc = {0, 0, MulDiv(1200, dpi, 96), MulDiv(800, dpi, 96)};
    AdjustWindowRectExForDpi(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
    g_hwnd = CreateWindowExW(0, kWindowClass, kWindowTitle, WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInstance, nullptr);
    if (!g_hwnd) return 1;

    // 先显示窗口，再初始化 WebView2（窗口可见时创建 controller，合成层才能正确挂载上屏）
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    // 注册文件夹选择回调（供前端「打开本地仓库/新建仓库」调用）
    gitforge::g_folderPicker = [](std::function<void(std::wstring)> cb) {
        pick_folder_async(std::move(cb));
    };

    // 创建 WebView2 环境
    ComPtr<ICoreWebView2EnvironmentOptions> options = Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (options) {
        options->put_Language(L"zh-CN");
        options->put_AdditionalBrowserArguments(L"--disable-features=msWebOOUI,msPdfOOUI,msSmartScreenProtection");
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
