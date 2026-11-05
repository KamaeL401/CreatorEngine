#Requires -Version 7.0
# Authors the METEOR whole-frame measurement scene through the Editor command
# service: Sponza for GPU load, skinned Aria casters for the dynamic shadow path
# and one shadowing sun. The scene is produced by product commands, never by
# hand-written YAML, so it stays loadable as the serializer evolves.
param(
    [ValidateSet('Debug','Release')][string]$Configuration='Release',
    [string]$FixtureProject='',
    [string]$ScenePath='',
    [ValidateRange(0,64)][int]$Characters=8
)
$ErrorActionPreference='Stop'
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../..'))
if(!$FixtureProject){$FixtureProject="$repo/Dynamic_CPP"}
$FixtureProject=[IO.Path]::GetFullPath($FixtureProject)
if(!$ScenePath){$ScenePath="$FixtureProject/Assets/Scenes/MeteorPerf.creator"}
$ScenePath=[IO.Path]::GetFullPath($ScenePath)
if(Get-Process CreatorEditor -ErrorAction SilentlyContinue){throw 'Close the existing Editor before authoring'}
$exe="$repo/Bin/x64-$Configuration/Editor/CreatorEditor.exe"
if(!(Test-Path -LiteralPath $exe)){throw "Missing Editor build: $exe"}
$work=Join-Path ([IO.Path]::GetTempPath()) "meteor-perf-author-$PID"
New-Item -ItemType Directory "$work/workspace" -Force | Out-Null
Copy-Item "$FixtureProject/Saved/Editor/Editor/Workspaces/active.workspace" "$work/workspace/active.workspace"
$start=[Diagnostics.ProcessStartInfo]::new($exe)
$start.WorkingDirectory=Split-Path $exe
$start.UseShellExecute=$false
$start.CreateNoWindow=$true
$start.RedirectStandardOutput=$true
$start.RedirectStandardError=$true
foreach($arg in @('--development-project',$FixtureProject,'--smoke-offscreen','--command-service'))
{
    $start.ArgumentList.Add($arg)
}
$start.Environment['CREATOR_DX12_VALIDATION']='off'
$start.Environment['CREATOR_EDITOR_WORKSPACE_DIR']="$work/workspace"
$start.Environment['CREATOR_EDITOR_LEGACY_INI']="$work/workspace/legacy.ini"
$process=[Diagnostics.Process]::Start($start)
$stdout=$process.StandardOutput.ReadToEndAsync()
$stderr=$process.StandardError.ReadToEndAsync()
try
{
    $deadline=[DateTime]::UtcNow.AddSeconds(180)
    do
    {
        if($process.HasExited){throw 'Editor exited during startup'}
        $endpoint=$null
        if(Test-Path "$FixtureProject/Library/CommandService/endpoint.json")
        {
            try { $endpoint=[IO.File]::ReadAllText("$FixtureProject/Library/CommandService/endpoint.json") | ConvertFrom-Json }
            catch [IO.IOException] { $endpoint=$null }
        }
        if([DateTime]::UtcNow -gt $deadline){throw 'Endpoint timeout'}
        Start-Sleep -Milliseconds 100
    }until($endpoint -and $endpoint.pid -eq $process.Id)
    $base="http://127.0.0.1:$($endpoint.port)"
    $headers=@{Authorization="Bearer $($endpoint.token)"}
    function Cmd([string]$name,[string[]]$arguments=@())
    {
        $body=@{command=$name;args=@($arguments);mode='async'} | ConvertTo-Json -Compress
        $result=Invoke-RestMethod "$base/command" -Headers $headers -Method Post -ContentType 'application/json' -Body $body -TimeoutSec 20
        if($name -ne 'quit' -and $result.operationId)
        {
            # Sponza import and placement can take minutes on a cold cache.
            $until=[DateTime]::UtcNow.AddSeconds(900)
            $poll=$result.poll
            do
            {
                Start-Sleep -Milliseconds 200
                $result=Invoke-RestMethod "$base$poll" -Headers $headers -TimeoutSec 20
                if([DateTime]::UtcNow -gt $until){throw "$name timeout"}
            }until($result.state -eq 'completed')
        }
        if($result.PSObject.Properties['result']){$result=$result.result}
        if($name -ne 'quit' -and $result.status -ne 'succeeded'){throw "$name $($arguments -join ' ') failed: $($result.message)"}
        Write-Host "AUTHOR $name $($arguments -join ' ')"
        return $result.data
    }
    Cmd 'scene.new' @('MeteorPerf') | Out-Null
    # Place by path: Sponza shares its stem with a cooked .asset file.
    function Place([string]$model)
    {
        return Cmd 'model.place' @("$FixtureProject/Assets/Models/$model.glb")
    }
    function Set-Pose([string]$target,[double[]]$values)
    {
        Cmd 'object.transform' (@($target) + @($values | ForEach-Object { "$_" })) | Out-Null
    }
    # Skinned Aria casters keep the dynamic shadow path (and its SW raster) busy.
    for($i=0;$i -lt $Characters;$i++)
    {
        $aria=Place 'Aria_Dagger_ChainSwordWeapon'
        $name="Aria_$i"
        Cmd 'object.rename' @($aria.name,$name) | Out-Null
        Set-Pose $name @((-6+($i%4)*4),0,(-2+[math]::Floor($i/4)*4),0,($i*45),0,1,1,1)
    }
    $sponza=Place 'Phase17_Sponza'
    Set-Pose $sponza.name @(0,0,0,0,0,0,1,1,1)
    Cmd 'object.create' @('SunLight','Light') | Out-Null
    Set-Pose 'SunLight' @(0,20,0,50,-30,0,1,1,1)
    Cmd 'object.property' @('SunLight','LightComponent','m_lightType','0') | Out-Null
    Cmd 'object.property' @('SunLight','LightComponent','m_lightStatus','2') | Out-Null
    Cmd 'object.property' @('SunLight','LightComponent','m_intencity','3') | Out-Null
    Cmd 'object.create' @('MainCamera') | Out-Null
    Cmd 'component.add' @('MainCamera','CameraComponent') | Out-Null
    Set-Pose 'MainCamera' @(-10,3,0,5,90,0,1,1,1)
    Cmd 'camera.editor' @('match') | Out-Null
    Cmd 'scene.save' @($ScenePath) | Out-Null
    Cmd 'quit' | Out-Null
    if(!$process.WaitForExit(60000)){throw 'Editor did not exit'}
    if(!(Test-Path -LiteralPath $ScenePath)){throw "Scene was not saved: $ScenePath"}
    Write-Output "METEOR_PERF_SCENE_OK path=$ScenePath characters=$Characters"
}
finally
{
    if(!$process.HasExited){$process.Kill($true)}
    $stdout.Result | Set-Content "$work/stdout.log"
    $stderr.Result | Set-Content "$work/stderr.log"
}
