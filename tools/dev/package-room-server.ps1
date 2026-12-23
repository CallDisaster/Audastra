# 把联机服务器打成单独的压缩包。
#   Audastra-room-server-<版本>.zip              Linux 和 Windows 通用，要自己有 Python（试过的最低版本：Linux 3.10，Windows 3.11.4）
#   Audastra-room-server-<版本>-windows-x64.zip  给了 -WindowsPython 才有：里面带着 Python，双击就能用
# WindowsPython 是解开的官方“embeddable package”目录。只生成文件，不下载、不上传。
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$OutputDirectory,
    [Parameter(Mandatory)][string]$Version,
    [string]$WindowsPython = ''
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Add-Type -AssemblyName System.IO.Compression.FileSystem
if ($Version -notmatch '^\d+\.\d+\.\d+(-[0-9A-Za-z.]+)?$') { throw "版本号不对：$Version" }
$repo = (Resolve-Path -LiteralPath "$PSScriptRoot/../..").Path
$output = [IO.Path]::GetFullPath($OutputDirectory)
New-Item -ItemType Directory -Force -Path $output | Out-Null
$names = 'README.md', 'audastra_relay.py', 'audastra-room.service', 'start-handshake.bat', 'start-relay.bat', 'test_audastra_relay.py'
foreach ($name in $names) {
    # systemd 的单元文件里不能有回车，批处理里要有；检出规则写在 .gitattributes 里，这里再看一眼。
    $text = [IO.File]::ReadAllText("$repo/tools/relay/$name")
    $wrong = if ($name.EndsWith('.bat')) { [regex]::IsMatch($text, '(?<!\r)\n') } else { $text.Contains("`r") }
    if ($wrong) { throw "$name 的换行不对，请重新检出。" }
}
function New-Package([string]$Path, [string]$Python) {
    if (Test-Path -LiteralPath $Path) { throw "已经存在：$Path" }
    $stage = Join-Path $output ".room-server-$PID"
    $folder = Join-Path $stage 'audastra-room-server'
    New-Item -ItemType Directory -Path $folder | Out-Null
    try {
        foreach ($name in $names) { Copy-Item -LiteralPath "$repo/tools/relay/$name" -Destination $folder }
        Copy-Item -LiteralPath "$repo/LICENSE.txt" -Destination $folder
        if ($Python) { Copy-Item -Recurse -LiteralPath $Python -Destination "$folder/python" }
        [IO.Compression.ZipFile]::CreateFromDirectory($folder, $Path, [IO.Compression.CompressionLevel]::Optimal, $true, [Text.Encoding]::UTF8)
    } finally { Remove-Item -Recurse -Force -LiteralPath $stage }
    Get-Item -LiteralPath $Path
}
New-Package "$output/Audastra-room-server-$Version.zip" ''
if ($WindowsPython) {
    $python = (Resolve-Path -LiteralPath $WindowsPython).Path
    foreach ($name in 'python.exe', 'LICENSE.txt') {
        if (!(Test-Path -LiteralPath "$python/$name" -PathType Leaf)) { throw "Python 目录里没有 $name：$python" }
    }
    New-Package "$output/Audastra-room-server-$Version-windows-x64.zip" $python
}
