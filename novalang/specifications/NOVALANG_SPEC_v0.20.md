# NovaLang 0.20 – `Const ... As Double` (reine Compile-Zeit-Gleitkommakonstante)

Baut auf v0.19 auf. Setzt die auskommentierte `PI`-Zeile in
`toolchain/Test/main.nova` real um - OHNE eine erfundene Laufzeit-
Gleitkomma-Unterstuetzung (kein FPU-Codegen, siehe Abschnitt 3 fuer die
bewusste Grenze).

## 1. Gleitkommaliteral (`TOK_FLOAT`, Lexer)

`nc_lexer_next()` erkennt jetzt `<Ziffern> "." <Ziffern>` (z. B.
`3.141592653589793`) als eigenes `TOK_FLOAT` (`double float_val`,
`strtod()`). Ein Punkt OHNE folgende Ziffer bleibt unveraendert
`TOK_DOT` (z. B. in einem qualifizierten Bezeichnerpfad, v0.18) - keine
Interferenz, da ein solcher Punkt im Quelltext nie direkt auf eine
Ziffer folgt.

## 2. `Const <Ident> As Double = [-]<Literal>`

```
Public Const PI As Double = 3.141592653589793
Const Negativ As Double = -2.5
```

Landet in einer EIGENEN Tabelle (`NcModule::double_var_names/
double_var_initial`, Limit 16) - NICHT in `int_var_*` wie Integer-
Const/Dim. Bewusst NUR ein einzelnes Literal mit optionalem fuehrendem
Minus (keine `+`/`-`-Kette wie bei `ConstIntExpr`) - main.nova braucht
nur das eine `PI`-Literal, eine Verkettung bleibt ungenutzt-erfunden
und damit einer spaeteren Version vorbehalten.

**Es gibt bewusst KEIN `Dim ... As Double`** (schreibbare Laufzeit-
Variable): ohne jede FPU-Codegenerierung waere sie niemals lesbar/
nutzbar - toter Code. Eine Double-Deklaration ist daher IMMER eine
`Const`.

## 3. Verwendung: NUR über Zeichenkettenverkettung

```
Console.WriteLine("Pi = " & PI)
```

`parse_string_expr()` (StringExpr, seit v0.2) versucht einen
unbekannten Bezeichner jetzt ZUSAETZLICH als Double-Const - gefunden,
wird ihr Wert EINMALIG zur Compile-Zeit per `snprintf("%.15g", ...)`
in seine Dezimaldarstellung formatiert und wie ein gewoehnliches
String-Literal behandelt. **Keine neue Codegen-Logik**: `codegen_x86.c`
sieht `double_var_*` nie - eine Double-Const ist, sobald sie in einem
`StringExpr` auftaucht, bereits restlos zu Text aufgeloest, exakt wie
ein `"..."`-Literal.

Verifiziert (eigenes Testprogramm): `Console.WriteLine("Pi = " & PI)`
mit `PI = 3.141592653589793` erzeugt in RODATA tatsaechlich den Text
`"Pi = 3.14159265358979\r\n"`; `Negativ As Double = -2.5` erzeugt
`"Negativ = -2.5\r\n"`.

## 4. Verifikation

- Eigenes Testprogramm (zwei `Const ... As Double`, beide per `&` in
  `Console.WriteLine` ausgegeben) kompiliert fehlerfrei; RODATA-Inhalt
  per Hex-/Text-Dump bestaetigt.
- **Regressionstest:** alle 8 boot-verifizierten `novalang/examples/
  *.nova`-Programme UND `toolchain/Test/main.nova` (mit `--ref
  integer.nova`) kompilieren unveraendert fehlerfrei weiter - das neue
  `TOK_FLOAT`-Lexing aendert an keiner bestehenden Ganzzahl-/
  Bezeichnerpfad-Stelle etwas.
- NovaStudio (`dotnet build`) weiterhin 0 Warnungen/0 Fehler; `Double`
  ist in Syntaxhervorhebung/IntelliSense/Sprachreferenz als Const-NUR-
  Typ dokumentiert (nicht als vollwertiger Typ wie `Integer`).

**Nicht angefasst:** `toolchain/Test/main.nova`s PI-Zeile bleibt
bewusst auskommentiert - das Aktivieren ist die Entscheidung des
Nutzers, nicht etwas, das dieser Schritt eigenmaechtig vornimmt. Mit
dieser Version WUERDE sie (bei der dort verwendeten Punkt-Dezimalzahl,
NICHT der daruntergeschriebenen Komma-Variante) jetzt fehlerfrei
kompilieren.

## 5. Explizit weiterhin NICHT Teil dieser Version

- **Echte Laufzeit-Gleitkommaarithmetik** (x87/SSE2-Codegen, `Dim ...
  As Double`, Double-Funktionsparameter/-Rueckgabewerte, Double in
  `If`/`While`-Bedingungen oder `IntExpr`) - bleibt vollstaendig
  ausserhalb dieser Version.
- **Double in `--ref`-Referenzdateien** (`scan_const_library()`, v0.18)
  - dort weiterhin NUR Integer-Consts, nicht gebraucht.
- **`+`/`-`-Verkettung in einem Double-Const-Ausdruck** - nur ein
  einzelnes (ggf. negiertes) Literal.
