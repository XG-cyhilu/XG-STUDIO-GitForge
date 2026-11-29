#pragma once

#include <string>
#include "json.hpp"

// GitEngine: 基于 libgit2 的 Git 操作封装。
// 所有接口均为同步调用（由 Bridge 决定在哪个线程执行）。
// 返回 json 对象，约定结构：{ "ok": bool, "error": string, ...业务字段 }。
namespace gitforge {

class GitEngine {
public:
    // 运行 git 的目录缓存（默认 clone 目标等）
    static std::string baseDir;

    // ---- 仓库 ----
    static nlohmann::json openRepo(const std::string& path);
    static nlohmann::json initRepo(const std::string& path);
    static nlohmann::json cloneRepo(const std::string& url, const std::string& path);

    // ---- 状态 / 变更 ----
    static nlohmann::json status(const std::string& path);
    static nlohmann::json stage(const std::string& path, const std::vector<std::string>& files, bool stage);
    static nlohmann::json stageAll(const std::string& path, bool stage);

    // ---- 提交 ----
    static nlohmann::json commit(const std::string& path, const std::string& message);
    static nlohmann::json log(const std::string& path, int count, int skip);

    // ---- diff ----
    static nlohmann::json diff(const std::string& path, const std::string& file, bool staged);

    // ---- 分支 ----
    static nlohmann::json branches(const std::string& path);
    static nlohmann::json createBranch(const std::string& path, const std::string& name);
    static nlohmann::json checkoutBranch(const std::string& path, const std::string& name);
    static nlohmann::json currentBranch(const std::string& path);

    // ---- 远程 ----
    static nlohmann::json remotes(const std::string& path);
    static nlohmann::json addRemote(const std::string& path, const std::string& name, const std::string& url);
    static nlohmann::json push(const std::string& path);
    static nlohmann::json pull(const std::string& path);
    static nlohmann::json fetch(const std::string& path);

    // ---- 配置 ----
    static nlohmann::json config(const std::string& path);
    static nlohmann::json setConfig(const std::string& path, const std::string& key, const std::string& value);
};

// 认证信息（GitHub 账号），由 Bridge 从 config.json 读取后注入
struct Credentials {
    std::string username;
    std::string token;
};
extern Credentials g_credentials;

} // namespace gitforge
