# NeverD CLI installer (Windows PowerShell 5.1 or PowerShell 7).
# irm https://raw.githubusercontent.com/NeverSight/NeverD/HEAD/install.ps1 | iex
# File/scriptblock options: -Version TAG -Channel nightly|stable -InstallDir PATH -NoModifyPath
# Environment defaults: NEVERD_VERSION, NEVERD_CHANNEL, NEVERD_INSTALL_DIR, NEVERD_NO_MODIFY_PATH=1.
& {
    $forwardArguments = @()
    $switchArguments = @{}
    for ($index = 0; $index -lt $args.Count; $index++) {
        if ($args[$index] -ieq '-NoModifyPath:' -and $index + 1 -lt $args.Count -and
            ($args[$index + 1] -is [bool] -or $args[$index + 1] -is [switch])) {
            $switchArguments.NoModifyPath = [bool] $args[++$index]
        }
        else { $forwardArguments += $args[$index] }
    }
    & {
    [CmdletBinding()]
    param(
        [string] $Version = $env:NEVERD_VERSION,
        [string] $Channel = $env:NEVERD_CHANNEL,
        [string] $InstallDir = $env:NEVERD_INSTALL_DIR,
        [switch] $NoModifyPath = ($env:NEVERD_NO_MODIFY_PATH -eq '1')
    )
    $ErrorActionPreference = 'Stop'
    $ProgressPreference = 'SilentlyContinue'

    function Get-NeverDArchitecture {
        if ($env:OS -ne 'Windows_NT') {
            throw 'NeverD install.ps1 requires Windows. Use install.sh on macOS or Linux.'
        }
        if (-not [Environment]::Is64BitOperatingSystem) {
            throw 'NeverD requires a 64-bit Windows operating system.'
        }
        $architectures = @(Get-CimInstance -ClassName Win32_Processor |
            Select-Object -ExpandProperty Architecture -Unique)
        if ($architectures.Count -ne 1) {
            throw 'Could not determine a single native Windows processor architecture.'
        }
        switch ([int] $architectures[0]) {
            9 { return 'x64' }
            12 { return 'arm64' }
            default { throw "Unsupported Windows processor architecture: $($architectures[0]) (requires x64 or ARM64)." }
        }
    }

    function ConvertTo-NeverDTag([string] $Requested) {
        if ($Requested -cnotmatch '^v?[0-9]+\.[0-9]+\.[0-9]+(-nightly\.[0-9]{8})?$') {
            throw "Invalid version '$Requested': expected vMAJOR.MINOR.PATCH or vMAJOR.MINOR.PATCH-nightly.YYYYMMDD."
        }
        return 'v' + $Requested.TrimStart('v')
    }

    function Get-NeverDReleaseId([string] $Tag) {
        return $Tag.TrimStart('v')
    }

    function Get-NeverDCliAsset([string] $ReleaseId, [string] $Arch) {
        return "neverd-$ReleaseId-cli-windows-$Arch.zip"
    }

    function Get-NeverDManifestAsset($Manifest, [string] $Asset) {
        foreach ($item in @($Manifest.assets)) {
            if ($item.name -ceq $Asset -and $item.url -and $item.sha256) {
                return $item
            }
        }
        return $null
    }

    function Resolve-NeverDRelease([string] $Requested, [string] $Channel, [string] $Arch) {
        if (-not [string]::IsNullOrWhiteSpace($Requested)) {
            $tag = ConvertTo-NeverDTag $Requested
            $asset = Get-NeverDCliAsset (Get-NeverDReleaseId $tag) $Arch
            $base = if ($env:NEVERD_DOWNLOAD_BASE) { $env:NEVERD_DOWNLOAD_BASE.TrimEnd('/') } else { "https://github.com/$repo/releases/download" }
            $sums = Invoke-WebRequest -UseBasicParsing -Headers $headers -Uri "$base/$tag/SHA256SUMS"
            $sha = $null
            foreach ($line in @($sums.Content -split "`n")) {
                if ($line -cmatch '^([0-9a-fA-F]{64})\s+\*?(.+)$' -and $Matches[2].Trim() -ceq $asset) {
                    $sha = $Matches[1]
                    break
                }
            }
            if (-not $sha) { throw "SHA256SUMS for $tag has no entry for '$asset'." }
            return @{ Tag = $tag; Asset = $asset; Url = "$base/$tag/$asset"; Sha256 = $sha }
        }

        $manifestUrl = if ($env:NEVERD_UPDATE_MANIFEST_URL) {
            $env:NEVERD_UPDATE_MANIFEST_URL
        } else {
            "https://github.com/$repo/releases/download/update-channel-$Channel/update-manifest.json"
        }
        try {
            $manifest = Invoke-RestMethod -UseBasicParsing -Headers $headers -Uri $manifestUrl
            $releaseId = [string] $manifest.release_id
            if ([string]::IsNullOrWhiteSpace($releaseId) -and $manifest.tag) {
                $releaseId = Get-NeverDReleaseId ([string] $manifest.tag)
            }
            $asset = Get-NeverDCliAsset $releaseId $Arch
            $match = Get-NeverDManifestAsset $manifest $asset
            if ($match) {
                $tag = if ($manifest.tag) { [string] $manifest.tag } else { "v$releaseId" }
                return @{ Tag = $tag; Asset = $asset; Url = [string] $match.url; Sha256 = [string] $match.sha256 }
            }
        }
        catch {
            # Fall through to the GitHub Releases listing when the channel
            # manifest is missing or does not yet publish CLI assets.
        }

        $releasesUrl = if ($env:NEVERD_UPDATE_RELEASES_API_URL) {
            $env:NEVERD_UPDATE_RELEASES_API_URL
        } else {
            "https://api.github.com/repos/$repo/releases?per_page=50"
        }
        $releases = @(Invoke-RestMethod -UseBasicParsing -Headers $headers -Uri $releasesUrl)
        foreach ($release in $releases) {
            if ($release.draft) { continue }
            $tag = [string] $release.tag_name
            if ($tag -cnotmatch '^v[0-9]+\.[0-9]+\.[0-9]+(-nightly\.[0-9]{8})?$') { continue }
            $nightly = $tag -match '-nightly\.'
            if ($Channel -eq 'stable' -and $nightly) { continue }
            $asset = Get-NeverDCliAsset (Get-NeverDReleaseId $tag) $Arch
            $names = @($release.assets | ForEach-Object { $_.name })
            if ($names -ccontains $asset -and $names -ccontains 'SHA256SUMS') {
                $base = if ($env:NEVERD_DOWNLOAD_BASE) { $env:NEVERD_DOWNLOAD_BASE.TrimEnd('/') } else { "https://github.com/$repo/releases/download" }
                $sums = Invoke-WebRequest -UseBasicParsing -Headers $headers -Uri "$base/$tag/SHA256SUMS"
                $sha = $null
                foreach ($line in @($sums.Content -split "`n")) {
                    if ($line -cmatch '^([0-9a-fA-F]{64})\s+\*?(.+)$' -and $Matches[2].Trim() -ceq $asset) {
                        $sha = $Matches[1]
                        break
                    }
                }
                if (-not $sha) { throw "SHA256SUMS for $tag has no entry for '$asset'." }
                $url = ($release.assets | Where-Object { $_.name -ceq $asset } | Select-Object -First 1).browser_download_url
                return @{ Tag = $tag; Asset = $asset; Url = $url; Sha256 = $sha }
            }
        }
        throw "No $Channel NeverD release contains a Windows $Arch CLI archive. Set NEVERD_VERSION to a published tag."
    }

    function Get-NeverDPath([string] $Existing, [string] $BinDir) {
        $target = $BinDir.Replace('/', '\').TrimEnd('\')
        $entries = @()
        if (-not [string]::IsNullOrEmpty($Existing)) {
            $entries = @($Existing -split ';' | Where-Object {
                $expanded = [Environment]::ExpandEnvironmentVariables($_.Trim().Trim('"'))
                $candidate = $expanded.Replace('/', '\').TrimEnd('\')
                -not [string]::Equals($candidate, $target, [StringComparison]::OrdinalIgnoreCase)
            })
        }
        return (@($BinDir) + $entries) -join ';'
    }

    function Copy-NeverDUserData([string] $OldRoot, [string] $NewRoot) {
        if (-not (Test-Path -LiteralPath $OldRoot)) { return }
        Get-ChildItem -LiteralPath $OldRoot -Force | ForEach-Object {
            $dest = Join-Path $NewRoot $_.Name
            if (-not (Test-Path -LiteralPath $dest)) {
                Copy-Item -LiteralPath $_.FullName -Destination $dest -Recurse -Force
            }
        }
    }

    $repo = 'NeverSight/NeverD'
    $headers = @{ Accept = 'application/vnd.github+json'; 'User-Agent' = 'NeverD-installer' }
    $tempDir = $null
    $previousTls = [Net.ServicePointManager]::SecurityProtocol
    try {
        if ([string]::IsNullOrWhiteSpace($Channel)) { $Channel = 'nightly' }
        if ($Channel -cne 'nightly' -and $Channel -cne 'stable') {
            throw "Channel must be nightly or stable."
        }
        $arch = Get-NeverDArchitecture
        [Net.ServicePointManager]::SecurityProtocol = $previousTls -bor [Net.SecurityProtocolType]::Tls12
        $resolved = Resolve-NeverDRelease $Version $Channel $arch
        if ([string]::IsNullOrWhiteSpace($InstallDir)) {
            $profileDir = [Environment]::GetFolderPath('UserProfile')
            if ([string]::IsNullOrWhiteSpace($profileDir)) { throw 'Could not find the user profile directory.' }
            $InstallDir = Join-Path $profileDir '.neverd'
        }
        $InstallDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($InstallDir)
        Write-Host "Installing NeverD $($resolved.Tag) CLI for windows-$arch to $InstallDir"

        $tempDir = Join-Path ([IO.Path]::GetTempPath()) ('neverd-install-' + [guid]::NewGuid().ToString('N'))
        [void] [IO.Directory]::CreateDirectory($tempDir)
        $archivePath = Join-Path $tempDir $resolved.Asset
        try {
            Invoke-WebRequest -UseBasicParsing -Headers $headers -Uri $resolved.Url -OutFile $archivePath
        }
        catch { throw "Failed to download NeverD $($resolved.Tag) ($($resolved.Asset)): $($_.Exception.Message)" }

        $actual = (Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash
        if ($actual -ine $resolved.Sha256) { throw "Checksum verification failed for '$($resolved.Asset)'." }

        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $extractDir = Join-Path $tempDir 'extract'
        [IO.Compression.ZipFile]::ExtractToDirectory($archivePath, $extractDir)
        $payloadDir = $extractDir
        $executable = Join-Path $payloadDir 'bin/neverd.exe'
        if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
            $children = @(Get-ChildItem -LiteralPath $extractDir)
            if ($children.Count -eq 1 -and $children[0].PSIsContainer) {
                $payloadDir = $children[0].FullName
                $executable = Join-Path $payloadDir 'bin/neverd.exe'
            }
        }
        if (-not (Test-Path -LiteralPath $executable -PathType Leaf) -or
            (Get-Item -LiteralPath $executable).Length -eq 0) {
            throw 'Release archive is missing a nonempty bin/neverd.exe.'
        }

        $staging = "$InstallDir.install-new"
        $backup = "$InstallDir.install-old"
        if (Test-Path -LiteralPath $staging) { Remove-Item -LiteralPath $staging -Recurse -Force }
        if (Test-Path -LiteralPath $backup) { Remove-Item -LiteralPath $backup -Recurse -Force }
        [void] [IO.Directory]::CreateDirectory($staging)
        Get-ChildItem -LiteralPath $payloadDir -Force | ForEach-Object {
            Copy-Item -LiteralPath $_.FullName -Destination $staging -Recurse -Force
        }
        Copy-NeverDUserData $InstallDir $staging
        if (Test-Path -LiteralPath $InstallDir) {
            Rename-Item -LiteralPath $InstallDir -NewName (Split-Path $backup -Leaf)
        }
        try {
            Rename-Item -LiteralPath $staging -NewName (Split-Path $InstallDir -Leaf)
            if ((Split-Path $staging -Parent) -ne (Split-Path $InstallDir -Parent)) {
                Move-Item -LiteralPath $staging -Destination $InstallDir
            }
        }
        catch {
            if (Test-Path -LiteralPath $InstallDir) { Remove-Item -LiteralPath $InstallDir -Recurse -Force }
            if (Test-Path -LiteralPath $backup) {
                Rename-Item -LiteralPath $backup -NewName (Split-Path $InstallDir -Leaf)
            }
            throw
        }
        if (Test-Path -LiteralPath $backup) { Remove-Item -LiteralPath $backup -Recurse -Force }

        $binDir = Join-Path $InstallDir 'bin'
        if (-not $NoModifyPath) {
            $userEnvironment = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
            try {
                $userPath = $userEnvironment.GetValue('Path', '', [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
                $kind = [Microsoft.Win32.RegistryValueKind]::ExpandString
                if ($userEnvironment.GetValueNames() -contains 'Path') { $kind = $userEnvironment.GetValueKind('Path') }
                $updatedUserPath = Get-NeverDPath $userPath $binDir
                if ($updatedUserPath -cne $userPath) { $userEnvironment.SetValue('Path', $updatedUserPath, $kind) }
            }
            finally { $userEnvironment.Dispose() }
            if ($updatedUserPath -cne $userPath) {
                if (-not ('NeverDInstallerEnvironment' -as [type])) {
                    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class NeverDInstallerEnvironment {
    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr SendMessageTimeout(IntPtr window, uint message,
        UIntPtr parameter, string value, uint flags, uint timeout, out UIntPtr result);
    public static void Refresh() {
        UIntPtr result;
        SendMessageTimeout(new IntPtr(0xffff), 0x001a, UIntPtr.Zero,
            "Environment", 2, 1000, out result);
    }
}
'@
                }
                [NeverDInstallerEnvironment]::Refresh()
            }
            $env:PATH = Get-NeverDPath $env:PATH $binDir
        }
        Write-Host "Installed NeverD $($resolved.Tag) CLI. Run: neverd --version"
        if (Test-Path -LiteralPath (Join-Path $binDir 'neverd-harness-tui.exe') -PathType Leaf) {
            Write-Host 'Terminal workspace: neverd-harness-tui or ndh-tui'
        }
        $skillPath = Join-Path $binDir 'skills/neverd-cli/SKILL.md'
        if (Test-Path -LiteralPath $skillPath -PathType Leaf) {
            Write-Host "AI skill: $skillPath"
        }
        Write-Host "Update later with the same installer, or run: neverd update"
        if ($NoModifyPath) { Write-Host "PATH was not modified. Executable: $(Join-Path $binDir 'neverd.exe')" }
        else { Write-Host 'PATH is ready in this session. New applications will inherit the updated user PATH.' }
    }
    finally {
        [Net.ServicePointManager]::SecurityProtocol = $previousTls
        if ($tempDir -and (Test-Path -LiteralPath $tempDir)) {
            Remove-Item -LiteralPath $tempDir -Recurse -Force
        }
    }
    } @forwardArguments @switchArguments
} @args
