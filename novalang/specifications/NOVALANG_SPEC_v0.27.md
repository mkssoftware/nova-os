# NovaLang Spec v0.27 — PeekDouble/PokeDouble + PeekIntAt/PokeIntAt/PeekDoubleAt/PokeDoubleAt

Teil des Auftrags "beseitige alle durch fehlende Sprachfunktionen
blockierten Stellen der Nova Standard Library" (2026-12-05). Ergänzt die
seit v0.5/v0.7/v0.12/v0.15 bestehende Buffer/Peek/Poke-Familie
(`PeekInt`/`PeekByte`/`PokeInt`/`PokeByte`/`AddressOf`) um zwei neue
Fähigkeiten, die zusammen echte **Arrays und Mehrfach-Rückgabewerte über
Funktionsgrenzen hinweg** ermöglichen, ohne einen komplett neuen
Typ/ABI-Mechanismus zu erfinden.

## 1. `PeekDouble`/`PokeDouble` — 8-Byte-Breite für benannte Puffer

Exakte Spiegelung von `PeekInt`/`PokeInt` (benannter Puffer, Literal-
ODER Laufzeit-Variable-Byteoffset), aber für `Double` statt `Integer`
(`movsd` statt `mov`/`movzx`):

```novalang
Dim scratch As Buffer(16)
PokeDouble(scratch, 0, 3.5)
Dim a As Double = 0.0
a = PeekDouble(scratch, 0)          ' a = 3.5

Dim off As Integer = 8
PokeDouble(scratch, off, 7.25)      ' Laufzeit-Offset-Variable
```

`PeekDouble` ist (wie `Sqrt`) nur als EINZIGER Term einer `DblExpr`
erlaubt. Der Wert von `PokeDouble` ist dagegen ein VOLLER `DblExpr`
(nicht nur ein einzelner Wert) - kommt aus XMM0, nicht EAX.

**Erste echte Nutzung:** Bit-Ebene-Inspektion eines Double (siehe
Abschnitt 3 unten) - ein Double wird in einen Puffer gePoked, die Bytes
werden per `PeekInt` als rohe Integer-Bitmuster zurückgelesen.

## 2. `PeekIntAt`/`PokeIntAt`/`PeekDoubleAt`/`PokeDoubleAt` — generalisierte Adresse

Anders als die benannten Puffer-Varianten nehmen diese vier Formen
JEDEN `IntExpr` als Basisadresse UND als Byteoffset entgegen - nicht nur
einen zur Compile-Zeit bekannten Puffer:

```novalang
PeekIntAt(AddrExpr, OffsetExpr) As Integer
PokeIntAt(AddrExpr, OffsetExpr, ValueExpr)
PeekDoubleAt(AddrExpr, OffsetExpr) As Double
PokeDoubleAt(AddrExpr, OffsetExpr, DblExpr)
```

`AddressOf(buf)` (seit v0.5, zuvor nur fester Literal-Offset-Operand)
liefert eine Pufferadresse als GEWÖHNLICHEN `Integer`-Wert - der sich
jetzt wie jeder andere Integer als Function-PARAMETER weitergeben lässt.
Das macht es zum ersten Mal möglich, ein Array als Function-Argument zu
übergeben:

```novalang
Function Sum(addr As Integer, count As Integer) As Double
    Dim total As Double = 0.0
    Dim i As Integer = 0
    i = 0
    While i < count
        Dim off As Integer = 0
        off = i * 8
        Dim v As Double = 0.0
        v = PeekDoubleAt(addr, off)
        total = total + v
        i = i + 1
    End While
    Return total
End Function

Function Main() As Int32
    Dim data As Buffer(80)          ' 10 Doubles
    Dim a As Integer = 0
    a = AddressOf(data)
    PokeDoubleAt(a, 0, 1.0)
    PokeDoubleAt(a, 8, 2.0)
    Dim s As Double = 0.0
    s = Sum(a, 2)                   ' = 3.0
    Return 0
End Function
```

Ebenso lassen sich MEHRFACHE Rückgabewerte simulieren: der Aufrufer
reserviert einen Ausgabepuffer, übergibt dessen Adresse, die Function
schreibt per `PokeIntAt`/`PokeDoubleAt` mehrere Werte dort hinein:

```novalang
Function DivRem(a As Integer, b As Integer, outAddr As Integer) As Integer
    Dim q As Integer = 0
    q = a / b
    Dim r As Integer = 0
    r = a % b
    PokeIntAt(outAddr, 0, q)
    PokeIntAt(outAddr, 4, r)
    Return q
End Function
```

`PeekIntAt`/`PeekDoubleAt` sind (wie Peek mit Laufzeit-Offset-Variable)
nur als EINZIGER Term einer Expression erlaubt.

### Codegen (siehe codegen_x86.c)

Beide Werte (Addr, Offset) werden VOLLSTÄNDIG über `emit_int_expr()`
ausgewertet (beliebige Ausdrücke, nicht nur Literale/Variablen) - dafür
wird der Offset ZUERST nach EAX berechnet, über den ECHTEN x86-Stack
gerettet (`push`/`pop` - dieser Codegenerator benutzt den x86-Stack
SONST NIRGENDS, also keine Kollisionsgefahr), danach die Adresse nach
EAX berechnet, der gerettete Offset addiert, die Summe nach EBX (das
Peek/Poke selbst benutzt dann `mov`/`movsd` mit EBX als reinem
Basisregister, KEIN Displacement - ModRM mod=00). Vier neue ModRM-
Hilfsfunktionen (`emit_reg_from_mem_base`/`emit_mem_base_from_reg` für
Integer, dieselben mit `is_double_sse=1` für `movsd`) decken das ab.

## 3. Bit-Ebene-Inspektion wird dadurch NEBENBEI möglich

Ohne jeden weiteren Compiler-Intrinsic: ein `Double` wird per
`PokeDouble` in einen Puffer geschrieben, die rohen IEEE-754-Bits werden
per `PeekInt(buf, 0)`/`PeekInt(buf, 4)` als zwei 32-Bit-Integer
zurückgelesen - das ist alles, was `Nova.Math` Abschnitt 9
("Zahlenprüfung", `IsNaN`/`IsInfinity`/`IsFinite`/... ) braucht, siehe
`toolchain/nova-stdlib/src/Math/FloatInspection.nlf`.

## Grenzen (ehrlich dokumentiert)

- `PeekIntAt`/`PokeIntAt`/`PeekDoubleAt`/`PokeDoubleAt` machen KEINE
  Bereichsprüfung (die Adresse ist erst zur Laufzeit bekannt, exakt wie
  bei einem Laufzeit-Offset in den bisherigen Peek/Poke-Formen) - ein
  falscher `AddrExpr`/`OffsetExpr` liest/schreibt wo auch immer diese
  Adresse zeigt, OHNE Diagnose. Disziplin beim Aufrufer (gültige
  Pufferadresse + Offset innerhalb der deklarierten Größe) ist Pflicht,
  wie bei jedem rohen Zeiger in einer systemnahen Sprache.
- NEF-Linking: das NEF-Format kennt KEINEN eigenen "BUFFER"-Sections-Typ
  (es ist bewusst eingefroren, siehe NEF-Format-Kommentar) - der von
  `novac` vorgeschlagene `--section BUFFER:...`-Befehl funktioniert
  NICHT direkt mit `nef link`; der Puffer-Bereich muss stattdessen als
  ZWEITE `DATA`-Section an seiner eigenen Ziel-Adresse (`NC_BUFFER_VADDR`,
  von `novac` ausgegeben) eingebunden werden
  (`--section DATA:rw:<buffer_vaddr>:4096:<prefix>.buffer.bin`).

## Beweisprogramm

`novalang/examples/hello_peek_double.nova`: alle vier neuen Formen
geprüft (PokeDouble/PeekDouble mit Literal- UND Variable-Offset,
PokeIntAt/PeekIntAt und PokeDoubleAt/PeekDoubleAt über eine per
`AddressOf()` gewonnene Laufzeitadresse, inkl. eines per Multiplikation
RUNTIME-berechneten Byteoffsets). Per Host-Disassembly (`objdump -D -b
binary -m i386`) gegen die erwartete Instruktionsfolge verifiziert -
jedes erzeugte Byte stimmt exakt mit der beabsichtigten ModRM-Kodierung
überein. Die tatsächliche Boot-Ausführung dieses Testprogramms konnte
in dieser Session NICHT mehr sauber beobachtet werden, weil der Kernel
inzwischen so viele gleichzeitig laufende Selbsttest-Prozesse (34+)
enthält, dass neu hinzukommende Prozesse vom Scheduler innerhalb jedes
realistischen Boot-Testfensters nicht mehr zuverlässig eingelastet
werden (siehe `feedback_scheduler_fairness_overload.md` - bestätigt
PRE-EXISTING und UNABHÄNGIG von dieser Änderung: `hello_bytes.nova`,
ein laengst bestehender, unveraenderter Buffer-Test, zeigt DASSELBE
Symptom sogar in einem Build OHNE jede Aenderung dieser Session).
