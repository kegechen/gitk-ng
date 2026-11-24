# gitk-ng

**gitk 的现代化重写**：一个快速、清晰、为日常使用打磨过的 Git 历史浏览器。在任意仓库目录里输入 `gg` 就能打开。

*A modern rewrite of gitk — a fast Git history viewer for Windows, written in C++17 / Qt 6. The UI is in Simplified Chinese.*

[![build](https://github.com/kegechen/gitk-ng/actions/workflows/build.yml/badge.svg)](https://github.com/kegechen/gitk-ng/actions/workflows/build.yml)
[![license: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

![主界面](docs/images/main.png)

gitk 的使用方式很顺手，但 Tk 界面在高分屏上发虚、字体粗糙，大仓库里也不够快。gitk-ng 保留了 gitk 的用法（命令行参数原样传给 `git log`），换上原生、清晰的 Qt 界面，并补上了日常最常用的操作。

## 功能

**浏览历史**

- 提交图：分支与合并走线，本地分支、远程分支、标签和 HEAD 都以标签形式显示在提交旁
- 未提交的修改作为“工作区”一行显示在最上方
- 提交详情：父提交、子提交可点击跳转；差异视图可忽略空白、调整上下文行数
- 并排对比：默认是 git diff 风格的统一差异，点差异栏的**并排**可切换为左旧右新的两栏布局（类似 Beyond Compare）——成对的改动行上标出具体改了哪几个字符，两栏同步横向滚动，选择和复制只在所点的一栏内；选择会被记住。合并提交的组合差异（--cc）没有“旧 / 新”两侧，不能并排
- 文件列表：点文件跳到对应差异；右键“仅显示涉及此文件的提交”即可查看单个文件的历史
- 图片对比：点图片文件（PNG、JPEG、GIF、BMP、ICO、SVG 等 Qt 能读的格式）并排显示新旧两版，可标出不同的像素；底部只显示适应大小的预览，**放大对比**（或双击图片）打开独立窗口，滚轮缩放、拖动平移，两侧同步。也可以切换为十六进制对比，其他二进制文件点开直接显示十六进制对比
- 显示范围：全部引用 / 本地分支 / 仅当前分支，可选“仅显示第一父提交”；按提交时间或拓扑排序
- 前进 / 后退（`Alt+←` / `Alt+→` 或鼠标侧键）；分支、标签有变化时自动刷新

**搜索**

- 一个搜索框同时搜提交说明（含正文）、作者、SHA 和引用名；多个关键词用空格分隔，全部命中才算匹配
- 也可以切换为按改动内容（`git log -S`）或按文件路径搜索
- 命中处在列表和差异里高亮，用 `F3` / `Shift+F3`（或 `Ctrl+G` / `Ctrl+Shift+G`）逐个跳转

![搜索](docs/images/search.png)

**分支与工作树**

- 点击顶栏的分支名打开分支切换器：模糊筛选（`fb` 可以匹配 `feature/bar`），显示领先 / 落后的提交数和最近提交时间；远程分支选中后会检出为本地跟踪分支
- `Ctrl+Enter` 只预览某个分支的历史，不切换
- 比较分支：右键某个分支 → **与当前分支比较** 或 **与其他分支比较…**（从可筛选的列表里选另一个分支）。右侧显示两个分支最新提交之间的差异（`git diff 旧 新`，文件列表、图片 / 十六进制对比照常可用），并列出各自独有的提交数；可一键交换两侧，或返回当前提交
- 新建、删除分支，获取远程更新（`git fetch --all --prune`，只更新 `origin/…` 这些远程跟踪分支）
- 更新当前分支（`git pull --rebase --autostash`）：拉取它跟踪的远程分支上的新提交（没有跟踪时取 `origin` 上的同名分支），本地未推送的提交变基到其后，未提交的修改自动贮藏、完成后恢复；变基遇到冲突时可以一键中止，回到更新前的状态
- 在同一仓库的多个工作树（`git worktree`）之间切换；分支和工作树再多，列表也是可滚动、可搜索的小窗口

![分支切换](docs/images/branches.png)

**提交操作**（提交列表右键菜单）

复制 SHA、短 SHA、提交说明；比较两个选中的提交，或与工作区、HEAD 比较；检出、在此新建分支或标签；软 / 混合 / 硬重置；拣选（cherry-pick）；还原（revert）；导出补丁。会改动仓库的操作执行前都会确认。

**外观**

- 浅色、深色、跟随系统三种主题
- 缩放：`Ctrl+加号` / `Ctrl+减号` / `Ctrl+0`，或按住 `Ctrl` 滚动滚轮（`Ctrl`+单击滚轮恢复 100%）
- 字体可配置：右上角 `⋯`（更多）菜单 → **字体…**，界面字体和等宽字体（提交图、差异、SHA）分别设置，可搜索、带实时预览；默认是微软雅黑 UI 和 Cascadia Mono（没有时用 Consolas）

![深色主题](docs/images/dark.png)

## 安装

需要 64 位 Windows 10 / 11，并已安装 [Git for Windows](https://git-scm.com/download/win)。

从 [Releases](https://github.com/kegechen/gitk-ng/releases) 下载：

- **`gitk-ng-<版本>-windows-x64-setup.exe`**：安装程序。默认只为当前用户安装、不需要管理员权限；默认把 `gg` 加入 `PATH`，可选在资源管理器的文件夹右键菜单里加上“用 gitk-ng 打开”和桌面快捷方式
- **`gitk-ng-<版本>-windows-x64.zip`**：免安装版，解压后直接运行 `gg.exe`

## 用法

```
gg                       # 打开当前目录所在的仓库
gg -C D:\src\project     # 打开指定目录的仓库
gg master..feature       # 只看 feature 上有、master 上没有的提交
gg --since=2.weeks       # 最近两周的提交
gg -- src/               # 只看涉及 src/ 的提交
```

| 选项 | 说明 |
| --- | --- |
| `-C <目录>`, `--repo=<目录>` | 打开指定目录所在的仓库（默认当前目录） |
| `--select-commit=<rev>` | 启动后选中指定提交 |
| `--new-window` | 即使该仓库已经打开，也新开一个窗口（默认会激活已有窗口） |
| `--version` | 显示版本 |
| `-h`, `--help` | 显示帮助 |

其余参数都原样传给 `git log`。

常用快捷键：

| 快捷键 | 功能 |
| --- | --- |
| `Ctrl+F` | 搜索 |
| `F3` / `Shift+F3` | 下一个 / 上一个匹配 |
| `Alt+←` / `Alt+→` | 后退 / 前进 |
| `F5` / `Ctrl+F5` | 刷新 / 清除差异缓存后重新加载 |
| `Ctrl+O` | 打开其他仓库 |
| `Ctrl+加号` / `Ctrl+减号` / `Ctrl+0` | 放大 / 缩小 / 恢复 100% |
| `Ctrl+W` | 关闭窗口 |

设置（主题、缩放、字体、窗口布局等）保存在注册表 `HKEY_CURRENT_USER\Software\gitk-ng`。要使用 `PATH` 之外的 Git，把环境变量 `GITK_NG_GIT` 设为 `git.exe` 的完整路径。

## 从源码构建

需要：

- Visual Studio 2022 或 2026（“使用 C++ 的桌面开发”工作负载，自带 CMake 和 Ninja）
- Qt 6.5.3 的 `msvc2019_64` 版本，装在 `C:\Qt` 或 `D:\Qt` 下；装在别处时把环境变量 `QTDIR` 设为 `...\6.5.3\msvc2019_64`

```
build.cmd                # 编译，生成 dist\gg.exe（已带好 Qt 和 VC 运行库，整个目录可直接拷走）
test.cmd                 # 运行测试
test.cmd fonts           # 只运行某一项测试
```

界面测试使用 QtTest 的 `offscreen` 平台：窗口只在内存里渲染，不会弹出窗口，也不会操作鼠标和键盘；截图保存在 `build\test-out`。

打安装包需要 [Inno Setup](https://jrsoftware.org/isinfo.php) 6 或更高版本（7.1 起才带简体中文界面，更早的版本打出的安装包只有英文界面）：

```
ISCC /DAppVersion=1.0.0 installer\gitk-ng.iss   # 输出到 build\installer
```

README 里的截图也是由测试生成的：

```
python tools\make_demo_repo.py D:\tmp\weather-cli
set GITK_NG_README_REPO=D:\tmp\weather-cli
set GITK_NG_README_OUT=%CD%\docs\images
test.cmd readmeShots
```

推送 `v*` 标签（版本号须与 `CMakeLists.txt` 里的一致）后，GitHub Actions 会自动构建、测试，并把安装程序和 zip 发布到 Releases。

## 路线图

目前只提供 Windows 版本。Linux 和 macOS 版本需要先把图标字体（Segoe Fluent Icons）换成跨平台的方案，之后再加入构建。

## 许可证

[MIT](LICENSE)。发布包中附带的 Qt（LGPL-3.0）和 Microsoft Visual C++ 运行库见 [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md)。
