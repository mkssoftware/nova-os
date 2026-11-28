# NovaOS - Debug/Release Build-Orchestrierung (2026-11-27, Abschnitt 3 des
# Bootoptimierungs-Auftrags). Baut den kernel/newkernel/-C-Kernel vollstaendig
# neu (alle *.c + die drei *.asm-Module), in zwei UNABHAENGIGEN, nicht
# vermischten Konfigurationen:
#
#   build/Debug/   Bootloader/ Kernel/ System/ Symbols/ Bootimages/
#   build/Release/ Bootloader/ Kernel/ System/           Bootimages/
#
# Debug: unveraendertes Verhalten der bisherigen NovaOS-Version (volle
#        Bootdiagnostik, alle Selbsttests, -g Debugsymbole zusaetzlich in
#        Symbols/ - der eigentliche Kernel-Bin bleibt wie bisher per
#        objcopy -O binary symbolfrei, siehe unten).
# Release: echte Compiler-Optimierung (-O3 statt -O2) + KEINE Debugsymbole.
#        Reduzierte Logausgaben/verschobene Selbsttests/NBD folgen in den
#        naechsten Schritten dieses Auftrags (Abschnitt 4-6) - diese erste
#        Fassung liefert die Build-INFRASTRUKTUR und ein lauffaehiges,
#        eigenstaendig bootendes Release-Image mit echter Optimierung;
#        beide Konfigurationen haben noch IDENTISCHE Funktionalitaet
#        (Abschnitt 3 fordert das explizit: "Debug- und Release-Version
#        muessen dieselbe regulaere Systemfunktionalitaet besitzen").
#
# Das bestehende BOOTX64.EFI wird WEITERVERWENDET, nicht neu gebaut (siehe
# feedback_efi_bootloader_reuse.md) - fuer beide Konfigurationen identisch,
# nur als Kopie in Bootloader/ abgelegt. Die NovaFS-Partition
# (novafs-extracted.bin) ist ebenfalls konfigurationsunabhaengige Nutzdaten,
# wird aber als eigene Kopie in System/ abgelegt (keine geteilten
# Build-Ausgaben zwischen den Konfigurationen).
#
# Verwendung:
#   powershell -File scripts/build-novaos.ps1 -Config Both      (Standard)
#   powershell -File scripts/build-novaos.ps1 -Config Debug
#   powershell -File scripts/build-novaos.ps1 -Config Release

param(
    [ValidateSet("Debug", "Release", "Both")]
    [string]$Config = "Both",

    [string]$ToolchainBin = "C:\msys64\mingw32\bin",
    [string]$Nasm = "C:\Users\Matze\AppData\Local\bin\NASM\nasm.exe",
    [string]$EfiApplication = "C:\recoverboot\nova-os\build\uefi\EFI\BOOT\BOOTX64.EFI",
    [string]$NovaFsImage = "C:\recoverboot\nova-os\kernel\newkernel\build\novafs-extracted.bin"
)

$ErrorActionPreference = "Stop"

# WICHTIG (siehe project_c_kernel_migration_status.md): $ToolchainBin MUSS im
# PATH stehen, sonst scheitert cc1.exe lautlos (fehlende 32-Bit-DLLs) - der
# volle Pfad zu gcc.exe selbst reicht NICHT, da gcc cc1.exe als Kindprozess
# startet und dessen DLL-Suche ueber PATH laeuft, nicht ueber den Aufrufpfad.
if ($env:Path -notlike "*$ToolchainBin*") {
    $env:Path = "$ToolchainBin;$env:Path"
}

$root = "C:\recoverboot\nova-os"
$kernelSrc = Join-Path $root "kernel\newkernel"
$gcc = Join-Path $ToolchainBin "i686-w64-mingw32-gcc.exe"
$ld = Join-Path $ToolchainBin "ld.exe"
$objcopy = Join-Path $ToolchainBin "objcopy.exe"
$objdump = Join-Path $ToolchainBin "objdump.exe"

function Build-One-Config {
    param([string]$ConfigName)

    Write-Output "=== NovaOS Build: $ConfigName ==="

    $outRoot = Join-Path $root "build\$ConfigName"
    $objDir = Join-Path $outRoot "Kernel\obj"
    $bootloaderDir = Join-Path $outRoot "Bootloader"
    $systemDir = Join-Path $outRoot "System"
    $bootimagesDir = Join-Path $outRoot "Bootimages"
    $symbolsDir = Join-Path $outRoot "Symbols"

    New-Item -ItemType Directory -Force -Path $objDir | Out-Null
    New-Item -ItemType Directory -Force -Path $bootloaderDir | Out-Null
    New-Item -ItemType Directory -Force -Path $systemDir | Out-Null
    New-Item -ItemType Directory -Force -Path $bootimagesDir | Out-Null
    if ($ConfigName -eq "Debug") {
        New-Item -ItemType Directory -Force -Path $symbolsDir | Out-Null
    }

    if ($ConfigName -eq "Debug") {
        # Unveraendertes Verhalten (siehe Dateikopf) + echte Debugsymbole
        # zusaetzlich zur Diagnose (siehe Symbols/ unten) - -g aendert
        # NICHTS am fertigen, per objcopy -O binary erzeugten Kernel-Bin
        # (Debug-Sektionen sind nicht SHF_ALLOC, objcopy -O binary nimmt
        # nur geladene Segmente mit).
        $cflags = @("-m32", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                    "-fno-pic", "-fno-asynchronous-unwind-tables", "-O2", "-g",
                    "-Wall", "-Wextra", "-DNOVA_DEBUG=1", "-I$kernelSrc", "-I$root\boot\include")
    } else {
        # -O3 wurde getestet und VERWORFEN (2026-11-27): auf allen 223
        # Dateien zusammen blies -O3 den Kernel auf 1.158.476 Bytes auf -
        # ueber dem festen 1-MiB-NKI-Limit (build-nki.ps1). -O3s
        # aggressives Inlining/Loop-Unrolling ist fuer einen Freestanding-
        # Kernel mit vielen kleinen Selbsttest-Funktionen kontraproduktiv.
        # -Os (Grossenoptimierung) passt besser zum eigentlichen Ziel
        # "schnelle Bootzeit": kleinerer Code = weniger vom Bootloader zu
        # ladende/zu lesende Bytes, bessere i-Cache-Lokalitaet - fuer einen
        # kontrollflusslastigen Boot-Pfad oft sogar schneller als -O3.
        $cflags = @("-m32", "-ffreestanding", "-fno-builtin", "-fno-stack-protector",
                    "-fno-pic", "-fno-asynchronous-unwind-tables", "-Os",
                    "-Wall", "-Wextra", "-DNOVA_RELEASE=1", "-I$kernelSrc", "-I$root\boot\include")
    }

    Write-Output "-- Compiliere C-Quellen ($ConfigName) --"
    $cFiles = Get-ChildItem -Path $kernelSrc -Filter "*.c"
    $failed = $false
    foreach ($f in $cFiles) {
        $outObj = Join-Path $objDir ($f.BaseName + ".o")
        $args = $cflags + @("-c", $f.FullName, "-o", $outObj)
        & $gcc @args
        if ($LASTEXITCODE -ne 0) {
            Write-Output "FEHLER beim Compilieren von $($f.Name)"
            $failed = $true
        }
    }
    if ($failed) {
        throw "Compile-Fehler in Konfiguration $ConfigName - siehe Ausgabe oben."
    }

    Write-Output "-- Assembliere ASM-Module ($ConfigName) --"
    $asmFiles = Get-ChildItem -Path $kernelSrc -Filter "*.asm"
    foreach ($f in $asmFiles) {
        $outObj = Join-Path $objDir ($f.BaseName + ".o")
        & $Nasm -f win32 $f.FullName -o $outObj
        if ($LASTEXITCODE -ne 0) {
            throw "NASM-Fehler bei $($f.Name) in Konfiguration $ConfigName"
        }
    }

    Write-Output "-- Linke Kernel ($ConfigName) --"
    $bootObj = Join-Path $objDir "boot.o"
    $otherObjs = Get-ChildItem -Path $objDir -Filter "*.o" | Where-Object { $_.Name -ne "boot.o" } | ForEach-Object { $_.FullName }
    $kernelElf = Join-Path $objDir "kernel.elf32"
    $linkScript = Join-Path $kernelSrc "link.ld"
    $ldArgs = @("-T", $linkScript, "-o", $kernelElf, $bootObj) + $otherObjs
    & $ld @ldArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Linker-Fehler in Konfiguration $ConfigName"
    }

    if ($ConfigName -eq "Debug") {
        Copy-Item -Path $kernelElf -Destination (Join-Path $symbolsDir "kernel_debug.elf32") -Force
    }

    $kernelBin = Join-Path $objDir "kernel.bin"
    & $objcopy -O binary $kernelElf $kernelBin
    if ($LASTEXITCODE -ne 0) {
        throw "objcopy-Fehler in Konfiguration $ConfigName"
    }

    Write-Output "-- Ermittle .bss-Groesse ($ConfigName) --"
    $objdumpOut = & $objdump -h $kernelElf
    $bssLine = $objdumpOut | Select-String "\.bss" | Select-Object -First 1
    if (-not $bssLine) {
        throw "Keine .bss-Sektion in $kernelElf gefunden (Konfiguration $ConfigName)"
    }
    $bssFields = ($bssLine.ToString().Trim() -split "\s+")
    # objdump -h Spalten: Index Name Size VMA LMA FileOff Align
    $bssSizeHex = $bssFields[2]
    $bssSize = [Convert]::ToUInt32($bssSizeHex, 16)
    Write-Output "   .bss = 0x$bssSizeHex = $bssSize Bytes"

    Write-Output "-- Baue NKI-Image ($ConfigName) --"
    $newkernelElf32 = Join-Path $objDir "newkernel.elf32"
    $newkernelNki = Join-Path $objDir "newkernel.nki"
    powershell.exe -NoProfile -File (Join-Path $root "scripts\build-elf32.ps1") `
        -InputFile $kernelBin -OutputFile $newkernelElf32 -BssSize $bssSize
    if ($LASTEXITCODE -ne 0) { throw "build-elf32.ps1 fehlgeschlagen ($ConfigName)" }
    powershell.exe -NoProfile -File (Join-Path $root "scripts\build-nki.ps1") `
        -InputFile $newkernelElf32 -OutputFile $newkernelNki
    if ($LASTEXITCODE -ne 0) { throw "build-nki.ps1 fehlgeschlagen ($ConfigName)" }

    Write-Output "-- Kopiere Bootloader/System-Artefakte ($ConfigName) --"
    Copy-Item -Path $EfiApplication -Destination (Join-Path $bootloaderDir "BOOTX64.EFI") -Force
    Copy-Item -Path $NovaFsImage -Destination (Join-Path $systemDir "novafs.bin") -Force

    Write-Output "-- Baue UEFI-Bootimage ($ConfigName) --"
    $outputImage = Join-Path $bootimagesDir "nova-uefi.img"
    powershell.exe -NoProfile -File (Join-Path $root "scripts\build-uefi-image.ps1") `
        -EfiApplication (Join-Path $bootloaderDir "BOOTX64.EFI") `
        -OutputImage $outputImage `
        -KernelImage $newkernelNki `
        -NovaFsImage (Join-Path $systemDir "novafs.bin")
    if ($LASTEXITCODE -ne 0) { throw "build-uefi-image.ps1 fehlgeschlagen ($ConfigName)" }

    Write-Output "=== $ConfigName fertig: $outputImage ==="
}

# NovaLang-Standardbibliothek-Auftrag Phase 6 (2026-11-28): erfasst alle
# toolchain/stdlib/src/<Name>/<Name>.nova, erkennt Aenderungen per
# Quell-Hash (inkrementell), compiliert/verpackt bei Bedarf neu und
# erzeugt kernel/newkernel/stdlib_blobs.generated.c/.h - MUSS vor dem
# Kernel-Compile-Schritt laufen (kmain.c bindet die generierten Symbole
# per extern ein). Bricht bei einem Kompilierungsfehler mit throw ab -
# kein stillschweigender Ruecksprung auf eine veraltete Bibliothek,
# siehe scripts/build-stdlib.ps1 Dateikopf. EINMAL fuer BEIDE
# Konfigurationen (die Bibliothek selbst ist konfigurationsunabhaengige
# Nutzdaten, wie die NovaFS-Partition oben).
powershell.exe -NoProfile -File (Join-Path $root "scripts\build-stdlib.ps1")
if ($LASTEXITCODE -ne 0) { throw "build-stdlib.ps1 fehlgeschlagen - siehe Ausgabe oben." }

# Nova Standard Library-Auftrag (2026-11-28, NEU, siehe
# project_nova_stdlib_mandate.md) - erzeugt kernel/newkernel/
# nova_stdlib_blobs.generated.c/.h, GETRENNT vom obigen Aufruf (anderer
# Quellbaum toolchain/nova-stdlib/, anderer Installationspfad
# /System/libary/standart/).
powershell.exe -NoProfile -File (Join-Path $root "scripts\build-nova-stdlib.ps1")
if ($LASTEXITCODE -ne 0) { throw "build-nova-stdlib.ps1 fehlgeschlagen - siehe Ausgabe oben." }

if ($Config -eq "Both") {
    Build-One-Config -ConfigName "Debug"
    Build-One-Config -ConfigName "Release"
} else {
    Build-One-Config -ConfigName $Config
}
