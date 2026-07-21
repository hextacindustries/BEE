<#
.SYNOPSIS
  Capture PROJECT BEE's USB-C PCAP stream into a real .pcap file (openable in Wireshark).

.DESCRIPTION
  The BEE's pcap module (mod/pcap) base64-frames libpcap records as `PCAP:<b64>` lines on the
  USB-Serial-JTAG console, interleaved with normal ESP_LOG text. This script opens the serial
  port, pulls only the `PCAP:` lines, base64-decodes each, and writes a valid libpcap file.

  Two subtleties it handles that a naive `grep | base64 -d` does not:
    * The firmware RE-EMITS the 24-byte libpcap global header every ~5 s so a late host can
      self-sync. Concatenating every decoded line would bury global headers mid-file and
      corrupt the capture. We write the global header exactly ONCE, records thereafter.
    * If you start capturing mid-stream (before a header), records are skipped until the next
      header arrives, so the output always begins with a valid header.

  Requires the BEE in cdc/console USB mode (usb.mode=0) and CFG_PCAP_ENABLED on. No other tool
  (pio device monitor, another capture) may hold the port at the same time.

.EXAMPLE
  .\pcap_capture.ps1 -Port COM5 -Out air.pcap -Seconds 15
  Capture for 15 s, then open air.pcap in Wireshark.

.EXAMPLE
  .\pcap_capture.ps1 -Port COM5 -Out air.pcap
  Capture until you press 'q' (or Ctrl-C).
#>
param(
  [string]$Port    = 'COM5',
  [int]   $Baud    = 115200,
  [string]$Out     = 'capture.pcap',
  [int]   $Seconds = 0        # 0 = run until 'q' / Ctrl-C
)

$ErrorActionPreference = 'Stop'

# Decoded little-endian form of libpcap magic 0xa1b2c3d4 → bytes d4 c3 b2 a1.
function Test-GlobalHeader([byte[]]$d) {
  return ($d.Length -eq 24 -and $d[0] -eq 0xd4 -and $d[1] -eq 0xc3 -and $d[2] -eq 0xb2 -and $d[3] -eq 0xa1)
}

$sp = New-Object System.IO.Ports.SerialPort $Port, $Baud, ([System.IO.Ports.Parity]::None), 8, ([System.IO.Ports.StopBits]::One)
$sp.ReadTimeout = 500
$sp.NewLine     = "`n"
# USB-Serial-JTAG is native USB CDC: opening the port does NOT pulse DTR/RTS, so the BEE is not
# reset on open. (If a future UART-bridge board does reset, the 5 s header re-emit self-syncs us.)
$sp.Open()

$fs = [System.IO.File]::Open($Out, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write)
$headerWritten = $false
$records = 0; $bytes = 0; $skippedPreHeader = 0
$deadline = if ($Seconds -gt 0) { (Get-Date).AddSeconds($Seconds) } else { [datetime]::MaxValue }

Write-Host "Capturing $Port @ $Baud -> $Out  (press 'q' to stop)" -ForegroundColor Cyan
try {
  while ((Get-Date) -lt $deadline) {
    if ([Console]::KeyAvailable -and [Console]::ReadKey($true).KeyChar -eq 'q') { break }
    try { $line = $sp.ReadLine() } catch [TimeoutException] { continue }
    if (-not $line.StartsWith('PCAP:')) { continue }
    $b64 = $line.Substring(5).Trim()
    try { $data = [Convert]::FromBase64String($b64) } catch { continue }

    if (Test-GlobalHeader $data) {
      if ($headerWritten) { continue }          # drop repeated global headers
      $headerWritten = $true
      Write-Host "global header synced" -ForegroundColor Green
    } elseif (-not $headerWritten) {
      $skippedPreHeader++                        # records before we've seen a header
      continue
    } else {
      $records++
    }
    $fs.Write($data, 0, $data.Length)
    $bytes += $data.Length
    if ($records -gt 0 -and $records % 25 -eq 0) { Write-Host ("  records=$records  bytes=$bytes") }
  }
} finally {
  $fs.Flush(); $fs.Close(); $sp.Close()
  Write-Host ""
  Write-Host ("Wrote {0}: {1} records, {2} bytes (skipped {3} pre-header)" -f $Out, $records, $bytes, $skippedPreHeader) -ForegroundColor Cyan
  if (-not $headerWritten) {
    Write-Warning "No libpcap global header seen - is the BEE in cdc mode with pcap_en=1 on the right channel?"
  } else {
    Write-Host "Open in Wireshark: $Out"
  }
}
