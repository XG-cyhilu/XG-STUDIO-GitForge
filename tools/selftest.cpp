// 引擎自检：仅用于开发期验证 libgit2 封装
#include "git_engine.h"

#include <git2.h>

#include <iostream>
#include <string>

using namespace gitforge;

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "用法: GitForgeTest <仓库目录> [暂存文件] [--commit 摘要]\n";
        return 2;
    }
    git_libgit2_init();
    Engine& engine = Engine::Get();
    try {
        engine.Open(argv[1]);
        std::cout << "RepoPath=[" << engine.RepoPath() << "]\n";
        std::cout << "RepoName=[" << engine.RepoName() << "]\n";
        std::cout << "Status: " << engine.Status().dump(2) << "\n";

        if (argc >= 4 && std::string(argv[2]) == "--sync") {
            std::string kind = argv[3];
            if (kind == "fetch") std::cout << engine.Fetch().dump(2) << "\n";
            else if (kind == "pull") std::cout << engine.Pull().dump(2) << "\n";
            else if (kind == "push") std::cout << engine.Push().dump(2) << "\n";
            else std::cerr << "未知同步操作\n";
        } else if (argc >= 5 && std::string(argv[2]) == "--commit") {
            std::cout << "Commit ...\n";
            std::cout << engine.Commit(argv[3], "").dump(2) << "\n";
            std::cout << "Status after commit: " << engine.Status().dump(2) << "\n";
        } else if (argc >= 3 && std::string(argv[2]) == "--log") {
            std::cout << engine.Log(20, 0).dump(2) << "\n";
        } else if (argc >= 3) {
            std::cout << "Stage " << argv[2] << " ...\n";
            engine.Stage({argv[2]});
            std::cout << "Status after stage: " << engine.Status().dump(2) << "\n";
        }
    } catch (const std::exception& e) {
        std::cerr << "ERROR: " << e.what() << "\n";
        return 1;
    }
    engine.Close();
    git_libgit2_shutdown();
    return 0;
}
