# UECppEditor

[下载 Win64 源码包](https://github.com/Evianaive/UECppEditor/releases/latest) · [Apache-2.0](LICENSE) · [安装到 UECling](#安装到-uecling)

UE 5.9 的独立 Win64 C++ 编辑器插件。UE Editor 标签页和独立 Slate Program 使用同一个 `SCppEditor`。插件可编辑 UTF-8 源文件，提供行号、One Dark 高亮和工作区文件跳转。切换文件时会保留未保存的缓冲区。接入 clice 后提供语义高亮、定义和头文件跳转、自动补全，以及未保存内容的行内诊断。

| 模块 | 职责 |
| --- | --- |
| `CppEditorCore` | `FCppEditorDocument` 管理文件缓冲区和保存。 `FCliceClient` 通过 stdio LSP 界面启动和调用外部 `clice.exe`。 |
| `CppEditorSlate` | `SCppEditor` 提供共享 Slate 控件，可放进其他 UE Slate UI。 |
| `CppEditorEditor` | 在 UE Editor 的 **Window → C++ Editor** 注册标签页。 |
| `UECppEditorApp` | Win64 `TargetType.Program`，使用同一个 Slate 控件和 StandaloneRenderer。 |

### 仅使用语言服务

独立宿主可随插件携带 [CppLanguageService.h](Source/CppEditorCore/Public/CppLanguageService.h)，只依赖 Core。在游戏线程通过 `IModularFeatures` 查找 `ICppLanguageServiceProvider::FeatureName()`。没有唯一可用的提供者或创建会话失败时，宿主可继续使用本地提示。该接口不要求创建 Slate 编辑器。

用工作区绝对路径调用 `CreateSession`，持续调用 `Tick`。就绪后用 `Request` 提交虚拟文件的绝对路径、完整文本、从零开始的行和 UTF-16 列，以及是否请求补全和参数提示。记下请求后的 `ResultVersion()`，版本变化时分别读取 `Completions()` 和 `Signature()`。新请求替代旧请求。追加编辑与替换范围都针对该版本的原文，宿主负责检查范围并在接受候选时应用。模块注销前要释放会话。

控制台和编辑器共用同一套路径设置。显式传入的路径优先，其次为 `-Clice=`、`UECPPEDITOR_CLICE`，最后查找插件内的 `Binaries/ThirdParty/clice/bin/clice.exe`。

编辑器模块独立于 UE 的 `CodeEditor` 插件。clice 使用自己的工作进程及 Clang 分析缓存，UBT 仍负责解释 `.Build.cs` 和 `.Target.cs`、生成项目构建上下文。两个宿主都可以在 UI 中输入 workspace 和 `clice.exe` 路径。clice 使用所选工程的编译数据库，并将打开文件的未保存文本放在 LSP 文档会话中。 [clice 启动方式](https://docs.clice.io/clice/cli/overview) · [LSP 规范](https://microsoft.github.io/language-server-protocol/specifications/lsp/3.17/specification/)

## 安装到 UECling

下载 [UECppEditor 的最新发布包](https://github.com/Evianaive/UECppEditor/releases/latest)，选择 `UECppEditor-UE5.9-Win64-Source.zip`。解压到 C++ 工程的 `Plugins`，确认出现 `Plugins/UECppEditor/UECppEditor.uplugin`。源码包需要在本机对当前引擎构建一次。更新前请退出 Editor，保留自己的修改，避免混放新旧版本。

从工程根目录用 PowerShell 运行。把示例引擎路径改为本机 UE 5.9 所在的目录。

```powershell
& .\Plugins\UECppEditor\Install-UECppEditor.ps1 -EngineRoot 'D:\Path\To\UE_5.9' -WithClice
```

脚本为当前工程构建 Win64 Development Editor，最多并行四项。若目标名不是工程名加 `Editor`，请补充 `-EditorTarget 实际名称`。脚本不改 `.uproject`。安装在工程目录的插件由 UE 默认启用，已在项目中明确禁用时请先在插件管理器中启用。

- 不带 `-WithClice` 可以只构建编辑器，仍有行号、语法高亮和多文件草稿。需要时可再运行 `-CliceOnly`。
- `-WithClice` 从 [clice 官方 v1.0.0](https://github.com/clice-io/clice/releases/tag/v1.0.0) 下载安装已验证的 x86_64 Windows 包，校验 SHA-256，保留完整的资源头和许可证。已有安装会保留。离线安装可用 `-CliceZip 'D:\Path\To\clice-1.0.0.x86_64-w64-mingw32.zip'`。
- 语言服务优先使用启动参数 `-Clice=绝对路径`，其次是环境变量 `UECPPEDITOR_CLICE`，两项都未指定时从实际加载的插件目录查找 `Binaries/ThirdParty/clice/bin/clice.exe`。只使用可信工程、插件和语言服务。
- 重启 UE，再打开新版 [UECling](https://github.com/Evianaive/UECling/tree/integration/uecling-editor-ue59) 脚本资产。宿主会自动发现 `UECppEditor.Hosted.v1`，无需为切换编辑器而重编 UECling。旧版 UECling 需要先升级到支持运行时发现的版本。禁用或移除本插件时仍可使用 UECling 内置编辑器。
- 本实验分支另提供 `UECppEditor.Fragment.v1`，配套 UECling 可在 Notebook、脚本类、结构体和蓝图节点中嵌入同一个 `SCppEditor`。既有文件接口的名称、虚函数布局和回调保持兼容。旧版 UECling 不会调用新接口。
- 片段以虚拟 C++ 文档参与分析。宿主提供可见内容、只读状态、上下文和跳转回调。聚焦可写片段或显式请求补全和导航时才启动服务。同一工作区、同一语言服务程序下的片段只在当前视图上分析。焦点切换时关闭旧文档并复用进程，独立文件编辑器仍维护自己的多文件草稿。
- 函数体只显示可编辑范围，跨入隐藏部分的补全修改会整次拒绝。紧凑模式在当前窗口中弹出补全列表。`Ctrl+S` 交给资产工具包处理。
- UECling 为脚本生成编译数据库。完成首次成功构建后，试试 `F12` 跳转到定义、`Alt+←/→` 返回或前进、`Ctrl+Space` 补全。脚本的 include 折叠只改变显示，传给 clice 的始终是完整文件。

如果单独使用 **Window → C++ Editor**，请按下面的独立标签页教程配置工作区和编译数据库。

## 许可

UECppEditor 的原创源码、文档与脚本采用 [Apache License 2.0](LICENSE)。[NOTICE](NOTICE) 和 [第三方说明](THIRD_PARTY.md) 列出了许可范围。clice 通过独立进程提供语言服务，公开安装包不含 clice、Unreal Engine 或 UECling 的二进制文件。

## 代码架构

两个宿主都通过 `CppEditorSlate` 创建 `SCppEditor`。UE Editor 使用 `SDockTab`，独立 Program 使用 `SWindow`。打开和保存文件、处理输入、应用补全及跳转由共享控件协调。 [UE Editor 入口](Source/CppEditorEditor/Private/CppEditorEditorModule.cpp) · [Program 入口](Programs/UECppEditorApp/Source/UECppEditorApp/Private/UECppEditorApp.cpp)

```mermaid
classDiagram
    direction TB
    class ProgramEntry["UECppEditorApp 入口函数"]
    class EditorState["SCppEditor::FState"]
    class CliceImpl["FCliceClient::FImpl"]
    class CliceProcess["clice.exe 外部进程"]

    FCppEditorEditorModule ..> SCppEditor : 放入 SDockTab
    ProgramEntry ..> SCppEditor : 放入 SWindow

    SCppEditor *-- EditorState : 编辑会话
    SCppEditor ..> SCppEditorFilePicker : Ctrl+P 打开文件
    EditorState *-- FCppEditorDocument : 当前文档
    EditorState *-- FCliceClient : 语言服务客户端
    EditorState o-- SCppEditorViewport : 视口
    EditorState o-- FCppSyntaxMarshaller : 着色

    SCppEditorViewport o-- SCppCodeText : 文本控件
    SCppCodeText --|> SMultiLineEditableText
    SCppCodeText ..> FCppSyntaxMarshaller : 生成带样式的文本段
    FCppSyntaxMarshaller *-- FCppLexicalCache : 按行缓存词法结果

    FCliceClient *-- CliceImpl : 协议与进程实现
    CliceImpl ..> CliceProcess : stdio LSP
```

- `SCppEditor::FState` 保存当前文件、切走后仍需保留的未保存草稿、跳转历史、诊断和补全候选。视口使用 Slate 的文本布局来画行号和诊断标记。 [会话状态](Source/CppEditorSlate/Private/SCppEditor.cpp) · [视口](Source/CppEditorSlate/Private/SCppEditorViewport.cpp)
- `FCppEditorDocument` 管理单个文件的缓冲区和磁盘读写。`FCliceClient` 管理进程、文档版本、请求和响应，把语义结果交回控件。 [文档](Source/CppEditorCore/Private/CppEditorDocument.cpp) · [语言服务](Source/CppEditorCore/Private/CliceClient.cpp)
- `FCppSyntaxMarshaller` 合并本地词法、clice 语义和 UE 反射样式，生成 Slate 的 `FSlateTextRun`。 [高亮实现](Source/CppEditorSlate/Private/CppSyntaxMarshaller.cpp)

## 在 UE Editor 中使用

1. 准备一个 UE 5.9 Win64 C++ 工程和对应的 Visual Studio 2022 C++ 工具链。将本仓库放到工程的 `Plugins/UECppEditor`，使 `UECppEditor.uplugin` 位于该目录的根部。
2. 如需显式启用，可在 `.uproject` 的 `Plugins` 数组内加入 `{ "Name": "UECppEditor", "Enabled": true }`。将下方变量改为自己的路径和 Editor target 名称，再构建并打开工程。
3. 从 **Window → C++ Editor** 打开标签页。在 **Source file path** 输入现有的 UTF-8 `.cpp` 或 `.h` 路径，点击 **Open**。相对路径从 **Workspace directory** 解析。用 **Save** 或 `Ctrl+S` 保存，用 **Reload** 从磁盘重新读取。

```powershell
$engine = 'D:\Path\To\UE_5.9'
$uproject = 'D:\Path\To\MyProject.uproject'
$editorTarget = 'MyProjectEditor'
& "$engine\Engine\Build\BatchFiles\Build.bat" $editorTarget Win64 Development `
    "-Project=$uproject" -MaxParallelActions=4 -WaitMutex
if ($LASTEXITCODE -eq 0) {
    & "$engine\Engine\Binaries\Win64\UnrealEditor.exe" $uproject
}
```

### 编辑与导航

| 操作 | 用法 |
| --- | --- |
| 快速打开文件 | `Ctrl+P`，按文件名或工作区相对路径搜索。方向键选择，`Enter` 打开。 |
| 撤销与重做 | `Ctrl+Z` 撤销，`Ctrl+Y` 或 `Ctrl+Shift+Z` 重做。右键菜单使用同一份记录。切换焦点或在同一编辑器内切换文件后仍可撤销。 |
| 查找、替换、跳行 | `Ctrl+F` 查找，`Ctrl+H` 逐个或全部替换，`Ctrl+G` 输入当前视图内从 1 开始的行号。查找框中按 `Enter` 或 `F3` 前进，加 `Shift` 后退，`Esc` 返回正文。仅匹配当前视图中的单行文本，忽略大小写。全部替换可一次撤销。 |
| 行操作 | `Ctrl+/` 切换行注释，`Ctrl+D` 复制行，`Ctrl+Shift+K` 删除行，`Alt+↑/↓` 上下移动。作用于当前行或选中的多行。 |
| 括号和引号 | 输入左圆括号、方括号、花括号或引号时可自动配对，选中单行内容时可包裹选区。再次输入自动补上的结束符可越过它，空对中按退格可一起删除。 |
| 跳转定义或头文件 | 光标放在符号或 `#include` 路径上按 `F12`，也可按住 `Ctrl` 单击。 |
| 导航历史 | `Alt+左方向键` 返回，`Alt+右方向键` 前进。 |
| 代码补全 | 输入标识符、`.`、`->` 或 `::` 后，候选显示在光标旁。单击或按 `Tab` 接受，`Esc` 关闭。自动弹出时直接按 `Enter` 仍然换行。按过 `Ctrl+Space`、上下方向键或翻页键后，`Enter` 也可以确认。 |
| 方法调用 | 候选行分开显示名称、形参和返回类型。补全已有调用时保留同一行的实参。插入有参调用时，光标进入括号。输完参数按 `)` 可以越过补全生成的同一行右括号。clice 支持 `signatureHelp` 时会提示当前参数。紧凑 Cell 只在候选行显示签名。 |
| 头文件补全 | 键入 `#incl` 补全指令名。键入 `#include "` 或 `#include <` 后继续输入路径。clice 按当前编译命令的搜索路径列出目录和头文件。 |
| 缩进 | `Enter` 延续缩进，在 `{}`、`[]`、`()` 中间换行会展开并缩进一级。沿用行首的制表符或使用四个空格。没有可见候选时，`Tab` 插入到下一个缩进位置。选中多行可用 `Tab` 和 `Shift+Tab` 整体增减缩进。 |
| 查看诊断 | `F8` 跳到当前视图的下一处诊断，`Shift+F8` 跳到上一处。悬停在波浪线或行号旁的标记上查看消息。底部 **Problems** 展开诊断列表，点击一项可以跳到对应位置。 |
| 保存 | `Ctrl+S` 保存当前文件。关闭编辑器时可一次保存所有修改。 |

在配套 UECling 的 Script Blueprint 里，即使草稿还没包含 Slate 头文件，也可以输入 `SNe` 或 `SNEW` 后按 `Tab` 补成 `SNew()`，再输入 `SBu` 补全 `SButton`。同一个候选框会合并宿主提供的宏、常用控件名和 clice 结果。宿主的 **Auto include** 负责把头文件写入草稿。输入完整成员名时，精确匹配项优先，例如 `.Text` 会排在 `.AutoWrapText` 前。

### 接通 clice

1. 解压完整的 [clice Win64 发布包](https://github.com/clice-io/clice/releases/tag/v1.0.0)，保留可执行文件旁的 Clang 资源目录。
2. 按下节为当前 Editor target 导出 `compile_commands.json`。在标签页把 **Workspace directory** 设为编译数据库所在的工程目录，把 **clice executable path** 设为解压出的 `bin\clice.exe`，点击 **Connect**。
3. 打开编译数据库中的一个 `.cpp`，或者打开由该翻译单元包含的头文件。编辑时 clice 分析内存中尚未保存的内容。

项目索引有时会提供来自当前文件尚未包含的头文件的符号。如果候选附带 `#include`，选择它会把引用和头文件一起写进当前缓冲区，一次撤销可恢复两处改动。UE 反射头的 `.generated.h` 仍保留在 include 列表末尾。模块依赖继续以 `.Build.cs` 和 UBT 的编译命令为准。

两个宿主都接受 `-Workspace="..."`、`-Clice="..."` 和 `-File="..."`。传入 clice 路径会在控件打开时连接服务器。普通文件打开和保存可以独立使用。

宿主可以通过 `IHostedCppEditor::SetCompletionVocabulary` [注入本地词条](#注入本地补全词条)。切换缓冲区后词表仍然有效。语言服务就绪时，输入 `SNe` 或 `SNew(SB` 就能用 Tab 接受本地候选。可以用 Ctrl+Space 手动查询更多候选。

### 补全排序

本地与 clice 候选使用[同一套排序逻辑](Source/CppEditorSlate/Private/CppCompletionRanking.cpp)。完整拼写排在前缀匹配之前，同级优先区分大小写的匹配。前缀相同时，类型参数位置优先考虑类型，然后比较剩余字符数。相同条件保持原有顺序，模糊匹配保留服务端的相对顺序。默认首项可以随新结果改变，用方向键选中的候选会随该项移动。

例如，输入 `SNe` 可以匹配 `SNew`。如果项目中恰好有名为 `SNe` 的符号，语言服务返回该符号后，它会排在 `SNew` 前面。`UPROPERTY` 等反射宏的高亮识别独立于排序，排序只处理已有候选。

类型参数位置由词条的 `TypeArgument` 指定，不解析签名显示文本。仅旧版输入框元数据中的 `WidgetType` 等占位符会走兼容推断。参数定位适用于同一行的简单调用，普通参数和限定名称仍按通用匹配处理。

### C++ 高亮

打开文件就会着色关键字、注释、字面量和预处理指令。clice 返回语义信息后，可区分全局变量、局部变量和参数，区分普通成员、静态成员和函数，以及类型别名、枚举项、模板参数、宏参数、重载运算符等类别。`UCLASS`、`UFUNCTION`、`UPROPERTY` 等反射宏中的说明符有独立颜色。clice 分析尚未完成时，编辑区继续显示本地语法高亮。 [clice 的 C++ token 分类](https://docs.clice.io/clice/features/semantic-tokens)

编辑时会复用未改动行的词法结果。普通单行输入只更新受影响行的样式，遇到跨行反射参数、行数变化或新的语义结果时会重新核对全文。跨行注释、原始字符串或预处理续行改变上下文时，会继续扫描受影响的行，直到词法状态恢复一致。未受影响的语义颜色会在后台分析期间保留。

本地语法颜色随输入更新。连接 clice 后，编辑器会合并短时间内的修改，文本同步后就会请求语义颜色。错误诊断单独等待输入暂停。首次打开包含大型头文件的代码时，clice 可能需要先建立预编译头，参数、成员等语义颜色会稍后出现。

#### 调整高亮

在 UE 里打开 **Edit → Editor Preferences → Plugins → C++ Highlighting**。使用 **Window → C++ Editor** 标签页或独立 Slate 程序时，也可点击工具栏的 **Highlighting**。同一进程里的标签页和嵌入式代码片段共用设置。修改样式后，已打开的文本会重新着色，无需重连 clice。

- 点击色块选颜色，确认后生效。29 类文本各自支持 **Bold** 和 **Italic**。例如 **Parameter** 控制函数参数，**Field** 控制成员变量，**Reflection** 控制 UE 反射说明符。**Reset** 恢复当前行，**Restore defaults** 恢复所有选项。
- **Show semantic highlighting** 控制 clice 语义颜色的显示。关闭时保留本地语法、反射说明符、补全和诊断，后台语义分析仍可运行。
- **Document sync delay (ms)** 控制输入暂停多久后将修改同步给 clice，可选 0–500 毫秒，默认 40。它影响文档同步，调小可能增加请求次数。设为 0 仍需等待下一次轮询和后台分析。显式补全可立即触发同步。

选项自动写入本地 `Saved/Config/<平台>/UECppEditorHighlighting.ini`。独立程序使用自己的 Saved 目录。关闭编辑器后也可直接编辑这个文件，重启时读取。只需写要覆盖的样式，颜色为六位 sRGB 十六进制值，字形可填 `Regular`、`Bold`、`Italic` 或 `BoldItalic`。

```ini
[Highlighting]
Semantic=True
SyncDelayMs=40
Parameter=E5C07B,Italic
Field=61AFEF,Regular
```

## Windows 编译数据库

连接 clice 时，两个宿主都会检查工作区根目录的编译数据库。对 UE 工程，插件在后台调用 UBT 的 `GenerateClangDatabase` 导出数据库，并每 60 秒检查工程构建规则、插件描述、配置、C/C++ 文件增删和响应文件。普通源码内容编辑由 clice 处理。成功发布新数据库后，插件重连 clice 并重发当前文件和所有未保存草稿。

比如，给模块的 `.Build.cs` 增加一个宏，再切换到另一份未保存的 C++ 文件。UBT 导出后，clice 可以用新宏分析刚才的草稿。草稿仍需用户保存才会写入磁盘。一个未保存头文件能否影响其他翻译单元，由 clice 的编译输入决定。

工作区有多个项目或多个 Editor target 时，可在根目录用 `.uecppeditor.json` 指定构建上下文。以下配置只需填写要覆盖的字段。

```json
{
  "mode": "auto",
  "project": "MyProject.uproject",
  "engineRoot": "D:/UE_5.9",
  "target": "MyProjectEditor",
  "platform": "Win64",
  "configuration": "Development",
  "compiler": "VisualStudio2022"
}
```

通过 `{"mode":"manual"}` 或启动参数 `-CppEditorManualDatabase` 使用手动模式。已有手动数据库受到保护。自动生成的数据库通过 `compile_commands.json.uecppeditor` 记录归属，生成时将复用的响应文件按内容保存在 `Intermediate/UECppEditor/Responses`。UBT 日志位于 `Saved/Logs/UECppEditorDatabase.log`。

`compile_commands.json` 是跨平台的 JSON 格式，Windows 可以用 MSVC 的 `cl.exe` 和 `@file.rsp`。UE 5.9 的 UBT 有 `GenerateClangDatabase` 模式。可按每个工程、Editor target 和配置独立导出。该模式关闭目标 C++ 的 Unity/PCH，保留项目定义、包含目录和 UHT 生成头路径。实现位于引擎的 `Engine/Source/Programs/UnrealBuildTool/Modes/GenerateClangDatabase.cs`。 [Clang JSON 格式](https://clang.llvm.org/docs/JSONCompilationDatabase.html)

构建环境就绪时可用下列命令导出。将项目路径和 Editor target 换成要编辑的工程。

```powershell
$engine = 'D:\Path\To\UE_5.9'
$uproject = 'D:\Path\To\MyProject.uproject'
$editorTarget = 'MyProjectEditor'
$ubt = Join-Path $engine 'Engine\Binaries\DotNET\UnrealBuildTool\UnrealBuildTool.exe'
$output = Split-Path -Parent $uproject
& $ubt -Mode=GenerateClangDatabase $editorTarget Win64 Development `
    "-Project=$uproject" "-OutputDir=$output" -Compiler=VisualStudio2022 `
    -NoExecCodeGenActions -MaxParallelActions=4
```

`-NoExecCodeGenActions` 只关掉导出模式的后置代码生成动作。UBT 求值目标仍可能编译 C# 构建规则并运行 UHT。也可以从同一 target 已有的 UBT 响应文件构造小型分析数据库。生成的 `compile_commands.json` 和其中的绝对路径应对应实际工程和引擎版本。

## 独立 Program

`UECppEditorApp` 是独立的 Win64 Slate Program target，需要 UE 5.9 源码版来构建。Launcher 的 Installed Build 会拒绝此 target 的 `TargetBuildEnvironment.Unique`。Program 对 `Engine` 和 `UnrealEd` 模块无依赖。以下命令从仓库根目录运行。 [UBT 目标规则](https://dev.epicgames.com/documentation/unreal-engine/unreal-engine-build-tool-target-reference)

```powershell
$sourceEngine = 'D:\Path\To\UE5.9-Source'
$programRoot = (Resolve-Path '.\Programs\UECppEditorApp').Path
$project = Join-Path $programRoot 'UECppEditorProgram.uproject'
& "$sourceEngine\Engine\Build\BatchFiles\Build.bat" UECppEditorApp Win64 Development `
    "-Project=$project" -MaxParallelActions=4 -WaitMutex
if ($LASTEXITCODE -ne 0) { throw 'UECppEditorApp build failed.' }

$receipt = Join-Path $programRoot 'Binaries\Win64\UECppEditorApp.target'
$exe = & "$programRoot\Stage-Win64.ps1" -EngineRoot $sourceEngine `
    -ReceiptPath $receipt -Destination 'D:\Path\To\NewPackageDirectory'
& $exe '-Workspace=D:\Path\To\Project' '-Clice=D:\Tools\clice\bin\clice.exe' `
    '-File=Source\MyProject\Private\MyActor.cpp'
```

打包目录保留 Program、插件描述符及收据列出的 Engine 资源。语义功能需要可运行的完整 clice 发行目录，包含它随包的 Clang 资源文件。编辑器的文档读写可以独立使用。

## 嵌入自定义 Slate 界面

在宿主模块的 `.Build.cs` 依赖中加入 `CppEditorSlate`，然后把控件放进 Slate 容器。三个参数均为 `FString`。

```cpp
#include "SCppEditor.h"

SNew(SCppEditor)
    .WorkspaceRoot(WorkspaceRoot)
    .CliceExecutable(CliceExecutable)
    .InitialFile(InitialFile)
```

### 在多文件资产中嵌入

宿主已有标签、保存、关闭和冲突处理时，传入 `CppEditorHost.h` 的 `TSharedPtr<FCppEditorHost>`，使用 `.Host(Callbacks)`。需要让插件成为可选依赖时，可以像 UECling 的 `FClingTypedScriptEditor::CreateCodeView` 那样通过 `IModularFeatures` 查找 `IHostedCppEditorProvider`，并调用 `CreateEditor(...)`。接口变更须同步调整功能版本和两端头文件。

1. 用弱引用委托绑定 `OnTextChanged`、`HasUnsavedChanges`、`OnSave`、`OnNavigate` 和 `OnKeyDown`。宿主决定哪些文件可以编辑，以及一次保存如何处理多个草稿。
2. 切换标签时调用 `ShowHostBuffer(绝对路径, 当前文本, 上次保存文本)`。新文件可以先用空的已保存文本。切换后重新取得 `GetTextWidget()`。同一 `SCppEditor` 按文档路径保留最近 12 份撤销历史，每份最多 256 步。重新传入的可见文本发生变化、丢弃文档或销毁编辑器后，相应旧记录失效。
3. 保存成功后对每个已写入的文件调用 `NotifyHostSaved(绝对路径)`。宿主丢弃或移除文件时用 `ForgetHostBuffer` 关闭语言服务中保留的副本。宿主管理的文档不会从控件中直接写盘。
4. `OnNavigate` 收到绝对路径和从 0 开始的行、列。宿主切换到对应草稿并定位后返回 true。配置 clice 后可用 F12 跳转，Alt+左、Alt+右在历史位置间移动。未配置 clice 仍可编辑和保存。

5. 宿主通过 `HiddenPrefix` 返回折叠的文件前缀，并实现 `ExpandIncludes`。`OnTextChanged` 传回可见正文，宿主负责拼回前缀。跨文件定位、诊断、语义标记和额外文本编辑都采用原文件的行号。

正文的新增快捷键先交给宿主的 `OnKeyDown`。宿主返回 `Handled` 可沿用自己的绑定和查找界面，返回 `Unhandled` 可使用控件的默认操作。行编辑、撤销、查找与替换均可独立使用，无需启动语言服务。片段编辑只作用于可见正文。

### 注入本地补全词条

文件编辑器和片段编辑器都实现了 [IHostedCppEditor](Source/CppEditorSlate/Public/CppEditorHost.h)。在 Slate 线程上创建编辑器实例后调用一次。以下示例的 `Editor` 是 `IHostedCppEditor&`。

```cpp
using EKind = FCppCompletionEntry::EKind;
const TArray<FCppCompletionEntry> Words{
    {TEXT("MakePanel"), EKind::Macro, TEXT("(Owner, Child)"), TEXT("UI/Panel.h"), 1},
    {TEXT("SExamplePanel"), EKind::Type, {}, TEXT("UI/ExamplePanel.h")},
    {TEXT("FindPanel"), EKind::Function, TEXT("(Name)"), TEXT("UI/Panel.h")},
    {TEXT("PanelOwner"), EKind::Identifier, {}, {}}
};
const bool bSupported = Editor.SetCompletionVocabulary(Words);
```

每次调用都替换当前实例的完整词表。编辑器同步复制条目、合并重复项，在切页后继续使用。传入 `Editor.SetCompletionVocabulary({})` 可以清空词表并取消旧候选。不会改变其他实例。旧版提供方缺少该能力时返回 `false`，宿主可继续使用旧的 `FCppCompletionHintsV1`。`Hosted.v1` 和 `Fragment.v1` 的虚表未改动。

宏和函数补全时可插入括号。`Parameters` 用于显示，`Header` 提供头文件提示，实际写入头文件由宿主处理。可选的 `TypeArgument` 是从零开始的类型参数位置，默认 `INDEX_NONE`。例如上面的 `MakePanel(Owner, SE` 能在第二个参数中匹配类型短前缀。注入不提供置顶规则，也不修改 clice 的索引。沿用现有的语言服务就绪条件，以便启动期间宿主可继续提供自己的回退提示。

## 当前验证

- UE 5.9 Win64 CL 61469031 上，未装、随后加装以及显式禁用插件三种启动都使用同一份 UECling 编辑器 DLL。实测 UMG 头的自动插入和折叠、完整写盘、脚本字段的跨文件定义跳转、前进后退及反射错误定位。

- Win64 clice `1.0.0+g92d26ad` 用实际 UE 5.9 Actor 翻译单元验证了 LSP 握手、UTF-16 增量同步、未保存诊断和 `FString::Len()` 的补全文本编辑。输入复用了 UBT 响应文件和 UHT 头，分析夹具去掉了继承的 UnrealEd SharedPCH 强制包含。clice 生成了自己的分析 PCH，磁盘源文件内容保持一致。
- 在 UE 5.9 Win64（CL 60738873）上构建了 Editor 插件和独立 Program。两者在无界面回归中都通过了 UBT 数据库生成、生成失败保留旧数据库，以及更新后重连真实 clice 和恢复三份未保存草稿。
- 打包脚本已通过模拟 target receipt 检查。
