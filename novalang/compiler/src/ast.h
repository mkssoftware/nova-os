#ifndef NOVAC_AST_H
#define NOVAC_AST_H

#include <stdint.h>

/* AST fuer NovaLang bis v0.3 - siehe specifications/NOVALANG_SPEC_v0.3.md
   fuer die aktuelle Grammatik. Gewachsen aus der bewusst minimalen v0.1-
   Fassung (nur STMT_WRITELINE/STMT_RETURN); mit echten Laufzeit-
   Integer-Variablen, Zuweisungen und If/Else lohnt sich jetzt eine echte
   Knotenhierarchie statt der fruehren Zwei-Varianten-Struct. */

typedef enum NcStmtKind {
    STMT_WRITELINE,
    STMT_RETURN,
    STMT_ASSIGN_INT, /* "x = IntExpr" (nur fuer bereits per Dim deklarierte Integer-Variablen) */
    STMT_IF,
    STMT_ASSIGN_SYSCALL, /* "x = SysCall(service, operation, arg1, arg2)", siehe NOVALANG_SPEC_v0.4.md */
    STMT_POKE, /* "PokeInt(buffer, byteOffset, value)" bzw. "PokeByte(...)", siehe NOVALANG_SPEC_v0.5.md/v0.7.md */
    STMT_WHILE, /* "While lhs <op> rhs ... End While", siehe NOVALANG_SPEC_v0.6.md - nutzt dieselben if_*-Felder wie STMT_IF (siehe unten) */
    STMT_WRITEBUFFER, /* "Console.WriteBuffer(buffer, lengthExpr)", siehe NOVALANG_SPEC_v0.7.md - Laufzeit-Textausgabe mit Laufzeit-Laenge, KEIN automatisches "\r\n" (anders als WriteLine) */
    STMT_ASSIGN_CALL, /* "x = FuncName(arg1, arg2, ...)" - Aufruf einer anderen Function, siehe NOVALANG_SPEC_v0.9.md */
    STMT_FUNC_RETURN, /* "Return IntExpr" INNERHALB einer Nicht-Main-Function - echtes call/ret, siehe NOVALANG_SPEC_v0.9.md. ANDERS als STMT_RETURN (das bleibt Mains Spezialfall: literal-only, YIELD-Endlosschleife) */
    STMT_THROW, /* "Throw New <Typname>(StringExpr)" (v0.19, siehe NOVALANG_SPEC_v0.19.md) - der Exception-Typname wird geparst, aber NICHT gespeichert (kein Exception-Typsystem). Fuer sich allein (ausserhalb eines Try, siehe STMT_TRY) gibt sie die Nachricht aus (teilt sich string_arg/string_len mit STMT_WRITELINE) und haelt den Prozess danach PERMANENT an (dieselbe YIELD-Endlosschleife wie STMT_RETURN) - NovaOS kennt sonst kein Stack-Unwinding (siehe NOVALANG_SPEC_v0.1.md Abschnitt 3). */
    STMT_ASSIGN_INT_FROM_DBL, /* "x = ToInt(DblExpr)" (v0.22, siehe NOVALANG_SPEC_v0.22.md) - echte Gleitkomma-nach-Ganzzahl-Konvertierung (cvttsd2si, Abschneiden Richtung Null) in eine bereits per "Dim x As Integer" deklarierte Ganzzahlvariable. Die Bruecke, die beweist, dass die SSE2-Arithmetik (STMT_ASSIGN_DBL) tatsaechlich lief - ueber die bestehende If/WriteLine-Maschinerie testbar, ohne eine eigene Double-Vergleichsinstruktion zu brauchen. */
    STMT_ASSIGN_DBL, /* "x = DblExpr" (v0.22, siehe NOVALANG_SPEC_v0.22.md) - echte Laufzeit-Gleitkomma-Zuweisung per SSE2 (movsd/addsd/subsd/mulsd/divsd), fuer eine per "Dim x As Double = DblExpr" deklarierte Laufzeit-Variable. ANDERS als die seit v0.20 bestehenden "Const ... As Double" (siehe NcModule::double_var_*), die rein compile-time bleiben. */
    STMT_TRY, /* "Try ... Catch ... End Try" (v0.21, siehe NOVALANG_SPEC_v0.21.md) - teilt sich if_then_body (Try-Koerper)/if_else_body (Catch-Koerper) mit STMT_IF. EINFACHE, NICHT verschachtelbare Version: faengt JEDEN "Throw" innerhalb des Try-Koerpers ab (kein Exception-Typsystem, daher kein typselektives Catch) und fuehrt dann den Catch-Koerper aus, statt den Prozess anzuhalten. KEIN Stack-Unwinding ueber Funktionsgrenzen - ein Throw in einer AUFGERUFENEN Function wird vom Try der aufrufenden Function NICHT abgefangen. */
    STMT_POKE_DOUBLE, /* "PokeDouble(buffer, byteOffset, DblExpr)" (v0.27, siehe NOVALANG_SPEC_v0.27.md) - 8-Byte-Variante von STMT_POKE fuer einen BENANNTEN Puffer, Wert ist ein voller DblExpr (kommt aus XMM0, nicht EAX). */
    STMT_POKE_INT_AT, /* "PokeIntAt(AddrExpr, OffsetExpr, ValueExpr)" (v0.27) - generalisierte Speicherschreib-Operation mit LAUFZEIT-berechneter Adresse (kein benannter Puffer) - macht Arrays/Mehrfach-Rueckgabewerte ueber Funktionsgrenzen hinweg moeglich (Aufrufer uebergibt AddressOf(buf) als gewoehnliches Integer-Argument). */
    STMT_POKE_DOUBLE_AT /* "PokeDoubleAt(AddrExpr, OffsetExpr, DblExpr)" (v0.27) - wie STMT_POKE_INT_AT, aber 8 Byte breit (Wert ist ein voller DblExpr). */
} NcStmtKind;

/* Ein Operand von SysCall(...)/PokeInt(...) - absichtlich nur Literal/
   Variable/"AddressOf(Puffer)" (letzteres wird VOM PARSER sofort zu
   einem Literal aufgeloest, siehe parser.c - Pufferadressen stehen zur
   Compile-Zeit fest, es gibt keine Laufzeit-Zeigerarithmetik). Kein
   verschachtelter Ausdruck - siehe NOVALANG_SPEC_v0.4.md Abschnitt 3
   fuer die Begruendung der Registerkonflikt-Vermeidung bei SysCall. */
typedef struct NcSysArg {
    int      is_var;
    int      is_peek;   /* 1 = PeekInt(...)/PeekByte(...), hat Vorrang vor is_var/literal */
    uint32_t peek_addr; /* Literal-Offset (v0.5/v0.7): fertige Adresse. Variable-Offset (v0.15): nur die Puffer-BASISADRESSE, siehe peek_offset_is_var. */
    int      peek_width; /* 1 = PeekByte, 4 = PeekInt (nur gueltig wenn is_peek) */
    int      peek_offset_is_var; /* v0.15, siehe NOVALANG_SPEC_v0.15.md - analog zu poke_offset_is_var */
    uint32_t peek_offset_var_index;
    int64_t  literal;
    uint32_t var_index;
} NcSysArg;

/* Ein einzelner Term in einer Int-Expression ("+"/"-"-verkettete Folge von
   Literalen/Variablen, siehe NOVALANG_SPEC_v0.3.md). op ist '+' oder '-'
   fuer alle Terme AUSSER dem ersten (dessen op ignoriert wird).
   is_peek (v0.5): "PeekInt(buffer, byteOffset)" - liest 4 Byte aus einer
   zur Compile-Zeit bekannten absoluten Adresse (peek_addr), genau wie
   is_var aus einer Variablenadresse liest, nur mit direkt eingebetteter
   Adresse statt Var-Index. */
typedef struct NcIntTerm {
    char       op;         /* '+' oder '-', ignoriert beim ersten Term */
    int        is_var;     /* 0 = Literal (in `literal`), 1 = Variable (in `var_index`) */
    int        is_peek;    /* 1 = PeekInt(...)/PeekByte(...) - hat Vorrang vor is_var/literal */
    uint32_t   peek_addr;  /* Literal-Offset: fertige Adresse. Variable-Offset (v0.15): nur die Basisadresse. */
    int        peek_width; /* 1 = PeekByte, 4 = PeekInt (nur gueltig wenn is_peek) */
    int        peek_offset_is_var; /* v0.15, siehe NOVALANG_SPEC_v0.15.md */
    uint32_t   peek_offset_var_index;
    int64_t    literal;
    uint32_t   var_index;
    /* v0.27 (siehe NOVALANG_SPEC_v0.27.md): "PeekIntAt(AddrExpr,
       OffsetExpr)" - GENERALISIERTE Speicherlese-Operation: AddrExpr/
       OffsetExpr sind BELIEBIGE IntExpr (nicht nur ein benannter
       Puffer + Literal/Variable-Offset wie is_peek oben) - braucht zur
       Laufzeit echte Zeigerarithmetik (Addr+Offset, siehe emit_int_
       expr()-Kommentar in codegen_x86.c). Macht Arrays/Mehrfach-
       Rueckgabewerte ueber Funktionsgrenzen hinweg moeglich (Aufrufer
       uebergibt AddressOf(buf) als gewoehnliches Integer-Argument).
       Hat Vorrang vor is_peek/is_var/literal. Nur als EINZIGER Term
       einer Expression erlaubt (wie is_peek mit Variable-Offset). */
    int        is_peek_at;
    struct NcIntTerm *peek_at_addr_expr;
    struct NcIntTerm *peek_at_offset_expr;
    struct NcIntTerm *next;
} NcIntTerm;

/* Ein einzelner Term einer echten Laufzeit-Gleitkomma-Expression (v0.22,
   siehe NOVALANG_SPEC_v0.22.md) - "+"/"-"/"*"/"/"-verkettete Folge von
   Double-Literalen/Int-Literalen(promoviert)/Double-Variablen, links-
   nach-rechts ausgewertet (KEINE Operator-Praezedenz, bewusst analog zu
   NcIntTerm - "a + b * c" bedeutet hier "(a + b) * c", nicht IEEE-
   uebliche Punkt-vor-Strich-Regel; eine spaetere Version koennte das
   nachruesten). op wird beim ersten Term ignoriert. */
typedef struct NcDblTerm {
    char       op;         /* '+', '-', '*' oder '/', ignoriert beim ersten Term */
    int        is_var;     /* 0 = Literal (in `literal`), 1 = Double-Variable (in `var_index`) */
    double     literal;
    uint32_t   var_index;  /* Index in mod->dbl_var_* */
    /* v0.24 (siehe NOVALANG_SPEC_v0.24.md): "Sqrt(Literal|Variable)" -
       ECHTE sqrtsd-Hardwareinstruktion statt einer erfundenen/fehlenden
       Implementierung. is_var/literal/var_index (oben) beschreiben dann
       das EINE Sqrt-Argument (bewusst KEIN verschachtelter Ausdruck -
       "Sqrt(a*a+b*b)" braucht einen Dim-Zwischenschritt, siehe Spec),
       GENAU wie bei einem normalen Term. */
    int        is_sqrt;
    /* v0.26 (siehe NOVALANG_SPEC_v0.26.md): "ToDouble(IntExpr)" - ECHTE
       cvtsi2sd-Hardwareinstruktion, die Umkehrung von ToInt() (v0.22).
       ANDERS als is_sqrt darf das Argument ein BELIEBIGER IntExpr sein
       (nicht nur ein einzelner Wert) - gebraucht fuer Floor/Ceiling/
       Round/Truncate (brauchen eine Ganzzahl-Zwischenberechnung, die
       danach zurueck nach Double konvertiert wird), siehe toolchain/
       nova-stdlib/src/Math/Rounding.nova. */
    int        is_to_double;
    struct NcIntTerm *to_double_expr;
    /* v0.27 (siehe NOVALANG_SPEC_v0.27.md): "PeekDouble(buffer,
       byteOffset)" - analog zu PeekInt/PeekByte (benannter Puffer,
       Literal- ODER Variable-Offset), aber 8 Byte breit (movsd statt
       mov/movzx). Nur als EINZIGER Term einer Expression erlaubt. */
    int        is_peek_double;
    uint32_t   peek_dbl_addr;
    int        peek_dbl_offset_is_var;
    uint32_t   peek_dbl_offset_var_index;
    /* v0.27: "PeekDoubleAt(AddrExpr, OffsetExpr)" - generalisiert wie
       is_peek_at (NcIntTerm), aber fuer Double (movsd statt mov). */
    int        is_peek_dbl_at;
    struct NcIntTerm *peek_dbl_at_addr_expr;
    struct NcIntTerm *peek_dbl_at_offset_expr;
    struct NcDblTerm *next;
} NcDblTerm;

/* Ein einzelner Double-Funktionsaufruf-/Rueckgabe-Operand (v0.23, siehe
   NOVALANG_SPEC_v0.23.md) - GENAU EIN Wert (Literal/Int-Literal
   promoviert/Double-Variable), KEIN verschachtelter Ausdruck, analog zu
   NcSysArg fuer Integer-Argumente (siehe dessen Kommentar zur
   Registerkonflikt-Vermeidung - hier: Vermeidung einer komplexen
   XMM-Zwischenauswertung waehrend mehrere Argumente nacheinander in
   ihre Parameter-Slots geschrieben werden). */
typedef struct NcDblArg {
    int      is_var;
    double   literal;
    uint32_t var_index; /* Index in mod->dbl_var_*, nur gueltig wenn is_var */
} NcDblArg;

/* Vergleichsoperatoren fuer "If lhs <op> rhs Then" (siehe Parser). */
typedef enum NcCmpOp {
    CMP_EQ, CMP_NE, CMP_LT, CMP_GT, CMP_LE, CMP_GE
} NcCmpOp;

typedef struct NcStmt {
    NcStmtKind kind;

    /* STMT_WRITELINE */
    char      *string_arg; /* der Literaltext (ohne \r\n) */
    uint32_t   string_len;

    /* STMT_RETURN */
    int64_t    int_arg;    /* Rueckgabewert - siehe Spec: wird NICHT propagiert */

    /* STMT_ASSIGN_INT */
    uint32_t   assign_var_index;
    NcIntTerm *assign_expr;

    /* STMT_ASSIGN_SYSCALL - teilt sich assign_var_index mit STMT_ASSIGN_INT */
    NcSysArg   syscall_args[4]; /* service, operation, arg1, arg2 */

    /* STMT_POKE: "PokeInt(buffer, byteOffset, value)" bzw.
       "PokeByte(...)" - poke_width: 1 = PokeByte (schreibt nur das
       niedrigste Byte des Werts), 4 = PokeInt.
       poke_offset_is_var==0 (Literal-Offset, v0.5/v0.7): poke_addr ist
       bereits die fertige absolute Adresse (Pufferadresse + Offset,
       vom Parser zur Compile-Zeit berechnet und bereits bereichs-
       geprueft).
       poke_offset_is_var==1 (Variable-Offset, v0.12, siehe
       NOVALANG_SPEC_v0.12.md): poke_addr ist NUR die Puffer-BASISADRESSE
       (ohne Offset) - der tatsaechliche Offset steckt zur Laufzeit in
       der Integer-Variable poke_offset_var_index (z.B. eine mitgefuehrte
       Zeilenlaenge) und wird erst im Codegen per Register-indirekter
       Adressierung ("mov [ecx+disp32], al/eax") addiert. KEINE
       Bereichspruefung moeglich (Offset erst zur Laufzeit bekannt) -
       bewusste, dokumentierte Grenze, wie bei SysCall-Argumenten auch. */
    uint32_t   poke_addr;
    int        poke_width;
    int        poke_offset_is_var;
    uint32_t   poke_offset_var_index;
    NcSysArg   poke_value;

    /* STMT_POKE_DOUBLE (v0.27, siehe NOVALANG_SPEC_v0.27.md): "PokeDouble
       (buffer, byteOffset, DblExpr)" - 8-Byte-Variante von STMT_POKE
       fuer einen BENANNTEN Puffer; poke_dbl_addr/poke_dbl_offset_is_var/
       poke_dbl_offset_var_index spiegeln poke_addr/poke_offset_is_var/
       poke_offset_var_index exakt, nur fuer die Double-Breite. Der Wert
       ist ein VOLLER DblExpr (nicht nur ein einzelner Wert wie bei
       STMT_POKE/NcSysArg) - kommt aus XMM0, nicht EAX. */
    uint32_t   poke_dbl_addr;
    int        poke_dbl_offset_is_var;
    uint32_t   poke_dbl_offset_var_index;
    NcDblTerm *poke_dbl_value;

    /* STMT_POKE_INT_AT/STMT_POKE_DOUBLE_AT (v0.27): generalisierte
       Speicherschreib-Operation mit LAUFZEIT-berechneter Adresse
       (AddrExpr + OffsetExpr, beide beliebige IntExpr) statt eines
       benannten Puffers - siehe NcIntTerm::is_peek_at-Kommentar fuer die
       volle Begruendung (Arrays/Mehrfach-Rueckgabewerte ueber
       Funktionsgrenzen hinweg). poke_at_int_value gilt nur bei
       STMT_POKE_INT_AT, poke_at_dbl_value nur bei STMT_POKE_DOUBLE_AT. */
    struct NcIntTerm *poke_at_addr_expr;
    struct NcIntTerm *poke_at_offset_expr;
    struct NcIntTerm *poke_at_int_value;
    NcDblTerm        *poke_at_dbl_value;

    /* STMT_WRITEBUFFER: "Console.WriteBuffer(buffer, lengthExpr)"
       (v0.7, siehe NOVALANG_SPEC_v0.7.md) - writebuf_addr ist bereits
       die fertige absolute Pufferadresse, writebuf_len die Laenge
       (haeufig eine Variable - die eigentliche Pointe: die Laenge ist
       eine LAUFZEIT-Groesse, nicht wie bei WriteLine zur Compile-Zeit
       aus dem Literal bekannt). */
    uint32_t   writebuf_addr;
    NcSysArg   writebuf_len;

    /* STMT_ASSIGN_CALL (v0.9, siehe NOVALANG_SPEC_v0.9.md): "x =
       FuncName(arg1, ...)" - teilt sich assign_var_index mit
       STMT_ASSIGN_INT/_SYSCALL fuer den Rueckgabewert (EAX nach dem
       `call`). call_func_index indiziert mod->functions[].
       v0.23 (siehe NOVALANG_SPEC_v0.23.md, Double-Funktionsparameter/
       -Rueckgabewerte): call_arg_is_double[i] entscheidet PRO
       Argumentposition, ob call_args[i] (Integer, unveraendert) oder
       call_dbl_args[i] (NEU, Double) gueltig ist - ein Aufruf darf
       Integer- und Double-Argumente mischen, je nachdem, was die
       aufgerufene Function an dieser Position deklariert.
       assign_is_double entscheidet, ob der Rueckgabewert (bei 1: XMM0
       per movsd, bei 0: EAX wie bisher) in einen Double-Slot
       (assign_var_index indiziert dann dbl_var_* statt int_var_*)
       geschrieben wird - siehe parse_assign_dbl()/emit_stmt_list(). */
    uint32_t   call_func_index;
    NcSysArg   call_args[8];
    int        call_arg_is_double[8];
    NcDblArg   call_dbl_args[8];
    uint32_t   call_arg_count;
    int        assign_is_double;

    /* STMT_FUNC_RETURN (v0.9): echter Funktionsrueckgabewert, beliebiger
       IntExpr (nicht nur ein Literal wie bei Mains STMT_RETURN).
       v0.23: return_is_double entscheidet, ob return_expr (Integer,
       EAX+ret, unveraendert) oder return_dexpr (NEU, Double, XMM0+ret)
       gueltig ist - vom Rueckgabetyp der umschliessenden Function
       bestimmt (siehe NcFunction::returns_double), nicht frei waehlbar
       innerhalb einer Function. */
    NcIntTerm *return_expr;
    int        return_is_double;
    NcDblTerm *return_dexpr;

    /* STMT_IF UND STMT_WHILE (v0.6, siehe NOVALANG_SPEC_v0.6.md) - beide
       teilen sich diese Felder, da ihre Bedingung syntaktisch und
       codegen-seitig identisch ist (nur die Sprunglogik um den Koerper
       herum unterscheidet sich: If ueberspringt einmal, While wiederholt).
       if_then_body ist bei STMT_WHILE der Schleifenkoerper,
       if_else_body bleibt dort immer NULL (While kennt kein Else). */
    uint32_t   if_lhs_var_index;
    NcCmpOp    if_cmp_op;
    int        if_rhs_is_var;
    int64_t    if_rhs_literal;
    uint32_t   if_rhs_var_index;
    struct NcStmt *if_then_body;
    struct NcStmt *if_else_body; /* NULL = kein Else */

    /* STMT_ASSIGN_DBL (v0.22, siehe NOVALANG_SPEC_v0.22.md) - echte
       Laufzeit-Gleitkomma-Zuweisung, Gegenstueck zu STMT_ASSIGN_INT. */
    uint32_t    assign_dbl_var_index;
    NcDblTerm  *assign_dbl_expr;

    /* STMT_ASSIGN_INT_FROM_DBL (v0.22): teilt sich assign_var_index
       (Ziel-Integer-Slot, wie STMT_ASSIGN_INT/_SYSCALL/_CALL) mit der
       Quell-Gleitkomma-Expression in assign_dbl_expr (wiederverwendet,
       da pro Knoten ohnehin nur EIN kind aktiv ist). */

    struct NcStmt *next;
} NcStmt;

/* NcFunction (v0.9, siehe NOVALANG_SPEC_v0.9.md): Parameter sind intern
   GANZ NORMALE Integer-Variablen (siehe NcModule::int_var_*), nur mit
   mangeltem Namen ("<FuncName>.<ParamName>", kollisionsfrei ueber
   Funktionen hinweg) VOR dem Parsen des Funktionskoerpers registriert -
   dadurch funktioniert jede bestehende Variable-Referenz (Zuweisung,
   If-Bedingung, SysCall-Argument, ...) auf einen Parameter OHNE
   zusaetzlichen Code, es ist einfach ein Int-Var wie jeder andere.
   KEINE echte Stackframe-/Rekursionsunterstuetzung: ein rekursiver oder
   wiedereintretender Aufruf wuerde sich seine eigenen Parameter-Slots
   ueberschreiben - bewusste, dokumentierte Grenze dieser Version. */
typedef struct NcFunction {
    char      *name;
    NcStmt    *body; /* verkettete Liste */
    uint32_t   param_var_index[8]; /* Index in mod->int_var_* ODER mod->dbl_var_*, je nach param_is_double[i] */
    int        param_is_double[8]; /* v0.23 (siehe NOVALANG_SPEC_v0.23.md): 1 = Double-Parameter (dbl_var_*), 0 = Integer-Parameter (int_var_*, wie bisher) */
    uint32_t   param_count;
    int        is_main; /* 1 fuer die Entry-Point-Function (immer die ERSTE im Modul) */
    int        returns_double; /* v0.23: 1 = "As Double" (XMM0+ret), 0 = "As Int32" (EAX+ret, unveraendert) */
} NcFunction;

typedef struct NcModule {
    char       *name;
    /* v0.17 (siehe NOVALANG_SPEC_v0.17.md): optionaler, ggf. mit "."
       qualifizierter "Namespace X.Y ... End Namespace"-Name, der GENAU
       EIN Module umschliesst. NULL = keine Namespace-Umschliessung (wie
       bei jedem v0.1-v0.16-Programm). Rein strukturell/informativ in
       dieser Version - Codegen und Variablenaufloesung (lookup_var())
       ignorieren ihn vollstaendig, es gibt noch KEINE echte Mehrdatei-
       Kompilation/Namespace-Aufloesung ueber Modulgrenzen hinweg (bewusst
       auf eine spaetere Version verschoben). */
    char       *namespace_name;
    NcFunction *functions[16]; /* v0.9: mehrere Functions, functions[0] MUSS "Main" sein */
    uint32_t    function_count;

    /* Laufzeit-Integer-Variablen (siehe NOVALANG_SPEC_v0.3.md): jede
       "Dim x As Integer = N" bekommt einen festen 4-Byte-Slot in der
       DATA-Section, Reihenfolge = Deklarationsreihenfolge. Anders als
       String-"Dim" (v0.2, rein compile-time) braucht das ECHTEN
       Laufzeit-Speicher, daher hier auf Modulebene statt nur in der
       Parser-eigenen Symboltabelle. int_var_is_const[i] (v0.17, siehe
       NOVALANG_SPEC_v0.17.md "Const Ident As Integer = ...") markiert,
       welche dieser Slots vom Parser gegen erneute Zuweisung (siehe
       parse_assign()) geschuetzt werden - Codegen behandelt Const- und
       gewoehnliche Dim-Integer-Slots IDENTISCH (gleiche DATA-Section-
       Initialisierung, gleiche Adressberechnung), nur der Parser kennt
       den Unterschied. */
    char      *int_var_names[64];
    int64_t    int_var_initial[64];
    int        int_var_is_const[64];
    uint32_t   int_var_count;

    /* Double-Konstanten (v0.20, siehe NOVALANG_SPEC_v0.20.md): "Const
       Ident As Double = GleitkommaLiteral" - ANDERS als Integer-Const
       KEIN Laufzeit-DATA-Section-Slot (es gibt keine FPU-Codegenerierung
       in dieser Version) - rein eine Compile-Zeit-Konstante, die NUR
       innerhalb eines StringExpr (Console.WriteLine/Dim-String, siehe
       parse_string_expr() in parser.c) durch ihre EINMALIG zur
       Compile-Zeit formatierte Dezimaldarstellung ersetzt wird. Codegen
       (codegen_x86.c) sieht diese Tabelle nie - bewusst KEINE erfundene
       Laufzeit-Gleitkomma-Unterstuetzung. IMMER const (es gibt kein
       "Dim ... As Double" - eine schreibbare, aber nie lesbare/nutzbare
       Laufzeit-Variable waere toter Code). */
    char      *double_var_names[16];
    double     double_var_initial[16];
    uint32_t   double_var_count;

    /* Laufzeit-Double-Variablen (v0.22, siehe NOVALANG_SPEC_v0.22.md):
       "Dim x As Double = DblExpr" - ECHTE Laufzeit-Gleitkommavariable,
       anders als double_var_* oben (die bleiben rein compile-time, siehe
       deren Kommentar). Eigene Tabelle UND eigener 8-Byte-Slot-Bereich
       in der DATA-Section, direkt hinter den Integer-Slots (siehe
       codegen_x86.c dbl_var_addr()/nc_codegen_x86()) - getrennt von
       int_var_*, damit 4-Byte-Integer- und 8-Byte-Double-Slots sich
       nicht gegenseitig verschieben. KEINE eigene Const-Variante in
       dieser Version (eine schreibbare Laufzeit-Variable ist bereits
       der Zweck; eine Double-Const bleibt weiterhin double_var_* oben). */
    /* Limit 128 statt urspruenglich 32 (v0.26, siehe NOVALANG_SPEC_v0.22.md-
       Grenze) - manuell entrollte Taylor-Reihen (z.B. Sin/Cos, siehe
       toolchain/nova-stdlib/src/Math/Trigonometry.nova) brauchen pro
       Function leicht 15-20 lokale Double-Variablen fuer Zwischenwerte. */
    char      *dbl_var_names[128];
    double     dbl_var_initial[128];
    uint32_t   dbl_var_count;

    /* Byte-Puffer fuer Syscall-Argument-Structs (v0.5, siehe
       NOVALANG_SPEC_v0.5.md): "Dim buf As Buffer(N)" reserviert N
       zero-initialisierte Bytes in einer EIGENEN DATA-Unterregion
       (siehe codegen_x86.h NC_DATA_BUFFER_REGION_OFFSET) - getrennt von
       den Integer-Variablen-Slots, damit die Reihenfolge von Integer-
       und Buffer-"Dim"-Anweisungen keine Adressen verschiebt.
       buf_byte_offset[i] ist relativ zum Beginn der Pufferregion. */
    char      *buf_names[16];
    uint32_t   buf_byte_offset[16];
    uint32_t   buf_size[16];
    uint32_t   buf_count;

    /* "PokeString(buf, byteOffset, \"literal\")" (v0.5, siehe
       NOVALANG_SPEC_v0.5.md) - schreibt compile-time-bekannte String-
       Bytes (z.B. einen VFS-Pfad) in einen Puffer. Rein eine Daten-
       Initialisierung (wie der Dim-Integer-Initialwert), KEIN Laufzeit-
       Statement - deshalb hier auf Modulebene statt als NcStmt, wird
       direkt beim Parsen aufgeloest und am Ende des Codegens auf die
       bereits mit Nullen gefuellte Pufferregion angewendet. */
    char      *patch_bytes[16];
    uint32_t   patch_addr[16];
    uint32_t   patch_len[16];
    uint32_t   patch_count;
} NcModule;

#endif
