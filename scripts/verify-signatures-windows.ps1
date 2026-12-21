<#
.SYNOPSIS
    서명된 DBaro 배포본(MSI, ZIP)의 서명을 확인한다.

.DESCRIPTION
    폴더 안의 MSI와 ZIP을 임시 폴더에 푼다 (MSI는 설치하지 않고 관리자 설치 msiexec /a 로 파일만 꺼낸다).
    MSI 자체와 안의 모든 exe·dll이 유효하게(신뢰할 수 있는 인증서로) 서명됐는지 보고, 하나라도 아니면 실패한다.
    GitHub Actions에서 SignPath 서명 뒤에 부른다 (.github\workflows\windows.yml).

.PARAMETER Folder
    MSI 하나와 ZIP 하나가 들어 있는 폴더.

.PARAMETER Publisher
    DBaro 파일(MSI, dbaro.exe, dbaro-cli.exe) 서명자 인증서의 주체에 들어 있어야 할 이름 (예: SignPath Foundation).
    비우면 보지 않는다. 제3자 파일(Qt, Java 런타임, MSVC 런타임)은 유효한 서명인지만 본다.

.EXAMPLE
    .\scripts\verify-signatures-windows.ps1 -Folder signed -Publisher 'SignPath Foundation'
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$Folder,
    [string]$Publisher
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$root = (Resolve-Path $Folder).Path
$msi = @(Get-ChildItem $root -Filter *.msi -File)
$zip = @(Get-ChildItem $root -Filter *.zip -File)
if ($msi.Count -ne 1 -or $zip.Count -ne 1) {
    throw "Expected one MSI and one ZIP in $root, found $($msi.Count) MSI and $($zip.Count) ZIP."
}

$work = Join-Path ([IO.Path]::GetTempPath()) "dbaro-verify-$PID"
if (Test-Path $work) { Remove-Item $work -Recurse -Force }
$msiDir = Join-Path $work 'msi'
$zipDir = Join-Path $work 'zip'
New-Item -ItemType Directory -Path $msiDir, $zipDir -Force | Out-Null

try {
    $process = Start-Process msiexec.exe -Wait -PassThru `
        -ArgumentList @('/a', "`"$($msi[0].FullName)`"", '/qn', "TARGETDIR=`"$msiDir`"")
    if ($process.ExitCode -ne 0) { throw "msiexec /a failed with exit code $($process.ExitCode)." }
    Expand-Archive -Path $zip[0].FullName -DestinationPath $zipDir

    $own = @('dbaro.exe', 'dbaro-cli.exe')
    $inside = @(Get-ChildItem $msiDir, $zipDir -Recurse -Include *.exe, *.dll -File)
    $ownCount = @($inside | Where-Object { $own -contains $_.Name }).Count
    if ($ownCount -ne 4) { throw "Expected dbaro.exe and dbaro-cli.exe in both the MSI and the ZIP, found $ownCount of them." }

    $problems = @()
    foreach ($file in @($msi[0]) + $inside) {
        $signature = Get-AuthenticodeSignature $file.FullName
        $where = if ($file.FullName.StartsWith($work)) { $file.FullName.Substring($work.Length + 1) } else { $file.Name }
        if ($signature.Status -ne 'Valid') {
            $problems += "$where : $($signature.Status)"
            continue
        }
        $isOwn = ($file.Extension -eq '.msi') -or ($own -contains $file.Name)
        if ($isOwn) {
            $subject = $signature.SignerCertificate.Subject
            Write-Host "$where : $subject"
            if ($Publisher -and $subject -notlike "*$Publisher*") { $problems += "$where : signed by $subject, not $Publisher" }
        }
    }

    if ($problems.Count -gt 0) {
        throw "These files are not signed as expected:`n  $($problems -join "`n  ")"
    }
    Write-Host "The MSI and all $($inside.Count) exe/dll files in the MSI and the ZIP have valid signatures."
} finally {
    Remove-Item $work -Recurse -Force -ErrorAction SilentlyContinue
}
