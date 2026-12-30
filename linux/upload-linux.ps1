# Loads Linux with the web server into the HMB2260's RAM through the ESP32 serial reader.
# Nothing is written to flash: power-cycling the box returns it to normal.
# Before running: box waiting at CFE>, network cable plugged into the router, Serial Monitor closed.
param([string]$Port = 'COM4', [int]$WatchSeconds = 240, [string]$Image = 'out')

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$log = Join-Path $here 'boot-log.txt'
$loader = [IO.File]::ReadAllLines((Join-Path $here "$Image\loader.srec"))
$lines = [IO.File]::ReadAllLines((Join-Path $here "$Image\linux.txt"))
$last = $lines.Count - 1            # the final "G" line
$window = 24

$serial = New-Object System.IO.Ports.SerialPort $Port, 115200
$serial.NewLine = "`n"
$serial.ReadBufferSize = 1MB
$serial.Encoding = [Text.Encoding]::GetEncoding(28591)
$serial.Open()

function Wait-Text([string]$Pattern, [int]$Seconds) {
    $script:text = ''
    $end = (Get-Date).AddSeconds($Seconds)
    while ((Get-Date) -lt $end) {
        $script:text += $serial.ReadExisting()
        if ($script:text -match $Pattern) { return $true }
        Start-Sleep -Milliseconds 10
    }
    return $false
}

try {
    Start-Sleep -Seconds 2
    [void]$serial.ReadExisting()
    $serial.WriteLine('')
    if (-not (Wait-Text 'CFE>' 2)) { "No CFE> prompt. Received: $text"; exit 1 }

    'Sending the loader...'
    $serial.WriteLine('boot -srec -nz uart0:loader')
    if (-not (Wait-Text 'Loading' 3)) { "CFE did not start loading. Received: $text"; exit 1 }
    Start-Sleep -Milliseconds 500
    foreach ($record in $loader) { $serial.WriteLine($record); Start-Sleep -Milliseconds 10 }
    if (-not (Wait-Text 'HMBLOADER READY' 10)) { "The loader did not start. Received: $text"; exit 1 }

    "Sending Linux, $($lines.Count) lines..."
    $acked = 0; $next = 0; $resends = 0; $buffer = ''; $shown = -1
    $clock = [Diagnostics.Stopwatch]::StartNew(); $quiet = [Diagnostics.Stopwatch]::StartNew()
    while ($true) {
        while ($next -lt $last -and $next -lt $acked + $window) { $serial.WriteLine($lines[$next]); $next++ }
        if ($acked -eq $last) { break }

        $buffer += $serial.ReadExisting()
        $cut = $buffer.LastIndexOf("`n")
        if ($cut -ge 0) {
            foreach ($m in [regex]::Matches($buffer.Substring(0, $cut + 1), '([AN])([0-9A-F]{4})\n')) {
                $seq = [Convert]::ToInt32($m.Groups[2].Value, 16)
                if ($seq -lt $acked -or $seq -gt $last) { continue }
                $acked = $seq; $quiet.Restart()
                if ($m.Groups[1].Value -eq 'N') { $next = $seq; $resends++ }
            }
            $buffer = $buffer.Substring($cut + 1)
        }
        # No answer: acknowledgements come every 8 lines, so also covers the tail of the file.
        if ($quiet.ElapsedMilliseconds -gt 1500) {
            $resends++
            if ($resends -gt 500) { 'Too many errors, giving up.'; exit 1 }
            # Ask where the loader is: an end marker it cannot accept yet makes it answer N<seq>.
            $serial.WriteLine(''); $serial.WriteLine('G000000000000'); $quiet.Restart()
        }
        $percent = [int][Math]::Floor(10 * $acked / $last) * 10
        if ($percent -ne $shown) { $shown = $percent; "  $percent%  ($([int]$clock.Elapsed.TotalSeconds) s)" }
        Start-Sleep -Milliseconds 5
    }
    $started = $false
    foreach ($try in 1..5) {
        $serial.WriteLine($lines[$last])
        if (Wait-Text 'Image received' 4) { $started = $true; break }
    }
    if (-not $started) { "The loader did not accept the image. Received: $text"; exit 1 }
    "Sent in $([int]$clock.Elapsed.TotalSeconds) s, $resends resends. Boot output:"

    $all = $text; Write-Host -NoNewline $text
    $end = (Get-Date).AddSeconds($WatchSeconds)
    while ((Get-Date) -lt $end) {
        $new = $serial.ReadExisting()
        if ($new) { $all += $new; Write-Host -NoNewline $new }
        if ($all -match 'Website: http://[\d.]+/\s' -or $all -match 'BAD IMAGE|No network device') { break }
        Start-Sleep -Milliseconds 50
    }
    [IO.File]::WriteAllText($log, $all)
}
finally { $serial.Close() }
