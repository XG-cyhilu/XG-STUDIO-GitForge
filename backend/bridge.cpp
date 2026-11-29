#include "bridge.h"

#include "git_engine.h"

#ifndef interface
#define interface struct
#endif
#include <WebView2.h>
#include <git2.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace gitforge {

namespace {

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0);
    std::wstring out(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), (int)text.size(), out.data(), len);
    return out;
}

std::string WideToUtf8(const std::wstring& text) {
    if (text.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), out.data(), len, nullptr, nullptr);
    return out;
}

std::vector<std::string> StringList(const nlohmann::json& payload, const char* key) {
    std::vector<std::string> list;
    if (payload.contains(key) && payload[key].is_array()) {
        for (const auto& item : payload[key]) {
            if (item.is_string()) list.push_back(item.get<std::string>());
        }
    } else if (payload.contains(key) && payload[key].is_string()) {
        list.push_back(payload[key].get<std::string>());
    }
    return list;
}

std::string PickFolder(HWND owner, const std::wstring& title) {
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dialog))))
        return "";
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (!title.empty()) dialog->SetTitle(title.c_str());

    std::string result;
    if (SUCCEEDED(dialog->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)) && item) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                result = WideToUtf8(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dialog->Release();
    return result;
}

nlohmann::json Ok() {
    nlohmann::json j;
    j["done"] = true;
    return j;
}

} // namespace

Bridge& Bridge::Get() {
    static Bridge bridge;
    return bridge;
}

std::string Bridge::StatePath() {
    wchar_t* appData = nullptr;
    std::string base;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        base = WideToUtf8(appData);
        CoTaskMemFree(appData);
    }
    if (base.empty()) base = ".";
    fs::path dir = fs::u8path(base) / "GitForge";
    fs::create_directories(dir);
    return (dir / "state.json").u8string();
}

void Bridge::LoadState() {
    state_ = nlohmann::json::object();
    state_["recent"] = nlohmann::json::array();
    state_["github"] = {{"user", ""}, {"token", ""}};
    state_["author"] = {{"name", ""}, {"email", ""}};
    state_["version"] = 1;

    try {
        std::string path = StatePath();
        if (!fs::exists(fs::u8path(path))) {
            SaveState();
            return;
        }
        std::ifstream in(fs::u8path(path), std::ios::binary);
        nlohmann::json parsed = nlohmann::json::parse(in);
        if (parsed.is_object()) {
            for (const auto& key : {"recent", "github", "author"}) {
                if (parsed.contains(key)) state_[key] = parsed[key];
            }
        }
    } catch (...) {
        // 状态文件损坏时使用默认值
    }
}

void Bridge::SaveState() {
    try {
        std::ofstream out(fs::u8path(StatePath()), std::ios::binary | std::ios::trunc);
        out << state_.dump(2);
    } catch (...) {
    }
}

void Bridge::TouchRecent(const std::string& path, const std::string& name) {
    nlohmann::json item;
    item["path"] = path;
    item["name"] = name;
    item["time"] = (long long)time(nullptr);

    nlohmann::json recent = nlohmann::json::array();
    recent.push_back(item);
    for (const auto& entry : state_["recent"]) {
        if (entry.value("path", "") == path) continue;
        recent.push_back(entry);
        if (recent.size() >= 10) break;
    }
    state_["recent"] = recent;
    SaveState();
}

void Bridge::ApplyCredentials() {
    Engine::Get().SetCredentials(state_["github"].value("user", ""), state_["github"].value("token", ""));
}

void Bridge::Initialize() {
    git_libgit2_init();
    LoadState();
}

void Bridge::HandleMessage(const std::wstring& jsonText, void* senderPtr) {
    auto* sender = static_cast<ICoreWebView2*>(senderPtr);
    if (!sender) return;

    nlohmann::json request;
    try {
        request = nlohmann::json::parse(WideToUtf8(jsonText));
    } catch (...) {
        return;
    }

    nlohmann::json response;
    response["id"] = request.value("id", 0);
    try {
        std::string action = request.value("action", "");
        nlohmann::json payload = request.contains("payload") ? request["payload"] : nlohmann::json::object();
        response["ok"] = true;
        response["data"] = Dispatch(action, payload);
    } catch (const std::exception& e) {
        std::string message = e.what();
        response["ok"] = false;
        response["error"] = message;

        std::string code = "GIT";
        if (message.find("认证") != std::string::npos || message.find("credential") != std::string::npos ||
            message.find("Unauthorized") != std::string::npos || message.find("authenticate") != std::string::npos) {
            code = "AUTH";
        } else if (message.find("冲突") != std::string::npos) {
            code = "CONFLICT";
        } else if (message.find("尚未打开仓库") != std::string::npos) {
            code = "NO_REPO";
        } else if (message.find("尚未配置") != std::string::npos) {
            code = "NO_SIGNATURE";
        }
        response["code"] = code;
    } catch (...) {
        response["ok"] = false;
        response["error"] = "未知错误";
        response["code"] = "GIT";
    }

    std::string payloadText;
    try {
        payloadText = response.dump();
    } catch (...) {
        nlohmann::json fallback;
        fallback["id"] = request.value("id", 0);
        fallback["ok"] = false;
        fallback["error"] = "返回数据编码异常，请重试";
        fallback["code"] = "GIT";
        payloadText = fallback.dump();
    }
    std::wstring reply = Utf8ToWide(payloadText);
    sender->PostWebMessageAsJson(reply.c_str());
}

nlohmann::json Bridge::Dispatch(const std::string& action, const nlohmann::json& payload) {
    auto& engine = Engine::Get();

    if (action == "app.version") {
        nlohmann::json data;
        data["version"] = "1.0.0";
        return data;
    }

    if (action == "app.startupRepo") {
        nlohmann::json data;
        data["path"] = startupRepo_;
        startupRepo_.clear();
        return data;
    }

    if (action == "app.pickFolder") {
        std::string title = payload.value("title", "选择文件夹");
        nlohmann::json data;
        data["path"] = PickFolder(owner_, Utf8ToWide(title));
        return data;
    }

    if (action == "app.openFolder" || action == "app.openUrl") {
        std::string target = payload.value("path", "");
        if (target.empty()) target = payload.value("url", "");
        if (!target.empty()) {
            std::wstring wide = Utf8ToWide(target);
            if (action == "app.openUrl") {
                ShellExecuteW(nullptr, L"open", wide.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else {
                ShellExecuteW(nullptr, L"open", L"explorer.exe", wide.c_str(), nullptr, SW_SHOWNORMAL);
            }
        }
        return Ok();
    }

    if (action == "state.get") {
        nlohmann::json data;
        data["recent"] = state_["recent"];
        data["github"] = state_["github"];
        data["author"] = state_["author"];
        for (auto& item : data["recent"]) {
            item["exists"] = fs::exists(fs::u8path(item.value("path", "")));
        }
        return data;
    }

    if (action == "state.removeRecent") {
        std::string path = payload.value("path", "");
        nlohmann::json recent = nlohmann::json::array();
        for (const auto& item : state_["recent"]) {
            if (item.value("path", "") != path) recent.push_back(item);
        }
        state_["recent"] = recent;
        SaveState();
        return Ok();
    }

    if (action == "state.setGithub") {
        state_["github"]["user"] = payload.value("user", "");
        state_["github"]["token"] = payload.value("token", "");
        SaveState();
        ApplyCredentials();
        return Ok();
    }

    if (action == "state.setAuthor") {
        state_["author"]["name"] = payload.value("name", "");
        state_["author"]["email"] = payload.value("email", "");
        SaveState();
        return Ok();
    }

    if (action == "repo.open") {
        std::string path = payload.value("path", "");
        engine.Open(path);
        TouchRecent(engine.RepoPath(), engine.RepoName());
        return engine.Status();
    }

    if (action == "repo.init") {
        std::string path = payload.value("path", "");
        engine.Init(path);
        TouchRecent(engine.RepoPath(), engine.RepoName());
        return engine.Status();
    }

    if (action == "repo.clone") {
        std::string url = payload.value("url", "");
        std::string path = payload.value("path", "");
        ApplyCredentials();
        engine.Clone(url, path);
        TouchRecent(engine.RepoPath(), engine.RepoName());
        return engine.Status();
    }

    if (action == "repo.close") {
        engine.Close();
        return Ok();
    }

    if (action == "repo.status") return engine.Status();

    if (action == "repo.diff") {
        std::string path = payload.value("path", "");
        bool staged = payload.value("staged", false);
        return engine.Diff(path, staged);
    }

    if (action == "repo.stage") {
        engine.Stage(StringList(payload, "paths"));
        return Ok();
    }

    if (action == "repo.unstage") {
        engine.Unstage(StringList(payload, "paths"));
        return Ok();
    }

    if (action == "repo.discard") {
        engine.Discard(StringList(payload, "paths"));
        return Ok();
    }

    if (action == "repo.commit") {
        return engine.Commit(payload.value("summary", ""), payload.value("body", ""));
    }

    if (action == "repo.branches") return engine.Branches();

    if (action == "repo.createBranch") {
        engine.CreateBranch(payload.value("name", ""), payload.value("checkout", true));
        return Ok();
    }

    if (action == "repo.checkout") {
        engine.Checkout(payload.value("name", ""));
        return Ok();
    }

    if (action == "repo.log") {
        int limit = payload.value("limit", 60);
        int skip = payload.value("skip", 0);
        nlohmann::json data;
        data["commits"] = engine.Log(limit, skip);
        return data;
    }

    if (action == "repo.commitDetail") {
        return engine.CommitDetail(payload.value("hash", "HEAD"));
    }

    if (action == "repo.fetch") {
        ApplyCredentials();
        return engine.Fetch();
    }

    if (action == "repo.pull") {
        ApplyCredentials();
        return engine.Pull();
    }

    if (action == "repo.push") {
        ApplyCredentials();
        return engine.Push();
    }

    if (action == "repo.config.get") return engine.UserConfig();

    if (action == "repo.config.set") {
        engine.SetUserConfig(payload.value("name", ""), payload.value("email", ""));
        return Ok();
    }

    throw std::runtime_error("未知操作：" + action);
}

} // namespace gitforge
