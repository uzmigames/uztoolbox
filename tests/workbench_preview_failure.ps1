param([Parameter(Mandatory=$true)][string]$Exe,[Parameter(Mandatory=$true)][string]$Source,[string]$WorkRoot='')
# -WorkRoot: scratch folder (default Toolbox/out/test-work).
$ErrorActionPreference='Stop'
$Exe=(Resolve-Path -LiteralPath $Exe).Path
$Source=(Resolve-Path -LiteralPath $Source).Path
Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class PreviewFailureNative {
 public delegate bool EnumProc(IntPtr w,IntPtr p);
 [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc f,IntPtr p);
 [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr w,out uint p);
 [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr w,StringBuilder s,int n);
 [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr w,int id);
 [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr w);
 [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr w);
 [StructLayout(LayoutKind.Sequential,CharSet=CharSet.Unicode)] public struct Startup {public int cb; public string reserved,desktop,title;public int x,y,cx,cy,ccharsx,ccharsy,fill,flags;public short show,reserved2;public IntPtr reservedPtr,input,output,error;}
 [StructLayout(LayoutKind.Sequential)] public struct ProcessInfo {public IntPtr process,thread;public int pid,tid;}
 [DllImport("kernel32.dll",CharSet=CharSet.Unicode,SetLastError=true)] static extern bool CreateProcess(string app,StringBuilder command,IntPtr pa,IntPtr ta,bool inherit,uint flags,IntPtr env,string cwd,ref Startup startup,out ProcessInfo info);
 [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
 public static int Start(string exe,string source,string renderer,string cwd){var s=new Startup();s.cb=Marshal.SizeOf<Startup>();s.flags=1;s.show=0;ProcessInfo p;var c=new StringBuilder("\""+exe+"\" workbench \""+source+"\" --renderer \""+renderer+"\"");if(!CreateProcess(exe,c,IntPtr.Zero,IntPtr.Zero,false,0x08000000,IntPtr.Zero,cwd,ref s,out p))throw new Exception("CreateProcess error "+Marshal.GetLastWin32Error());CloseHandle(p.thread);CloseHandle(p.process);return p.pid;}
 [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr w,uint m,IntPtr a,IntPtr b);
 [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr SendMessageTimeout(IntPtr w,uint m,IntPtr a,IntPtr b,uint flags,uint timeout,out UIntPtr r);
 [DllImport("user32.dll",CharSet=CharSet.Unicode,EntryPoint="SendMessageTimeoutW")] static extern IntPtr TextMessage(IntPtr w,uint m,IntPtr a,StringBuilder b,uint flags,uint timeout,out UIntPtr r);
 public static void Own(IntPtr w,int pid) { uint p;GetWindowThreadProcessId(w,out p);if(w==IntPtr.Zero || p!=(uint)pid)throw new Exception("Foreign window rejected"); }
 public static IntPtr Find(int pid) { IntPtr found=IntPtr.Zero;EnumWindows((w,p)=>{uint id;GetWindowThreadProcessId(w,out id);if(id!=(uint)pid)return true;var name=new StringBuilder(256);GetClassName(w,name,256);if(name.ToString()=="UzAsset3DWorkbench"){found=w;return false;}return true;},IntPtr.Zero);return found; }
 public static long Send(IntPtr w,int pid,uint m,long a,long b) { Own(w,pid);UIntPtr r;if(SendMessageTimeout(w,m,new IntPtr(a),new IntPtr(b),2,2000,out r)==IntPtr.Zero)throw new Exception("Message timeout");return unchecked((long)r.ToUInt64()); }
 public static string Text(IntPtr w,int pid) { Own(w,pid);var s=new StringBuilder(16384);UIntPtr r;if(TextMessage(w,13,new IntPtr(s.Capacity),s,2,2000,out r)==IntPtr.Zero)throw new Exception("Text timeout");return s.ToString(); }
}
'@
$root=if($WorkRoot){[IO.Path]::GetFullPath($WorkRoot)}else{[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))}
$work=Join-Path $root ('preview-failure-'+[guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($work) | Out-Null
$sourceHash=(Get-FileHash -LiteralPath $Source).Hash
$copy=Join-Path $work 'fixture.glb'
Copy-Item -LiteralPath $Source -Destination $copy
$renderer=Join-Path $work 'invalid-runtime.dll'
Copy-Item -LiteralPath $copy -Destination $renderer
$rendererHash=(Get-FileHash -LiteralPath $renderer).Hash
$checks=[Collections.Generic.List[string]]::new()
$clock=[Diagnostics.Stopwatch]::StartNew()
$process=$null
function Check([bool]$value,[string]$name) { if(-not $value){throw "Assertion failed: $name"};$checks.Add($name) }
function Wait-For([scriptblock]$condition,[string]$name) {
 $deadline=[DateTime]::UtcNow.AddSeconds(20)
 do {
  if($process.HasExited){throw "Host exited early: $name"}
  if($clock.Elapsed.TotalSeconds -gt 60){throw 'Preview failure test exceeded 60 seconds'}
  if(& $condition){return}
  Start-Sleep -Milliseconds 80
 }while([DateTime]::UtcNow -lt $deadline)
 throw "Timed out: $name"
}
try {
 $env:UZASSET_TEST_HIDDEN='1' # Owner 2026-10-21: no visible test windows (inherited by the launched workbench).
 $process=[Diagnostics.Process]::GetProcessById([PreviewFailureNative]::Start($Exe,$copy,$renderer,$work))
 $null=$process.Handle
 Wait-For { [PreviewFailureNative]::Find($process.Id) -ne [IntPtr]::Zero } 'host window'
 $window=[PreviewFailureNative]::Find($process.Id)
 [PreviewFailureNative]::Own($window,$process.Id)
 Check (-not [PreviewFailureNative]::IsWindowVisible($window)) 'Owned host remains hidden'
 $list=[PreviewFailureNative]::GetDlgItem($window,1006)
 $status=[PreviewFailureNative]::GetDlgItem($window,1007)
 $toolbar=[PreviewFailureNative]::GetDlgItem($window,1000)
 foreach($control in @($list,$status,$toolbar)){[PreviewFailureNative]::Own($control,$process.Id)}
 Wait-For { [PreviewFailureNative]::Send($list,$process.Id,0x18B,0,0) -gt 0 } 'initial loaded faces'
 $count=[PreviewFailureNative]::Send($list,$process.Id,0x18B,0,0)
 Check ([PreviewFailureNative]::Send($toolbar,$process.Id,0x409,1004,0) -ne 0) 'Preview command enabled with existing invalid DLL path'
 [void][PreviewFailureNative]::Send($window,$process.Id,0x111,1004,0)
 Wait-For { [PreviewFailureNative]::Text($status,$process.Id) -match 'Error: 3D preview exited with code [1-9]' } 'child failure reaches status'
 $failure=[PreviewFailureNative]::Text($status,$process.Id)
 Check ($failure -match '(?i)shader|dll|load|runtime|dependency') 'Status includes concrete renderer rejection'
 Check (-not $process.HasExited) 'Host survives child renderer failure'
 Check ([PreviewFailureNative]::Send($toolbar,$process.Id,0x409,1002,0) -ne 0) 'Reload reenabled after failed child exit'
 Check ([PreviewFailureNative]::Send($toolbar,$process.Id,0x409,1004,0) -ne 0) 'Preview reenabled after failed child exit'
 [void][PreviewFailureNative]::Send($window,$process.Id,0x111,1002,0)
 Wait-For { [PreviewFailureNative]::Send($list,$process.Id,0x18B,0,0) -eq $count -and [PreviewFailureNative]::Text($status,$process.Id) -match 'Loaded' } 'reload after failure'
 Check ((Get-FileHash -LiteralPath $copy).Hash -eq $sourceHash) 'Copied source preserved'
 Check ((Get-FileHash -LiteralPath $Source).Hash -eq $sourceHash) 'Original source preserved'
 Check ((Get-FileHash -LiteralPath $renderer).Hash -eq $rendererHash) 'Invalid renderer fixture preserved'
 [PreviewFailureNative]::Own($window,$process.Id)
 Check ([PreviewFailureNative]::PostMessage($window,0x10,[IntPtr]::Zero,[IntPtr]::Zero)) 'Natural close requested'
 Check ($process.WaitForExit(10000)) 'Host closes within deadline'
 Check ($process.ExitCode -eq 0) "Host natural exit zero (actual: $($process.ExitCode))"
 [pscustomobject]@{Checks=$checks.Count;ElapsedSeconds=$clock.Elapsed.TotalSeconds;FailureStatus=$failure;NaturalExit=$true;ExitCode=$process.ExitCode}
} finally {
 if($process){if(-not $process.HasExited){$process.Kill($true);[void]$process.WaitForExit(5000)};$process.Dispose()}
 $resolved=[IO.Path]::GetFullPath($work)
 if(-not $resolved.StartsWith($root+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)){throw 'Cleanup outside owned test root rejected'}
 if(Test-Path -LiteralPath $resolved){Remove-Item -LiteralPath $resolved -Recurse -Force}
}
