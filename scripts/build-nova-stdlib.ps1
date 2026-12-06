# NovaOS - "Nova Standard Library"-Auftrag (2026-11-28, NEU, siehe
# Conceptual/NovaStandartLibary.docx und project_nova_stdlib_mandate.md).
#
# BEWUSST GETRENNT vom frueheren, bereits abgeschlossenen "NovaLang
# Standard Library"-Auftrag (scripts/build-stdlib.ps1, toolchain/stdlib/,
# installiert unter /System/Libraries/NovaLang/) - diese NEUE Bibliothek
# installiert unter dem EXAKTEN, vom Nutzer vorgegebenen Pfad
# /System/libary/standart/ (bewusst diese Schreibung, siehe Auftrag) und
# folgt der geforderten TIEFEN Modularitaet: EIN .nlm pro Funktionsgruppe
# (z.B. Math/Basic.nlf), NICHT eine grosse Datei pro Kategorie.
#
# Quelldateiendung .nlf (2026-12-04, auf ausdruecklichen Nutzerwunsch an
# NovaStandartLibary.docx Abschnitt 3 angeglichen - vorher .nova, siehe
# project_nova_stdlib_mandate.md). Erfasst JEDE *.nlf-Datei UNTER
# toolchain/nova-stdlib/src/ (beliebig tief verschachtelt, z.B.
# Math/Basic.nlf, Math/Statistics/Mean.nlf),
# erkennt per Quelldatei-Hash, ob eine Neukompilierung noetig ist, baut
# jede zu einer eigenstaendigen NEF-Dynamic-Library (.nlm), und schreibt
# am Ende EIN generiertes C-Modul (kernel/newkernel/nova_stdlib_blobs.
# generated.c/.h) mit einer Tabelle {relativer Installationspfad, Daten,
# Laenge} PRO Datei - kmain.c installiert daraus generisch per Schleife
# (siehe nova_stdlib_install_all() in kmain.c), OHNE dass fuer jede neue
# Datei Hand-C-Code noetig wird.
#
# Verwendung: powershell -File scripts/build-nova-stdlib.ps1 [-Force]

param(
    [switch]$Force
)

$ErrorActionPreference = "Stop"

$root = "C:\recoverboot\nova-os"
$novac = Join-Path $root "novalang\compiler\novac.exe"
$nefTool = Join-Path $root "tools\nef\nef.exe"
$stdlibSrc = Join-Path $root "toolchain\nova-stdlib\src"
$stdlibBuild = Join-Path $root "build\nova-stdlib"
$genDir = Join-Path $root "kernel\newkernel"
$genCPath = Join-Path $genDir "nova_stdlib_blobs.generated.c"
$genHPath = Join-Path $genDir "nova_stdlib_blobs.generated.h"

if (-not (Test-Path $novac)) { throw "novac.exe nicht gefunden: $novac" }
if (-not (Test-Path $nefTool)) { throw "nef.exe nicht gefunden: $nefTool" }

New-Item -ItemType Directory -Force -Path $stdlibBuild | Out-Null

function Write-BinaryFile {
    param([string]$Path, [byte[]]$Bytes)
    [System.IO.File]::WriteAllBytes($Path, $Bytes)
}

function Build-ExportsBin {
    # Siehe scripts/build-stdlib.ps1 Build-ExportsBin() - identische Logik
    # (Zeile 0 = Main, wird NIE exportiert).
    param([string]$SymbolsPath, [string]$OutExportsPath)
    $lines = Get-Content -Path $SymbolsPath
    if ($lines.Count -lt 1) { throw "Symboldatei leer: $SymbolsPath" }
    $exportLines = $lines | Select-Object -Skip 1
    $bytes = New-Object System.Collections.Generic.List[byte]
    foreach ($line in $exportLines) {
        $parts = $line.Trim() -split "\s+"
        if ($parts.Count -lt 2) { continue }
        $addr = [Convert]::ToUInt64($parts[1].Substring(2), 16)
        $bytes.AddRange([BitConverter]::GetBytes($addr))
    }
    Write-BinaryFile -Path $OutExportsPath -Bytes $bytes.ToArray()
    return $exportLines.Count
}

function Get-SourceHash {
    param([string]$Path)
    return (Get-FileHash -Path $Path -Algorithm SHA256).Hash
}

# NC_LIB_*_VADDR - siehe novalang/compiler/src/codegen_x86.h (dupliziert,
# siehe Begruendung in scripts/build-stdlib.ps1).
$libCodeVaddr = 0x00600000
$libDataVaddr = 0x00490000
$libRodataVaddr = 0x00410000

if (-not (Test-Path $stdlibSrc)) { throw "Quellverzeichnis fehlt: $stdlibSrc" }

$novaFiles = Get-ChildItem -Path $stdlibSrc -Filter "*.nlf" -Recurse | Sort-Object FullName
$builtEntries = @() # je {RelDir, BaseName, NlmPath, InstallRelPath}
$anyRebuilt = $false

foreach ($file in $novaFiles) {
    $relPath = $file.FullName.Substring($stdlibSrc.Length).TrimStart('\', '/')
    $relDir = Split-Path -Path $relPath -Parent
    $baseName = [System.IO.Path]::GetFileNameWithoutExtension($file.Name)
    $libLabel = if ($relDir) { "$relDir\$baseName" } else { $baseName }

    $outSubPath = $baseName
    if ($relDir) { $outSubPath = Join-Path $relDir $baseName }
    $outDir = Join-Path $stdlibBuild $outSubPath
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
    $hashFile = Join-Path $outDir ".sourcehash"
    $nlmFile = Join-Path $outDir "$baseName.nlm"

    $currentHash = Get-SourceHash -Path $file.FullName
    $cachedHash = $null
    if (Test-Path $hashFile) { $cachedHash = Get-Content -Path $hashFile -Raw }

    if ((-not $Force) -and ($cachedHash -eq $currentHash) -and (Test-Path $nlmFile)) {
        Write-Output "-- $libLabel unveraendert (Hash gleich) - Neukompilierung uebersprungen --"
        $builtEntries += [PSCustomObject]@{ RelDir = $relDir; BaseName = $baseName; NlmPath = $nlmFile }
        continue
    }

    Write-Output "-- Compiliere Nova-Standardbibliothek '$libLabel' --"
    $prefix = Join-Path $outDir $baseName
    $symbolsPath = "$prefix.symbols"
    & $novac $file.FullName -o $prefix --library --symbols $symbolsPath
    if ($LASTEXITCODE -ne 0) {
        throw "novac.exe fehlgeschlagen fuer '$libLabel' ($($file.FullName)) - Build abgebrochen, KEIN stillschweigender Ruecksprung auf eine veraltete .nlm."
    }

    $codeBin = "$prefix.code.bin"
    $dataBin = "$prefix.data.bin"
    $rodataBin = "$prefix.rodata.bin"
    $exportsBin = "$prefix.exports.bin"

    $exportCount = Build-ExportsBin -SymbolsPath $symbolsPath -OutExportsPath $exportsBin
    Write-Output "   $exportCount Export(e) aus $symbolsPath abgeleitet"

    $sections = @(
        "CODE:rxs:0x$($libCodeVaddr.ToString('X')):4096:$codeBin"
    )
    if ((Test-Path $dataBin) -and (Get-Item $dataBin).Length -gt 0) {
        $sections += "DATA:rw:0x$($libDataVaddr.ToString('X')):4096:$dataBin"
    }
    if ((Test-Path $rodataBin) -and (Get-Item $rodataBin).Length -gt 0) {
        $sections += "RODATA:r:0x$($libRodataVaddr.ToString('X')):4096:$rodataBin"
    }
    $sections += "EXPORTS:r:0:1:$exportsBin"

    # Signaturpflicht wie beim frueheren Auftrag (siehe build-stdlib.ps1)
    # - SIGNATURES MUSS per Konvention die LETZTE Section sein.
    $sigPlaceholder = Join-Path $outDir "$baseName.sig.bin"
    Write-BinaryFile -Path $sigPlaceholder -Bytes (New-Object byte[] 32)
    $sections += "SIGNATURES:r:0:1:$sigPlaceholder"

    $nefArgs = @("link", $nlmFile, "--entry", "0x$($libCodeVaddr.ToString('X'))", "--flags", "lib")
    foreach ($s in $sections) { $nefArgs += @("--section", $s) }
    & $nefTool @nefArgs
    if ($LASTEXITCODE -ne 0) { throw "nef.exe link fehlgeschlagen fuer '$libLabel' - Build abgebrochen." }

    & $nefTool sign $nlmFile
    if ($LASTEXITCODE -ne 0) { throw "nef.exe sign fehlgeschlagen fuer '$libLabel' - Build abgebrochen." }

    & $nefTool validate $nlmFile
    if ($LASTEXITCODE -ne 0) { throw "nef.exe validate lehnte '$libLabel' ab ($nlmFile) - Build abgebrochen." }
    & $nefTool verify $nlmFile
    if ($LASTEXITCODE -ne 0) { throw "nef.exe verify lehnte die eigene Signatur von '$libLabel' ab - Build abgebrochen." }

    Set-Content -Path $hashFile -Value $currentHash -NoNewline
    $builtEntries += [PSCustomObject]@{ RelDir = $relDir; BaseName = $baseName; NlmPath = $nlmFile }
    $anyRebuilt = $true
    Write-Output "-- '$libLabel' -> $nlmFile --"
}

Write-Output "-- Generiere nova_stdlib_blobs.generated.c/.h ($($builtEntries.Count) Modul(e)) --"

$hLines = New-Object System.Collections.Generic.List[string]
$hLines.Add("/* AUTOMATISCH GENERIERT von scripts/build-nova-stdlib.ps1 - NICHT BEARBEITEN.")
$hLines.Add("   Quelle: toolchain/nova-stdlib/src, beliebig tief verschachtelte .nlf-Dateien")
$hLines.Add("   (Nova Standard Library-Auftrag, siehe project_nova_stdlib_mandate.md -")
$hLines.Add("   GETRENNT vom frueheren")
$hLines.Add("   stdlib_blobs.generated.*, das weiterhin fuer /System/Libraries/NovaLang")
$hLines.Add("   zustaendig bleibt). Wird bei JEDEM Lauf komplett neu geschrieben. */")
$hLines.Add("#ifndef NOVA_STDLIB2_BLOBS_GENERATED_H")
$hLines.Add("#define NOVA_STDLIB2_BLOBS_GENERATED_H")
$hLines.Add("")
$hLines.Add("#include <stdint.h>")
$hLines.Add("")
$hLines.Add("typedef struct nova_stdlib_entry {")
$hLines.Add("    const char    *install_rel_path; /* relativ zu /System/libary/standart/, z.B. `"Math/Basic.nlm`" */")
$hLines.Add("    const uint8_t *data;")
$hLines.Add("    uint32_t       len;")
$hLines.Add("} nova_stdlib_entry_t;")
$hLines.Add("")
$hLines.Add("extern const nova_stdlib_entry_t g_nova_stdlib_entries[];")
$hLines.Add("extern const uint32_t g_nova_stdlib_entry_count;")
$hLines.Add("")

$cLines = New-Object System.Collections.Generic.List[string]
$cLines.Add("/* AUTOMATISCH GENERIERT von scripts/build-nova-stdlib.ps1 - NICHT BEARBEITEN.")
$cLines.Add("   Siehe nova_stdlib_blobs.generated.h. */")
$cLines.Add("#include `"nova_stdlib_blobs.generated.h`"")
$cLines.Add("")

$entryInitLines = New-Object System.Collections.Generic.List[string]

foreach ($entry in $builtEntries) {
    $bytes = [System.IO.File]::ReadAllBytes($entry.NlmPath)
    $len = $bytes.Length
    $flatNameRaw = $entry.BaseName
    if ($entry.RelDir) { $flatNameRaw = "$($entry.RelDir)_$($entry.BaseName)" }
    $flatName = $flatNameRaw -replace '[\\/]', '_'
    $varName = "g_nova_stdlib_$($flatName.ToLower())_nlm"
    $installRel = "$($entry.BaseName).nlm"
    if ($entry.RelDir) { $installRel = ($entry.RelDir -replace '\\', '/') + "/$($entry.BaseName).nlm" }

    $cLines.Add("static const uint8_t ${varName}[$len] = {")
    for ($i = 0; $i -lt $len; $i += 16) {
        $end = [Math]::Min($i + 15, $len - 1)
        $chunk = $bytes[$i..$end]
        $line = "    " + (($chunk | ForEach-Object { "0x{0:X2}" -f $_ }) -join ",") + ","
        $cLines.Add($line)
    }
    $cLines.Add("};")
    $cLines.Add("")

    $entryInitLines.Add("    { `"$installRel`", ${varName}, ${len}u },")
}

$cLines.Add("const nova_stdlib_entry_t g_nova_stdlib_entries[] = {")
foreach ($l in $entryInitLines) { $cLines.Add($l) }
$cLines.Add("};")
$cLines.Add("const uint32_t g_nova_stdlib_entry_count = $($builtEntries.Count)u;")
$cLines.Add("")

$hLines.Add("#endif")

Set-Content -Path $genHPath -Value ($hLines -join "`r`n") -Encoding ascii
Set-Content -Path $genCPath -Value ($cLines -join "`r`n") -Encoding ascii

Write-Output "-- $genCPath / $genHPath geschrieben --"
if ($anyRebuilt) {
    Write-Output "=== Nova Standard Library neu compiliert: $($builtEntries.Count) Modul(e) ==="
} else {
    Write-Output "=== Nova Standard Library unveraendert (nur generierte Datei aktualisiert): $($builtEntries.Count) Modul(e) ==="
}
