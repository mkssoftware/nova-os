# NovaLang Spec v0.25 — Echte Ganzzahl-Multiplikation/-Division/-Modulo

Teil des "Nova Standard Library"-Auftrags (2026-11-28), Baustein (a)
nach v0.24 ("Sqrt-Intrinsic"). Vor dieser Version kannte `IntExpr`
(siehe NOVALANG_SPEC_v0.3.md) NUR `+`/`-`-Ketten - keine Multiplikation,
keine Division, kein Modulo. Fast die gesamte geforderte Nova.Math-
Zahlentheorie (GCD, LCM, Factorial, IsPrime, Binomial, ...) war damit
unmöglich.

## Neu in v0.25

`IntExpr := IntTerm (("+" | "-" | "*" | "/" | "%") IntTerm)*` - LINKS-
NACH-RECHTS, OHNE Operator-Präzedenz (bewusst wie `DblExpr`, siehe
NOVALANG_SPEC_v0.22.md).

```
Dim a As Integer = 17
Dim b As Integer = 5
Dim c As Integer = 0
c = a * b   ' 85
Dim d As Integer = 0
d = a / b   ' 3  (Abschneiden Richtung Null, x86 idiv-Semantik, wie C)
Dim e As Integer = 0
e = a % b   ' 2  (Rest, gleiches Vorzeichen wie der Dividend)
```

### Codegen

- `*`: `imul eax, [addr]` (Variable/Peek) oder `imul eax, eax, imm32`
  (Literal - x86 kennt kein "imul eax, imm32" als Zwei-Operanden-Form,
  daher die Drei-Operanden-Form).
- `/`/`%`: `cdq` (Vorzeichenerweiterung EAX→EDX:EAX, PFLICHT vor jedem
  `idiv`) gefolgt von `idiv [addr]` - Quotient landet in `EAX`
  (unverändert der Akkumulator), Rest in `EDX`. Bei `%` wird der Rest
  per `mov eax, edx` in den Akkumulator geholt. Ein Literal-Divisor
  braucht (anders als bei `*`) eine ADRESSE (`idiv` kennt kein
  Immediate) - landet dafür im RODATA-Pool, analog zum Double-Literal-
  Pool seit v0.22, nur mit rohen 4-Byte-Werten statt 8-Byte-IEEE-754.

## Bewusste Grenzen dieser Version

- Keine Division-durch-Null-Prüfung - erzeugt eine echte CPU-Exception
  zur Laufzeit (`#DE`), wie in C/x86 üblich. Eine Bibliotheksfunktion
  (z.B. `DivRem`) kann das später selbst prüfen; der rohe Operator tut
  es nicht (dieselbe Güteklasse wie der Rest des Compilers - siehe
  bereits dokumentierte Grenzen in NOVALANG_SPEC_v0.9.md etc.).
- Überlauf wird NICHT geprüft (32-Bit-Wraparound wie in C).

## Erste echte Nutzung in der Nova Standard Library

`toolchain/nova-stdlib/src/Math/NumberTheory.nova` (Nova.Math Abschnitt
10, Teilmenge): `GCD`, `LCM`, `Factorial`, `IsPrime`, `Fibonacci`,
`IsPowerOfTwo`, `NextPowerOfTwo`, `PreviousPowerOfTwo` - installiert
unter `/System/libary/standart/Math/NumberTheory.nlm`. `Binomial`/
`Permutation`/`NextPrime` bleiben bewusst offen (brauchen eine
überlauf-sichere Implementierung über `Factorial` hinaus - eigener
Baustein). `IsPowerOfTwo`/`NextPowerOfTwo`/`PreviousPowerOfTwo` sind
bewusst über Division/Multiplikation mit 2 implementiert (NICHT über
Bitoperationen - die gibt es in NovaLang noch nicht) - korrekt, nur
nicht bit-trick-optimiert.

## Beweisprogramm

`novalang/examples/hello_intmath.nova`: `17 * 5 = 85`, `17 / 5 = 3`,
`17 % 5 = 2` - per Disassembly UND Boot-Test bestätigt (Debug und
Release, 0 FEHLGESCHLAGEN).
