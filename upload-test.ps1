# Uploads a tiny "hello" program to the HMB2260's RAM through the ESP32 serial reader.
# Nothing is written to flash. Power-cycling the box removes the program.
# The box must be waiting at the CFE> prompt, and Serial Monitor must be closed.
param([string]$Port = 'COM4', [switch]$DryRun)

# Windows PowerShell reads 0x81000000 as a negative number, so convert from text.
$LoadAddress = [Convert]::ToUInt32('81000000', 16)

# Hand-assembled MIPS (little-endian): print the message on UART0, then stop.
$code = @(
    '3C08B040', '35086700',              # t0 = 0xB0406700 (UART0)
    '3C098100', '35290040',              # t1 = address of the message
    '912A0000', '11400008', '00000000',  # loop: t2 = *t1; if 0 goto done
    '8D0B0014', '316B0020', '1160FFFD', '00000000',  # wait until transmitter is free
    'AD0A0000', '1000FFF7', '25290001',  # send t2; t1++; goto loop
    '1000FFFF', '00000000'               # done: loop forever
)
$data = New-Object System.Collections.Generic.List[byte]
foreach ($word in $code) { $data.AddRange([BitConverter]::GetBytes([Convert]::ToUInt32($word, 16))) }
$data.AddRange([Text.Encoding]::ASCII.GetBytes("`r`nHELLO FROM RAM`r`n`0"))

function New-SRecord([string]$Type, [uint32]$Address, [byte[]]$Bytes) {
    $body = New-Object System.Collections.Generic.List[byte]
    $body.Add([byte]($Bytes.Count + 5))
    $a = [BitConverter]::GetBytes($Address); [Array]::Reverse($a)
    $body.AddRange($a)
    if ($Bytes.Count) { $body.AddRange($Bytes) }
    $sum = 0; foreach ($b in $body) { $sum += $b }
    $body.Add([byte](255 - ($sum % 256)))
    $Type + (($body | ForEach-Object { $_.ToString('X2') }) -join '')
}

$records = @()
for ($i = 0; $i -lt $data.Count; $i += 32) {
    $n = [Math]::Min(32, $data.Count - $i)
    $records += New-SRecord 'S3' ($LoadAddress + $i) $data.GetRange($i, $n).ToArray()
}
$records += New-SRecord 'S7' $LoadAddress (New-Object byte[] 0)

if ($DryRun) { $records; return }

$serial = New-Object System.IO.Ports.SerialPort $Port, 115200
$serial.NewLine = "`n"
$serial.Open()
try {
    function Read-For([int]$Milliseconds) {
        $text = ''
        $end = (Get-Date).AddMilliseconds($Milliseconds)
        while ((Get-Date) -lt $end) { $text += $serial.ReadExisting(); Start-Sleep -Milliseconds 20 }
        $text
    }
    Start-Sleep -Seconds 2
    [void]$serial.ReadExisting()
    $serial.WriteLine('')
    $reply = Read-For 1500
    if ($reply -notmatch 'CFE>') { "No CFE> prompt. Received: $reply"; return }

    $serial.WriteLine('boot -srec -nz uart0:hello')
    Read-For 1500
    foreach ($record in $records) { $serial.WriteLine($record); Start-Sleep -Milliseconds 30 }
    Read-For 5000
}
finally { $serial.Close() }
