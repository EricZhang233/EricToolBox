# EricSoftInstaller

EricSoftInstaller 用一份 YAML 配置把 Windows 应用打包成单个 Setup EXE，支持图形和静默安装、原地升级、修复及卸载。完整安装会登记到 Windows 的已安装应用列表，并部署配套卸载器。安装包也可以开启只解压模式。

## 接入和打包

1. 将本目录完整放入宿主项目的子目录，例如 `installer`。保留构建脚本、`Configuration.psm1`、`installer.yaml`、`text.yaml`、`esi-version.cs` 和 `native` 的相对位置。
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
| `-SignCertificateThumbprint` | 选择 `Cert:\CurrentUser\My` 中的签名证书。先签内嵌卸载器，再签成品 Setup，构建会验签。 |
| `-TimestampUrl` | Authenticode RFC 3161 时间戳服务。 |
| `-VerifyRecovery` | 构建当前用户安装包时运行原生生命周期和中断恢复测试。 |

构建参数中的相对路径以当前工作目录为基准。`-PayloadPath`、`-DestinationPath` 和 `-MinizArchive` 可用配置中的路径占位符。`-Config` 用于定位并读取 YAML，本身使用普通路径。YAML 内的 `icon`、`homeFile`、`eulaFile` 和 `customFile` 以 YAML 文件所在目录为基准。

构建会检查主程序、`companionExecutables` 和 `requiredPayloadFiles` 是否存在。载荷命中 `excludedPayloadPatterns` 时构建失败，可先在应用的打包步骤清理匹配项。载荷上限为 100,000 个 ZIP 条目、单文件 4 GiB、解压后总计 8 GiB。

构建脚本会校验两个固定版本的依赖包摘要。离线构建时用 `-MinizArchive` 指向原始的 `miniz-3.1.2.zip`，并将 `yamldotnet.18.1.0.nupkg` 放在 NuGet 缓存下的 `yamldotnet\18.1.0\` 中。缓存根目录取 `$env:NUGET_PACKAGES`，默认是用户目录下的 `.nuget\packages\`。YamlDotNet 只在构建时解析配置。[miniz 3.1.2](https://github.com/richgel999/miniz/releases/tag/3.1.2) · [YamlDotNet 18.1.0](https://www.nuget.org/packages/YamlDotNet/18.1.0)

构建签名需要 Windows SDK 的 SignTool 和可访问的证书私钥。当前证书的 SHA-256 指纹会嵌入 Setup，额外允许的轮换证书写入 `trustedPublisherSha256`。自动提权会校验签名和证书指纹。已以管理员身份运行的 Setup 可用于未签名的本地测试。

## 版本

`version` 是应用对外版本，用于 Setup 和卸载器的版本信息、Windows 已安装应用登记和升级比较。可直接填写 `'1.2.3'` 或 `'1.2.3.4'`，也可指定构建时读取的版本源。每段数字为 0–65535。

```yaml
version:
  file: '../Version.cs'
  field: Version
```

`.cs` 读取指定的 `const string` 声明，`.csproj` 和 `.props` 读取指定的属性声明。省略 `field` 时都读取 `Version`。声明须包含一个静态的数字版本。

```yaml
version:
  file: '../dist/{mainExecutable}'
```

`.exe` 优先读取产品版本。产品版本缺失时读取文件版本，也可通过 `field: FileVersion` 指定。相对路径以 YAML 文件所在目录为基准。构建时选用的应用版本也用于 `{version}` 路径占位符。

ESI 自身的发行版本由 [esi-version.cs](esi-version.cs) 中的 `EsiVersion.Version` 管理，从 `1.0.0` 起独立迭代。ESI 发版时更新此文件并使用同号标签 `esi-v<版本>`，例如 `esi-v1.0.0`。宿主应用发版时更新自己的版本声明。构建时将 ESI 版本写入两个 EXE 的 `ESIVersion` 资源字段和运行日志，供排查和追踪构建来源。

## 路径、范围与数据

`defaultInstallSubdirectory` 以花括号内的模式决定安装范围，默认使用 `{AppData}`。模式后可直接接 `\` 和子路径，YAML 中请用单引号包住整个值。仅填写模式时，`<应用目录名>` 来自 `installDirectoryName`，留空则取 `productId`。

| 模式 | 只写模式时的默认目录 | 登记和快捷方式 |
| --- | --- | --- |
| `{AppData}` | `%LocalAppData%\Programs\<应用目录名>` | 当前用户的 `HKCU`、桌面和开始菜单 |
| `{UserPrograms}` | `%LocalAppData%\Programs\<应用目录名>` | 当前用户的 `HKCU`、桌面和开始菜单 |
| `{ProgramFiles}` | 对应架构的 `Program Files\<应用目录名>` | `HKLM`、公共桌面和公共开始菜单 |

`'{AppData}\EricSoft'` 对应 `%LocalAppData%\EricSoft`，`'{UserPrograms}\EricSoft'` 对应 `%LocalAppData%\Programs\EricSoft`。首次安装和解压时，`appendInstallDirectoryName` 默认开启。选择 `C:\Apps` 且 `installDirectoryName` 为 `MyApp` 时，实际使用 `C:\Apps\MyApp`。目标已经以该目录名结尾，或目标就是配置的完整默认目录时，会直接使用原路径。设为 `false` 时，手选路径和 `--directory` 传入的路径直接作为目标，仍须通过 Windows 路径检查。

配置路径在打包时展开占位符。可引用产品属性 `{publisher}`、`{productName}`（也可写 `{product}`）、`{productId}`、`{version}` 和 `{architecture}`，以及文件和目录名称 `{mainExecutable}`、`{uninstallerName}`、`{installDirectoryName}`、`{shortcutName}` 和 `{appUserModelId}`。这些名称可以相互引用，每个属性值须是有效的单段路径名。空白、无效属性和循环引用会在打包时报错。

文件、目录、注册表位置、载荷路径匹配规则和命令参数中的路径均可使用占位符。`excludedPayloadPatterns` 会把属性值按字面匹配，例如发布者名称里的方括号会按原字符匹配。单字符串的命令参数中，含空格的路径须用双引号包住。WinGet 清单脚本的安装包输入和清单输出路径也支持这些占位符。更新清单发布脚本可传 `-Config` 读取完整的产品属性。

```yaml
productName: 'Example'
publisher: 'EricSoft'
defaultInstallSubdirectory: '{UserPrograms}\{publisher}\{productName}'
```

这个配置将默认安装位置设为 `%LocalAppData%\Programs\EricSoft\Example`。

整机安装默认使用 Program Files，用户可选择其他卷或自定义目录。已登记的升级、修复和卸载沿用登记目录。更新包应沿用同一 `productId`、主程序文件名及安装范围。整机安装、升级和卸载需要管理员权限，静默调用也可能触发 UAC。 [Windows 安装上下文](https://learn.microsoft.com/en-us/windows/win32/msi/installation-context)

- **应用数据**由宿主创建。用 `dataLocations` 列出卸载时可清理的应用数据，默认是空列表。
- **安装目录内的数据**可通过 `protectedPaths` 声明需要保留的根部名称。载荷包含保留名称时构建失败。安装或升级碰到同名且未由安装器管理的文件时会停止，以保留现有文件。

卸载时选择「删除数据」才会清理 `dataLocations`。目录项包含其内容，文件项只删除指定文件。注册表项可删除应用专用的键，也可用 `value` 仅删除某个值。文件路径支持 `%ProgramData%`、`%LocalAppData%` 和 `%AppData%`。用户路径和 `HKCU` 始终按发起安装或卸载的用户解析。注册表可用 `view: 32` 或 `view: 64` 选择视图，省略时使用安装器的默认视图。

```yaml
dataLocations:
  - type: directory
    path: '%ProgramData%\{publisher}\{productName}\data'
  - type: file
    path: '%LocalAppData%\{publisher}\{productName}\cache.bin'
  - type: registry
    path: 'HKCU\Software\{publisher}\{productName}'
    value: 'RetrySeconds'
```

## 调用 Setup

| 参数 | 用途 |
| --- | --- |
| `--quiet` | 静默执行。此范围内已有安装时，普通安装调用会转为升级并沿用登记目录。 |
| `--unattended` | 静默执行，缺少管理员权限时返回 740。 |
| `--log <路径>` | 将当前执行上下文的日志追加到指定文件。 |
| `--in-use <策略>` | 静默占用策略。支持 `force`、`close`、`fail` 和 `restart`。 |
| `--directory <路径>` | 指定安装或解压目标。与 `--update` 一起使用时，路径须匹配已登记的完整目录。 |
| `--update` | 静默升级同产品的已登记安装。缺少登记或路径不匹配时失败。 |
| `--repair` | 用同版本 Setup 恢复文件和已登记的快捷方式，沿用组件选择和数据。 |
| `--components <ID,...>` | 指定可选组件。用 `none` 只部署必需文件。 |
| `--uninstall --keep-data` 或 `--uninstall --remove-data` | 从 Setup 启动已登记的卸载器，等清理结束并返回退出码。 |
| `--sha256 <摘要>` | 在部署前校验整个 Setup EXE。接受 64 位十六进制，可带 `sha256:` 前缀。 |
| `--desktop` / `--no-desktop` | 新安装时指定是否创建桌面快捷方式。 |
| `--start-menu` / `--no-start-menu` | 新安装时指定是否创建开始菜单快捷方式。 |
| `--startup` / `--no-startup` | 设置是否注册登录自启，受 `startupScope` 和 `startupMode` 约束。 |
| `--extract` | 只解压载荷文件，可配合 `--quiet` 执行。 |
| `--help` | 在控制台显示帮助。 |

首次图形安装时，桌面和开始菜单快捷方式的勾选项均可调整。`defaultStartMenuShortcut` 决定开始菜单选项的初始状态，升级沿用登记中的选择。

静默占用策略 `force` 会尝试正常退出，再按需执行 `taskkill /F`。 `close` 只请求正常退出，`fail` 直接返回占用错误，`restart` 返回 1604，由调用方重启后重新执行原命令。

常用退出码包括 0 成功、2 摘要不匹配、32 文件占用、87 参数无效、112 空间不足、740 需要管理员权限、1223 取消、1604 重启后重试、1605 找不到安装登记。

### 登录自启

| `startupScope` | 注册范围 |
| --- | --- |
| `user` | 当前用户登录时启动，写入 `HKCU`。 |
| `system` | 任意用户登录时启动，写入 `HKLM` 的本机注册表视图。 |
| `off` | 默认关闭自启并隐藏复选框。 |

| `startupMode` | 选择 `user` 或 `system` 后的勾选规则 |
| --- | --- |
| `unchecked` | 默认值。复选框初始不勾选，可开启。 |
| `checked` | 默认勾选，可关闭。 |
| `required` | 强制勾选，禁止通过 `--no-startup` 关闭。 |

`startupExecutable` 可用部署目录内的相对路径、`{installDir}\...` 或外部应用的绝对 EXE 路径。省略目标或路径无效时隐藏复选框。将每个参数单独写入 `startupArguments`。其中的 `{installDir}` 会替换为最终部署目录，包含空格的参数也按单个参数传递。

展开后的自启命令须符合 Windows Run 项的 260 字符限制。 [Microsoft Run 注册表项](https://learn.microsoft.com/windows/win32/setupapi/run-and-runonce-registry-keys)

```yaml
startupScope: user
startupMode: checked
startupExecutable: '{installDir}\Example.exe'
startupArguments:
  - '--background'
  - '{installDir}\settings.json'
```

载荷部署完成后，安装器向对应注册表根项下的 `Software\Microsoft\Windows\CurrentVersion\Run` 写入命令，值名取自 `startupValueName`。`system` 需要系统注册表写入权限，自启程序和安装事务目录须受文件权限保护。可选模式从实际注册表读取状态，升级时保留启用状态并按配置迁移。切到 `off` 或卸载时会清理安装器可识别的自启项。

Setup 退出码 `0` 表示操作成功，`1` 表示参数、路径、权限或部署失败，`2` 表示 SHA-256 格式错误或不匹配。需要等待结果的 PowerShell 调用可使用 `Start-Process -Wait -PassThru` 并读取 `ExitCode`。

安装包的 `allowSameVersion` 默认是 `true`，允许覆盖安装相同版本。`allowDowngrade` 默认是 `false`，禁止较低版本覆盖较高版本。两项均接受 `true` 或 `false`，省略、留空或格式无效时采用默认值。图形安装和静默升级使用同一规则，静默调用被版本规则拒绝时返回 `1`。

Setup 按数字逐段比较应用版本和 Windows 登记的版本。三段版本的第四段视为 `0`，例如 `1.2.3` 与 `1.2.3.0` 视为同一版本。首次安装或缺少可比较的应用版本时跳过比较。

`allowExtract` 控制图形界面、帮助和 CLI 的解压能力，默认开启。设为 `false` 后，传入 `--extract` 返回 `1`。解压只释放应用载荷，须选择独立目录，已有安装目录会被拒绝。重新解压到独立目录时，同名载荷文件会被替换。

## 组件、前置依赖和系统集成

安装会按载荷和受管理文件的备份大小检查可用空间。`minimumWindowsBuild` 可进一步限定最低系统版本。

`components` 每项声明 `id`、载荷根部的独立 `directory`、可选 `label` 和 `default`。图形安装显示组件选择页。升级沿用已保存的选择，取消组件选择会删除对应的受管理文件。

`prerequisites` 每项需要 `name` 和 `registryKey`，键位于 `HKLM\Software`。可用 `registryValue` 检查指定值是否存在。可选的 `package` 指向载荷中的 EXE，同时配置 `sha256` 和 `arguments`。缺少依赖时按配置顺序运行已校验的依赖安装包，再次检查登记后才部署应用。卸载保留可由其他应用共享的依赖。

`fileAssociations` 将应用添加到指定扩展名的「打开方式」，`protocols` 注册指定的 URL scheme。文件或 URL 会作为参数传给主程序。 `registryValues` 写入 `Software\<productId>` 命名空间，每项指定相对 `key`、`name` 和字符串 `value`。

`services` 适用于整机安装。每项声明 `id`、部署目录内的 `executable`，可选 `arguments` 和 `start`（`manual` 或 `automatic`）。服务以 LocalService 运行，名称为 `<productId>.<id>`。注册服务前会检查可执行文件及其目录的访问权限，防止普通用户替换服务程序。自定义目录适用同一检查。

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

`Update.ps1` 可以生成签名 JSON 清单和独立的 `.p7s`，也可以消费该更新源。客户端按证书指纹校验清单与 Setup 的签名，检查版本和 SHA-256，显式传 `-Apply` 时执行升级。 `New-WinGetManifest.ps1` 根据正式 Setup、安装配置和下载地址生成单文件 WinGet 清单。

## 卸载

在 Windows 的已安装应用列表启动卸载，也可直接运行安装目录内的 `uninstallerName`（默认 `Uninstall.exe`）。静默卸载必须从 `--keep-data`、`--remove-data` 中选一个。图形卸载的默认数据选项由 `defaultKeepData` 控制。

```powershell
Start-Process -FilePath 'C:\Apps\MyApp\Uninstall.exe' -ArgumentList '--quiet --keep-data'
```

直接启动已安装的卸载器时，原进程交接给工作进程后退出。自动化可运行 `Setup.exe --uninstall --keep-data --unattended` 获取清理后的退出码，或改用 `--remove-data`。

可用 `postUninstallCommand` 配置卸载成功后运行的命令，留空或省略时禁用。图形和静默卸载均由完成清理的工作进程启动该命令，继续执行时无需等待其退出。程序启动失败会记录到卸载日志，卸载结果仍为成功。

```yaml
postUninstallCommand: '"C:\Program Files\Vendor\Cleanup.exe" --uninstall'
```

命令可使用系统目录中的程序名，或卸载完成后仍可访问的可执行文件绝对路径。可执行文件路径中的环境变量会展开。命令继承卸载工作进程的权限，从可执行文件所在目录启动。需要执行 Shell 命令时，可显式写 `cmd.exe /d /c ...`。

图形升级或卸载检测到占用时，会打开占用页，列出正在运行或占用文件的程序及检测到的文件路径。选择「取消」可中止操作，「重试」会重新扫描，适合手动结束程序后使用。「解除占用并继续」会对确认可结束的进程按 PID 执行 `taskkill /F`，然后重新检查。需要管理员权限时会出现 Windows UAC 提示。没有占用时会跳过该页。

静默升级仍先尝试让主程序正常退出，并等待已配置的辅助程序结束。静默升级和卸载会自动解除确认的占用。待替换或删除的文件发生共享冲突时，通过 Windows Restart Manager 确认占用进程。

## 安装包信息

在安装器或卸载器首页，点击左下角的圆形 `i` 打开信息页。再次点击返回首页。

| 区域 | 内容 |
| --- | --- |
| Installer 内部信息 | EricSoftInstaller 的说明、内部版本和项目主页。 |
| App 信息 | 应用名称、产品标识、对外版本、发布者、架构和主程序。 |
| App 安装配置 | 安装范围、目录、快捷方式、自启和系统集成设置。 |
| App 卸载配置 | 卸载程序、默认保留数据选项、数据位置、受保护的路径和卸载后命令。 |

已安装的应用优先显示登记目录。尚未安装时，信息页使用包内的目录配置。省略目录配置时，目录行显示默认值，依赖实际部署目录的字段保留 `{installDir}`。

## 语言、日志与恢复

安装器和卸载器的内置文案来自 [text.yaml](text.yaml)。宿主可在 `installer.yaml` 的 `text` 中按语言覆盖所需文案。省略的字段使用内置文案，可隐藏的字段显式留空时不显示。文案先匹配 Windows 界面语言和同语种，再使用英语。`{product}` 和 `{publisher}` 会替换为产品信息。

普通进程的日志位于系统临时目录的 `<tempSubdirectory>\setup\<进程 ID>.log`。管理员进程默认写入 `Program Files\EricSoftInstaller-Logs\<产品 ID>`。跨提权时按各执行上下文分别查看日志。

安装、升级或卸载中断后，重新运行同产品、同安装范围的 Setup，或重新运行仍可用的卸载器。检测到中断事务时，安装器会先恢复未提交的更改，或完成已提交操作的清理，再继续处理新操作。排查恢复失败时保留安装目录和日志。

## 交付前验证

- 用默认快捷方式设置和当前用户安装范围构建，并在命令末尾加 `-VerifyRecovery`，运行原生安装生命周期和异常中断恢复测试。测试使用临时目录和隔离的当前用户注册表分支。
- 在目标 Windows 版本和架构上，用实际载荷测试首次安装、升级、卸载、快捷方式和已安装应用登记。用自定义目录重复验证整机生命周期。整机卸载的工作进程使用受保护的临时目录。交付前用标准账户验证 UAC、共享快捷方式和 `HKLM` 登记。
- 验证路径补全开关、解压模式、同版本安装和降级规则。启用 C++ 页面时，检查允许继续及拒绝继续两种状态。
- 验证应用关停和可选重启，并分别传入正确、错误的 SHA-256。若对 Setup 做了签名或其他后处理，对最终 EXE 重新生成摘要并复跑部署。
- 在专用测试目录中验证卸载时保留和删除数据的结果。
- 保留本模板的 [GPL-3.0 许可证](LICENSE) 和[来源记录](https://github.com/EricZhang233/EricGameLauncher/tree/a271085906ae47727f862df52fbffda71106248b)。Setup 的 miniz 许可随 EXE 资源嵌入。分发 Setup 二进制时，按随附许可证第 6 节提供相应源码，并保留构建所用的配置、脚本和修改。
