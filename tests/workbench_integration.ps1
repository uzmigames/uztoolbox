param(
    [Parameter(Mandatory=$true)][string]$Exe,
    [Parameter(Mandatory=$true)][string]$Source,
    [string]$Renderer,
    [string]$WorkRoot = '',
    [switch]$GpuCapture,
    [switch]$KeepEvidence
)
# -WorkRoot: scratch folder (default Toolbox/out/test-work). -GpuCapture with a trusted -Renderer DLL adds the hidden
# 3D capture case (one GPU process at a time); without it the capture path is exercised only through its failure.
$ErrorActionPreference='Stop'
foreach($path in @($Exe,$Source)) {
    if(-not [IO.Path]::IsPathFullyQualified($path) -or -not (Test-Path -LiteralPath $path -PathType Leaf)){throw "Absolute existing input required: $path"}
}
if($Renderer -and (-not [IO.Path]::IsPathFullyQualified($Renderer) -or -not (Test-Path -LiteralPath $Renderer -PathType Leaf))){throw 'Renderer must be an absolute existing path'}
if($GpuCapture -and -not $Renderer){throw '-GpuCapture needs -Renderer'}
Add-Type -AssemblyName System.Drawing
# Accessible names, roles and values as assistive technology reads these Win32 controls: MSAA (oleacc), which also
# works on hidden windows. (UI Automation clients reached from PowerShell report hidden windows as bare panes, and
# MSAA/UIA focus states follow the system focus, which a hidden test window must never take, so the keyboard focus is
# read per thread with GetGUIThreadInfo instead.)
Add-Type -ReferencedAssemblies Accessibility -IgnoreWarnings -CompilerOptions '/nowarn:1701' -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class WorkbenchMsaa {
    [DllImport("oleacc.dll")] static extern int AccessibleObjectFromWindow(IntPtr hwnd, uint id, ref Guid iid, [MarshalAs(UnmanagedType.IUnknown)] out object accessible);
    static Accessibility.IAccessible Of(IntPtr window) {
        Guid iid=new Guid("618736E0-3C3D-11CF-810C-00AA00389B71"); object o;
        int hr=AccessibleObjectFromWindow(window,0xFFFFFFFC,ref iid,out o);   // OBJID_CLIENT
        if(hr!=0)throw new Exception("AccessibleObjectFromWindow failed: "+hr);
        return (Accessibility.IAccessible)o;
    }
    public static string Name(IntPtr window) { return Of(window).get_accName(0) ?? ""; }
    public static int Role(IntPtr window) { return Convert.ToInt32(Of(window).get_accRole(0)); }
    public static string Value(IntPtr window) { return Of(window).get_accValue(0) ?? ""; }
}
'@
Add-Type -TypeDefinition @'
using System;
using System.Text;
using System.Runtime.InteropServices;
public static class WorkbenchNative {
    public delegate bool EnumProc(IntPtr window, IntPtr parameter);
    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left,Top,Right,Bottom; }
    [DllImport("user32.dll")] static extern bool EnumWindows(EnumProc callback, IntPtr parameter);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window,out uint pid);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern int GetClassName(IntPtr window,StringBuilder name,int length);
    [DllImport("user32.dll")] public static extern IntPtr GetDlgItem(IntPtr window,int id);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] static extern IntPtr SendMessageTimeout(IntPtr window,uint msg,IntPtr w,IntPtr l,uint flags,uint timeout,out UIntPtr result);
    [DllImport("user32.dll",CharSet=CharSet.Unicode,EntryPoint="SendMessageTimeoutW")] static extern IntPtr SendTextTimeout(IntPtr window,uint msg,IntPtr w,StringBuilder l,uint flags,uint timeout,out UIntPtr result);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window,uint msg,IntPtr w,IntPtr l);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] public static extern bool IsWindowEnabled(IntPtr window);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window,IntPtr after,int x,int y,int width,int height,uint flags);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window,out Rect rect);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr window,out Rect rect);
    [DllImport("user32.dll")] public static extern int MapWindowPoints(IntPtr from,IntPtr to,ref Rect rect,uint points);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr window,IntPtr dc,uint flags);
    [DllImport("user32.dll",CharSet=CharSet.Unicode)] public static extern IntPtr GetProp(IntPtr window,string name);
    [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr parent, EnumProc callback, IntPtr parameter);
    [DllImport("user32.dll")] public static extern IntPtr GetParent(IntPtr window);
    [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr window);
    [DllImport("user32.dll")] public static extern IntPtr GetDesktopWindow();
    [DllImport("user32.dll")] public static extern int GetDlgCtrlID(IntPtr window);
    [DllImport("user32.dll")] public static extern IntPtr GetWindowDpiAwarenessContext(IntPtr window);
    [DllImport("user32.dll")] public static extern bool AreDpiAwarenessContextsEqual(IntPtr a, IntPtr b);
    [StructLayout(LayoutKind.Sequential)] public struct GuiInfo { public int cbSize; public int flags; public IntPtr active, focus, capture, menuOwner, moveSize, caret; public Rect caretRect; }
    [DllImport("user32.dll")] static extern bool GetGUIThreadInfo(uint thread, ref GuiInfo info);
    public static string ClassOf(IntPtr window) { var name=new StringBuilder(256); GetClassName(window,name,name.Capacity); return name.ToString(); }
    public static uint OwnerOf(IntPtr window) { uint pid; GetWindowThreadProcessId(window,out pid); return pid; }
    public static IntPtr[] Children(IntPtr parent) { var list=new System.Collections.Generic.List<IntPtr>(); EnumChildWindows(parent,(w,_)=>{list.Add(w);return true;},IntPtr.Zero); return list.ToArray(); }
    // The keyboard focus of the thread that owns `window` (attached input queues share it).
    public static IntPtr FocusOf(IntPtr window) { uint pid; uint thread=GetWindowThreadProcessId(window,out pid); var info=new GuiInfo(); info.cbSize=Marshal.SizeOf(typeof(GuiInfo)); if(!GetGUIThreadInfo(thread,ref info))throw new Exception("GetGUIThreadInfo failed"); return info.focus; }
    public static bool PerMonitorV2(IntPtr window) { return AreDpiAwarenessContextsEqual(GetWindowDpiAwarenessContext(window),new IntPtr(-4)); }
    public static IntPtr FindClass(int pid,string cls) { IntPtr found=IntPtr.Zero; EnumWindows((w,_)=>{ if(OwnerOf(w)==(uint)pid && ClassOf(w)==cls){found=w;return false;} return true; },IntPtr.Zero); return found; }
    // Answers within the timeout: the thread that owns `window` is pumping messages.
    public static bool Responsive(IntPtr window) { UIntPtr result; return SendMessageTimeout(window,0,IntPtr.Zero,IntPtr.Zero,2,2000,out result)!=IntPtr.Zero; }
    public static string AnyText(IntPtr window) { var text=new StringBuilder(16384); UIntPtr result; if(SendTextTimeout(window,13,new IntPtr(text.Capacity),text,2,3000,out result)==IntPtr.Zero)throw new Exception("Window text timed out"); return text.ToString(); }
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr window);
    // Character messages must be posted with the W entry point: PostMessageA converts WM_CHAR from the ANSI code page.
    [DllImport("user32.dll",EntryPoint="PostMessageW")] public static extern bool PostMessageW(IntPtr window,uint msg,IntPtr w,IntPtr l);
    public static int OuterWidth(IntPtr window) { Rect r; GetWindowRect(window,out r); return r.Right-r.Left; }
    public static int Width(IntPtr window) { Rect r; GetClientRect(window,out r); return r.Right-r.Left; }
    public static int Height(IntPtr window) { Rect r; GetClientRect(window,out r); return r.Bottom-r.Top; }
    public static IntPtr Find(int pid) {
        IntPtr found=IntPtr.Zero;
        EnumWindows((window,_)=> { uint actual; GetWindowThreadProcessId(window,out actual);
            if(actual!=(uint)pid)return true;
            var name=new StringBuilder(256); GetClassName(window,name,name.Capacity);
            if(name.ToString()=="UzAsset3DWorkbench"){found=window;return false;} return true;
        },IntPtr.Zero); return found;
    }
    // Any visible top-level window of the process (the workbench, a form or a dialog).
    public static bool AnyVisible(int pid) {
        bool visible=false;
        EnumWindows((window,_)=> { uint actual; GetWindowThreadProcessId(window,out actual);
            if(actual==(uint)pid && IsWindowVisible(window)){visible=true;return false;} return true;
        },IntPtr.Zero); return visible;
    }
    public static void Own(IntPtr window,int pid) {
        uint actual; GetWindowThreadProcessId(window,out actual);
        if(window==IntPtr.Zero || actual!=(uint)pid)throw new Exception("Window does not belong to launched test process");
    }
    public static long Send(IntPtr window,int pid,uint msg,long w,long l) {
        Own(window,pid); UIntPtr result;
        if(SendMessageTimeout(window,msg,new IntPtr(w),new IntPtr(l),2,3000,out result)==IntPtr.Zero)throw new Exception("Window message timed out");
        return unchecked((long)result.ToUInt64());
    }
    public static string Text(IntPtr window,int pid) {
        Own(window,pid); var text=new StringBuilder(16384); UIntPtr result;
        if(SendTextTimeout(window,13,new IntPtr(text.Capacity),text,2,3000,out result)==IntPtr.Zero)throw new Exception("Window text timed out");
        return text.ToString();
    }
    public static string Row(IntPtr list,int pid,int row) {
        Own(list,pid); var text=new StringBuilder(2048); UIntPtr result;
        if(SendTextTimeout(list,0x189,new IntPtr(row),text,2,3000,out result)==IntPtr.Zero)throw new Exception("List text timed out");
        return text.ToString();
    }
}
'@
$root=if($WorkRoot){[IO.Path]::GetFullPath($WorkRoot)}else{[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../out/test-work'))}
$work=Join-Path $root ('workbench-'+[guid]::NewGuid().ToString('N'))
[IO.Directory]::CreateDirectory($work) | Out-Null
$settingsRoot=Join-Path $work 'localappdata'
[IO.Directory]::CreateDirectory($settingsRoot) | Out-Null
$unicode=Join-Path $work ('fixture-'+[char]0x00E7+[char]0x00E3+[char]0x6A21+'.glb')
Copy-Item -LiteralPath $Source -Destination $unicode
$originalHash=(Get-FileHash -LiteralPath $Source -Algorithm SHA256).Hash
$copyHash=(Get-FileHash -LiteralPath $unicode -Algorithm SHA256).Hash
$clock=[Diagnostics.Stopwatch]::StartNew()
$checks=[Collections.Generic.List[string]]::new()
$records=[Collections.Generic.List[object]]::new()
function Check([bool]$condition,[string]$name) { if(-not $condition){throw "Assertion failed: $name"}; $checks.Add($name) }
function Inspect-Backend {
    $info=[Diagnostics.ProcessStartInfo]::new($Exe)
    $info.UseShellExecute=$false; $info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true; $info.RedirectStandardError=$true
    foreach($arg in @('inspect',$unicode)){$info.ArgumentList.Add($arg)}
    $process=[Diagnostics.Process]::Start($info)
    try {
        $stdout=$process.StandardOutput.ReadToEndAsync(); $stderr=$process.StandardError.ReadToEndAsync()
        if(-not $process.WaitForExit(10000)){throw 'Backend inspection deadline exceeded'}
        $text=$stdout.GetAwaiter().GetResult()
        $text | Set-Content -LiteralPath (Join-Path $work 'backend.json')
        $stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $work 'backend.stderr.log')
        $report=$text | ConvertFrom-Json
        Check ($report.operation -eq 'asset.inspect') 'Backend inspection report identity'
        return $report
    } finally {
        if(-not $process.HasExited){$process.Kill($true);[void]$process.WaitForExit(5000)}
        $process.Dispose()
    }
}
function Run-Exe([string[]]$Arguments) {
    $info=[Diagnostics.ProcessStartInfo]::new($Exe)
    $info.UseShellExecute=$false; $info.CreateNoWindow=$true; $info.RedirectStandardOutput=$true; $info.RedirectStandardError=$true
    foreach($arg in $Arguments){$info.ArgumentList.Add($arg)}
    $run=[Diagnostics.Process]::Start($info)
    try {
        $stdout=$run.StandardOutput.ReadToEndAsync(); $stderr=$run.StandardError.ReadToEndAsync()
        if(-not $run.WaitForExit(20000)){throw "Command deadline exceeded: $($Arguments -join ' ')"}
        return @{Code=$run.ExitCode;Out=$stdout.GetAwaiter().GetResult();Err=$stderr.GetAwaiter().GetResult()}
    } finally {
        if(-not $run.HasExited){$run.Kill($true);[void]$run.WaitForExit(5000)}
        $run.Dispose()
    }
}
function Check-UVPixels([string]$name) {
    # Pixel evidence needs a visible capture; test windows stay hidden (owner 2026-10-21), so this is pending.
    $records.Add(@{Capture=$null;Name=$name;Scope='pending: UV pixel check needs a visible capture'}); return
    $bitmap=[Drawing.Bitmap]::new((Join-Path $work ($name+'.png')))
    try {
        $selection=0; $defect=0
        for($y=0;$y -lt $bitmap.Height;$y++){for($x=0;$x -lt $bitmap.Width;$x++){
            $pixel=$bitmap.GetPixel($x,$y)
            if($pixel.R -eq 59 -and $pixel.G -eq 220 -and $pixel.B -eq 202){$selection++}
            if($pixel.R -eq 238 -and $pixel.G -eq 102 -and $pixel.B -eq 103){$defect++}
        }}
        Check ($selection -gt 20) "Selected UV stroke pixels $name"
        Check ($defect -gt 20) "Diagnostic UV stroke pixels $name"
        $records.Add(@{Capture=$name;SelectedStrokePixels=$selection;DiagnosticStrokePixels=$defect})
    } finally {$bitmap.Dispose()}
}
function Wait-For([scriptblock]$test,[string]$label,[int]$seconds=20) {
    $until=[DateTime]::UtcNow.AddSeconds($seconds)
    do {
        if($clock.Elapsed.TotalSeconds -gt 150){throw 'Workbench test deadline exceeded'}
        if(& $test){return}
        Start-Sleep -Milliseconds 100
    } while([DateTime]::UtcNow -lt $until)
    throw "Timed out: $label"
}
function Capture([IntPtr]$window,[int]$processId,[string]$name,[bool]$client=$false) {
    [WorkbenchNative]::Own($window,$processId)
    # Test windows stay hidden (owner 2026-10-21), so visible-pixel captures are pending, never obtained by showing one.
    Check (-not [WorkbenchNative]::AnyVisible($processId)) "Still hidden at capture point $name"
    $records.Add(@{Capture=$null;Name=$name;Scope='pending: visible-pixel capture skipped; test windows stay hidden'})
    return
    $rect=[WorkbenchNative+Rect]::new()
    if($client){[void][WorkbenchNative]::GetClientRect($window,[ref]$rect)}else{[void][WorkbenchNative]::GetWindowRect($window,[ref]$rect)}
    $bitmap=[Drawing.Bitmap]::new($rect.Right-$rect.Left,$rect.Bottom-$rect.Top)
    $graphics=[Drawing.Graphics]::FromImage($bitmap)
    $dc=$graphics.GetHdc()
    try {
        $flags=2; if($client){$flags=3}
        Check ([WorkbenchNative]::PrintWindow($window,$dc,$flags)) "PrintWindow $name"
    } finally { $graphics.ReleaseHdc($dc); $graphics.Dispose() }
    try {
        $path=Join-Path $work ($name+'.png')
        $bitmap.Save($path,[Drawing.Imaging.ImageFormat]::Png)
        $colors=[Collections.Generic.HashSet[int]]::new()
        for($y=0;$y -lt $bitmap.Height;$y+=8){for($x=0;$x -lt $bitmap.Width;$x+=8){[void]$colors.Add($bitmap.GetPixel($x,$y).ToArgb())}}
        Check ($colors.Count -ge 4) "Nonblank native UI $name"
        $records.Add(@{Capture=$path;Width=$bitmap.Width;Height=$bitmap.Height;SampledColors=$colors.Count;SHA256=(Get-FileHash -LiteralPath $path).Hash;Scope='Native UI capture only; PrintWindow does not qualify DX12 content'})
    } finally { $bitmap.Dispose() }
}
function Run-Case([string]$name,[string]$inputPath,[hashtable]$extraEnv=@{}) {
    $info=[Diagnostics.ProcessStartInfo]::new($Exe)
    $info.WorkingDirectory=$work; $info.UseShellExecute=$false; $info.CreateNoWindow=$true
    $info.WindowStyle=[Diagnostics.ProcessWindowStyle]::Hidden
    $info.RedirectStandardOutput=$true; $info.RedirectStandardError=$true
    $info.Environment['LOCALAPPDATA']=$settingsRoot # Private per-user settings; never the tester's profile.
    $info.Environment['UZASSET_TEST_HIDDEN']='1' # Owner 2026-10-21: no visible test windows; messages only.
    foreach($key in $extraEnv.Keys){if($key -eq '__CWD'){$info.WorkingDirectory=$extraEnv[$key]}elseif($key -eq '__RENDERER'){}else{$info.Environment[$key]=$extraEnv[$key]}}
    $info.ArgumentList.Add('workbench')
    if($inputPath){$info.ArgumentList.Add($inputPath)}
    $rendererArg=if($extraEnv.ContainsKey('__RENDERER')){$extraEnv['__RENDERER']}else{$Renderer}
    if($rendererArg){$info.ArgumentList.Add('--renderer');$info.ArgumentList.Add($rendererArg)}
    $process=[Diagnostics.Process]::new(); $process.StartInfo=$info
    $started=$false; $window=[IntPtr]::Zero; $elapsed=[Diagnostics.Stopwatch]::StartNew()
    try {
        $started=$process.Start(); Check $started "Launch $name"
        $stdout=$process.StandardOutput.ReadToEndAsync(); $stderr=$process.StandardError.ReadToEndAsync()
        # EnumWindows can see the window during WM_CREATE: wait until its last-created control (the 3D pane) exists.
        Wait-For { if($process.HasExited){throw "Workbench exited early: $name"}; $found=[WorkbenchNative]::Find($process.Id); $found -ne [IntPtr]::Zero -and [WorkbenchNative]::GetDlgItem($found,1036) -ne [IntPtr]::Zero } "Window $name"
        $script:killedWorkbench=$false
        $window=[WorkbenchNative]::Find($process.Id)
        Check (-not [WorkbenchNative]::AnyVisible($process.Id) -and [WorkbenchNative]::GetForegroundWindow() -ne $window) "No visible or foreground test window: $name"
        $status=[WorkbenchNative]::GetDlgItem($window,1007)
        $list=[WorkbenchNative]::GetDlgItem($window,1006)
        $uv=[WorkbenchNative]::GetDlgItem($window,1008)
        foreach($control in @($status,$list,$uv)){[WorkbenchNative]::Own($control,$process.Id)}
        if($name -eq 'loaded') {
            Wait-For { [WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -gt 0 } 'Loaded face list' 30
            $count=[WorkbenchNative]::Send($list,$process.Id,0x18B,0,0)
            Check ([WorkbenchNative]::Text($window,$process.Id).Contains([IO.Path]::GetFileName($unicode))) 'Unicode filename preserved in title'
            Check ($count -eq $backend.summary.triangles) 'UI triangle count matches backend'
            $uiFaces=@(for($row=0;$row -lt $count;$row++){[WorkbenchNative]::Send($list,$process.Id,0x199,$row,0)})
            Check (-not (Compare-Object @($backend.uv.faces.triangle) $uiFaces)) 'UI source face IDs match backend'
            $firstFace=[WorkbenchNative]::Send($list,$process.Id,0x199,0,0)
            [void][WorkbenchNative]::Send($list,$process.Id,0x186,0,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1006 -bor (1 -shl 16)),$list.ToInt64())
            Wait-For { [WorkbenchNative]::Text($uv,$process.Id) -match "(?i)face\D+$firstFace(?:\D|$)" } 'First UV selection linkage'
            Capture $uv $process.Id 'first-selected-uv' $true
            Check-UVPixels 'first-selected-uv'
            $selected=[WorkbenchNative]::Send($list,$process.Id,0x199,1,0)
            [void][WorkbenchNative]::Send($list,$process.Id,0x186,1,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1006 -bor (1 -shl 16)),$list.ToInt64())
            # UV selection getter is supplied by the native view and reads its actual paint state.
            Wait-For { [WorkbenchNative]::Text($uv,$process.Id) -match "(?i)face\D+$selected(?:\D|$)" } 'UV selection linkage'
            $records.Add(@{SelectedFace=$selected;UVText=[WorkbenchNative]::Text($uv,$process.Id);Status=[WorkbenchNative]::Text($status,$process.Id)})
            Capture $window $process.Id 'loaded-window'
            Capture $uv $process.Id 'selected-uv' $true
            Check-UVPixels 'selected-uv'
            # Pending with the captures: a different selected face changing the UV image needs visible pixels.
            $materials=[WorkbenchNative]::GetDlgItem($window,1005)
            Check ([WorkbenchNative]::Send($materials,$process.Id,0x146,0,0) -eq 3) 'Material filter has all plus two domains'
            [void][WorkbenchNative]::Send($materials,$process.Id,0x14E,2,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1005 -bor (1 -shl 16)),$materials.ToInt64())
            Check ([WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -eq 2) 'Material filter shows two matching faces'
            $filtered=@(for($row=0;$row -lt 2;$row++){[WorkbenchNative]::Send($list,$process.Id,0x199,$row,0)})
            Check (-not (Compare-Object @(2,3) $filtered)) 'Material filter preserves source face IDs'
            Check ([WorkbenchNative]::Text($uv,$process.Id) -match 'No selected face') 'Material filter clears incompatible selection'
            [void][WorkbenchNative]::Send($materials,$process.Id,0x14E,0,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1005 -bor (1 -shl 16)),$materials.ToInt64())
            [void][WorkbenchNative]::Send($list,$process.Id,0x186,1,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1006 -bor (1 -shl 16)),$list.ToInt64())
            Check ([WorkbenchNative]::Text($uv,$process.Id) -match "(?i)face\D+$selected(?:\D|$)") 'Selection restored before reload'
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1002,0)
            Wait-For { [WorkbenchNative]::Text($uv,$process.Id) -match 'No selected face' } 'Reload clears previous selection'
            Wait-For { [WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -eq $count } 'Reload face count' 30
            [WorkbenchNative]::Own($window,$process.Id)
            Check ([WorkbenchNative]::SetWindowPos($window,[IntPtr]::Zero,0,0,900,600,0x16)) 'Resize own window'
            Start-Sleep -Milliseconds 250
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1003,0)
            Capture $window $process.Id 'resized-window'
            Capture $window $process.Id 'resized-client' $true
            $clientRect=[WorkbenchNative+Rect]::new()
            [void][WorkbenchNative]::GetClientRect($window,[ref]$clientRect)
            $uvRect=[WorkbenchNative+Rect]::new()
            [void][WorkbenchNative]::GetWindowRect($uv,[ref]$uvRect)
            [void][WorkbenchNative]::MapWindowPoints([IntPtr]::Zero,$window,[ref]$uvRect,2)
            # The UV view, the splitter and the docked 3D pane share the right side, edge to edge.
            $splitRect=[WorkbenchNative+Rect]::new(); [void][WorkbenchNative]::GetWindowRect([WorkbenchNative]::GetDlgItem($window,1035),[ref]$splitRect); [void][WorkbenchNative]::MapWindowPoints([IntPtr]::Zero,$window,[ref]$splitRect,2)
            $paneRect=[WorkbenchNative+Rect]::new(); [void][WorkbenchNative]::GetWindowRect([WorkbenchNative]::GetDlgItem($window,1036),[ref]$paneRect); [void][WorkbenchNative]::MapWindowPoints([IntPtr]::Zero,$window,[ref]$paneRect,2)
            Check ($uvRect.Right -eq $splitRect.Left -and $splitRect.Right -eq $paneRect.Left -and $paneRect.Right -ge $clientRect.Right-40) 'UV view, splitter and 3D pane fill the right side of the window'
            foreach($control in @($status,$list,$uv,[WorkbenchNative]::GetDlgItem($window,1012),[WorkbenchNative]::GetDlgItem($window,1014),[WorkbenchNative]::GetDlgItem($window,1015),[WorkbenchNative]::GetDlgItem($window,1035),[WorkbenchNative]::GetDlgItem($window,1036),[WorkbenchNative]::GetDlgItem($window,1038))) {
                [WorkbenchNative]::Own($control,$process.Id)
                $childRect=[WorkbenchNative+Rect]::new()
                [void][WorkbenchNative]::GetWindowRect($control,[ref]$childRect)
                [void][WorkbenchNative]::MapWindowPoints([IntPtr]::Zero,$window,[ref]$childRect,2)
                Check ($childRect.Left -ge 0 -and $childRect.Top -ge 0 -and $childRect.Right -le $clientRect.Right -and $childRect.Bottom -le $clientRect.Bottom -and $childRect.Right -gt $childRect.Left -and $childRect.Bottom -gt $childRect.Top) 'Resized control remains inside client bounds'
            }
            Check ([WorkbenchNative]::SetWindowPos($window,[IntPtr]::Zero,0,0,1200,800,0x16)) 'Resize own window to second size'
            Start-Sleep -Milliseconds 250
            Capture $window $process.Id 'large-window'
            Check ((Get-FileHash -LiteralPath $unicode).Hash -eq $copyHash) 'Unicode source unchanged'
            # Camera preset combo (phase18 1.3): the cook_preview presets without "custom", three-quarter by default,
            # the chosen preset shown in the status bar.
            $camera=[WorkbenchNative]::GetDlgItem($window,1023)
            [WorkbenchNative]::Own($camera,$process.Id)
            Check ([WorkbenchNative]::Send($camera,$process.Id,0x146,0,0) -eq 7) 'Camera combo lists the seven presets'
            Check ([WorkbenchNative]::Send($camera,$process.Id,0x147,0,0) -eq 0 -and [WorkbenchNative]::Text($status,$process.Id) -match 'camera three-quarter') 'Default camera preset is three-quarter'
            [void][WorkbenchNative]::Send($camera,$process.Id,0x14E,1,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1023 -bor (1 -shl 16)),$camera.ToInt64())
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'camera front yaw 0 pitch 0 zoom 1\.200') 'Chosen camera preset shown in the status'
            # Orbit/zoom commands (View menu): the reference camera the next preview or capture uses.
            foreach ($command in @(1029, 1029, 1030, 1032)) { [void][WorkbenchNative]::Send($window,$process.Id,0x111,$command,0) }
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'camera front yaw 30 pitch 15 zoom 0\.960') "Orbit right x2, up and zoom in recorded ($([WorkbenchNative]::Text($status,$process.Id)))"
            foreach ($command in @(1028, 1028, 1028, 1031, 1031, 1033)) { [void][WorkbenchNative]::Send($window,$process.Id,0x111,$command,0) }
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'camera front yaw -15 pitch -15 zoom 1\.200') 'Orbit left, down and zoom out step back'
            foreach ($command in @(1031, 1031, 1031, 1031, 1031, 1031, 1031)) { [void][WorkbenchNative]::Send($window,$process.Id,0x111,$command,0) }
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'pitch -85 ') 'Pitch stops at -85 degrees'
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1034,0)
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'camera front yaw 0 pitch 0 zoom 1\.200' -and [WorkbenchNative]::Text($status,$process.Id) -match '3D shows material') 'Camera reset; the 3D view shows the source material by default'
            [void][WorkbenchNative]::Send($list,$process.Id,0x186,0,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1006 -bor (1 -shl 16)),$list.ToInt64())
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'selected triangle \d+ \(linked to the 3D highlight\)') 'Selected face is announced as linked to the 3D highlight'
        } elseif($name -eq 'dpi-144') {
            # Forced 144 DPI (UZASSET_TEST_DPI): the minimum window size and the job column scale by 1.5 against 96 DPI.
            [WorkbenchNative]::Own($window,$process.Id)
            Check ([WorkbenchNative]::SetWindowPos($window,[IntPtr]::Zero,0,0,100,100,0x16)) 'Shrink below the minimum at 144 DPI'
            Start-Sleep -Milliseconds 250
            $rect=[WorkbenchNative+Rect]::new()
            [void][WorkbenchNative]::GetWindowRect($window,[ref]$rect)
            Check (($rect.Right-$rect.Left) -eq 1200 -and ($rect.Bottom-$rect.Top) -eq 780) "Minimum window size scales to 1200x780 at 144 DPI (got $($rect.Right-$rect.Left)x$($rect.Bottom-$rect.Top))"
            $records.Add(@{Case='dpi-144';MinimumWindow=@(($rect.Right-$rect.Left),($rect.Bottom-$rect.Top))})
        } elseif($name -eq 'dpi-96') {
            [WorkbenchNative]::Own($window,$process.Id)
            Check ([WorkbenchNative]::SetWindowPos($window,[IntPtr]::Zero,0,0,100,100,0x16)) 'Shrink below the minimum at 96 DPI'
            Start-Sleep -Milliseconds 250
            $rect=[WorkbenchNative+Rect]::new()
            [void][WorkbenchNative]::GetWindowRect($window,[ref]$rect)
            Check (($rect.Right-$rect.Left) -eq 800 -and ($rect.Bottom-$rect.Top) -eq 520) "Minimum window size is 800x520 at 96 DPI (got $($rect.Right-$rect.Left)x$($rect.Bottom-$rect.Top))"
        } elseif($name -eq 'capture-failure') {
            # Capture 3D Preview with a renderer path that is not a runtime: the hidden child fails, the host reports
            # it, nothing is published and the destination stays free for a later capture.
            Wait-For { [WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -gt 0 } 'Faces listed for the capture'
            [void][WorkbenchNative]::Send($list,$process.Id,0x186,0,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1006 -bor (1 -shl 16)),$list.ToInt64())
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1024,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Error: 3D capture exited with code [1-9]' } 'Failed capture child reaches the status' 30
            $t=[WorkbenchNative]::Text($status,$process.Id)
            Check ($t -match '(?i)dll|load|runtime|dependency' -and -not (Test-Path -LiteralPath $script:capturePng) -and -not (Test-Path -LiteralPath ($script:capturePng+'.json'))) "Failed capture publishes nothing and names the cause ($t)"
            Check (-not [WorkbenchNative]::AnyVisible($process.Id)) 'No window became visible during the capture'
        } elseif($name -eq 'capture') {
            Wait-For { [WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -gt 0 } 'Faces listed for the capture'
            [void][WorkbenchNative]::Send($list,$process.Id,0x186,1,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1006 -bor (1 -shl 16)),$list.ToInt64())
            $script:capturedFace=[int][WorkbenchNative]::Send($list,$process.Id,0x199,1,0)
            $camera=[WorkbenchNative]::GetDlgItem($window,1023)
            [void][WorkbenchNative]::Send($camera,$process.Id,0x14E,1,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1023 -bor (1 -shl 16)),$camera.ToInt64())
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1029,0)   # orbit right 15 degrees
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1024,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Capture published|Error' } 'Hidden capture finished' 90
            $t=[WorkbenchNative]::Text($status,$process.Id)
            Check ($t -match 'Capture published' -and (Test-Path -LiteralPath $script:capturePng) -and (Test-Path -LiteralPath ($script:capturePng+'.json'))) "Hidden capture published with its receipt ($t)"
            Check (-not [WorkbenchNative]::AnyVisible($process.Id)) 'No window became visible during the GPU capture'
            $details=[WorkbenchNative]::GetDlgItem($window,1015)
            $d=[WorkbenchNative]::Text($details,$process.Id)
            Check ($d.Contains("Selected source faces: [$($script:capturedFace)]") -and $d.Contains('Camera preset: front yaw 15.0 pitch 0.0') -and $d.Contains('Runtime camera:') -and $d.Contains('3D channel: material; mapping engine(x, y, z) = gltf(z, -x, y)')) "Capture details show the selection, the orbit camera, the channel and the mapping ($d)"
            Check ($d.Contains('Rendering (texture_sampling): material textures use the runtime''s static sampler s0') -and $d.Contains('Rendering (output): uz_capture_screenshot reads back') -and -not $d.Contains('Material notices')) 'Capture details state the rendering assumptions; the fixture has no material notices'
        } elseif($name -eq 'capture-textured') {
            # The UV background channel drives the 3D view: Roughness (G) chosen in the UV combo is what the capture shows.
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Loaded' } 'Textured GLB loaded for the capture' 30
            $channels=[WorkbenchNative]::GetDlgItem($window,1027)
            [void][WorkbenchNative]::Send($channels,$process.Id,0x14E,2,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1027 -bor (1 -shl 16)),$channels.ToInt64())
            Check ([WorkbenchNative]::Text($status,$process.Id) -match '3D shows roughness') 'Roughness channel chosen for the 3D view'
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1024,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Capture published|Error' } 'Hidden textured capture finished' 90
            $t=[WorkbenchNative]::Text($status,$process.Id)
            Check ($t -match 'Capture published') "Hidden textured capture published ($t)"
            Check (-not [WorkbenchNative]::AnyVisible($process.Id)) 'No window became visible during the textured capture'
        } elseif($name -eq 'texture-channels') {
            # PBR channels in the UV view (phase18 1.4): a GLB with an embedded 8 x 8 PNG base colour and a 4 x 4
            # metallic-roughness texture on material 0; the channel combo lists them and the status names the one shown.
            Wait-For { [WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -ge 0 -and [WorkbenchNative]::Text($status,$process.Id) -match 'Loaded' } 'Textured GLB loaded' 30
            $channels=[WorkbenchNative]::GetDlgItem($window,1027)
            [WorkbenchNative]::Own($channels,$process.Id)
            Check ([WorkbenchNative]::Send($channels,$process.Id,0x146,0,0) -eq 4) 'Channel combo lists Checker, base colour, roughness and metallic'
            Check ([WorkbenchNative]::Send($channels,$process.Id,0x147,0,0) -eq 0 -and [WorkbenchNative]::IsWindowEnabled($channels)) 'Checker selected by default and the combo enabled'
            [void][WorkbenchNative]::Send($channels,$process.Id,0x14E,1,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1027 -bor (1 -shl 16)),$channels.ToInt64())
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'texture base colour of material 0 \(8x8\)') "Base colour channel shown in the status ($([WorkbenchNative]::Text($status,$process.Id)))"
            Check ([WorkbenchNative]::Text($uv,$process.Id) -notmatch 'display unavailable') 'UV view keeps painting with a texture background'
            [void][WorkbenchNative]::Send($channels,$process.Id,0x14E,3,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1027 -bor (1 -shl 16)),$channels.ToInt64())
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'texture metallic \(b\) of material 0 \(4x4\)') 'Metallic channel of the 4 x 4 texture shown'
            [void][WorkbenchNative]::Send($channels,$process.Id,0x14E,0,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1027 -bor (1 -shl 16)),$channels.ToInt64())
            Check ([WorkbenchNative]::Text($status,$process.Id) -notmatch 'texture ') 'Checker restores the status'
            Capture $window $process.Id 'texture-channels-window'
        } elseif($name -eq 'material-notices') {
            # A source material feature the views do not render (here doubleSided) is announced, not silently dropped.
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Loaded' } 'Double-sided GLB loaded' 30
            Check ([WorkbenchNative]::Text($status,$process.Id) -match '1 material notices: the UV and 3D material views are not full material parity') "The status announces the material notice ($([WorkbenchNative]::Text($status,$process.Id)))"
        } elseif($name -eq 'texture-none') {
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Loaded' } 'Untextured GLB loaded' 30
            $channels=[WorkbenchNative]::GetDlgItem($window,1027)
            [WorkbenchNative]::Own($channels,$process.Id)
            Check ([WorkbenchNative]::Send($channels,$process.Id,0x146,0,0) -eq 1 -and -not [WorkbenchNative]::IsWindowEnabled($channels)) 'Untextured GLB offers only the checker, combo disabled'
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'textures: the GLB has no images or no materials') 'Status explains why no texture channel exists'
        } elseif($name -eq 'compare') {
            # The source loads on the worker first; a comparison asked meanwhile is refused as busy.
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Loaded' } 'Source loaded before comparing' 30
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1025,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Compared|Error' } 'Comparison finished'
            $t=[WorkbenchNative]::Text($status,$process.Id)
            Check ($t -match 'Compared compare-a\.png with compare-b\.png: 6 of 128 pixels differ \(max 40\); difference image published') "Comparison result in the status ($t)"
            $details=[WorkbenchNative]::GetDlgItem($window,1015)
            $d=[WorkbenchNative]::Text($details,$process.Id)
            Check ($d.Contains('Mismatching pixels: 6') -and $d.Contains('Mismatch box: left 4, top 2, right 6, bottom 3') -and $d.Contains('Difference image:')) 'Comparison details show the counts, the box and the difference image'
            Check (Test-Path -LiteralPath $script:comparePng) 'Difference image published by the workbench'
            Capture $window $process.Id 'compare-window'
        } elseif($name -eq 'jobs-select') {
            $ops=[WorkbenchNative]::GetDlgItem($window,1012); $jobs=[WorkbenchNative]::GetDlgItem($window,1014); $details=[WorkbenchNative]::GetDlgItem($window,1015)
            Wait-For { [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0) -eq 2 } 'Job list of the prepared store'
            $opCount=[WorkbenchNative]::Send($ops,$process.Id,0x18B,0,0)
            $uiOps=@(for($row=0;$row -lt $opCount;$row++){[WorkbenchNative]::Row($ops,$process.Id,$row)})
            Check ($opCount -eq @($registry).Count) "Operation list matches the dispatcher registry ($opCount)"
            Check (-not (Compare-Object @($registry | ForEach-Object {"$($_.name) v$($_.version)"}) $uiOps)) 'Operation names and versions match the registry'
            $rows=@(for($row=0;$row -lt 2;$row++){[WorkbenchNative]::Row($jobs,$process.Id,$row)})
            $failedRow=[array]::FindIndex([string[]]$rows,[Predicate[string]]{param($r) $r.Contains($failedJob.id)})
            $okRow=[array]::FindIndex([string[]]$rows,[Predicate[string]]{param($r) $r.Contains($okJob.id)})
            Check ($rows[$failedRow].StartsWith('failed') -and $rows[$okRow].StartsWith('succeeded')) 'Job rows show each job state'
            [void][WorkbenchNative]::Send($jobs,$process.Id,0x186,$failedRow,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1014 -bor (1 -shl 16)),$jobs.ToInt64())
            Wait-For { [WorkbenchNative]::Text($details,$process.Id).Contains('State: failed') } 'Failed job details'
            $text=[WorkbenchNative]::Text($details,$process.Id)
            Check ($text.Contains('State: failed') -and $text.Contains('Event: uzasset.job-event/1 state_changed running -> failed')) 'Failed job state and event shown'
            Check ($text.Contains("input bad.glb sha256 $badHash")) 'Failed job source hash shown'
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1017,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'has no result to open' } 'Failed job open refused'
            Check ([WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -eq 0 -and [WorkbenchNative]::Text($status,$process.Id) -match 'has no result to open') 'Failed job opens no result'
            [void][WorkbenchNative]::Send($jobs,$process.Id,0x186,$okRow,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1014 -bor (1 -shl 16)),$jobs.ToInt64())
            Wait-For { [WorkbenchNative]::Text($details,$process.Id).Contains('Outputs: [') } 'Succeeded job verified details'
            $text=[WorkbenchNative]::Text($details,$process.Id)
            Check ($text.Contains('State: succeeded') -and $text.Contains('Event: uzasset.job-event/1 state_changed running -> succeeded')) 'Succeeded job state and event shown'
            Check ($text.Contains("input tiny.glb sha256 $tinyHash")) 'Succeeded job source hash shown'
            Check ($text.Contains("report.json sha256 $($okJob.report_sha256) [verified]")) 'Report provenance verified'
            Check ($text.Contains('Outputs: [verified]')) 'Outputs verified'
            foreach($output in $okJob.outputs){Check ($text.Contains("$($output.name)  $($output.bytes) bytes  sha256 $($output.sha256)")) "Output provenance $($output.name)"}
            Check ($text.Contains('Report contents:') -and $text.Contains('"uv.charts"')) 'Report contents shown'
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1017,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'hash verified|Error' } 'Job output loaded' 30
            Check ([WorkbenchNative]::Text($status,$process.Id) -match "result job $($okJob.id) output charted\.glb from store \(hash verified\)") "Job output loaded with verified hash: $([WorkbenchNative]::Text($status,$process.Id))"
            Check ([WorkbenchNative]::Text($window,$process.Id).Contains('charted.glb')) 'Output name in title'
            Check ([WorkbenchNative]::Text($status,$process.Id) -match '\| (\d+) triangles') 'Job output triangle count shown'
            $script:jobTriangles=$Matches[1]
            $settings=Get-Content -LiteralPath (Join-Path $settingsRoot 'UzAsset3D/workbench-settings.json') -Raw | ConvertFrom-Json
            Check ($settings.schema -eq 'uzasset.workbench-settings/1' -and $settings.selected_result.job -eq $okJob.id -and $settings.selected_result.output -eq 'charted.glb' -and [IO.Path]::GetFullPath($settings.selected_result.store) -eq [IO.Path]::GetFullPath($store)) 'Selected result persisted'
            Capture $window $process.Id 'job-result-window'
            Capture $details $process.Id 'job-details' $true
        } elseif($name -eq 'jobs-restore') {
            $jobs=[WorkbenchNative]::GetDlgItem($window,1014)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'hash verified|Error' } 'Restored job output' 30
            Check ([WorkbenchNative]::Text($status,$process.Id) -match "\| $($script:jobTriangles) triangles") 'Restored output has the same triangles'
            $row=[WorkbenchNative]::Send($jobs,$process.Id,0x188,0,0)
            Check ([WorkbenchNative]::Row($jobs,$process.Id,[int]$row).Contains($okJob.id)) 'Restored job selected'
            Check ([WorkbenchNative]::Text($status,$process.Id) -match "result job $($okJob.id) output charted\.glb from store \(hash verified\)") 'Restored result verified'
            Capture $window $process.Id 'job-restored-window'
        } elseif($name -eq 'jobs-tampered') {
            $details=[WorkbenchNative]::GetDlgItem($window,1015)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'INTEGRITY FAILURE' } 'Integrity failure status' 30
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'report\.json does not match report_sha256; result not opened') 'Tampered report named'
            Check ([WorkbenchNative]::Text($details,$process.Id).Contains('[INTEGRITY FAILURE: report.json does not match report_sha256]')) 'Details show the integrity failure'
            Check (-not [WorkbenchNative]::Text($details,$process.Id).Contains('Report contents:')) 'Tampered report not opened'
            Start-Sleep -Milliseconds 500
            Check ([WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -eq 0 -and [WorkbenchNative]::Text($status,$process.Id) -notmatch '\d+ triangles') 'Tampered result not loaded'
            Capture $window $process.Id 'job-tampered-window'
        } elseif($name -in @('restore-hash-changed','restore-output-missing')) {
            $expected=if($name -eq 'restore-hash-changed'){'different SHA-256 than the saved selection; nothing opened'}else{'is no longer in job'}
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Error' } "Restore refusal $name" 30
            Check ([WorkbenchNative]::Text($status,$process.Id).Contains($expected)) "Restore refused: $name ($([WorkbenchNative]::Text($status,$process.Id)))"
            Start-Sleep -Milliseconds 300
            Check ([WorkbenchNative]::Text($status,$process.Id) -notmatch '\d+ triangles|result job') "No substitute output opened: $name"
            Capture $window $process.Id $name
        } elseif($name -eq 'reload-two-stores') {
            $jobs=[WorkbenchNative]::GetDlgItem($window,1014)
            Wait-For { [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0) -ge 2 } 'Store A job list'
            $rows=@(for($row=0;$row -lt [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0);$row++){[WorkbenchNative]::Row($jobs,$process.Id,$row)})
            [void][WorkbenchNative]::Send($jobs,$process.Id,0x186,[array]::FindIndex([string[]]$rows,[Predicate[string]]{param($r) $r.Contains($okJob.id)}),0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1017,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'hash verified|Error' } 'Result from store A' 30
            Check ([WorkbenchNative]::Text($status,$process.Id) -match "result job $($okJob.id) output charted\.glb from store \(hash verified\)") 'Result opened from store A'
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1016,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Job store opened read-only: .*storeB' } 'Store B browsed' 30
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1002,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'job result opened|Error' } 'Reload after browsing B' 30
            $text=[WorkbenchNative]::Text($status,$process.Id)
            Check ($text -match "result job $($okJob.id) output charted\.glb from store \(hash verified\)" -and $text -notmatch 'from storeB') "Reload keeps store A provenance ($text)"
            Check ([WorkbenchNative]::Text($window,$process.Id).Contains('charted.glb')) 'Reloaded A output in title'
        } elseif($name -eq 'repair-face') {
            # Interactive UV edit: select a face, open the writable service, repair it through uv.repair.
            Wait-For { [WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -gt 0 } 'Faces listed for repair'
            [void][WorkbenchNative]::Send($list,$process.Id,0x186,0,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1006 -bor (1 -shl 16)),$list.ToInt64())
            $script:repairFace=[int][WorkbenchNative]::Send($list,$process.Id,0x199,0,0) # LB_GETITEMDATA of row 0
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1018,0)
            Wait-For { $t=[WorkbenchNative]::Text($status,$process.Id); $t -and $t -notmatch 'Opening writable|Reading job store' } 'Writable service for the repair'
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1021,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'hash verified|Error' } 'Repaired face result opened'
            $t=[WorkbenchNative]::Text($status,$process.Id)
            Check ($t -match 'hash verified' -and $t -match 'repaired\.glb') "Repaired UV face opens its verified result ($t)"
        } elseif($name -like 'submit*') {
            # Writable service (deliberate, separate from browsing) and submission through the shared JobService.
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1018,0)
            # The service message is followed at once by the store listing, so wait for the end of both.
            Wait-For { $t=[WorkbenchNative]::Text($status,$process.Id); $t -and $t -notmatch 'Opening writable|Reading job store' } "Writable service decision $name"
            if($name -eq 'submit-busy') {
                $t=[WorkbenchNative]::Text($status,$process.Id)
                Check ($t -match 'cannot open the writable job service') "A store owned by another service is refused cleanly ($t)"
            } else {
                $t=[WorkbenchNative]::Text($status,$process.Id)
                Check ($t -notmatch 'cannot open|Error') "Writable service opened ($t)"
                [void][WorkbenchNative]::Send($window,$process.Id,0x111,1019,0)
                if($name -eq 'submit-failed') {
                    Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'listed|Error' } 'Failed job listed'
                    $t=[WorkbenchNative]::Text($status,$process.Id)
                    $jobs=[WorkbenchNative]::GetDlgItem($window,1014)
                    $rows=@(for($row=0;$row -lt [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0);$row++){[WorkbenchNative]::Row($jobs,$process.Id,$row)})
                    Check ($t -match 'listed' -and @($rows | Where-Object { $_.StartsWith('failed') }).Count -eq 1) "A failed submitted job is listed with its state ($t; $($rows -join ' / '))"
                } elseif($name -eq 'submit-cancel') {
                    # The service holds the finished job before publication; Cancel reaches it through the token.
                    Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Submitting' } 'Submission running'
                    Start-Sleep -Milliseconds 300
                    [void][WorkbenchNative]::Send($window,$process.Id,0x111,1020,0)
                    Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'listed|Error' } 'Cancelled job listed'
                    $t=[WorkbenchNative]::Text($status,$process.Id)
                    Check ($t -match 'listed') "Cancelled submission is listed from the owned store ($t)"
                } elseif($name -eq 'submit-invalid') {
                    Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'submission|Busy|Error|ended' } 'Invalid parameter outcome'
                    $t=[WorkbenchNative]::Text($status,$process.Id)
                    Check ($t -match 'Error: submission' -and $t -match 'resolution') "Invalid parameter refused before submission ($t)"
                } else {
                    Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'hash verified|Error' } 'Submitted job result opened'
                    $text=[WorkbenchNative]::Text($status,$process.Id)
                    Check ($text -match 'hash verified' -and $text -match 'charted\.glb') "Submitted uv.charts job opened its verified GLB ($text)"
                }
            }
        } elseif($name -eq 'late-completion') {
            $jobs=[WorkbenchNative]::GetDlgItem($window,1014)
            Wait-For { [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0) -ge 2 } 'Job list'
            $rows=@(for($row=0;$row -lt [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0);$row++){[WorkbenchNative]::Row($jobs,$process.Id,$row)})
            [void][WorkbenchNative]::Send($jobs,$process.Id,0x186,[array]::FindIndex([string[]]$rows,[Predicate[string]]{param($r) $r.Contains($okJob.id)}),0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1017,0)
            Wait-For { Test-Path -LiteralPath (Join-Path $barrier "$($okJob.id).held") } 'Older open held at its completion' 30
            [void][WorkbenchNative]::Send($jobs,$process.Id,0x186,[array]::FindIndex([string[]]$rows,[Predicate[string]]{param($r) $r.Contains($copyId)}),0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1017,0)
            [IO.File]::WriteAllText((Join-Path $barrier "$($okJob.id).release"),'')
            Wait-For { Test-Path -LiteralPath (Join-Path $barrier "$copyId.held") } 'Newer open reached its completion' 30
            Check ([WorkbenchNative]::Text($status,$process.Id) -notmatch 'result job') 'Superseded older open loaded nothing'
            [IO.File]::WriteAllText((Join-Path $barrier "$copyId.release"),'')
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'hash verified|Error' } 'Newer result' 30
            $text=[WorkbenchNative]::Text($status,$process.Id)
            Check ($text -match "result job $copyId output charted\.glb" -and $text -notmatch "result job $($okJob.id)") "Only the newer output opens ($text)"
        } elseif($name -eq 'verify-limits') {
            $jobs=[WorkbenchNative]::GetDlgItem($window,1014)
            Wait-For { [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0) -eq 6 } 'Job list with limit jobs'
            foreach($limitId in @($bigId,$overflowId)) {
                $rows=@(for($row=0;$row -lt 6;$row++){[WorkbenchNative]::Row($jobs,$process.Id,$row)})
                $limitRow=[array]::FindIndex([string[]]$rows,[Predicate[string]]{param($r) $r.Contains($limitId)})
                [void][WorkbenchNative]::Send($jobs,$process.Id,0x186,$limitRow,0)
                [void][WorkbenchNative]::Send($window,$process.Id,0x111,1017,0)
                Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match "job $limitId not verified: limit" } "Limit refusal $limitId" 30
                Check ([WorkbenchNative]::Text($status,$process.Id) -notmatch '\d+ triangles|result job') "No result opens at the limit $limitId"
            }
        } elseif($name -eq 'gltf-result') {
            $jobs=[WorkbenchNative]::GetDlgItem($window,1014)
            Wait-For { [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0) -eq 3 } 'Job list with the glTF job'
            $rows=@(for($row=0;$row -lt 3;$row++){[WorkbenchNative]::Row($jobs,$process.Id,$row)})
            $gltfRow=[array]::FindIndex([string[]]$rows,[Predicate[string]]{param($r) $r.Contains($gltfId)})
            [void][WorkbenchNative]::Send($jobs,$process.Id,0x186,$gltfRow,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1017,0)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'no self-contained GLB output' } '.gltf result refused' 30
            Check ([WorkbenchNative]::Text($status,$process.Id) -notmatch '\d+ triangles') '.gltf result with external buffer not opened'
        } elseif($name -eq 'report-replaced') {
            $jobs=[WorkbenchNative]::GetDlgItem($window,1014); $details=[WorkbenchNative]::GetDlgItem($window,1015)
            Wait-For { [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0) -ge 2 } 'Job list'
            $rows=@(for($row=0;$row -lt [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0);$row++){[WorkbenchNative]::Row($jobs,$process.Id,$row)})
            $okRow=[array]::FindIndex([string[]]$rows,[Predicate[string]]{param($r) $r.Contains($okJob.id)})
            [void][WorkbenchNative]::Send($jobs,$process.Id,0x186,$okRow,0)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1014 -bor (1 -shl 16)),$jobs.ToInt64())
            Wait-For { [WorkbenchNative]::Text($details,$process.Id).Contains('Report contents:') } 'Verified report shown'
            [IO.File]::WriteAllText($reportPath,'{"replaced":"REPLACED-MARKER"}')
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1014 -bor (1 -shl 16)),$jobs.ToInt64())
            Wait-For { [WorkbenchNative]::Text($details,$process.Id).Contains('INTEGRITY FAILURE') } 'Replaced report detected'
            $text=[WorkbenchNative]::Text($details,$process.Id)
            Check (-not $text.Contains('REPLACED-MARKER') -and -not $text.Contains('Report contents:')) 'Replaced report text never shown as verified'
            Capture $details $process.Id 'report-replaced-details' $true
        } elseif($name -eq 'slow-verify') {
            $jobs=[WorkbenchNative]::GetDlgItem($window,1014)
            Wait-For { [WorkbenchNative]::Send($jobs,$process.Id,0x18B,0,0) -ge 2 } 'Job list'
            [void][WorkbenchNative]::Send($jobs,$process.Id,0x186,0,0)
            $timer=[Diagnostics.Stopwatch]::StartNew()
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,(1014 -bor (1 -shl 16)),$jobs.ToInt64())
            Check ($timer.Elapsed.TotalSeconds -lt 1) "Selection returns while verification runs ($($timer.Elapsed.TotalSeconds) s)"
            Check ([WorkbenchNative]::Text($status,$process.Id) -match 'Verifying job') 'Verification in progress shown'
            $timer.Restart(); [void][WorkbenchNative]::Send($window,$process.Id,0,0,0)
            Check ($timer.Elapsed.TotalSeconds -lt 1) 'Window answers messages during verification'
            Capture $window $process.Id 'slow-verify-window'
            $timer.Restart()
            Check ([WorkbenchNative]::PostMessage($window,0x10,[IntPtr]::Zero,[IntPtr]::Zero)) 'Close during verification'
            Check ($process.WaitForExit(5000)) "Close cancels verification promptly ($($timer.Elapsed.TotalSeconds) s)"
            $records.Add(@{Case='slow-verify';CloseSeconds=$timer.Elapsed.TotalSeconds})
        } elseif($name -eq 'docked-layout') {
            # Docked 3D pane (phase18 1.3), no renderer needed: accessible names through UI Automation, the keyboard
            # focus order through the pane, and the splitter by keys and by a mouse drag, all by window messages to
            # hidden owned windows (never the user's keyboard or mouse).
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Loaded' } 'Loaded for the docked layout' 30
            $splitter=[WorkbenchNative]::GetDlgItem($window,1035); $pane=[WorkbenchNative]::GetDlgItem($window,1036)
            foreach($control in @($splitter,$pane)){[WorkbenchNative]::Own($control,$process.Id)}
            Check ([WorkbenchNative]::ClassOf($pane) -eq 'UzAsset3DPreviewPane' -and [WorkbenchNative]::Text($pane,$process.Id) -eq '3D preview: not running' -and [WorkbenchNative]::Children($pane).Count -eq 0) 'The 3D pane is empty and says no preview runs'
            Check ([WorkbenchNative]::PerMonitorV2($window) -and [WorkbenchNative]::PerMonitorV2($pane)) 'Workbench and pane are per-monitor-v2 DPI aware'
            # Accessible names and roles (MSAA): labels name their lists, combos and edit; custom views name themselves.
            $accessible=@(@(1012,'Registered operations',33),@(1014,'Jobs (no store open)',33),@(1015,'Details',42),@(1005,'Material',46),
                          @(1023,"3D camera (preset, by the camera's side of the model)",46),@(1027,'UV background (texture channel of the material)',46),
                          @(1006,'Diagnostic faces',33),@(1035,'Splitter between the UV view and the 3D preview',10),@(1036,'3D preview: not running',10))
            foreach($entry in $accessible) {
                $control=[WorkbenchNative]::GetDlgItem($window,$entry[0])
                $accName=[WorkbenchMsaa]::Name($control); $accRole=[WorkbenchMsaa]::Role($control)
                Check ($accName -eq $entry[1] -and $accRole -eq $entry[2]) "Accessible name and role of control $($entry[0]): '$($entry[1])', role $($entry[2]) (got '$accName', role $accRole)"
            }
            Check ([WorkbenchMsaa]::Name($uv) -match '^UV view - ' -and [WorkbenchMsaa]::Role($uv) -eq 10) "Accessible name of the UV view ($([WorkbenchMsaa]::Name($uv)))"
            # Focus: the test hook focuses the face list; posted Tab keys walk faces -> UV view -> splitter -> 3D pane
            # -> (wrap) operations list; without a preview the pane keeps the focus itself.
            $foreground=[WorkbenchNative]::GetForegroundWindow()
            [void][WorkbenchNative]::PostMessage($window,0x8046,[IntPtr]1006,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::FocusOf($window) -eq $list } 'Test hook focuses the face list'
            foreach($expected in @($uv,$splitter,$pane,[WorkbenchNative]::GetDlgItem($window,1012))) {
                [void][WorkbenchNative]::PostMessage([WorkbenchNative]::FocusOf($window),0x100,[IntPtr]0x09,[IntPtr]::Zero)
                Wait-For { [WorkbenchNative]::FocusOf($window) -eq $expected } "Tab moves the focus to control $([WorkbenchNative]::GetDlgCtrlID($expected))"
            }
            Check ([WorkbenchNative]::GetForegroundWindow() -eq $foreground -and -not [WorkbenchNative]::AnyVisible($process.Id)) 'The focus moved inside the hidden window only; the foreground window is unchanged'
            # Splitter: End and Home put it at each limit (32 px, DPI-scaled), the arrows move it 16 px, a drag by its distance.
            $least=[int][Math]::Round(32*[WorkbenchNative]::GetDpiForWindow($window)/96.0); $step=[int][Math]::Round(16*[WorkbenchNative]::GetDpiForWindow($window)/96.0)
            [void][WorkbenchNative]::PostMessage($splitter,0x100,[IntPtr]0x23,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::OuterWidth($pane) -eq $least } 'End gives the 3D pane its smallest width'
            Check ([WorkbenchNative]::Text($status,$process.Id) -match "3D pane $least px wide") 'The status announces the split'
            [void][WorkbenchNative]::PostMessage($splitter,0x100,[IntPtr]0x24,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::OuterWidth($uv) -eq $least } 'Home gives the UV view its smallest width'
            [void][WorkbenchNative]::PostMessage($splitter,0x100,[IntPtr]0x27,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::OuterWidth($uv) -eq $least+$step } 'Right arrow widens the UV view by one step'
            $before=[WorkbenchNative]::OuterWidth($uv)
            [void][WorkbenchNative]::PostMessage($splitter,0x201,[IntPtr]1,[IntPtr]((10 -shl 16) -bor 3))
            [void][WorkbenchNative]::PostMessage($splitter,0x200,[IntPtr]1,[IntPtr]((10 -shl 16) -bor 43))
            [void][WorkbenchNative]::PostMessage($splitter,0x202,[IntPtr]0,[IntPtr]((10 -shl 16) -bor 43))
            Wait-For { [WorkbenchNative]::OuterWidth($uv) -eq $before+40 } 'A 40 px drag of the splitter widens the UV view by 40 px'
            Check ([WorkbenchNative]::FocusOf($window) -eq $splitter -and [WorkbenchNative]::GetForegroundWindow() -eq $foreground) 'The drag focused the splitter inside the hidden window only'
            # Enter on the empty pane is the 3D preview command (this case runs without a renderer, so it explains that).
            [void][WorkbenchNative]::PostMessage($pane,0x100,[IntPtr]0x0D,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match '3D preview needs a runtime DLL' } 'Enter on the pane asks for the 3D preview'
        } elseif($name -eq 'embed-refusals') {
            # The private docked-preview mode refuses every parent but the 3D pane of the workbench that started it, before
            # any runtime loads. Here the harness, not the workbench, starts it against that workbench's own pane.
            $pane=[WorkbenchNative]::GetDlgItem($window,1036); [WorkbenchNative]::Own($pane,$process.Id)
            $scene=Join-Path $work 'refusal.uzscene'; [IO.File]::WriteAllText($scene,'{"entities":[]}')
            $fakeDll=Join-Path $work 'refusal-runtime.dll'
            $refusals=@(
                @{Arg='0';Expect='--embed-parent needs a nonzero decimal window handle'},
                @{Arg='0x10';Expect='--embed-parent needs a nonzero decimal window handle'},
                @{Arg='1';Expect='embedding parent is not a live window'},
                @{Arg="$([WorkbenchNative]::GetDesktopWindow().ToInt64())";Expect='embedding parent is not a workbench 3D pane'},
                @{Arg="$($window.ToInt64())";Expect='embedding parent is not a workbench 3D pane'},
                @{Arg="$($pane.ToInt64())";Expect='embedding parent window is not owned by the process that started this preview'})
            foreach($refusal in $refusals) {
                $r=Run-Exe @('preview',$scene,'--renderer',$fakeDll,'--embed-parent',$refusal.Arg)
                Check ($r.Code -eq 1 -and $r.Err.Contains($refusal.Expect)) "Embedding refused: $($refusal.Expect) ($($r.Err.Trim()))"
            }
            $r=Run-Exe @('preview',$scene,'--renderer',$fakeDll,'--embed-parent',"$($pane.ToInt64())",'--capture',(Join-Path $work 'never.png'))
            Check ($r.Code -eq 1 -and $r.Err.Contains('--embed-parent takes only --renderer') -and -not (Test-Path -LiteralPath (Join-Path $work 'never.png'))) 'An embedded preview cannot capture'
            Check ([WorkbenchNative]::Children($pane).Count -eq 0 -and [WorkbenchNative]::Text($pane,$process.Id) -eq '3D preview: not running' -and -not [WorkbenchNative]::AnyVisible($process.Id)) 'Refused embeddings leave the pane empty and nothing visible'
        } elseif($name -eq 'form-unicode') {
            # Unicode text input and accessible names in the submission form, opened hidden through the test service.
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1018,0)
            Wait-For { $t=[WorkbenchNative]::Text($status,$process.Id); $t -and $t -notmatch 'Opening writable|Reading job store' } 'Writable service for the form'
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1019,0)
            Wait-For { [WorkbenchNative]::FindClass($process.Id,'UzAsset3DSubmitForm') -ne [IntPtr]::Zero } 'Submission form created'
            $form=[WorkbenchNative]::FindClass($process.Id,'UzAsset3DSubmitForm')
            Check (-not [WorkbenchNative]::IsWindowVisible($form) -and -not [WorkbenchNative]::AnyVisible($process.Id)) 'The form stays hidden in the test run'
            foreach($entry in @(@(1201,'Operation',46),@(1202,'Request (JSON: sources and parameters)',42),@(1203,'Parameter hints',42),@(1204,'Submit',43))) {
                $control=[WorkbenchNative]::GetDlgItem($form,$entry[0])
                $accName=[WorkbenchMsaa]::Name($control); $accRole=[WorkbenchMsaa]::Role($control)
                Check ($accName -eq $entry[1] -and $accRole -eq $entry[2]) "Accessible name and role of form control $($entry[0]): '$($entry[1])', role $($entry[2]) (got '$accName', role $accRole)"
            }
            # Characters posted as the keyboard and an IME deliver them (WM_CHAR UTF-16 units including a surrogate pair,
            # WM_IME_CHAR) replace the selected template; the edit and UI Automation read the same text back.
            $request=[WorkbenchNative]::GetDlgItem($form,1202)
            [void][WorkbenchNative]::Send($request,$process.Id,0xB1,0,-1)
            $typed='{"note":"a'+[char]0x00E7+[char]0x00E3+'o '+[char]0x65E5+[char]0x672C+' '+[char]::ConvertFromUtf32(0x1F600)+'"}'
            foreach($unit in $typed.ToCharArray()){ [void][WorkbenchNative]::PostMessageW($request,0x102,[IntPtr][int]$unit,[IntPtr]1) }
            [void][WorkbenchNative]::PostMessageW($request,0x286,[IntPtr]0x8A9E,[IntPtr]1)
            $expectedText=$typed+[char]0x8A9E
            Wait-For { [WorkbenchNative]::Text($request,$process.Id) -ceq $expectedText } 'Posted Unicode characters reach the request edit'
            $read=[WorkbenchMsaa]::Value($request)
            Check ($read -ceq $expectedText) "The accessible value reads the Unicode text back exactly ($read)"
            Check ([WorkbenchNative]::PostMessage($form,0x10,[IntPtr]::Zero,[IntPtr]::Zero)) 'Close the form'
            Wait-For { -not [WorkbenchNative]::IsWindow($form) } 'Form closed'
        } elseif($name -eq 'docked-preview') {
            # The docked 3D pane with a real runtime (phase18 1.3): the preview child embeds its window, follows resizes
            # and the splitter (a tiny pane keeps a 64 px render, clipped), takes and hands back the focus by Tab,
            # refreshes, closes cleanly, survives a killed child and closes with the workbench. Hidden windows only.
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Loaded' } 'Loaded for the docked preview' 30
            $pane=[WorkbenchNative]::GetDlgItem($window,1036); $splitter=[WorkbenchNative]::GetDlgItem($window,1035); $ops=[WorkbenchNative]::GetDlgItem($window,1012)
            $foreground=[WorkbenchNative]::GetForegroundWindow()
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1004,0)
            Wait-For { [WorkbenchNative]::Text($pane,$process.Id) -match '^3D preview: running' -or [WorkbenchNative]::Text($status,$process.Id) -match 'Error' } 'Docked preview running' 60
            $paneText=[WorkbenchNative]::Text($pane,$process.Id)
            Check ($paneText -match '^3D preview: running \(PID (\d+)\)$') "Docked preview running ($paneText | $([WorkbenchNative]::Text($status,$process.Id)))"
            $childPid=[int]$Matches[1]; $child=[Diagnostics.Process]::GetProcessById($childPid); $null=$child.Handle
            $launched=Get-CimInstance Win32_Process -Filter "ProcessId=$childPid"
            Check ($launched.ParentProcessId -eq $process.Id -and $launched.CommandLine -match ('--embed-parent ' + $pane.ToInt64() + '(\s|$)')) 'The preview child was started by this workbench with this pane''s handle'
            $views=@([WorkbenchNative]::Children($pane)); $view=$views[0]; $engine=@([WorkbenchNative]::Children($view))[0]
            Check ($views.Count -eq 2 -and [WorkbenchNative]::GetParent($view) -eq $pane -and [WorkbenchNative]::ClassOf($view) -eq 'UzAsset3DPreviewHost' -and [WorkbenchNative]::OwnerOf($view) -eq $childPid) 'The pane hosts the child process''s preview window'
            Check ([WorkbenchNative]::GetParent($engine) -eq $view -and [WorkbenchNative]::ClassOf($engine) -eq 'UzEngineWindow' -and [WorkbenchNative]::OwnerOf($engine) -eq $childPid) 'The runtime''s own window sits in the preview window, in the child process'
            Check ([WorkbenchNative]::PerMonitorV2($pane) -and [WorkbenchNative]::PerMonitorV2($view) -and [WorkbenchNative]::PerMonitorV2($engine)) 'Pane, preview window and runtime window are all per-monitor-v2 DPI aware'
            Check (-not [WorkbenchNative]::AnyVisible($process.Id) -and -not [WorkbenchNative]::AnyVisible($childPid) -and [WorkbenchNative]::GetForegroundWindow() -eq $foreground) 'Nothing became visible or took the foreground'
            Check ([WorkbenchNative]::Width($view) -eq [WorkbenchNative]::Width($pane) -and [WorkbenchNative]::Height($view) -eq [WorkbenchNative]::Height($pane)) 'The preview window fills the pane'
            Check ([WorkbenchMsaa]::Name($view) -eq '3D viewport (UzEngine runtime)' -and [WorkbenchMsaa]::Name($pane) -match '^3D preview: running') 'Accessible names of the docked viewport and its pane'
            Check ([WorkbenchNative]::Text($status,$process.Id) -match '3D preview running \(PID \d+\)') 'The status reports the running preview'
            # Resize: the window grows; the preview window, the runtime window and the render size follow.
            Check ([WorkbenchNative]::SetWindowPos($window,[IntPtr]::Zero,0,0,1300,900,0x16)) 'Resize the workbench with the docked preview'
            Wait-For { [WorkbenchNative]::Width($view) -eq [WorkbenchNative]::Width($pane) -and [WorkbenchNative]::Height($view) -eq [WorkbenchNative]::Height($pane) -and [WorkbenchNative]::Width($engine) -eq [Math]::Max([WorkbenchNative]::Width($pane),64) -and [WorkbenchNative]::Height($engine) -eq [WorkbenchNative]::Height($pane) } 'The preview follows the resize'
            $w=[WorkbenchNative]::Width($pane); $h=[WorkbenchNative]::Height($pane)
            Wait-For { (Test-Path -LiteralPath $script:previewLog) -and (Get-Content -LiteralPath $script:previewLog -Raw) -match "Viewport resized to ${w}x${h}" } "The runtime resized its viewport to ${w}x${h} (uz_resize_viewport)"
            # Tiny pane: End moves the splitter to its right limit; the render keeps 64 px, clipped by the pane.
            [void][WorkbenchNative]::PostMessage($splitter,0x100,[IntPtr]0x23,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::Width($pane) -lt 64 -and [WorkbenchNative]::Width($view) -eq [WorkbenchNative]::Width($pane) -and [WorkbenchNative]::Width($engine) -eq 64 } 'Tiny pane: the preview window follows, the render stays 64 px wide'
            $tiny=[WorkbenchNative]::Width($pane)
            Wait-For { (Get-Content -LiteralPath $script:previewLog -Raw) -match "viewport 64x$h for pane client ${tiny}x$h" } 'The tiny pane is logged with the clamped render size'
            Check ([WorkbenchNative]::Responsive($view) -and -not $child.HasExited) 'The child keeps running and answering in a tiny pane'
            [void][WorkbenchNative]::PostMessage($splitter,0x100,[IntPtr]0x24,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::Width($pane) -gt 400 -and [WorkbenchNative]::Width($view) -eq [WorkbenchNative]::Width($pane) -and [WorkbenchNative]::Width($engine) -eq [WorkbenchNative]::Width($pane) } 'Home gives the pane its width back'
            $records.Add(@{Case='docked-preview';ResizedPane="${w}x${h}";TinyPane="${tiny}x${h}";ChildPID=$childPid})
            # Focus: from the splitter, Tab enters the pane and goes on into the child's window; Tab there hands it back.
            [void][WorkbenchNative]::PostMessage($window,0x8046,[IntPtr]1035,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::FocusOf($window) -eq $splitter } 'Test hook focuses the splitter'
            [void][WorkbenchNative]::PostMessage($splitter,0x100,[IntPtr]0x09,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::FocusOf($window) -eq $view -and [WorkbenchNative]::FocusOf($view) -eq $view } 'Tab enters the docked viewport (a window of the child process; both threads see the same focus)'
            [void][WorkbenchNative]::PostMessage($view,0x100,[IntPtr]0x09,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::FocusOf($window) -eq $ops } 'Tab in the docked viewport hands the focus back to the next workbench control'
            Check ([WorkbenchNative]::GetForegroundWindow() -eq $foreground) 'The focus changes left the foreground window alone'
            # Refresh (Ctrl+P while open): the child closes cleanly and a new one embeds.
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1004,0)
            Check ($child.WaitForExit(15000) -and $child.ExitCode -eq 0) 'Refresh closes the running preview cleanly (exit 0)'
            Wait-For { $t=[WorkbenchNative]::Text($pane,$process.Id); $t -match '^3D preview: running \(PID \d+\)$' -and $t -notmatch "PID $childPid\)" } 'Refresh embeds a new preview' 60
            $child.Dispose()
            [void]([WorkbenchNative]::Text($pane,$process.Id) -match 'PID (\d+)'); $childPid=[int]$Matches[1]; $child=[Diagnostics.Process]::GetProcessById($childPid); $null=$child.Handle
            # Close (View > Close 3D Preview): exit 0 and the pane says so.
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1037,0)
            Check ($child.WaitForExit(15000) -and $child.ExitCode -eq 0) 'Close 3D Preview ends the child cleanly (exit 0)'
            Wait-For { [WorkbenchNative]::Text($pane,$process.Id) -eq '3D preview: closed' -and [WorkbenchNative]::Children($pane).Count -eq 0 } 'The pane is empty and says the preview closed'
            $child.Dispose()
            # Child death: a preview killed while it holds the focus is reported, the pane takes the focus back.
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1004,0)
            Wait-For { [WorkbenchNative]::Text($pane,$process.Id) -match '^3D preview: running \(PID \d+\)$' } 'Preview running before the kill' 60
            [void]([WorkbenchNative]::Text($pane,$process.Id) -match 'PID (\d+)'); $childPid=[int]$Matches[1]; $child=[Diagnostics.Process]::GetProcessById($childPid); $null=$child.Handle
            $view=@([WorkbenchNative]::Children($pane))[0]
            [void][WorkbenchNative]::PostMessage($window,0x8046,[IntPtr]1036,[IntPtr]::Zero)
            Wait-For { [WorkbenchNative]::FocusOf($window) -eq $view } 'The focus is in the docked viewport before the kill'
            $child.Kill(); [void]$child.WaitForExit(10000)
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Error: 3D preview exited with code' } 'The killed child is reported' 30
            Check ([WorkbenchNative]::Text($pane,$process.Id) -match '^3D preview: ended with exit code \d+$' -and [WorkbenchNative]::Children($pane).Count -eq 0) "The pane says the preview ended ($([WorkbenchNative]::Text($pane,$process.Id)))"
            Wait-For { [WorkbenchNative]::FocusOf($window) -eq $pane } 'The focus returns to the pane after the child died'
            Check ([WorkbenchNative]::Responsive($window) -and [WorkbenchNative]::GetForegroundWindow() -eq $foreground) 'The workbench keeps answering after the child died'
            $child.Dispose()
            # Parent close: a running docked preview closes cleanly with the workbench (its exit is checked after the case).
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1004,0)
            Wait-For { [WorkbenchNative]::Text($pane,$process.Id) -match '^3D preview: running \(PID \d+\)$' } 'Preview running before the workbench closes' 60
            [void]([WorkbenchNative]::Text($pane,$process.Id) -match 'PID (\d+)')
            $script:dockedChild=[Diagnostics.Process]::GetProcessById([int]$Matches[1]); $null=$script:dockedChild.Handle
        } elseif($name -eq 'docked-parent-killed') {
            # Parent death: killing the workbench ends its docked preview through the kill-on-close job.
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match 'Loaded' } 'Loaded for the parent kill' 30
            $pane=[WorkbenchNative]::GetDlgItem($window,1036)
            [void][WorkbenchNative]::Send($window,$process.Id,0x111,1004,0)
            Wait-For { [WorkbenchNative]::Text($pane,$process.Id) -match '^3D preview: running \(PID \d+\)$' } 'Preview running before the workbench is killed' 60
            [void]([WorkbenchNative]::Text($pane,$process.Id) -match 'PID (\d+)')
            $child=[Diagnostics.Process]::GetProcessById([int]$Matches[1]); $null=$child.Handle
            $process.Kill(); $script:killedWorkbench=$true
            Check ($child.WaitForExit(10000)) 'Killing the workbench ends its docked preview (kill-on-close job)'
            $child.Dispose()
        } elseif($name -eq 'error') {
            Wait-For { [WorkbenchNative]::Text($status,$process.Id) -match '(?i)error|failed|cannot|not found|missing' } 'Error status' 30
            Check ([WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -eq 0) 'Error state has no stale faces'
            Capture $window $process.Id 'error-window'
        } else {
            Check ([WorkbenchNative]::Send($list,$process.Id,0x18B,0,0) -eq 0) 'Empty state has no faces'
            Capture $window $process.Id 'empty-window'
        }
        if($script:killedWorkbench) {
            # The case ended the workbench itself (parent death); it must be gone.
            Check ($process.WaitForExit(15000)) "Killed workbench gone $name"
            $records.Add(@{Case=$name;PID=$process.Id;ExitCode=$process.ExitCode;NaturalExit=$false;ElapsedSeconds=$elapsed.Elapsed.TotalSeconds})
        } else {
            if(-not $process.HasExited){[WorkbenchNative]::Own($window,$process.Id); Check ([WorkbenchNative]::PostMessage($window,0x10,[IntPtr]::Zero,[IntPtr]::Zero)) "Close $name"}
            Check ($process.WaitForExit(15000)) "Natural close $name"
            Check ($process.ExitCode -eq 0) "Exit zero $name"
            $records.Add(@{Case=$name;PID=$process.Id;ExitCode=$process.ExitCode;NaturalExit=$true;ElapsedSeconds=$elapsed.Elapsed.TotalSeconds})
        }
    } finally {
        if($started -and -not $process.HasExited){$process.Kill($true);[void]$process.WaitForExit(5000)}
        if($started -and $process.HasExited){
            $stdout.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $work "$name.stdout.log")
            $stderr.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $work "$name.stderr.log")
        }
        $process.Dispose()
    }
}
try {
    $backend=Inspect-Backend
    Check ($backend.summary.triangles -eq 4 -and @($backend.uv.faces | Where-Object {$_.issues.Count -gt 0}).Count -eq 4) 'Expected four-face diagnostic tetrahedron fixture'
    Run-Case 'loaded' $unicode
    # Orphaned preview folders (phase17 1.2): in a private TEMP, a folder of a dead pid is reclaimed at start; a folder
    # of a live pid that predates it, a near-miss name and a file with the exact name are kept.
    $tempRoot=Join-Path $work 'temp'
    $dead=[Diagnostics.Process]::Start([Diagnostics.ProcessStartInfo]@{FileName='cmd.exe';Arguments='/c exit';UseShellExecute=$false;CreateNoWindow=$true})
    $dead.WaitForExit(); $deadPid=$dead.Id; $dead.Dispose()
    $orphan=Join-Path $tempRoot "UzAsset3D-preview-$deadPid-123-0"
    $livePreview=Join-Path $tempRoot "UzAsset3D-preview-$PID-456-0"
    $nearMiss=Join-Path $tempRoot "UzAsset3D-preview-$deadPid-123"
    # Names the producer can never write (attempt 100, 64-bit wraps, zero-prefixed components) are not ours: kept.
    $nonCanonical=@(foreach($leaf in @("UzAsset3D-preview-$deadPid-123-100","UzAsset3D-preview-18446744073709551617-123-0",
        "UzAsset3D-preview-$deadPid-184467440737095516170-0","UzAsset3D-preview-0$deadPid-123-0","UzAsset3D-preview-$deadPid-0123-0",
        "UzAsset3D-preview-$deadPid-123-00")){Join-Path $tempRoot $leaf})
    foreach($folder in @($orphan,$livePreview,$nearMiss)+$nonCanonical){[IO.Directory]::CreateDirectory((Join-Path $folder 'cooked'))|Out-Null; [IO.File]::WriteAllText((Join-Path $folder 'cooked/scene.uzscene'),'{}')}
    [IO.File]::WriteAllText((Join-Path $tempRoot "UzAsset3D-preview-$deadPid-789-0"),'file')
    Run-Case 'empty' '' @{TEMP=$tempRoot;TMP=$tempRoot}
    Check (-not (Test-Path -LiteralPath $orphan)) 'Orphaned preview folder of a dead process reclaimed at start'
    Check ((Test-Path -LiteralPath $livePreview) -and (Test-Path -LiteralPath $nearMiss)) 'Live-owner and near-miss folders kept'
    foreach($folder in $nonCanonical){Check (Test-Path -LiteralPath $folder) "Noncanonical preview name kept: $(Split-Path -Leaf $folder)"}
    Check (Test-Path -LiteralPath (Join-Path $tempRoot "UzAsset3D-preview-$deadPid-789-0") -PathType Leaf) 'A file with a preview name is never removed'
    Run-Case 'error' (Join-Path $work 'missing.glb')
    # DPI scaling (phase18 1.5): the same window at a forced 144 DPI and at 96 DPI.
    Run-Case 'dpi-144' $unicode @{UZASSET_TEST_DPI='144'}
    Run-Case 'dpi-96' $unicode @{UZASSET_TEST_DPI='96'}
    # Docked 3D pane without a runtime: names, focus order, splitter; and the refusals of the private embedding mode.
    Run-Case 'docked-layout' $unicode @{__RENDERER=''}
    Run-Case 'embed-refusals' $unicode @{__RENDERER=''}
    if($GpuCapture) {
        # Docked 3D pane with the runtime (one GPU child at a time); private TEMP so a killed child leaves nothing behind.
        $script:previewLog=Join-Path $work 'docked-runtime.log'
        $dockedTemp=Join-Path $work 'docked-temp'; [IO.Directory]::CreateDirectory($dockedTemp) | Out-Null
        $script:dockedChild=$null
        Run-Case 'docked-preview' $unicode @{UZASSET_PREVIEW_LOG=$script:previewLog;TEMP=$dockedTemp;TMP=$dockedTemp}
        Check ($script:dockedChild -and $script:dockedChild.WaitForExit(10000) -and $script:dockedChild.ExitCode -eq 0) 'Closing the workbench closes its docked preview cleanly (exit 0)'
        if($script:dockedChild){$script:dockedChild.Dispose()}
        Run-Case 'docked-parent-killed' $unicode @{TEMP=$dockedTemp;TMP=$dockedTemp}
        $leftover=@(Get-CimInstance Win32_Process -Filter "Name='UzAsset3D.exe'" | Where-Object { $_.CommandLine -match '--embed-parent' -and $_.CommandLine -like "*$dockedTemp*" })
        Check ($leftover.Count -eq 0) 'No docked preview process outlives its workbench'
    }
    # Capture 3D Preview (phase18 1.4): the failure path with a renderer that is not a runtime DLL (no GPU needed).
    $script:capturePng=Join-Path $work 'workbench-capture.png'
    $fakeRenderer=Join-Path $work 'not-a-runtime.dll'
    Copy-Item -LiteralPath $unicode -Destination $fakeRenderer
    Run-Case 'capture-failure' $unicode @{UZASSET_TEST_CAPTURE_OUTPUT=$script:capturePng;__RENDERER=$fakeRenderer}
    Check (-not (Test-Path -LiteralPath $script:capturePng)) 'Failed capture left no PNG'
    if($GpuCapture) {
        Run-Case 'capture' $unicode @{UZASSET_TEST_CAPTURE_OUTPUT=$script:capturePng;__RENDERER=$Renderer}
        $receipt=Get-Content -LiteralPath ($script:capturePng+'.json') -Raw | ConvertFrom-Json
        Check ($receipt.schema -eq 'uzasset-preview-capture-v1' -and @($receipt.selection.source_faces) -join ',' -eq "$($script:capturedFace)" -and $receipt.cook_manifest.camera.preset -eq 'front' -and $receipt.cook_manifest.camera.yaw_deg -eq 15 -and $receipt.cook_manifest.channel -eq 'material' -and $receipt.runtime_camera.runtime_cameras -eq 1) 'Receipt of the workbench capture records the linked face, the orbit camera and the material view'
        Check ($receipt.png_sha256 -eq (Get-FileHash -LiteralPath $script:capturePng -Algorithm SHA256).Hash.ToLowerInvariant()) 'Workbench capture PNG matches its receipt'
        $records.Add(@{Case='capture';PNG=$script:capturePng;SHA256=$receipt.png_sha256;SelectedFace=$script:capturedFace})
    }
    # Compare Capture With Reference (phase18 1.4): two harness-made PNGs (16 x 8, a 3 x 2 block differs by 40 in red).
    function Write-Png([string]$Path,[int]$W,[int]$H,[scriptblock]$Pixel) {
        $bitmap=[Drawing.Bitmap]::new($W,$H,[Drawing.Imaging.PixelFormat]::Format24bppRgb)
        try { for($y=0;$y -lt $H;$y++){for($x=0;$x -lt $W;$x++){$bitmap.SetPixel($x,$y,(& $Pixel $x $y))}}; $bitmap.Save($Path,[Drawing.Imaging.ImageFormat]::Png) } finally { $bitmap.Dispose() }
    }
    $compareA=Join-Path $work 'compare-a.png'; $compareB=Join-Path $work 'compare-b.png'; $script:comparePng=Join-Path $work 'compare-difference.png'
    Write-Png $compareA 16 8 { param($x,$y) [Drawing.Color]::FromArgb(10*$x,20*$y,100) }
    Write-Png $compareB 16 8 { param($x,$y) if($x -ge 4 -and $x -le 6 -and $y -ge 2 -and $y -le 3){[Drawing.Color]::FromArgb(10*$x+40,20*$y,100)}else{[Drawing.Color]::FromArgb(10*$x,20*$y,100)} }
    Run-Case 'compare' $unicode @{UZASSET_TEST_COMPARE="$compareA;$compareB;$($script:comparePng)"}
    # Textured GLB: one triangle with UVs, material 0 with an 8 x 8 base colour PNG and a 4 x 4 metallic-roughness PNG
    # embedded as buffer views; the untextured fixture (the tetrahedron) offers no channel.
    function New-PngBytes([int]$W,[int]$H,[scriptblock]$Pixel) {
        $bitmap=[Drawing.Bitmap]::new($W,$H,[Drawing.Imaging.PixelFormat]::Format24bppRgb)
        try { for($y=0;$y -lt $H;$y++){for($x=0;$x -lt $W;$x++){$bitmap.SetPixel($x,$y,(& $Pixel $x $y))}}; $stream=[IO.MemoryStream]::new(); $bitmap.Save($stream,[Drawing.Imaging.ImageFormat]::Png); return $stream.ToArray() } finally { $bitmap.Dispose() }
    }
    $pngBase=New-PngBytes 8 8 { param($x,$y) [Drawing.Color]::FromArgb(30*$x,30*$y,120) }
    $pngOrm=New-PngBytes 4 4 { param($x,$y) [Drawing.Color]::FromArgb(255,60*$x,60*$y) }
    $pad4={ param([int]$n) [int]([Math]::Ceiling($n/4.0)*4) }
    $geometry=[IO.MemoryStream]::new(); $gw=[IO.BinaryWriter]::new($geometry)
    foreach($value in [single[]]@(0,0,0, 1,0,0, 0,1,0, 0,1, 1,1, 0,0)){$gw.Write($value)}
    foreach($index in [uint16[]]@(0,1,2,0)){$gw.Write($index)}
    $geometryBytes=$geometry.ToArray(); $gw.Dispose(); $geometry.Dispose()
    $baseOffset=& $pad4 $geometryBytes.Length; $ormOffset=$baseOffset+(& $pad4 $pngBase.Length); $binLength=$ormOffset+(& $pad4 $pngOrm.Length)
    $bin=[byte[]]::new($binLength); [Array]::Copy($geometryBytes,0,$bin,0,$geometryBytes.Length); [Array]::Copy($pngBase,0,$bin,$baseOffset,$pngBase.Length); [Array]::Copy($pngOrm,0,$bin,$ormOffset,$pngOrm.Length)
    $texturedJson='{"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2,"material":0,"mode":4}]}],"materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0},"metallicRoughnessTexture":{"index":1}}}],"textures":[{"source":0},{"source":1}],"images":[{"bufferView":3,"mimeType":"image/png"},{"bufferView":4,"mimeType":"image/png"}],"buffers":[{"byteLength":'+$binLength+'}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":24},{"buffer":0,"byteOffset":60,"byteLength":6},{"buffer":0,"byteOffset":'+$baseOffset+',"byteLength":'+$pngBase.Length+'},{"buffer":0,"byteOffset":'+$ormOffset+',"byteLength":'+$pngOrm.Length+'}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"},{"bufferView":2,"componentType":5123,"count":3,"type":"SCALAR"}]}'
    $texturedJsonPadded=& $pad4 $texturedJson.Length
    $texturedJsonBytes=[Text.Encoding]::UTF8.GetBytes($texturedJson.PadRight($texturedJsonPadded))
    $glb=[IO.MemoryStream]::new(); $glbWriter=[IO.BinaryWriter]::new($glb)
    $glbWriter.Write([uint32]0x46546C67); $glbWriter.Write([uint32]2); $glbWriter.Write([uint32](12+8+$texturedJsonBytes.Length+8+$bin.Length))
    $glbWriter.Write([uint32]$texturedJsonBytes.Length); $glbWriter.Write([uint32]0x4E4F534A); $glbWriter.Write([byte[]]$texturedJsonBytes)
    $glbWriter.Write([uint32]$bin.Length); $glbWriter.Write([uint32]0x004E4942); $glbWriter.Write([byte[]]$bin)
    $textured=Join-Path $work 'textured.glb'
    [IO.File]::WriteAllBytes($textured,$glb.ToArray()); $glbWriter.Dispose(); $glb.Dispose()
    $texturedHash=(Get-FileHash -LiteralPath $textured).Hash
    Run-Case 'texture-channels' $textured
    Check ((Get-FileHash -LiteralPath $textured).Hash -eq $texturedHash) 'Textured GLB unchanged'
    # The same GLB with a double-sided material: one material notice for the status bar.
    $sidedJson=$texturedJson.Replace('"materials":[{','"materials":[{"doubleSided":true,')
    $sidedPadded=& $pad4 $sidedJson.Length
    $sidedBytes=[Text.Encoding]::UTF8.GetBytes($sidedJson.PadRight($sidedPadded))
    $sidedStream=[IO.MemoryStream]::new(); $sidedWriter=[IO.BinaryWriter]::new($sidedStream)
    $sidedWriter.Write([uint32]0x46546C67); $sidedWriter.Write([uint32]2); $sidedWriter.Write([uint32](12+8+$sidedBytes.Length+8+$bin.Length))
    $sidedWriter.Write([uint32]$sidedBytes.Length); $sidedWriter.Write([uint32]0x4E4F534A); $sidedWriter.Write([byte[]]$sidedBytes)
    $sidedWriter.Write([uint32]$bin.Length); $sidedWriter.Write([uint32]0x004E4942); $sidedWriter.Write([byte[]]$bin)
    $sided=Join-Path $work 'double-sided.glb'
    [IO.File]::WriteAllBytes($sided,$sidedStream.ToArray()); $sidedWriter.Dispose(); $sidedStream.Dispose()
    Run-Case 'material-notices' $sided
    Run-Case 'texture-none' $unicode
    if($GpuCapture) {
        $script:capturePng=Join-Path $work 'workbench-textured-capture.png'
        Run-Case 'capture-textured' $textured @{UZASSET_TEST_CAPTURE_OUTPUT=$script:capturePng;__RENDERER=$Renderer}
        $receipt=Get-Content -LiteralPath ($script:capturePng+'.json') -Raw | ConvertFrom-Json
        Check ($receipt.cook_manifest.channel -eq 'roughness' -and @($receipt.mesh_readiness.confirmed_textures) -join ',' -eq 'material-0000-roughness.png') "The capture shows the roughness channel, its texture confirmed uploaded ($(@($receipt.mesh_readiness.confirmed_textures) -join ','))"
        $records.Add(@{Case='capture-textured';PNG=$script:capturePng;SHA256=$receipt.png_sha256;Channel=$receipt.cook_manifest.channel})
        Check ((Get-FileHash -LiteralPath $textured).Hash -eq $texturedHash) 'Textured GLB unchanged by the capture'
    }
    # Job store prepared by the real job service (one writer, stopped before the workbench reads it read-only).
    $assets=Join-Path $work 'assets'; $store=Join-Path $work 'store'
    [IO.Directory]::CreateDirectory($assets) | Out-Null
    # One UV-mapped triangle (the job contract fixture), which uv.charts publishes as charted.glb.
    $bin=[IO.MemoryStream]::new(); $binWriter=[IO.BinaryWriter]::new($bin)
    foreach($value in [single[]]@(0,0,0, 1,0,0, 0,1,0, 0,1, 1,1, 0,0)){$binWriter.Write($value)}
    foreach($index in [uint16[]]@(0,1,2,0)){$binWriter.Write($index)}
    $binBytes=$bin.ToArray(); $binWriter.Dispose(); $bin.Dispose()
    $triangleJson='{"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],"meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2,"mode":4}]}],"buffers":[{"byteLength":68}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":24},{"buffer":0,"byteOffset":60,"byteLength":6}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"},{"bufferView":2,"componentType":5123,"count":3,"type":"SCALAR"}]}'
    $jsonBytes=[Text.Encoding]::UTF8.GetBytes($triangleJson.PadRight([int]([Math]::Ceiling($triangleJson.Length/4.0)*4)))
    $glb=[IO.MemoryStream]::new(); $glbWriter=[IO.BinaryWriter]::new($glb)
    $glbWriter.Write([uint32]0x46546C67); $glbWriter.Write([uint32]2); $glbWriter.Write([uint32](12+8+$jsonBytes.Length+8+$binBytes.Length))
    $glbWriter.Write([uint32]$jsonBytes.Length); $glbWriter.Write([uint32]0x4E4F534A); $glbWriter.Write([byte[]]$jsonBytes)
    $glbWriter.Write([uint32]$binBytes.Length); $glbWriter.Write([uint32]0x004E4942); $glbWriter.Write([byte[]]$binBytes)
    [IO.File]::WriteAllBytes((Join-Path $assets 'tiny.glb'),$glb.ToArray()); $glbWriter.Dispose(); $glb.Dispose()
    # The same triangle with its UVs squeezed to half (20.48 px/cm, under the 30 px/cm floor): a diagnostic face to repair.
    $bin=[IO.MemoryStream]::new(); $binWriter=[IO.BinaryWriter]::new($bin)
    foreach($value in [single[]]@(0,0,0, 1,0,0, 0,1,0, 0,1, 0.5,1, 0,0.5)){$binWriter.Write($value)}
    foreach($index in [uint16[]]@(0,1,2,0)){$binWriter.Write($index)}
    $squeezedBin=$bin.ToArray(); $binWriter.Dispose(); $bin.Dispose()
    $glb=[IO.MemoryStream]::new(); $glbWriter=[IO.BinaryWriter]::new($glb)
    $glbWriter.Write([uint32]0x46546C67); $glbWriter.Write([uint32]2); $glbWriter.Write([uint32](12+8+$jsonBytes.Length+8+$squeezedBin.Length))
    $glbWriter.Write([uint32]$jsonBytes.Length); $glbWriter.Write([uint32]0x4E4F534A); $glbWriter.Write([byte[]]$jsonBytes)
    $glbWriter.Write([uint32]$squeezedBin.Length); $glbWriter.Write([uint32]0x004E4942); $glbWriter.Write([byte[]]$squeezedBin)
    [IO.File]::WriteAllBytes((Join-Path $assets 'squeezed.glb'),$glb.ToArray()); $glbWriter.Dispose(); $glb.Dispose()
    # A well-formed GLB container without any mesh: accepted at submission, fails in the worker.
    $emptyJson=[Text.Encoding]::UTF8.GetBytes('{"asset":{"version":"2.0"}}  ')
    $glb=[IO.MemoryStream]::new(); $glbWriter=[IO.BinaryWriter]::new($glb)
    $glbWriter.Write([uint32]0x46546C67); $glbWriter.Write([uint32]2); $glbWriter.Write([uint32](20+$emptyJson.Length))
    $glbWriter.Write([uint32]$emptyJson.Length); $glbWriter.Write([uint32]0x4E4F534A); $glbWriter.Write([byte[]]$emptyJson)
    [IO.File]::WriteAllBytes((Join-Path $assets 'bad.glb'),$glb.ToArray()); $glbWriter.Dispose(); $glb.Dispose()
    $tinyHash=(Get-FileHash -LiteralPath (Join-Path $assets 'tiny.glb') -Algorithm SHA256).Hash.ToLowerInvariant()
    $badHash=(Get-FileHash -LiteralPath (Join-Path $assets 'bad.glb') -Algorithm SHA256).Hash.ToLowerInvariant()
    $listener=[Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,0); $listener.Start(); $port=$listener.LocalEndpoint.Port; $listener.Stop()
    $token=[guid]::NewGuid().ToString('N')+[guid]::NewGuid().ToString('N')
    $serviceInfo=[Diagnostics.ProcessStartInfo]::new($Exe)
    $serviceInfo.UseShellExecute=$false; $serviceInfo.CreateNoWindow=$true; $serviceInfo.RedirectStandardOutput=$true; $serviceInfo.RedirectStandardError=$true
    foreach($arg in @('serve','--root',$assets,'--store',$store,'--port',"$port")){$serviceInfo.ArgumentList.Add($arg)}
    $serviceInfo.Environment['UZASSET_TOKEN']=$token
    $service=[Diagnostics.Process]::Start($serviceInfo)
    try {
        $serviceOut=$service.StandardOutput.ReadToEndAsync(); $serviceErr=$service.StandardError.ReadToEndAsync()
        $headers=@{Authorization="Bearer $token"}; $base="http://127.0.0.1:$port"
        Wait-For { if($service.HasExited){throw "Job service exited: $($serviceErr.Result)"}; try { (Invoke-WebRequest -Uri "$base/health" -Headers $headers -UseBasicParsing -TimeoutSec 2).StatusCode -eq 200 } catch { $false } } 'Job service ready'
        $registryJson=Invoke-RestMethod -Uri "$base/v1/operations" -Headers $headers
        $registry=if($registryJson -is [array]){$registryJson}elseif($registryJson.PSObject.Properties.Name -contains 'operations'){$registryJson.operations}else{$registryJson}
        $prepared=@{}
        foreach($spec in @(@{Key='ok';Operation='uv.charts';Input='tiny.glb';Hash=$tinyHash},@{Key='failed';Operation='asset.inspect';Input='bad.glb';Hash=$badHash})) {
            $body=@{schema_version=1;operation=$spec.Operation;operation_version=1;input=$spec.Input;source_sha256=$spec.Hash;idempotency_key="wb-$($spec.Key)";timeout_ms=60000} | ConvertTo-Json -Compress
            $submitted=Invoke-RestMethod -Method Post -Uri "$base/v1/jobs" -Headers $headers -ContentType 'application/json' -Body $body
            $until=[DateTime]::UtcNow.AddSeconds(60)
            do {
                $state=Invoke-RestMethod -Uri "$base/v1/jobs/$($submitted.id)" -Headers $headers
                if($state.state -in @('succeeded','failed','cancelled')){break}
                Start-Sleep -Milliseconds 100
            } while([DateTime]::UtcNow -lt $until)
            $prepared[$spec.Key]=$state
        }
        $okJob=$prepared['ok']; $failedJob=$prepared['failed']
        Check ($okJob.state -eq 'succeeded' -and @($okJob.outputs | Where-Object {$_.name -eq 'charted.glb'}).Count -eq 1) "Prepared succeeded uv.charts job with charted.glb: $($okJob | ConvertTo-Json -Depth 6 -Compress)"
        Check ($failedJob.state -eq 'failed') 'Prepared failed job'
    } finally {
        if(-not $service.HasExited){$service.Kill($true);[void]$service.WaitForExit(5000)}
        $service.Dispose()
    }
    $storeFiles=@(Get-ChildItem -LiteralPath $store -Recurse -File | Sort-Object FullName | ForEach-Object {"$($_.FullName)|$((Get-FileHash -LiteralPath $_.FullName).Hash)"})
    Run-Case 'jobs-select' $store
    Run-Case 'jobs-restore' ''
    $storeAfter=@(Get-ChildItem -LiteralPath $store -Recurse -File | Sort-Object FullName | ForEach-Object {"$($_.FullName)|$((Get-FileHash -LiteralPath $_.FullName).Hash)"})
    Check (-not (Compare-Object $storeFiles $storeAfter)) 'Workbench left the job store byte-identical'
    # Restore requires the exact saved output and hash: no substitute when either changed.
    $settingsPath=Join-Path $settingsRoot 'UzAsset3D/workbench-settings.json'
    $savedSettings=[IO.File]::ReadAllText($settingsPath)
    [IO.File]::WriteAllText($settingsPath,($savedSettings -replace '"sha256": "[0-9a-f]{64}"',('"sha256": "'+('0'*64)+'"')))
    Run-Case 'restore-hash-changed' ''
    [IO.File]::WriteAllText($settingsPath,$savedSettings.Replace('"output": "charted.glb"','"output": "removed.glb"'))
    Run-Case 'restore-output-missing' ''
    [IO.File]::WriteAllText($settingsPath,$savedSettings)
    # A job whose only mesh output is a .gltf with an external buffer: never opened as a verified result.
    $gltfId=[guid]::NewGuid().ToString('N')
    $gltfDir=Join-Path $store "jobs/$gltfId"
    [IO.Directory]::CreateDirectory((Join-Path $gltfDir 'outputs')) | Out-Null
    Copy-Item -LiteralPath (Join-Path $store "jobs/$($okJob.id)/report.json") -Destination (Join-Path $gltfDir 'report.json')
    [IO.File]::WriteAllBytes((Join-Path $gltfDir 'outputs/scene.bin'),$binBytes)
    [IO.File]::WriteAllText((Join-Path $gltfDir 'outputs/scene.gltf'),$triangleJson.Replace('"buffers":[{"byteLength":68}]','"buffers":[{"byteLength":68,"uri":"scene.bin"}]'))
    $gltfOutputs=@(foreach($file in @('scene.bin','scene.gltf')){$path=Join-Path $gltfDir "outputs/$file"; '{"name":"'+$file+'","bytes":'+(Get-Item -LiteralPath $path).Length+',"sha256":"'+(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()+'"}'}) -join ','
    $receiptText=[IO.File]::ReadAllText((Join-Path $store "jobs/$($okJob.id)/receipt.json")).Replace($okJob.id,$gltfId)
    $receiptText=[regex]::Replace($receiptText,'"outputs": \[[\s\S]*?\]',('"outputs": ['+$gltfOutputs+']'))
    [IO.File]::WriteAllText((Join-Path $gltfDir 'receipt.json'),$receiptText)
    Run-Case 'gltf-result' $store
    # Store B: same job ids, different output bytes (B's charted.glb no longer matches; using B would fail).
    $storeB=Join-Path $work 'storeB'
    Copy-Item -LiteralPath $store -Destination $storeB -Recurse
    [IO.File]::AppendAllText((Join-Path $storeB "jobs/$($okJob.id)/outputs/charted.glb"),'B')
    Run-Case 'reload-two-stores' $store @{UZASSET_TEST_OPEN_STORE=$storeB}
    # A second openable result (identical bytes, new id) for the superseded-completion barrier test.
    $copyId=[guid]::NewGuid().ToString('N')
    Copy-Item -LiteralPath (Join-Path $store "jobs/$($okJob.id)") -Destination (Join-Path $store "jobs/$copyId") -Recurse
    [IO.File]::WriteAllText((Join-Path $store "jobs/$copyId/receipt.json"),[IO.File]::ReadAllText((Join-Path $store "jobs/$($okJob.id)/receipt.json")).Replace($okJob.id,$copyId))
    $barrier=Join-Path $work 'barrier'; [IO.Directory]::CreateDirectory($barrier) | Out-Null
    Run-Case 'late-completion' $store @{UZASSET_TEST_VERIFY_BARRIER=$barrier}
    # Byte budget: an output replaced by a file larger than the budget while the receipt declares 860 bytes, and
    # declared sizes whose sum overflows UINT64. Both refuse at the limit; nothing opens.
    $okReceipt=[IO.File]::ReadAllText((Join-Path $store "jobs/$($okJob.id)/receipt.json"))
    $bigId=[guid]::NewGuid().ToString('N'); $overflowId=[guid]::NewGuid().ToString('N')
    foreach($limitId in @($bigId,$overflowId)) {
        $dir=Join-Path $store "jobs/$limitId"
        [IO.Directory]::CreateDirectory((Join-Path $dir 'outputs')) | Out-Null
        Copy-Item -LiteralPath (Join-Path $store "jobs/$($okJob.id)/report.json") -Destination (Join-Path $dir 'report.json')
    }
    [IO.File]::WriteAllBytes((Join-Path $store "jobs/$bigId/outputs/charted.glb"),[byte[]]::new(4MB))
    [IO.File]::WriteAllText((Join-Path $store "jobs/$bigId/receipt.json"),$okReceipt.Replace($okJob.id,$bigId))
    [IO.File]::WriteAllBytes((Join-Path $store "jobs/$overflowId/outputs/a.glb"),[byte[]]@(1))
    [IO.File]::WriteAllBytes((Join-Path $store "jobs/$overflowId/outputs/b.glb"),[byte[]]@(2))
    $overflowOutputs='"outputs": [{"name":"a.glb","bytes":18446744073709551615,"sha256":"'+('0'*64)+'"},{"name":"b.glb","bytes":18446744073709551615,"sha256":"'+('0'*64)+'"}]'
    [IO.File]::WriteAllText((Join-Path $store "jobs/$overflowId/receipt.json"),[regex]::Replace($okReceipt.Replace($okJob.id,$overflowId),'"outputs": \[[\s\S]*?\]',$overflowOutputs))
    $reportBytes=(Get-Item -LiteralPath (Join-Path $store "jobs/$($okJob.id)/report.json")).Length
    Run-Case 'verify-limits' $store @{UZASSET_TEST_VERIFY_BUDGET_BYTES="$($reportBytes+65536)"}
    Run-Case 'slow-verify' $store @{UZASSET_TEST_VERIFY_DELAY_MS='60000'}
    $reportPath=Join-Path $store "jobs/$($okJob.id)/report.json"
    Run-Case 'report-replaced' $store
    [IO.File]::WriteAllText($settingsPath,$savedSettings) # The saved selection is the replaced-report job again.
    Run-Case 'jobs-tampered' ''
    # Submission from the workbench through its own writable JobService (phase18 1.3): same input as the prepared
    # HTTP job, so the normalized request and the published result must match that path.
    $submitStore=Join-Path $work 'submit-store'
    # Each submission case gets empty settings: no saved selection restores and keeps the window busy.
    function Fresh-Settings([string]$name){$folder=Join-Path $work "settings-$name"; [IO.Directory]::CreateDirectory($folder)|Out-Null; $folder}
    $submitSpec=Join-Path $work 'submit.json'
    [IO.File]::WriteAllText($submitSpec,(@{operation='uv.charts';sources=@{input=(Join-Path $assets 'tiny.glb')};parameters=@{}} | ConvertTo-Json -Compress))
    $tinyBefore=(Get-FileHash -LiteralPath (Join-Path $assets 'tiny.glb')).Hash
    Run-Case 'submit' '' @{LOCALAPPDATA=(Fresh-Settings 'submit');UZASSET_TEST_SERVICE_ROOT=$assets;UZASSET_TEST_SERVICE_STORE=$submitStore;UZASSET_TEST_SUBMIT=$submitSpec}
    $submitted=@(Get-ChildItem -LiteralPath (Join-Path $submitStore 'jobs') -Directory)
    Check ($submitted.Count -eq 1) 'One job submitted from the workbench'
    if($submitted.Count -eq 1) {
        $receipt=Get-Content -LiteralPath (Join-Path $submitted[0].FullName 'receipt.json') -Raw | ConvertFrom-Json
        $prepared=Get-Content -LiteralPath (Join-Path $store "jobs/$($okJob.id)/receipt.json") -Raw | ConvertFrom-Json
        Check ($receipt.state -eq 'succeeded') 'Workbench-submitted job succeeded'
        Check (($receipt.request.options | ConvertTo-Json -Compress -Depth 8) -eq ($prepared.request.options | ConvertTo-Json -Compress -Depth 8)) 'Normalized parameters match the HTTP job path'
        Check (@($receipt.outputs | Where-Object name -eq 'charted.glb')[0].sha256 -eq @($prepared.outputs | Where-Object name -eq 'charted.glb')[0].sha256) 'Published charted.glb matches the HTTP job path byte for byte'
    }
    Check ((Get-FileHash -LiteralPath (Join-Path $assets 'tiny.glb')).Hash -eq $tinyBefore) 'Submission left its source unchanged'
    $orphanWorkers=@(Get-CimInstance Win32_Process -Filter "Name='UzAsset3D.exe'" | Where-Object { $_.CommandLine -match 'run-operation' -and $_.CommandLine -like "*$submitStore*" })
    Check ($orphanWorkers.Count -eq 0) 'Closing the workbench left no owned job workers'
    # Accessible names and Unicode input in the submission form (opened hidden through the writable test service).
    Run-Case 'form-unicode' '' @{LOCALAPPDATA=(Fresh-Settings 'form-unicode');UZASSET_TEST_SERVICE_ROOT=$assets;UZASSET_TEST_SERVICE_STORE=(Join-Path $work 'form-store')}
    # Root-relative source from another cwd: the workbench runs inside a subfolder of the root holding a decoy tiny.glb;
    # the source must resolve against the service root, not the process cwd.
    $decoyDir=Join-Path $assets 'decoy-cwd'; [IO.Directory]::CreateDirectory($decoyDir) | Out-Null
    [IO.File]::WriteAllBytes((Join-Path $decoyDir 'tiny.glb'),[byte[]](1..64))
    $relativeSpec=Join-Path $work 'relative.json'; $relativeStore=Join-Path $work 'relative-store'
    [IO.File]::WriteAllText($relativeSpec,(@{operation='uv.charts';sources=@{input='tiny.glb'};parameters=@{}} | ConvertTo-Json -Compress))
    Run-Case 'submit-relative' '' @{__CWD=$decoyDir;LOCALAPPDATA=(Fresh-Settings 'submit-relative');UZASSET_TEST_SERVICE_ROOT=$assets;UZASSET_TEST_SERVICE_STORE=$relativeStore;UZASSET_TEST_SUBMIT=$relativeSpec}
    $relative=@(Get-ChildItem -LiteralPath (Join-Path $relativeStore 'jobs') -Directory)
    Check ($relative.Count -eq 1) 'Root-relative submission accepted from another cwd'
    if($relative.Count -eq 1) {
        $receipt=Get-Content -LiteralPath (Join-Path $relative[0].FullName 'receipt.json') -Raw | ConvertFrom-Json
        Check ($receipt.request.input -eq 'tiny.glb' -and $receipt.request.source_sha256 -eq $tinyHash) 'Relative source resolved against the service root (root tiny.glb hash, not the decoy)'
        Check (@($receipt.outputs | Where-Object name -eq 'charted.glb')[0].sha256 -eq @($okJob.outputs | Where-Object name -eq 'charted.glb')[0].sha256) 'Root-relative result matches the HTTP job path'
    }
    # A submitted job that fails is listed from the owned store with its failed state.
    $failedSpec=Join-Path $work 'failed.json'; $failedStore=Join-Path $work 'failed-store'
    [IO.File]::WriteAllText($failedSpec,(@{operation='asset.inspect';sources=@{input=(Join-Path $assets 'bad.glb')};parameters=@{}} | ConvertTo-Json -Compress))
    Run-Case 'submit-failed' '' @{LOCALAPPDATA=(Fresh-Settings 'submit-failed');UZASSET_TEST_SERVICE_ROOT=$assets;UZASSET_TEST_SERVICE_STORE=$failedStore;UZASSET_TEST_SUBMIT=$failedSpec}
    # Interactive UV edit (phase21 1.4): repair the selected under-floor face of a GLB inside the service root.
    $repairSource=Join-Path $assets 'squeezed.glb'
    $repairHash=(Get-FileHash -LiteralPath $repairSource).Hash
    $repairStore=Join-Path $work 'repair-store'
    Run-Case 'repair-face' $repairSource @{LOCALAPPDATA=(Fresh-Settings 'repair-face');UZASSET_TEST_SERVICE_ROOT=$assets;UZASSET_TEST_SERVICE_STORE=$repairStore}
    $repaired=@(Get-ChildItem -LiteralPath (Join-Path $repairStore 'jobs') -Directory)
    Check ($repaired.Count -eq 1) 'One uv.repair job from the selected face'
    if($repaired.Count -eq 1) {
        $receipt=Get-Content -LiteralPath (Join-Path $repaired[0].FullName 'receipt.json') -Raw | ConvertFrom-Json
        Check ($receipt.operation -eq 'uv.repair' -and $receipt.state -eq 'succeeded') "uv.repair from the workbench succeeded ($($receipt.state))"
        $edit=Get-ChildItem -LiteralPath (Join-Path $assets '.uzasset-edits') -Filter 'uv-changes-*.json' | Select-Object -First 1
        $changes=Get-Content -LiteralPath $edit.FullName -Raw | ConvertFrom-Json
        Check ($changes.schema -eq 'uzasset.uv-changes/1' -and @($changes.triangles).Count -eq 1 -and $changes.triangles[0] -eq $script:repairFace) "The change request names the selected face ($($changes.triangles -join ','))"
        $report=Get-Content -LiteralPath (Join-Path $repaired[0].FullName 'report.json') -Raw | ConvertFrom-Json
        Check ($report.diagnostics_pass) 'The repaired layout passes its UV gate'
    }
    Check ((Get-FileHash -LiteralPath $repairSource).Hash -eq $repairHash) 'The repaired source is unchanged'
    $cancelStore=Join-Path $work 'cancel-store'
    Run-Case 'submit-cancel' '' @{LOCALAPPDATA=(Fresh-Settings 'submit-cancel');UZASSET_TEST_SERVICE_ROOT=$assets;UZASSET_TEST_SERVICE_STORE=$cancelStore;UZASSET_TEST_SUBMIT=$submitSpec;UZASSET_TEST_FAULT='pause_before_publish'}
    $cancelled=@(Get-ChildItem -LiteralPath (Join-Path $cancelStore 'jobs') -Directory)
    Check ($cancelled.Count -eq 1) 'One cancelled submission in its store'
    if($cancelled.Count -eq 1) {
        $receipt=Get-Content -LiteralPath (Join-Path $cancelled[0].FullName 'receipt.json') -Raw | ConvertFrom-Json
        Check ($receipt.state -eq 'cancelled') "Cancelled from the workbench: receipt state $($receipt.state)"
        Check (-not (Test-Path -LiteralPath (Join-Path $cancelled[0].FullName 'outputs')) -and -not (Test-Path -LiteralPath (Join-Path $cancelled[0].FullName 'report.json'))) 'A cancelled submission publishes no outputs or report'
    }
    $invalidStore=Join-Path $work 'invalid-store'; $invalidSpec=Join-Path $work 'invalid.json'
    [IO.File]::WriteAllText($invalidSpec,(@{operation='uv.charts';sources=@{input=(Join-Path $assets 'tiny.glb')};parameters=@{resolution='not a number'}} | ConvertTo-Json -Compress))
    Run-Case 'submit-invalid' '' @{LOCALAPPDATA=(Fresh-Settings 'submit-invalid');UZASSET_TEST_SERVICE_ROOT=$assets;UZASSET_TEST_SERVICE_STORE=$invalidStore;UZASSET_TEST_SUBMIT=$invalidSpec}
    Check (@(Get-ChildItem -LiteralPath (Join-Path $invalidStore 'jobs') -Directory -ErrorAction SilentlyContinue).Count -eq 0) 'An invalid parameter publishes no job'
    # A store whose lock another running service holds is refused, and that service's store is untouched.
    $busyStore=Join-Path $work 'busy-store'
    $busyInfo=[Diagnostics.ProcessStartInfo]::new($Exe); $busyInfo.UseShellExecute=$false; $busyInfo.CreateNoWindow=$true
    $busyInfo.RedirectStandardOutput=$true; $busyInfo.RedirectStandardError=$true
    $listener=[Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback,0); $listener.Start(); $busyPort=$listener.LocalEndpoint.Port; $listener.Stop()
    foreach($arg in @('serve','--root',$assets,'--store',$busyStore,'--port',"$busyPort")){$busyInfo.ArgumentList.Add($arg)}
    $busyInfo.Environment['UZASSET_TOKEN']=$token
    $busy=[Diagnostics.Process]::Start($busyInfo)
    try {
        Wait-For { if($busy.HasExited){throw 'Busy service exited'}; Test-Path -LiteralPath (Join-Path $busyStore 'service.lock') } 'Competing service owns its store'
        Run-Case 'submit-busy' '' @{LOCALAPPDATA=(Fresh-Settings 'submit-busy');UZASSET_TEST_SERVICE_ROOT=$assets;UZASSET_TEST_SERVICE_STORE=$busyStore;UZASSET_TEST_SUBMIT=$submitSpec}
        Check (-not $busy.HasExited) 'The competing service keeps running'
    } finally {
        if(-not $busy.HasExited){$busy.Kill($true);[void]$busy.WaitForExit(5000)}
        $busy.Dispose()
    }
    Check ((Get-FileHash -LiteralPath $Source).Hash -eq $originalHash) 'Original source unchanged'
    $report=@{Checks=$checks;Records=$records;ElapsedSeconds=$clock.Elapsed.TotalSeconds;Evidence=$work}
    $report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $work 'report.json')
    [pscustomobject]@{Checks=$checks.Count;ElapsedSeconds=$clock.Elapsed.TotalSeconds;Evidence=$work}
} finally {
    if(-not $KeepEvidence){
        $resolved=[IO.Path]::GetFullPath($work)
        if(-not $resolved.StartsWith($root+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase)){throw 'Cleanup path outside test root'}
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
