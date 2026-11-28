# NovaLang Spec v0.22 — Echte Laufzeit-Gleitkomma-Arithmetik (Double)

Teil des "Nova Standard Library"-Auftrags (2026-11-28): fast die gesamte
geforderte Nova.Math-Bibliothek (Konstanten wie PI, Sqrt, Potenzen,
Logarithmen, Trigonometrie, Rundung, Interpolation, Statistik, Geometrie)
braucht echte IEEE-754-Gleitkomma-Arithmetik zur Laufzeit. Vor dieser
Version gab es dafuer NICHTS: `TOK_FLOAT`/`Const ... As Double` (v0.20)
waren rein compile-time und wurden NUR in einen String formatiert (siehe
ast.h-Kommentar zu `double_var_*`) - keine FPU/SSE2-Codegenerierung, keine
Laufzeit-Variable, keine Arithmetik.

## Neu in v0.22

### 1. `Dim x As Double = DblExpr`

Erzeugt eine ECHTE Laufzeit-Gleitkommavariable (8-Byte-IEEE-754-Slot in
der DATA-Section, direkt hinter den Integer-Slots, siehe codegen_x86.c
`dbl_region_base()`) - ANDERS als die weiterhin bestehende, rein
compile-time-aufgeloeste `Const x As Double = Literal` (v0.20, siehe
NOVALANG_SPEC_v0.20.md, unveraendert).

```
Dim a As Double = 3.5
Dim b As Double = 2.25
```

### 2. `x = DblExpr` (Zuweisung an eine bereits deklarierte Double-Variable)

```
Dim c As Double = a + b * 2.0 - 1.0 / 4.0
```

`DblExpr := DblTerm (("+" | "-" | "*" | "/") DblTerm)*`
`DblTerm := FloatLiteral | IntLiteral (nach double promoviert) | Ident (Double-Variable)`

**Links-nach-rechts ausgewertet, OHNE Operator-Praezedenz** (bewusst
analog zur bestehenden `IntExpr`-Kette, die ebenfalls keine Praezedenz
kennt) - `a + b * 2.0` bedeutet `(a + b) * 2.0`, NICHT die ueblichen
Punkt-vor-Strich-Regeln. Eine spaetere Version kann Praezedenz/Klammern
nachruesten, sobald ein Baustein das tatsaechlich braucht.

Codegen: XMM0-Akkumulator, `movsd`/`addsd`/`subsd`/`mulsd`/`divsd` gegen
eine absolute Adresse (Double-Variable ODER ein Literal, das dafuer
8-Byte-ausgerichtet in den RODATA-Pool gelegt wird - derselbe Puffer wie
String-Literale, nur mit rohen IEEE-754-Bytes statt Text).

### 3. `x = ToInt(DblExpr)` (Gleitkomma -> Ganzzahl)

Bruecke zurueck in die bestehende Integer-/If-/WriteLine-Welt: `x` MUSS
bereits per `Dim x As Integer` deklariert sein. Konvertiert per
`cvttsd2si` (Abschneiden Richtung Null, wie C `(int)double` - KEIN
Runden). Es gibt in dieser Version absichtlich KEINE eigene
Double-Vergleichsinstruktion (`If a > b Then` mit Double-Operanden) -
`ToInt` plus die bestehende Integer-`If`-Maschinerie reicht, um
Testprogramme zu schreiben, die beweisen, DASS die SSE2-Arithmetik
tatsaechlich lief, ohne diese zusaetzliche Flaeche jetzt schon zu
brauchen.

## Bewusste Grenzen dieser Version (fuer spaetere Bausteine)

- **Keine Operator-Praezedenz/Klammern** in `DblExpr` (siehe oben).
- **Keine Double-Funktionsparameter/-Rueckgabewerte** - Functions bleiben
  bei `Integer`-Parametern und `Int32`-Rueckgabe (siehe
  NOVALANG_SPEC_v0.9.md). Math-Functions wie `Sqrt`/`Sin` brauchen das -
  naechster Baustein.
- **Keine Double-Vergleichsoperatoren** (`If`/`While` mit Double-Operanden).
- **Kein `PeekDouble`/`PokeDouble`** fuer Puffer.
- **Keine transzendenten Funktionen** (Sqrt/Sin/Cos/Log/...) - die
  brauchen entweder eigene Compiler-Intrinsics (x87 `fsqrt`/`fsin`/...)
  oder eine echte NovaLang-Implementierung (Taylor-Reihen/CORDIC) auf
  Basis von +,-,*,/ - beides noch offen.
- Max. 32 Laufzeit-Double-Variablen pro Modul (willkuerliche, aber
  grosszuegige Grenze, analog zum bestehenden 64er-Integer-Limit).

## Beweisprogramm

`novalang/examples/hello_double.nova` (Phase "Nova Standard Library",
Baustein Nova.Math/Gleitkomma-Fundament): berechnet
`c = a + b * 2.0 - 1.0 / 4.0` mit `a=3.5`, `b=2.25` (erwartet `c=2.625`,
LINKS-NACH-RECHTS: `((((3.5+2.25)*2.0)-1.0)/4.0`), konvertiert per
`ToInt` nach `truncated` (erwartet `2`) und gibt per bestehendem
If/WriteLine aus, ob der Wert dem erwarteten Ergebnis entspricht -
boot-verifiziert in kmain.c.
