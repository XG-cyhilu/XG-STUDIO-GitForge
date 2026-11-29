#include "git_engine.h"

#include <windows.h>
#include <vector>
#include <cstdio>
#include <sstream>

#include "git2.h"

namespace gitforge {

std::string GitEngine::baseDir;
Credentials g_credentials;

// ===========================================================================
// 辅助
// ===========================================================================

static nlohmann::json ok() {
    nlohmann::json j;
    j["ok"] = true;
    return j;
}

static nlohmann::json fail(const std::string& msg) {
    nlohmann::json j;
    j["ok"] = false;
    j["error"] = msg;
    return j;
}

static nlohmann::json fail(const git_error* e) {
    return fail(e && e->message ? e->message : "未知 git 错误");
}

static std::string utf8(const std::string& s) { return s; }

// 认证回调：使用 GitHub 用户名 + Token
static int cred_cb(git_credential** out, const char* url, const char* username_from_url, unsigned int allowed_types, void* payload) {
    (void)url; (void)username_from_url; (void)payload;
    if (allowed_types & GIT_CREDENTIAL_USERPASS_PLAINTEXT) {
        const std::string& user = g_credentials.username;
        const std::string& token = g_credentials.token;
        if (token.empty()) return GIT_EAUTH; // 无凭据
        return git_credential_userpass_plaintext_new(out, user.empty() ? "git" : user.c_str(), token.c_str());
    }
    return GIT_EAUTH;
}

static int callbacks_init(git_remote_callbacks& cb) {
    git_remote_init_callbacks(&cb, GIT_REMOTE_CALLBACKS_VERSION);
    cb.credentials = cred_cb;
    return 0;
}

// 打开仓库；失败返回 nullptr 并设置 err
static git_repository* open_repo(const std::string& path, std::string& err) {
    git_repository* repo = nullptr;
    int rc = git_repository_open(&repo, path.c_str());
    if (rc != 0) {
        const git_error* e = git_error_last();
        err = e && e->message ? e->message : "无法打开仓库";
        return nullptr;
    }
    return repo;
}

// 获取仓库索引（v1.9 出参风格，索引归仓库所有，勿单独释放）
static git_index* get_index(git_repository* repo) {
    git_index* idx = nullptr;
    if (git_repository_index(&idx, repo) != 0) return nullptr;
    return idx;
}

// ===========================================================================
// 仓库
// ===========================================================================

nlohmann::json GitEngine::openRepo(const std::string& path) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    nlohmann::json j = ok();
    j["path"] = path;

    // HEAD 分支名
    git_reference* head = nullptr;
    if (git_repository_head(&head, repo) == 0) {
        const char* name = nullptr;
        git_branch_name(&name, head);
        j["head"] = name ? utf8(name) : "";
        git_reference_free(head);
    } else {
        j["head"] = "";
    }

    git_repository_free(repo);

    // 顺带返回状态与远程
    nlohmann::json st = status(path);
    j["status"] = st["files"].is_array() ? st["files"] : nlohmann::json::array();
    nlohmann::json rm = remotes(path);
    j["remotes"] = rm["remotes"].is_array() ? rm["remotes"] : nlohmann::json::array();
    return j;
}

nlohmann::json GitEngine::initRepo(const std::string& path) {
    git_repository* repo = nullptr;
    int rc = git_repository_init(&repo, path.c_str(), 0);
    if (rc != 0) return fail(git_error_last());
    git_repository_free(repo);
    nlohmann::json j = ok();
    j["path"] = path;
    return j;
}

nlohmann::json GitEngine::cloneRepo(const std::string& url, const std::string& path) {
    git_clone_options opts = GIT_CLONE_OPTIONS_INIT;
    opts.checkout_opts.checkout_strategy = GIT_CHECKOUT_SAFE;
    callbacks_init(opts.fetch_opts.callbacks);

    git_repository* repo = nullptr;
    int rc = git_clone(&repo, url.c_str(), path.c_str(), &opts);
    if (rc != 0) return fail(git_error_last());
    git_repository_free(repo);

    nlohmann::json j = ok();
    j["path"] = path;
    return j;
}

// ===========================================================================
// 状态 / 变更
// ===========================================================================

static const char* status_flag_to_text(unsigned int s) {
    if (s & GIT_STATUS_INDEX_NEW) return "staged";
    if (s & GIT_STATUS_INDEX_MODIFIED) return "staged";
    if (s & GIT_STATUS_INDEX_DELETED) return "staged";
    if (s & GIT_STATUS_INDEX_RENAMED) return "staged";
    if (s & GIT_STATUS_INDEX_TYPECHANGE) return "staged";
    if (s & GIT_STATUS_WT_MODIFIED) return "modified";
    if (s & GIT_STATUS_WT_DELETED) return "deleted";
    if (s & GIT_STATUS_WT_RENAMED) return "renamed";
    if (s & GIT_STATUS_WT_TYPECHANGE) return "modified";
    if (s & GIT_STATUS_WT_NEW) return "untracked";
    return "modified";
}

nlohmann::json GitEngine::status(const std::string& path) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    git_status_options opts = GIT_STATUS_OPTIONS_INIT;
    opts.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
    opts.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS | GIT_STATUS_OPT_RENAMES_HEAD_TO_INDEX;

    git_status_list* list = nullptr;
    if (git_status_list_new(&list, repo, &opts) != 0) {
        git_repository_free(repo);
        return fail(git_error_last());
    }

    nlohmann::json files = nlohmann::json::array();
    size_t n = git_status_list_entrycount(list);
    for (size_t i = 0; i < n; i++) {
        const git_status_entry* e = git_status_byindex(list, i);
        if (!e) continue;
        nlohmann::json f;
        f["status"] = status_flag_to_text(e->status);
        f["staged"] = (e->status & GIT_STATUS_INDEX_NEW || e->status & GIT_STATUS_INDEX_MODIFIED ||
                       e->status & GIT_STATUS_INDEX_DELETED || e->status & GIT_STATUS_INDEX_RENAMED ||
                       e->status & GIT_STATUS_INDEX_TYPECHANGE);

        const char* p = nullptr;
        const git_diff_delta* wd = e->index_to_workdir;
        const git_diff_delta* hi = e->head_to_index;
        if (wd && wd->new_file.path)
            p = wd->new_file.path;
        else if (wd && wd->old_file.path)
            p = wd->old_file.path;
        else if (hi && hi->new_file.path)
            p = hi->new_file.path;
        else if (hi && hi->old_file.path)
            p = hi->old_file.path;

        if (!p) continue;
        f["path"] = utf8(p);
        files.push_back(f);
    }

    git_status_list_free(list);
    git_repository_free(repo);

    nlohmann::json j = ok();
    j["files"] = files;
    return j;
}

static int add_to_index(git_repository* repo, const std::string& file, bool stage) {
    if (stage) {
        // 暂存（含已删除文件）
        return git_index_add_bypath(get_index(repo), file.c_str());
    } else {
        // 取消暂存：把 HEAD 中的版本恢复到 index
        git_index* idx = get_index(repo);
        git_commit* head = nullptr;
        if (git_reference_name_to_id(nullptr, repo, "HEAD") != 0) {
            return git_index_remove_bypath(idx, file.c_str());
        }
        if (git_revparse_single((git_object**)&head, repo, "HEAD") != 0) {
            return git_index_remove_bypath(idx, file.c_str());
        }
        int rc = git_reset_default(repo, (git_object*)head, nullptr);
        git_commit_free(head);
        return rc;
    }
}

nlohmann::json GitEngine::stage(const std::string& path, const std::vector<std::string>& files, bool stage) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    for (auto& f : files) {
        if (add_to_index(repo, f, stage) != 0) {
            // 删除场景下 add_bypath 会失败，尝试 remove
            const git_error* e = git_error_last();
            if (stage) {
                // 如果文件已删除，add_bypath 失败，改用 remove
                if (git_index_remove_bypath(get_index(repo), f.c_str()) != 0) {
                    git_repository_free(repo);
                    return fail(e);
                }
            } else {
                git_repository_free(repo);
                return fail(e);
            }
        }
    }
    if (git_index_write(get_index(repo)) != 0) {
        nlohmann::json j = fail(git_error_last());
        git_repository_free(repo);
        return j;
    }
    git_repository_free(repo);
    return ok();
}

nlohmann::json GitEngine::stageAll(const std::string& path, bool stage) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    nlohmann::json st = status(path);
    if (!st["ok"].get<bool>()) { git_repository_free(repo); return st; }
    for (auto& f : st["files"]) {
        add_to_index(repo, f["path"].get<std::string>(), stage);
    }
    git_index_write(get_index(repo));
    git_repository_free(repo);
    return ok();
}

// ===========================================================================
// 提交
// ===========================================================================

nlohmann::json GitEngine::commit(const std::string& path, const std::string& message) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    // 收集签名（优先全局/本地 config，缺省用 "未设置")
    git_signature* sig = nullptr;
    if (git_signature_default(&sig, repo) != 0) {
        sig = nullptr;
    }
    if (!sig) {
        git_signature_now(&sig, "未设置", "user@example.com");
    }

    git_oid tree_id, commit_id;
    git_tree* tree = nullptr;
    git_commit* parent = nullptr;
    git_index* idx = get_index(repo);

    if (git_index_write_tree(&tree_id, idx) != 0 ||
        git_tree_lookup(&tree, repo, &tree_id) != 0) {
        nlohmann::json j = fail(git_error_last());
        git_repository_free(repo);
        git_signature_free(sig);
        return j;
    }

    git_reference* head = nullptr;
    size_t parent_count = 0;
    if (git_repository_head(&head, repo) == 0) {
        git_commit_lookup(&parent, repo, git_reference_target(head));
        parent_count = 1;
        git_reference_free(head);
    }

    const git_commit* parents[1] = { parent };
    int rc = git_commit_create(&commit_id, repo, "HEAD", sig, sig, "UTF-8",
        message.c_str(), tree, parent_count, parent_count ? parents : nullptr);

    git_tree_free(tree);
    if (parent) git_commit_free(parent);
    git_signature_free(sig);
    git_repository_free(repo);

    if (rc != 0) return fail(git_error_last());
    return ok();
}

nlohmann::json GitEngine::log(const std::string& path, int count, int skip) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    git_revwalk* walk = nullptr;
    if (git_revwalk_new(&walk, repo) != 0 || git_revwalk_push_head(walk) != 0) {
        git_repository_free(repo);
        return fail(git_error_last());
    }
    git_revwalk_sorting(walk, GIT_SORT_TOPOLOGICAL | GIT_SORT_TIME);

    nlohmann::json commits = nlohmann::json::array();
    git_oid oid;
    int skipped = 0;
    while (git_revwalk_next(&oid, walk) == 0) {
        if (skipped < skip) { skipped++; continue; }
        if ((int)commits.size() >= count) break;

        git_commit* c = nullptr;
        if (git_commit_lookup(&c, repo, &oid) != 0) continue;

        nlohmann::json item;
        char sha[GIT_OID_HEXSZ + 1] = {0};
        git_oid_fmt(sha, &oid);
        item["sha"] = std::string(sha, GIT_OID_HEXSZ);
        item["short_sha"] = std::string(sha, 7);
        item["message"] = utf8(git_commit_message(c));
        const git_signature* a = git_commit_author(c);
        item["author"] = a && a->name ? utf8(a->name) : "";
        item["email"] = a && a->email ? utf8(a->email) : "";
        item["time"] = a ? (long long)a->when.time : 0;
        commits.push_back(item);
        git_commit_free(c);
    }

    git_revwalk_free(walk);
    git_repository_free(repo);

    nlohmann::json j = ok();
    j["commits"] = commits;
    return j;
}

// ===========================================================================
// diff
// ===========================================================================

nlohmann::json GitEngine::diff(const std::string& path, const std::string& file, bool staged) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    git_diff_options opts = GIT_DIFF_OPTIONS_INIT;
    opts.context_lines = 3;
    if (!file.empty()) {
        char* pathspec[1];
        pathspec[0] = const_cast<char*>(file.c_str());
        opts.pathspec.strings = pathspec;
        opts.pathspec.count = 1;
    }

    git_diff* d = nullptr;
    int rc;
    if (staged) {
        // HEAD vs index
        git_tree* head_tree = nullptr;
        git_object* head_obj = nullptr;
        if (git_revparse_single(&head_obj, repo, "HEAD^{tree}") == 0) {
            git_tree_lookup(&head_tree, repo, git_object_id(head_obj));
            git_object_free(head_obj);
        }
        rc = git_diff_tree_to_index(&d, repo, head_tree, get_index(repo), &opts);
        if (head_tree) git_tree_free(head_tree);
    } else {
        rc = git_diff_index_to_workdir(&d, repo, get_index(repo), &opts);
    }

    if (rc != 0) {
        git_repository_free(repo);
        return fail(git_error_last());
    }

    git_buf buf = GIT_BUF_INIT;
    git_diff_to_buf(&buf, d, GIT_DIFF_FORMAT_PATCH);

    git_diff_free(d);
    git_repository_free(repo);

    nlohmann::json j = ok();
    j["patch"] = buf.ptr ? std::string(buf.ptr, buf.size) : "";
    git_buf_dispose(&buf);
    return j;
}

// ===========================================================================
// 分支
// ===========================================================================

nlohmann::json GitEngine::branches(const std::string& path) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    git_branch_iterator* it = nullptr;
    if (git_branch_iterator_new(&it, repo, GIT_BRANCH_LOCAL) != 0) {
        git_repository_free(repo);
        return fail(git_error_last());
    }

    nlohmann::json list = nlohmann::json::array();
    git_reference* ref = nullptr;
    git_branch_t type;
    while (git_branch_next(&ref, &type, it) == 0) {
        const char* name = nullptr;
        git_branch_name(&name, ref);
        nlohmann::json b;
        b["name"] = name ? utf8(name) : "";
        b["is_head"] = git_branch_is_head(ref) == 1;
        list.push_back(b);
    }
    git_branch_iterator_free(it);
    git_repository_free(repo);

    nlohmann::json j = ok();
    j["branches"] = list;
    return j;
}

nlohmann::json GitEngine::createBranch(const std::string& path, const std::string& name) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);
    git_reference* ref = nullptr;
    int rc = git_branch_create(&ref, repo, name.c_str(), nullptr, 0);
    git_repository_free(repo);
    if (rc != 0) return fail(git_error_last());
    nlohmann::json j = ok();
    j["name"] = name;
    return j;
}

nlohmann::json GitEngine::checkoutBranch(const std::string& path, const std::string& name) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    git_object* treeish = nullptr;
    if (git_revparse_single(&treeish, repo, name.c_str()) != 0) {
        git_repository_free(repo);
        return fail(git_error_last());
    }
    const git_oid* target_oid = git_object_id(treeish);
    git_checkout_options opts = GIT_CHECKOUT_OPTIONS_INIT;
    opts.checkout_strategy = GIT_CHECKOUT_SAFE;
    int rc = git_checkout_tree(repo, treeish, &opts);
    git_object_free(treeish);

    if (rc == 0) {
        // 切换到本地分支；若不存在则分离 HEAD
        git_reference* ref = nullptr;
        if (git_branch_lookup(&ref, repo, name.c_str(), GIT_BRANCH_LOCAL) == 0) {
            git_repository_set_head(repo, git_reference_name(ref));
            git_reference_free(ref);
        } else {
            git_repository_set_head_detached(repo, target_oid);
        }
    }
    git_repository_free(repo);
    if (rc != 0) return fail(git_error_last());
    return ok();
}

nlohmann::json GitEngine::currentBranch(const std::string& path) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);
    git_reference* head = nullptr;
    if (git_repository_head(&head, repo) != 0) {
        git_repository_free(repo);
        nlohmann::json j = ok();
        j["branch"] = "";
        return j;
    }
    const char* name = nullptr;
    git_branch_name(&name, head);
    nlohmann::json j = ok();
    j["branch"] = name ? utf8(name) : "";
    git_reference_free(head);
    git_repository_free(repo);
    return j;
}

// ===========================================================================
// 远程
// ===========================================================================

nlohmann::json GitEngine::remotes(const std::string& path) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    git_strarray arr = {0};
    if (git_remote_list(&arr, repo) != 0) {
        git_repository_free(repo);
        return fail(git_error_last());
    }

    nlohmann::json list = nlohmann::json::array();
    for (size_t i = 0; i < arr.count; i++) {
        git_remote* r = nullptr;
        if (git_remote_lookup(&r, repo, arr.strings[i]) == 0) {
            nlohmann::json item;
            item["name"] = utf8(arr.strings[i]);
            item["url"] = git_remote_url(r) ? utf8(git_remote_url(r)) : "";
            list.push_back(item);
            git_remote_free(r);
        }
    }
    git_strarray_dispose(&arr);
    git_repository_free(repo);

    nlohmann::json j = ok();
    j["remotes"] = list;
    return j;
}

nlohmann::json GitEngine::addRemote(const std::string& path, const std::string& name, const std::string& url) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);
    git_remote* r = nullptr;
    int rc = git_remote_create(&r, repo, name.c_str(), url.c_str());
    git_repository_free(repo);
    if (rc != 0) return fail(git_error_last());
    return ok();
}

static nlohmann::json do_push_pull(const std::string& path, bool is_pull, bool is_fetch) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);

    git_remote* remote = nullptr;
    if (git_remote_lookup(&remote, repo, "origin") != 0) {
        git_repository_free(repo);
        return fail("未找到 origin 远程仓库");
    }

    git_remote_callbacks cb;
    callbacks_init(cb);

    int rc = 0;
    if (is_pull) {
        git_fetch_options fo = GIT_FETCH_OPTIONS_INIT;
        fo.callbacks = cb;
        rc = git_remote_fetch(remote, nullptr, &fo, "拉取");
        if (rc == 0) {
            git_annotated_commit* ac = nullptr;
            if (git_annotated_commit_from_fetchhead(&ac, repo, "origin", git_remote_url(remote), nullptr) == 0) {
                git_merge_options mo = GIT_MERGE_OPTIONS_INIT;
                git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
                co.checkout_strategy = GIT_CHECKOUT_SAFE;
                if (git_merge(repo, (const git_annotated_commit**)&ac, 1, &mo, &co) != 0) {
                    rc = -1;
                }
                git_annotated_commit_free(ac);
            }
        }
    } else if (is_fetch) {
        git_fetch_options fo = GIT_FETCH_OPTIONS_INIT;
        fo.callbacks = cb;
        rc = git_remote_fetch(remote, nullptr, &fo, "拉取");
    } else {
        // push
        git_push_options po = GIT_PUSH_OPTIONS_INIT;
        po.callbacks = cb;
        git_strarray refspecs = {0};
        git_strarray* use = nullptr;
        char* head_name = nullptr;
        git_reference* head = nullptr;
        if (git_repository_head(&head, repo) == 0) {
            git_branch_name((const char**)&head_name, head);
        }
        if (head_name) {
            std::string rs = "refs/heads/" + std::string(head_name) + ":refs/heads/" + std::string(head_name);
            char* tmp = (char*)malloc(rs.size() + 1);
            memcpy(tmp, rs.c_str(), rs.size() + 1);
            refspecs.strings = &tmp;
            refspecs.count = 1;
            use = &refspecs;
            git_reference_free(head);
        }
        rc = git_remote_push(remote, use, &po);
        if (head_name) { free(refspecs.strings[0]); }
    }

    git_remote_free(remote);
    git_repository_free(repo);
    if (rc != 0) return fail(git_error_last());
    return ok();
}

nlohmann::json GitEngine::push(const std::string& path) { return do_push_pull(path, false, false); }
nlohmann::json GitEngine::pull(const std::string& path) { return do_push_pull(path, true, false); }
nlohmann::json GitEngine::fetch(const std::string& path) { return do_push_pull(path, false, true); }

// ===========================================================================
// 配置
// ===========================================================================

nlohmann::json GitEngine::config(const std::string& path) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);
    git_config* cfg = nullptr;
    git_repository_config(&cfg, repo);

    const char* name = nullptr, * email = nullptr;
    git_config_get_string(&name, cfg, "user.name");
    git_config_get_string(&email, cfg, "user.email");

    nlohmann::json j = ok();
    j["user.name"] = name ? utf8(name) : "";
    j["user.email"] = email ? utf8(email) : "";
    git_config_free(cfg);
    git_repository_free(repo);
    return j;
}

nlohmann::json GitEngine::setConfig(const std::string& path, const std::string& key, const std::string& value) {
    std::string err;
    git_repository* repo = open_repo(path, err);
    if (!repo) return fail(err);
    git_config* cfg = nullptr;
    git_repository_config(&cfg, repo);
    int rc = git_config_set_string(cfg, key.c_str(), value.c_str());
    git_config_free(cfg);
    git_repository_free(repo);
    if (rc != 0) return fail(git_error_last());
    return ok();
}

} // namespace gitforge
