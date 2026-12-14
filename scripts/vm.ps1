# Boot a QNX 8.0 x86_64 mkqnximage image under QEMU on Windows for testing Thaw.
# The disk is opened with snapshot=on, so the image is never modified.
#
#   powershell -ExecutionPolicy Bypass -File scripts\vm.ps1 -Image C:\path\to\qemu-x86_64 -Name A -SshPort 2231
#   powershell -ExecutionPolicy Bypass -File scripts\vm.ps1 -Name A -Stop
#
# The serial log and the QEMU pid go to -RunDir (default: %TEMP%\thaw-vm).
# On a host that is short of memory or disk: -Mem 256M -TbSize 64 -MinFreeMB 100
param([string] $Image,
      [string] $Name = "A",
      [int]    $SshPort = 2231,
      [string] $Mem = "512M",
      [int]    $TbSize = 256,          # MB of translation cache
      [int]    $MinFreeMB = 1500,      # do not start with less free disk than this
      [string] $Qemu = "C:\Program Files\qemu\qemu-system-x86_64.exe",
      [string] $RunDir = "$env:TEMP\thaw-vm",
      [switch] $Stop)

New-Item -ItemType Directory -Force $RunDir | Out-Null
$pidFile = Join-Path $RunDir "vm$Name.pid"
$log     = Join-Path $RunDir "vm$Name.out"

if ($Stop) {
    if (Test-Path $pidFile) {
        $id = [int](Get-Content $pidFile)
        $p = Get-Process -Id $id -ErrorAction SilentlyContinue
        if ($p -and $p.ProcessName -like 'qemu*') { Stop-Process -Id $id -Force; "stopped VM $Name (pid $id)" }
        Remove-Item $pidFile -ErrorAction SilentlyContinue
    } else { "VM $Name is not running" }
    exit 0
}

if (-not $Image) { "-Image <folder with output\ifs.bin> is required"; exit 1 }
if (-not (Test-Path $Qemu)) { "QEMU not found: $Qemu"; exit 1 }
if (-not (Test-Path "$Image\output\ifs.bin")) { "No mkqnximage output in $Image\output"; exit 1 }
if (Get-NetTCPConnection -LocalPort $SshPort -State Listen -ErrorAction SilentlyContinue) {
    "Port $SshPort is already in use"; exit 1 }
$freeMB = [math]::Round((Get-PSDrive ($RunDir.Substring(0,1))).Free / 1MB)
if ($freeMB -lt $MinFreeMB) { "Only $freeMB MB free on the drive; not starting a VM"; exit 1 }

$img = ($Image -replace '\\','/') + '/output'
$logx = $log -replace '\\','/'
Remove-Item $log -ErrorAction SilentlyContinue
$a = @('-accel',"tcg,tb-size=$TbSize",'-cpu','max','-smp','2','-m',$Mem,
  '-kernel',"$img/ifs.bin",
  '-drive',"file=$img/disk-qemu.vmdk,if=ide,id=drv0,snapshot=on",
  '-netdev',"user,id=net0,hostfwd=tcp:127.0.0.1:$SshPort-:22",'-device','virtio-net-pci,netdev=net0',
  '-object','rng-builtin,id=rng0','-device','virtio-rng-pci,rng=rng0',
  '-display','none','-chardev',"file,id=ser0,path=$logx",'-serial','chardev:ser0','-monitor','none')
$p = Start-Process $Qemu -ArgumentList $a -WorkingDirectory $RunDir -WindowStyle Hidden -PassThru -ErrorAction Stop
$p.Id | Out-File -Encoding ascii $pidFile
for ($i = 0; $i -lt 60; $i++) {
    Start-Sleep 3
    $c = Get-Content $log -Raw -ErrorAction SilentlyContinue
    if ($c -and $c.Contains('Startup complete')) { "VM $Name booted after $(3*($i+1)) s (QEMU pid $($p.Id), ssh port $SshPort)"; exit 0 }
    if ($p.HasExited) { "QEMU exited with $($p.ExitCode)"; exit 1 }
}
"Timeout waiting for boot (QEMU pid $($p.Id) still running)"
exit 1
