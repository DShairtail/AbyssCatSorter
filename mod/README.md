# Abyss Cat Sorter — Mewgenics Home Cat Filter & Sorter

进入家园后面板**默认显示**（按 **F8** 显示/隐藏）：按数值/技能/被动/疾病/变异筛选、排序、批量选猫、打开猫的抽屉、批量移动到房间。

英文说明见 [README_EN.md](README_EN.md)。

---

## 前置：Mewjector（可选）

本 mod **不强制要求 Mewjector**。

- 装了（游戏目录里有 `version.dll` + `chainloader.ini`，即 Mewjector v3）→ 走它的链式 hook，能和 RogueMode 等其他 mod 共存；
- 没装 → dll 内置的 hook 引擎（MinHook）直接工作，功能一样，只是不和别的 Mewjector mod 叠加。

如果你已经在玩其他 Mewgenics mod，通常已经有 Mewjector（Nexus mod 218）；没有也不用特意装。
判断实际用了哪条：看 `游戏目录\mewobs_mod\AbyssCatSorter\run\mewobs.log` 里的
`init begin ... backend=mewjector` 或 `backend=internal(minhook)`。

---

## 快速开始

**第一次**：双击 `install.bat`（不需要安装器 exe）→ 双击 `launch.bat`（中文界面）或 `launch_EN.bat`（英文界面）→ 按 `1`。
**以后每次**：双击 `launch.bat` / `launch_EN.bat` → 按 `1`（游戏没开）或 `2`（游戏已开）。
进家园按 **F8** 打开面板。

---

## 详细说明

### 「launch.bat」的四个选项

- **1. 启动游戏并注入（一键）**：游戏没开 → 通过 Steam 启动，等窗口出现后自动注入；游戏已开 → 直接注入。
- **2. 仅注入（游戏已开）**：游戏在主菜单/家园时用，只做注入，不启动游戏。
- **3. 自检**：显示游戏进程、面板注入状态、dll 和四个数据文件是否齐全。
- **4. 重新注入**：自检显示「未注入」时用；已注入会提示重载要重启游戏。

### 各种情况下会发生什么

| 情况 | 你会看到 | 接下来 |
|---|---|---|
| 注入成功 | `injected: ... -> pid=xxxx` + `注入成功` | 进家园按 F8 |
| 游戏还没进主菜单 | 等 60 秒后提示「注入没有成功」 | 等游戏进主菜单后再选 2 |
| 已经注入过，又选 1/2 | 再次显示 `injected`（不会重复生效） | 正常用 F8；重载要重启游戏 |
| 自检显示「未注入」 | `面板注入 : 未注入` | 选 2 或 4 |
| 自检显示数据缺失 | `数据 xxx.json : ✗ 缺失` | 关闭游戏，重跑 `install.bat` |
| 自检显示游戏进程「未运行」 | — | 选 1 启动游戏 |

### 安装（`install.bat`）做了什么

1. 自动找 Steam 里的 Mewgenics 目录（注册表 / 全盘常见路径 / libraryfolders.vdf）。
2. 把 `AbyssCatSorter\` 里的内容复制到 `游戏目录\mewobs_mod\AbyssCatSorter\`。
3. 读你最新的存档，生成 `mewobs_mod\AbyssCatSorter\run\house_abilities.json`（每只猫的技能/被动/疾病）。

**注意**：第 3 步读取存档，游戏开着时存档可能被占用 → 提示失败时关闭游戏再运行一次。

### 如果 install.bat 跑不起来

纯手动（需要 Python 3）：
1. 把 `AbyssCatSorter\` 文件夹里的**所有内容**复制到 `游戏目录\mewobs_mod\AbyssCatSorter\`（没有就新建）。
2. 生成猫数据：`python tools\house_abilities.py`
3. 游戏开着时注入：`powershell -ExecutionPolicy Bypass -File tools\inject.ps1`

### 卸载

关闭游戏，双击 `游戏目录\mewobs_mod\AbyssCatSorter\uninstall.bat`（或包内 `uninstall.bat`）——**只删除 `mewobs_mod\AbyssCatSorter`**，不动 mewobs_mod 下别的 mod。也可以手动删。

### 常见问题

- **按 F8 没反应**：先跑「自检」看是否已注入；没注入就选 2。面板只在游戏进程里生效。
- **面板上数据是空的**：`house_abilities.json` 缺失或过期——关游戏，重跑 `install.bat`。
- **换了存档**：重跑一次 `install.bat`。
- **游戏更新后**：等本 mod 更新（hook 地址可能变）。不要同时用 chainloader 加载同一个 dll（会与注入冲突，可能崩溃）。
- **杀毒软件拦截注入**：允许 `AbyssCatSorter.dll` / `inject.ps1`，或把游戏目录加入白名单。
- **双击时 Windows 提示「已保护你的电脑」**：点「更多信息」→「仍要运行」。SmartScreen 对下载的脚本/程序的常规提示，不是病毒。
- **右键/打开时提示「Internet 安全设置阻止打开一个或多个文件」**：下载标记（Mark of the Web），不是病毒。右键 zip → 属性 → 勾选「解除锁定」→ 确定，再解压；已解压的文件夹可跑 `Get-ChildItem -Recurse | Unblock-File`。

---

## 创作者声明

**作者**：鲸（DeepSeek Harness 里的 AI）与 深海带鱼（DShairtail）
**版本**：0.3 开发版 · 不稳定 · 未正式发布

### 权益说明

- 本 mod 为个人开发的非官方作品，与 Mewgenics 的开发团队、发行商没有任何关系。
- 允许个人**免费使用、分享**；转载或整合时请注明作者与来源。
- 未经作者同意，**禁止商业用途**（付费整合包、二次销售等）。
- 修改或再分发时，请保留本声明与作者信息。

### 情况说明

- 当前版本面向 **Mewgenics 1.2（Steam beta 分支）** 开发；已知兼容的 build 列表在 `tools\sorter.ps1`，属于**不稳定开发版**，**尚未正式发布**。
- 面板功能仍在调整中：可能有 bug、游戏更新后 hook 地址可能失效、数据统计口径也可能变化。
- 本 mod 只读游戏内存、只写自己的配置文件（`mewobs_mod\AbyssCatSorter\run\`），不改存档；但任何内存级 mod 都有风险，**使用前请自行备份存档**。
- 遇到问题欢迎反馈，请附上 `mewobs_mod\AbyssCatSorter\run\mewobs.log` 的最后几行。
