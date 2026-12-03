<#
.SYNOPSIS
  Builds FactoryTimer firmware exactly like the Espressif-IDE launch configs:
    idf.py -B build-espNN -D SDKCONFIG=<project>/sdkconfig.espNN build
  It never creates a config and never flashes.

.DESCRIPTION
  Before building, it checks:
    - idf.py is available (run it from the ESP-IDF PowerShell);
    - the source is the patched version (PROJECT_VER and warning_output.cpp);
    - each sdkconfig.espNN exists, is for the classic ESP32, has its own device ID
      and zone SSID (ESP01-05 FT-ZONE1, ESP06-09 FT-ZONE2, ESP10-14 FT-ZONE3), and
      differs from sdkconfig.esp01 only in device ID and SSID.
  After each build, it reads the version and build ID from the .bin.
  Option values are never printed (the configs hold the Wi-Fi password).

.EXAMPLE
  .\build_fleet_6_24_13.ps1
  .\build_fleet_6_24_13.ps1 -Devices 5
  .\build_fleet_6_24_13.ps1 -CatalogOutput C:\ft\6.23.49\controller_v6_22_13\windows-controller\FactoryTimer.Controller\Assets\firmware_release_catalog.json
#>
param(
    [ValidateRange(1, 14)][int[]]$Devices = (1..14),
    [string]$ExpectedVersion = '6.24.13-rc1',
    [string]$CatalogOutput = ''
)

$ErrorActionPreference = 'Stop'
$Root = $PSScriptRoot

function Get-Zone([int]$n) {
    if ($n -le 5) { return 'FT-ZONE1' }
    if ($n -le 9) { return 'FT-ZONE2' }
    return 'FT-ZONE3'
}

function Read-Config([string]$path) {
    $map = @{}
    foreach ($line in [System.IO.File]::ReadAllLines($path)) {
        if ($line -match '^(CONFIG_[A-Z0-9_]+)=(.*)$') { $map[$Matches[1]] = $Matches[2] }
        elseif ($line -match '^# (CONFIG_[A-Z0-9_]+) is not set$') { $map[$Matches[1]] = 'n' }
    }
    return $map
}

function Get-DescriptorText([byte[]]$bytes, [int]$offset, [int]$length) {
    return [System.Text.Encoding]::ASCII.GetString($bytes, $offset, $length).Split([char]0)[0]
}

Push-Location $Root
try {
    # 1. Environment and source
    if (-not (Get-Command idf.py -ErrorAction SilentlyContinue)) {
        throw 'idf.py was not found. Open the ESP-IDF PowerShell and run this script there.'
    }
    $cmakeText = [System.IO.File]::ReadAllText((Join-Path $Root 'CMakeLists.txt'))
    $sourceVersion = ''
    if ($cmakeText -match 'set\(PROJECT_VER "([^"]+)"\)') { $sourceVersion = $Matches[1] }
    else { throw 'PROJECT_VER was not found in CMakeLists.txt.' }
    if ($sourceVersion -cne $ExpectedVersion) {
        throw "The source is $sourceVersion, not $ExpectedVersion. Apply the firmware patch first."
    }
    if (-not (Test-Path (Join-Path $Root 'components\factory_display\warning_output.cpp'))) {
        throw 'components\factory_display\warning_output.cpp is missing. Apply the firmware patch first.'
    }

    # 2. Configs, all checked before anything is built
    $referencePath = Join-Path $Root 'sdkconfig.esp01'
    if (-not (Test-Path $referencePath)) { throw 'sdkconfig.esp01 was not found; it is the reference for the settings check.' }
    $reference = Read-Config $referencePath
    $allowedDifferences = @('CONFIG_FACTORY_DEVICE_ID', 'CONFIG_FACTORY_WIFI_SSID')
    foreach ($n in $Devices) {
        $id = 'ESP{0:D2}' -f $n
        $path = Join-Path $Root ('sdkconfig.esp{0:D2}' -f $n)
        if (-not (Test-Path $path)) { throw "$path was not found. This script never creates a config." }
        $config = Read-Config $path
        if ($config['CONFIG_IDF_TARGET'] -cne '"esp32"') { throw "$id config is not for the classic ESP32." }
        if ($config['CONFIG_FACTORY_DEVICE_ID'] -cne ('"' + $id + '"')) { throw "$id config has a different device ID." }
        $zone = Get-Zone $n
        if ($config['CONFIG_FACTORY_WIFI_SSID'] -cne ('"' + $zone + '"')) { throw "$id config is not on $zone." }
        $names = @($reference.Keys) + @($config.Keys) | Sort-Object -Unique
        $different = @($names | Where-Object { ($allowedDifferences -notcontains $_) -and ($reference[$_] -cne $config[$_]) })
        if ($different.Count -ne 0) { throw "$id settings differ from ESP01 in: $($different -join ', ')" }
    }
    Write-Host "Configs OK for $($Devices.Count) timer(s): classic ESP32, own device ID and zone, all other settings equal to ESP01." -ForegroundColor Green

    # 3. Build, exactly like the IDE launch configs
    $projectPath = $Root -replace '\\', '/'
    $results = @()
    foreach ($n in $Devices) {
        $num = '{0:D2}' -f $n
        $build = Join-Path $Root "build-esp$num"
        Write-Host "=== ESP$num : sdkconfig.esp$num -> build-esp$num ===" -ForegroundColor Cyan
        & idf.py -B $build -D "SDKCONFIG=$projectPath/sdkconfig.esp$num" build
        if ($LASTEXITCODE -ne 0) { throw "ESP$num build failed (exit $LASTEXITCODE). Nothing was flashed." }

        $description = Get-Content -Raw (Join-Path $build 'project_description.json') | ConvertFrom-Json
        $binName = 'factory_countdown_timer.bin'
        if ($description.app_bin) { $binName = $description.app_bin }
        $bytes = [System.IO.File]::ReadAllBytes((Join-Path $build $binName))
        if ($bytes.Length -lt 0xD0 -or $bytes[0x20] -ne 0x32 -or $bytes[0x21] -ne 0x54 -or
            $bytes[0x22] -ne 0xCD -or $bytes[0x23] -ne 0xAB) {
            throw "ESP${num}: no app descriptor found in $binName."
        }
        $version = Get-DescriptorText $bytes 0x30 32
        if ($version -cne $ExpectedVersion) { throw "ESP$num was built as $version, expected $ExpectedVersion." }
        $results += [pscustomobject]@{
            Timer   = "ESP$num"
            Version = $version
            BuildId = (($bytes[0xB0..0xB3] | ForEach-Object { $_.ToString('x2') }) -join '')
            Built   = (Get-DescriptorText $bytes 0x80 16) + ' ' + (Get-DescriptorText $bytes 0x70 16)
            Folder  = "build-esp$num"
        }
    }

    $results | Format-Table -AutoSize | Out-String | Write-Host
    Write-Host "BUILD=PASS $($results.Count) timer(s). Nothing was flashed." -ForegroundColor Green

    # 4. Optional: firmware catalog from these exact build folders
    if ($CatalogOutput) {
        if ($results.Count -ne 14) { throw 'Generate the catalog only from a build of all 14 timers.' }
        $folders = @($results | ForEach-Object { Join-Path $Root $_.Folder })
        & python (Join-Path $Root 'tools\generate_firmware_release_catalog.py') --output $CatalogOutput --build-dir $folders
        if ($LASTEXITCODE -ne 0) { throw 'Catalog generation failed.' }
        Write-Host "Catalog written: $CatalogOutput" -ForegroundColor Green
    }
}
finally {
    Pop-Location
}
