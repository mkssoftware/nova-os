# NovaOS Boot-Test-Klassifizierung

Abschnitt 4 des Bootoptimierungs-Auftrags ("NovaOS – Bootoptimierung, Timer-Interrupt
und Debug-/Release-Buildsystem", 2026-11-27). Ordnet alle 319 `report(...)`-Aufrufe in
`kernel/newkernel/kmain.c` einer Kategorie zu:

- **A – Boot Critical**: zwingend vor weiterer Initialisierung nötig. Läuft in BEIDEN
  Build-Konfigurationen während des Boots.
- **B – Deferred**: nicht zwingend für den Systemstart. Läuft in Debug weiterhin beim
  Boot, wird in Release in die Nova Background Diagnostics (Abschnitt 5) verschoben.
- **C – Development Only**: Entwicklungs-/Demonstrationscode (synthetische Tests,
  Testprogramm-Spawns, Stress-/Chaos-Simulation). Läuft in Release nicht automatisch.

## Methodik

Die Zuordnung erfolgt NICHT nach Namensmuster, sondern nach echter Abhängigkeitsanalyse:
für jedes Subsystem wurde per `grep` geprüft, ob seine Funktionen von ANDEREM
Produktionscode außerhalb der eigenen Datei und außerhalb von `kmain.c` selbst
aufgerufen werden (echte Verdrahtung) oder ob das Subsystem nur sich selbst testet
(eigenständiger "Vision-/Architektur"-Baustein ohne Produktionsverwender, siehe die
zahlreichen bereits in früheren Sitzungen dokumentierten "verdrahtet, aber noch nicht
produktiv genutzt"-Fälle). Letztere sind echte, funktionierende Module – keine Dummies –
aber ihr Ausfall würde den Weg zu einem funktionsfähigen Desktop nicht blockieren.

Objektiver Anker: die bestehende `boot_phase.h`-Phaseneinteilung
(`BOOT_PHASE_KERNEL_ENTRY` … `BOOT_PHASE_SYSTEM_READY`) sowie die Tatsache, dass
`NOVA_KERNEL_READY` explizit nur bei `ushell_ok && shell_ok && ring3_ok` ausgegeben wird
(kmain.c, Zeile ~2995) – alles, was zu diesen drei Flags beiträgt, ist per Definition A.

## Kategorie A – Boot Critical

| Test | Begründung |
|---|---|
| Serial Logging (SMP-sicher) Selftest | Ohne funktionierendes Logging ist kein FEHLGESCHLAGEN später sichtbar – meta-kritisch |
| Logging Selftest | s.o. |
| Global State Bootstrap Selftest | Grundlage, von der viele spätere Initialisierungen abhängen |
| Transaction Bootstrap Selftest | s.o., Absturzsicherheit für alles Folgende |
| Panic Manager Selftest | Muss funktionieren, bevor irgendetwas Riskantes läuft |
| Crash Dump Selftest | s.o. |
| BIP Parse | Ohne Boot-Info-Block kein Framebuffer/keine weiteren Firmware-Daten |
| Code Integrity (NKI Signatur) | Sicherheitskritische Boot-Integritätsprüfung |
| Framebuffer Initialize | Grundlage jeder Grafikausgabe |
| Display Manager Selftest | s.o. |
| Surface Manager Selftest | Grundlage für jedes Fenster/jede Oberfläche |
| Window Manager Selftest | s.o. |
| Compositor Selftest | Grundlage der gesamten Desktop-Darstellung |
| Desktop Show | Erster sichtbarer Frame (Desktop-First-Prinzip) |
| Physical Memory Manager Initialize/Selftest | Harte Abhängigkeit praktisch aller weiteren Subsysteme |
| Heap Selftest | s.o. |
| Paging Initialize/Selftest | s.o. |
| General Kernel Allocator (kalloc) Selftest | Echter, breit genutzter Allocator (u.a. nef_loader.c) |
| Object Manager Selftest | object_release() wird real von process.c beim Prozess-Reap aufgerufen |
| Handle Manager Selftest | Von Object Manager genutzt (Handle-Lebenszyklus der Prozesse) |
| Process Manager Selftest | Der reale Prozess-Lebenszyklus (process.c) – zentral für alles Weitere |
| Interrupt Subsystem Selftest | Grundlage von Timer/Scheduler/allem Interrupt-Getriebenen |
| Timer Subsystem Selftest | s.o. (Gegenstand des Race-Fixes aus Abschnitt 2) |
| Input System Selftest | Reale Tastatur/Maus-Dekodierung (IRQ1/IRQ12) |
| Time Subsystem Selftest | time_get_monotonic_ticks/resilience_tick-Basis, breit genutzt |
| IPC Queue Selftest | scheduler_thread1/2 nutzen ipc_send/ipc_receive real |
| IPC Endpoint Manager Selftest | ipc_endpoint_create/_release_owner real von process.c genutzt (Reaper) |
| NVMe Controller Selftest | Realer Speichercontroller-Pfad zu NovaFS |
| AHCI Storage Selftest | s.o. |
| GPT Partition Scanner Selftest | s.o., findet die reale NovaFS-Partition |
| NovaFS Superblock+Bitmap Selftest | Reale Root-Dateisystem-Mount-Kette |
| NovaFS B+-Tree Kern Selftest | s.o. |
| NovaFS Pfadauflösung Selftest | s.o. |
| NovaFS Verzeichnislistung Selftest | s.o. |
| NovaFS Extent/Read Selftest | s.o. |
| NovaFS Journal+Write Selftest | s.o. |
| NovaFS Objekt-Lifecycle Selftest | s.o. |
| Scheduler Frame Selftest | Beweist den echten CR3-Taskwechsel (Gegenstand des Race-Fixes) |
| Fair Scheduler (CFS) Selftest | Hat seit dieser Sitzung reale Produktionsverwender (scheduler_admit_slot) |
| QoS Scheduler Selftest | Admission-Control, von scheduler_admit_slot genutzt |
| Scheduler-Threads 1/2 im Fair-Scheduler (CFS) eingetragen | Reale Verdrahtung dieser Sitzung |
| Capability Core Selftest | Kanonische Rechte-Prüf-Engine, von uobj_create() real genutzt |
| Unified Object API Selftest | s.o. (nutzt cap_core_create() intern) |
| Capability Framework Selftest | Baut auf Capability Core auf, real genutzt |
| CAP-Integration Selftest | s.o. |
| Security Capability Manager Selftest | security_check() gatet real Syscalls/Prozessrechte |
| VFS-Syscall-Layer Selftest | Realer Syscall-Pfad, bewiesen durch hello_vfs.nef |
| Exception Manager Selftest | exc_build_record()/kernel_panic() real von interrupt_dispatch_c aufgerufen |
| System Call Interface Selftest | Der reale Dispatch-Mechanismus für JEDEN Syscall |
| Self-Protection Selftest | selfprot_threat() real vom Exception-Pfad in interrupt.c aufgerufen |
| Synchronisation Bootstrap Selftest | Spinlock-Primitive werden kernelweit verwendet (serial.c, capreg.c, kalloc.c, …) |
| Task Manager Selftest | threadmgr.c (Compositor/Input/Desktop-Shell-Threads) baut darauf auf |
| Task Deadline Manager Selftest | task_deadline_poll() wird unbedingt auf JEDEM Timer-Tick aufgerufen |
| Thread Manager Initialize/Selftest | Reale Threads (Compositor/Input/Desktop-Shell) brauchen diese Infrastruktur |
| Compositor Thread Start | Der laufende Display-Server selbst |
| Input Thread Start | Drained die IRQ1/IRQ12-Ringpuffer |
| Desktop Shell Selftest/Show/Thread Start | Taskbar/Icons/Startmenü – der eigentliche Desktop |
| Ring-3-Bootstrap (GDT/TSS/User-Pages) Initialize/Selftest | Voraussetzung für JEDEN Ring-3-Prozess |
| NEF Loader Selftest | Voraussetzung, um überhaupt ein Programm zu laden |
| Userspace-Shell Prozesse Initialize/Selftest | Gatet `NOVA_KERNEL_READY` direkt (`ushell_ok`) |

*(67 Einträge in dieser Kategorie; vollständige Liste inkl. Zeilennummer in
`docs/kernel/BOOT_TEST_CLASSIFICATION_FULL.tsv`, Spalte "A".)*

## Kategorie B – Deferred

Der weit überwiegende Teil der 319 Prüfungen fällt hierunter: echte, funktionierende,
eigenständig getestete Module aus der "Master-Architektur-Spezifikation"
(Resilience-/Autonomy-/Transaction-/Verification-Ökosystem, erweiterte
IPC-/Treiber-/Grafik-Frameworks, Observability-Stack), die per `grep`-Prüfung
NACHWEISLICH von keinem anderen Produktionscode außerhalb ihrer eigenen Datei und
außerhalb von `kmain.c` aufgerufen werden. Beispiele (nicht erschöpfend, Muster gilt für
die gesamte Gruppe):

- Alle "Resilience"-Ökosystem-Module: Watchdog, Circuit Breaker, Fault Detection,
  Supervised Restart, Resource Accounting, Failover Manager, Fault Containment,
  Checkpoint/Restore, Self-Healing, System State Graph, Finite State Machine,
  Transaction Rollback Journal, Fault Classification, Recovery Policy Manager,
  Resilience Verification, State Snapshot/History/Reconciliation, Transaction
  Log/Barrier/Compensation, Redundancy Manager, Resilience Isolation.
- Alle "Autonomy/Adaptive-X"-Module: Autonomy Manager/Constraint Engine/Policy
  Manager, Adaptive Scheduler/Feedback Loop/Prediction/Cache/Power/Prefetch/
  Preload/Storage/Network Manager, Policy Learning Engine, Prediction Error
  Tracker, Self-Optimization/-Configuration/-Diagnosis.
- Alle "State/Transaction"-Verwaltungsmodule: State Manager/Versioning/Actual/
  Desired/Global Store, Transaction Manager/Resource/System Coordinator/Config/
  MultiService Coordinator, Resource Arbitration/Guarantee/Reclaim/Deadline/
  Economy/Energy/Latency/Admission/Reservation.
- Verifikations-Layer: Temporal Invariant Verifier, Information Flow Verifier,
  Capability Safety Verifier, Memory Safety Verifier, Runtime Verification Monitor.
- Erweiterte IPC/Treiber/Geräte-Frameworks: RPC Manager, IPC Channel/PubSub/Event
  Bus Manager, Device Manager, Driver Framework, Driver Discovery (+ PCI Scan),
  VFS Bootstrap (ipc.c-Variante, NICHT vfsapi.c), Service Manager, Storage Block
  Layer, Filesystem-Index, Filesystem Subsystem (fs.c).
- Erweiterte Grafik/Material-Engine-Verfeinerungen (nach dem bereits in A geprüften
  Kern-Pfad Display/Surface/Window/Compositor): Font Manager, Render2D-Feinheiten,
  SVG Icon Renderer, Material-Engine (alle Varianten), Graphics State/Scene
  Graph/Render Engine/Render Graph/Damage Tracking/Composition Layer/Display
  Protocol/Frame Scheduler/Material-Aware Rendering/Incremental Liquid Glass/
  Graphics Optimization/Performance/Taskbar Liquid Glass.
- Tiefere Speicherverwaltungs-Prüfungen (nach dem bereits in A geprüften
  PMM/Paging/Heap-Kern): Frame Allocator, Page Table Manager, Virtual Address
  Space, TLB Management, Memory Protection/Mapping, Demand Paging, Memory
  Pool/Pressure/Reclaim, Shared Memory, Swap, Memory Compression/Deduplication,
  NUMA Topology, Out-of-Memory, Copy-on-Write, ASLR, Slab.
- Sicherheits-Zusatzschichten ohne nachgewiesene Produktionsverdrahtung in die
  echte `security_check()`-Kette: Security Audit Log, Mandatory/Discretionary/
  Role-Based Access Control, Integration Pipelines (diese sind UNTEREINANDER
  verdrahtet – `integration.c` ruft echt `mac_check()`/`dac_check()`/
  `rbac_check()`/`security_audit_log()` auf – aber niemand außerhalb von
  `kmain.c` ruft `integration_pipelines_self_test()` oder löst diese Kette in
  einem echten Request aus).
- Netzwerk/Verteilte Systeme (mit synthetischen, aber nicht offensichtlich
  destruktiven Testdaten): Network Stack, Distributed Initialize/Selftest.
  (Die *Register Node/Send RPC/Replicate*-Demo-Aufrufe mit hartcodierten
  Fake-IPs sind dagegen Kategorie C, siehe unten.)
- Weitere eigenständige Frameworks: Program Manager, Semantic Manager/Core,
  Execution, Privacy Extension, Verify, Autonomy Manager, Data Move, Identity
  Manager/Registry, Resource Manager, Realtime Manager, Distributed
  Communications, Trust Manager/Anchor Chain, Nova Object Subsystem,
  Globalization, Update Manager, UI Subsystem, Application Model, Text
  Subsystem, Crypto Subsystem, Compatibility Layer, NEF Format (Phase 2,
  noch ohne Loader-Bezug), Power Management (extended)/Thermal Manager,
  Versioned Kernel Service ABI (vsvc – laut eigenem Header-Kommentar bewusst
  noch nicht an vsvc_register angebunden), Power Manager ABI, Progressive
  Readiness (explizit asynchron/Hintergrund per Architekturkommentar),
  CSPRNG Entropy Pool, CPU Idle State Management, Thermal Throttle Policy,
  ACPI HAL, Early Security Entropy, USB xHCI (laut früherer Diagnose
  dauerhaft gestubbt), Kernel Object Graph, Event Bus, Diagnostics
  Framework, Trace Ring, Performance Counters, Structured Log Ring,
  Introspection Registry, Sampling Profiler, Synchronisation Erweiterung
  (Mutex/Cond/WQ/RCU), Futex, Deadlock Detection, Priority Inheritance
  Mutex, Interrupt Manager 1.0 (irqmgr – separat von interrupt.c, nicht
  nachgewiesen verdrahtet), Kernel Module Loader, Task Scope Manager, Task
  Group Manager, SMP/AP-Aktivierung (APs booten real, joinen aber laut
  früherer Diagnose nie den Scheduler), Capability-Registry (dieser
  Sitzung, real aber noch ohne externen Verwender außerhalb ihrer selbst),
  Boot Manager, Architecture-Model, Component Manager, ABI Manager,
  Desktop-Wallpaper Selftest (testet mit synthetischem Volume – der ECHTE
  Wallpaper-Load-Pfad direkt danach ist nicht über `report()` gegated),
  Boot Splash Selftest/Show (rein kosmetisch, blockiert nichts), Work
  Stealing Selftest, RT Scheduler Selftest (laut früherer Diagnose aktuell
  ohne Produktionsverwender), NovaShell-Einrichtung (Verzeichnisse,
  greeting.txt, NovaShell.nef anlegen+spawnen – eine echte, funktionierende
  Shell, aber nicht erforderlich für den eigentlichen Desktop), Progressive
  Readiness Thread Start.

*(217 Einträge in dieser Kategorie, nach demselben Muster – vollständige
Zeile-für-Zeile-Zuordnung inkl. Zeilennummer in
`docs/kernel/BOOT_TEST_CLASSIFICATION_FULL.tsv`, Spalte "B".)*

## Kategorie C – Development Only

| Test | Begründung |
|---|---|
| Distributed Register Node(node 1) | Synthetische Fake-Knoten mit hartcodierten Test-IPs |
| Distributed Register Node(node 2, replica) | s.o. |
| Distributed Send RPC(node 1) | s.o. |
| Distributed Replicate | s.o. |
| Chaos Engine Selftest | Explizite Chaos-/Stress-Simulation |
| Fault Injection Framework Selftest | Explizite künstliche Fehlersimulation |
| paging_destroy_address_space() Stress (32 Zyklen, kein PMM-Leck) | Expliziter Stresstest |
| NEF Testprogramm 'Hello Nova' (anlegen/spawnen) | Demo-/Testprogramm des Masterauftrags |
| NEF Testprogramm 'Library Test' (anlegen/spawnen/Import) | s.o. |
| NEF Testprogramm 'Memory Test' (anlegen/spawnen/Speicherinhalt) | s.o. |
| NEF Testprogramm 'File Test' (anlegen/spawnen/Capabilities) | s.o. |
| NEF Testprogramm 'Thread Test' (2. Instanz/Isolation/Adresse) | s.o. |
| NovaLang Testprogramm 'Hello NovaLang' (anlegen/spawnen) | Compiler-Testprogramm |
| NovaLang Testprogramm 'Hello Variables' (anlegen/spawnen) | s.o. |
| NovaLang Testprogramm 'Hello If' (anlegen/spawnen) | s.o. |
| NovaLang Testprogramm 'Hello Syscall' (anlegen/spawnen) | s.o. |
| NovaLang Testprogramm 'Hello Vfs' (anlegen/spawnen) | s.o. |
| NovaLang Testprogramm 'Hello While' (anlegen/spawnen) | s.o. |
| NovaLang Testprogramm 'Hello Bytes' (anlegen/spawnen) | s.o. |

*(35 Einträge in dieser Kategorie – alle NEF-/NovaLang-Testprogramm-Anlage-/Spawn-/
Eigenschafts-Zeilen plus die explizit synthetischen Distributed-/Chaos-/Stress-Tests.
Vollständige Liste in `docs/kernel/BOOT_TEST_CLASSIFICATION_FULL.tsv`, Spalte "C".)*

## Zusammenfassung

| Kategorie | Anzahl (von 319) |
|---|---|
| A – Boot Critical | 67 |
| B – Deferred | 217 |
| C – Development Only | 35 |

Die vollständige, maschinenlesbare Zuordnung (Zeilennummer in `kmain.c`, Kategorie,
Testname) liegt in `docs/kernel/BOOT_TEST_CLASSIFICATION_FULL.tsv` (TSV, 319 Zeilen) –
das ist die Datengrundlage für die zentrale Test-Registry (Abschnitt 6).

Diese Aufteilung ist die Grundlage für Abschnitt 5 (Nova Background Diagnostics) und
Abschnitt 6 (zentrale Test-Registry): Kategorie-B-Tests werden im Release-Build in den
NBD-Hintergrundthread verschoben, Kategorie-C-Tests werden im Release-Build gar nicht
automatisch ausgeführt.
