param(
    [Parameter(Mandatory)][string]$Archive,
    [Parameter(Mandatory)][string]$Installer
)

$ErrorActionPreference = 'Stop'
$Archive = (Resolve-Path -LiteralPath $Archive).Path
$Installer = (Resolve-Path -LiteralPath $Installer).Path
if (Get-Process slidal -ErrorAction SilentlyContinue) {
    throw 'The package test requires a session without a running Slidal instance.'
}

Add-Type @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class SlidalPackageWindow
{
    private const uint WM_CLOSE = 0x0010;

    [DllImport("user32.dll", EntryPoint = "PostMessageW", SetLastError = true)]
    private static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);

    public static void RequestClose(IntPtr window)
    {
        if (!PostMessage(window, WM_CLOSE, IntPtr.Zero, IntPtr.Zero))
            throw new Win32Exception(Marshal.GetLastWin32Error());
    }
}
'@

function Test-AppLaunch([string]$directory) {
    $app = Start-Process (Join-Path $directory slidal.exe) -WorkingDirectory $directory -PassThru
    try {
        $null = $app.Handle
        $deadline = [DateTime]::UtcNow.AddSeconds(30)
        do {
            Start-Sleep -Milliseconds 250
            $app.Refresh()
        } until ($app.HasExited -or $app.MainWindowHandle -ne 0 -or [DateTime]::UtcNow -ge $deadline)
        if ($app.HasExited) {
            throw ('Slidal exited before showing a window from {0} (exit code {1}, 0x{1:X8}).' -f $directory, $app.ExitCode)
        }
        if ($app.MainWindowHandle -eq 0) {
            throw "Slidal did not show a window within 30 seconds from $directory."
        }
        [SlidalPackageWindow]::RequestClose($app.MainWindowHandle)
        if (!$app.WaitForExit(15000)) {
            throw "Slidal did not exit within 15 seconds of closing its window from $directory."
        }
        if ($app.ExitCode -ne 0) {
            throw ('Slidal exited after closing its window from {0} (exit code {1}, 0x{1:X8}).' -f $directory, $app.ExitCode)
        }
    } finally {
        if (!$app.HasExited) { $app.Kill(); $app.WaitForExit() }
        $app.Dispose()
    }
}

$work = [IO.Directory]::CreateTempSubdirectory('slidal-package-').FullName
$portable = Join-Path $work 'Portable Slidal'
$installed = Join-Path $work 'Installed Slidal'
$uninstaller = Join-Path $installed unins000.exe
$silent = '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$startupApprovedKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run'
$testStartup = $false
try {
    Expand-Archive -LiteralPath $Archive -DestinationPath $portable
    Test-AppLaunch $portable

    $destination = '/DIR="{0}"' -f $installed
    $setup = Start-Process $Installer -ArgumentList ($silent + $destination) -WindowStyle Hidden -Wait -PassThru
    if ($setup.ExitCode -ne 0) { throw "Slidal setup failed with exit code $($setup.ExitCode)." }
    Test-AppLaunch $installed
    $startupCommand = '"{0}"' -f (Join-Path $installed slidal.exe)
    if ((Test-Path -LiteralPath $runKey) -and
        !(Get-ItemProperty -LiteralPath $runKey -Name slidal -ErrorAction SilentlyContinue) -and
        !(Get-ItemProperty -LiteralPath $startupApprovedKey -Name slidal -ErrorAction SilentlyContinue)) {
        New-ItemProperty -LiteralPath $runKey -Name slidal -Value $startupCommand | Out-Null
        $testStartup = $true
    }
} finally {
    if (Test-Path -LiteralPath $uninstaller) {
        $uninstall = Start-Process $uninstaller -ArgumentList $silent -WindowStyle Hidden -Wait -PassThru
        if ($testStartup -and (Get-ItemPropertyValue -LiteralPath $runKey -Name slidal -ErrorAction SilentlyContinue) -eq $startupCommand) {
            Remove-ItemProperty -LiteralPath $runKey -Name slidal
            throw 'Slidal uninstall left its sign-in launch entry behind.'
        }
        if ($uninstall.ExitCode -ne 0 -or (Test-Path -LiteralPath (Join-Path $installed slidal.exe))) {
            throw 'Slidal did not uninstall cleanly.'
        }
    } elseif ($setup -and $setup.ExitCode -eq 0) {
        throw 'Slidal setup did not create an uninstaller.'
    }
    Remove-Item -LiteralPath $work -Recurse -Force
}
