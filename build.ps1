param(
    [string]$QtRoot = 'D:\Qt\6.9.1\mingw_64',
    [string]$FfmpegRoot = 'D:\ffmpeg\ffmpeg-7.1-full_build-shared',
    [string]$Tools = 'D:\Qt\Tools',
    [string]$OpenSslBin = 'D:\MiniConda\Library\bin',
    [string]$VcRuntimeBin = 'D:\MiniConda\Library\bin',
    [switch]$Package
)

$ErrorActionPreference = 'Stop'
$compiler = Join-Path $Tools 'mingw1310_64'
$qtBin = Join-Path $QtRoot 'bin'
$ninja = Join-Path $Tools 'Ninja'
$build = Join-Path $PSScriptRoot 'build'
$outRoot = Join-Path $PSScriptRoot 'dist'
$outputDir = Join-Path $outRoot 'SmartRemote'
$relayDir = Join-Path $outRoot 'SmartRemoteRelay'
$sslDlls = @('libssl-3-x64.dll', 'libcrypto-3-x64.dll')
$mediaDlls = @('avcodec-61.dll', 'avutil-59.dll', 'swscale-8.dll', 'swresample-5.dll')

function Assert-RemoteExit([string]$Step) {
    if ($LASTEXITCODE -ne 0) {
        throw "$Step failed (exit $LASTEXITCODE)"
    }
}

foreach ($path in @("$qtBin\qmake.exe", "$compiler\bin\g++.exe", "$ninja\ninja.exe",
        "$OpenSslBin\libssl-3-x64.dll", "$OpenSslBin\libcrypto-3-x64.dll")) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing dependency: $path" }
}

$savedEnv = @{}
foreach ($key in @('PATH','QT_PLUGIN_PATH','QML_IMPORT_PATH','QML2_IMPORT_PATH','QT_QPA_PLATFORM',
                    'QT_QUICK_BACKEND','QT_FORCE_STDERR_LOGGING','QT_QPA_FONTDIR')) {
    $savedEnv[$key] = [Environment]::GetEnvironmentVariable($key)
}
try {
    $env:PATH = "$compiler\bin;$ninja;$qtBin;$OpenSslBin;$VcRuntimeBin;$Tools\CMake_64\bin;$env:PATH"
    $env:QT_PLUGIN_PATH = "$QtRoot\plugins"
    $env:QML_IMPORT_PATH = "$QtRoot\qml"
    $env:QML2_IMPORT_PATH = $null
    $env:QT_QPA_FONTDIR = "$env:WINDIR\Fonts"
    $env:QT_FORCE_STDERR_LOGGING = '1'
    $options = @('-G','Ninja','-DCMAKE_BUILD_TYPE=Release','-DBUILD_TESTING=ON',
        "-DFFMPEG_ROOT=$FfmpegRoot", '-DRELAY_ONLY=OFF',
        "-DCMAKE_PREFIX_PATH=$QtRoot", "-DCMAKE_CXX_COMPILER=$compiler\bin\g++.exe")
    & cmake -S $PSScriptRoot -B $build @options
    Assert-RemoteExit 'Configure'
    & cmake --build $build --parallel 6
    Assert-RemoteExit 'Build'
    & ctest --test-dir $build --output-on-failure
    Assert-RemoteExit 'Tests'
    if (!$Package) { return }

    New-Item -ItemType Directory -Force -Path $outputDir | Out-Null
    $exe = Join-Path $outputDir 'SmartRemote.exe'
    try {
        Copy-Item -LiteralPath "$build\SmartRemote.exe" -Destination $exe -Force
    } catch [System.IO.IOException] {
        if (($_.Exception.HResult -band 65535) -notin 32, 33, 1224) { throw }
        # Leave the running client and its DLLs together. Keep the usual ZIP layout.
        $version = (Get-Item -LiteralPath "$build\SmartRemote.exe").VersionInfo.FileVersion
        $outputDir = Join-Path $outRoot "v$version\SmartRemote"
        if (Test-Path -LiteralPath "$outputDir\SmartRemote.exe") {
            $outputDir = Join-Path $outRoot ("v$version-" + (Get-Date -Format 'yyyyMMddHHmmss') + "\SmartRemote")
        }
        Write-Warning "Client in use. Deploying the new build to $outputDir"
        New-Item -ItemType Directory -Force -Path $outputDir | Out-Null
        $exe = Join-Path $outputDir 'SmartRemote.exe'
        Copy-Item -LiteralPath "$build\SmartRemote.exe" -Destination $exe -Force
    }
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
    foreach ($file in @('README.md','THIRD_PARTY.md')) {
        if (Test-Path -LiteralPath "$PSScriptRoot\$file") {
            Copy-Item -LiteralPath "$PSScriptRoot\$file" -Destination $outputDir -Force
        }
    }
    New-Item -ItemType Directory -Force -Path $relayDir | Out-Null
    foreach ($file in @('SmartRemoteRelay.exe','Qt6Network.dll','Qt6Core.dll',
            'libgcc_s_seh-1.dll','libstdc++-6.dll','libwinpthread-1.dll',
            'qt.conf','README.md','THIRD_PARTY.md')) {
        Copy-Item -LiteralPath "$outputDir\$file" -Destination $relayDir -Force
    }
    New-Item -ItemType Directory -Force -Path "$relayDir\licenses" | Out-Null
    foreach ($file in @('COPYING3','COPYING3.LIB','COPYING.RUNTIME','COPYING.MinGW-w64-runtime.txt','COPYING')) {
        Copy-Item -LiteralPath "$notices\$file" -Destination "$relayDir\licenses" -Force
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
    & "$relayDir\SmartRemoteRelay.exe" --help | Out-Null
    Assert-RemoteExit 'Portable relay self-test'
    $relayZip = Join-Path $outRoot 'SmartRemoteRelay-Windows-x64.zip'
    Compress-Archive -LiteralPath $relayDir -DestinationPath $relayZip -Force
    $zip = Join-Path $outRoot 'SmartRemote-Windows-x64.zip'
    Compress-Archive -LiteralPath $outputDir -DestinationPath $zip -Force
    $sources = @('src','qml','tests','CMakeLists.txt','build.ps1','.gitignore','README.md','THIRD_PARTY.md') |
        ForEach-Object { Join-Path $PSScriptRoot $_ }
    $sourceZip = Join-Path $outRoot 'SmartRemote-Source.zip'
    Compress-Archive -LiteralPath $sources -DestinationPath $sourceZip -Force
    Write-Host "Verified package: $zip"
    Write-Host "Portable client: $exe"
    Write-Host "Relay package: $relayZip"
    Write-Host "Source package: $sourceZip"
} finally {
    foreach ($key in $savedEnv.Keys) {
        [Environment]::SetEnvironmentVariable($key, $savedEnv[$key])
    }
}
