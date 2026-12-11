param(
  [Parameter(Mandatory = $true)][string]$Log1,
  [Parameter(Mandatory = $true)][string]$Log2,
  [Parameter(Mandatory = $true)][string]$Log3,
  [Parameter(Mandatory = $true)][string]$Log4,
  [Parameter(Mandatory = $true)][string]$OutPath
)

$ErrorActionPreference = "Stop"
$Cats = @("tbx", "xml", "Config", "ProtoLua", "ProtoMsg", "GRAND")
$ArmNames = @(
  "1_LJ_source",
  "2_LJ_bytecode",
  "3_official_source",
  "4_official_lnum_bc"
)

function Parse-Avg([string]$Path) {
  $out = @{}
  foreach ($line in Get-Content -LiteralPath $Path -Encoding UTF8) {
    if (-not $line.StartsWith("AVG`t")) { continue }
    $parts = $line -split "`t"
    if ($parts.Count -lt 6) { continue }
    $cat = $parts[2]
    $nRaw = $parts[3]
    $loadMs = [double]$parts[4]
    $err = [int]$parts[5]
    $nVal = if ($nRaw -eq "-") { $null } else { [int]$nRaw }
    $out[$cat] = @{ ms = $loadMs; err = $err; n = $nVal }
  }
  return $out
}

$arms = @(
  (Parse-Avg $Log1),
  (Parse-Avg $Log2),
  (Parse-Avg $Log3),
  (Parse-Avg $Log4)
)

$sb = New-Object System.Text.StringBuilder
[void]$sb.AppendLine("=== Four-way load-only bench (luaL_loadbuffer, avg 3 runs) ===")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("Arms:")
[void]$sb.AppendLine("  1  LuaJIT int64 + lua source")
[void]$sb.AppendLine("  2  LuaJIT int64 + LuaJIT bytecode (\x1bLJ)")
[void]$sb.AppendLine("  3  official LNUM int64 + lua source")
[void]$sb.AppendLine("  4  official LNUM int64 + LNUM bytecode (\x1bLua ... 08 08)")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("DLL A: LuaJIT/src/liblua.dll")
[void]$sb.AppendLine("DLL B: E:/YZST_bc_backup/liblua.dll.game_official.bak")
[void]$sb.AppendLine("")

$header = "{0,-10}" -f "cat"
foreach ($name in $ArmNames) { $header += (" {0,14}" -f $name) }
[void]$sb.AppendLine($header)
[void]$sb.AppendLine(("-" * $header.Length))

foreach ($cat in $Cats) {
  $row = "{0,-10}" -f $cat
  foreach ($arm in $arms) {
    if (-not $arm.ContainsKey($cat)) {
      $row += (" {0,14}" -f "MISSING")
      continue
    }
    $cell = "{0:N2}" -f $arm[$cat].ms
    $cell = $cell.Replace(",", "")
    if ($arm[$cat].err -gt 0) { $cell = "$cell/ERR$($arm[$cat].err)" }
    $row += (" {0,14}" -f $cell)
  }
  [void]$sb.AppendLine($row)
}

[void]$sb.AppendLine("")
[void]$sb.AppendLine("Relative to arm4 (official + LNUM bytecode), load_ms ratio:")
$header2 = "{0,-10}" -f "cat"
foreach ($name in $ArmNames) { $header2 += (" {0,14}" -f $name) }
[void]$sb.AppendLine($header2)
[void]$sb.AppendLine(("-" * $header2.Length))

foreach ($cat in $Cats) {
  $row = "{0,-10}" -f $cat
  $baseMs = $null
  if ($arms[3].ContainsKey($cat)) { $baseMs = $arms[3][$cat].ms }
  foreach ($arm in $arms) {
    if (-not $arm.ContainsKey($cat) -or -not $baseMs -or $baseMs -le 0) {
      $row += (" {0,14}" -f "-")
      continue
    }
    if ($arm[$cat].err -gt 0) {
      $row += (" {0,14}" -f "FAIL")
    } else {
      $row += (" {0,13:N2}x" -f ($arm[$cat].ms / $baseMs))
    }
  }
  [void]$sb.AppendLine($row)
}

[void]$sb.AppendLine("")
[void]$sb.AppendLine("Pairwise (GRAND):")
$g = @()
foreach ($arm in $arms) {
  if ($arm.ContainsKey("GRAND")) { $g += $arm["GRAND"].ms } else { $g += $null }
}
if (($g | Where-Object { $_ -eq $null }).Count -eq 0) {
  [void]$sb.AppendLine(("  arm1 / arm3 (LJ src vs official src)     = {0:N2}x" -f ($g[0] / $g[2])))
  [void]$sb.AppendLine(("  arm2 / arm1 (LJ bc vs LJ src)            = {0:N2}x" -f ($g[1] / $g[0])))
  [void]$sb.AppendLine(("  arm4 / arm3 (LNUM bc vs official src)    = {0:N2}x" -f ($g[3] / $g[2])))
  [void]$sb.AppendLine(("  arm2 / arm4 (LJ bc vs LNUM bc)           = {0:N2}x" -f ($g[1] / $g[3])))
}

[void]$sb.AppendLine("")
[void]$sb.AppendLine("File counts (n) / err_tot over 3 runs:")
for ($i = 0; $i -lt 4; $i++) {
  $bits = @()
  foreach ($cat in $Cats) {
    if (-not $arms[$i].ContainsKey($cat)) {
      $bits += "$cat=?"
      continue
    }
    $n = $arms[$i][$cat].n
    $nStr = if ($null -eq $n) { "-" } else { "$n" }
    $bits += ("{0}:n={1},err={2}" -f $cat, $nStr, $arms[$i][$cat].err)
  }
  [void]$sb.AppendLine(("  arm{0}: {1}" -f ($i + 1), ($bits -join " | ")))
}

[void]$sb.AppendLine("")
[void]$sb.AppendLine("Per-arm raw logs:")
$logs = @($Log1, $Log2, $Log3, $Log4)
for ($i = 0; $i -lt 4; $i++) {
  [void]$sb.AppendLine(("  arm{0}: {1}" -f ($i + 1), $logs[$i]))
}

$text = $sb.ToString()
# Keep LF-ish content readable; WriteAllText uses platform default newline from StringBuilder already CRLF on Windows.
[System.IO.File]::WriteAllText($OutPath, $text)
Write-Output $text
