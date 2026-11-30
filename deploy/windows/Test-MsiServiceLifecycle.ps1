param(
    [Parameter(Mandatory)][string]$BuildDirectory,
    [string]$PreviousPackage
)

$ErrorActionPreference = 'Stop'
$serviceName = 'AmneziaVPN-service'
$displayName = 'AmneziaVPN Service'
$packages = @(Get-ChildItem -LiteralPath $BuildDirectory -Filter 'AWG-Connect_*_windows_x64.msi' -File)
if ($packages.Count -ne 1) {
    throw 'Expected one AWG Connect MSI.'
}
if (Get-Service -Name $serviceName -ErrorAction SilentlyContinue) {
    throw 'The MSI service lifecycle test requires an isolated Windows machine without AWG Connect installed.'
}
$null = Get-WinEvent -ListLog System
$started = Get-Date
$waitTimeout = [TimeSpan]::FromSeconds(30)
$msiExec = Join-Path $env:SystemRoot 'System32/msiexec.exe'
$package = $packages[0]

function Invoke-Installer([string]$Action, [string]$LogName, [string]$Msi = $package.FullName) {
    $log = Join-Path $package.DirectoryName $LogName
    $arguments = "$Action `"$Msi`" /passive /norestart /L*v `"$log`""
    $installer = Start-Process -FilePath $msiExec -ArgumentList $arguments -Wait -PassThru -WindowStyle Hidden
    if ($installer.ExitCode -ne 0) {
        throw "Windows Installer returned $($installer.ExitCode). See $LogName."
    }
}

function Wait-ForServicePipe {
    (Get-Service -Name $serviceName).WaitForStatus('Running', $waitTimeout)
    $socket = [System.IO.Pipes.NamedPipeClientStream]::new('.', 'local:AmneziaVpnIpcInterface',
        [System.IO.Pipes.PipeDirection]::InOut)
    try {
        $socket.Connect([int]$waitTimeout.TotalMilliseconds)
    } finally {
        $socket.Dispose()
    }
}

function Wait-ForService {
    Wait-ForServicePipe
    $probe = Join-Path $package.DirectoryName 'portable-tests/test_windows_app_policy.exe'
    & $probe '--ipc-app-policy-probe'
    if ($LASTEXITCODE -ne 0) {
        throw "The installed service IPC app policy probe returned $LASTEXITCODE."
    }
}

$installedPackage = $null
try {
    if ($PreviousPackage) {
        $PreviousPackage = (Resolve-Path -LiteralPath $PreviousPackage).Path
        Invoke-Installer '/i' 'awg-service-previous-install.log' $PreviousPackage
        $installedPackage = $PreviousPackage
        Wait-ForServicePipe
        $previousProcessId = (Get-CimInstance Win32_Service -Filter "Name='$serviceName'").ProcessId
    }
    Invoke-Installer '/i' 'awg-service-install.log'
    $installedPackage = $package.FullName
    Wait-ForService
    if ($PreviousPackage) {
        $processId = (Get-CimInstance Win32_Service -Filter "Name='$serviceName'").ProcessId
        if (!$previousProcessId -or !$processId -or $previousProcessId -eq $processId) {
            throw 'Expected the upgrade to replace the running service.'
        }
    }
    $service = Get-Service -Name $serviceName
    Stop-Service -InputObject $service
    $service.WaitForStatus('Stopped', $waitTimeout)
    Start-Service -Name $serviceName
    Wait-ForService
} finally {
    if ($installedPackage) {
        Invoke-Installer '/x' 'awg-service-uninstall.log' $installedPackage
    } elseif (Get-Service -Name $serviceName -ErrorAction SilentlyContinue) {
        Invoke-Installer '/x' 'awg-service-uninstall.log'
    }
}
if (Get-Service -Name $serviceName -ErrorAction SilentlyContinue) {
    throw 'Uninstall left the AWG Connect service registered.'
}

$events = Get-WinEvent -FilterHashtable @{
    LogName = 'System'
    ProviderName = 'Service Control Manager'
    Id = @(7031, 7034)
    StartTime = $started
} -ErrorAction SilentlyContinue
if ($events | Where-Object { $_.Properties[0].Value -in $displayName, $serviceName }) {
    throw 'Windows reported an unexpected AWG Connect service termination.'
}
$diagnostics = Get-WinEvent -FilterHashtable @{
    LogName = 'Application'
    Id = 106
    StartTime = $started
} -ErrorAction SilentlyContinue
if (!($diagnostics | Where-Object { $_.ProviderName -eq 'AWG Connect' -and
        $_.Properties[0].Value -like '*Service: invalid app policy' })) {
    throw 'The app policy failure was not recorded in the Windows Application log.'
}
Write-Output 'AWG Connect service applied an app policy over IPC before and after restart, then uninstalled cleanly.'
