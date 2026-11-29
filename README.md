# GitForge —— 面向中文用户的 Git 图形化客户端

GitForge 是一款使用 **C++ + WebView2** 开发的桌面 Git 客户端，界面完全中文，功能对齐 GitHub Desktop 的核心体验，但更轻量、更贴合中文使用习惯。

## 功能特性

- **仓库管理**：克隆远程仓库、打开本地仓库、初始化新仓库、最近仓库列表
- **核心提交流**：查看变更、暂存 / 取消暂存文件、编写提交信息并提交
- **差异对比**：行级高亮 diff（新增绿色 / 删除红色 / 上下文灰色）
- **分支管理**：列出分支、创建分支、切换分支
- **提交历史**：查看提交日志（作者、时间、短哈希）
- **远程协作**：拉取 / 推送 / 抓取，配置 GitHub 账号（用户名 + Personal Access Token）

## 技术架构

```
┌─────────────────────────────────────────────┐
│  C++ 后端（backend/）                        │
│  ├─ main.cpp        Win32 窗口 + WebView2 宿主 │
│  ├─ bridge.cpp      JS ↔ C++ 消息桥（JSON）   │
│  └─ git_engine.cpp  libgit2 封装（Git 操作）  │
├─────────────────────────────────────────────┤
│  前端（frontend/）                            │
│  ├─ index.html      界面结构（Vue 3）         │
│  ├─ css/style.css   样式                      │
│  └─ js/app.js       交互逻辑                  │
├─────────────────────────────────────────────┤
│  依赖                                         │
│  ├─ libgit2 v1.9.1  Git 核心库（静态链接）    │
│  └─ WebView2 SDK    渲染引擎（Edge 内核）     │
└─────────────────────────────────────────────┘
```

- **GUI**：WebView2（Windows 自带 Edge 内核，无需额外打包浏览器）
- **Git 操作**：libgit2（C 语言实现，无外部 Git 依赖）
- **通信**：前端通过 `window.chrome.webview.postMessage(JSON)` 调用后端，后端通过 libgit2 执行操作并回传结果

## 构建方法

### 环境要求

- Windows 10/11
- Visual Studio 2022（含 C++ 桌面开发工作负载）
- Windows SDK 10.0.26100+
- WebView2 运行时（Windows 11 自带，Windows 10 需安装）

### 构建步骤

在 PowerShell 中执行：

```powershell
.\build.ps1
```

脚本会自动下载 libgit2 与 WebView2 SDK 依赖（首次运行需要联网），定位 VS2022 与 Windows SDK，使用 Ninja + MSVC 完成配置与编译，产物输出到 `build\out\GitForge.exe`。

> 提示：本机 VS2022 与 Windows SDK 分别安装在 `D:\VisualStudio\2022` 与 `D:\Windows Kits\10`；若你的安装路径不同，请修改 `build.ps1` 顶部的路径变量。

### 手动构建

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
```

## 使用说明

1. 启动 `GitForge.exe`
2. 首次使用：点击「克隆仓库」输入远程地址，或「打开本地仓库」选择已有 Git 目录
3. 在「变更」页勾选文件暂存，填写提交信息后提交
4. 在「远程」页配置 GitHub 用户名与 Token（私有仓库推送/拉取需要）

## 目录结构

```
GitForge/
├── backend/            C++ 后端源码
├── frontend/           前端界面（HTML/CSS/JS/Vue）
├── third_party/        第三方依赖（libgit2、WebView2 SDK）
├── CMakeLists.txt      CMake 构建配置
├── build.ps1           一键构建脚本
└── LICENSE
```
