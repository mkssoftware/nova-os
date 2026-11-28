# NovaLang 0.18 – `Structure` (Const-Behälter), `--ref`-Konstantenbibliotheken, qualifizierte Bezeichnerpfade

Baut auf v0.17 auf. Direkte Folge-Iteration auf Nutzerwunsch ("mach
weiter ... der Code für die StandardLibrary ist neu geprüft") - schliesst
die in v0.17 noch offene Luecke `Nova.Types.Int32.MinValue` aus
`toolchain/Test/main.nova`, OHNE echte Mehrdatei-Kompilation zu
erfinden (die bleibt bewusst weiterhin nicht vorhanden).

## 1. Qualifizierte Bezeichnerpfade in Ausdruecken (`parse_var_ref()`)

Jede Stelle, an der bisher ein einzelner `Ident` als Integer-Variable
gelesen wurde (`IntExpr`-Term, `If`/`While`-Bedingung links UND rechts,
`SysCall`/`PokeInt`/Funktionsaufruf-Argument), akzeptiert jetzt
`Ident ("." Ident)*`:

```
If value = Nova.Types.Int32.MinValue Then
```

- **Kein Punkt** (der ganz ueberwiegende Normalfall): verhaelt sich
  BYTE-IDENTISCH zu v0.1-v0.17 - `lookup_var()` (gemangelter
  Funktionsparameter zuerst, dann Klarname).
- **Mit Punkt**: kann KEIN Funktionsparameter sein (die sind immer
  einteilig) - wird NUR gegen bereits bekannte ABSOLUTE
  `int_var_names`-Eintraege aufgeloest, typischerweise eine per `--ref`
  importierte Bibliothekskonstante (siehe Abschnitt 3).

Kein Backtracking noetig: nach einem Bezeichnerpfad folgt in JEDER
bestehenden Grammatikstelle niemals ein weiterer `.` - greedy
Konsumieren ist daher immer sicher.

## 2. `Structure <Name> ... End Structure`

**NUR innerhalb einer `--ref`-Referenzdatei erkannt** (siehe Abschnitt
3), NICHT in der eigentlichen Hauptdatei. Reiner Const-Behaelter -
keine Felder, keine Instanziierung, kein echter Typ:

```
Namespace Nova.Types
    Public Structure Int32
        Public Const MinValue As Integer = -2147483647 - 1
        Public Const MaxValue As Integer = 2147483647
    End Structure
End Namespace
```

Jede `Const` darin wird unter ihrem vollqualifizierten Namen
(`"Namespace.Structure.Const"`, z.B. `"Nova.Types.Int32.MinValue"`) im
selben `int_var_*`-Namensraum abgelegt wie eine gewoehnliche Modul-
Const - Codegen behandelt beide Faelle IDENTISCH (siehe
`NOVALANG_SPEC_v0.17.md` Abschnitt 3).

**Bewusst NICHT unterstuetzt:** Felder, Methoden, Instanziierung
(`Dim p As Punkt`), verschachtelte Structures, Structures INNERHALB
eines Module. Eine reine Structure-Datei ist deshalb weiterhin KEIN
eigenstaendiges Programm - `novac integer.nova -o ...` direkt
aufgerufen schlaegt nach wie vor (jetzt korrekt) mit `"'Function Main'
fehlt"` fehl, nicht mit `"'Module' erwartet"`.

## 3. `--ref <datei>` (novac-CLI, wiederholbar, bis zu 16)

```
novac main.nova -o ausgabe --ref integer.nova
```

Jede Referenzdatei wird VOR der Hauptdatei vollstaendig als EIGENER,
schmaler Grammatik-Durchlauf verarbeitet (`scan_const_library()` in
parser.c, tauscht voruebergehend den Parser-Lexer aus und stellt ihn
danach wieder her) - erkennt NUR `Namespace ... (Structure ... (Const
...)* End Structure)* End Namespace`. **Jeder andere Inhalt (z. B. ein
`Module`, eine `Function`) ist ein ECHTER Fehler**, kein
stillschweigend ignoriertes "unbekanntes Konstrukt" - eine
Referenzdatei ist syntaktisch kein normales NovaLang-Programm, sondern
IMMER eine reine Konstantenbibliothek.

Ihre Consts landen VOR dem Parsen der Hauptdatei im selben
`NcModule::int_var_*` - deshalb kann die Hauptdatei sie sofort per
qualifiziertem Bezeichnerpfad (Abschnitt 1) referenzieren. Ein Fehler
in einer Referenzdatei wird mit vorangestelltem Dateinamen gemeldet
(`"<pfad>: Zeile N: ..."`), damit klar ist, in WELCHER Datei das
Problem liegt.

**Das ist bewusst KEINE allgemeine Mehrdatei-Kompilation**: keine
Functions, kein `Dim`, kein Laufzeitzustand aus einer Referenzdatei -
nur Compile-Zeit-Ganzzahlkonstanten. `novac` bleibt fuer ausfuehrbaren
Code strikt Ein-Datei-only.

## 4. NovaStudio-Projektsystem: `ReferenceFiles`

`.nproj` kennt jetzt ein optionales `"ReferenceFiles": [...]`-Feld
(`NovaProject.cs`) - eine Liste projektrelativer Pfade zu Const-
Bibliotheksdateien. `OnBuildClick` (`MainWindow.xaml.cs`) haengt fuer
JEDE davon `--ref "<pfad>"` an den `novac`-Aufruf an, aber NUR wenn die
aktuell im Editor geoeffnete/gebaute Datei tatsaechlich die
`MainFile` des geladenen Projekts ist (sonst keine Referenzen - ein
Build einer projektfremden Datei bekommt keine falschen `--ref`s
untergeschoben). `toolchain/Test/StdLibary.nproj` nutzt das bereits:
`"ReferenceFiles": ["integer.nova"]`.

## 5. Verifikation

- `toolchain/Test/main.nova` (Nutzerstand nach eigener Ueberarbeitung:
  `Main()` hinzugefuegt, Rueckgabetypen auf `Int32` korrigiert, Double-
  PI auskommentiert, `Types.Int32.MinValue` zu
  `Nova.Types.Int32.MinValue` voll qualifiziert) kompiliert mit
  `--ref integer.nova` jetzt bis GENAU zur naechsten echten Luecke
  durch: `Zeile 35: Anweisung erwartet` bei `Throw New
  OverflowException(...)` - `Namespace`/`Public`/mehrzeilige Parameter/
  `Nova.Types.Int32.MinValue` sind ALLE aufgeloest, nur `Throw`/`New`
  (Exceptions) fehlen noch.
- Eigenes End-to-End-Testpaar (`Structure`-Bibliothek + Hauptdatei mit
  `If Nova.Types.Int32.MaxValue > x Then`) kompiliert fehlerfrei (CODE/
  RODATA/DATA-Sections erzeugt, 12 Byte DATA = 3 Integer-Slots: `x` +
  beide importierten Consts).
- Unbekannte qualifizierte Konstante schlaegt korrekt mit "unbekannte
  Integer-Variable in Bedingung" fehl.
- Eine Referenzdatei ohne `Namespace` (z. B. ein normales `Module ...`)
  schlaegt korrekt mit vorangestelltem Dateinamen fehl.
- **Regressionstest:** alle 8 boot-verifizierten `novalang/examples/
  *.nova` UND alle drei v0.17-Testprogramme kompilieren unveraendert
  fehlerfrei weiter.
- NovaStudio (`dotnet build`) weiterhin 0 Warnungen/0 Fehler.

## 6. Explizit weiterhin NICHT Teil dieser Version

- **`Double`** - `main.nova`s PI-Konstante bleibt auskommentiert.
- **`Throw New <Exception>(...)`** - naechste konkrete Luecke in
  `main.nova` (Zeile 35), kein Exception-/Control-Flow-Mechanismus.
- **Echte Mehrdatei-Kompilation/-Linking** - `--ref` deckt NUR
  Compile-Zeit-Konstanten ab, keine geteilten Functions/Typen/
  Laufzeitzustand zwischen Dateien.
- **Structure mit Feldern/Instanziierung** - weiterhin kein Typsystem.
