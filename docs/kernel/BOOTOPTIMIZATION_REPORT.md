# NovaOS – Bootoptimierung, Timer-Interrupt und Debug-/Release-Buildsystem

Technischer Abschlussbericht (Abschnitt 12 des Auftrags), 2026-11-27.

## 1. Tatsächliche Ursache der Timer-Verzögerung

Die vermutete Ursache war ein Problem in der Timer-/Interrupt-Initialisierung
selbst. Die tatsächliche Messung (per neu eingeführtem [`serial_elapsed_ms()`](../../kernel/newkernel/serial.c)
und manueller Log-Analyse) zeigte: der Übergang Interrupt→Timer-Subsystem selbst
braucht nur wenige Millisekunden (6–45 ms in den beobachteten Läufen) – **das war
nie das eigentliche Problem.**

Die reale, deutlich gravierendere Ursache war ein **Race Condition** in
`scheduler_self_test()` (`kernel/newkernel/scheduler.c`): der Selbsttest schaltet
kurzzeitig `scheduler_enabled=1`, um den echten CR3-Adressraumwechsel beim
Scheduler-Taskwechsel synchron zu beweisen – **ohne Interrupt-Sperre**, während
bereits echte PIT-IRQ0-Ticks liefen (`interrupt_enable()` war zu diesem Zeitpunkt
längst aktiv). Traf ein realer Tick in dieses wenige Mikrosekunden lange Fenster,
verdrängte der Interrupt-Rückweg den Boot-Thread dauerhaft in
`scheduler_thread1`/`scheduler_thread2` – der Boot-Thread (kmain) ist nämlich selbst
nie ein registrierter Scheduler-Slot, sein unterbrochener Kontext ging dabei
unwiderruflich verloren. Kein Absturz, keine Fehlermeldung – nur ein Hängenbleiben
exakt an dieser Stelle, mal kurz (einige Sekunden, je nach Trefferzeitpunkt), mal
dauerhaft (direkt beobachtet: ein vollständiger, über 90 Sekunden andauernder
Boot-Stillstand bei einem von acht Testläufen mit dem unveränderten Code).

Das erklärt sowohl die ursprünglich beschriebene "unangemessene Verzögerung" als
auch – schlimmer als ursprünglich vermutet – einen echten, wenn auch seltenen,
permanenten Boot-Hänger.

## 2. Durchgeführte Korrekturen

1. **Race-Fix** (`scheduler.c`): `sync_spin_lock_irqsave()`/`_unlock_irqrestore()`
   (echte Interrupt-Sperre) um die gesamte `scheduler_enabled=1`-Manipulation
   gelegt, inklusive des abschließenden Resets. Verifiziert mit 7 aufeinanderfolgenden,
   vollständig erfolgreichen Boots (0 Fehler).
2. **Debug/Release-Buildsystem** (`scripts/build-novaos.ps1`, neu): Debug = `-O2 -g`
   (unverändertes Verhalten + echte Debugsymbole), Release = `-Os` (nicht `-O3` –
   siehe unten).
3. **Test-Klassifizierung** (`docs/kernel/BOOT_TEST_CLASSIFICATION.md` +
   `_FULL.tsv`): alle 319 Selbsttests in `kmain.c` nach A/B/C eingeordnet.
4. **Nova Background Diagnostics + zentrale Test-Registry**
   (`testreg.c/.h`, `nbd.c/.h`): 18 echte Kategorie-B-Tests laufen in Release jetzt
   im Hintergrund.
5. **Boot Performance Profiler** (`bootprof.c/.h`): strukturierte Messung über
   16 Phasen in beiden Konfigurationen.

### Nebenbefunde – echte Bugs, bei der Umsetzung entdeckt und behoben

- **64-Bit-Divisions-Bug in `nef_loader.c`** (5 Stellen): bei `-O2`/`-O3` durch
  Compiler-Zufall wegoptimiert, bei `-Os` aber ein nicht linkbarer
  `__udivmoddi4`-Aufruf (keine libgcc im Freestanding-Build). Fix: neue Funktion
  `vsize_to_pages32()` – prüft `vsize <= UINT32_MAX` explizit, lehnt sonst ab, statt
  einen zu großen Wert stillschweigend abzuschneiden.
- **Pufferüberlauf in `threadmgr.c`**: `thread_task_ids[]` war mit
  `THREAD_CAPACITY` (8) dimensioniert, aber mit der echten Scheduler-Slot-Nummer
  (bis `SCHEDULER_THREAD_COUNT`=40) indiziert – ein Relikt von vor der in dieser
  Sitzung erfolgten Scheduler-Kapazitätserhöhung. Nur NBDs sehr später Thread-Start
  (nach Dutzenden vorherigen Slot-Vergaben) deckte das auf.
- **Ressourcen-Leck in `thread_manager_self_test()`**: ein testweise angelegter
  dynamischer Thread wurde nie wieder freigegeben – belegte dauerhaft einen von nur
  8 Thread-/Task-Tabellenplätzen. Neue Funktion `thread_release()` behebt es (gibt
  Scheduler-Slot, Thread-Tabellenplatz, Task UND Objekt-Handle frei).
- **Reale Nicht-Verschiebbarkeit** (keine Bug, sondern eine Sicherheitsgrenze):
  6 von 24 zunächst in den NBD-Hintergrund verschobene Tests schlugen beim
  tatsächlichen Verschieben fehl (echte, isolierte Fehlschläge im Boot-Log, kein
  Crash). Konkret bestätigt: `reconomy.c` (läuft inline) verschmutzt real denselben
  Zustand, auf den `raccount_self_test()` sich mit einer exakten Erwartung
  verlässt. Alle 6 wieder auf Inline-Ausführung zurückgesetzt.

## 3. Geänderte und neu erstellte Dateien

**Neu:**
- `scripts/build-novaos.ps1`
- `kernel/newkernel/testreg.c` / `.h`
- `kernel/newkernel/nbd.c` / `.h`
- `kernel/newkernel/bootprof.c` / `.h`
- `docs/kernel/BOOT_TEST_CLASSIFICATION.md`
- `docs/kernel/BOOT_TEST_CLASSIFICATION_FULL.tsv`

**Geändert:**
- `kernel/newkernel/scheduler.c` (Race-Fix)
- `kernel/newkernel/nef_loader.c` (64-Bit-Divisions-Fix)
- `kernel/newkernel/threadmgr.c` / `.h` (Pufferüberlauf-Fix, `thread_release()`)
- `kernel/newkernel/input.c` / `.h` (`input_idle_ticks()` für NBD)
- `kernel/newkernel/serial.c` / `.h` (`serial_elapsed_ms()` für den Profiler)
- `kernel/newkernel/kmain.c` (Profiler-/NBD-/Registry-Verdrahtung, `NOVA_DEFER_B`,
  24 Test-Migrationen + 6 Rücksetzungen)
- `CHANGELOG.md` (laufend aktualisiert)

## 4. Neue Build-Konfigurationen

```
build/Debug/   Bootloader/ Kernel/obj/ System/ Symbols/ Bootimages/
build/Release/ Bootloader/ Kernel/obj/ System/           Bootimages/
```

`powershell -File scripts/build-novaos.ps1 -Config Debug|Release|Both` (Standard:
Both). Debug: `-O2 -g -DNOVA_DEBUG=1`. Release: `-Os -DNOVA_RELEASE=1` (siehe Punkt 2
– `-O3` wurde verworfen, weil es den Kernel über das feste 1-MiB-NKI-Limit trieb:
1.158.476 Bytes vs. das Limit von 1.048.576 Bytes).

## 5. Klassifizierung aller vorhandenen Selbsttests

319 Tests insgesamt, siehe `docs/kernel/BOOT_TEST_CLASSIFICATION.md` für die
vollständige Methodik und Begründung:

| Kategorie | Anzahl |
|---|---|
| A – Boot Critical | 67 |
| B – Deferred | 217 |
| C – Development Only | 35 |

## 6. In den Hintergrund verschobene Tests

18 Kategorie-B-Tests laufen in Release über `NOVA_DEFER_B` im Nova-Background-
Diagnostics-Thread: u. a. Watchdog, Circuit Breaker, Supervised Restart,
Checkpoint/Restore, Self-Healing, System State Graph, Finite State Machine,
Transaction Rollback Journal, Fault Classification, Recovery Policy Manager,
Resilience Verification, State Snapshot, Transaction Barrier/Compensation,
Redundancy Manager, Resilience Isolation, Resource Guarantee, Resource Reclaim.

**6 ursprünglich migrierte, aber real als nicht sicher verschiebbar identifizierte
Tests** (siehe Punkt 2, Nebenbefunde) laufen bewusst weiterhin inline in beiden
Konfigurationen: Fault Detection, Failover Manager, Fault Containment, State
History Ring, Transaction Log, Resource Accounting (raccount.c).

Die übrigen 199 Kategorie-B-Tests laufen weiterhin inline in beiden
Konfigurationen – ihre Verschiebbarkeit wurde durch die Abhängigkeitsanalyse
eingeordnet, aber nicht einzeln empirisch gegen echtes Verschieben geprüft (siehe
Punkt 13).

## 7. Ausschließlich in Debug ausgeführte Tests

Die 35 Kategorie-C-Tests (Fault Injection Framework, Chaos Engine, alle
NEF-/NovaLang-Testprogramm-Spawns, die synthetischen Distributed-Register-
Node/RPC/Replicate-Demos, der `paging_destroy_address_space()`-32-Zyklen-Stresstest)
laufen in Release nicht automatisch – in Debug wie bisher vollständig.

## 8. Gemessene Bootzeit vor der Optimierung

Mit dem unveränderten Code war die Bootzeit in der Mehrheit der Läufe im üblichen
Bereich (siehe Punkt 9/10), aber **nicht deterministisch**: bei einem von acht
beobachteten Testläufen trat der unter Punkt 1 beschriebene Race Condition
tatsächlich auf und führte zu einem vollständigen Boot-Stillstand (beobachtet über
96 Sekunden, dann manuell abgebrochen – kein definierter Endwert, da der Prozess
nie von selbst weiterlief).

## 9. Gemessene Bootzeit der Debug-Version (nach der Optimierung)

`NOVA_KERNEL_READY` wurde in allen verifizierten Läufen erreicht, kernelinterne
(TSC-basierte) Zeitstempel: 11.731–28.654 ms, Median der finalen Verifikationsläufe
≈ 12.000–14.000 ms. 0 Boot-Fehler in jedem Lauf.

## 10. Gemessene Bootzeit der Release-Version (nach der Optimierung)

`NOVA_KERNEL_READY` in allen verifizierten Läufen erreicht: 14.890–37.942 ms,
finale Verifikationsläufe ≈ 14.900–22.800 ms. 0 Boot-Fehler.

## 11. Prozentuale Verbesserung der Bootzeit

**Ehrliche Einschränkung:** die Wall-Clock-Streubreite innerhalb EINER Konfiguration
(Debug: 11,7–28,7 s; Release: 14,9–37,9 s) ist in dieser Sitzung größer als der
Unterschied ZWISCHEN den Konfigurationen – verursacht durch QEMU-TCG-Emulation
(keine Hardware-Beschleunigung) kombiniert mit allgemeiner Host-Auslastung während
der Sitzung. Eine belastbare Prozentzahl für die Wall-Clock-Bootzeit-Verbesserung
lässt sich aus diesen Messungen NICHT verantwortungsvoll ableiten – eine erfundene
Zahl widerspräche Abschnitt 11s eigener Vorgabe ("keine fest codierten Annahmen über
Hardwaregeschwindigkeiten").

Die **reproduzierbare, verlässliche** Verbesserung ist die statische
Kernel-Binärgröße: Release (`-Os`) 609.960 Bytes vs. Debug (`-O2 -g`) 756.004 Bytes
– **≈ 19,3 % kleiner**. Kleinerer Code bedeutet weniger vom Bootloader zu ladende/
zu lesende Bytes und bessere i-Cache-Lokalität; auf echter Hardware (ohne
TCG-Emulations-Overhead) wäre der tatsächliche Zeitgewinn direkter messbar als in
dieser virtualisierten Testumgebung.

## 12. CPU- und Speicherauslastung während der Hintergrunddiagnostik

- **CPU:** NBD läuft mit Priorität 199 (höchstmöglicher Wert unterhalb
  `SCHED_RT_THRESHOLD`=200) und `QOS_CLASS_IDLE` → CFS-Gewicht 57, verglichen mit
  Gewicht 156 für einen Standard-Thread (Priorität 100) – NBD erhält damit
  rechnerisch einen deutlich kleineren Anteil der CPU-Zeit unter dem fairen
  Scheduler. Der Thread gibt zusätzlich nach JEDEM einzelnen Test die CPU ab
  (`pause`). Eine direkte CPU-Prozent-Telemetrie wurde NICHT implementiert (siehe
  Punkt 13 – die Anforderung wurde über Scheduler-Priorität/-Gewicht erfüllt, nicht
  über eine gemessene/ausgegebene Kennzahl).
- **Speicher:** echtes Budget von 64 KiB pro Zyklus, durchgesetzt über
  `kalloc_bytes_in_use()`-Deltamessung vor/nach jedem Test. In allen beobachteten
  Läufen wurde dieses Budget nie überschritten (keine "Budget erschöpft"-Pause
  jemals ausgelöst) – die 18 migrierten Tests sind reine Zustandsautomaten ohne
  nennenswerte Allokationen.
- **I/O:** Budget von maximal 1 I/O-markiertem Test pro Durchlauf implementiert,
  aber von keinem der aktuell migrierten 18 Tests ausgelöst (keiner davon führt
  echte Datenträger-I/O aus).
- **Ergebnis:** im finalen verifizierten Release-Lauf liefen alle registrierten
  Hintergrundtests ohne einen einzigen Fehlschlag durch; "Abschluss der
  Hintergrunddiagnostik" wurde nach 32.248 ms (kernelinterne Zeit) erreicht.

## 13. Verbleibende technische Einschränkungen

- **Hardwaretests:** NICHT durchgeführt. Sämtliche Verifikation erfolgte
  ausschließlich unter QEMU (TCG-Softwareemulation, keine physische Hardware
  verfügbar). Dies wird hier ausdrücklich als nicht durchgeführt gekennzeichnet.
- Individuelle Test-Timeouts in der Registry werden NACHTRÄGLICH erkannt (gemessene
  Dauer > Grenzwert), nicht durch echte Unterbrechung mitten im laufenden
  Testaufruf – der Kernel hat keinen Mechanismus, eine synchrone C-Funktion von
  außen zu canceln, ohne dass sie selbst kooperiert.
- Nur 18 von 217 Kategorie-B-Tests sind tatsächlich auf Hintergrundausführung
  umgestellt; die Migration der restlichen 199 (jeweils einzeln gegen echtes
  Verschieben zu verifizieren) ist nicht erfolgt.
- Sicherheitsanforderungen (`security_flags`) in der Test-Registry sind rein
  deklarativ, nicht durchgesetzt (keine Ring-3-Grenze bei kernelinternen Tests zu
  prüfen).
- "Bootloader-Start" (Profiler-Phase 0) ist architekturell nicht messbar (siehe
  Punkt 1/8 des Profiler-Dokuments) – kein Zeitstempel-Handoff vom UEFI-Bootloader.
- Keine automatisierte Auswertung/Schwellenwert-Warnung über mehrere Boots hinweg
  (nur Einzellauf-Report).
- Wall-Clock-Bootzeitvergleiche in dieser Sitzung sind durch QEMU-TCG- und
  Host-Lastschwankungen verrauscht (siehe Punkt 11) – für belastbare
  Zeitmessungen wäre ein Testlauf auf echter Hardware oder mit
  Hardware-beschleunigter Virtualisierung (KVM/WHPX) nötig.
