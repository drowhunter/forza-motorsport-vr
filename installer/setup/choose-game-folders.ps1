# Part of the ForzaMotorsportVR setup (ForzaMotorsportVR-Setup.bat runs it).
#
# Finds the Steam and the Xbox / PC Game Pass copies of Forza Motorsport and
# lets the user tick which ones to install to, or pick another folder.
# Writes the chosen game folders to the -Out file, one per line; the file is
# empty when the user cancels.
#
#   choose-game-folders.ps1 -Out <file>            a window with checkboxes
#   choose-game-folders.ps1 -Out <file> -Console   the same in the console
#   choose-game-folders.ps1 -Detect                print what was found
#
# FMVR_NO_STEAM / FMVR_NO_GAMEPASS (any value) skip a search, and
# FMVR_TEST_FOLDERS (folders separated by ';') answers without asking: for testing.
param([string]$Out, [switch]$Detect, [switch]$Console)

$ErrorActionPreference = 'Stop'
$steamExe = 'forza_steamworks_release_final.exe'
$gamePassExe = 'forza_gaming.desktop.x64_release_final.exe'
$markerName = 'forzavr.installed'

function Find-Steam {
    $roots = @()
    foreach ($key in @(@('HKCU:\Software\Valve\Steam', 'SteamPath'),
                       @('HKLM:\SOFTWARE\WOW6432Node\Valve\Steam', 'InstallPath'))) {
        try {
            $value = (Get-ItemProperty -Path $key[0] -Name $key[1] -ErrorAction Stop).($key[1])
            if ($value) { $roots += ($value -replace '/', '\') }
        } catch {}
    }
    $libraries = @()
    foreach ($root in $roots) {
        $libraries += $root
        $vdf = Join-Path $root 'steamapps\libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            foreach ($line in Get-Content -LiteralPath $vdf) {
                if ($line -match '^\s*"path"\s*"(.+)"\s*$') {
                    $libraries += ($Matches[1] -replace '\\\\', '\')
                }
            }
        }
    }
    foreach ($library in ($libraries | Select-Object -Unique)) {
        $dir = Join-Path $library 'steamapps\common\Forza Motorsport'
        if (Test-Path -LiteralPath (Join-Path $dir $steamExe)) { return $dir }
    }
    return $null
}

# The Xbox app installs into <drive>:\<folder>\Forza Motorsport\Content, where
# <folder> is named in the drive's .GamingRoot file (XboxGames by default).
# The Content folder is the one to mod: the WindowsApps folder is read-only.
function Find-GamePass {
    $found = @()
    foreach ($drive in [System.IO.DriveInfo]::GetDrives()) {
        if (-not $drive.IsReady -or $drive.DriveType -ne 'Fixed') { continue }
        $root = $drive.RootDirectory.FullName
        $folders = @('XboxGames')
        $gamingRoot = Join-Path $root '.GamingRoot'
        if (Test-Path -LiteralPath $gamingRoot) {
            try {
                # "RGBX", a version, then the folder as NUL-terminated UTF-16.
                $bytes = [System.IO.File]::ReadAllBytes($gamingRoot)
                if ($bytes.Length -gt 8) {
                    $text = [System.Text.Encoding]::Unicode.GetString($bytes, 8, $bytes.Length - 8)
                    $name = $text.Split([char]0)[0]
                    if ($name) { $folders = @($name) + $folders }
                }
            } catch {}
        }
        foreach ($folder in ($folders | Select-Object -Unique)) {
            $base = if ([System.IO.Path]::IsPathRooted($folder)) { $folder } else { Join-Path $root $folder }
            $dir = Join-Path $base 'Forza Motorsport\Content'
            if (Test-Path -LiteralPath (Join-Path $dir $gamePassExe)) { $found += $dir }
        }
    }
    return $found | Select-Object -Unique
}

function Test-GameFolder([string]$dir) {
    return (Test-Path -LiteralPath (Join-Path $dir $steamExe)) -or
           (Test-Path -LiteralPath (Join-Path $dir $gamePassExe))
}

$copies = @()
if (-not $env:FMVR_NO_STEAM) {
    $steam = Find-Steam
    if ($steam) { $copies += [pscustomobject]@{ Kind = 'Steam'; Dir = $steam } }
}
if (-not $env:FMVR_NO_GAMEPASS) {
    foreach ($dir in Find-GamePass) {
        $copies += [pscustomobject]@{ Kind = 'Game Pass'; Dir = $dir }
    }
}

if ($Detect) {
    foreach ($c in $copies) { Write-Output ("{0}|{1}" -f $c.Kind, $c.Dir) }
    exit 0
}

function Get-Label($c) {
    $state = if (Test-Path -LiteralPath (Join-Path $c.Dir $markerName)) { '  (mod installed)' } else { '' }
    return ('{0}:  {1}{2}' -f $c.Kind, $c.Dir, $state)
}

function Read-ConsoleFolder {
    Write-Host ''
    Write-Host '  Drag the Forza Motorsport game folder (the one that contains'
    Write-Host "  $steamExe or $gamePassExe)"
    Write-Host '  onto this window and press Enter. Press Enter on its own to cancel.'
    while ($true) {
        $answer = Read-Host '  >'
        if (-not $answer) { return $null }
        $answer = $answer.Trim('"', ' ')
        if ((Test-Path -LiteralPath $answer -PathType Leaf)) { $answer = Split-Path -Parent $answer }
        if (Test-GameFolder $answer) { return $answer.TrimEnd('\') }
        Write-Host '  The game is not in that folder. Try again, or press Enter to cancel.'
    }
}

function Select-InConsole {
    if ($copies.Count -eq 0) {
        Write-Host '  Could not find Forza Motorsport automatically.'
        $dir = Read-ConsoleFolder
        if ($dir) { return ,@($dir) }
        return ,@()
    }
    $chosen = @($true) * $copies.Count
    while ($true) {
        Write-Host ''
        Write-Host '  Found Forza Motorsport here. Type a number to tick or untick it:'
        for ($i = 0; $i -lt $copies.Count; $i++) {
            $box = if ($chosen[$i]) { '[x]' } else { '[ ]' }
            Write-Host ('    {0}. {1} {2}' -f ($i + 1), $box, (Get-Label $copies[$i]))
        }
        Write-Host '    O. Another folder'
        Write-Host '    I. Continue with the ticked copies'
        Write-Host '    C. Cancel'
        $answer = (Read-Host '  >').Trim().ToUpperInvariant()
        if ($answer -eq 'C' -or $answer -eq '') { return ,@() }
        if ($answer -eq 'I') {
            $picked = @()
            for ($i = 0; $i -lt $copies.Count; $i++) { if ($chosen[$i]) { $picked += $copies[$i].Dir } }
            return ,$picked
        }
        if ($answer -eq 'O') {
            $dir = Read-ConsoleFolder
            if ($dir) { return ,@($dir) }
            return ,@()
        }
        $n = 0
        if ([int]::TryParse($answer, [ref]$n) -and $n -ge 1 -and $n -le $copies.Count) {
            $chosen[$n - 1] = -not $chosen[$n - 1]
        }
    }
}

function Select-InWindow {
    Add-Type -AssemblyName System.Windows.Forms
    Add-Type -AssemblyName System.Drawing
    [System.Windows.Forms.Application]::EnableVisualStyles()

    $form = New-Object System.Windows.Forms.Form
    $form.Text = 'ForzaMotorsportVR - Setup'
    $form.StartPosition = 'CenterScreen'
    $form.FormBorderStyle = 'FixedDialog'
    $form.MaximizeBox = $false
    $form.MinimizeBox = $false
    $form.TopMost = $true
    $form.ClientSize = New-Object System.Drawing.Size(620, 250)
    $form.Font = New-Object System.Drawing.Font('Segoe UI', 9)

    $label = New-Object System.Windows.Forms.Label
    $label.Location = New-Object System.Drawing.Point(12, 12)
    $label.Size = New-Object System.Drawing.Size(596, 36)
    if ($copies.Count -gt 0) {
        $label.Text = "Forza Motorsport was found here. Tick the copies to install to (or update / " +
                      "uninstall, for a copy that already has the mod)."
    } else {
        $label.Text = 'Forza Motorsport was not found automatically. Choose its game folder.'
    }
    $form.Controls.Add($label)

    $list = New-Object System.Windows.Forms.CheckedListBox
    $list.Location = New-Object System.Drawing.Point(12, 52)
    $list.Size = New-Object System.Drawing.Size(596, 120)
    $list.CheckOnClick = $true
    $list.HorizontalScrollbar = $true
    foreach ($c in $copies) { [void]$list.Items.Add((Get-Label $c), $true) }
    $form.Controls.Add($list)

    $script:result = @()

    $other = New-Object System.Windows.Forms.Button
    $other.Text = 'Choose another folder...'
    $other.Location = New-Object System.Drawing.Point(12, 205)
    $other.Size = New-Object System.Drawing.Size(180, 30)
    $other.Add_Click({
        $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
        $dialog.Description = "Choose the Forza Motorsport folder (the one with $steamExe or $gamePassExe)"
        $dialog.ShowNewFolderButton = $false
        if ($dialog.ShowDialog($form) -ne 'OK') { return }
        $dir = $dialog.SelectedPath.TrimEnd('\')
        if (-not (Test-GameFolder $dir)) {
            [void][System.Windows.Forms.MessageBox]::Show($form,
                "The game is not in that folder:`n$dir", 'ForzaMotorsportVR - Setup', 'OK', 'Warning')
            return
        }
        foreach ($c in $copies) { if ($c.Dir -ieq $dir) { return } }
        $copy = [pscustomobject]@{ Kind = 'Folder'; Dir = $dir }
        $script:copies += $copy
        [void]$list.Items.Add((Get-Label $copy), $true)
    })
    $form.Controls.Add($other)

    $ok = New-Object System.Windows.Forms.Button
    $ok.Text = 'Continue'
    $ok.Location = New-Object System.Drawing.Point(422, 205)
    $ok.Size = New-Object System.Drawing.Size(90, 30)
    $ok.Add_Click({
        $picked = @()
        for ($i = 0; $i -lt $list.Items.Count; $i++) {
            if ($list.GetItemChecked($i)) { $picked += $script:copies[$i].Dir }
        }
        if ($picked.Count -eq 0) {
            [void][System.Windows.Forms.MessageBox]::Show($form,
                'Tick at least one copy, or press Cancel.', 'ForzaMotorsportVR - Setup', 'OK', 'Information')
            return
        }
        $script:result = $picked
        $form.Close()
    })
    $form.Controls.Add($ok)
    $form.AcceptButton = $ok

    $cancel = New-Object System.Windows.Forms.Button
    $cancel.Text = 'Cancel'
    $cancel.Location = New-Object System.Drawing.Point(518, 205)
    $cancel.Size = New-Object System.Drawing.Size(90, 30)
    $cancel.Add_Click({ $script:result = @(); $form.Close() })
    $form.Controls.Add($cancel)
    $form.CancelButton = $cancel

    [void]$form.ShowDialog()
    return ,@($script:result)
}

if (-not $Out) { Write-Error 'choose-game-folders.ps1: -Out <file> is required'; exit 2 }
$picked = @()
if ($env:FMVR_TEST_FOLDERS) {
    # Tests: the folders to use, separated by ';', without asking.
    $picked = $env:FMVR_TEST_FOLDERS.Split(';') | Where-Object { $_ }
} elseif ($Console) {
    $picked = Select-InConsole
} else {
    try { $picked = Select-InWindow } catch { $picked = Select-InConsole }
}
# ASCII-safe for cmd's "for /f": UTF-8 without BOM would garble non-ASCII
# paths; the OEM code page is what cmd reads.
# No byte-order mark: cmd would read it as part of the first folder.
$codePage = [Console]::OutputEncoding.CodePage
$encoding = if ($codePage -eq 65001) { New-Object System.Text.UTF8Encoding($false) }
            else { [System.Text.Encoding]::GetEncoding($codePage) }
[System.IO.File]::WriteAllLines($Out, [string[]]@($picked | Where-Object { $_ }), $encoding)
exit 0
