#pragma once
// JS ↔ C++ 消息桥：解析前端 JSON 请求，调用 Git 引擎并回传结果
#include <windows.h>
#include <nlohmann/json.hpp>
#include <string>

namespace gitforge {

class Bridge {
public:
    static Bridge& Get();

    void SetOwnerWindow(HWND hwnd) { owner_ = hwnd; }
    void SetStartupRepo(const std::string& path) { startupRepo_ = path; }
    void Initialize();                 // 初始化 libgit2、读取本地状态
    void HandleMessage(const std::wstring& jsonText, void* sender);

    nlohmann::json Dispatch(const std::string& action, const nlohmann::json& payload);

private:
    Bridge() = default;
    Bridge(const Bridge&) = delete;
    Bridge& operator=(const Bridge&) = delete;

    void LoadState();
    void SaveState();
    std::string StatePath();
    void TouchRecent(const std::string& path, const std::string& name);
    void ApplyCredentials();

    HWND owner_ = nullptr;
    std::string startupRepo_;
    nlohmann::json state_ = nlohmann::json::object();
};

} // namespace gitforge
