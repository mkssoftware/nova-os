# NovaOS - NovaLang Standard Library Build (2026-11-28, "NovaOS - Permanente
# Integration der NovaLang Standard Library"-Auftrag, Phase 6).
#
# Erfasst JEDE Bibliothek unter toolchain/stdlib/src/<Name>/<Name>.nova,
# erkennt per Quelldatei-Hash, ob eine Neukompilierung noetig ist
# (inkrementell - unveraenderte Bibliotheken werden NICHT neu gebaut),
# compiliert sie mit dem aktuellen novac.exe (--library, siehe
# codegen_x86.h), baut daraus eine echte NEF-Dynamic-Library (.nlm,
# EXPORTS-Tabelle aus "novac --symbols" abgeleitet) und schreibt am Ende
# EIN generiertes C-Modul (kernel/newkernel/stdlib_blobs.generated.c/.h),
# das kmain.c per extern einbindet.
#
# Generierte Binaerdaten und manuell gepflegte Quelldateien sind STRIKT
# getrennt (siehe Auftrag Abschnitt 7): toolchain/stdlib/src/*.nova wird
# von diesem Skript NIE verAEndert, NUR gelesen. stdlib_blobs.generated.*
# wird von diesem Skript bei JEDEM Lauf komplett neu geschrieben (auch
# wenn keine Bibliothek neu compiliert wurde) - es ist reine Ableitung,
# niemals die massgebliche Quelle.
#
# Bei einem Kompilierungsfehler bricht dieses Skript mit einer
# aussagekraeftigen Fehlermeldung ab (throw) - KEIN stillschweigender
# Ruecksprung auf eine veraltete .nlm (siehe Auftrag Abschnitt 4).
#
# Verwendung: powershell -File scripts/build-stdlib.ps1 [-Force]
#   -Force: jede Bibliothek neu compilieren, auch wenn der Quell-Hash
#           unveraendert ist (z.B. nach einem novac.exe-Update, siehe
#           Abschnitt 6-Grenze unten).

param(
    [switch]$Force
)

$ErrorActionPreference = "Stop"

$root = "C:\recoverboot\nova-os"
$novac = Join-Path $root "novalang\compiler\novac.exe"
$nefTool = Join-Path $root "tools\nef\nef.exe"
$stdlibSrc = Join-Path $root "toolchain\stdlib\src"
$stdlibBuild = Join-Path $root "build\stdlib"
$genDir = Join-Path $root "kernel\newkernel"
$genCPath = Join-Path $genDir "stdlib_blobs.generated.c"
$genHPath = Join-Path $genDir "stdlib_blobs.generated.h"

if (-not (Test-Path $novac)) { throw "novac.exe nicht gefunden: $novac (zuerst novalang/compiler bauen, siehe novalang/compiler/Makefile)" }
if (-not (Test-Path $nefTool)) { throw "nef.exe nicht gefunden: $nefTool (zuerst tools/nef bauen)" }

New-Item -ItemType Directory -Force -Path $stdlibBuild | Out-Null

function Write-BinaryFile {
    param([string]$Path, [byte[]]$Bytes)
    [System.IO.File]::WriteAllBytes($Path, $Bytes)
}

function Build-ExportsBin {
    # Liest eine "novac --symbols"-Datei (Zeile 0 = Main, wird NIE
    # exportiert - siehe Math.nova-Dateikopf) und baut daraus die
    # EXPORTS-Section-Rohdaten: EIN 8-Byte little-endian u64 (absolute
    # Adresse) PRO weiterer Function, in Quelltextreihenfolge = Ordinal.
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

# NC_LIB_*_VADDR - siehe novalang/compiler/src/codegen_x86.h. Hier
# dupliziert (als reine Zahlenwerte fuer den "nef link"-Aufruf), da
# PowerShell die C-Header-Konstanten nicht einlesen kann - bei einer
# Aenderung dieser Werte in codegen_x86.h MUESSEN sie hier mitgeaendert
# werden (bewusst als Kommentar markiert, kein automatischer Abgleich).
$libCodeVaddr = 0x00600000
$libDataVaddr = 0x00490000
$libRodataVaddr = 0x00410000

$builtLibraries = @()
$anyRebuilt = $false

$libDirs = Get-ChildItem -Path $stdlibSrc -Directory
foreach ($libDir in $libDirs) {
    $libName = $libDir.Name
    $srcFile = Join-Path $libDir.FullName "$libName.nova"
    if (-not (Test-Path $srcFile)) {
        Write-Output "-- UEBERSPRINGE $libName (keine $libName.nova in $($libDir.FullName)) --"
        continue
    }

    $outDir = Join-Path $stdlibBuild $libName
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
    $hashFile = Join-Path $outDir ".sourcehash"
    $nlmFile = Join-Path $outDir "$libName.nlm"

    $currentHash = Get-SourceHash -Path $srcFile
    $cachedHash = $null
    if (Test-Path $hashFile) { $cachedHash = Get-Content -Path $hashFile -Raw }

    if ((-not $Force) -and ($cachedHash -eq $currentHash) -and (Test-Path $nlmFile)) {
        Write-Output "-- $libName unveraendert (Hash gleich) - Neukompilierung uebersprungen --"
        $builtLibraries += $libName
        continue
    }

    Write-Output "-- Compiliere Standardbibliothek '$libName' --"
    $prefix = Join-Path $outDir $libName
    $symbolsPath = "$prefix.symbols"
    & $novac $srcFile -o $prefix --library --symbols $symbolsPath
    if ($LASTEXITCODE -ne 0) {
        throw "novac.exe fehlgeschlagen fuer Standardbibliothek '$libName' ($srcFile) - Build abgebrochen, KEIN stillschweigender Ruecksprung auf eine veraltete .nlm."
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

    # NovaLang-Standardbibliothek-Auftrag Phase 5 (2026-11-28): echte
    # Signaturpflicht fuer Standardbibliotheken (siehe nef_loader.c
    # NEF_LOADER_STDLIB_DIR-Durchsetzung - eine per blossem Namen
    # automatisch aufgefundene Bibliothek MUSS gueltig signiert sein,
    # sonst lehnt der Loader sie ab). SIGNATURES MUSS per Konvention die
    # LETZTE Section sein (deckt [0, eigener Offset) ab, siehe nef.h) -
    # 32-Byte-Nullplatzhalter, "nef sign" schreibt den echten Digest
    # gleich danach in-place.
    $sigPlaceholder = Join-Path $outDir "$libName.sig.bin"
    Write-BinaryFile -Path $sigPlaceholder -Bytes (New-Object byte[] 32)
    $sections += "SIGNATURES:r:0:1:$sigPlaceholder"

    $nefArgs = @("link", $nlmFile, "--entry", "0x$($libCodeVaddr.ToString('X'))", "--flags", "lib")
    foreach ($s in $sections) { $nefArgs += @("--section", $s) }
    & $nefTool @nefArgs
    if ($LASTEXITCODE -ne 0) {
        throw "nef.exe link fehlgeschlagen fuer Standardbibliothek '$libName' - Build abgebrochen."
    }

    & $nefTool sign $nlmFile
    if ($LASTEXITCODE -ne 0) {
        throw "nef.exe sign fehlgeschlagen fuer Standardbibliothek '$libName' - Build abgebrochen."
    }

    & $nefTool validate $nlmFile
    if ($LASTEXITCODE -ne 0) {
        throw "nef.exe validate lehnte die neu gebaute Bibliothek '$libName' ab ($nlmFile) - Build abgebrochen."
    }
    & $nefTool verify $nlmFile
    if ($LASTEXITCODE -ne 0) {
        throw "nef.exe verify lehnte die eigene frisch erzeugte Signatur von '$libName' ab - Build abgebrochen (sollte nie passieren, echter Fehler im Signaturprozess)."
    }

    Set-Content -Path $hashFile -Value $currentHash -NoNewline
    $builtLibraries += $libName
    $anyRebuilt = $true
    Write-Output "-- '$libName' -> $nlmFile --"
}

Write-Output "-- Generiere stdlib_blobs.generated.c/.h ($($builtLibraries.Count) Bibliothek(en)) --"

$hLines = New-Object System.Collections.Generic.List[string]
$hLines.Add("/* AUTOMATISCH GENERIERT von scripts/build-stdlib.ps1 - NICHT BEARBEITEN.")
$hLines.Add("   Quelle: toolchain/stdlib/src/<Name>/<Name>.nova (siehe toolchain/stdlib/README.md).")
$hLines.Add("   Wird bei JEDEM Lauf von build-stdlib.ps1 komplett neu geschrieben - jede")
$hLines.Add("   Handaenderung hier geht beim naechsten Build verloren (siehe NovaLang")
$hLines.Add("   Standard Library-Auftrag Abschnitt 7: generierte Binaerdaten und manuell")
$hLines.Add("   gepflegte Quelldateien sind strikt getrennt). */")
$hLines.Add("#ifndef NOVA_STDLIB_BLOBS_GENERATED_H")
$hLines.Add("#define NOVA_STDLIB_BLOBS_GENERATED_H")
$hLines.Add("")
$hLines.Add("#include <stdint.h>")
$hLines.Add("")

$cLines = New-Object System.Collections.Generic.List[string]
$cLines.Add("/* AUTOMATISCH GENERIERT von scripts/build-stdlib.ps1 - NICHT BEARBEITEN.")
$cLines.Add("   Siehe stdlib_blobs.generated.h. */")
$cLines.Add("#include `"stdlib_blobs.generated.h`"")
$cLines.Add("")

foreach ($libName in $builtLibraries) {
    $nlmFile = Join-Path (Join-Path $stdlibBuild $libName) "$libName.nlm"
    $bytes = [System.IO.File]::ReadAllBytes($nlmFile)
    $len = $bytes.Length
    $varName = "g_stdlib_$($libName.ToLower())_nlm"

    $hLines.Add("extern const uint8_t ${varName}[$len];")
    $hLines.Add("#define ${varName}_LEN ${len}u")
    $hLines.Add("")

    $cLines.Add("const uint8_t ${varName}[$len] = {")
    for ($i = 0; $i -lt $len; $i += 16) {
        $end = [Math]::Min($i + 15, $len - 1)
        $chunk = $bytes[$i..$end]
        $line = "    " + (($chunk | ForEach-Object { "0x{0:X2}" -f $_ }) -join ",") + ","
        $cLines.Add($line)
    }
    $cLines.Add("};")
    $cLines.Add("")
}

$hLines.Add("#endif")

Set-Content -Path $genHPath -Value ($hLines -join "`r`n") -Encoding ascii
Set-Content -Path $genCPath -Value ($cLines -join "`r`n") -Encoding ascii

Write-Output "-- $genCPath / $genHPath geschrieben --"
if ($anyRebuilt) {
    Write-Output "=== Standardbibliothek(en) neu compiliert: $($builtLibraries -join ', ') ==="
} else {
    Write-Output "=== Standardbibliothek(en) unveraendert (nur generierte Datei aktualisiert): $($builtLibraries -join ', ') ==="
}
