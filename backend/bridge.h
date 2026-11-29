#pragma once

#include <string>
#include <functional>
#include "json.hpp"

struct ICoreWebView2;

namespace gitforge {

// Bridge: 前端 <-> C++ 的消息桥。
// 前端通过 window.chrome.webview.postMessage(JSON) 发送请求，
// 格式：{ "id": number, "method": string, "params": object }
// 后端返回：{ "id": number, "result": object } 或 { "id": number, "error": object }
class Bridge {
public:
    // reply 回调：把响应 JSON 发回前端（线程安全，内部 PostWebMessageAsJson）
    using ReplyFn = std::function<void(const std::string&)>;

    Bridge(ReplyFn reply) : reply_(std::move(reply)) {}

    // 处理一条来自前端的消息
    void handleMessage(const std::string& json);

    // 主动向前端推送事件（例如克隆进度）
    void push(const std::string& event, const nlohmann::json& data);

    // 读取/保存应用级配置（GitHub 账号、最近仓库列表），存于 exe 同目录 config.json
    static nlohmann::json loadAppConfig();
    static void saveAppConfig(const nlohmann::json& cfg);

private:
    ReplyFn reply_;
    void dispatch(long long id, const std::string& method, const nlohmann::json& params);
    void respond(long long id, const nlohmann::json& result);
    void respondError(long long id, const std::string& msg);
};

// 异步文件夹选择：由宿主（main.cpp）注册。调用时传入完成回调，
// 对话框关闭后在 UI 线程把选中路径（空串表示取消）交给回调。
extern std::function<void(std::function<void(std::wstring)>)> g_folderPicker;

} // namespace gitforge
