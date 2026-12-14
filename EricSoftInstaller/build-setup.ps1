param(
    [string]$Config = 'installer.yaml',
    [Parameter(Mandatory)][string]$PayloadPath,
    [string]$DestinationPath,
    [string]$MinizArchive,
    [ValidatePattern('\A[0-9a-fA-F]{40}\z')][string]$SignCertificateThumbprint,
    [string]$TimestampUrl = 'http://timestamp.digicert.com',
    [switch]$VerifyRecovery
)
$ErrorActionPreference = 'Stop'
Import-Module "$PSScriptRoot/Configuration.psm1" -Force
$configuration = Read-InstallerConfig $Config
$settings = $configuration.Settings
if ($VerifyRecovery -and $configuration.MachineInstall) { throw 'Recovery fixtures use an isolated per-user registry.' }
if ($SignCertificateThumbprint) {
    $certificate = Get-Item -LiteralPath "Cert:\CurrentUser\My\$SignCertificateThumbprint"
    $publisher = $certificate.GetCertHashString([Security.Cryptography.HashAlgorithmName]::SHA256)
    $settings.trustedPublisherSha256 = @($settings.trustedPublisherSha256) + $publisher
}
$Version = $settings.version
$repo = Join-Path $PSScriptRoot 'native'
$intermediate = Join-Path ([IO.Path]::GetTempPath()) ('EricSoftInstaller-' + [guid]::NewGuid().ToString('N'))
$payload = Get-Item -LiteralPath (Expand-InstallerPath $PayloadPath $settings)
if ($DestinationPath) {
    $DestinationPath = Expand-InstallerPath $DestinationPath $settings
} else {
    $parent = if ($payload.PSIsContainer) { $payload.Parent.FullName } else { $payload.DirectoryName }
    $name = [IO.Path]::GetFileNameWithoutExtension($settings.mainExecutable)
    $suffix = if ($Version) { "_$Version" } else { '' }
    $DestinationPath = Join-Path $parent "$($name)_Setup$suffix.exe"
}
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($DestinationPath)
if ($destination -ieq $payload.FullName -or ($payload.PSIsContainer -and
        $destination.StartsWith($payload.FullName.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase))) {
    throw 'The installer destination must be outside the payload.'
}
function Compile([string]$Source, [string]$Name, [string[]]$Extra = @()) {
    $object = Join-Path $intermediate "$Name.obj"
    $sourcePath = if ([IO.Path]::IsPathFullyQualified($Source)) { $Source } else { Join-Path $repo $Source }
    & cl.exe @common @Extra /c $sourcePath "/Fo$object" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Native compilation failed: $Source" }
    return $object
}
function Build-Resource([string]$Name, [string]$Uninstaller) {
    $resource = Join-Path $intermediate "$Name.rc"
    $fileVersion = if (-not $Version) { '0.0.0.0' } elseif ($Version.Split('.').Count -eq 3) { $Version + '.0' } else { $Version }
    $lines = @(
        '#include <windows.h>',
        ('103 RCDATA "' + (Join-Path $thirdParty 'LICENSE').Replace('\', '\\') + '"'),
        ('1 24 "' + (Join-Path $repo 'setup/setup.manifest').Replace('\', '\\') + '"'),
        '1 VERSIONINFO', ('FILEVERSION ' + $fileVersion.Replace('.', ',')), ('PRODUCTVERSION ' + $fileVersion.Replace('.', ',')),
        'FILEOS VOS_NT_WINDOWS32', 'FILETYPE VFT_APP', 'BEGIN', 'BLOCK "StringFileInfo"', 'BEGIN', 'BLOCK "040904B0"', 'BEGIN',
        ('VALUE "FileDescription", "' + $settings.productName + ' ' + $Name + '\0"'),
        ('VALUE "ProductName", "' + $settings.productName + '\0"'),
        ('VALUE "ESIVersion", "' + $configuration.EngineVersion + '\0"')
    )
    if ($settings.publisher) { $lines += 'VALUE "CompanyName", "' + $settings.publisher + '\0"' }
    if ($Version) { $lines += ('VALUE "FileVersion", "' + $fileVersion + '\0"'), ('VALUE "ProductVersion", "' + $Version + '\0"') }
    $lines += 'END', 'END', 'BLOCK "VarFileInfo"', 'BEGIN', 'VALUE "Translation", 0x409, 1200', 'END', 'END'
    if ($Uninstaller) { $lines += '102 RCDATA "' + $Uninstaller.Replace('\', '\\') + '"' }
    $baseLines = $lines
    if ($configuration.Icon) { $lines += '100 ICON "' + $configuration.Icon.Replace('\', '\\') + '"' }
    [IO.File]::WriteAllLines($resource, $lines, [Text.UTF8Encoding]::new($false))
    $compiled = Join-Path $intermediate "$Name.res"
    $PSNativeCommandUseErrorActionPreference = $false
    $diagnostics = & rc.exe /nologo /c65001 "/fo$compiled" $resource 2>&1
    if ($LASTEXITCODE -ne 0 -and $configuration.Icon) {
        [IO.File]::WriteAllLines($resource, $baseLines, [Text.UTF8Encoding]::new($false))
        $diagnostics = & rc.exe /nologo /c65001 "/fo$compiled" $resource 2>&1
        if ($LASTEXITCODE -eq 0) { $configuration.Icon = $null }
    }
    $diagnostics | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Native resource compilation failed: $Name" }
    return $compiled
}
function Link([string]$Name, [string[]]$Objects, [string]$Resource, [string]$Subsystem = 'WINDOWS') {
    $destination = Join-Path $intermediate "$Name.exe"
    & link.exe /NOLOGO /LTCG /OPT:REF /OPT:ICF /DYNAMICBASE /NXCOMPAT /GUARD:CF "/MACHINE:$($settings.architecture)" "/SUBSYSTEM:$Subsystem" /MANIFEST:NO "/OUT:$destination" @Objects $Resource kernel32.lib user32.lib gdi32.lib gdiplus.lib shell32.lib ole32.lib oleaut32.lib advapi32.lib propsys.lib uuid.lib bcrypt.lib comctl32.lib dwmapi.lib uxtheme.lib version.lib rstrtmgr.lib wintrust.lib crypt32.lib | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Native link failed: $Name" }
    return $destination
}
function Sign-InstallerFile([string]$Path) {
    if (-not $SignCertificateThumbprint) { return }
    & signtool.exe sign /sha1 $SignCertificateThumbprint /fd SHA256 /tr $TimestampUrl /td SHA256 $Path | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Code signing failed: $Path" }
    & signtool.exe verify /pa /v $Path | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "Signature verification failed: $Path" }
}

New-Item -ItemType Directory -Path $intermediate | Out-Null
try {
    $sourceZip = $payload.FullName
    if ($payload.PSIsContainer) {
        if ($payload.Attributes -band [IO.FileAttributes]::ReparsePoint -or
            (Get-ChildItem -LiteralPath $payload.FullName -Recurse -Force | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint })) {
            throw 'The payload directory contains a reparse point.'
        }
        $sourceZip = Join-Path $intermediate 'payload.zip'
        [IO.Compression.ZipFile]::CreateFromDirectory($payload.FullName, $sourceZip)
    }
    $source = [IO.Compression.ZipFile]::OpenRead($sourceZip)
    try { Assert-PayloadEntries $source.Entries $settings } finally { $source.Dispose() }
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
    $vcComponent = if ($settings.architecture -eq 'arm64') { 'Microsoft.VisualStudio.Component.VC.Tools.ARM64' } else { 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' }
    $visualStudio = & $vswhere -latest -products '*' -requires $vcComponent -property installationPath
    if ($LASTEXITCODE -ne 0 -or -not $visualStudio) { throw "Visual C++ $($settings.architecture) build tools are required." }
    Import-Module (Join-Path $visualStudio 'Common7/Tools/Microsoft.VisualStudio.DevShell.dll')
    Enter-VsDevShell -VsInstallPath $visualStudio -SkipAutomaticLocation -DevCmdArguments "-arch=$($settings.architecture) -host_arch=x64" | Out-Null
    $sourceArchive = if ($MinizArchive) {
        (Get-Item -LiteralPath (Expand-InstallerPath $MinizArchive $settings)).FullName
    } else { Join-Path $intermediate 'miniz-3.1.2.zip' }
    $sourceHash = 'f0446d863f9c19926ad9483c523fdc42e42b8d4a6a431d27e09d49c79a140d9a'
    if (-not $MinizArchive) {
        Invoke-WebRequest 'https://github.com/richgel999/miniz/releases/download/3.1.2/miniz-3.1.2.zip' -OutFile $sourceArchive -TimeoutSec 60
    }
    if ((Get-FileHash -LiteralPath $sourceArchive -Algorithm SHA256).Hash.ToLowerInvariant() -ne $sourceHash) { throw 'miniz source integrity check failed.' }
    $thirdParty = Join-Path $intermediate 'miniz'
    [IO.Compression.ZipFile]::ExtractToDirectory($sourceArchive, $thirdParty)
    $versionHeader = Join-Path $intermediate 'InstallerProfile.h'
    Write-NativeProfile $configuration $versionHeader
    $common = @('/nologo', '/std:c++20', '/O1', '/GL', '/Gy', '/Gw', '/MT', '/EHsc', '/utf-8', '/W4', '/WX', '/DUNICODE', '/D_UNICODE', '/D_WIN32_WINNT=0x0A00', '/DWINVER=0x0A00', '/D_CRT_SECURE_NO_WARNINGS', "/FI$versionHeader", "/I$thirdParty", '/DMINIZ_NO_ARCHIVE_WRITING_APIS', '/DMINIZ_NO_ZLIB_APIS', '/DMINIZ_NO_STDIO')
    $shared = Compile 'setup.core/Installation.cpp' 'Installation'
    $transaction = Compile 'setup.core/Transaction.cpp' 'Transaction'
    $window = Compile 'setup/Window.cpp' 'Window'
    $uninstall = Compile 'setup.core/Uninstaller.cpp' 'Uninstaller'
    $uninstallEntry = Compile 'setup/Entry.cpp' 'UninstallEntry' @('/DSETUP_UNINSTALL')
    $uninstallResource = Build-Resource 'Uninstall' ''
    $uninstallPath = Link 'Uninstall' @($shared, $transaction, $window, $uninstall, $uninstallEntry) $uninstallResource
    Sign-InstallerFile $uninstallPath
    $compression = Join-Path $intermediate 'miniz.obj'
    & cl.exe /nologo /O1 /GL /Gy /Gw /MT /TC /W0 /D_CRT_SECURE_NO_WARNINGS /DMINIZ_NO_ARCHIVE_WRITING_APIS /DMINIZ_NO_ZLIB_APIS /DMINIZ_NO_STDIO /c (Join-Path $thirdParty 'miniz.c') "/Fo$compression"
    if ($LASTEXITCODE -ne 0) { throw 'Native ZIP library compilation failed.' }
    $install = Compile 'setup.core/Installer.cpp' 'Installer'
    $setupDefines = @()
    $pageObjects = @{}
    foreach ($page in @(
        @{ File = $configuration.HomeFile; Name = 'HomePage'; Define = '/DSETUP_HOME_PAGE' },
        @{ File = $configuration.EulaFile; Name = 'EulaPage'; Define = '/DSETUP_EULA_PAGE' },
        @{ File = $configuration.CustomFile; Name = 'CustomPage'; Define = '/DSETUP_CUSTOM_PAGE' }
    )) {
        if (-not $page.File) { continue }
        $setupDefines += $page.Define
        if (-not $pageObjects.ContainsKey($page.File)) {
            $pageObjects[$page.File] = Compile $page.File $page.Name @('/I' + (Join-Path $repo 'setup'))
        }
    }
    $entry = Compile 'setup/Entry.cpp' 'SetupEntry' $setupDefines
    $resource = Build-Resource 'Setup' $uninstallPath
    $installerPath = Link 'Setup' (@($shared, $transaction, $window, $install, $uninstall, $entry, $compression) + @($pageObjects.Values)) $resource
    Add-SetupPayload $installerPath $sourceZip $settings
    Sign-InstallerFile $installerPath
    if ($VerifyRecovery) {
        $tests = Compile 'Test/RecoveryTests.cpp' 'RecoveryTests'
        $testShared = Compile 'setup.core/Installation.cpp' 'TestInstallation' @('/DSETUP_RECOVERY_TEST')
        $testPath = Link 'RecoveryTests' @($testShared, $transaction, $install, $uninstall, $tests, $compression) $resource 'CONSOLE'
        & $testPath $installerPath
        if ($LASTEXITCODE -ne 0) { throw 'Native transaction recovery tests failed.' }
    }
    $null = [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination))
    [IO.File]::Move($installerPath, $destination, $true)
    Get-Item -LiteralPath $destination
} finally {
    Remove-BuildWorkspace $intermediate
}
