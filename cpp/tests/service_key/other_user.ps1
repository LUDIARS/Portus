# 出来上がった portus-service-key.exe を、本物の別の利用者と、許可を持てない場所 (FAT32) で試す。
# 試験用の利用者とディスクを作り、終わりに消す。使い捨ての PC でだけ動かすため、GitHub Actions の外では何もしない。
#   pwsh cpp/tests/service_key/other_user.ps1 <portus-service-key.exe>
param([Parameter(Mandatory)][string]$Tool)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
if ($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_ENVIRONMENT -ne 'github-hosted') { throw 'other_user.ps1 makes an account: it runs only on a GitHub-hosted runner' }

$name = 'portus-t-other'
$work = Join-Path $env:SystemDrive ('portus-key-test-' + [guid]::NewGuid().ToString('N'))
$disk = "$work\fat.vhd"
$bytes = [byte[]]::new(24)
[System.Security.Cryptography.RandomNumberGenerator]::Fill($bytes)
$password = 'aA1!' + [Convert]::ToBase64String($bytes)
Write-Output "::add-mask::$password"

function Invoke-Diskpart([string[]]$Lines) {
    $Lines | Set-Content -Encoding ascii "$work\diskpart.txt"
    diskpart /s "$work\diskpart.txt" | Out-Null
    if ($LASTEXITCODE -ne 0) { throw 'diskpart failed' }
}

# 別の利用者として読んでみて、読めたかを返す
function Test-OtherReads([string]$File) {
    $start = [System.Diagnostics.ProcessStartInfo]::new("$env:SystemRoot\System32\cmd.exe", "/d /c type `"$File`"")
    $start.UserName = $name
    $start.Domain = $env:COMPUTERNAME
    $start.PasswordInClearText = $password
    $start.WorkingDirectory = "$env:SystemRoot\System32"
    $start.UseShellExecute = $false
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $process = [System.Diagnostics.Process]::Start($start)
    $text = $process.StandardOutput.ReadToEnd()
    $process.WaitForExit()
    return $process.ExitCode -eq 0 -and $text.Length -gt 0
}

try {
    New-Item -ItemType Directory $work | Out-Null
    New-LocalUser -Name $name -Password (ConvertTo-SecureString $password -AsPlainText -Force) -AccountNeverExpires | Out-Null
    Add-LocalGroupMember -SID 'S-1-5-32-545' -Member $name
    icacls $work /grant '*S-1-5-32-545:(OI)(CI)RX' | Out-Null

    'usual' | Set-Content "$work\usual.txt"
    $shown = & $Tool "$work\service.pem" | Out-String
    if ($LASTEXITCODE -ne 0) { throw 'the key was not made' }
    if ($shown -notmatch 'BEGIN PUBLIC KEY' -or $shown -match 'PRIVATE') { throw 'the wrong key was shown' }
    icacls "$work\service.pem"
    if (-not (Test-OtherReads "$work\usual.txt")) { throw 'the other account can not read even a usual file' }
    if (Test-OtherReads "$work\service.pem") { throw 'another account read the key' }

    $before = (Get-FileHash "$work\service.pem").Hash
    & $Tool "$work\service.pem"
    if ($LASTEXITCODE -eq 0 -or (Get-FileHash "$work\service.pem").Hash -ne $before) { throw 'an existing key was replaced' }

    Invoke-Diskpart "create vdisk file=`"$disk`" maximum=64 type=fixed", 'attach vdisk', 'create partition primary', 'format fs=fat32 quick', 'assign letter=K'
    & $Tool 'K:\service.pem'
    if ($LASTEXITCODE -eq 0 -or (Test-Path 'K:\service.pem')) { throw 'a key was put where it can not be private' }
    Write-Output 'ok'
} finally {
    if (Test-Path $disk) { Invoke-Diskpart "select vdisk file=`"$disk`"", 'detach vdisk' }
    Remove-LocalUser -Name $name -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force $work -ErrorAction SilentlyContinue
}
exit 0
