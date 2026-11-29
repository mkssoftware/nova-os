# NovaLang Spec v0.24 — Sqrt-Intrinsic (echte sqrtsd-Hardwareinstruktion)

Teil des "Nova Standard Library"-Auftrags (2026-11-28), Baustein (1)
nach v0.23 ("Double-Funktionsparameter und -Rückgabewerte"). Ermöglicht
echte Wurzelfunktionen (`Sqrt`, `ReciprocalSqrt`, `Hypot`) in
Nova.Math/Powers, ohne eine erfundene Software-Implementierung zu
brauchen.

## Neu in v0.24

### `Sqrt(Literal|Variable)` als DblTerm

```
Dim a As Double = 0.0
a = Sqrt(16.0)        ' = 4.0, Sqrt als ERSTER Term
Dim b As Double = 0.0
b = 1.0 + Sqrt(9.0)    ' = 4.0, Sqrt als SPAETERER Term einer Kette
```

Kompiliert zur echten x86-SSE2-Instruktion `sqrtsd` (IEEE-754-korrekt
gerundet) - KEIN Software-Fallback, KEINE Taylor-Reihe/Newton-Raphson-
Annäherung. Das ist dieselbe Kategorie wie die seit v0.22 bestehenden
`+`/`-`/`*`/`/` (ebenfalls direkte SSE2-Instruktionen, keine Bibliotheks-
aufrufe) - `sqrtsd` ist genauso eine normale FPU-Instruktion wie
`addsd`/`mulsd`, kein "verstecktes C" im Sinne des Auftrags.

**Bewusst NUR ein einzelner Wert als Argument** (Literal oder bereits
bekannte Double-Variable), KEIN verschachtelter Ausdruck - `Sqrt(a*a +
b*b)` geht NICHT direkt, braucht einen `Dim`-Zwischenschritt:

```
Dim sumSq As Double = 0.0
sumSq = xSq
sumSq = sumSq + ySq
Dim h As Double = 0.0
h = Sqrt(sumSq)
```

### Codegen (Register-Allokation)

- Als ERSTER Term einer `DblExpr`: Operand direkt nach `XMM0` laden,
  `sqrtsd xmm0, xmm0` in-place - das Ergebnis WIRD der laufende
  Akkumulator, kein Extra-Schritt nötig.
- Als SPÄTERER Term: Operand nach `XMM1` laden (der laufende `XMM0`-
  Akkumulator darf nicht überschrieben werden), `sqrtsd xmm1, xmm1`,
  dann per Register-Register-Operation (`addsd`/`subsd`/`mulsd`/`divsd
  xmm0, xmm1`) mit dem Akkumulator verknüpft - kein Umweg über eine
  DATA-Adresse.
- Neuer genereller Baustein: `emit_sse_op_reg()` (Register-Register-SSE,
  ModRM mod=11) ergänzt das bisherige `emit_sse_op_mem()` (Register-
  Speicher, ModRM mod=00/disp32).

## Bewusste Grenzen dieser Version

- Nur `Sqrt` - `Cbrt`/`Root`/`Pow`/`Exp`/`Log` bleiben offen (brauchen
  entweder weitere Hardware-Intrinsics, die x86 nicht direkt hat
  [`Pow` mit beliebigem Exponenten, allgemeine `Exp`/`Log`], oder eine
  echte Taylor-Reihen-/Reduktions-Implementierung in NovaLang selbst -
  beides eigene, größere Bausteine).
- Kein verschachtelter Ausdruck als `Sqrt`-Argument (siehe oben).
- `Sqrt` ist in `DblExpr`-Kontext ein reserviertes Schlüsselwort (wie
  `ToInt`, `AddressOf`, `PeekInt`) - eine gleichnamige Double-Variable
  wäre nicht ansprechbar (kommt in der Praxis nicht vor).

## Beweisprogramm

`novalang/examples/hello_sqrt.nova`: `Sqrt(16.0) = 4.0` (erster Term),
`1.0 + Sqrt(9.0) = 4.0` (späterer Term in einer Kette) - beide Pfade per
Disassembly UND per If/WriteLine-Laufzeitbeweis bestätigt, boot-
verifiziert in `kmain.c` (Debug und Release, 0 FEHLGESCHLAGEN).

## Erste echte Nutzung in der Nova Standard Library

`toolchain/nova-stdlib/src/Math/Powers.nova` (Nova.Math Abschnitt 4,
Teilmenge): `Sqrt`, `Square`, `Cube`, `Reciprocal`, `ReciprocalSqrt`,
`Hypot` - installiert unter `/System/libary/standart/Math/Powers.nlm`.
`Pow`/`Cbrt`/`Root`/`Exp`/`Exp2`/`Exp10`/`ExpM1` bleiben offen (siehe
Grenzen oben).
