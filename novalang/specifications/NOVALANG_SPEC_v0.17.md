# NovaLang 0.17 – Namespace/Public/Private/Const, mehrzeilige Parameterlisten

Baut auf v0.1-v0.16 auf. Erster Schritt Richtung der im hand-
geschriebenen Standardbibliothek-Testprojekt (`toolchain/Test/
StdLibary.nproj`, `main.nova`, `integer.nova`) verwendeten Sprach-
konzepte - auf Nutzerwunsch ("Beides, aber Compiler zuerst") ECHT im
Compiler (`novac.exe`), nicht nur in NovaStudios Tooling. Bewusst klein
und einzeln verifiziert gehalten, siehe Abschnitt 5 fuer das, was
NOCH NICHT Teil dieser Version ist.

## 1. `Namespace <Name> ... End Namespace`

Optionale Umschliessung GENAU EINES `Module ... End Module` pro Datei:

```
Namespace Nova.Types
    Module Int32Helpers
        ...
    End Module
End Namespace
```

`<Name>` ist ein punktgetrennter Bezeichnerpfad (`Ident ("." Ident)*`,
z.B. `Nova` oder `Nova.Types`) und wird als zusammengesetzter String in
`NcModule::namespace_name` abgelegt (`NULL` ohne Namespace-Umschliessung,
wie bei jedem v0.1-v0.16-Programm).

**Rein strukturell.** Codegen und Variablenaufloesung (`lookup_var()`)
ignorieren `namespace_name` vollstaendig - es gibt noch KEINE echte
Mehrdatei-Kompilation und damit keinen Mechanismus, ueber den ein
anderes `.nova`-File `Nova.Types.Int32.MinValue` tatsaechlich
aufloesen koennte. Das bleibt eine spaetere Version.

## 2. `Public`/`Private`

Optionale Sichtbarkeitsmodifikatoren vor `Module`, `Function` und
`Const` (z.B. `Public Module Math`, `Public Function Max(...)`,
`Public Const PI As Integer = ...`). Werden geparst und verworfen
(`skip_optional_visibility()`) - **NICHT erzwungen**. Es gibt noch kein
Zugriffskontrollsystem ueber Modul-/Namespace-Grenzen hinweg (und ohne
Mehrdatei-Kompilation auch keinen Ort, an dem eine Verletzung sichtbar
werden koennte). Ehrlich als geparst-aber-wirkungslos dokumentiert statt
vorzutaeuschen, es wuerde bereits etwas durchsetzen.

## 3. `Const <Ident> As Integer = <ConstIntExpr>`

Compile-time-konstante Ganzzahl, deklarierbar sowohl auf Modulebene
(zwischen/vor `Function`-Deklarationen) als auch innerhalb eines
Funktionskoerpers (wie `Dim`). Nutzt DENSELBEN `int_var_*`-Slot-
Mechanismus wie `Dim ... As Integer` (Codegen behandelt Const- und
Dim-Integer-Variablen IDENTISCH - ein fester 4-Byte-DATA-Section-Slot,
gleiche Adressberechnung), markiert den Slot aber zusaetzlich in
`NcModule::int_var_is_const[]`.

**Echt durchgesetzt** (anders als Public/Private): `parse_assign()`
lehnt jede Zuweisung an einen als `is_const` markierten Slot mit einem
Compile-Fehler ab ("Zuweisung an eine Const-Variable nicht erlaubt").

`ConstIntExpr` ist bewusst NUR eine compile-time ausgewertete
Ganzzahl-Literalkette mit optionalem fuehrendem unaerem Minus
(`-2147483647 - 1`, wie in `integer.nova`s `Int32.MinValue` gebraucht)
- keine Variablen, kein `Peek`/`AddressOf`, keine Laufzeitauswertung
(eine Const muss per Definition zur Compile-Zeit vollstaendig bekannt
sein). Nur `Integer` unterstuetzt (kein `Const ... As String`/`Double`
in dieser Version).

## 4. Mehrzeilige Parameterlisten/Aufrufe

`NcLexer::paren_depth` zaehlt offene `(`/`)` - innerhalb einer offenen
Klammer wird ein Zeilenumbruch wie gewoehnlicher Leerraum behandelt
(KEIN `TOK_NEWLINE`), z.B.:

```
Public Function Max(a As Integer,
                    b As Integer) As Int32
```

Gilt gleichermassen fuer Funktionsdeklarationen, `SysCall(...)`,
`PokeInt(...)` und jeden anderen bereits bestehenden geklammerten
Ausdruck - keine Sonderfallbehandlung je Konstrukt noetig, da die
Aenderung rein im Lexer sitzt.

## 5. Explizit NICHT Teil dieser Version

Mit Absicht aufgeschoben, nach Aufwand/Risiko geordnet die naechsten
Kandidaten:

- **`Structure ... End Structure`**: kein Typsystem, keine Felder,
  keine Instanziierung. `integer.nova` (reine `Structure Int32`-
  Konstantensammlung) kompiliert deshalb weiterhin NICHT - schlaegt
  ehrlich bei `Zeile 3: 'Module' erwartet` fehl (Structure statt
  Module als Top-Level-Container).
- **Namespace-/Struktur-qualifizierter Member-Zugriff**
  (`Types.Int32.MinValue`) - braucht ein echtes Typsystem UND
  Mehrdatei-Kompilation (aktuell kompiliert `novac` genau EINE Datei
  ohne jeden Import-/Verlinkungsmechanismus fuer Konstanten/Typen
  aus einer anderen Datei).
- **`Double`** (Gleitkommatyp) - `main.nova`s `Const PI As Double =
  3.14159...` schlaegt deshalb weiterhin ehrlich fehl (`Zeile 6:
  'Integer' erwartet`). Braucht echte FPU-Codegen-Unterstuetzung
  (x87 oder SSE2), nicht nur eine Parser-Erweiterung.
- **`Throw New <Exception>(...)`** - kein Exception-/Control-Flow-
  Mechanismus; `main.nova`s `Abs()`-Funktion braucht das.
- **Mehrdatei-Kompilation/Bibliotheks-Linking** - Voraussetzung dafuer,
  dass ein `Namespace`/`Structure` in einer Datei von einer ANDEREN
  Datei aus genutzt werden kann. `novac` bleibt Ein-Datei-only.

## 6. Verifikation

Drei isolierte, selbst geschriebene Testprogramme (NICHT die noch
nicht vollstaendig kompilierbaren `toolchain/Test/*.nova`-Dateien des
Nutzers) gegen den neu gebauten `novac.exe`:

1. `Namespace Nova.Demo` + `Public Module` + `Public Const Answer As
   Integer = -2147483647 - 1` + `Public Function Main()` - kompiliert
   fehlerfrei (Code/Rodata/Data-Sections erzeugt).
2. `Public Function Max(a As Integer,\n b As Integer) As Int32` -
   mehrzeilige Parameterliste kompiliert fehlerfrei.
3. `Const Limit As Integer = 10` gefolgt von `Limit = 20` -
   schlaegt wie gefordert mit "Zuweisung an eine Const-Variable nicht
   erlaubt" fehl.

**Regressionstest:** alle 8 bereits boot-verifizierten Programme unter
`novalang/examples/*.nova` (inkl. `NovaShell.nova`, `hello_vfs.nova`,
`hello_while.nova`, ...) kompilieren nach dieser Aenderung weiterhin
unveraendert fehlerfrei - keine Regression durch die Lexer-/Parser-
Erweiterung.
