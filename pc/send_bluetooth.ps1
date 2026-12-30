# Sends a game to the paired Chromatic over Bluetooth:  send_bluetooth.ps1 send game.gbc    or    send_bluetooth.ps1 check
$ErrorActionPreference = 'Stop'
$src = Join-Path $PSScriptRoot 'bt_send.cs'; $exe = Join-Path $PSScriptRoot 'bt_send.exe'
if (-not (Test-Path $exe) -or (Get-Item $exe).LastWriteTime -lt (Get-Item $src).LastWriteTime) {
    $fw = 'C:\Windows\Microsoft.NET\Framework64\v4.0.30319'; $md = 'C:\Windows\System32\WinMetadata'
    $refs = "$fw\System.Runtime.WindowsRuntime.dll", "$fw\System.Runtime.dll", "$fw\System.Runtime.InteropServices.WindowsRuntime.dll", "$fw\System.Core.dll", "$md\Windows.Foundation.winmd", "$md\Windows.Devices.winmd", "$md\Windows.Storage.winmd", "$md\Windows.Security.winmd"
    $o = & "$fw\csc.exe" /nologo /optimize /out:$exe ($refs | Where-Object { Test-Path $_ } | ForEach-Object { "/r:$_" }) $src
    if ($LASTEXITCODE) { $o; throw 'could not build the sender' }
}
& $exe @args; exit $LASTEXITCODE
