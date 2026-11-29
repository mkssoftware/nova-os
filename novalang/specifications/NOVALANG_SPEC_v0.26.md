# NovaLang Spec v0.26 — ToDouble-Intrinsic (echte cvtsi2sd-Hardwareinstruktion)

Teil des "Nova Standard Library"-Auftrags (2026-11-28). Ergänzt die seit
v0.22 bestehende `ToInt(DblExpr)`-Brücke (Double → Integer, `cvttsd2si`)
um ihre Umkehrung.

## Neu in v0.26

### `ToDouble(IntExpr)` als DblTerm

```
Dim a As Double = 0.0
a = ToDouble(21)                  ' = 21.0, ToDouble als ERSTER Term
Dim b As Double = 0.0
b = 1.5 + ToDouble(2 + 3)          ' = 6.5, ToDouble als SPAETERER Term
```

Kompiliert zur echten x86-SSE2-Instruktion `cvtsi2sd` (IEEE-754-korrekt).
**Anders als `Sqrt(...)` darf das Argument ein BELIEBIGER `IntExpr` sein**
(nicht nur ein einzelner Wert) - der volle `+`/`-`/`*`/`/`/`%`-Ausdruck
wird zunächst per `emit_int_expr()` nach `EAX` berechnet, dann konvertiert.

### Codegen

- Als ERSTER Term einer `DblExpr`: `IntExpr` nach `EAX`, `cvtsi2sd xmm0,
  eax` - das Ergebnis WIRD der Akkumulator.
- Als SPÄTERER Term: `IntExpr` nach `EAX`, `cvtsi2sd xmm1, eax`, dann
  Register-Register-Verknüpfung mit dem `XMM0`-Akkumulator (wie bei
  `Sqrt`, siehe NOVALANG_SPEC_v0.24.md).

## Warum das gebraucht wird

`ToInt(DblExpr)` (v0.22) allein reicht nicht für echte `Floor`/`Ceiling`/
`Round`/`Truncate`-Implementierungen, die einen `Double` zurückgeben
müssen (nicht einen `Integer`) - ohne `ToDouble` gäbe es keinen Weg,
nach einer Ganzzahl-Zwischenberechnung wieder einen echten `Double`-Wert
zu erzeugen.

## Beweisprogramm

`novalang/examples/hello_todouble.nova`: `ToDouble(21) = 21.0` (erster
Term), `1.5 + ToDouble(2+3) = 6.5` (späterer Term, mit echtem `IntExpr`
als Argument) - per Disassembly bestätigt.

## Erste echte Nutzung in der Nova Standard Library

`toolchain/nova-stdlib/src/Math/Rounding.nova` (Nova.Math Abschnitt 3):
`Truncate`, `Fraction`, `Floor`, `Ceiling`, `Round` - installiert unter
`/System/libary/standart/Math/Rounding.nlm`. `RoundTo`/`FloorTo`/
`CeilingTo`/`Quantize` bleiben offen (Rundung auf ein Vielfaches - eigener
Folgebaustein).
