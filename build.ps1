param(
    [string]$QtRoot = 'D:\Qt\6.9.1\mingw_64',
    [string]$FfmpegRoot = 'D:\ffmpeg\ffmpeg-7.1-full_build-shared',
    [string]$Tools = 'D:\Qt\Tools',
    [string]$OpenSslBin = 'D:\MiniConda\pkgs\openssl-3.5.10-hbb43b14_0\Library\bin',
    [string]$VcRuntimeBin = 'D:\MiniConda\pkgs\vc14_runtime-14.44.35208-h4927774_12\Library\bin',
    [switch]$Package,
    [switch]$ConsoleServiceInstaller,
    [string]$DefaultServer = $env:SMART_REMOTE_SERVER,
    [string]$DefaultPin = $env:SMART_REMOTE_PIN,
    [switch]$Installer,
    [string]$MakeNsis = (Join-Path $PSScriptRoot 'build-tools\nsis-3.13\Bin\makensis.exe'),
    [string]$PackageDir = (Join-Path $PSScriptRoot 'dist')
)

$ErrorActionPreference = 'Stop'
$compiler = Join-Path $Tools 'mingw1310_64'
$qtBin = Join-Path $QtRoot 'bin'
$ninja = Join-Path $Tools 'Ninja'
$build = Join-Path $PSScriptRoot 'build'
$outRoot = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($PackageDir)
$stage = Join-Path $outRoot ('package-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
$outputDir = Join-Path $stage 'SmartRemote'
$relayDir = Join-Path $stage 'SmartRemoteRelay'
$sslDlls = @('libssl-3-x64.dll', 'libcrypto-3-x64.dll')
$mediaDlls = @('avcodec-61.dll', 'avutil-59.dll', 'swscale-8.dll', 'swresample-5.dll')

function Assert-RemoteExit([string]$Step) {
    if ($LASTEXITCODE -ne 0) {
        throw "$Step failed (exit $LASTEXITCODE)"
    }
}

foreach ($path in @("$qtBin\qmake.exe", "$compiler\bin\g++.exe", "$ninja\ninja.exe",
        "$OpenSslBin\libssl-3-x64.dll", "$OpenSslBin\libcrypto-3-x64.dll", "$OpenSslBin\..\include\openssl\evp.h")) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing dependency: $path" }
}

$savedEnv = @{}
foreach ($key in @('PATH','QT_PLUGIN_PATH','QML_IMPORT_PATH','QML2_IMPORT_PATH','QT_QPA_PLATFORM',
                    'QT_QUICK_BACKEND','QT_FORCE_STDERR_LOGGING','QT_QPA_FONTDIR','SR_TEST_RELEASE_DIR')) {
    $savedEnv[$key] = [Environment]::GetEnvironmentVariable($key)
}
try {
    $env:PATH = "$compiler\bin;$ninja;$qtBin;$OpenSslBin;$VcRuntimeBin;$Tools\CMake_64\bin;$env:PATH"
    $env:QT_PLUGIN_PATH = "$QtRoot\plugins"
    $env:QML_IMPORT_PATH = "$QtRoot\qml"
    $env:QML2_IMPORT_PATH = $null
    $env:QT_QPA_FONTDIR = "$env:WINDIR\Fonts"
    $env:QT_FORCE_STDERR_LOGGING = '1'
    $env:SR_TEST_RELEASE_DIR = $null
    $options = @('-G','Ninja','-DCMAKE_BUILD_TYPE=Release','-DBUILD_TESTING=ON',
        "-DFFMPEG_ROOT=$FfmpegRoot", '-DSR_PRODUCT=desktop', '-DRELAY_ONLY=OFF',
        "-DOPENSSL_ROOT_DIR=$OpenSslBin\..", "-DOPENSSL_INCLUDE_DIR:PATH=$OpenSslBin\..\include",
        '-ULIB_EAY', '-USSL_EAY', '-UOPENSSL_CRYPTO_LIBRARY',
        "-DCMAKE_PREFIX_PATH=$QtRoot", "-DCMAKE_CXX_COMPILER=$compiler\bin\g++.exe")
    if ($DefaultServer -or $DefaultPin) {
        $options += @("-DSMART_REMOTE_SERVER:STRING=$DefaultServer", "-DSMART_REMOTE_PIN:STRING=$DefaultPin")
    } else {
        $options += @('-USMART_REMOTE_SERVER','-USMART_REMOTE_PIN')
    }
    & cmake -S $PSScriptRoot -B $build @options
    Assert-RemoteExit 'Configure'
    & cmake --build $build --parallel 6
    Assert-RemoteExit 'Build'
    & ctest --test-dir $build --output-on-failure
    Assert-RemoteExit 'Tests'
    # Separate opt-in artifact. The user-mode installer and portable client
    # never install a service, run this MSI, or require its presence.
    if ($ConsoleServiceInstaller) {
        & "$PSScriptRoot\release\console\Package.ps1" -ServiceExe "$build\SmartRemoteConsole.exe" -OutputDir $outRoot
    }
    if (!$Package -and !$Installer) { return }

    New-Item -ItemType Directory -Force -Path $outputDir | Out-Null
    $exe = Join-Path $outputDir 'SmartRemote.exe'
    # Always use fresh staging directories. Never archive an operator's live
    # installation, which may contain account data or TLS private keys.
    Copy-Item -LiteralPath "$build\SmartRemote.exe" -Destination $exe -Force
    Copy-Item -LiteralPath "$build\SmartRemoteDesktopAgent.exe" -Destination $outputDir -Force
    Copy-Item -LiteralPath "$build\SmartRemoteRelay.exe" -Destination $outputDir -Force
    foreach ($dll in $mediaDlls) {
        Copy-Item -LiteralPath "$qtBin\$dll" -Destination $outputDir -Force
    }
    $deployArgs = @('--release','--no-translations','--no-opengl-sw','--no-system-dxc-compiler',
        '--no-system-d3d-compiler','--force-openssl','--skip-plugin-types','qmltooling,generic',
        '--exclude-plugins','qschannelbackend,qcertonlybackend',
        '--qmldir',"$PSScriptRoot\qml",$exe)
    & "$qtBin\windeployqt.exe" @deployArgs | Out-Null
    Assert-RemoteExit 'Qt deployment'
    foreach ($dll in $sslDlls) {
        Copy-Item -LiteralPath "$OpenSslBin\$dll" -Destination $outputDir -Force
    }
    if (Test-Path -LiteralPath "$VcRuntimeBin\vcruntime140.dll") {
        Copy-Item -LiteralPath "$VcRuntimeBin\vcruntime140.dll" -Destination $outputDir -Force
    }
    @('[Paths]', 'Prefix=.', 'Plugins=.', 'QmlImports=qml') |
        Set-Content -LiteralPath "$outputDir\qt.conf" -Encoding ascii

    $notices = Join-Path $outputDir 'licenses'
    New-Item -ItemType Directory -Path $notices -Force | Out-Null
    foreach ($file in @('gcc\COPYING3','gcc\COPYING3.LIB','gcc\COPYING.RUNTIME','gcc\COPYING.LIB',
            'mingw-w64\COPYING.MinGW-w64-runtime.txt','winpthreads\COPYING')) {
        $source = Join-Path "$compiler\licenses" $file
        if (Test-Path -LiteralPath $source) { Copy-Item -LiteralPath $source -Destination $notices -Force }
    }
    $sslLicense = Join-Path $OpenSslBin '..\..\info\licenses\LICENSE.txt'
    if (Test-Path -LiteralPath $sslLicense) {
        Copy-Item -LiteralPath $sslLicense -Destination "$notices\OpenSSL.txt" -Force
    }
    $vcLicense = Join-Path $VcRuntimeBin '..\..\info\licenses\LICENSE.TXT'
    if (Test-Path -LiteralPath $vcLicense) {
        Copy-Item -LiteralPath $vcLicense -Destination "$notices\VC-Runtime.txt" -Force
    }
    foreach ($file in @('README.md','THIRD_PARTY.md','Start-Campus.ps1')) {
        if (Test-Path -LiteralPath "$PSScriptRoot\$file") {
            Copy-Item -LiteralPath "$PSScriptRoot\$file" -Destination $outputDir -Force
        }
    }
    New-Item -ItemType Directory -Force -Path $relayDir | Out-Null
    Copy-Item -LiteralPath "$PSScriptRoot\deploy\feedback.py" -Destination $relayDir
    foreach ($dir in @($outputDir, $relayDir)) {
        $screens = Join-Path $dir 'docs\screenshots'
        New-Item -ItemType Directory -Path $screens -Force | Out-Null
        Copy-Item -LiteralPath "$PSScriptRoot\docs\cloud.md" -Destination "$dir\docs\cloud.md"
        Get-ChildItem -LiteralPath "$PSScriptRoot\docs\screenshots" -Filter '*.png' -File |
            Copy-Item -Destination $screens
    }
    foreach ($file in @('SmartRemoteRelay.exe','Qt6Network.dll','Qt6Core.dll',
            'libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll',
            'qt.conf','README.md','THIRD_PARTY.md','Start-Campus.ps1') + $sslDlls) {
        Copy-Item -LiteralPath "$outputDir\$file" -Destination $relayDir -Force
    }
    New-Item -ItemType Directory -Force -Path "$relayDir\licenses" | Out-Null
    Copy-Item -LiteralPath "$outputDir\tls" -Destination "$relayDir\tls" -Recurse
    if (Test-Path -LiteralPath "$outputDir\vcruntime140.dll") {
        Copy-Item -LiteralPath "$outputDir\vcruntime140.dll" -Destination $relayDir
    }
    foreach ($file in @('COPYING3','COPYING3.LIB','COPYING.RUNTIME','COPYING.MinGW-w64-runtime.txt','COPYING','OpenSSL.txt','VC-Runtime.txt')) {
        if (!(Test-Path -LiteralPath "$notices\$file")) { continue }
        Copy-Item -LiteralPath "$notices\$file" -Destination "$relayDir\licenses" -Force
    }

    # SQLite belongs to the standalone hub and the combined portable zip only.
    foreach ($dir in @($outputDir, $relayDir)) {
        New-Item -ItemType Directory -Force -Path "$dir\sqldrivers" | Out-Null
        Copy-Item -LiteralPath "$qtBin\Qt6Sql.dll" -Destination $dir -Force
        Copy-Item -LiteralPath "$QtRoot\plugins\sqldrivers\qsqlite.dll" -Destination "$dir\sqldrivers" -Force
    }
    # No Qt, compiler, Python or OpenSSL paths during verification.
    $env:PATH = "$env:SystemRoot\System32;$env:SystemRoot"
    $env:QT_PLUGIN_PATH = $null
    $env:QML_IMPORT_PATH = $null
    $env:QT_QPA_PLATFORM = 'windows'
    $env:QT_QUICK_BACKEND = $null
    $env:QT_QPA_FONTDIR = $null
    & $exe --self-test | Out-Null
    Assert-RemoteExit 'Portable application self-test'
    & "$outputDir\SmartRemoteDesktopAgent.exe" --self-test | Out-Null
    Assert-RemoteExit 'Portable desktop agent self-test'
    & "$relayDir\SmartRemoteRelay.exe" --check --port 49574 --signal-port 49575
    Assert-RemoteExit 'Portable relay self-test'
    $relayZip = Join-Path $outRoot 'SmartRemoteRelay-Windows-x64.zip'
    Compress-Archive -LiteralPath $relayDir -DestinationPath $relayZip -Force
    $zip = Join-Path $outRoot 'SmartRemote-Windows-x64.zip'
    Compress-Archive -LiteralPath $outputDir -DestinationPath $zip -Force
    $sources = @('src','sdk','transport','bindings','qml','tests','docs','release','deploy','CMakeLists.txt','build.ps1','Start-Campus.ps1','.gitignore','.gitattributes','README.md','THIRD_PARTY.md') |
        ForEach-Object { Join-Path $PSScriptRoot $_ }
    $sourceZip = Join-Path $outRoot 'SmartRemote-Source.zip'
    foreach ($item in $sources) {
        if (!(Test-Path -LiteralPath $item -PathType Container)) { continue }
        $private = Get-ChildItem -LiteralPath $item -File -Recurse -Force | Where-Object {
            $_.Name -match '^(identity\.pem|accounts\.sqlite3.*|accounts\.json(\.lock)?|account\.dat)$'
        }
        if ($private) { throw "Private hub or client data in source tree: $item" }
    }
    # Android Studio keeps per-user paths, build outputs and signing material
    # under apps/. Stage only project sources and the Gradle wrapper.
    $androidSource = Join-Path $stage 'apps\android'
    New-Item -ItemType Directory -Force -Path "$androidSource\app" | Out-Null
    foreach ($file in @('build.gradle.kts','settings.gradle.kts','gradle.properties','gradlew',
                        'gradlew.bat','gradle','build-openssl.sh','prepare-decoder.cmake','app\build.gradle.kts','app\src')) {
        Copy-Item -LiteralPath "$PSScriptRoot\apps\android\$file" -Destination "$androidSource\$file" -Recurse
    }
    $sources += (Join-Path $stage 'apps')
    Compress-Archive -LiteralPath $sources -DestinationPath $sourceZip -Force
    Write-Host "Verified package: $zip"
    Write-Host "Portable client: $exe"
    Write-Host "Relay package: $relayZip"
    Write-Host "Portable hub: $relayDir\SmartRemoteRelay.exe"
    Write-Host "Source package: $sourceZip"
    if ($Installer) {
        & "$PSScriptRoot\release\Package.ps1" -ClientDir $outputDir -OutputDir $outRoot -MakeNsis $MakeNsis
        $env:PATH = "$compiler\bin;$ninja;$qtBin;$OpenSslBin;$VcRuntimeBin;$Tools\CMake_64\bin;$env:PATH"
        $env:QT_PLUGIN_PATH = "$QtRoot\plugins"
        $env:QML_IMPORT_PATH = "$QtRoot\qml"
        $env:QT_QPA_FONTDIR = "$env:WINDIR\Fonts"
        $env:SR_TEST_RELEASE_DIR = $outRoot
        & ctest --test-dir $build -R '^(update|peerupdate|ui)_tests$' --output-on-failure
        Assert-RemoteExit 'Signed release and update UI tests'
        & "$PSScriptRoot\release\Test-Installer.ps1" -OutputDir $outRoot
        $env:PATH = $savedEnv['PATH']
        if ((Test-Path -LiteralPath "$PSScriptRoot\.git") -and (Get-Command git -ErrorAction SilentlyContinue)) {
            & "$PSScriptRoot\release\Publish.ps1" -RecordBuild -PackageDir $outRoot
        }
    }
} finally {
    foreach ($key in $savedEnv.Keys) {
        [Environment]::SetEnvironmentVariable($key, $savedEnv[$key])
    }
}
