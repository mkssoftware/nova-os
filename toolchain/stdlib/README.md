# NovaLang Standard Library

Dies ist die permanente, dauerhaft gepflegte Standardbibliothek von NovaOS
(Auftrag "NovaOS – Permanente Integration der NovaLang Standard Library",
2026-11-28). Sie besteht aus echten, bearbeitbaren `.nova`-Quelldateien in
diesem Verzeichnis, die bei jedem vollständigen Build automatisch mit-
compiliert, als native NEF-Dynamic-Libraries (`.nlm`) verpackt und auf dem
echten, persistenten NovaFS unter `/System/Libraries/NovaLang/` installiert
werden.

Diese Datei ist die maßgebliche Dokumentation für alle, die die Standard-
bibliothek erweitern, ändern oder nutzen – menschliche Entwickler wie
KI-Entwicklungsagenten. Siehe auch die verbindliche Regel in der zentralen
`AGENTS.md` des Repositorys.

## 1. Architektur

Die Standardbibliothek basiert vollständig auf bereits bestehenden NovaOS-
Mechanismen – es gibt keine zweite, parallele Architektur:

- **Quellsprache:** NovaLang (`.nova`), derselbe Compiler (`novac.exe`,
  `novalang/compiler/`) wie für jedes andere NovaLang-Programm.
- **Binärformat:** NEF 1.0 (`kernel/newkernel/nef.h`), dasselbe Format wie
  jedes Executable – eine Bibliothek ist eine NEF-Datei mit
  `NEF_FLAG_DYNAMIC_LIBRARY` statt `NEF_FLAG_EXECUTABLE` und einer
  EXPORTS-Sektion. Die `.nlm`-Endung ist eine reine Namenskonvention für
  Standardbibliotheken, **kein eigenes Binärformat** – `.nlm`-Dateien sind
  byte-identisch zu regulären NEF-Dateien und können mit `nef inspect`/
  `nef validate` geprüft werden.
- **Lade-Mechanismus:** der reguläre NEF-Loader (`kernel/newkernel/
  nef_loader.c`), erweitert um Mehrfach-Import, Transitivität und echtes
  physisches Seiten-Teilen (`NEF_SEC_FLAG_SHARED`, siehe dessen Dateikopf).
- **Dateisystem:** NovaFS (`kernel/newkernel/novafs.c`), echte Dateien und
  Verzeichnisse, keine simulierten Einträge.

### Warum Bibliotheken eine eigene Adresse brauchen (`--library`)

`novac.exe` hat **kein Rebasing** – jedes compilierte Programm nutzt immer
dieselben festen virtuellen Adressen (CODE bei `0x00500000`, DATA bei
`0x00480000`, siehe `codegen_x86.h`). Eine Bibliothek wird aber in
**denselben** Adressraum gemappt wie das sie importierende Programm. Zwei
normal compilierte Dateien würden deshalb **immer** kollidieren
(`NEF_LOAD_ERR_LIBRARY_OVERLAP`) – unabhängig davon, ob der Code selbst
absolute Adressen referenziert (er tut es für Function-Aufrufe nicht,
siehe Abschnitt 4, aber die Sections selbst würden sich beim Mapping
trotzdem überlappen).

Deshalb bekommt jede Bibliothek beim Compilieren den Flag `--library`
(siehe Abschnitt 3), der andere feste Adressen wählt:

| Section | Executable (Standard) | Bibliothek (`--library`)   |
|---------|------------------------|------------------------------|
| CODE    | `0x00500000`           | `0x00600000` (`NC_LIB_CODE_VADDR`)   |
| RODATA  | `0x00400000`           | `0x00410000` (`NC_LIB_RODATA_VADDR`) |
| BUFFER  | `0x00403000`           | `0x00413000` (`NC_LIB_BUFFER_VADDR`) |
| DATA    | `0x00480000`           | `0x00490000` (`NC_LIB_DATA_VADDR`)   |

Diese Konstanten stehen in `novalang/compiler/src/codegen_x86.h`. Sie
decken eine Bibliothek ab, die gleichzeitig in einem Adressraum mit einem
Standard-Executable existiert. Importiert ein Programm **mehrere**
Bibliotheken gleichzeitig, müssen deren Adressbereiche sich ebenfalls
nicht überlappen – das ist aktuell noch nicht automatisiert geprüft/
zugewiesen (siehe Abschnitt 11, "Bekannte Grenzen").

## 2. Verzeichnisstruktur

```
toolchain/
    stdlib/
        src/                  <- maßgebliche, von Hand gepflegte Quelldateien
            Math/
                Math.nova
            <WeitereBibliothek>/
                <WeitereBibliothek>.nova
        tests/                <- Testprogramme (NICHT Teil der Bibliothek selbst)
            MathUser.nova
        README.md             <- diese Datei
```

Installationsstruktur auf dem echten NovaOS-Dateisystem (NovaFS):

```
/System/
    Libraries/
        NovaLang/
            Math.nlm          <- installierte Bibliothek (permanent)
            <WeitereBibliothek>.nlm
```

`/System/Libraries/NovaLang` wird bei jedem Boot idempotent angelegt
(`nef_loader_ensure_stdlib_directory()`, `kernel/newkernel/nef_loader.c`) –
ein bereits vorhandenes Verzeichnis wird nicht neu angelegt oder geleert.

**Bewusst noch nicht umgesetzt** (ehrlich dokumentiert, kein Vortäuschen):
die Unterverzeichnisse `Source/`/`Manifest/`/`Documentation/` unter
`/System/Libraries/NovaLang/`, die der ursprüngliche Auftrag als Vorschlag
nennt. Die Quelldateien liegen aktuell nur im Repository (`toolchain/
stdlib/src/`), nicht zusätzlich auf dem NovaOS-Dateisystem selbst – das ist
Teil der noch offenen Phasen (siehe Abschnitt 11).

## 3. Aufbau einer NovaLang-Quelldatei (Bibliothek)

Jede Bibliothek ist eine ganz normale NovaLang-`.nova`-Datei. `novac.exe`
verlangt zwingend, dass die **erste** Function eines Moduls `Main` heißt
(siehe `NOVALANG_SPEC_v0.9.md`) – für eine Bibliothek bleibt das ein
harmloser, nie aufgerufener Platzhalter (die Bibliothek wird nie selbst als
Prozess gestartet). Die eigentlichen Bibliotheksfunktionen folgen danach:

```vb
Module Math
    Function Main() As Int32
        Return 0
    End Function

    Function Abs(x As Integer) As Int32
        If x < 0 Then
            Return 0 - x
        End If
        Return x
    End Function
End Module
```

**Compiler-Intrinsics** (siehe Auftrag Abschnitt 3) sind nur dort erlaubt,
wo technisch zwingend (hardwarenahe Operationen, z. B. `SysCall`,
`PeekInt`/`PokeInt`, `AddressOf`) – für normale Berechnungen (Arithmetik,
Vergleiche, Zeichenketten-Operationen) werden ausschließlich gewöhnliche
NovaLang-Sprachmittel verwendet, keine neuen Intrinsics erfunden.

## 4. Wichtiger ABI-Hinweis: Parameterübergabe

`novac.exe` übergibt Function-Parameter **nicht** über Stack oder
Register, sondern schreibt sie in feste, globale DATA-Slots (eine Zelle
pro deklarierter `Dim`/Parameter-Variable, siehe `int_var_addr()` in
`codegen_x86.c`). `Abs(x)` liest seinen Parameter direkt aus
`[DATA_VADDR+0]`. Wer eine importierte Bibliotheksfunktion mit echten
Argumenten aufrufen will (siehe Abschnitt 11, Phase 3), muss die
Argumente VOR dem Aufruf in die DATA-Slots der **Bibliothek** (nicht des
Aufrufers) schreiben – adressiert über deren bekannte `NC_LIB_DATA_VADDR`-
Basis plus Variablenindex.

## 5. Kompilierungsprozess

Eine Bibliothek wird in drei Schritten gebaut (aktuell noch **manuell/per
Skript**, nicht automatisiert in `scripts/build-novaos.ps1` – siehe
Abschnitt 11, Phase 6):

```powershell
# 1. NovaLang -> rohe Maschinencode-/Daten-Dateien + Symboltabelle
novac.exe toolchain/stdlib/src/Math/Math.nova -o build/stdlib/Math/Math `
    --library --symbols build/stdlib/Math/Math.symbols

# 2. Export-Tabelle bauen (ordinal-basiert, EIN Eintrag pro exportierter
#    Function, je ein 8-Byte little-endian u64 = ABSOLUTE Adresse aus der
#    Symboltabelle von Schritt 1 - "nef" hat noch keinen Komfortbefehl
#    dafuer, siehe Abschnitt 11) - z.B. per kleinem Python-/PowerShell-Skript.

# 3. Verpacken als NEF-Dynamic-Library ("rxs" = READ|EXEC|SHARED, siehe
#    nef.h NEF_SEC_FLAG_SHARED - echtes Seiten-Teilen zwischen allen
#    Importeuren dieser Bibliothek)
nef.exe link build/stdlib/Math/Math.nlm --entry 0x00600000 --flags lib `
    --section CODE:rxs:0x00600000:4096:build/stdlib/Math/Math.code.bin `
    --section DATA:rw:0x00490000:4096:build/stdlib/Math/Math.data.bin `
    --section EXPORTS:r:0:1:build/stdlib/Math/Math.exports.bin
```

`novac --symbols` schreibt pro Function eine Zeile `Name 0xADRESSE`
(bereits die ABSOLUTE Adresse inklusive der gewählten Basis) – die
Reihenfolge der Functions im Quelltext bestimmt die Ordinal-Zuordnung in
Schritt 2 (Ordinal 0 = erste exportierte Function nach `Main`, usw.).

## 6. Statische und dynamische Einbindung

Jeder Import ist in diesem Kernel-Modell **dynamisch** im Sinn von "zur
Ladezeit aufgelöst" – es gibt (noch) keinen separaten statischen
Linking-Modus, der Bibliothekscode direkt in ein Executable einbettet.
Ein importierendes Programm referenziert eine Bibliothek über seine
MANIFEST-Section:

- **Per explizitem absolutem Pfad** (z. B. `/System/Libraries/NovaLang/
  Math.nlm`) – funktioniert immer.
- **Per blossem Namen** (z. B. nur `Math`) – wird automatisch zu
  `/System/Libraries/NovaLang/<Name>.nlm` aufgelöst (siehe
  `expand_library_path()`, `kernel/newkernel/nef_loader.c`). Das ist der
  empfohlene Weg für Standardbibliotheken: kein hartkodierter absoluter
  Pfad im Programm nötig.

Mehrfach-Import und Transitivität (eine Bibliothek, die selbst wieder
Bibliotheken importiert) werden unterstützt (siehe `nef_loader.h`
Dateikopf) – mit Zyklenerkennung und einer Tiefenobergrenze.

**Bewusst noch nicht umgesetzt:** eine NovaLang-Quellcode-Syntax für
Imports (z. B. ein `Import`-Schlüsselwort). Aktuell muss die MANIFEST/
IMPORTS/DATA(IAT)-Struktur eines importierenden Programms per `nef link`
nach dem Compilieren manuell ergänzt werden (siehe `toolchain/stdlib/
tests/MathUser.nova` als Beispiel) – das ist Phase 3 der offenen Arbeit
(Abschnitt 11).

## 7. Installation auf dem NovaOS-Dateisystem

Aktuell (siehe Abschnitt 11, Phase 6 fehlt noch) wird jede Bibliothek als
Byte-Array in `kernel/newkernel/kmain.c` eingebettet (derselbe Mechanismus
wie jedes andere NEF-Testprogramm in dieser Codebasis – das `novafs put`-
Host-Werkzeug hat einen bekannten Schreibbug, siehe
`feedback_novafs_host_tool_write_bug.md`) und bei **jedem Boot** per
`novafs_create()`/`novafs_write()` echt unter `/System/Libraries/
NovaLang/<Name>.nlm` installiert – mit "immer löschen+neu anlegen" (nicht
"nur falls fehlend"), damit eine geänderte Quelldatei beim nächsten Build
tatsächlich wirkt (siehe Abschnitt 9, Testverfahren).

## 8. Abhängigkeitsverwaltung

Abhängigkeiten zwischen Bibliotheken werden über die MANIFEST-Section
jeder Bibliothek ausgedrückt (dieselbe Mechanik wie bei einem
importierenden Executable, siehe Abschnitt 6) – eine Bibliothek kann
selbst wieder Bibliotheken importieren (Transitivität). Es gibt aktuell
**keine** automatische Erkennung von "Bibliothek X geändert → baue alle
Programme neu, die X importieren" (siehe Abschnitt 11, Phase 6).

## 9. ABI- und Versionsverwaltung

Der NEF-Header trägt bereits `version_major`/`version_minor` und
`min_os_version` (siehe `nef.h`) – diese Felder werden für Bibliotheken
aktuell nicht über die bereits vorhandene generische NEF-Versionsprüfung
hinaus ausgewertet. Es gibt noch **keine** semantische Versionsnummer pro
Standardbibliothek und keine ABI-Kompatibilitätsprüfung zwischen einer
Bibliotheksversion und den Programmen, die sie importieren (siehe
Abschnitt 11, Phase 5).

## 10. Signatur- und Integritätsmechanismen

NEF hat bereits einen Signaturmechanismus (`NEF_FLAG_SIGNED`,
`nef_verify_signature()`, siehe `nef.h` – "symmetrische Dev-Signatur,
keine PKI", ehrlich so benannt) – dieser wird für Standardbibliotheken
aktuell nicht erzwungen. Es gibt keine Pflicht-Signierung für Dateien
unter `/System/Libraries/`. Siehe Abschnitt 11, Phase 5.

## 11. Bekannte Grenzen / offene Phasen

Diese Standardbibliothek ist als **kontinuierlich wachsender** Bestandteil
von NovaOS angelegt (siehe `AGENTS.md`-Regel) – folgende Teile des
ursprünglichen Auftrags sind bewusst noch nicht umgesetzt, nicht
vorgetäuscht:

- **Phase 3 – Quellcode-Import-Syntax:** kein `Import`-Sprachschlüsselwort,
  MANIFEST/IMPORTS müssen nach dem Compilieren manuell per `nef link`
  ergänzt werden.
- **Phase 5 – Versions-/ABI-/Signaturpflicht:** vorhandene NEF-Mechanismen
  werden für Bibliotheken noch nicht verbindlich erzwungen.
- **Phase 6 – inkrementelles Build-System:** der Bau einer Bibliothek
  (Abschnitt 5) ist noch nicht in `scripts/build-novaos.ps1` automatisiert
  (kein Change-Detection, kein Abhängigkeitsgraph, keine automatische
  Neukompilierung abhängiger Programme).
- **Mehrfach-Bibliotheks-Adresskonflikte:** importiert ein Programm mehr
  als eine mit `--library` compilierte Bibliothek gleichzeitig, teilen
  sich aktuell ALLE Bibliotheken dieselben `NC_LIB_*_VADDR`-Adressen –
  das funktioniert nur, solange jede importierte Bibliothek ihre
  DATA/RODATA-Sections NICHT tatsächlich benutzt (wie `Math.nova`, dessen
  DATA-Nutzung rein intern/privat bleibt) oder nur eine gleichzeitig
  importiert wird. Eine echte Mehrfach-Bibliotheks-Adressvergabe ist noch
  nicht gebaut.
- **Namens-basiertes Symbol-Lookup:** Exporte werden weiterhin per Ordinal
  (Positionsindex), nicht per Name aufgelöst.
- **Weitere Standardbibliotheken** (String/Array/Console/Convert/Memory/
  Random/Collections/IO/Time/System) sind noch nicht geschrieben – `Math`
  ist bewusst die erste, kleine, repräsentative Bibliothek.

## 12. Testverfahren

Siehe `kernel/newkernel/nef_loader.c`:
`nef_loader_self_test_stdlib_discovery()` (automatisches Auffinden per
blossem Namen, mit einer synthetischen Testbibliothek) und den
Math-spezifischen Boot-Beweis in `kmain.c` (installiert `Math.nlm` echt,
lädt `MathUser.nef`, vergleicht die aufgelösten Adressen von `Abs`/`Max`/
`Min` gegen die tatsächlichen, per `novac --symbols` ermittelten Werte –
kein hartkodierter Testwert).

Ein expliziter Testlauf "Quelle ändern → neu bauen → neu starten →
beweisen, dass die Änderung wirkt → noch ein Neustart für Persistenz"
(Auftrag Abschnitt 9) ist Teil von Phase 8 (siehe Abschnitt 11) – die
zugrundeliegende Infrastruktur dafür (immer "löschen+neu anlegen" statt
"nur falls fehlend", echte NovaFS-Persistenz über Rebuilds hinweg) steht
bereits und ist mehrfach indirekt bewiesen.

## 13. Fehlerbehandlung

Jeder Lade-/Auflösungsfehler liefert einen spezifischen `NEF_LOAD_ERR_*`-
Code (siehe `nef_loader.h`) – u. a. `NEF_LOAD_ERR_LIBRARY_OPEN` (Datei
nicht auffindbar, auch nach automatischem Auffinden), `NEF_LOAD_ERR_
LIBRARY_OVERLAP` (Adresskonflikt, siehe Abschnitt 1), `NEF_LOAD_ERR_
LIBRARY_CYCLE` (zyklische Abhängigkeit), `NEF_LOAD_ERR_IMPORT_UNRESOLVED`
(Ordinal außerhalb der Export-Tabelle). Kein stiller Fallback auf eine
veraltete oder teilweise geladene Bibliothek – ein Fehler bricht den
gesamten Ladevorgang ab und gibt bereits zugeteilte Ressourcen
(physische Seiten, Cache-Referenzen) vollständig zurück.
