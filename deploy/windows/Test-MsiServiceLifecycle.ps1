param(
    [Parameter(Mandatory)][string]$BuildDirectory,
    [string]$PreviousPackage
)

$ErrorActionPreference = 'Stop'
$serviceName = 'AmneziaVPN-service'
$displayName = 'AmneziaVPN Service'
$tunnelServiceName = 'AmneziaWGTunnel$AmneziaVPN'
$packages = @(Get-ChildItem -LiteralPath $BuildDirectory -Filter 'AWG-Connect_*_windows_x64.msi' -File)
if ($packages.Count -ne 1) {
    throw 'Expected one AWG Connect MSI.'
}
if (Get-Service -Name $serviceName,$tunnelServiceName -ErrorAction SilentlyContinue) {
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

function Get-ServiceImage {
    $service = Get-CimInstance Win32_Service -Filter "Name='$serviceName'"
    return $service.PathName.Trim('"')
}

function Test-TunnelProcessExit {
    $process = Start-Process -FilePath (Get-ServiceImage) -ArgumentList 'tunneldaemon invalid' -PassThru -WindowStyle Hidden
    try {
        if (!$process.WaitForExit(10000) -or $process.ExitCode -ne 1) {
            throw 'A tunnel invocation must exit with its own error code instead of starting the main IPC server.'
        }
    } finally {
        if (!$process.HasExited) { $process.Kill() }
        $process.Dispose()
    }
}

function Start-LegacyTunnel {
    # A test-only interface with no peers or default routes.
    $key = [Convert]::ToBase64String([byte[]](1..32))
    $configuration = "[Interface]`nPrivateKey = $key`nAddress = 198.18.0.2/32`nTable = off`n"
    $command = '"{0}" tunneldaemon "{1}"' -f (Get-ServiceImage), $configuration
    $sc = Join-Path $env:SystemRoot 'System32/sc.exe'
    New-Service -Name $tunnelServiceName -DisplayName 'Amnezia VPN (tunnel)' -BinaryPathName $command -StartupType Manual -DependsOn 'Nsi','TcpIp' | Out-Null
    $sidOutput = & $sc sidtype $tunnelServiceName unrestricted
    if ($LASTEXITCODE -ne 0) {
        throw "Could not set the legacy test service SID type: $($sidOutput -join ' ')"
    }
    $startOutput = & $sc start $tunnelServiceName
    if ($LASTEXITCODE -ne 0) {
        throw "The legacy tunnel test service could not start: $($startOutput -join ' ')"
    }
    (Get-Service -Name $tunnelServiceName).WaitForStatus('Running', $waitTimeout)
    $tunnelPid = (Get-CimInstance Win32_Service -Filter "Name='$tunnelServiceName'").ProcessId
    $process = Get-Process -Id $tunnelPid
    $null = $process.Handle
    return $process
}

$process = $null
try {
    Invoke-Installer '/i' 'awg-service-previous-install.log'
    Wait-ForServicePipe
    $process = Start-LegacyTunnel
    'Legacy tunnel started under SCM, PID ' + $process.Id
    $fixture = Join-Path $package.DirectoryName 'cleanup-fixture.msi'
    try {
        Invoke-Installer '/i' 'awg-service-fixture-install.log' $fixture
        if (!$process.HasExited) {
            $row = Get-CimInstance Win32_Process -Filter "ProcessId=$($process.Id)"
            Write-Host "Legacy PID name=$($row.Name) image=$($row.ExecutablePath) parent=$($row.ParentProcessId) tunnel=$($row.CommandLine -match 'tunneldaemon')"
            Write-Host "Legacy PID .NET path=$((Get-Process -Id $process.Id).Path)"
            throw 'The MSI helper did not retire the legacy PID.'
        }
        if (Get-Service -Name 'AWGConnect-MsiUpgrade-*' -ErrorAction SilentlyContinue) {
            throw 'The fixture left a temporary upgrade service registered.'
        }
    } catch {
        Get-WinEvent -FilterHashtable @{LogName='Application';Id=165;StartTime=$started} -ErrorAction SilentlyContinue |
            Where-Object ProviderName -eq 'AWG MSI Fixture' | ForEach-Object { 'Fixture native: ' + $_.Properties[0].Value }
        Get-Content (Join-Path $package.DirectoryName 'awg-service-fixture-install.log') |
            Where-Object { $_ -match 'AWG service cleanup:|CustomAction RetireTunnelProcess|ServiceControl\(|Error 1722|RetireTunnelProcess.*Target=' } |
            Select-Object -Last 12
        throw
    }
    Invoke-Installer '/x' 'awg-service-fixture-uninstall.log' $fixture
    'MSI cleanup helper retired the legacy tunnel PID.'
} finally {
    if ($process) {
        if (!$process.HasExited) { $process.Kill() }
        $process.Dispose()
    }
    if (Get-Service -Name $tunnelServiceName -ErrorAction SilentlyContinue) {
        Remove-Service -Name $tunnelServiceName -ErrorAction SilentlyContinue
    }
    if (Get-Service -Name $serviceName -ErrorAction SilentlyContinue) {
        Invoke-Installer '/x' 'awg-service-uninstall.log'
    }
}
