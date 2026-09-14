# PHASE 13 S1 — 애니메이션 비용 기선 측정기
#
# 회귀 게이트가 아니라 **측정기**다. 통과/실패를 판정하지 않고 수치를 낸다
# (게이트로 굳히는 것은 S7 몫이다 — 그때 이 산출물이 기준선이 된다).
#
# 재는 축 넷:
#   prepareMs      직렬 준비(스냅샷·필터·generation 사본)
#   parallelMs     병렬 구간 벽시계
#   commitMs       barrier 뒤 직렬 커밋(포즈 게시·소켓)
#   instanceSumMs  인스턴스별 코어 시간의 합 — parallelMs 와의 비가 곧 병렬도
#
# ★ instanceSumMs / parallelMs 를 굳이 함께 내는 이유.
#   FlowPool 채택 후 애니메이션 틱이 전용 풀 대비 44% 느리게 측정됐고 원인이
#   규명되지 않았다(ThirdParty/FlowPool/PROVENANCE.md). 총량 하나로는 "일이
#   느려졌다"와 "분배가 새고 있다"가 같은 숫자다. 두 축을 나누면 갈린다.
#
# ★ 반드시 Release 로 잰다(perf-measure-release-only).
#   Debug 는 같은 조건에서 25배 느리고 규모별 개선 방향까지 뒤집는다. 기본
#   실행 파일을 Release 로 둔 것은 그래서이고, Debug 를 넘기면 경고한다.
param(
    [string]$Exe = "",
    [int[]]$Counts = @(10, 50, 100),
    [int]$Samples = 8,
    [string]$Model = "SU_Mythic",
    [string]$Work = $env:TEMP,
    [int]$TimeoutSec = 600,
    [string]$OutTsv = ""
)

$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\.."))

if ([string]::IsNullOrEmpty($Exe)) {
    $Exe = Join-Path $repoRoot "Bin\x64-Release\Editor\CreatorEditor.exe"
}
if (-not (Test-Path $Exe)) { "실행 파일이 없다: $Exe"; exit 1 }
$Exe = (Resolve-Path -LiteralPath $Exe).Path
if ($Exe -match 'x64-Debug') {
    Write-Warning "Debug 바이너리로 재고 있다 — 이 수치는 기선으로 쓸 수 없다(Debug 는 25배 느리고 규모별 방향까지 뒤집는다)."
}

$scene = Join-Path $repoRoot "Dynamic_CPP\Assets\Scenes\FT_Primitives.creator"
$template = Join-Path $repoRoot "scripts\animation_cost_baseline.txt"
foreach ($required in @($scene, $template)) {
    if (-not (Test-Path $required)) { "필요한 파일이 없다: $required"; exit 1 }
}
if ([string]::IsNullOrEmpty($OutTsv)) {
    $OutTsv = Join-Path $repoRoot "Tools\regression\animation_cost.measured.tsv"
}

function Get-Median([double[]]$values) {
    if ($values.Count -eq 0) { return [double]::NaN }
    $sorted = $values | Sort-Object
    $mid = [int]([Math]::Floor($sorted.Count / 2))
    if ($sorted.Count % 2 -eq 1) { return $sorted[$mid] }
    return ($sorted[$mid - 1] + $sorted[$mid]) / 2.0
}

$rows = @()
foreach ($count in $Counts) {
    $placements = (1..$count | ForEach-Object { "model.place $Model" }) -join "`n"
    # 표본마다 사이를 띄운다 — 연속으로 찍으면 같은 프레임의 스냅샷을 두 번 읽는다.
    # ($sampleBlock 이라 부르는 이유: PowerShell 변수는 대소문자를 구분하지 않아
    #  $samples 는 파라미터 $Samples 를 덮어쓴다.)
    $sampleBlock = (1..$Samples | ForEach-Object { "animator.status`nwait 15" }) -join "`n"

    $scenario = Join-Path $Work "animation_cost_$count.txt"
    $stdout = Join-Path $Work "animation_cost_$count.out.log"
    $stderr = Join-Path $Work "animation_cost_$count.err.log"
    (Get-Content $template -Raw).
        Replace('__SCENE__', $scene.Replace('\', '/')).
        Replace('__PLACEMENTS__', $placements).
        Replace('__SAMPLES__', $sampleBlock) |
        Set-Content -LiteralPath $scenario -Encoding UTF8

    Write-Host "[$count 체] 측정 중..."
    $proc = Start-Process -FilePath $Exe -ArgumentList @("--commandlet-script", $scenario) `
        -WorkingDirectory $repoRoot -WindowStyle Hidden `
        -RedirectStandardOutput $stdout -RedirectStandardError $stderr -PassThru
    if (-not $proc.WaitForExit($TimeoutSec * 1000)) {
        Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        "$TimeoutSec 초 내에 끝나지 않았다 ($count 체). 로그: $stdout"
        exit 1
    }

    $log = Get-Content $stdout -Raw
    # $found 라 부른다 — $matches 는 PowerShell 자동 변수다.
    $found = [regex]::Matches($log,
        'animtick sample=(\d+) prepareMs=([\d.]+) parallelMs=([\d.]+) commitMs=([\d.]+) totalMs=([\d.]+) instanceSumMs=([\d.]+) registered=(\d+) ticked=(\d+) bones=(\d+)')
    if ($found.Count -eq 0) {
        "animtick 표본이 없다 ($count 체) — 로그: $stdout"
        exit 1
    }

    # ★ ticked == count 인 표본만 쓴다.
    #
    #   커맨드렛의 실행 순서는 시나리오의 줄 순서와 같지 않다. 실측(N=10):
    #   `wait 240` 이전에 animator.status 표본 넷이 ticked=8 로 먼저 찍혔고,
    #   그 뒤 배치가 끝난 정상 상태 표본이 ticked=10 으로 나왔다. 명령마다
    #   비용 등급(immediate/frames)이 달라 큐에서 갈리는 것으로 보이는데,
    #   원인 규명은 이 측정의 범위 밖이다.
    #
    #   그래서 "충분히 기다렸으니 정상 상태겠지"에 기대지 않는다 — N 체가
    #   실제로 돌고 있었다는 것을 **표본 자체가 말하게** 한다. 섞여 든 배치
    #   도중 표본을 중앙값에 넣으면 곡선이 N 이 작은 쪽으로 끌린다.
    $usable = @($found | Where-Object { [int]$_.Groups[8].Value -eq $count })
    if ($usable.Count -eq 0) {
        $observed = ($found | ForEach-Object { $_.Groups[8].Value }) -join ','
        "[$count 체] ticked=$count 인 표본이 없다 (관측된 ticked: $observed) — 로그: $stdout"
        exit 1
    }
    # 그 중 첫 표본은 버린다 — 마지막 배치 직후의 일회성 비용(첫 바인딩·첫
    # 팔레트)이 실릴 수 있다.
    if ($usable.Count -gt 2) { $usable = $usable[1..($usable.Count - 1)] }

    $ticked = [int]$usable[-1].Groups[8].Value
    $bones = [int]$usable[-1].Groups[9].Value

    $row = [pscustomobject]@{
        Count         = $count
        Ticked        = $ticked
        Bones         = $bones
        PrepareMs     = [Math]::Round((Get-Median ($usable | ForEach-Object { [double]$_.Groups[2].Value })), 4)
        ParallelMs    = [Math]::Round((Get-Median ($usable | ForEach-Object { [double]$_.Groups[3].Value })), 4)
        CommitMs      = [Math]::Round((Get-Median ($usable | ForEach-Object { [double]$_.Groups[4].Value })), 4)
        TotalMs       = [Math]::Round((Get-Median ($usable | ForEach-Object { [double]$_.Groups[5].Value })), 4)
        InstanceSumMs = [Math]::Round((Get-Median ($usable | ForEach-Object { [double]$_.Groups[6].Value })), 4)
        Samples       = $usable.Count
    }
    $row | Add-Member -NotePropertyName Speedup -NotePropertyValue (
        $(if ($row.ParallelMs -gt 0) { [Math]::Round($row.InstanceSumMs / $row.ParallelMs, 2) } else { 0 }))
    $row | Add-Member -NotePropertyName PerInstanceUs -NotePropertyValue (
        $(if ($ticked -gt 0) { [Math]::Round($row.InstanceSumMs * 1000.0 / $ticked, 1) } else { 0 }))
    $rows += $row
    Write-Host ("  ticked={0} bones={1} total={2}ms (prepare {3} / parallel {4} / commit {5}) instanceSum={6}ms 병렬도={7}x" -f `
        $row.Ticked, $row.Bones, $row.TotalMs, $row.PrepareMs, $row.ParallelMs, $row.CommitMs, $row.InstanceSumMs, $row.Speedup)
}

$rows | Format-Table -AutoSize | Out-String | Write-Host

# ★ 각 열은 그 열의 중앙값이다 — 같은 프레임의 값이 아니므로
#   prepare + parallel + commit 을 더해도 total 과 정확히 같지 않다.
$header = "# 주의: 열마다 독립 중앙값 — 구간 합 != total`ncount`tticked`tbones`tprepareMs`tparallelMs`tcommitMs`ttotalMs`tinstanceSumMs`tspeedup`tperInstanceUs`tsamples"
$lines = @("# PHASE 13 S1 애니메이션 비용 기선 — Release, 중앙값, 모델 $Model", "# 측정: $(Get-Date -Format 'yyyy-MM-dd')  실행 파일: $Exe", $header)
foreach ($row in $rows) {
    $lines += ("{0}`t{1}`t{2}`t{3}`t{4}`t{5}`t{6}`t{7}`t{8}`t{9}`t{10}" -f `
        $row.Count, $row.Ticked, $row.Bones, $row.PrepareMs, $row.ParallelMs, $row.CommitMs, `
        $row.TotalMs, $row.InstanceSumMs, $row.Speedup, $row.PerInstanceUs, $row.Samples)
}
$lines | Set-Content -LiteralPath $OutTsv -Encoding UTF8
Write-Host "기록: $OutTsv"
