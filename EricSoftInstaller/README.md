# EricSoftInstaller

由 EricSoft 项目诞生的 Windows 原生安装器模板。提供应用载荷和一个 YAML 配置即可生成单个 Setup EXE，支持图形和静默安装、原地升级及可选的只解压。完整安装会登记到 Windows 的已安装应用列表，并安装配套卸载器。

## 接入和打包

1. 将本目录完整放入宿主项目的子目录，例如 `installer`。保持脚本、`Configuration.psm1` 和 `native` 的相对位置。
2. 填写 [installer.yaml](installer.yaml) 的三个必填项。`productName` 用于显示，`productId` 用于识别同一产品，`mainExecutable` 是载荷根目录中的 `.exe` 文件名。跨版本沿用 `productId` 和主程序文件名。可选字段的格式、用途和默认值见 YAML 注释。
3. 准备能直接运行的应用目录或 ZIP，将主程序及配置过的辅助程序放在载荷根目录。用 PowerShell 7 调用构建脚本。构建机须安装 Visual Studio 的 C++ 工具和 Windows SDK，工具链及应用载荷应适用于 `architecture` 指定的 x64、x86 或 ARM64。

以下命令从宿主项目根目录运行，假定完整的模板目录放在 `installer` 子目录中。

```powershell
pwsh -NoProfile -File .\installer\build-setup.ps1 -Config .\installer\installer.yaml -PayloadPath .\dist\app
```

| 构建参数 | 用途 |
| --- | --- |
| `-PayloadPath` | 必填。传应用目录或 ZIP。 |
| `-Config` | 传 YAML 路径，默认读取当前工作目录的 `installer.yaml`。 |
| `-DestinationPath` | 指定输出 EXE。路径须在载荷之外。默认在载荷旁生成 `<主程序名>_Setup_<版本>.exe`，没有有效版本时省略版本后缀。 |
| `-MinizArchive` | 指定离线构建所用的 miniz 压缩包。 |
| `-VerifyRecovery` | 构建当前用户安装包时运行原生生命周期和中断恢复测试。 |

构建参数中的相对路径以当前工作目录为基准。YAML 内的 `icon`、`homeFile`、`eulaFile` 和 `customFile` 以 YAML 文件所在目录为基准。

构建会检查主程序、`companionExecutables` 和 `requiredPayloadFiles` 是否存在。载荷命中 `excludedPayloadPatterns` 时构建失败，可先在应用的打包步骤清理匹配项。载荷上限为 100,000 个 ZIP 条目、单文件 4 GiB、解压后总计 8 GiB。

构建脚本会校验两个固定版本的依赖包摘要。离线构建时用 `-MinizArchive` 指向原始的 `miniz-3.1.2.zip`，并将 `yamldotnet.18.1.0.nupkg` 放在 NuGet 缓存下的 `yamldotnet\18.1.0\` 中。缓存根目录取 `$env:NUGET_PACKAGES`，默认是用户目录下的 `.nuget\packages\`。YamlDotNet 只在构建时解析配置。[miniz 3.1.2](https://github.com/richgel999/miniz/releases/tag/3.1.2) · [YamlDotNet 18.1.0](https://www.nuget.org/packages/YamlDotNet/18.1.0)

## 路径、范围与数据

`defaultInstallSubdirectory` 的前缀在打包时决定安装范围。放在前缀后的子路径会完整用于默认目录。仅填写前缀时，`<应用目录名>` 来自 `installDirectoryName`，留空则取 `productId`。

| 路径前缀 | 只写前缀时的默认目录 | 登记和快捷方式 |
| --- | --- | --- |
| `\AppData\` | `%LocalAppData%\Programs\<应用目录名>` | 当前用户的 `HKCU`、桌面和开始菜单 |
| `\ProgramFiles\` | 对应架构的 `Program Files\<应用目录名>` | `HKLM`、公共桌面和公共开始菜单 |

例如 `\AppData\Vendor\MyApp` 对应 `%LocalAppData%\Vendor\MyApp`。首次安装和解压时，`appendInstallDirectoryName` 默认开启。选择 `C:\Apps` 且 `installDirectoryName` 为 `MyApp` 时，实际使用 `C:\Apps\MyApp`。目标已经以该目录名结尾，或目标就是配置的完整默认目录时，会直接使用原路径。设为 `false` 时，手选路径和 `--directory` 传入的路径直接作为目标，仍须通过 Windows 路径检查。

已登记的升级沿用登记目录。更新包应沿用同一 `productId`、主程序文件名及安装范围。整机安装、升级和卸载需要管理员权限，静默调用也可能触发 UAC。 [Windows 安装上下文](https://learn.microsoft.com/en-us/windows/win32/msi/installation-context)

- **应用数据**由宿主创建。用 `dataLocations` 列出卸载时可清理的应用数据。省略此列表时，继续使用原有的 `dataSubdirectory`，它指向 `%ProgramData%` 下的产品目录，默认采用 `productId`。设置 `dataLocations: []` 则无需清理应用数据。
- **安装目录内的数据**可通过 `protectedPaths` 声明需要保留的根部名称。载荷包含保留名称时构建失败。安装或升级碰到同名且未由安装器管理的文件时会停止，以保留现有文件。

卸载时选择「删除数据」才会清理 `dataLocations`。目录项包含其内容，文件项只删除指定文件。注册表项可删除应用专用的键，也可用 `value` 仅删除某个值。文件路径支持 `%ProgramData%`、`%LocalAppData%` 和 `%AppData%`。用户路径和 `HKCU` 始终按发起安装或卸载的用户解析。注册表可用 `view: 32` 或 `view: 64` 选择视图，省略时使用安装器的默认视图。

```yaml
dataLocations:
  - type: directory
    path: '%ProgramData%\EricSoft\Example\data'
  - type: file
    path: '%LocalAppData%\EricSoft\Example\cache.bin'
  - type: registry
    path: 'HKCU\Software\EricSoft\Example'
    value: 'RetrySeconds'
```

## 调用 Setup

| 参数 | 用途 |
| --- | --- |
| `--quiet` | 静默执行。此范围内已有安装时，普通安装调用会转为升级并沿用登记目录。 |
| `--directory <路径>` | 指定安装或解压目标。与 `--update` 一起使用时，路径须匹配已登记的完整目录。 |
| `--update` | 静默升级同产品的已登记安装。缺少登记或路径不匹配时失败。 |
| `--sha256 <摘要>` | 在部署前校验整个 Setup EXE。接受 64 位十六进制，可带 `sha256:` 前缀。 |
| `--desktop` / `--no-desktop` | 新安装时指定是否创建桌面快捷方式。 |
| `--start-menu` / `--no-start-menu` | 新安装时指定是否创建开始菜单快捷方式。 |
| `--startup` / `--no-startup` | 设置是否注册登录自启，受 `startupMode` 约束。 |
| `--extract` | 只解压载荷文件，可配合 `--quiet` 执行。 |
| `--help` | 在控制台显示帮助。 |

首次图形安装时，桌面和开始菜单快捷方式的勾选项均可调整。`defaultStartMenuShortcut` 决定开始菜单选项的初始状态，升级沿用登记中的选择。

### 登录自启

| `startupMode` | 安装界面 |
| --- | --- |
| `disabled` | 强制不勾选并隐藏复选框，默认采用此模式。 |
| `unchecked` | 默认不勾选，可开启。 |
| `checked` | 默认勾选，可关闭。 |
| `required` | 强制勾选，禁止通过 `--no-startup` 关闭。 |

`startupExecutable` 可用部署目录内的相对路径、`{installDir}\...` 或外部应用的绝对 EXE 路径。省略目标或路径无效时隐藏复选框。将每个参数单独写入 `startupArguments`。其中的 `{installDir}` 会替换为最终部署目录，包含空格的参数也按单个参数传递。

展开后的自启命令须符合 Windows Run 项的 260 字符限制。 [Microsoft Run 注册表项](https://learn.microsoft.com/windows/win32/setupapi/run-and-runonce-registry-keys)

```yaml
startupMode: checked
startupExecutable: '{installDir}\Example.exe'
startupArguments:
  - '--background'
  - '{installDir}\settings.json'
```

载荷部署成功后，安装器将命令写入当前用户的 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`，值名取自 `startupValueName`。可选模式在升级时默认沿用现有状态。卸载始终检查同名 Run 值，只有目标与配置或原安装登记吻合时才删除。

Setup 退出码 `0` 表示操作成功，`1` 表示参数、路径、权限或部署失败，`2` 表示 SHA-256 格式错误或不匹配。需要等待结果的 PowerShell 调用可使用 `Start-Process -Wait -PassThru` 并读取 `ExitCode`。

安装包的 `allowSameVersion` 默认是 `true`，允许覆盖安装相同版本。`allowDowngrade` 默认是 `false`，禁止较低版本覆盖较高版本。两项均接受 `true` 或 `false`，省略、留空或格式无效时采用默认值。图形安装和静默升级使用同一规则，静默调用被版本规则拒绝时返回 `1`。

Setup 按数字逐段比较安装包的 `version` 和 Windows 登记的版本。三段版本的第四段视为 `0`，例如 `1.2.3` 与 `1.2.3.0` 视为同一版本。首次安装及任一版本留空或无效时跳过比较。

`allowExtract` 控制图形界面、帮助和 CLI 的解压能力，默认开启。设为 `false` 后，传入 `--extract` 返回 `1`。解压只释放应用载荷，须选择独立目录，已有安装目录会被拒绝。重新解压到独立目录时，同名载荷文件会被替换。

## 原生自定义页面

`homeFile`、`eulaFile` 和 `customFile` 接受相对于 `installer.yaml` 的 `.cpp` 文件路径。构建时将源码编译进 Setup EXE。路径留空、文件缺失或扩展名不匹配时使用标准流程。提供源码时，编译或入口定义有误会报告构建错误。

### 首页内容区

`homeFile` 包含 [InstallerPage.h](native/setup/InstallerPage.h)，并定义 `void setup::DrawHomePage(const setup::InstallerHomeContext&)`。在 `context.content` 中创建 Win32 控件，可读取 `context.dpi` 调整尺寸，并使用 `context.font`。标题、版本和底部操作由安装器绘制，首页只需要绘制回调。留空时显示原有的欢迎或已安装提示。

`showHomeIcon` 默认开启。设为 `false` 时隐藏 Setup 首页标题右侧的 ICO，`icon` 仍作为 EXE 和窗口图标使用。

### EULA 和 Custom

- `eulaFile` 定义 `setup::EulaPage`，在图形安装、升级或解压的第二页显示。确认方式由页面源码决定，使用标准「下一步」。
- `customFile` 定义 `setup::CustomPage`。图形安装或升级成功后先显示结果，点击「下一步」进入 Custom。设 `showCustomAfterExtract: true` 时，图形解压成功后也可以从结果页进入 Custom。完成后返回结果页，安装或升级可打开应用和目录，解压可打开目录。

源文件包含 `InstallerPage.h`，各自定义一个 `const setup::InstallerPage` 对象。构造参数依次为 `draw`、`canContinue`、可选的 `onContinue` 和可选的 `title`。这些入口和首页绘制函数可以定义在同一个源文件中。

| 回调 | 行为 |
| --- | --- |
| `draw` | 在 `context.content` 中创建和布局 Win32 控件。用 `GetClientRect` 取得可用区域，可使用 `context.dpi` 和 `context.font` 沿用安装器缩放和字体。 |
| `canContinue` | 根据页面状态返回是否允许「下一步」。页面创建后、收到控件通知时和翻页前都会调用。返回 `false` 会禁用按钮。 |
| `onContinue` | 可选。门禁通过并点击「下一步」后执行，可保存用户选择或应用设置。 |
| `title` | 可选。由 C++ 返回页面标题 `const wchar_t*`，例如按 Windows 界面语言选择字符串常量。返回空值时隐藏标题。 |

页面代码主动改变控件状态后，可调用 `context.RefreshNavigation()` 请求重新判断。返回或系统外观变化可能重建页面，需要保留的输入应存放在控件之外。`context.installDirectory` 在回调期间有效，EULA 页显示时可能还未选定最终路径，Custom 页接收已经部署的目标路径。静默调用跳过两页。

## 接入应用内更新

宿主负责发现版本、获取本地 Setup EXE，并用可信来源提供的 SHA-256 摘要在启动前校验。保存状态并启动 Setup 后，宿主应立即有序退出，让 Setup 可以替换现有文件。将同一摘要通过 `--sha256` 传给 Setup，可在部署前再次验证整个 EXE。

```powershell
# $expectedSha256 为可信来源提供的 64 位十六进制摘要。
if ((Get-FileHash -LiteralPath $setupPath -Algorithm SHA256).Hash -ne $expectedSha256) {
    throw 'Setup SHA-256 mismatch.'
}
$arguments = '--quiet --update --directory "{0}" --sha256 {1}' -f $installPath, $expectedSha256
Start-Process -FilePath $setupPath -ArgumentList $arguments
```

如需由 Setup 启动新版主程序，在新安装包的 YAML 中设 `restartAfterInstall: true`。该设置适用于成功的静默安装和升级。启动失败会写日志，安装结果仍为成功。

替换文件前，Setup 会等待安装目录内的应用进程退出。可选的 `shutdownPipeName` 和 `shutdownPipeCommand` 用于向主程序发送 UTF-8 关停命令。校验和通过 `--sha256` 传入，关停管道只用于请求退出。

## 卸载

在 Windows 的已安装应用列表启动卸载，也可直接运行安装目录内的 `uninstallerName`（默认 `Uninstall.exe`）。静默卸载必须从 `--keep-data`、`--remove-data` 中选一个。图形卸载的默认数据选项由 `defaultKeepData` 控制。

```powershell
Start-Process -FilePath 'C:\Apps\MyApp\Uninstall.exe' -ArgumentList '--quiet --keep-data'
```

原卸载器启动临时工作进程后退出。自动化应确认已安装应用登记和应用入口文件均已移除，并在日志中核对完成状态。原进程的成功退出码只表示交接成功。

卸载会用 `taskkill /F` 结束仍从安装目录运行的进程。若文件因共享冲突无法删除，安装器会借助 Windows Restart Manager 找出占用进程并按 PID 结束。升级继续使用原有的应用退出流程。

## 语言、日志与恢复

Setup 和卸载器内置语言匹配。它们按 Windows 界面语言选取 `text` 中的语言块，依次匹配完整语言、同语种和英语。字段省略、为空或格式无效时，对应文案不显示。配置中的 `{product}` 和 `{publisher}` 会替换为产品信息。

日志位于系统临时目录的 `<tempSubdirectory>\setup\<进程 ID>.log`，例如 `%TEMP%\EricSoftInstaller\<产品 ID>\setup\`。有 UAC 提权时，相关日志可能位于管理员账户的临时目录。排查升级失败时一并保存 Setup 退出码、目标目录和日志。

安装、升级或卸载中断后，重新运行同产品、同安装范围的 Setup，或重新运行仍可用的卸载器。检测到中断事务时，安装器会先恢复未提交的更改，或完成已提交操作的清理，再继续处理新操作。排查恢复失败时保留安装目录和日志。

## 交付前验证

- 用默认快捷方式设置和当前用户安装范围构建，并在命令末尾加 `-VerifyRecovery`，运行原生安装生命周期、旧备份迁移和异常中断恢复测试。测试使用临时目录和隔离的当前用户注册表分支。
- 在目标 Windows 版本和架构上，用实际载荷测试首次安装、升级、卸载、快捷方式和已安装应用登记。当前整机卸载的提权工作进程位于用户临时目录。正式提供整机选项前，须将提权入口和工作进程移到受保护的位置，并验证标准账户的 UAC、共享快捷方式和 `HKLM` 登记。
- 验证路径补全开关、解压模式、同版本安装和降级规则。启用 C++ 页面时，检查允许继续及拒绝继续两种状态。
- 验证应用关停和可选重启，并分别传入正确、错误的 SHA-256。若对 Setup 做了签名或其他后处理，对最终 EXE 重新生成摘要并复跑部署。
- 在专用测试目录中验证卸载时保留和删除数据的结果。
- 保留本模板的 [GPL-3.0 许可证](LICENSE) 和[来源记录](https://github.com/EricZhang233/EricGameLauncher/tree/a271085906ae47727f862df52fbffda71106248b)。Setup 的 miniz 许可随 EXE 资源嵌入。分发 Setup 二进制时，按随附许可证第 6 节提供相应源码，并保留构建所用的配置、脚本和修改。
