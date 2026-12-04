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

function Start-ManagedTestTunnel {
    # Use fixture keys and a benchmark-network route on the isolated runner.
    $configuration = @{
        type = 'activate'
        privateKey = [Convert]::ToBase64String([byte[]](1..32))
        serverPublicKey = [Convert]::ToBase64String([byte[]](33..64))
        deviceIpv4Address = '198.18.0.2/32'
        serverIpv4AddrIn = '192.0.2.1'
        serverIpv4Gateway = '198.18.0.1'
        serverPort = 51820
        hopType = 'MultiHopEntry'
        allowedIPAddressRanges = @(@{ address = '198.18.0.1'; range = 32; isIpv6 = $false })
    }
    $socket = [IO.Pipes.NamedPipeClientStream]::new('.', 'amneziavpn', [IO.Pipes.PipeDirection]::InOut,
        [IO.Pipes.PipeOptions]::Asynchronous)
    try {
        $socket.Connect([int]$waitTimeout.TotalMilliseconds)
        $commands = ($configuration | ConvertTo-Json -Compress -Depth 4) + "`n" + '{"type":"status"}' + "`n"
        $bytes = [Text.Encoding]::UTF8.GetBytes($commands)
        $socket.WriteAsync($bytes, 0, $bytes.Length).WaitAsync($waitTimeout).GetAwaiter().GetResult()
        $reader = [IO.StreamReader]::new($socket)
        try {
            $status = $reader.ReadLineAsync().WaitAsync($waitTimeout).GetAwaiter().GetResult() | ConvertFrom-Json
            if ($status.type -ne 'status' -or !$status.connected -or $status.serverIpv4Gateway -ne '198.18.0.1') {
                throw 'The installed service did not configure and read back the test peer.'
            }
        } finally {
            $reader.Dispose()
        }
    } finally {
        $socket.Dispose()
    }
    (Get-Service -Name $tunnelServiceName).WaitForStatus('Running', $waitTimeout)
    if (!(Get-NetRoute -InterfaceAlias 'AmneziaVPN' -DestinationPrefix '198.18.0.1/32' -ErrorAction SilentlyContinue)) {
        throw 'The installed service did not create the test tunnel route.'
    }
}

$installedPackage = $null
$legacyTunnel = $null
try {
    if ($PreviousPackage) {
        $PreviousPackage = (Resolve-Path -LiteralPath $PreviousPackage).Path
        Invoke-Installer '/i' 'awg-service-previous-install.log' $PreviousPackage
        $installedPackage = $PreviousPackage
        Wait-ForServicePipe
        $previousProcessId = (Get-CimInstance Win32_Service -Filter "Name='$serviceName'").ProcessId
        $legacyTunnel = Start-LegacyTunnel
    }
    Invoke-Installer '/i' 'awg-service-install.log'
    $installedPackage = $package.FullName
    if ($legacyTunnel -and !$legacyTunnel.HasExited) {
        throw 'A tunnel process from the previous MSI is still alive after the upgrade.'
    }
    if (Get-Service -Name 'AWGConnect-MsiUpgrade-*' -ErrorAction SilentlyContinue) {
        throw 'The MSI left a temporary upgrade service registered.'
    }
    Test-TunnelProcessExit
    Wait-ForService
    if ($PreviousPackage) {
        $processId = (Get-CimInstance Win32_Service -Filter "Name='$serviceName'").ProcessId
        if (!$previousProcessId -or !$processId -or $previousProcessId -eq $processId) {
            throw 'Expected the upgrade to replace the running service.'
        }
    }
    Start-ManagedTestTunnel
    $service = Get-Service -Name $serviceName
    Stop-Service -InputObject $service
    $service.WaitForStatus('Stopped', $waitTimeout)
    if (Get-Service -Name $tunnelServiceName -ErrorAction SilentlyContinue) {
        throw 'Stopping the main service left its managed tunnel registered.'
    }
    if (Get-NetRoute -InterfaceAlias 'AmneziaVPN' -DestinationPrefix '198.18.0.1/32' -ErrorAction SilentlyContinue) {
        throw 'Stopping the main service left its managed tunnel route.'
    }
    Start-Service -Name $serviceName
    Wait-ForService
} finally {
    if ($legacyTunnel) {
        if (!$legacyTunnel.HasExited) { $legacyTunnel.Kill() }
        $legacyTunnel.Dispose()
    }
    if (Get-Service -Name $tunnelServiceName -ErrorAction SilentlyContinue) {
        Stop-Service -Name $tunnelServiceName -ErrorAction SilentlyContinue
        Remove-Service -Name $tunnelServiceName -ErrorAction SilentlyContinue
    }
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
