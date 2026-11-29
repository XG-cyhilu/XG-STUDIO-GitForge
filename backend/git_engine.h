#pragma once
// GitForge Git 引擎：libgit2 的薄封装，所有路径均为 UTF-8
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

namespace gitforge {

class Engine {
public:
    static Engine& Get();

    // 仓库
    void Open(const std::string& path);                 // 打开已有仓库，失败抛异常
    void Init(const std::string& path);                 // 初始化新仓库
    void Clone(const std::string& url, const std::string& path);
    void Close();
    bool IsOpen() const;
    std::string RepoPath() const;                       // UTF-8
    std::string RepoName() const;

    // 凭据（https 用户名 + Token）
    void SetCredentials(const std::string& user, const std::string& token);

    // 状态与差异
    nlohmann::json Status();
    nlohmann::json Diff(const std::string& path, bool staged);

    // 暂存区操作
    void Stage(const std::vector<std::string>& paths);
    void Unstage(const std::vector<std::string>& paths);
    void Discard(const std::vector<std::string>& paths);

    // 提交
    nlohmann::json Commit(const std::string& summary, const std::string& body);

    // 分支
    nlohmann::json Branches();
    void CreateBranch(const std::string& name, bool checkout);
    void Checkout(const std::string& name);

    // 历史
    nlohmann::json Log(int limit, int skip);
    nlohmann::json CommitDetail(const std::string& rev);

    // 同步
    nlohmann::json Fetch();
    nlohmann::json Pull();
    nlohmann::json Push();

    // 配置
    nlohmann::json UserConfig();
    void SetUserConfig(const std::string& name, const std::string& email);

private:
    Engine() = default;
    ~Engine();
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

public:
    struct RepoHandle;

private:
    RepoHandle* repo_ = nullptr;
    std::string user_;
    std::string token_;
};

} // namespace gitforge
