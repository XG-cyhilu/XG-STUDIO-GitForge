# GitForge —— 面向中文用户的 Git 图形化客户端

GitForge 是一款使用 **C++ + WebView2** 开发的桌面 Git 客户端，界面全中文，功能对齐 GitHub Desktop 的核心体验，但更轻量、更贴近中文使用习惯。

整个程序只有一份 C++ 可执行文件，Git 操作由 libgit2 直接完成，**不依赖系统中安装的 Git**；界面是原生 HTML/CSS/JS，不引入任何前端框架。

## 功能

- **仓库管理**：打开本地仓库、初始化新仓库、克隆远程仓库、最近打开列表
- **变更与暂存**：未暂存 / 已暂存分区展示，勾选即暂存，支持全部暂存、全部取消
- **差异对比**：行级高亮，新增绿色、删除红色、块头蓝色，带行号
- **提交**：摘要 + 详细描述，Ctrl+Enter 快捷提交，提交前自动校验身份配置
- **提交历史**：作者、时间、短哈希；点开可看完整提交信息与逐文件差异
- **分支**：分支列表、切换、新建并切换
- **远程协作**：抓取 / 拉取（快进与合并）/ 推送，GitHub 用户名 + Personal Access Token 认证
- **撤销更改**：已跟踪文件还原，新增文件删除（会二次确认）

## 技术架构

```
┌─────────────────────────────────────────────┐
│  C++ 后端（backend/）                        │
│  ├─ main.cpp        Win32 窗口 + WebView2 宿主 │
│  ├─ bridge.cpp      JS ↔ C++ 消息桥（JSON）   │
│  └─ git_engine.cpp  libgit2 封装（Git 操作）  │
├─────────────────────────────────────────────┤
│  前端（frontend/）                            │
│  ├─ index.html      界面结构（原生 HTML）     │
│  ├─ css/style.css   Fluent 2 样式             │
│  └─ js/app.js       交互逻辑（原生 JS）       │
├─────────────────────────────────────────────┤
│  依赖                                         │
│  ├─ libgit2 v1.9.1  Git 核心库（静态链接）    │
│  ├─ WebView2 SDK    渲染引擎（Edge 内核）     │
│  └─ nlohmann/json   单头文件 JSON 库          │
└─────────────────────────────────────────────┘
```

- **GUI**：WebView2（Windows 自带 Edge 内核，无需打包浏览器）
- **Git 操作**：libgit2（C 实现，静态链接进 exe，无外部 Git 依赖）
- **通信**：前端 `window.chrome.webview.postMessage(JSON)` → 后端分发 → `PostWebMessageAsJson` 回传
- **界面规范**：Microsoft Fluent 2（Segoe UI Variable、8px 圆角、亚克力工具栏、亮暗双主题跟随系统）

## 构建

### 环境要求

- Windows 10/11 x64
- Visual Studio 2022（含「使用 C++ 的桌面开发」工作负载）
- Windows SDK 10.0.26100+
- CMake 3.21+（VS 自带版本即可）
- WebView2 运行时（Windows 11 自带，Windows 10 需安装）

### 一键构建

```powershell
.\build.ps1
```

脚本会自动下载 nlohmann/json、WebView2 SDK（NuGet 最新稳定版）和 libgit2 v1.9.1 源码（国内可用镜像优先），然后调用 VS 2022 生成器编译，产物在 `build\out\GitForge.exe`，前端资源同步复制到 `build\out\frontend`。

```powershell
.\build.ps1 -Clean   # 清空 build 重新构建
.\build.ps1 -Deps    # 只下载依赖，不编译
```

> 本机 VS2022 与 Windows SDK 分别安装在 `D:\VisualStudio\2022` 与 `D:\Windows Kits\10`；若路径不同，修改 `build.ps1` 顶部的 `$vsPath` 变量。

### 手动构建

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
```

## 使用

1. 启动 `build\out\GitForge.exe`
2. 首次使用先点左下「设置」，填写提交身份（用户名 / 邮箱），私有仓库再填 GitHub 用户名与 Token
3. 「打开仓库」选择已有 Git 目录，或「克隆仓库」输入 https 地址
4. 在「变更」页勾选文件暂存，填写摘要后点「提交到 xxx」
5. 顶栏「抓取 / 拉取 / 推送」完成远程同步；点分支胶囊切换或新建分支

也可以带仓库路径启动，直接进入指定仓库：

```powershell
.\build\out\GitForge.exe D:\Projects\my-repo
```

外部修改（编辑器保存、命令行提交）后，窗口重新获得焦点或每隔几秒会自动刷新变更列表。

## 开发自检

`tools/selftest.cpp` 编译出控制台程序 `build\out\GitForgeTest.exe`，用于脱离界面验证 libgit2 封装：

```powershell
build\out\GitForgeTest.exe <仓库目录>                    # 查看状态
build\out\GitForgeTest.exe <仓库目录> src/file.cpp        # 暂存指定文件
build\out\GitForgeTest.exe <仓库目录> --log               # 打印提交历史
build\out\GitForgeTest.exe <仓库目录> --commit "摘要"      # 提交已暂存内容
build\out\GitForgeTest.exe <仓库目录> --sync fetch|pull|push
```

> 提交摘要经命令行传入时请使用 ASCII 字符；中文参数在部分控制台编码下会乱码，这是测试工具的限制，不影响客户端界面。

## 本机数据

- 最近仓库、GitHub Token、默认身份：`%APPDATA%\GitForge\state.json`
- WebView2 缓存：程序目录下 `WebView2Data\`

Token 以明文保存在本机用户目录，仅用于本机 Git 认证，不会上传到任何服务器。

## 目录结构

```
GitForge/
├── backend/            C++ 后端源码
│   ├── main.cpp        Win32 + WebView2 宿主
│   ├── bridge.h/.cpp   JSON 消息桥
│   └── git_engine.h/.cpp  libgit2 封装
├── frontend/           原生 HTML/CSS/JS 界面
├── tools/selftest.cpp  引擎自检工具（GitForgeTest）
├── third_party/        依赖（构建脚本自动下载，不入库）
├── CMakeLists.txt      构建配置
├── build.ps1           一键构建脚本
└── LICENSE             GPL-3.0
```

## 已知限制

- 仅支持 https 协议的远程仓库（SSH 需自行配置密钥，当前版本未接入）
- 拉取遇到真实冲突时不会自动解决，会提示手动处理
- 大仓库首次克隆期间界面会显示忙碌状态，暂不支持进度百分比
- 仅提供 Windows x64 版本

## 许可证

GPL-3.0，详见 `LICENSE`。
