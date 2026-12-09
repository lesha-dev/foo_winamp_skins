# skintest's runner inside Windows Sandbox (started by the .wsb that "skintest.py sandbox" writes).
# The workspace is mapped to C:\m\<its path without the drive> and subst'ed to its own drive letter, so the paths
# skintest passes work unchanged. The sandbox's view of the mapped folder lists new files 10-20 s late (its file
# client caches directories), but sees a file's new contents at once: so the job is one fixed file, <jobs>\job.json
# ({"id", "exe", "cmdline", "env"}), rewritten by skintest and run when its id changes; the result is <id>.out /
# <id>.err, then <id>.exit (written last; new files are seen at once on the host). <jobs>\cancel.txt holding the id
# kills it, and so does <jobs>\client.beat ceasing to change (skintest rewrites it every second while it waits: a
# skintest stopped, or killed, stops its job). A kill takes the job's process tree (Winamp, foobar2000 with it).
# <jobs>\..\agent.alive is rewritten every second while the agent runs (skintest uses the sandbox while
# it's fresh).
param([string]$Drive, [string]$Jobs, [string]$WorkArea = '', [switch]$Sound)
$ErrorActionPreference = 'Continue'
# one agent only: a second one would run every job again (two captures fighting over Winamp's Settings)
$mutex = New-Object System.Threading.Mutex($false, 'Global\skintest-sandbox-agent')
if (-not $mutex.WaitOne(0)) { Write-Host 'another skintest agent is running'; exit 1 }
subst "$($Drive):" 'C:\m' 2>$null | Out-Null
# The work area of the desktop the Winamp captures were taken on (skins size windows to it: -Flo-'s main window
# spans its width): the sandbox's taskbar (Explorer) closed, not restarted, and the work area set to that.
if ($WorkArea) {
    Set-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon' -Name AutoRestartShell -Value 0 -Type DWord
    Stop-Process -Name explorer -Force -ErrorAction SilentlyContinue
    Start-Sleep -Seconds 1
    Add-Type -Namespace W -Name S -MemberDefinition @'
[StructLayout(LayoutKind.Sequential)] public struct RECT { public int l, t, r, b; }
[DllImport("user32.dll")] public static extern bool SystemParametersInfo(uint a, uint p, ref RECT r, uint f);
'@
    $wantArea = $WorkArea.Split(',') | ForEach-Object { [int]$_ }
}
function Keep-WorkArea {  # reapplied when it changed (a display resize resets it)
    if (-not $WorkArea) { return }
    $cur = New-Object W.S+RECT
    [W.S]::SystemParametersInfo(0x30, 0, [ref]$cur, 0) | Out-Null  # SPI_GETWORKAREA
    if ($cur.l -eq $wantArea[0] -and $cur.t -eq $wantArea[1] -and $cur.r -eq $wantArea[2] -and $cur.b -eq $wantArea[3]) { return }
    $r = New-Object W.S+RECT
    $r.l = $wantArea[0]; $r.t = $wantArea[1]; $r.r = $wantArea[2]; $r.b = $wantArea[3]
    [W.S]::SystemParametersInfo(0x2F, 0, [ref]$r, 2) | Out-Null  # SPI_SETWORKAREA, SPIF_SENDCHANGE
}
Keep-WorkArea
# "MS Sans Serif" (the stock ANSI_VAR_FONT of Winamp's and our edit boxes) is registered in the sandbox only as
# SSERIFER.FON, its Cyrillic variant: GDI then answers that font's ANSI charset with Arial stretched to its 9 px width.
# The Western one added to the session (until it ends), as a normal Windows has it.
Add-Type -Namespace W -Name F -MemberDefinition '[DllImport("gdi32.dll", CharSet=CharSet.Unicode)] public static extern int AddFontResourceW(string f);'
Write-Host "MS Sans Serif (sserife.fon): $([W.F]::AddFontResourceW("$env:windir\Fonts\sserife.fon")) fonts added"
# The sandbox muted (its default output device's master mute; playback itself unchanged, so the tracks state and
# the visualizers' data are the same) unless started with -Sound. Its audio device can come up after logon: retried.
if (-not $Sound) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
[ComImport, Guid("5CDF2C82-841E-4546-9722-0CF74078229A"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IAudioEndpointVolume {
    int RegisterControlChangeNotify(IntPtr p); int UnregisterControlChangeNotify(IntPtr p); int GetChannelCount(out uint n);
    int SetMasterVolumeLevel(float db, ref Guid ctx); int SetMasterVolumeLevelScalar(float v, ref Guid ctx);
    int GetMasterVolumeLevel(out float db); int GetMasterVolumeLevelScalar(out float v);
    int SetChannelVolumeLevel(uint c, float db, ref Guid ctx); int SetChannelVolumeLevelScalar(uint c, float v, ref Guid ctx);
    int GetChannelVolumeLevel(uint c, out float db); int GetChannelVolumeLevelScalar(uint c, out float v);
    int SetMute([MarshalAs(UnmanagedType.Bool)] bool mute, ref Guid ctx);
}
[ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDevice { int Activate(ref Guid iid, int ctx, IntPtr p, [MarshalAs(UnmanagedType.IUnknown)] out object o); }
[ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
interface IMMDeviceEnumerator { int EnumAudioEndpoints(int flow, int mask, out IntPtr devices); int GetDefaultAudioEndpoint(int flow, int role, out IMMDevice d); }
[ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class MMDeviceEnumerator { }
public static class SkintestMute {
    public static int Mute() {  // 0: muted, else the failing HRESULT
        var en = (IMMDeviceEnumerator)new MMDeviceEnumerator();
        IMMDevice d;
        int hr = en.GetDefaultAudioEndpoint(0, 1, out d);  // eRender, eMultimedia
        if (hr != 0) return hr;
        Guid iid = typeof(IAudioEndpointVolume).GUID, ctx = Guid.Empty;
        object o;
        hr = d.Activate(ref iid, 23, IntPtr.Zero, out o);  // CLSCTX_ALL
        if (hr != 0) return hr;
        return ((IAudioEndpointVolume)o).SetMute(true, ref ctx);
    }
}
'@
    $muted = $false
    for ($i = 0; $i -lt 30 -and -not $muted; $i++) {
        try { $muted = [SkintestMute]::Mute() -eq 0 } catch {}
        if (-not $muted) { Start-Sleep -Seconds 1 }
    }
    Write-Host ($(if ($muted) { 'sound muted' } else { 'sound not muted (no audio device)' }))
}
# Winamp's plug-ins need the Visual C++ 2015-2022 runtime (x86), which a fresh sandbox lacks (offline: no download):
# installed from the vc_redist.x86.exe / vc_redist.x64.exe put next to the .wsb
foreach ($a in 'x86', 'x64') {
    $setup = Join-Path (Split-Path $Jobs -Parent) "vc_redist.$a.exe"
    if (Test-Path $setup) { Start-Process -FilePath $setup -ArgumentList '/install', '/quiet', '/norestart' -Wait }
}
New-Item -ItemType Directory -Force -Path $Jobs | Out-Null
$alive = Join-Path (Split-Path $Jobs -Parent) 'agent.alive'
$jobFile = Join-Path $Jobs 'job.json'
$cancelFile = Join-Path $Jobs 'cancel.txt'
$beatFile = Join-Path $Jobs 'client.beat'
$utf8 = New-Object System.Text.UTF8Encoding($false)
function Read-Shared([string]$p) {  # the file's current contents ('' if none), without locking out its writer
    try {
        $fs = [IO.File]::Open($p, 'Open', 'Read', 'ReadWrite,Delete')
        $sr = New-Object IO.StreamReader($fs, $utf8)
        try { return $sr.ReadToEnd() } finally { $sr.Close() }
    } catch { return '' }
}
$last = ''
$j0 = Read-Shared $jobFile  # a job left from before this agent started: not run
if ($j0) { try { $last = ($j0 | ConvertFrom-Json).id } catch {} }
$tick = [Diagnostics.Stopwatch]::StartNew()
while ($true) {
    if ($tick.ElapsedMilliseconds -ge 1000) { try { [IO.File]::WriteAllText($alive, (Get-Date).ToString('o')) } catch {}; Keep-WorkArea; $tick.Restart() }
    $text = Read-Shared $jobFile
    $j = $null
    if ($text) { try { $j = $text | ConvertFrom-Json } catch { $j = $null } }  # half written: next poll
    if (-not $j -or -not $j.id -or $j.id -eq $last) { Start-Sleep -Milliseconds 100; continue }
    $last = $j.id
    $base = Join-Path $Jobs $j.id
    try {
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $j.exe
        $psi.Arguments = $j.cmdline
        $psi.UseShellExecute = $false
        $psi.RedirectStandardOutput = $true
        $psi.RedirectStandardError = $true
        $psi.StandardOutputEncoding = $utf8
        $psi.StandardErrorEncoding = $utf8
        if ([IO.Path]::IsPathRooted($j.exe)) { $psi.WorkingDirectory = Split-Path $j.exe -Parent }
        if ($j.env) { foreach ($p in $j.env.PSObject.Properties) { $psi.EnvironmentVariables[$p.Name] = [string]$p.Value } }
        $proc = [System.Diagnostics.Process]::Start($psi)
        $out = $proc.StandardOutput.ReadToEndAsync()
        $err = $proc.StandardError.ReadToEndAsync()
        $beat = Read-Shared $beatFile
        $beatAt = [Diagnostics.Stopwatch]::StartNew()
        $beatSeen = $beat.StartsWith($j.id)
        while (-not $proc.WaitForExit(200)) {
            if ($tick.ElapsedMilliseconds -ge 1000) { try { [IO.File]::WriteAllText($alive, (Get-Date).ToString('o')) } catch {}; $tick.Restart() }
            $b = Read-Shared $beatFile
            if ($b -ne $beat) { $beat = $b; $beatAt.Restart(); if ($b.StartsWith($j.id)) { $beatSeen = $true } }
            # stale: 10 s without a change once this job's beat was seen (60 s before: a new file shows up late)
            $stale = $beatAt.ElapsedMilliseconds -gt $(if ($beatSeen) { 10000 } else { 60000 })
            if ($stale -or (Read-Shared $cancelFile).Trim() -eq $j.id) {
                taskkill.exe /T /F /PID $proc.Id 2>&1 | Out-Null
                if (-not $proc.WaitForExit(5000)) { $proc.Kill() }
                break
            }
        }
        $proc.WaitForExit()
        [IO.File]::WriteAllText("$base.out", $out.Result, $utf8)
        [IO.File]::WriteAllText("$base.err", $err.Result, $utf8)
        [IO.File]::WriteAllText("$base.exit", [string]$proc.ExitCode)
    } catch {
        [IO.File]::WriteAllText("$base.err", "agent: $_", $utf8)
        [IO.File]::WriteAllText("$base.exit", '-1')
    }
}
