# Nova OS Changelog

## Unveröffentlicht - NovaLang Standard Library (Phase 1: NEF-Loader Mehrfach-Import/Transitivität/Seiten-Teilen)

### Hinzugefügt

- `kernel/newkernel/nef_loader.c`/`.h`: NEF-Loader unterstützt jetzt mehrere Bibliotheken pro Modul (MANIFEST = ein oder mehrere Pfade, bis zu 4), transitive Importe (eine importierte Bibliothek darf selbst wieder Bibliotheken importieren, bis zu 4 Ebenen tief, mit Zyklenerkennung) und echtes physisches Seiten-Teilen für Sections mit `NEF_SEC_FLAG_SHARED` (dieses Bit war im NEF-Format bereits seit Phase 5 für genau diesen Zweck reserviert – keine Formatänderung). Ein boot-lebenslanger, refgezählter Cache (`g_shared_libraries[]`) sorgt dafür, dass jede Bibliothek nur beim ersten Import wirklich geladen wird; jeder weitere Import (auch von einem anderen Prozess) teilt sich dieselbe physische Seite.
- Neuer Selbsttest `nef_loader_self_test_multilib()` beweist beide Fähigkeiten end-to-end: zwei unabhängige Prozesse, die dieselbe Bibliothek importieren, bekommen nachweislich dieselbe physische Seite; ein Executable mit zwei direkten Bibliotheks-Importen, von denen einer selbst wieder transitiv importiert, löst alle IAT-Patches korrekt auf.

### Behoben

- Drei echte Bugs beim Verifizieren der neuen Loader-Logik gefunden und behoben: ein `__chkstk_ms`-Linkerfehler durch zu große rekursive Stackframes (Fix: ein Scratch-Slot pro Rekursionstiefe statt echter Stackvariablen), ein zu klein berechnetes Section-Verzeichnis im Testdatei-Baumeister (überschrieb die Programm-Nutzlast, verursachte einen echten Kernel-Panic), und fehlende Null-Initialisierung der Testdatei-Puffer (ließ Stack-Müll als Teil eines Bibliothekspfads durchgehen).

## Unveröffentlicht - NovaLang Standard Library (Phase 2: NovaFS-Installationskonvention + automatisches Auffinden)

### Hinzugefügt

- `kernel/newkernel/nef_loader.c`/`.h`: neue Funktion `nef_loader_ensure_stdlib_directory()` legt `/System/Libraries/NovaLang` auf dem echten, persistenten NovaFS an (idempotent, bei jedem Boot aufgerufen). Ein MANIFEST-Eintrag ohne führendes `/` wird jetzt automatisch zu diesem Standardverzeichnis aufgelöst (plus `.nlm`-Endung falls sie fehlt) – ein NovaLang-Programm kann eine Standardbibliothek also per blossem Namen (z.B. `"Math"`) statt per absolutem Pfad referenzieren. Gilt sowohl für direkte als auch für transitive Importe.
- Neuer Selbsttest `nef_loader_self_test_stdlib_discovery()` beweist den vollen Rundweg: eine Testbibliothek wird echt unter dem Standardverzeichnis installiert, ein Executable referenziert sie nur per Namen, und das Laden gelingt.

## Unveröffentlicht - NovaLang Standard Library (Phase 4: erste echte Standardbibliothek "Math")

### Hinzugefügt

- `toolchain/stdlib/src/Math/Math.nova`: erste echte Standardbibliothek dieses Auftrags – drei gewöhnliche NovaLang-Functions (`Abs`, `Max`, `Min`), keine Compiler-Intrinsics. `toolchain/stdlib/tests/MathUser.nova` beweist den vollen Rundweg: importiert "Math" nur per blossem Namen und bekommt beim Laden die echten, tatsächlichen Adressen von Abs/Max/Min aufgelöst.
- `novalang/compiler/`: neuer Compiler-Flag `novac --library` – eine Bibliothek bekommt andere feste CODE-/DATA-/RODATA-Adressen als ein normales Programm (`NC_LIB_*_VADDR` in `codegen_x86.h`). Ohne diesen Flag würde jede mit novac compilierte Bibliothek IMMER mit dem Code/den Daten des importierenden Programms kollidieren, da der Compiler kein Rebasing kennt und jedes Programm dieselben festen Adressen nutzt – ein echter, beim ersten Versuch mit einer realen Bibliothek gefundener Architekturfehler (`NEF_LOAD_ERR_LIBRARY_OVERLAP`).
- Neuer Compiler-Flag `novac --symbols <datei>`: schreibt die absolute Adresse jeder Function – Voraussetzung, um eine Bibliothek mit mehreren Functions zu einer NEF-EXPORTS-Tabelle zu verpacken.
- `Math.nlm` wird bei jedem Boot echt unter `/System/Libraries/NovaLang/Math.nlm` installiert (dauerhaft, kein Testartefakt).

## Unveröffentlicht - NovaLang Standard Library (Phase 7: Dokumentation + verbindliche Regel)

### Hinzugefügt

- `toolchain/stdlib/README.md`: ausführliche Dokumentation (Architektur, Verzeichnisstruktur, Kompilierungsprozess, Abhängigkeitsverwaltung, bekannte Grenzen, Testverfahren, Fehlerbehandlung).
- `AGENTS.md` (neu angelegt): verbindliche Regel, dass die NovaLang Standard Library ein permanenter Bestandteil von NovaOS ist und ihre Quelldateien nie durch generierte Implementierungen überschrieben werden dürfen – gilt für alle zukünftigen Entwickler und KI-Agenten.

## Unveröffentlicht - NovaLang Standard Library (Phase 8: Integrationstest mit echter Quelländerung)

### Geändert

- `toolchain/stdlib/src/Math/Math.nova`: `Abs()` um eine redundante zweite Prüfung ergänzt (Verhalten unverändert, aber echte neue Code-Bytes) – Teil eines echten Integrationstests, kein funktionaler Bugfix.

### Bewiesen

- Nach der Quelländerung verschoben sich die echten, per `novac --symbols` ermittelten Adressen von `Max`/`Min` (da Functions sequentiell emittiert werden und `Abs` jetzt länger ist). Ein kompletter Neubau (Debug+Release) und Neustart bestätigt, dass der Kernel exakt diese neuen Adressen auflöst – mit der alten Bibliothek wäre dieser Vergleich fehlgeschlagen. Ein zweiter Neustart desselben Release-Images (ohne erneuten Build) bestätigt zusätzlich, dass die installierte Bibliothek auf dem persistenten NovaFS-Abbild über Boot-Vorgänge hinweg erhalten bleibt.

## Unveröffentlicht - NovaLang Standard Library (Phase 6: automatisiertes, inkrementelles Build-System)

### Hinzugefügt

- `scripts/build-stdlib.ps1`: erfasst automatisch jede `toolchain/stdlib/src/<Name>/<Name>.nova`, erkennt per Quell-Hash, ob eine Neukompilierung nötig ist (unveränderte Bibliotheken werden übersprungen), compiliert/verpackt sie bei Bedarf (`novac --library` → EXPORTS-Tabelle automatisch aus der Symboldatei abgeleitet → `nef link --flags lib`) und bricht bei einem Kompilierungsfehler mit einer klaren Meldung ab (verifiziert: ein absichtlich kaputtes Testprogramm ließ den Build sauber scheitern statt eine veraltete Bibliothek weiterzuverwenden).
- Neu in `scripts/build-novaos.ps1` eingebunden (läuft vor dem Kernel-Compile).
- `kernel/newkernel/stdlib_blobs.generated.c`/`.h`: automatisch erzeugtes Modul mit den Bibliotheks-Bytes – klar als generiert markiert, bei jedem Build neu geschrieben, strikt getrennt von den manuell gepflegten `.nova`-Quelldateien (wie von der `AGENTS.md`-Regel gefordert). Der vorher in `kmain.c` hand-eingebettete Byte-Array ist dadurch vollständig entfernt.

## Unveröffentlicht - NovaLang Standard Library (Phase 5: Signaturpflicht)

### Hinzugefügt

- `scripts/build-stdlib.ps1` signiert jetzt jede gebaute Bibliothek echt (HMAC-SHA-256, `nef sign`/`nef verify` als eigene, fehlerabbrechende Build-Schritte).
- `kernel/newkernel/nef_loader.c`: eine per blossem Namen (automatisches Auffinden) referenzierte Bibliothek muss jetzt gültig signiert sein, sonst lehnt der Loader sie mit einem neuen Fehlercode ab. Ein expliziter absoluter Pfad bleibt unberührt. Dabei eine echte Sicherheitslücke im Bibliotheks-Cache gefunden und geschlossen: eine zuerst unsigniert per Pfad geladene Bibliothek hätte bei einem späteren Zugriff per Namen die Prüfung über einen Cache-Treffer umgehen können.
- `tools/nef/nef_main.c`: `nef sign`/`nef verify` waren bereits vollständig implementiert – nur die veraltete `--help`-Ausgabe ("noch nicht implementiert") wurde korrigiert.
- Neue Negativ-Probe beweist, dass eine unsignierte Testbibliothek unter dem Standardverzeichnis zuverlässig abgelehnt wird.

Teil eines mehrphasigen Auftrags "NovaLang Standard Library" (Ziel: eine aus echten `.nova`-Quelldateien bestehende, dauerhaft auf NovaFS installierte Standardbibliothek) – nur noch Phase 3 (NovaLang-Quellcode-Import-Syntax) offen.

## Unveröffentlicht - Bootoptimierung (Phase 1: Timer/Scheduler-Race-Fix)

### Behoben

- Echtes Race Condition in `scheduler_self_test()` (kernel/newkernel/scheduler.c): der Selbsttest setzte `scheduler_enabled=1` und manipulierte Scheduler-Globals (`scheduler_current_thread`/`thread_running_on`/`scheduler_contexts`) ohne Interrupt-Sperre, während bereits echte PIT-IRQ0-Timer-Ticks aktiv waren. Traf ein realer Tick in dieses wenige Mikrosekunden lange Fenster, verdrängte `scheduler_on_tick()` den Boot-Thread dauerhaft in `scheduler_thread1`/`scheduler_thread2` – ohne Absturz, aber mit sporadischem, teils dauerhaftem Hängenbleiben kurz nach der Timer-/Interrupt-Initialisierung (beobachtet: 1 vollständiger Boot-Hänger unter ~8 Testläufen mit unverändertem Code).
- Fix: `sync_spin_lock_irqsave()`/`sync_spin_unlock_irqrestore()` um die gesamte kritische Sektion gelegt. Verifiziert mit 7 aufeinanderfolgenden, vollständig erfolgreichen Boots (0 Fehler, konsistente Boot-Zeit ~5,6–6,6s laut kernelinternem TSC-Zeitstempel).

## Unveröffentlicht - Bootoptimierung (Phase 2: Debug/Release-Buildsystem)

### Hinzugefügt

- `scripts/build-novaos.ps1`: erstes automatisiertes Build-Skript für `kernel/newkernel/` (223 .c + 3 .asm-Dateien) – vorher existierte dafür kein Skript, nur manuelle Einzeldatei-Compiles. Unterstützt `-Config Debug|Release|Both` (Standard: Both), getrennte Ausgabebäume `build/Debug/{Bootloader,Kernel,System,Symbols,Bootimages}` und `build/Release/{Bootloader,Kernel,System,Bootimages}`.
- Debug: `-O2 -g` (unverändertes Verhalten + echte Debugsymbole in `Symbols/kernel_debug.elf32`).
- Release: `-Os` (nicht `-O3` – siehe Behoben unten) + `-DNOVA_RELEASE=1`. Ergebnis: Kernel-Binärgröße 603.620 Bytes vs. Debugs 750.752 Bytes (~20 % kleiner).

### Behoben

- `-O3` für Release verworfen: blies den Kernel auf 1.158.476 Bytes auf – über dem festen 1-MiB-NKI-Limit. Durch `-Os` ersetzt.
- Echter 64-Bit-Divisions-Bug in `nef_loader.c` (5 Stellen, `secs[i].vsize`/`file_size`): bei `-O2`/`-O3` durch Compiler-Zufall wegoptimiert, bei `-Os` aber ein nicht linkbarer `__udivmoddi4`-Aufruf (keine libgcc im Freestanding-Build). Fix: neue Funktion `vsize_to_pages32()` – prüft `vsize <= UINT32_MAX` explizit (lehnt sonst mit `NEF_LOAD_ERR_IMAGE_TOO_LARGE` ab) und führt die Division dann in 32 Bit aus.

### Verifikation

- 6 vollständige Boots (Debug ×3, Release ×3), alle 0 Fehler, `NOVA_KERNEL_READY` erreicht. Debug/Release besitzen aktuell identische Funktionalität (wie vom Auftrag gefordert) – reduzierte Logausgaben und verschobene Selbsttests folgen erst mit der Test-Klassifizierung und Nova Background Diagnostics.

## Unveröffentlicht - Bootoptimierung (Phase 3: Test-Klassifizierung)

### Hinzugefügt

- `docs/kernel/BOOT_TEST_CLASSIFICATION.md` + `BOOT_TEST_CLASSIFICATION_FULL.tsv`: alle 319 Boot-Selbsttests in `kmain.c` nach Kategorie A (Boot Critical, 67), B (Deferred, 217) und C (Development Only, 35) eingeordnet – per echter Abhängigkeitsanalyse (grep auf reale Produktionsverwender außerhalb der eigenen Datei/`kmain.c`), nicht nach Namensmuster. Grundlage für die kommende Nova Background Diagnostics und zentrale Test-Registry.

## Unveröffentlicht - Bootoptimierung (Phase 4: Nova Background Diagnostics + Test-Registry)

### Hinzugefügt

- `kernel/newkernel/testreg.c/.h`: zentrale Test-Registry (REGISTERED/PENDING/RUNNING/PASSED/FAILED/TIMEOUT/SKIPPED/CANCELLED, Abhängigkeiten, Priorität, Timeout, Ressourcen-/Sicherheitsflags).
- `kernel/newkernel/nbd.c/.h`: Nova Background Diagnostics – eigener, niedrig priorisierter Scheduler-Thread (QOS_CLASS_IDLE), startet in Release automatisch am echten Desktop-Ready-Zustand, berücksichtigt Benutzeraktivität (neues `input_idle_ticks()`) und ein echtes Speicherbudget.
- `NOVA_DEFER_B`-Makro in `kmain.c`: in Debug identisch zum bisherigen Inline-Selbsttest, in Release nur Registrierung für spätere Hintergrundausführung. 18 reale Kategorie-B-Selbsttests migriert.

### Behoben

- Echter Pufferüberlauf in `threadmgr.c`: `thread_task_ids[]` war mit `THREAD_CAPACITY` (8) dimensioniert, aber mit der echten Scheduler-Slot-Nummer (bis 40) indiziert – nur NBDs sehr später Thread-Start deckte das auf.
- Echtes Ressourcen-Leck in `thread_manager_self_test()`: ein testweise angelegter dynamischer Thread wurde nie wieder freigegeben und belegte dauerhaft einen von nur 8 Thread-/Task-Tabellenplätzen. Neue Funktion `thread_release()` behebt es.
- 6 von 24 zunächst migrierten Tests real als nicht sicher verschiebbar identifiziert (z. B. `Resource Accounting Selftest`: `reconomy.c` verschmutzt real denselben Zustand) und wieder auf Inline-Ausführung zurückgesetzt – entspricht der im Auftrag selbst verlangten Sicherheitsgrenze.

### Verifikation

- Debug und Release jeweils 0 Fehler, `NOVA_KERNEL_READY`. Release zusätzlich: `Nova Background Diagnostics gestartet` (echter Thread-Start-Beweis), keine Testfehlschläge im Hintergrund mehr.

## Unveröffentlicht - Bootoptimierung (Phase 5: Boot Performance Profiler)

### Hinzugefügt

- `kernel/newkernel/bootprof.c/.h`: strukturierte Boot-Zeitmessung über 16 Phasen (Bootloader-Start bis Abschluss der Hintergrunddiagnostik), in Debug und Release verfügbar. Neue Funktion `serial_elapsed_ms()` (serial.c) macht die ohnehin laufende TSC-Kalibrierung für den Profiler nutzbar – keine zusätzliche Bootverzögerung durch die Messung selbst.
- "Abschluss der Hintergrunddiagnostik" wird real von `nbd.c` markiert, sobald der erste vollständige Testdurchlauf fertig ist – kein künstliches Warten.

### Hinweis

- `Bootloader-Start` ist architekturell nicht messbar (UEFI-Bootloader läuft vor `kmain()`, kein Zeitstempel-Handoff) und wird im Report ehrlich als "nicht gemessen" ausgewiesen statt mit einem erfundenen Wert aufgefüllt.
- Verifikation: Debug 0 Fehler (14/16 Phasen gemessen, NBD startet dort nicht), Release 0 Fehler (alle 16 Phasen echt gemessen).

## Unveröffentlicht - Bootoptimierung (Abschluss)

Vollständiger technischer Abschlussbericht: `docs/kernel/BOOTOPTIMIZATION_REPORT.md`. Deckt Ursachenanalyse, alle Korrekturen, geänderte/neue Dateien, Build-Konfigurationen, Test-Klassifizierung, gemessene Boot-Zeiten (Debug/Release) und verbleibende technische Einschränkungen (inkl. explizit nicht durchgeführter Hardwaretests) ab. Damit ist der Bootoptimierungs-Auftrag ("NovaOS – Bootoptimierung, Timer-Interrupt und Debug-/Release-Buildsystem") vollständig umgesetzt.

## 0.1.0 - Architekturphase

### Hinzugefügt

- Grundvision von Nova OS
- Architecture-First-Prinzip
- Repository-Struktur
- Band-Struktur für Dokumentation
- Bootloader-Konzept
- Kernel-Entry-Konzept
- Nova Graphics Engine Konzept
- Adaptive View Engine Konzept
- Nova Design Authority
- RFC-System