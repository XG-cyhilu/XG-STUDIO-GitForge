#include "bridge.h"
#include "git_engine.h"

#include <windows.h>
#include <shlobj.h>
#include <thread>
#include <fstream>

namespace gitforge {

using nlohmann::json;

// 文件夹选择回调（由 main.cpp 注册）
std::function<void(std::function<void(std::wstring)>)> g_folderPicker;

// 应用配置路径：exe 同目录 config.json
static std::string app_config_path() {
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring ws(exe);
    size_t pos = ws.find_last_of(L"\\/");
    std::wstring dir = ws.substr(0, pos + 1);
    // 转 UTF-8
    int len = WideCharToMultiByte(CP_UTF8, 0, dir.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string out(len - 1, 0);
    WideCharToMultiByte(CP_UTF8, 0, dir.c_str(), -1, &out[0], len, nullptr, nullptr);
    return out + "config.json";
}

json Bridge::loadAppConfig() {
    std::ifstream in(app_config_path());
    if (!in.good()) return json::object();
    json cfg;
    try {
        in >> cfg;
    } catch (...) {
        return json::object();
    }
    return cfg;
}

void Bridge::saveAppConfig(const json& cfg) {
    std::ofstream out(app_config_path());
    if (out.good()) out << cfg.dump(2);
}

void Bridge::push(const std::string& event, const json& data) {
    json msg;
    msg["type"] = "event";
    msg["event"] = event;
    msg["data"] = data;
    reply_(msg.dump());
}

void Bridge::respond(long long id, const json& result) {
    json msg;
    msg["id"] = id;
    msg["result"] = result;
    reply_(msg.dump());
}

void Bridge::respondError(long long id, const std::string& msg) {
    json err;
    err["ok"] = false;
    err["error"] = msg;
    respond(id, err);
}

void Bridge::handleMessage(const std::string& text) {
    json msg;
    try {
        msg = json::parse(text);
    } catch (...) {
        return;
    }
    if (!msg.contains("id") || !msg.contains("method")) return;

    long long id = msg["id"].get<long long>();
    std::string method = msg["method"].get<std::string>();
    json params = msg.value("params", json::object());

    dispatch(id, method, params);
}

void Bridge::dispatch(long long id, const std::string& method, const json& params) {
    // 同步方法
    auto p = [&](const char* k) -> std::string {
        return params.contains(k) ? params[k].get<std::string>() : "";
    };

    try {
        if (method == "openRepo") {
            respond(id, GitEngine::openRepo(p("path")));
        }
        else if (method == "initRepo") {
            respond(id, GitEngine::initRepo(p("path")));
        }
        else if (method == "status") {
            respond(id, GitEngine::status(p("path")));
        }
        else if (method == "stage") {
            std::vector<std::string> files = params["files"].get<std::vector<std::string>>();
            respond(id, GitEngine::stage(p("path"), files, params.value("stage", true)));
        }
        else if (method == "stageAll") {
            respond(id, GitEngine::stageAll(p("path"), params.value("stage", true)));
        }
        else if (method == "commit") {
            respond(id, GitEngine::commit(p("path"), p("message")));
        }
        else if (method == "log") {
            respond(id, GitEngine::log(p("path"), params.value("count", 100), params.value("skip", 0)));
        }
        else if (method == "diff") {
            respond(id, GitEngine::diff(p("path"), p("file"), params.value("staged", false)));
        }
        else if (method == "branches") {
            respond(id, GitEngine::branches(p("path")));
        }
        else if (method == "createBranch") {
            respond(id, GitEngine::createBranch(p("path"), p("name")));
        }
        else if (method == "checkoutBranch") {
            respond(id, GitEngine::checkoutBranch(p("path"), p("name")));
        }
        else if (method == "currentBranch") {
            respond(id, GitEngine::currentBranch(p("path")));
        }
        else if (method == "remotes") {
            respond(id, GitEngine::remotes(p("path")));
        }
        else if (method == "addRemote") {
            respond(id, GitEngine::addRemote(p("path"), p("name"), p("url")));
        }
        else if (method == "config") {
            respond(id, GitEngine::config(p("path")));
        }
        else if (method == "setConfig") {
            respond(id, GitEngine::setConfig(p("path"), p("key"), p("value")));
        }
        else if (method == "cloneRepo") {
            // 异步执行（耗时较长）
            std::string url = p("url"), dest = p("path");
            std::thread([this, id, url, dest]() {
                json r = GitEngine::cloneRepo(url, dest);
                respond(id, r);
            }).detach();
        }
        else if (method == "push") {
            std::string path = p("path");
            std::thread([this, id, path]() { respond(id, GitEngine::push(path)); }).detach();
        }
        else if (method == "pull") {
            std::string path = p("path");
            std::thread([this, id, path]() { respond(id, GitEngine::pull(path)); }).detach();
        }
        else if (method == "fetch") {
            std::string path = p("path");
            std::thread([this, id, path]() { respond(id, GitEngine::fetch(path)); }).detach();
        }
        else if (method == "saveConfig") {
            json cfg = params.value("config", json::object());
            saveAppConfig(cfg);
            respond(id, json{{"ok", true}});
        }
        else if (method == "loadConfig") {
            respond(id, json{{"ok", true}, {"config", loadAppConfig()}});
        }
        else if (method == "setCredentials") {
            g_credentials.username = params.value("username", std::string(""));
            g_credentials.token = params.value("token", std::string(""));
            respond(id, json{{"ok", true}});
        }
        else if (method == "selectFolder") {
            // 异步弹出文件夹选择框（避免在 WebView2 回调里同步弹模态框导致死锁）
            if (g_folderPicker) {
                g_folderPicker([this, id](std::wstring wf) {
                    std::string folder;
                    if (!wf.empty()) {
                        int len = WideCharToMultiByte(CP_UTF8, 0, wf.c_str(), -1, nullptr, 0, nullptr, nullptr);
                        folder.resize(len - 1);
                        WideCharToMultiByte(CP_UTF8, 0, wf.c_str(), -1, &folder[0], len, nullptr, nullptr);
                    }
                    respond(id, json{{"ok", true}, {"folder", folder}});
                });
            } else {
                respond(id, json{{"ok", true}, {"folder", ""}});
            }
        }
        else {
            respondError(id, "未知方法: " + method);
        }
    } catch (const std::exception& e) {
        respondError(id, std::string("后端异常: ") + e.what());
    }
}

} // namespace gitforge
