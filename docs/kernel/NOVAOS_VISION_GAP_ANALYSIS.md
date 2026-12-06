# NovaOS Vision – Gap-Analyse

Begleitet `docs/NovaOS_Vision.md` (2026-11-26, formalisierte Fassung).
Wie bei `KERNEL_GAP_ANALYSIS.md`: nur tatsächlich geprüfter Code wird
hier als "vorhanden" bezeichnet, alles andere steht explizit unter
"nicht vorhanden"/"nicht geprüft" statt stillschweigend als vorhanden
zu gelten. Abschnitte 5-9 sind das Ergebnis von fünf parallelen,
unabhängigen Code-Audits (2026-11-26) gegen die 17 in Vision Abschnitt
14 genannten Bestandskomponenten; Abschnitte 1-4 sind die vorab
erstellte Einordnung, durch die Audits teilweise korrigiert (siehe
Abschnitt 5, Korrektur zu Transaktionalität).

## 1. Wichtigster Befund: Begriffskollision "Capability"

Der Kernel kennt bereits `SECURITY_CAP_*` (`kernel/newkernel/*.h`,
grep bestätigt: `SECURITY_CAP_ADMIN`, `_BOOT_HEALTH_COMMIT`,
`_BOOT_HEALTH_REPORT`, `_DISPLAY_SYSTEM_UI`, `_FS_READ`,
`_FS_SYSTEM_WRITE`, `_FS_WRITE`, `_IO`, `_IPC`, `_LOG_READ`, `_MEMORY`,
`_NET_CONNECT`, `_NET_LISTEN`, `_NET_QUERY`, `_NET_RAW`,
`_POWER_PROFILE`, `_POWER_QUERY`, `_POWER_SHUTDOWN`, `_POWER_WAKE`,
`_SERVICE` - 19 feste Enum-Werte, siehe NEF-CAPABILITIES-Section in
`nef_loader.c` und das `RequestedCapabilities`-Feld in NovaStudios
`.nproj`). Das ist eine reine, kleine, feste **Sicherheitsberechtigungs-
Bitmaske** - ein Prozess fordert beim Start eine Teilmenge an, der
Kernel prüft sie bei jedem Syscall.

Das ist ETWAS GRUNDLEGEND ANDERES als eine **Capability** im Sinne von
`docs/NovaOS_Vision.md` Abschnitt 2/3: eine registrierte, semantisch
beschriebene, komponierbare FUNKTIONSEINHEIT mit typisierten Ein-/
Ausgaben, die einen Graphen bildet. Für LETZTERES existiert **im
gesamten Repository keine einzige Zeile Code** (geprüft: kein
`capability_registry`, `capability_graph`, `solution` als Konzept in
`kernel/`, `novalang/`, `toolchain/` - nur Treffer für die
Sicherheits-Bitmaske).

**Empfehlung:** die Vision-Capability braucht einen eigenen Namen im
Code, um Verwechslung mit `SECURITY_CAP_*` zu vermeiden (Vorschlag:
"Skill" oder "NovaSkill" für die Vision-Capability, `SECURITY_CAP_*`
bleibt unverändert die Berechtigung, die eine Skill beim Ausführen
anfordert).

## 2. Bereits vorhandene, der Vision dienliche Bausteine (Vorab-Einordnung)

- **NEF-Capabilities-Section**: ein Executable deklariert bereits
  deklarativ, was es braucht - im Kleinen das "selbstbeschreibende
  Manifest"-Prinzip aus Vision Abschnitt 12, nur für Sicherheitsrechte.
- **NovaFS/VFS** mit Capability-/Policy-Prüfung bei jedem
  Schreibzugriff - echte Grundlage für "kontrollierten Datenzugriff"
  (Vision Abschnitt 7).
- **Liquid-Glass-Compositor/Taskbar/Fenstersystem** - reale Grundlage
  für die "ruhige, dezente Oberfläche" aus Vision Abschnitt 5, aber
  ohne jede Progressive-Disclosure-/Relevanzbewertungs-Logik.
- **NEF-Signaturen** - Grundlage für "signierte Systemkomponenten"
  (Vision Abschnitt 10), aber nur für Executables.
- **SYSCALL_CORE_YIELD / Scheduler** - Round-Robin funktioniert echt,
  aber kein Pre-emption-/Prioritäts-/QoS-Modell aktiv.

## 3. Vollständig nicht vorhanden (ehrlich, keine Beschönigung)

- Capability-Graph-Resolver (Vision Abschnitt 3).
- Solutions-Laufzeitkonzept.
- Intent-/Absichtserkennung (Vision Abschnitt 4).
- Commandbar/systemweite Suche+Prompt.
- Progressive-Disclosure-UI-Logik (Relevanzbewertung, Transparenz vs.
  Disabled) - bestätigt durch Audit (Abschnitt 8).
- Deklaratives Komponenten-Manifest-/Registrierungsformat für
  Capabilities/Solutions (Vision Abschnitt 12).
- Integriertes Sicherheitssystem/AV (Signaturbasierte/heuristische/
  verhaltensbasierte Erkennung, Sandbox, Quarantäne) - bestätigt durch
  Audit (Abschnitt 9): nur ein isoliertes Zähl-/Quarantäne-Datenmodell
  (`selfprot.c`) ohne jeden echten Aufrufer.
- Lokale KI-Integration für Absichtserkennung.

> **Korrektur (siehe Abschnitt 6):** "keine Transaktions-/Rollback-
> Infrastruktur" war bei Ersteinschätzung zu pessimistisch formuliert -
> eine generische Transaktions-Engine (`txmgr.c`/`txroll.c`/`txlog.c`/
> `txsys.c`) EXISTIERT real im Kernel, ist aber an keine Speicher-/
> Prozess-Operation angeschlossen (nur Selbsttest-Aufrufer). Siehe
> Abschnitt 6 für die vollständige, korrigierte Einordnung.

## 4. Offene Entscheidung

Die Vision umfasst mindestens sieben voneinander unabhängige,
grundverschiedene Subsysteme (Capability-Graph, Solutions-Laufzeit,
Intent-Engine, Progressive-Disclosure-UI, Registrierungsarchitektur,
Selbstheilung, integrierte Sicherheit) - jedes davon ist für sich ein
mehrwöchiges bis mehrmonatiges Projekt. Ein einzelner Entwicklungs-
schritt kann realistisch GENAU EINES davon in einer ersten, bewusst
kleinen, boot-/testverifizierten Grundform angehen (konsistent mit der
in diesem Projekt etablierten Disziplin kleiner, verifizierter
Inkremente statt großer unverifizierter Sprünge). Siehe Abschnitt 10
für die aus den Audits abgeleitete Priorisierungsempfehlung.

---

## 5. Audit: Kernel-Kern (Speicher/Prozesse/ABI)

**Methodik:** `docs/kernel/KERNEL_GAP_ANALYSIS.md` als Basis, zusätzlich
`process.h`, `txmgr.c` sowie Querverweise per `grep` gegengeprüft.

### Speicherverwaltung (PMM/Paging) — Vision-Konformität: PARTIAL, mit wichtiger Korrektur

- Pro-Prozess-Page-Directory ist real (`paging_create_address_space()`,
  `paging.c:71`) - technische Grundlage für Isolation vorhanden, aber
  nicht `COMPLETE_VERIFIED` (kein Boot-Test zweier Prozesse an
  identischer virtueller Adresse).
- **Transaktionalität/Rollback (Vision §8) existiert als generisches
  Subsystem** - verifiziert: `txmgr.c` (138 Z., "Port aus
  `txmgr32.inc`"), `txroll.c` (75 Z.), `txlog.c` (54 Z.), `txsys.c`
  (99 Z.) implementieren eine echte Transaktions-Engine mit Zustand,
  `compensation_fn_t` (Rollback-Callback), `participant_count`,
  `barrier_id`, `timeout_ticks`. **Aber:** `grep -rln
  "txmgr_\|txroll_\|txsys_"` zeigt als einzigen externen Aufrufer
  `kmain.c` (vermutlich nur der eigene Selbsttest) - **kein** Treffer
  in `process.c`, `paging.c`, `pmm.c`. Die Engine ist real, aber
  **nicht an Speicher- oder Prozess-Operationen angeschlossen** - keine
  Zuweisung/Freigabe läuft transaktional. Der in
  `KERNEL_GAP_ANALYSIS.md` §2.3 dokumentierte, zurückgenommene
  `paging_destroy_address_space()`-Versuch hätte von genau dieser
  bereits vorhandenen Infrastruktur profitieren können.

### Prozessverwaltung (Scheduler/Lebenszyklus) — Vision-Konformität: MISSING (kein Capability-Lebenszyklus)

- `process.h:26-29`: Lebenszyklus ist ein klassisches 4-Zustands-Modell
  (`EMPTY/RUNNING/SUSPENDED/TERMINATED`) - **keine** Entsprechung zu
  Vision §11s Kette Registriert→Entdeckt→Relevant→Verfügbar→Geladen→
  Aktiv→Inaktiv/Cache→Entladen.
- Scheduler: vier vollständige, selbst-getestete Policy-Engines
  (Work-Stealing/RT-EDF/CFS/QoS) liegen tot - der aktive Dispatcher
  (`scheduler_on_tick()`) ignoriert sie komplett, reiner
  Round-Robin-Index. Widerspricht Vision §11 ("Priorisierung aktiver
  Benutzerarbeit") direkt: Infrastruktur existiert, wirkt aber nicht.
- Prozess-Ende ist sauber verdrahtet (kein Leak mehr), aber "alles oder
  nichts freigeben", kein abgestuftes Cache/Entladen-Modell.

### System ABI (Syscalls) — Vision-Konformität: MISSING für granulare, aufgabenbezogene Rechte

Nur 2 von mehreren Syscall-Gruppen prüfen überhaupt eine Capability;
zwei parallele, nicht vereinheitlichte Capability-Systeme
(`security.c` flach/PID-basiert, `cap_core.c` echte
Objekt-Capability-Engine mit Delegation/Revoke, aber nur für Shutdown
verdrahtet). `cap_core.c` hätte strukturell genau das, was Vision §10
verlangt (Delegation, `generation`, `revoke`), ist aber praktisch
ungenutzt.

**Zusammenfassung:** Überraschendster Fund: die Bausteine für Vision §8
(Transaktionalität) und §9/§10 (feingranulare, widerrufbare Rechte)
existieren bereits real im Kernel (`txmgr`-Familie, `cap_core.c`) -
sind aber beide praktisch isolierte, nur selbst-getestete Inseln ohne
Anschluss an die tatsächlichen Pfade. Das größte Einzel-Potential für
"Vision-Fortschritt ohne neue Subsysteme" liegt im **Verdrahten
vorhandener, aber ungenutzter Engines** - exakt das Muster, das bereits
erfolgreich für Prozess-Cleanup angewendet wurde.

## 6. Audit: Boot/NEF/Treiber

### NEF 1.0 — Section-Mechanismus erweiterbar, MANIFEST-Section semantisch zu schmal

`nef.h:169-187` definiert 18 Section-Typen plus ein generisches
`EXTENSIONS`-Record-Format (`type_id`+`version`) explizit für künftige,
noch nicht vorgesehene Daten. Der Section-Directory-Mechanismus selbst
ist generisch genug, um ein neues, reichhaltigeres Capability-Manifest
als zusätzliche Section oder Extension aufzunehmen, OHNE das
bestehende Format zu brechen - **der Unterbau trägt.**

Aber: `NEF_SECTION_MANIFEST` enthält aktuell NUR einen einzelnen,
fix begrenzten Bibliothekspfad-String für dynamisches Linken (
`nef_loader.c:261-277`) - kein semantisches Capability-Manifest (keine
typisierten Ein-/Ausgaben, keine Versionsfelder, keine Abhängigkeits-
liste). `NEF_SECTION_CAPABILITIES` ist die reine `SECURITY_CAP_*`-
Bitmaske. Für ein echtes Vision-Capability-Manifest bräuchte man einen
**neuen** Section-Typ oder eine `EXTENSIONS`-Payload mit eigener
`type_id` - nicht `MANIFEST`/`CAPABILITIES` wiederverwenden
(Namenskollision). `NEF_SECTION_SIGNATURES` liefert bereits einen
echten Integritätsmechanismus, der darauf direkt anwendbar wäre.

**Status: IMPLEMENTED_PARTIAL.**

### Treiberarchitektur — fester PCI-Discovery-Scan, kein selbstbeschreibender Index

`driver.h:36-55`: fester, kleiner Discovery-Tabellen-Scan (PCI-Bus,
Geräte nach `vendor_id`/`class24` gematcht) - kein deklaratives,
selbstbeschreibendes Treiber-Manifest mit persistentem Index (Vision
§12). Treiber sind jeweils eigene, hart verdrahtete C-Module.

**Korrektur gegenüber einer veralteten Memory-Notiz:** USB-Enumeration
ist NICHT mehr per `CF=1` gestubbt - es existiert eine echte xHCI
Enable-Slot/Address-Device/Control-Transfer-Engine (`usb.c:489,586,
759`), Status `IMPLEMENTED_UNVERIFIED` (volle Enumeration in diesem
QEMU-Aufbau wegen BAR>4GiB nicht verifizierbar, nicht weil Code fehlt).

**Vision-Konformität:** das eigentliche Problem ist nicht die
Boot-Zeit-PCI-Erkennung selbst, sondern das FEHLEN eines
Registrierungs-/Index-Mechanismus für Treiber als eigenständige,
versionierte, signierte Komponenten (Abschnitt 12).

**Status: IMPLEMENTED_PARTIAL.**

### Bootloader/Bootmanager — reichhaltige Boot-Health-Infrastruktur, von echtem Self-Healing abgeschnitten

Sehr weit ausgebauter UEFI-Bootmanager (Diagnose, Theme-System,
Resource-Loader mit Versionierung/Rollback - ein ECHTES kleines
Transaktions-/Rollback-Muster, nur für Boot-Ressourcen). Die ehrlichste
Stelle: "Self-Healing und Dateisystemreparatur sind EXPLIZIT blockiert"
("NovaFS-Treiber, Transaktionsjournal und signierter Recovery-Snapshot
fehlen" - Schreibaktionen bleiben gesperrt). Snapshot-Auswahl zeigt
laut Code einen "erklärten Leerzustand, keine erfundenen
Wiederherstellungspunkte" - **vorbildlich im Sinne von Vision-Regel
15.8/15.9**, zeigt aber: Vision Abschnitt 8 ist beim eigentlichen
Dateisystem/System noch nicht erreichbar, nur bei Boot-UI-internen
Ressourcen real umgesetzt.

**Status: COMPLETE_VERIFIED für UI/Diagnose/Themes, MISSING für
systemweites Self-Healing/Rollback.**

## 7. Audit: NovaLang/Toolchain/Standardbibliothek/Framework

**Nova Standardbibliothek — MISSING, ehrlich dokumentiert.**
`toolchain/NovaStudio/docs/STANDARD_LIBRARY_DEVELOPMENT.md:3-52` stellt
explizit fest: "Status: NICHT IMPLEMENTIERT (kein Projekttyp, kein
Bootstrap-Modus)" - mit Code-Beleg: `Console.WriteLine(...)` ist ein
fest in `parser.c` verdrahteter Grammatik-Spezialfall, keine über ein
Modul-/Import-System aufgelöste Bibliotheksfunktion. `toolchain/
Libary/` (Tippfehler im Ordnernamen) ist nur ein triviales
Hallo-Welt-Demoprojekt, keine Bibliothek. `toolchain/Test/
StdLibary.nproj` (dieser Session bekannt: `Namespace`/`Structure`/
`Const`/`--ref`-Konstantenimport, v0.17-v0.20) ist Compiler-Grammatik,
keine mitgelieferte Bibliothek mit Inhalt.

**Nova Framework — MISSING**, nur als Namensreferenz in
Spezifikationsdokumenten (`docs/NPSPEC/sysarchitecture/049-GUI/...`)
vorhanden - kein Code, kein Ordner, kein Projekt.

**NovaLang/Toolchain — weit entfernt, ein echter Baustein vorhanden:**

- Ein-Datei-Kompilationsmodell (`novac <datei> -o <prefix>`, kein
  Mehrdatei-Linker) widerspricht Vision §12 direkt. Die v0.18-
  "--ref"-Mechanik liest zwar vorab eine zweite Datei ein, aber NUR für
  `Const`-Werte - kein echter Mehrdatei-Link, keine Functions/Typen
  über Dateigrenzen hinweg (explizit so in `NOVALANG_SPEC_v0.18.md`
  dokumentiert).
- NEF als Capability-Trägerformat: aus Compiler-Sicht spricht nichts
  dagegen (siehe Abschnitt 6) - aber es gibt KEINE NovaLang-Syntax, mit
  der eine `Function` als "Capability mit typisierten Ein-/Ausgaben"
  deklariert würde; `ast.h`/`parser.c` kennen keine benutzerdefinierten
  Typen (kein `Jpeg`-/`PixelBuffer`-Typ, nur Integer/String/Buffer/
  Double-Primitiven).
- Datentyp-basierte Auflösung (Capability-Graph) - nicht vorhanden,
  bestätigt durch Fehlen jeglicher Typregistrierung/Reflektion.
- NovaStudio-Commandbar: **nicht vorhanden** - Grep über
  `MainWindow.xaml(.cs)` nach "Commandbar/Befehlsleiste/palette"
  liefert null Treffer. NovaStudio ist eine klassische Fluent-Ribbon-
  IDE ohne jede Progressive-Disclosure-/Intent-Bedienung.
- **Positivbeispiel für Regelkonformität:** `STANDARD_LIBRARY_
  DEVELOPMENT.md` dokumentiert den fehlenden Zustand ehrlich statt ihn
  zu verschleiern (Vision-Regel 15.8 eingehalten, nicht verletzt).

**Realistischer erster Schritt** (bereits im Repo benannt): Modul-/
Sichtbarkeits-/Importsystem in der Sprache + echter Mehrdatei-Link -
Voraussetzung für jede Form von Vision-Capability-Registrierung auf
NovaLang-Ebene.

## 8. Audit: NovaFS/VFS/Audio/Grafik

### NovaFS/VFS — COMPLETE_VERIFIED (Funktion) / PARTIAL (Vision-Konformität)

B+-Baum-Dateisystem mit Capability-/Policy-Revalidierung bei jedem
Schreibzugriff, Journaling mit Force-Read-Only-Fallback - funktional
solide. **Berechtigungsgranularität:** nur 3 Bits insgesamt
(`SECURITY_CAP_FS_READ/_WRITE/_SYSTEM_WRITE`) plus pro-Handle-Rechte -
grob prozessweit und dauerhaft, nicht "aufgabenbezogen, zeitlich
begrenzbar, widerrufbar" im Sinne der Vision. **Daten statt
Dateiformate (Vision §2/11): MISSING**, eindeutig belegt -
`novafs.h:123-124` kennt exakt zwei Objekttypen (FILE/DIRECTORY), kein
Metadaten-/MIME-/Content-Type-Feld irgendeiner Art (0 Treffer für
`mime|metadata|content_type`). Reines klassisches Datei/Verzeichnis-
Dateisystem ohne jede Grundlage für den Capability-Graph (Vision §3
braucht "tatsächlichen Datentyp ermitteln" - dafür gibt es keinen
Datenträger im Dateisystem selbst).

### Audioarchitektur — MISSING (vollständig, kein Code)

Grep (`audio|sound|pcm_|mixer`) liefert genau einen Treffer:
`ushell/shell_main.c:203`, ein Kommentartext, der selbst explizit
bestätigt, dass kein Audio-Subsystem existiert. Jede Vision-Aussage zu
"Sprachausgabe" (Beispielgraph in Abschnitt 3) ist damit aktuell ohne
jeden Unterbau.

### Grafiksubsystem/Compositor — PARTIAL (starkes Low-Level-Fundament, kein High-Level-Vision-Unterbau)

21 Module geprüft, alle laut Memory boot-verifiziert - ausgereiftes
Low-Level-Rendering-/Compositing-System (Damage-Tracking,
Frame-Scheduling, echte Dirty-Semantik). **Progressive Disclosure
(Vision §5): MISSING**, belegt durch vollständige API-Durchsicht von
`window.h` (34 Funktionen) und `surface.h` (23 Funktionen): Sichtbarkeit
ist ausschließlich binär pro GANZEM FENSTER - kein Konzept von
Teil-Transparenz einzelner Bedienelemente nach Relevanz, keine
"70-80%-Sichtbarkeit"-Abstufung. Das vorhandene Compositing-Fundament
wäre technisch geeignet, eine solche Logik SPÄTER aufzusetzen, trägt
sie aber aktuell nicht.

## 9. Audit: Compositor/Desktop-Shell/Kompatibilität/Sicherheit

### Compositor/Desktop-Shell — PARTIAL (visuell vorhanden, kontextuell NICHT vorhanden)

Grep (`relevan|context|progressive|intent`) über `compositor.c`/
`window.c`/`taskbarglass.c`: **null Treffer**. Keine Relevanzbewertung,
kein kontextabhängiges Ein-/Ausblenden, keine "Pin"-Logik - aktuell
vollständig statische Shell mit fest verdrahtetem Layout.

### Kompatibilitätsarchitektur — IMPLEMENTED_UNVERIFIED (Datenstruktur real, NIRGENDWO verdrahtet)

`compat.c` (178 Z.) ist eine echte Linux-Personality-/Syscall-
Übersetzungstabelle, boot-initialisiert (`kmain.c:540-541`). Aber:
außerhalb von `compat.c` selbst **kein einziger Aufrufer** von
`compat_translate_syscall` - nur der eigene Selbsttest mit
synthetischen Werten. Kein Fremdprogramm kann heute tatsächlich unter
NovaOS laufen.

### Sicherheits-/Recovery-Systeme — PARTIAL, Kern-Berechtigungsmodell real, AV/Sandbox/Rollback fehlt vollständig

Echtes Grant/Revoke/Check-Modell pro PID (`security.c`) + eine echte,
aber **komplett isolierte** Bedrohungszähler-/Quarantäne-Tabelle
(`selfprot.c`, 76 Z.) - `grep -rn "selfprot_threat"` findet außerhalb
von `selfprot.c` **keinen Aufrufer**, kein echter Exception-/
Page-Fault-Handler meldet dort je einen echten Vorfall. Von Vision §10
("Antivirenschutz, Echtzeitüberwachung, Signaturerkennung, Heuristik,
Sandbox, Quarantäne") ist nur das reine Zähl-/Quarantäne-Datenmodell
vorhanden - keine Erkennung jeder Art.

`SECURITY_CAP_BOOT_HEALTH_*`/`bootmgr.c`: `boot_record_chain()`/
`boot_check_rollback()` real, aber `kmain.c:418-419` ruft nur den
Selbsttest mit **synthetischen Fake-Werten** (`0xDEADBEEFu`-Hash) -
kein echter Hash des geladenen Kernels, kein echter Fehlerfall löst je
einen Rollback aus.

**Einordnung:** Keiner der Befunde ist ein aktiver Verstoß gegen
Vision-Regel 9 ("vorgetäuschte Testergebnisse") - die Selbsttests sind
ehrlich benannt und bestehen echt mit synthetischen Daten. Aber
`compat.c`/`selfprot.c`/`bootmgr.c` laufen als vollständig
initialisierte, aber funktional folgenlose Komponenten mit auf Dauer
unveränderten synthetischen Daten bei jedem Boot mit.

## 10. Priorisierungsempfehlung (aus allen fünf Audits verdichtet)

Zwei Muster ziehen sich durch praktisch jeden geprüften Bereich:

1. **"Reale Engine, kein Anschluss"**: `txmgr`-Familie, `cap_core.c`,
   `compat.c`, `selfprot.c`, vier Scheduler-Policy-Engines - jeweils
   echter, getesteter Code, der an keinen tatsächlichen System-Pfad
   angeschlossen ist. Das ist der búllige erste Hebel: Vision-Fortschritt
   bei Transaktionalität (§8), granularen Rechten (§9/10) und
   Priorisierung (§11) ist teilweise schon **ohne jeden Neubau**
   erreichbar, nur durch Verdrahten.
2. **"Kein Unterbau für Bedeutung"**: NovaFS kennt nur FILE/DIRECTORY,
   NovaLang kennt nur primitive Typen, der Compositor kennt nur
   ganze Fenster als Sichtbarkeitseinheit - der komplette Vision-
   Mittelpunkt "Daten nach Bedeutung, nicht nach Format" (§2/11) hat
   an KEINER Stelle im Stack auch nur einen Ansatzpunkt.

Daraus folgt eine nachvollziehbare Reihenfolge, falls als Nächstes ein
konkretes Subsystem gewählt wird:

1. Die `txmgr`/`cap_core`-Verdrahtung ist der mit Abstand kleinste,
   risikoärmste erste Schritt (kein neues Konzept, nur bestehenden,
   bereits getesteten Code an echte Pfade anschließen) - passt zur
   etablierten Projektdisziplin kleiner, boot-verifizierter Inkremente.

   > **Status (2026-11-26/27):** `selfprot.c` UND `txmgr`/`paging_
   > destroy_address_space()` sind verdrahtet und boot-verifiziert
   > (siehe Projekt-Memory `project_vision_wiring_selfprot.md` und
   > `project_vision_wiring_paging_destroy.md`).
   > - `selfprot.c`: echte Prozess-ID in `exception.c`s
   >   `exc_build_record()` (`process_find_by_cr3()`) + echter
   >   `selfprot_threat()`-Aufruf im CPU-Exception-Pfad (`interrupt.c`),
   >   bewusst NUR Buchführung (kein Prozessabbruch, da dafür echter
   >   Taskwechsel fehlt). Dabei einen echten Bug gefunden+behoben:
   >   `selfprot_self_test()` kollidierte mit PID 1 in der produktiven
   >   Tabelle.
   > - `paging_destroy_address_space()` (zweiter Versuch nach dem am
   >   2026-11-24 wegen SPÄTER Speicherkorruption zurückgenommenen
   >   ersten, siehe `docs/kernel/KERNEL_GAP_ANALYSIS.md` Abschnitt 2.3):
   >   neu implementiert mit PTE-genauer (nicht nur Tabellen-genauer)
   >   Unterscheidung geerbter/geteilter vs. echter privater Einträge,
   >   in `process_reap()` verdrahtet, `txmgr`/`txlog` als EHRLICHES
   >   Audit-Trail + `selfprot`-Fehlerflaggung (kein vorgetäuschtes
   >   Speicher-Rollback). Durch einen neuen 32-Zyklen-Stress-Selbsttest
   >   verifiziert, der die PMM-Frame-Bilanz UND alle ~40 danach
   >   laufenden Selbsttests im selben Boot prüft (genau die Phase, in
   >   der die erste Version spät scheiterte).
   > - `cap_core`/`SECURITY_CAP_POWER_SHUTDOWN` (2026-11-27, fertig,
   >   boot-verifiziert): `SECURITY_CAP_POWER_SHUTDOWN` war eine in
   >   `.nproj`-Manifesten anforderbare, aber vom Kernel AN KEINER
   >   STELLE tatsächlich geprüfte Capability (reiner toter
   >   Deklarationswert) - `syscall_shutdown_authorized()` verlangt
   >   jetzt BEIDE Mechanismen (cap_core-Delegation UND die flache
   >   Security-Bitmaske, Defense in Depth) - siehe Projekt-Memory
   >   `project_vision_wiring_cap_core_shutdown.md`.
   > - `Scheduler RT/CFS` (2026-11-27, fertig, boot-verifiziert, letzter
   >   und riskantester Teil): `scheduler_on_tick()` - der bei JEDEM
   >   Timer-Tick fuer ALLE aktiven Prozesse laufende zentrale
   >   Taskwechsel - fragt jetzt zuerst RT (`rt_select_next()`), dann CFS
   >   (`cfs_pick_next()`), erst dann den alten Round-Robin-Fallback
   >   (volle Ersetzung, auf Nutzerwunsch). Dabei zwei echte, beim
   >   Entwerfen gefundene Verhungerungs-Fallen entdeckt UND behoben,
   >   nicht nur dokumentiert: (1) `RT_CAPACITY`/`CFS_CAPACITY` waren
   >   fest bei 8, real laufen aber >20 dauerhafte Prozesse/Threads -
   >   auf `SCHEDULER_THREAD_COUNT` (40) angehoben und wirklich JEDER
   >   reale Slot wird jetzt admittiert (`scheduler_claim_dynamic_slot()`/
   >   `_user_slot()` rufen intern `scheduler_admit_slot()` auf, ohne
   >   threadmgr.c/nef_loader.c/ushell_process.c selbst anfassen zu
   >   muessen). (2) `cfs_update_vruntime()`s Formel rundet bei woertlich
   >   "1 Tick pro Aufruf" fuer jedes Gewicht >1 auf 0 ab (vruntime
   >   stiege nie, derselbe Eintrag gewaenne fuer immer) - behoben durch
   >   ein festes `CFS_VRUNTIME_QUANTUM=1000`. Dritte Gefahr: die
   >   RT/CFS-Selbsttests hinterliessen seit jeher ungeloeschte
   >   synthetische Eintraege mit `owner=1`/`owner=2`, die direkt mit den
   >   echten Slots 1/2 (scheduler_thread1/2) kollidiert haetten - neue
   >   `rt_task_release()`/`cfs_task_release()`, von beiden Selbsttests
   >   jetzt am Ende aufgerufen. Bewusste Grenze: kein Produktions-Prozess
   >   wird als RT eingetragen (RT_POLICY_EDF kennt keine Deadline-
   >   Auffrischung - mehr als ein Dauerprozess dort wuerde die anderen
   >   fuer immer verhungern lassen), der RT-Zweig ist aber echt gebaut
   >   und getestet. Details: `project_vision_wiring_scheduler_rt_cfs.md`.
   > - Noch offen: `compat.c` (bräuchte zusätzlich einen neuen ELF-Loader
   >   für Fremdprogramme - kein reines "Verdrahten" mehr) und
   >   Work-Stealing (`worksteal_try_steal()` - vierte Policy-Engine,
   >   von dieser Scheduler-Aenderung bewusst nicht mit angegangen, da
   >   die Nutzer-Entscheidung sich explizit auf "RT/CFS" bezog).
2. ~~Ein neuer NEF-Section-Typ für ein echtes Capability-Manifest~~ -
   **vom Nutzer explizit abgelehnt (2026-11-26): "NEF bleibt wie es
   ist".** NEF-Format (`nef.h`/`nef_loader.c`/`tools/nef/nef_main.c`)
   gilt als eingefroren, auch für additive Erweiterungen. Ein
   künftiges Capability-Manifest braucht einen anderen Träger.
3. Capability-Graph-Resolver, Solutions-Laufzeit, Progressive-
   Disclosure-UI und integriertes Sicherheitssystem bleiben jeweils
   eigene, grundlegend neue Mehrwochen-Projekte ohne nennenswerten
   bestehenden Unterbau.
   > **Update (2026-11-27):** erster, bewusst kleiner Baustein fertig
   > und boot-verifiziert: `kernel/newkernel/capreg.h`/`capreg.c` (neu,
   > NICHT "vcap" genannt - das ist bereits durch `vcapsafe.c`, "Nova
   > Capability Safety Verifier", belegt, andere Bedeutung). Rein
   > deklarative Registrierung (`capreg_register()` laedt/startet
   > nichts, vergibt keine Security-Caps, Vision Abschnitt 3/12) + EIN
   > Hop Typkompatibilitaetssuche (`capreg_find_compatible()` - Vision
   > Abschnitt 3 Schritt 2/4; die Rekursion fuer Schritte 5-10 treibt
   > der Aufrufer selbst). Der volle 8-Zustands-Lebenszyklus aus
   > Abschnitt 11 ist als Konstanten bereits angelegt, dieser Baustein
   > erreicht aber nur die ersten zwei (REGISTERED/DISCOVERED) - Laden
   > (NEF-Anbindung), Benutzerabsichts-Ranking, Solutions und UI bleiben
   > bewusst offen (siehe `project_vision_capability_registry.md`).
   > Selbsttest bildet kein frei erfundenes Beispiel nach, sondern das
   > echte, im System existierende zweistufige Muster SVG →
   > `svgicon_render()` → PixelBuffer → `render2d_blit()` → Anzeige
   > (nur die Metadaten, der echte Code wird nicht aufgerufen).
   > **Update (2026-11-27, zweiter Baustein):** `capreg_register_builtins()`
   > traegt jetzt drei ECHTE, bereits im Kernel existierende Faehigkeiten
   > dauerhaft als Produktions-Metadaten ein (nicht mehr nur im
   > Selbsttest): "SVG-Icon-Renderer" (`svgicon_render()`),
   > "PixelBuffer-Anzeige" (`render2d_blit()`, Cap
   > `SECURITY_CAP_DISPLAY_SYSTEM_UI`) und "NovaFS-Datei-Lesen"
   > (`novafs_read()`, Cap `SECURITY_CAP_FS_READ`). Der Selbsttest gibt
   > seine eigenen synthetischen Eintraege danach selbst wieder frei
   > (`capreg_unregister()`, gleiches Muster wie `rt_task_release()`/
   > `cfs_task_release()` in scheduler.c), damit die Produktionstabelle
   > nur die echten Eintraege enthaelt. Boot-verifiziert: 0
   > FEHLGESCHLAGEN, `NOVA: Capability-Registry Produktions-Eintraege
   > ok`, `NOVA_KERNEL_READY`.
   > **Update (2026-11-27, dritter Baustein):** `capreg_resolve_chain()`
   > - rekursive Tiefensuche ueber `capreg_find_compatible()`, die eine
   > Kette von Capabilities von einem Eingabe- zu einem Zieltyp findet
   > (Abschnitt 3, Schritte 5-10, NUR die Rekursion selbst). Eine
   > Capability-ID wird innerhalb einer Kette nie zweimal benutzt
   > (Zyklenerkennung) - per Selbsttest-Ring bewiesen, der trotzdem eine
   > echte 3-Ketten-Loesung findet UND ein garantiert unerreichbares
   > Ziel deterministisch mit -1 statt Endlosschleife beantwortet.
   > Bewusst dokumentierte Grenze: `out_capacity` ist zugleich die
   > Rekursionstiefe (Kernel-Stack ist begrenzt) - Aufrufer muessen eine
   > kleine, passende Zahl uebergeben, niemals `CAPREG_CAPACITY` (32).
   > Boot-verifiziert: 0 FEHLGESCHLAGEN, `NOVA_KERNEL_READY`.
   > **Update (2026-11-27, vierter Baustein):** `capreg_find_by_name()` +
   > `capreg_mark_active()`/`capreg_mark_idle()` - echte Laufzeit-
   > Zustandsuebergaenge (Abschnitt 11), jetzt wirklich aus
   > `svgicon_render()`, `render2d_blit()` und `novafs_read()` aufgerufen
   > (nicht nur im Selbsttest). Wegen echter Nebenlaeufigkeit aus
   > Laufzeit-Hotpaths schuetzt ein IRQ-sicherer Spinlock (Muster wie
   > serial.c) jetzt die gesamte Tabelle. Boot-verifiziert: 0
   > FEHLGESCHLAGEN, `NOVA_KERNEL_READY`.
   > **Update (2026-11-27, fuenfter Baustein):** echte NEF-Prozess-
   > Anbindung. Neues Feld `owner_pid` + `capreg_register_process()` +
   > neuer Syscall `SYSCALL_CORE_CAPABILITY_REGISTER` (Ring-3-aufrufbar,
   > owner_pid immer=caller_pid) + `capreg_release_owned()` (aufgerufen
   > von `process_reap()`, Muster wie der IPC-Endpoint-Reaper). State
   > wird fuer NEF-Prozess-Capabilities SOFORT `LOADED` (nicht
   > `REGISTERED`) - DAUERHAFTE Architekturgrenze, nicht Luecke: da NEF
   > kein Manifest-Format bekommt (frozen format), kann der Kernel von
   > einer solchen Capability erst erfahren, nachdem ihr Code bereits
   > laeuft. Echter Boot-Beweis (kein Dummy): `hello_syscall.nova` ruft
   > den neuen Syscall per `SysCall(1,19,...)` wirklich auf, Boot-Log
   > zeigt woertlich "capability register syscall succeeded"/"...
   > returned nonzero id". Boot-verifiziert: 0 FEHLGESCHLAGEN,
   > `NOVA_KERNEL_READY`. Weiterhin offen: Benutzerabsichts-Ranking,
   > Solutions, UI, `mark_active`/`mark_idle` fuer Prozess-Capabilities.
   > **Update (2026-12-04, sechster Baustein, "Verdrahte den Kernel
   > erstmal mit allen Subsystemen"):** die vier `SYSCALL_CORE_TOGGLE_*`-
   > Operationen (Startmenue/Explorer/Einstellungen/Autohide) pruefen seit
   > 2026-11-24 nur die flache `security.c`-Bitmaske
   > (`SECURITY_CAP_DISPLAY_SYSTEM_UI`) - `cap_core.c`s Delegations-Engine
   > blieb fuer sie bisher ungenutzt, obwohl KERNEL_GAP_ANALYSIS.md
   > Abschnitt 2.2 genau das als naechsten Schritt nennt ("Capability-
   > Enforcement vereinheitlichen"). Jetzt nach demselben Defense-in-
   > Depth-Muster wie `SYSCALL_CORE_SHUTDOWN` verdrahtet: neue
   > `syscall_grant_display_ui_capability()`/`syscall_display_ui_
   > authorized()` (`syscall.c`/`.h`) mit einer kleinen 5-Slot-Tabelle
   > (anders als Shutdown braucht diese Gruppe bis zu 5 gleichzeitige
   > Inhaber - Taskbar/Startmenue/Explorer/Einstellungen/Icons), ALLE vier
   > TOGGLE-Zweige verlangen jetzt BEIDE Mechanismen. `ushell_process.c`
   > vergibt das neue cap_core-Capability an alle 5 echten UI-Prozesse bei
   > deren Spawn, zusaetzlich zur bestehenden Security-Bitmaske. Eigener
   > Selbsttest-Zweig in `syscall_manager_self_test()` (PASS/FAIL/
   > Idempotenz, analog zum Shutdown-Test) - mit einer wichtigen
   > Reihenfolge-Faustregel entdeckt: der synthetische Selbsttest-Aufrufer
   > (PID 1, Kernel-CR3-Fallback) brauchte das neue Capability ZUSAETZLICH
   > zur bereits erfuellten Bitmaske, sonst waeren die bestehenden TOGGLE-
   > Selbsttests (die lange vor `ushell_process_initialize()` laufen) neu
   > gescheitert - geloest durch eine temporaere Testvergabe an PID 1, die
   > danach wieder zurueckgenommen wird (Tabelle sonst dauerhaft um 1 Slot
   > verkleinert, einer der 5 echten UI-Prozess-Spawns waere spaeter an
   > der vollen Tabelle gescheitert). Boot-verifiziert: 2x Debug + 1x
   > Release, `System Call Interface Selbsttest OK (7/7)`,
   > `NOVA_KERNEL_READY` erreicht. **Wichtiger Nebenbefund (nicht von
   > dieser Aenderung verursacht, per Baseline-Vergleich - git stash +
   > Rebuild + Boot ohne diese Aenderung - zweifelsfrei als vorbestehend
   > bestaetigt):** 26 `FEHLGESCHLAGEN`-Zeilen ab `NovaLang Testprogramm
   > 'Hello Trig' spawnen` bis `NovaShell - spawnen` treten IDENTISCH auch
   > im unveraenderten Code auf - die vielen seit dem Nova-Stdlib-Auftrag
   > permanent in `kmain.c` eingebetteten `hello_*`-Beweisprogramme (jedes
   > bleibt fuer immer auf der Testpartition) scheinen die NovaFS-
   > Verzeichnis-Kapazitaet bzw. PROCESS_CAPACITY an dieser Boot-Stelle zu
   > erschoepfen. NICHT in diesem Schritt behoben (eigenstaendiger Befund)
   > - `NOVA_KERNEL_READY` wird trotzdem erreicht, daher kein Hard-
   > Blocker, aber eine echte, bisher unentdeckte Regression im Stdlib-
   > Testpfad.
