# PHASE 13 — 포즈 샘플러 계약 게이트
#
# 프로브(animation_pose_contract_probe.cpp)를 엔진 헤더에 직접 컴파일해 실행한다.
# 라이브 씬도 자산도 GPU도 쓰지 않으므로 Editor 빌드가 필요 없다 — 그래서 -Exe 를
# 받지 않는다. 왜 명령이 아니라 프로브인지는 프로브 본문 주석에 있다.
#
# Debug/Release 를 둘 다 도는 이유는 hashing-string 게이트와 같다: 포즈 산술이
# 최적화나 어설션 제거에 기대지 않는다는 것까지 함께 재기 위해서다. 부동소수점
# 결과가 구성에 따라 갈리면 그 자체가 관측해야 할 사실이다.
param(
    [ValidateSet('Debug', 'Release', 'All')][string]$Configuration = 'All',
    [string]$VisualStudioInstallation = ''
)

$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\.."))

$probe = Join-Path $PSScriptRoot 'animation_pose_contract_probe.cpp'
$sampler = Join-Path $repoRoot 'Engine\RenderEngine\Assets\ModelAnimationSampler.cpp'
foreach ($required in @($probe, $sampler)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "필요한 파일이 없다: $required"
    }
}

if ([string]::IsNullOrWhiteSpace($VisualStudioInstallation)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} `
        'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
        throw 'vswhere.exe was not found.'
    }
    $installations = @(& $vswhere -latest -products '*' `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -property installationPath)
    if ($LASTEXITCODE -ne 0 -or $installations.Count -eq 0) {
        throw 'No Visual Studio installation with the x64 C++ toolchain was found.'
    }
    $VisualStudioInstallation = $installations[0]
}

$vcvars = Join-Path $VisualStudioInstallation 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path -LiteralPath $vcvars -PathType Leaf)) {
    throw "vcvars64.bat was not found: $vcvars"
}

$renderInclude = Join-Path $repoRoot 'Engine\RenderEngine'
$utilityInclude = Join-Path $repoRoot 'Engine\Utility_Framework'
$mathematicsInclude = Join-Path $repoRoot 'ThirdParty\Mathematics\include'
$manifestInclude = @(
    (Join-Path $repoRoot 'vcpkg_installed\x64-windows\x64-windows\include'),
    (Join-Path $repoRoot 'vcpkg_installed\x64-windows\include')
) | Where-Object { Test-Path -LiteralPath $_ -PathType Container } | Select-Object -First 1
if ([string]::IsNullOrWhiteSpace($manifestInclude)) {
    throw 'The vcpkg manifest install tree was not found. Restore dependencies first.'
}

$configurations = if ($Configuration -eq 'All') { @('Debug', 'Release') } else { @($Configuration) }

foreach ($current in $configurations) {
    $outputDirectory = Join-Path $repoRoot ("Build\Obj\AnimationPoseContract\x64-{0}" -f $current)
    New-Item -ItemType Directory -Path $outputDirectory -Force | Out-Null
    $executable = Join-Path $outputDirectory 'animation_pose_contract_probe.exe'

    $configurationArguments = if ($current -eq 'Debug') {
        '/MDd /Od /RTC1 /D_DEBUG'
    } else {
        '/MD /O2 /Ob2 /DNDEBUG'
    }

    # /wd4828: 엔진 헤더 주석 일부가 CP949 바이트로 남아 있다(별도 이관 대상).
    $command = 'call "' + $vcvars + '" >nul && cl.exe ' +
        '/nologo /TP /EHsc /std:c++latest /permissive- /Zc:__cplusplus ' +
        '/Zc:preprocessor /utf-8 /W4 /WX /wd4828 ' + $configurationArguments + ' ' +
        '/I"' + $renderInclude + '" /I"' + $utilityInclude + '" ' +
        '/I"' + $mathematicsInclude + '" ' +
        '/external:I"' + $manifestInclude + '" /external:W0 ' +
        '/Fo:"' + $outputDirectory + '\\" /Fe:"' + $executable + '" "' +
        $probe + '" "' + $sampler + '" && "' + $executable + '"'

    Write-Host "[POSE CONTRACT] compiling/running $current"
    & $env:ComSpec /d /s /c $command
    if ($LASTEXITCODE -ne 0) {
        throw "포즈 샘플러 계약 $current 실패 (exit $LASTEXITCODE)."
    }
}

Write-Host (('[POSE CONTRACT] {0} 통과.' -f ($configurations -join '/'))) -ForegroundColor Green
