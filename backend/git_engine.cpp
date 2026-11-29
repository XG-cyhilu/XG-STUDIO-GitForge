#include "git_engine.h"

#include <git2.h>

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace gitforge {

namespace {

struct GitFailure : std::runtime_error {
    explicit GitFailure(const std::string& msg) : std::runtime_error(msg) {}
};

[[noreturn]] void Fail(const std::string& msg) { throw GitFailure(msg); }

void Check(int err, const std::string& context) {
    if (err < 0) {
        const git_error* e = git_error_last();
        std::string detail = (e && e->message) ? e->message : "未知错误";
        Fail(context + "：" + detail);
    }
}

std::string StatusName(git_delta_t status) {
    switch (status) {
        case GIT_DELTA_ADDED: return "new";
        case GIT_DELTA_DELETED: return "deleted";
        case GIT_DELTA_MODIFIED: return "modified";
        case GIT_DELTA_RENAMED: return "renamed";
        case GIT_DELTA_TYPECHANGE: return "typechange";
        case GIT_DELTA_UNTRACKED: return "new";
        default: return "modified";
    }
}

std::string OidShort(const git_oid* oid) {
    char buf[16] = {0};
    git_oid_tostr(buf, 8, oid);
    return buf;
}

// Git 里可能残留非法 UTF-8（旧工具用 GBK 写入的提交信息），先尝试按 GBK 还原
bool IsValidUtf8(const std::string& text) {
    size_t i = 0;
    size_t n = text.size();
    while (i < n) {
        unsigned int c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) { ++i; continue; }
        int need = 0;
        if (c >= 0xC2 && c <= 0xDF) need = 1;
        else if (c >= 0xE0 && c <= 0xEF) need = 2;
        else if (c >= 0xF0 && c <= 0xF4) need = 3;
        if (need == 0 || i + static_cast<size_t>(need) >= n) return false;
        for (int k = 1; k <= need; ++k) {
            if ((static_cast<unsigned char>(text[i + k]) & 0xC0) != 0x80) return false;
        }
        i += static_cast<size_t>(need) + 1;
    }
    return true;
}

std::string GbkToUtf8(const std::string& input) {
    if (input.empty()) return "";
    int wideLen = MultiByteToWideChar(936, 0, input.c_str(), static_cast<int>(input.size()), nullptr, 0);
    if (wideLen <= 0) return "";
    std::wstring wide(wideLen, L'\0');
    MultiByteToWideChar(936, 0, input.c_str(), static_cast<int>(input.size()), wide.data(), wideLen);
    int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), wideLen, nullptr, 0, nullptr, nullptr);
    if (utf8Len <= 0) return "";
    std::string out(utf8Len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), wideLen, out.data(), utf8Len, nullptr, nullptr);
    return out;
}

std::string SafeUtf8(const char* text) {
    if (!text) return "";
    std::string raw(text);
    if (IsValidUtf8(raw)) return raw;

    std::string converted = GbkToUtf8(raw);
    if (!converted.empty() && IsValidUtf8(converted)) return converted;

    // 无法识别时清掉非法字节，至少保证 JSON 可以正常输出
    std::string out;
    size_t i = 0;
    size_t n = raw.size();
    while (i < n) {
        unsigned int c = static_cast<unsigned char>(raw[i]);
        if (c < 0x80) { out.push_back(raw[i]); ++i; continue; }
        int need = 0;
        if (c >= 0xC2 && c <= 0xDF) need = 1;
        else if (c >= 0xE0 && c <= 0xEF) need = 2;
        else if (c >= 0xF0 && c <= 0xF4) need = 3;
        bool valid = need > 0 && i + static_cast<size_t>(need) < n;
        for (int k = 1; valid && k <= need; ++k) {
            if ((static_cast<unsigned char>(raw[i + k]) & 0xC0) != 0x80) valid = false;
        }
        if (!valid) {
            out.push_back('?');
            ++i;
            continue;
        }
        out.append(raw, i, static_cast<size_t>(need) + 1);
        i += static_cast<size_t>(need) + 1;
    }
    return out;
}

// 取默认远端：优先 origin，否则取第一个
std::string DefaultRemoteName(git_repository* repo) {
    git_strarray names{};
    if (git_remote_list(&names, repo) == 0) {
        std::string picked;
        for (size_t i = 0; i < names.count; ++i) {
            if (std::string(names.strings[i]) == "origin") {
                picked = "origin";
                break;
            }
            if (picked.empty()) picked = names.strings[i];
        }
        git_strarray_dispose(&names);
        return picked;
    }
    return "";
}

struct RemoteCtx {
    std::string user;
    std::string token;
};

struct MergeCollectCtx {
    git_repository* repo;
    std::vector<const git_commit*>* commits;
};

int MergeHeadCallback(const git_oid* oid, void* payload) {
    auto* ctx = static_cast<MergeCollectCtx*>(payload);
    git_commit* commit = nullptr;
    if (git_commit_lookup(&commit, ctx->repo, oid) == 0) ctx->commits->push_back(commit);
    return 0;
}

int CredentialCallback(git_credential** out, const char* /*url*/, const char* /*username*/,
                       unsigned int allowed, void* payload) {
    auto* ctx = static_cast<RemoteCtx*>(payload);
    if (!ctx) return GIT_EUSER;
    if (allowed & GIT_CREDENTIAL_USERPASS_PLAINTEXT) {
        if (!ctx->token.empty()) {
            std::string user = ctx->user.empty() ? "git" : ctx->user;
            return git_credential_userpass_plaintext_new(out, user.c_str(), ctx->token.c_str());
        }
        if (!ctx->user.empty()) {
            return git_credential_userpass_plaintext_new(out, ctx->user.c_str(), ctx->user.c_str());
        }
    }
    if (allowed & GIT_CREDENTIAL_DEFAULT) {
        return git_credential_default_new(out);
    }
    if (allowed & GIT_CREDENTIAL_USERNAME) {
        return git_credential_username_new(out, ctx->user.empty() ? "git" : ctx->user.c_str());
    }
    return GIT_EUSER;
}

std::string HeadBranchName(git_repository* repo) {
    git_reference* head = nullptr;
    int err = git_repository_head(&head, repo);
    if (err == GIT_EUNBORNBRANCH || err == GIT_ENOTFOUND) {
        git_reference* sym = nullptr;
        if (git_reference_lookup(&sym, repo, "HEAD") == 0 && git_reference_type(sym) == GIT_REFERENCE_SYMBOLIC) {
            std::string target = git_reference_symbolic_target(sym);
            git_reference_free(sym);
            const std::string prefix = "refs/heads/";
            if (target.rfind(prefix, 0) == 0) return target.substr(prefix.size());
            return target;
        }
        return "";
    }
    if (err < 0) return "";
    std::string name = git_reference_shorthand(head);
    git_reference_free(head);
    return name;
}

} // namespace

struct Engine::RepoHandle {
    git_repository* repo = nullptr;
};

Engine& Engine::Get() {
    static Engine engine;
    return engine;
}

Engine::~Engine() { Close(); }

git_repository* Repo(Engine::RepoHandle* h) {
    if (!h || !h->repo) Fail("尚未打开仓库");
    return h->repo;
}

void Engine::Close() {
    if (repo_) {
        if (repo_->repo) git_repository_free(repo_->repo);
        delete repo_;
        repo_ = nullptr;
    }
}

bool Engine::IsOpen() const { return repo_ && repo_->repo; }

void Engine::SetCredentials(const std::string& user, const std::string& token) {
    user_ = user;
    token_ = token;
}

void Engine::Open(const std::string& path) {
    Close();
    git_repository* repo = nullptr;
    int err = git_repository_open(&repo, path.c_str());
    if (err < 0) {
        const git_error* e = git_error_last();
        std::string detail = (e && e->message) ? e->message : path;
        Fail("不是有效的 Git 仓库（" + detail + "）");
    }
    repo_ = new RepoHandle{repo};
}

void Engine::Init(const std::string& path) {
    Close();
    fs::create_directories(fs::u8path(path));
    git_repository* repo = nullptr;
    Check(git_repository_init(&repo, path.c_str(), 0), "无法初始化仓库");
    repo_ = new RepoHandle{repo};
}

void Engine::Clone(const std::string& url, const std::string& path) {
    Close();
    RemoteCtx ctx{user_, token_};
    git_clone_options opts = GIT_CLONE_OPTIONS_INIT;
    opts.fetch_opts.callbacks.credentials = CredentialCallback;
    opts.fetch_opts.callbacks.payload = &ctx;
    opts.checkout_opts.checkout_strategy = GIT_CHECKOUT_SAFE;
    git_repository* repo = nullptr;
    int err = git_clone(&repo, url.c_str(), path.c_str(), &opts);
    if (err < 0) {
        const git_error* e = git_error_last();
        std::string detail = (e && e->message) ? e->message : "克隆失败";
        Fail("克隆失败：" + detail);
    }
    repo_ = new RepoHandle{repo};
}

std::string Engine::RepoPath() const {
    if (!IsOpen()) return "";
    return git_repository_workdir(repo_->repo) ? git_repository_workdir(repo_->repo) : "";
}

std::string Engine::RepoName() const {
    if (!IsOpen()) return "";
    const char* p = git_repository_workdir(repo_->repo);
    if (!p) return "";
    std::string text = p;
    while (!text.empty() && (text.back() == '/' || text.back() == '\\')) text.pop_back();
    return fs::u8path(text).filename().u8string();
}

nlohmann::json Engine::Status() {
    git_repository* repo = Repo(repo_);
    nlohmann::json out;
    out["path"] = RepoPath();
    out["name"] = RepoName();

    std::string branch = HeadBranchName(repo);
    out["branch"] = branch;
    out["detached"] = git_repository_head_detached(repo) == 1;

    int ahead = 0, behind = 0;
    git_reference* head = nullptr;
    if (git_repository_head(&head, repo) == 0) {
        git_reference* upstream = nullptr;
        if (git_branch_upstream(&upstream, head) == 0) {
            git_oid local_oid, upstream_oid;
            if (git_reference_name_to_id(&local_oid, repo, git_reference_name(head)) == 0 &&
                git_reference_name_to_id(&upstream_oid, repo, git_reference_name(upstream)) == 0) {
                size_t a = 0, b = 0;
                if (git_graph_ahead_behind(&a, &b, repo, &local_oid, &upstream_oid) == 0) {
                    ahead = (int)a;
                    behind = (int)b;
                }
            }
            git_reference_free(upstream);
        }
        git_reference_free(head);
    }
    out["ahead"] = ahead;
    out["behind"] = behind;

    out["remoteUrl"] = "";
    std::string remoteName = DefaultRemoteName(repo);
    if (!remoteName.empty()) {
        git_remote* remote = nullptr;
        if (git_remote_lookup(&remote, repo, remoteName.c_str()) == 0) {
            const char* url = git_remote_url(remote);
            out["remoteUrl"] = url ? url : "";
            git_remote_free(remote);
        }
    }

    git_status_options opts = GIT_STATUS_OPTIONS_INIT;
    opts.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
    opts.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS |
                 GIT_STATUS_OPT_RENAMES_HEAD_TO_INDEX | GIT_STATUS_OPT_RENAMES_INDEX_TO_WORKDIR;
    git_status_list* list = nullptr;
    Check(git_status_list_new(&list, repo, &opts), "读取仓库状态失败");

    nlohmann::json staged = nlohmann::json::array();
    nlohmann::json unstaged = nlohmann::json::array();
    size_t count = git_status_list_entrycount(list);
    for (size_t i = 0; i < count; ++i) {
        const git_status_entry* entry = git_status_byindex(list, i);
        if (!entry) continue;
        if (entry->head_to_index) {
            const git_diff_delta* d = entry->head_to_index;
            nlohmann::json item;
            item["path"] = d->new_file.path ? d->new_file.path : (d->old_file.path ? d->old_file.path : "");
            item["status"] = StatusName(d->status);
            if (d->status == GIT_DELTA_RENAMED && d->old_file.path) item["oldPath"] = d->old_file.path;
            staged.push_back(item);
        }
        if (entry->index_to_workdir) {
            const git_diff_delta* d = entry->index_to_workdir;
            nlohmann::json item;
            item["path"] = d->new_file.path ? d->new_file.path : (d->old_file.path ? d->old_file.path : "");
            item["status"] = StatusName(d->status);
            if (d->status == GIT_DELTA_RENAMED && d->old_file.path) item["oldPath"] = d->old_file.path;
            unstaged.push_back(item);
        }
    }
    git_status_list_free(list);
    out["staged"] = staged;
    out["unstaged"] = unstaged;
    return out;
}

nlohmann::json Engine::Diff(const std::string& path, bool staged) {
    git_repository* repo = Repo(repo_);
    git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
    char* pathspec[1] = {const_cast<char*>(path.c_str())};
    opts.pathspec.strings = pathspec;
    opts.pathspec.count = 1;
    opts.context_lines = 3;
    opts.flags = GIT_DIFF_INCLUDE_UNTRACKED | GIT_DIFF_RECURSE_UNTRACKED_DIRS;

    git_diff* diff = nullptr;
    if (staged) {
        git_tree* tree = nullptr;
        if (git_revparse_single((git_object**)&tree, repo, "HEAD^{tree}") < 0) tree = nullptr; // 未出生分支按空树处理
        git_index* index = nullptr;
        Check(git_repository_index(&index, repo), "读取暂存区失败");
        int err = git_diff_tree_to_index(&diff, repo, tree, index, &opts);
        git_index_free(index);
        if (tree) git_tree_free(tree);
        Check(err, "生成暂存区差异失败");
    } else {
        Check(git_diff_index_to_workdir(&diff, repo, nullptr, &opts), "生成工作区差异失败");
    }

    nlohmann::json out;
    bool binary = false;
    size_t deltas = git_diff_num_deltas(diff);
    for (size_t i = 0; i < deltas; ++i) {
        const git_diff_delta* d = git_diff_get_delta(diff, i);
        if (d && (d->flags & GIT_DIFF_FLAG_BINARY)) binary = true;
    }
    git_buf patch = GIT_BUF_INIT;
    Check(git_diff_to_buf(&patch, diff, GIT_DIFF_FORMAT_PATCH), "导出差异失败");
    out["patch"] = patch.ptr ? patch.ptr : "";
    out["binary"] = binary;
    git_buf_dispose(&patch);
    git_diff_free(diff);
    return out;
}

void Engine::Stage(const std::vector<std::string>& paths) {
    git_repository* repo = Repo(repo_);
    git_index* index = nullptr;
    Check(git_repository_index(&index, repo), "读取暂存区失败");
    for (const auto& p : paths) {
        int err = git_index_add_bypath(index, p.c_str());
        if (err < 0) {
            // 仅当文件确实已被删除时才从索引移除，其他错误原样上报
            std::error_code ec;
            bool exists = fs::exists(fs::u8path(RepoPath() + p), ec);
            if (!exists) {
                int rm = git_index_remove_bypath(index, p.c_str());
                if (rm < 0) Check(err, "暂存失败：" + p);
            } else {
                Check(err, "暂存失败：" + p);
            }
        }
    }
    Check(git_index_write(index), "写入暂存区失败");
    git_index_free(index);
}

void Engine::Unstage(const std::vector<std::string>& paths) {
    git_repository* repo = Repo(repo_);
    git_reference* head = nullptr;
    bool hasHead = git_repository_head(&head, repo) == 0;
    if (head) git_reference_free(head);

    if (hasHead) {
        git_strarray arr{};
        std::vector<char*> raw;
        raw.reserve(paths.size());
        for (const auto& p : paths) raw.push_back(const_cast<char*>(p.c_str()));
        arr.strings = raw.data();
        arr.count = raw.size();
        Check(git_reset_default(repo, nullptr, &arr), "取消暂存失败");
    } else {
        git_index* index = nullptr;
        Check(git_repository_index(&index, repo), "读取暂存区失败");
        for (const auto& p : paths) git_index_remove_bypath(index, p.c_str());
        Check(git_index_write(index), "写入暂存区失败");
        git_index_free(index);
    }
}

void Engine::Discard(const std::vector<std::string>& paths) {
    git_repository* repo = Repo(repo_);
    std::vector<std::string> tracked;
    git_index* index = nullptr;
    bool indexDirty = false;
    for (const auto& p : paths) {
        unsigned int rawStatus = 0;
        int err = git_status_file(&rawStatus, repo, p.c_str());
        if (err < 0) continue;
        git_status_t status = static_cast<git_status_t>(rawStatus);
        if (status & (GIT_STATUS_WT_NEW | GIT_STATUS_INDEX_NEW)) {
            // 新增文件：撤出暂存区并删除文件本体
            if (status & GIT_STATUS_INDEX_NEW) {
                if (!index) Check(git_repository_index(&index, repo), "读取暂存区失败");
                if (git_index_remove_bypath(index, p.c_str()) == 0) indexDirty = true;
            }
            std::string full = RepoPath() + p;
            std::error_code ec;
            fs::remove(fs::u8path(full), ec);
        } else {
            tracked.push_back(p);
        }
    }
    if (index) {
        if (indexDirty) Check(git_index_write(index), "写入暂存区失败");
        git_index_free(index);
    }
    if (!tracked.empty()) {
        git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
        co.checkout_strategy = GIT_CHECKOUT_FORCE | GIT_CHECKOUT_RECREATE_MISSING;
        std::vector<char*> raw;
        raw.reserve(tracked.size());
        for (const auto& p : tracked) raw.push_back(const_cast<char*>(p.c_str()));
        co.paths.strings = raw.data();
        co.paths.count = raw.size();
        Check(git_checkout_head(repo, &co), "撤销修改失败");
    }
}

nlohmann::json Engine::Commit(const std::string& summary, const std::string& body) {
    git_repository* repo = Repo(repo_);
    if (summary.empty()) Fail("提交信息不能为空");

    std::string message = summary;
    if (!body.empty()) message += "\n\n" + body;

    git_index* index = nullptr;
    Check(git_repository_index(&index, repo), "读取暂存区失败");
    if (git_index_has_conflicts(index)) {
        git_index_free(index);
        Fail("暂存区存在未解决的冲突，无法提交");
    }
    git_oid tree_oid;
    Check(git_index_write_tree_to(&tree_oid, index, repo), "写入文件树失败");
    Check(git_index_write(index), "写入暂存区失败");
    git_index_free(index);

    git_tree* tree = nullptr;
    Check(git_tree_lookup(&tree, repo, &tree_oid), "读取文件树失败");

    git_signature* sig = nullptr;
    int sigErr = git_signature_default(&sig, repo);
    if (sigErr < 0) {
        if (tree) git_tree_free(tree);
        Fail("尚未配置提交者信息，请先设置 user.name 与 user.email");
    }

    git_commit* parent = nullptr;
    git_reference* head = nullptr;
    if (git_repository_head(&head, repo) == 0) {
        git_reference_peel((git_object**)&parent, head, GIT_OBJECT_COMMIT);
        git_reference_free(head);
    }

    const git_commit* parents[1] = {parent};
    git_oid commit_oid;
    int err = git_commit_create(&commit_oid, repo, "HEAD", sig, sig, nullptr, message.c_str(), tree,
                               parent ? 1 : 0, parent ? parents : nullptr);
    if (parent) git_commit_free(parent);
    git_tree_free(tree);
    git_signature_free(sig);
    Check(err, "提交失败");

    nlohmann::json out;
    out["hash"] = OidShort(&commit_oid);
    out["summary"] = summary;
    return out;
}

nlohmann::json Engine::Branches() {
    git_repository* repo = Repo(repo_);
    nlohmann::json list = nlohmann::json::array();
    git_branch_iterator* it = nullptr;
    Check(git_branch_iterator_new(&it, repo, GIT_BRANCH_LOCAL), "读取分支失败");
    git_reference* ref = nullptr;
    git_branch_t type;
    while (git_branch_next(&ref, &type, it) == 0) {
        nlohmann::json item;
        item["name"] = git_reference_shorthand(ref);
        item["isHead"] = git_branch_is_head(ref) == 1;
        item["target"] = git_reference_target(ref) ? OidShort(git_reference_target(ref)) : "";
        list.push_back(item);
        git_reference_free(ref);
    }
    git_branch_iterator_free(it);

    nlohmann::json out;
    out["current"] = HeadBranchName(repo);
    out["list"] = list;
    return out;
}

void Engine::CreateBranch(const std::string& name, bool checkout) {
    git_repository* repo = Repo(repo_);
    if (name.empty()) Fail("分支名不能为空");
    git_reference* head = nullptr;
    if (git_repository_head(&head, repo) != 0) Fail("当前仓库还没有任何提交，无法创建分支");
    git_commit* commit = nullptr;
    Check(git_reference_peel((git_object**)&commit, head, GIT_OBJECT_COMMIT), "读取当前提交失败");
    git_reference* branch = nullptr;
    int err = git_branch_create(&branch, repo, name.c_str(), commit, 0);
    git_commit_free(commit);
    git_reference_free(head);
    if (err < 0) {
        const git_error* e = git_error_last();
        Fail("创建分支失败" + std::string(e && e->message ? "：" + std::string(e->message) : ""));
    }
    std::string refname = git_reference_name(branch);
    git_reference_free(branch);
    if (checkout) {
        Check(git_repository_set_head(repo, refname.c_str()), "切换分支失败");
        git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
        co.checkout_strategy = GIT_CHECKOUT_SAFE | GIT_CHECKOUT_RECREATE_MISSING;
        Check(git_checkout_head(repo, &co), "更新工作区失败");
    }
}

void Engine::Checkout(const std::string& name) {
    git_repository* repo = Repo(repo_);
    std::string refname = "refs/heads/" + name;
    git_reference* ref = nullptr;
    Check(git_reference_lookup(&ref, repo, refname.c_str()), "分支不存在：" + name);
    git_reference_free(ref);
    Check(git_repository_set_head(repo, refname.c_str()), "切换分支失败");
    git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
    co.checkout_strategy = GIT_CHECKOUT_SAFE | GIT_CHECKOUT_RECREATE_MISSING;
    int err = git_checkout_head(repo, &co);
    if (err < 0) {
        const git_error* e = git_error_last();
        Fail("切换到 " + name + " 失败" + (e && e->message ? std::string("：") + e->message : ""));
    }
}

nlohmann::json Engine::Log(int limit, int skip) {
    git_repository* repo = Repo(repo_);
    nlohmann::json list = nlohmann::json::array();
    git_revwalk* walk = nullptr;
    Check(git_revwalk_new(&walk, repo), "读取提交历史失败");
    git_revwalk_sorting(walk, GIT_SORT_TIME);
    if (git_revwalk_push_head(walk) < 0) {
        git_revwalk_free(walk);
        return list; // 空仓库
    }
    git_oid oid;
    int index = 0;
    while (git_revwalk_next(&oid, walk) == 0) {
        if (index < skip) {
            ++index;
            continue;
        }
        if ((int)list.size() >= limit) break;
        git_commit* commit = nullptr;
        if (git_commit_lookup(&commit, repo, &oid) != 0) continue;
        const git_signature* author = git_commit_author(commit);
        nlohmann::json item;
        item["hash"] = OidShort(&oid);
        item["fullHash"] = git_oid_tostr_s(&oid);
        item["summary"] = SafeUtf8(git_commit_summary(commit));
        item["author"] = SafeUtf8(author ? author->name : nullptr);
        item["email"] = SafeUtf8(author ? author->email : nullptr);
        item["time"] = author ? (long long)author->when.time : 0;
        item["offset"] = author ? author->when.offset : 0;
        item["parents"] = (int)git_commit_parentcount(commit);
        list.push_back(item);
        git_commit_free(commit);
        ++index;
    }
    git_revwalk_free(walk);
    return list;
}

nlohmann::json Engine::CommitDetail(const std::string& rev) {
    git_repository* repo = Repo(repo_);
    git_object* obj = nullptr;
    Check(git_revparse_single(&obj, repo, rev.c_str()), "找不到该提交");
    git_commit* commit = nullptr;
    Check(git_object_peel((git_object**)&commit, obj, GIT_OBJECT_COMMIT), "该对象不是提交");
    git_object_free(obj);

    nlohmann::json out;
    const git_signature* author = git_commit_author(commit);
    out["hash"] = OidShort(git_commit_id(commit));
    out["fullHash"] = git_oid_tostr_s(git_commit_id(commit));
    out["summary"] = SafeUtf8(git_commit_summary(commit));
    out["message"] = SafeUtf8(git_commit_message(commit));
    out["author"] = SafeUtf8(author ? author->name : nullptr);
    out["email"] = SafeUtf8(author ? author->email : nullptr);
    out["time"] = author ? (long long)author->when.time : 0;

    git_tree* tree = nullptr;
    git_commit_tree(&tree, commit);
    git_tree* parentTree = nullptr;
    if (git_commit_parentcount(commit) > 0) {
        git_commit* parent = nullptr;
        if (git_commit_parent(&parent, commit, 0) == 0) {
            git_commit_tree(&parentTree, parent);
            git_commit_free(parent);
        }
    }
    git_diff* diff = nullptr;
    Check(git_diff_tree_to_tree(&diff, repo, parentTree, tree, nullptr), "生成提交差异失败");

    nlohmann::json files = nlohmann::json::array();
    size_t count = git_diff_num_deltas(diff);
    for (size_t i = 0; i < count; ++i) {
        const git_diff_delta* d = git_diff_get_delta(diff, i);
        nlohmann::json f;
        std::string path = d->new_file.path ? d->new_file.path : "";
        if (path.empty() && d->old_file.path) path = d->old_file.path;
        f["path"] = path;
        f["status"] = StatusName(d->status);
        git_patch* patch = nullptr;
        if (git_patch_from_diff(&patch, diff, i) == 0 && patch) {
            git_buf buf = GIT_BUF_INIT;
            if (git_patch_to_buf(&buf, patch) == 0) f["patch"] = buf.ptr ? buf.ptr : "";
            git_buf_dispose(&buf);
            git_patch_free(patch);
        }
        files.push_back(f);
    }
    git_diff_free(diff);
    if (parentTree) git_tree_free(parentTree);
    if (tree) git_tree_free(tree);
    git_commit_free(commit);
    out["files"] = files;
    return out;
}

nlohmann::json Engine::Fetch() {
    git_repository* repo = Repo(repo_);
    std::string name = DefaultRemoteName(repo);
    if (name.empty()) Fail("当前仓库没有配置远程地址");
    git_remote* remote = nullptr;
    Check(git_remote_lookup(&remote, repo, name.c_str()), "读取远程配置失败");
    RemoteCtx ctx{user_, token_};
    git_fetch_options opts = GIT_FETCH_OPTIONS_INIT;
    opts.callbacks.credentials = CredentialCallback;
    opts.callbacks.payload = &ctx;
    opts.prune = GIT_FETCH_PRUNE_UNSPECIFIED;
    int err = git_remote_fetch(remote, nullptr, &opts, nullptr);
    git_remote_free(remote);
    if (err < 0) {
        const git_error* e = git_error_last();
        Fail("抓取失败" + std::string(e && e->message ? "：" + std::string(e->message) : ""));
    }
    nlohmann::json out;
    out["remote"] = name;
    return out;
}

nlohmann::json Engine::Pull() {
    git_repository* repo = Repo(repo_);

    // 本地有未提交的更改时不做硬更新，避免覆盖用户工作区；未跟踪文件不算
    nlohmann::json current = Status();
    bool dirty = !current["staged"].empty();
    for (const auto& item : current["unstaged"]) {
        if (item.value("status", "") != "new") dirty = true;
    }
    if (dirty) {
        Fail("本地存在未提交的更改，请先提交或撤销后再拉取，避免覆盖工作区内容");
    }

    std::string remoteName = DefaultRemoteName(repo);
    if (remoteName.empty()) Fail("当前仓库没有配置远程地址");
    std::string branch = HeadBranchName(repo);
    if (branch.empty()) Fail("当前处于游离 HEAD 状态，无法拉取");

    Fetch();

    std::string upstreamRef = "refs/remotes/" + remoteName + "/" + branch;
    git_reference* up = nullptr;
    if (git_reference_lookup(&up, repo, upstreamRef.c_str()) != 0) {
        Fail("远程分支 " + remoteName + "/" + branch + " 不存在");
    }
    git_oid target;
    git_reference_name_to_id(&target, repo, upstreamRef.c_str());
    git_reference_free(up);

    git_annotated_commit* annotated = nullptr;
    Check(git_annotated_commit_lookup(&annotated, repo, &target), "解析远程提交失败");
    git_merge_analysis_t analysis;
    git_merge_preference_t preference;
    const git_annotated_commit* heads[1] = {annotated};
    Check(git_merge_analysis(&analysis, &preference, repo, heads, 1), "分析合并方式失败");

    nlohmann::json out;
    if (analysis & GIT_MERGE_ANALYSIS_UP_TO_DATE) {
        git_annotated_commit_free(annotated);
        out["result"] = "up-to-date";
        return out;
    }

    if (analysis & GIT_MERGE_ANALYSIS_FASTFORWARD) {
        git_reference* head = nullptr;
        Check(git_repository_head(&head, repo), "读取当前分支失败");
        git_reference* updated = nullptr;
        Check(git_reference_set_target(&updated, head, &target, "pull: fast-forward"), "更新分支失败");
        git_reference_free(updated);
        git_reference_free(head);
        git_object* commit = nullptr;
        Check(git_revparse_single(&commit, repo, git_oid_tostr_s(&target)), "读取远程提交失败");
        Check(git_reset(repo, commit, GIT_RESET_HARD, nullptr), "更新工作区失败");
        git_object_free(commit);
        git_annotated_commit_free(annotated);
        out["result"] = "fast-forward";
        return out;
    }

    // 需要合并
    git_merge_options mergeOpts = GIT_MERGE_OPTIONS_INIT;
    git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
    co.checkout_strategy = GIT_CHECKOUT_SAFE;
    int err = git_merge(repo, heads, 1, &mergeOpts, &co);
    if (err < 0) {
        git_annotated_commit_free(annotated);
        const git_error* e = git_error_last();
        Fail("合并失败" + std::string(e && e->message ? "：" + std::string(e->message) : ""));
    }

    git_index* index = nullptr;
    Check(git_repository_index(&index, repo), "读取暂存区失败");
    if (git_index_has_conflicts(index)) {
        git_index_free(index);
        git_annotated_commit_free(annotated);
        Fail("自动合并出现冲突，请手动解决冲突后提交");
    }
    git_oid treeOid;
    Check(git_index_write_tree(&treeOid, index), "写入文件树失败");
    git_index_free(index);
    git_tree* tree = nullptr;
    Check(git_tree_lookup(&tree, repo, &treeOid), "读取文件树失败");

    git_signature* sig = nullptr;
    if (git_signature_default(&sig, repo) < 0) {
        git_tree_free(tree);
        git_annotated_commit_free(annotated);
        Fail("尚未配置提交者信息，请先设置 user.name 与 user.email");
    }

    std::vector<const git_commit*> parents;
    git_reference* headRef = nullptr;
    if (git_repository_head(&headRef, repo) == 0) {
        git_commit* c = nullptr;
        if (git_reference_peel((git_object**)&c, headRef, GIT_OBJECT_COMMIT) == 0) parents.push_back(c);
        git_reference_free(headRef);
    }
    MergeCollectCtx mergeCtx{repo, &parents};
    git_repository_mergehead_foreach(repo, MergeHeadCallback, &mergeCtx);

    git_oid commitOid;
    std::string msg = "合并远程分支 " + remoteName + "/" + branch;
    err = git_commit_create(&commitOid, repo, "HEAD", sig, sig, nullptr, msg.c_str(), tree,
                            parents.size(), parents.empty() ? nullptr : parents.data());
    for (auto* c : parents) if (c) git_commit_free(const_cast<git_commit*>(c));
    git_tree_free(tree);
    git_signature_free(sig);
    git_annotated_commit_free(annotated);
    Check(err, "创建合并提交失败");
    git_repository_state_cleanup(repo);

    out["result"] = "merged";
    return out;
}

nlohmann::json Engine::Push() {
    git_repository* repo = Repo(repo_);
    std::string remoteName = DefaultRemoteName(repo);
    if (remoteName.empty()) Fail("当前仓库没有配置远程地址");
    std::string branch = HeadBranchName(repo);
    if (branch.empty()) Fail("当前处于游离 HEAD 状态，无法推送");

    std::string remoteBranch = branch;
    bool hadUpstream = false;
    git_reference* head = nullptr;
    if (git_repository_head(&head, repo) == 0) {
        git_reference* up = nullptr;
        if (git_branch_upstream(&up, head) == 0) {
            hadUpstream = true;
            std::string upName = git_reference_shorthand(up); // origin/main
            size_t slash = upName.find('/');
            if (slash != std::string::npos) remoteBranch = upName.substr(slash + 1);
            git_reference_free(up);
        }
        git_reference_free(head);
    }

    git_remote* remote = nullptr;
    Check(git_remote_lookup(&remote, repo, remoteName.c_str()), "读取远程配置失败");
    std::string refspec = "refs/heads/" + branch + ":refs/heads/" + remoteBranch;
    char* specs[1] = {const_cast<char*>(refspec.c_str())};
    git_strarray arr{specs, 1};

    RemoteCtx ctx{user_, token_};
    git_push_options opts = GIT_PUSH_OPTIONS_INIT;
    opts.callbacks.credentials = CredentialCallback;
    opts.callbacks.payload = &ctx;
    int err = git_remote_push(remote, &arr, &opts);
    git_remote_free(remote);
    if (err < 0) {
        const git_error* e = git_error_last();
        Fail("推送失败" + std::string(e && e->message ? "：" + std::string(e->message) : ""));
    }

    if (!hadUpstream && remoteBranch == branch) {
        git_reference* headRef = nullptr;
        if (git_repository_head(&headRef, repo) == 0) {
            std::string upstreamName = remoteName + "/" + remoteBranch;
            git_branch_set_upstream(headRef, upstreamName.c_str());
            git_reference_free(headRef);
        }
    }

    nlohmann::json out;
    out["branch"] = branch;
    out["remote"] = remoteName;
    return out;
}

nlohmann::json Engine::UserConfig() {
    git_repository* repo = Repo(repo_);
    git_config* cfg = nullptr;
    Check(git_repository_config(&cfg, repo), "读取配置失败");
    const char* name = nullptr;
    const char* email = nullptr;
    git_config_get_string(&name, cfg, "user.name");
    git_config_get_string(&email, cfg, "user.email");
    nlohmann::json out;
    out["name"] = name ? name : "";
    out["email"] = email ? email : "";
    git_config_free(cfg);
    return out;
}

void Engine::SetUserConfig(const std::string& name, const std::string& email) {
    git_repository* repo = Repo(repo_);
    git_config* cfg = nullptr;
    Check(git_repository_config(&cfg, repo), "读取配置失败");
    if (!name.empty()) Check(git_config_set_string(cfg, "user.name", name.c_str()), "保存配置失败");
    if (!email.empty()) Check(git_config_set_string(cfg, "user.email", email.c_str()), "保存配置失败");
    git_config_free(cfg);
}

} // namespace gitforge
