param(
    [Parameter(Mandatory=$true)]
    [ValidateSet('prepare','path-add','path-remove','uninstall')]
    [string]$Action,
    [Parameter(Mandatory=$true)]
    [string]$InstallDir,
    [Parameter(Mandatory=$true)]
    [ValidateSet('Machine','User')]
    [string]$Scope,
    [string]$NewManifest = ''
)

$ErrorActionPreference = 'Stop'
$UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\NeverD'
$ManifestName = 'neverd-installed-files.txt'

function Read-Manifest([string]$Path) {
    $items = New-Object 'System.Collections.Generic.List[string]'
    if ([IO.File]::Exists($Path)) {
        foreach ($line in [IO.File]::ReadAllLines($Path, [Text.Encoding]::UTF8)) {
            if ($line.Length -gt 0) { $items.Add($line) }
        }
    }
    return ,$items
}

function Write-Manifest([string]$Path, $Items) {
    [IO.File]::WriteAllLines($Path, [string[]]@($Items), (New-Object Text.UTF8Encoding($false)))
}

function Resolve-InstalledPath([string]$Root, [string]$Entry) {
    if ($Entry.Length -lt 3 -or ($Entry[1] -ne ':' -or ($Entry[0] -ne 'F' -and $Entry[0] -ne 'D'))) {
        throw "Invalid NeverD installation record: $Entry"
    }
    $relative = $Entry.Substring(2).Replace('/', '\')
    $path = [IO.Path]::GetFullPath([IO.Path]::Combine($Root, $relative))
    if (-not $path.StartsWith($Root + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw "Installation record is outside the NeverD directory: $Entry"
    }
    return $path
}

function Remove-InstalledEntries([string]$Root, $Entries, $Keep) {
    $directories = New-Object 'System.Collections.Generic.List[string]'
    foreach ($entry in $Entries) {
        if ($Keep.Contains($entry)) { continue }
        $path = Resolve-InstalledPath $Root $entry
        if ($entry[0] -eq 'D') {
            $directories.Add($path)
        } elseif ([IO.File]::Exists($path)) {
            [IO.File]::SetAttributes($path, [IO.FileAttributes]::Normal)
            [IO.File]::Delete($path)
        }
    }
    foreach ($directory in @($directories | Sort-Object -Property Length -Descending)) {
        if ([IO.Directory]::Exists($directory) -and
            @([IO.Directory]::EnumerateFileSystemEntries($directory)).Count -eq 0) {
            [IO.Directory]::Delete($directory, $false)
        }
    }
}

function Test-SamePath([string]$Left, [string]$Right) {
    $a = $Left.Trim().Trim('"').TrimEnd('\')
    $b = $Right.Trim().Trim('"').TrimEnd('\')
    return [string]::Equals($a, $b, [StringComparison]::OrdinalIgnoreCase)
}

function Update-Path([Microsoft.Win32.RegistryKey]$Base, [string]$Root, [bool]$Add) {
    $environmentKey = if ($Scope -eq 'Machine') {
        'SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
    } else { 'Environment' }
    $registered = $Base.OpenSubKey($UninstallKey, $true)
    if ($null -eq $registered) { throw 'NeverD installation is not registered.' }
    $environment = $null
    try {
        $environment = $Base.CreateSubKey($environmentKey)
        $current = [string]$environment.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        $kind = [Microsoft.Win32.RegistryValueKind]::ExpandString
        if ($environment.GetValueNames() -contains 'Path') {
            $kind = $environment.GetValueKind('Path')
        }
        $owned = [string]$registered.GetValue('PathEntry', '')
        $bin = [IO.Path]::Combine($Root, 'bin')
        $updated = $current

        if ($owned -and (-not $Add -or -not (Test-SamePath $owned $bin))) {
            $remaining = @($updated.Split(';') | Where-Object { -not (Test-SamePath $_ $owned) })
            $updated = $remaining -join ';'
            $owned = ''
        }
        if ($Add) {
            $present = $false
            foreach ($entry in $updated.Split(';')) {
                if (Test-SamePath $entry $bin) { $present = $true; break }
            }
            if (-not $present) {
                if ($updated.Length -eq 0 -or $updated.EndsWith(';')) {
                    $updated += $bin
                } else {
                    $updated += ';' + $bin
                }
                $owned = $bin
            }
        }
        if ($updated -cne $current) {
            if ($updated.Length -eq 0) {
                $environment.DeleteValue('Path', $false)
            } else {
                $environment.SetValue('Path', $updated, $kind)
            }
        }
        if ($owned) {
            $registered.SetValue('PathEntry', $owned, [Microsoft.Win32.RegistryValueKind]::String)
        } else {
            $registered.DeleteValue('PathEntry', $false)
        }
    } finally {
        if ($null -ne $environment) { $environment.Dispose() }
        $registered.Dispose()
    }
}

$base = $null
try {
    $root = [IO.Path]::GetFullPath($InstallDir).TrimEnd('\')
    $hive = if ($Scope -eq 'Machine') { [Microsoft.Win32.RegistryHive]::LocalMachine } else { [Microsoft.Win32.RegistryHive]::CurrentUser }
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey($hive, [Microsoft.Win32.RegistryView]::Registry64)
    $manifest = [IO.Path]::Combine($root, $ManifestName)
    $empty = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)

    switch ($Action) {
        'prepare' {
            $registered = $base.OpenSubKey($UninstallKey)
            $previous = ''
            if ($null -ne $registered) {
                $previous = [string]$registered.GetValue('InstallLocation', '')
                $registered.Dispose()
            }
            if ($previous -and -not (Test-SamePath $previous $root)) {
                throw "NeverD is already installed in $previous. Upgrade that installation or uninstall it first."
            }
            if (-not $previous -and [IO.Directory]::Exists($root)) {
                foreach ($existing in [IO.Directory]::EnumerateFileSystemEntries($root)) {
                    throw "$root already contains files that were not installed by the NeverD installer."
                }
            }

            $old = Read-Manifest $manifest
            $new = Read-Manifest $NewManifest
            $all = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
            foreach ($entry in $old) { [void]$all.Add($entry) }
            foreach ($entry in $new) { [void]$all.Add($entry) }
            foreach ($entry in $all) {
                $path = Resolve-InstalledPath $root $entry
                if ($entry[0] -eq 'F' -and [IO.File]::Exists($path)) {
                    try {
                        $stream = [IO.File]::Open($path, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
                        $stream.Dispose()
                    } catch {
                        throw "Cannot replace $path. Close NeverD, NeverD Harness and all NeverD command-line tools and try again."
                    }
                }
            }
            [void][IO.Directory]::CreateDirectory($root)
            # Record both versions so an interrupted upgrade can still be uninstalled.
            $union = New-Object 'System.Collections.Generic.List[string]'
            foreach ($entry in $all) { $union.Add($entry) }
            Write-Manifest $manifest $union
            $registration = $base.CreateSubKey($UninstallKey)
            try {
                $registration.SetValue('InstallLocation', $root, [Microsoft.Win32.RegistryValueKind]::String)
            } finally {
                $registration.Dispose()
            }

            $keep = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
            foreach ($entry in $new) { [void]$keep.Add($entry) }
            Remove-InstalledEntries $root $old $keep
        }
        'path-add' { Update-Path $base $root $true }
        'path-remove' { Update-Path $base $root $false }
        'uninstall' {
            $old = Read-Manifest $manifest
            foreach ($entry in $old) {
                $path = Resolve-InstalledPath $root $entry
                if ($entry[0] -eq 'F' -and [IO.File]::Exists($path)) {
                    try {
                        $stream = [IO.File]::Open($path, [IO.FileMode]::Open, [IO.FileAccess]::ReadWrite, [IO.FileShare]::None)
                        $stream.Dispose()
                    } catch {
                        throw "Cannot remove $path. Close NeverD, NeverD Harness and all NeverD command-line tools and try again."
                    }
                }
            }
            Remove-InstalledEntries $root $old $empty
        }
    }
    exit 0
} catch {
    [Console]::Out.WriteLine($_.Exception.Message)
    exit 1
} finally {
    if ($null -ne $base) { $base.Dispose() }
}
