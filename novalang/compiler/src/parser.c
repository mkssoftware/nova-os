#include "parser.h"
#include "codegen_x86.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* Symboltabelle fuer "Dim x As String = ..." (v0.2, siehe
   NOVALANG_SPEC_v0.2.md) - String-Variablen werden VOLLSTAENDIG zur
   Compile-Zeit aufgeloest. Bewusst ein einfaches, festes Array statt
   einer Hashtabelle - v0.1-v0.3-Programme sind winzig. Integer-
   Variablen (v0.3, echte Laufzeit-Variablen) leben NICHT hier, sondern
   direkt in NcModule (siehe ast.h) - Codegen braucht sie dort fuer die
   DATA-Section. */
#define NC_MAX_SYMBOLS 64u
typedef struct NcSymbol {
    char    *name;
    char    *value;
    uint32_t len;
} NcSymbol;

typedef struct NcParser {
    NcLexer  *lx;
    NcToken   cur;
    char      error[256];
    int       failed;
    NcSymbol  symbols[NC_MAX_SYMBOLS];
    uint32_t  symbol_count;
    NcModule *mod; /* fuer Integer-Variablen-Tabelle, siehe find_int_var() */
    /* v0.9 (siehe NOVALANG_SPEC_v0.9.md): current_func_name ist waehrend
       des Parsens EINES Funktionskoerpers der (unmangled) Name dieser
       Function, genutzt fuer das Parameter-Namensmangling (siehe
       lookup_var()). in_main steuert, ob "Return" als Mains spezielle
       YIELD-Endlosschleife (STMT_RETURN, nur Literal) oder als echter
       Funktionsrueckgabewert (STMT_FUNC_RETURN, beliebiger IntExpr, real
       per "ret") interpretiert wird - siehe parse_return(). */
    const char *current_func_name;
    int       in_main;
    /* v0.23 (siehe NOVALANG_SPEC_v0.23.md): waehrend des Parsens EINES
       Funktionskoerpers 1, wenn diese Function "As Double" deklariert
       (siehe parse_function()) - steuert in parse_return(), ob "Return"
       eine DblExpr (XMM0) oder eine IntExpr (EAX) erwartet. Main kann
       NIEMALS "As Double" deklarieren, bleibt also immer 0 waehrend
       p->in_main. */
    int       current_func_returns_double;
    /* v0.21 (siehe NOVALANG_SPEC_v0.21.md): verhindert verschachteltes
       "Try" (bewusste Grenze der einfachen Version, siehe parse_try()). */
    int       in_try;
    /* v0.9: Namen ALLER Functions im Modul, per Vorab-Scan (siehe
       prescan_function_names() in nc_parse_module()) VOR dem eigentlichen
       Parsen gesammelt - notwendig, damit Main() (textuell meist VOR
       ihren Helfer-Functions) diese per Vorwaertsreferenz aufrufen kann
       (find_function_any()). find_function() (ohne "_any") bleibt der
       Check gegen BEREITS VOLLSTAENDIG geparste Functions (mod->functions),
       fuer die "Function bereits definiert"-Duplikatpruefung. */
    char     *all_func_names[16];
    uint32_t  all_func_count;
} NcParser;

static NcSymbol *find_symbol(NcParser *p, const char *name, uint32_t len) {
    for (uint32_t i = 0; i < p->symbol_count; ++i) {
        if (strlen(p->symbols[i].name) == len && strncmp(p->symbols[i].name, name, len) == 0) {
            return &p->symbols[i];
        }
    }
    return NULL;
}

/* Double-Konstanten (v0.20, siehe NOVALANG_SPEC_v0.20.md) - eigene
   Tabelle, da sie NIE in int_var_* landen (kein Laufzeit-Slot). */
static int find_double_var(NcParser *p, const char *name, uint32_t len) {
    for (uint32_t i = 0; i < p->mod->double_var_count; ++i) {
        if (strlen(p->mod->double_var_names[i]) == len &&
            strncmp(p->mod->double_var_names[i], name, len) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* Laufzeit-Double-Variablen (v0.22, siehe NOVALANG_SPEC_v0.22.md) -
   eigene Tabelle, GETRENNT von find_double_var() oben (die compile-time-
   Consts). */
static int find_dbl_var(NcParser *p, const char *name, uint32_t len) {
    for (uint32_t i = 0; i < p->mod->dbl_var_count; ++i) {
        if (strlen(p->mod->dbl_var_names[i]) == len &&
            strncmp(p->mod->dbl_var_names[i], name, len) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static int find_int_var(NcParser *p, const char *name, uint32_t len) {
    for (uint32_t i = 0; i < p->mod->int_var_count; ++i) {
        if (strlen(p->mod->int_var_names[i]) == len &&
            strncmp(p->mod->int_var_names[i], name, len) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* v0.9: Parameter werden als Integer-Variablen mit gemangeltem Namen
   ("<FuncName>.<ParamName>") registriert (siehe parse_function()), um
   Namenskollisionen zwischen Functions zu vermeiden. lookup_var() ist
   der EINZIGE Ort, an dem eine Variablenreferenz IM FUNKTIONSKOERPER
   (Zuweisung, Bedingung, SysCall-/Call-Argument) aufgeloest wird: erst
   gemangelt (innerhalb der aktuell geparsten Function) versuchen, dann
   auf den Klarnamen zurueckfallen (Modul-globale "Dim"-Variablen, oder
   v0.1-v0.8-Programme ohne Parameter). Dim-Deklarationen selbst (siehe
   parse_dim()) bleiben bewusst UNGEMANGELT und nutzen weiterhin
   find_int_var() direkt. */
static int lookup_var(NcParser *p, const char *name, uint32_t len) {
    if (p->current_func_name) {
        char mangled[160];
        int n = snprintf(mangled, sizeof(mangled), "%s.%.*s", p->current_func_name, (int)len, name);
        if (n > 0 && (size_t)n < sizeof(mangled)) {
            int idx = find_int_var(p, mangled, (uint32_t)n);
            if (idx >= 0) return idx;
        }
    }
    return find_int_var(p, name, len);
}

/* v0.23 (siehe NOVALANG_SPEC_v0.23.md, Double-Funktionsparameter) -
   GENAU wie lookup_var() oben, nur fuer dbl_var_* statt int_var_*:
   erst gemangelt (Double-Parameter der aktuell geparsten Function),
   dann auf den Klarnamen zurueckfallen (Modul-/Body-globale "Dim ...
   As Double"-Variablen). */
static int lookup_dbl_var(NcParser *p, const char *name, uint32_t len) {
    if (p->current_func_name) {
        char mangled[160];
        int n = snprintf(mangled, sizeof(mangled), "%s.%.*s", p->current_func_name, (int)len, name);
        if (n > 0 && (size_t)n < sizeof(mangled)) {
            int idx = find_dbl_var(p, mangled, (uint32_t)n);
            if (idx >= 0) return idx;
        }
    }
    return find_dbl_var(p, name, len);
}

static void fail(NcParser *p, const char *msg);
static void advance(NcParser *p);

/* VarRef := Ident ("." Ident)* (v0.18, siehe NOVALANG_SPEC_v0.18.md).
   p->cur MUSS beim Aufruf TOK_IDENT sein. EIN Ident ohne Punkt (der
   weit ueberwiegende Normalfall) verhaelt sich EXAKT wie vorher -
   lookup_var() (gemangelter Parametername zuerst, dann Klarname). EIN
   punktgetrennter Pfad (z.B. "Nova.Types.Int32.MinValue") kann KEIN
   Funktionsparameter sein (die sind immer einteilig) - wird daher NUR
   gegen bereits bekannte ABSOLUTE int_var_names-Eintraege aufgeloest:
   entweder eine ganz gewoehnliche Modul-Const/Dim, deren Name selbst
   einen Punkt enthaelt (kommt in der Praxis nicht vor), oder - der
   eigentliche Zweck - eine per "--ref" importierte Bibliothekskonstante
   (siehe scan_const_library()). Verbraucht IMMER den kompletten
   Bezeichnerpfad (advance() fuer jeden Ident/Punkt), auch wenn die
   Aufloesung scheitert (-1) - der Aufrufer meldet dann "unbekannte
   Integer-Variable". KEIN Backtracking noetig: nach einem VarRef folgt
   in jeder bestehenden Grammatikstelle (IntExpr-Term, Cond-Operand,
   SysArg) niemals ein '.', daher ist das gierige Verbrauchen sicher. */
static int parse_var_ref(NcParser *p) {
    const char *first_text = p->cur.text;
    uint32_t first_len = p->cur.len;
    char path[256];
    uint32_t plen = first_len < sizeof(path) ? first_len : 0;
    if (plen == 0) { fail(p, "Bezeichner zu lang"); advance(p); return -1; }
    memcpy(path, first_text, plen);
    advance(p);
    if (p->failed) return -1;

    int had_dot = 0;
    while (!p->failed && p->cur.kind == TOK_DOT) {
        had_dot = 1;
        advance(p);
        if (p->failed) return -1;
        if (p->cur.kind != TOK_IDENT) { fail(p, "Bezeichner nach '.' erwartet"); return -1; }
        if (plen + 1u + p->cur.len >= sizeof(path)) { fail(p, "Bezeichner-Pfad zu lang"); return -1; }
        path[plen++] = '.';
        memcpy(path + plen, p->cur.text, p->cur.len);
        plen += p->cur.len;
        advance(p);
        if (p->failed) return -1;
    }
    if (p->failed) return -1;

    if (!had_dot) return lookup_var(p, first_text, first_len);
    return find_int_var(p, path, plen);
}

/* Mehrere Functions pro Module (v0.9, siehe NOVALANG_SPEC_v0.9.md).
   find_function() sieht NUR bereits VOLLSTAENDIG geparste Functions
   (mod->functions) - fuer die Duplikatpruefung in parse_function() (eine
   function, die gerade geparst wird, darf sich dort noch nicht selbst
   finden). find_function_any() sieht ALLE Functions des Moduls (per
   Vorab-Scan, siehe prescan_function_names()) - fuer die Aufloesung
   eines Aufrufziels ("x = Foo(...)"), da Main ihre Helfer-Functions fast
   immer per Vorwaertsreferenz aufruft (Main steht textuell zuerst). Die
   zurueckgegebenen Indizes sind in BEIDEN Faellen identisch zum
   spaeteren mod->functions[]-Index, weil Parse- und Scan-Reihenfolge
   gleich der Quelltextreihenfolge sind. */
static int find_function(NcParser *p, const char *name, uint32_t len) {
    for (uint32_t i = 0; i < p->mod->function_count; ++i) {
        const char *fn_name = p->mod->functions[i]->name;
        if (strlen(fn_name) == len && strncmp(fn_name, name, len) == 0) return (int)i;
    }
    return -1;
}

static int find_function_any(NcParser *p, const char *name, uint32_t len) {
    for (uint32_t i = 0; i < p->all_func_count; ++i) {
        if (strlen(p->all_func_names[i]) == len && strncmp(p->all_func_names[i], name, len) == 0) return (int)i;
    }
    return -1;
}

/* Byte-Puffer fuer Syscall-Argument-Structs (v0.5, siehe
   NOVALANG_SPEC_v0.5.md) - "Dim buf As Buffer(N)". */
static int find_buffer(NcParser *p, const char *name, uint32_t len) {
    for (uint32_t i = 0; i < p->mod->buf_count; ++i) {
        if (strlen(p->mod->buf_names[i]) == len &&
            strncmp(p->mod->buf_names[i], name, len) == 0) {
            return (int)i;
        }
    }
    return -1;
}
static uint32_t buffer_addr(NcParser *p, int idx) {
    return NC_BUFFER_VADDR + p->mod->buf_byte_offset[idx];
}

static void fail(NcParser *p, const char *msg) {
    if (!p->failed) {
        snprintf(p->error, sizeof(p->error), "Zeile %u: %s", p->cur.line, msg);
        p->failed = 1;
    }
}

static void advance(NcParser *p) {
    if (p->failed) return;
    p->cur = nc_lexer_next(p->lx);
    if (p->lx->has_error) {
        snprintf(p->error, sizeof(p->error), "%s", p->lx->error);
        p->failed = 1;
    }
}

static int is_ident(NcParser *p, const char *word) {
    return p->cur.kind == TOK_IDENT && p->cur.len == strlen(word) &&
           strncmp(p->cur.text, word, p->cur.len) == 0;
}

static void expect_kind(NcParser *p, NcTokenKind kind, const char *what) {
    if (p->failed) return;
    if (p->cur.kind != kind) {
        char msg[128];
        snprintf(msg, sizeof(msg), "%s erwartet", what);
        fail(p, msg);
        return;
    }
    advance(p);
}

static void skip_newlines(NcParser *p) {
    while (!p->failed && p->cur.kind == TOK_NEWLINE) advance(p);
}

static char *dup_ident(NcParser *p);

/* v0.17 (siehe NOVALANG_SPEC_v0.17.md): "Public"/"Private" vor Module/
   Function/Const werden geparst, aber NICHT erzwungen - es gibt noch
   kein Zugriffskontrollsystem ueber Modul-/Namespace-Grenzen hinweg
   (keine Mehrdatei-Kompilation). Ehrlich als geparst-aber-wirkungslos
   dokumentiert statt vorzutaeuschen, Sichtbarkeit wuerde bereits
   irgendetwas beeinflussen. */
static void skip_optional_visibility(NcParser *p) {
    if (p->cur.kind == TOK_KW_PUBLIC || p->cur.kind == TOK_KW_PRIVATE) advance(p);
}

/* ConstIntExpr (v0.17): rein compile-time ausgewertete Ganzzahl-
   Literalkette mit optionalem unaerem Minus vor dem ersten Term
   ("Const MinValue As Integer = -2147483647 - 1") - ANDERS als
   parse_int_expr() KEINE Variablen/Peek/AddressOf erlaubt, da eine
   Const per Definition zur Compile-Zeit vollstaendig bekannt sein muss. */
static int parse_const_int_literal_expr(NcParser *p, int64_t *out) {
    int neg = 0;
    if (p->cur.kind == TOK_MINUS) { neg = 1; advance(p); }
    if (p->failed) return -1;
    if (p->cur.kind != TOK_INT) { fail(p, "Ganzzahlliteral erwartet (Const-Ausdruck)"); return -1; }
    int64_t val = p->cur.int_val;
    if (neg) val = -val;
    advance(p);
    for (;;) {
        if (p->failed) return -1;
        if (p->cur.kind != TOK_PLUS && p->cur.kind != TOK_MINUS) break;
        int sub = (p->cur.kind == TOK_MINUS);
        advance(p);
        if (p->failed) return -1;
        if (p->cur.kind != TOK_INT) { fail(p, "Ganzzahlliteral erwartet (Const-Ausdruck)"); return -1; }
        int64_t term = p->cur.int_val;
        advance(p);
        val = sub ? (val - term) : (val + term);
    }
    *out = val;
    return 0;
}

/* ConstDoubleLiteral (v0.20, siehe NOVALANG_SPEC_v0.20.md): optionales
   fuehrendes Minus, dann GENAU EIN Gleitkomma- ODER Ganzzahlliteral -
   bewusst KEINE +/--Kette (anders als ConstIntExpr) - main.nova braucht
   nur ein einzelnes Literal (PI), eine Verkettung bleibt einer spaeteren
   Version vorbehalten statt sie ungenutzt zu erfinden. */
static int parse_const_double_literal(NcParser *p, double *out) {
    int neg = 0;
    if (p->cur.kind == TOK_MINUS) { neg = 1; advance(p); }
    if (p->failed) return -1;
    double val;
    if (p->cur.kind == TOK_FLOAT) val = p->cur.float_val;
    else if (p->cur.kind == TOK_INT) val = (double)p->cur.int_val;
    else { fail(p, "Gleitkommaliteral erwartet (Const-Double-Ausdruck)"); return -1; }
    advance(p);
    *out = neg ? -val : val;
    return 0;
}

/* ConstStmt (v0.17/v0.20, siehe NOVALANG_SPEC_v0.17.md/v0.20.md): "Const"
   Ident "As" ("Integer" "=" ConstIntExpr | "Double" "=" ConstDoubleLiteral)
   NEWLINE. Integer-Const: wie Dim-Integer ein fester 4-Byte-Slot in
   mod->int_var_* (Codegen behandelt beide identisch), mit
   int_var_is_const[idx]=1 markiert (siehe parse_assign() fuer die
   Durchsetzung). Double-Const: KEIN Laufzeit-Slot (siehe ast.h
   double_var_*-Kommentar) - rein eine Compile-Zeit-Konstante fuer
   parse_string_expr(). Erzeugt in BEIDEN Faellen keinen Statement-
   Knoten, wie Dim. */
static void parse_const_decl(NcParser *p) {
    advance(p); /* "Const" */
    if (p->cur.kind != TOK_IDENT) { fail(p, "Konstantenname erwartet"); return; }
    if (find_symbol(p, p->cur.text, p->cur.len) || find_int_var(p, p->cur.text, p->cur.len) >= 0 ||
        find_buffer(p, p->cur.text, p->cur.len) >= 0 || find_double_var(p, p->cur.text, p->cur.len) >= 0 ||
        find_dbl_var(p, p->cur.text, p->cur.len) >= 0) {
        fail(p, "Variable bereits definiert (keine Neudeklaration per Dim/Const)");
        return;
    }
    char *name = dup_ident(p);
    advance(p);
    expect_kind(p, TOK_KW_AS, "'As'");
    if (p->failed) { free(name); return; }

    if (is_ident(p, "Double")) {
        advance(p);
        expect_kind(p, TOK_EQUALS, "'='");
        if (p->failed) { free(name); return; }
        double val;
        if (parse_const_double_literal(p, &val) != 0) { free(name); return; }
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) { free(name); return; }
        if (p->mod->double_var_count >= 16u) { fail(p, "zu viele Double-Konstanten (Limit 16)"); free(name); return; }
        uint32_t didx = p->mod->double_var_count;
        p->mod->double_var_names[didx] = name;
        p->mod->double_var_initial[didx] = val;
        p->mod->double_var_count++;
        return;
    }

    if (!is_ident(p, "Integer")) { fail(p, "'Integer' oder 'Double' erwartet (einzig unterstuetzte Const-Typen)"); free(name); return; }
    advance(p);
    expect_kind(p, TOK_EQUALS, "'='");
    if (p->failed) { free(name); return; }
    int64_t val;
    if (parse_const_int_literal_expr(p, &val) != 0) { free(name); return; }
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) { free(name); return; }
    if (p->mod->int_var_count >= 64u) { fail(p, "zu viele Integer-Variablen (v0.3-Limit 64)"); free(name); return; }
    uint32_t idx = p->mod->int_var_count;
    p->mod->int_var_names[idx] = name;
    p->mod->int_var_initial[idx] = val;
    p->mod->int_var_is_const[idx] = 1;
    p->mod->int_var_count++;
}

static char *dup_ident(NcParser *p) {
    char *s = (char *)malloc(p->cur.len + 1);
    memcpy(s, p->cur.text, p->cur.len);
    s[p->cur.len] = '\0';
    return s;
}

/* StringExpr := StringTerm ("&" StringTerm)*
   StringTerm := StringLiteral | Ident (muss eine bereits per Dim
   definierte String-Variable sein)
   Vollstaendig zur Compile-Zeit ausgewertet - liefert ein frisches
   malloc'tes Ergebnis, *out_len gesetzt. */
static char *parse_string_expr(NcParser *p, uint32_t *out_len) {
    char *result = NULL;
    uint32_t result_len = 0;

    for (;;) {
        char *term; uint32_t term_len;
        if (p->cur.kind == TOK_STRING) {
            term = p->cur.str_val;
            term_len = p->cur.str_len;
            advance(p);
        } else if (p->cur.kind == TOK_IDENT) {
            NcSymbol *sym = find_symbol(p, p->cur.text, p->cur.len);
            if (sym) {
                term_len = sym->len;
                term = (char *)malloc(term_len + 1);
                memcpy(term, sym->value, term_len);
                term[term_len] = '\0';
                advance(p);
            } else {
                /* v0.20 (siehe NOVALANG_SPEC_v0.20.md): KEINE String-
                   Variable - evtl. eine Double-Const. Deren Wert ist
                   zur Compile-Zeit vollstaendig bekannt, daher wird sie
                   hier EINMALIG in ihre Dezimaldarstellung formatiert
                   und wie ein gewoehnliches String-Literal behandelt -
                   KEINE Laufzeit-Gleitkommaoperation, rein eine
                   Compile-Zeit-Textsubstitution. */
                int didx = find_double_var(p, p->cur.text, p->cur.len);
                if (didx < 0) { fail(p, "unbekannte String-Variable oder Double-Konstante (nicht per 'Dim'/'Const' definiert)"); free(result); return NULL; }
                char fbuf[64];
                int n = snprintf(fbuf, sizeof(fbuf), "%.15g", p->mod->double_var_initial[didx]);
                if (n <= 0 || (size_t)n >= sizeof(fbuf)) { fail(p, "Double-Konstante zu lang formatiert"); free(result); return NULL; }
                term_len = (uint32_t)n;
                term = (char *)malloc(term_len + 1);
                memcpy(term, fbuf, term_len + 1);
                advance(p);
            }
        } else {
            fail(p, "Zeichenkettenliteral oder Variable erwartet");
            free(result);
            return NULL;
        }

        if (!result) {
            result = term;
            result_len = term_len;
        } else {
            char *joined = (char *)malloc(result_len + term_len + 1);
            memcpy(joined, result, result_len);
            memcpy(joined + result_len, term, term_len);
            joined[result_len + term_len] = '\0';
            free(result);
            free(term);
            result = joined;
            result_len += term_len;
        }

        if (p->failed) { free(result); return NULL; }
        if (p->cur.kind != TOK_AMP) break;
        advance(p); /* '&' */
    }

    *out_len = result_len;
    return result;
}

/* Erkennt "AddressOf(buf)" (loest sofort zu einem compile-time-
   konstanten Literal auf - Pufferadressen stehen fest, es gibt keine
   Laufzeit-Zeigerarithmetik) oder "PeekInt(buf, byteOffset)"/
   "PeekByte(buf, byteOffset)" (liest 4 bzw. 1 Byte, v0.5/v0.7) - siehe
   NOVALANG_SPEC_v0.5.md/v0.7.md. Der Byteoffset ist seit v0.15 (siehe
   NOVALANG_SPEC_v0.15.md, symmetrisch zu PokeInt/PokeByte aus v0.12)
   ENTWEDER ein Ganzzahlliteral (unveraendert, inkl. Bereichspruefung,
   out_peek_addr = fertige Adresse) ODER eine Integer-Variable (NEU -
   keine Bereichspruefung moeglich, out_peek_addr = nur die Puffer-
   BASISADRESSE, out_offset_is_var/out_offset_var_index gesetzt).
   Rueckgabe: 1 = erkannt+verarbeitet, 0 = keiner der Spezialfaelle
   (Aufrufer parst normal weiter), -1 = Fehler INNERHALB eines
   erkannten Spezialfalls. */
static int try_parse_special_term(NcParser *p, int *out_is_peek, uint32_t *out_peek_addr,
                                   int *out_peek_width, int64_t *out_literal,
                                   int *out_offset_is_var, uint32_t *out_offset_var_index) {
    if (is_ident(p, "AddressOf")) {
        advance(p);
        expect_kind(p, TOK_LPAREN, "'('");
        if (p->failed) return -1;
        if (p->cur.kind != TOK_IDENT) { fail(p, "Puffername erwartet (AddressOf)"); return -1; }
        int idx = find_buffer(p, p->cur.text, p->cur.len);
        if (idx < 0) { fail(p, "unbekannter Puffer (nicht per 'Dim ... As Buffer' definiert)"); return -1; }
        advance(p);
        expect_kind(p, TOK_RPAREN, "')'");
        if (p->failed) return -1;
        *out_is_peek = 0;
        *out_literal = (int64_t)buffer_addr(p, idx);
        return 1;
    }
    int width = 0;
    if (is_ident(p, "PeekInt")) width = 4;
    else if (is_ident(p, "PeekByte")) width = 1;
    if (width != 0) {
        advance(p);
        expect_kind(p, TOK_LPAREN, "'('");
        if (p->failed) return -1;
        if (p->cur.kind != TOK_IDENT) { fail(p, "Puffername erwartet (Peek)"); return -1; }
        int idx = find_buffer(p, p->cur.text, p->cur.len);
        if (idx < 0) { fail(p, "unbekannter Puffer (nicht per 'Dim ... As Buffer' definiert)"); return -1; }
        advance(p);
        expect_kind(p, TOK_COMMA, "','");
        if (p->failed) return -1;

        *out_offset_is_var = 0;
        *out_offset_var_index = 0;
        if (p->cur.kind == TOK_INT) {
            int64_t offset = p->cur.int_val;
            if (offset < 0 || offset + width > (int64_t)p->mod->buf_size[idx]) { fail(p, "Peek-Offset ausserhalb des Puffers"); return -1; }
            *out_peek_addr = buffer_addr(p, idx) + (uint32_t)offset;
            advance(p);
        } else if (p->cur.kind == TOK_IDENT) {
            int vidx = lookup_var(p, p->cur.text, p->cur.len);
            if (vidx < 0) { fail(p, "unbekannte Integer-Variable als Peek-Offset"); return -1; }
            *out_offset_is_var = 1;
            *out_offset_var_index = (uint32_t)vidx;
            *out_peek_addr = buffer_addr(p, idx);
            advance(p);
        } else {
            fail(p, "Ganzzahl-Byteoffset oder Integer-Variable erwartet (Peek)");
            return -1;
        }

        expect_kind(p, TOK_RPAREN, "')'");
        if (p->failed) return -1;
        *out_is_peek = 1;
        *out_peek_width = width;
        return 1;
    }
    return 0;
}

/* IntExpr := IntTerm (("+" | "-" | "*" | "/" | "%") IntTerm)* (v0.3,
   "*"/"/"/"%" seit v0.25, siehe NOVALANG_SPEC_v0.25.md - "/" ist
   Ganzzahldivision mit Abschneiden Richtung Null (x86 idiv-Semantik,
   wie C), "%" der zugehoerige Rest (gleiches Vorzeichen wie der
   Dividend). LINKS-NACH-RECHTS, OHNE Operator-Praezedenz (bewusst wie
   DblExpr, siehe dessen Kommentar).
   IntTerm := IntLiteral | Ident | "AddressOf(...)" | "PeekInt(...)".
   Ident muss eine bereits per Dim definierte Integer-Variable sein.
   Anders als StringExpr NICHT compile-time ausgewertet - liefert eine
   Kette von NcIntTerm fuer den Codegenerator (echte Laufzeit-
   Arithmetik, siehe NOVALANG_SPEC_v0.3.md). */
static NcIntTerm *parse_int_expr(NcParser *p) {
    NcIntTerm *head = NULL, *tail = NULL;
    char op = '+';
    /* v0.19 (siehe NOVALANG_SPEC_v0.19.md): unaeres Minus vor dem
       ALLERERSTEN Term ("Return -value") - NICHT direkt kodiert, sondern
       als synthetischer fuehrender Literal-Term 0 realisiert, gefolgt
       vom eigentlichen Term mit op='-' ("0 - value") - nutzt die
       bestehende +/--Ketten-Codegenerierung (emit_int_expr()) komplett
       unveraendert wieder. */
    if (p->cur.kind == TOK_MINUS) {
        advance(p);
        if (p->failed) return NULL;
        NcIntTerm *zero = (NcIntTerm *)calloc(1, sizeof(NcIntTerm));
        zero->op = '+';
        zero->is_var = 0;
        zero->literal = 0;
        head = tail = zero;
        op = '-';
    }
    for (;;) {
        NcIntTerm *term = (NcIntTerm *)calloc(1, sizeof(NcIntTerm));
        term->op = op;
        if (is_ident(p, "PeekIntAt")) {
            /* "PeekIntAt(AddrExpr, OffsetExpr)" (v0.27, siehe
               NOVALANG_SPEC_v0.27.md) - GENERALISIERTE Speicherlese-
               Operation mit LAUFZEIT-berechneter Adresse (kein
               benannter Puffer, siehe ast.h is_peek_at-Kommentar).
               Nur als EINZIGER Term erlaubt (wie Peek mit Laufzeit-
               Offset-Variable, siehe unten) - der Codegen braucht EAX/
               ECX/EBX als freie Scratch-Register fuer die Addr+Offset-
               Berechnung. */
            if (tail != NULL) {
                fail(p, "PeekIntAt nur als einziger Term erlaubt (nicht in einer +/--Kette)");
                free(term);
                return NULL;
            }
            advance(p);
            expect_kind(p, TOK_LPAREN, "'('");
            if (p->failed) { free(term); return NULL; }
            NcIntTerm *addrExpr = parse_int_expr(p);
            if (p->failed || !addrExpr) { free(term); return NULL; }
            expect_kind(p, TOK_COMMA, "','");
            if (p->failed) { free(term); return NULL; }
            NcIntTerm *offsetExpr = parse_int_expr(p);
            if (p->failed || !offsetExpr) { free(term); return NULL; }
            expect_kind(p, TOK_RPAREN, "')'");
            if (p->failed) { free(term); return NULL; }
            term->is_peek_at = 1;
            term->peek_at_addr_expr = addrExpr;
            term->peek_at_offset_expr = offsetExpr;
            if (tail) tail->next = term; else head = term;
            tail = term;
            if (p->cur.kind == TOK_PLUS) { op = '+'; advance(p); continue; }
            if (p->cur.kind == TOK_MINUS) { op = '-'; advance(p); continue; }
            if (p->cur.kind == TOK_STAR) { op = '*'; advance(p); continue; }
            if (p->cur.kind == TOK_SLASH) { op = '/'; advance(p); continue; }
            if (p->cur.kind == TOK_PERCENT) { op = '%'; advance(p); continue; }
            break;
        }
        int is_peek = 0; uint32_t peek_addr = 0; int peek_width = 0; int64_t lit = 0;
        int offset_is_var = 0; uint32_t offset_var_index = 0;
        int special = try_parse_special_term(p, &is_peek, &peek_addr, &peek_width, &lit,
                                              &offset_is_var, &offset_var_index);
        if (special < 0) { free(term); return NULL; }
        if (special == 1) {
            if (is_peek) {
                /* v0.15-Grenze (siehe NOVALANG_SPEC_v0.15.md): ein
                   Peek mit Laufzeit-Offset-Variable ist NUR als EINZIGER
                   Term erlaubt (Codegen laedt dafuer den Offset nach
                   ECX und das Ergebnis direkt nach EAX) - als
                   NICHT-erster Term einer +/--Kette wuerde das mit dem
                   ECX-Akkumulator-Scratch fuer PeekByte-Fortsetzungen
                   kollidieren (siehe emit_int_expr()). Bewusst
                   abgelehnt statt stillschweigend falschen Code zu
                   erzeugen. */
                if (offset_is_var && tail != NULL) {
                    fail(p, "Peek mit Laufzeit-Offset-Variable nur als einziger Term erlaubt (nicht in einer +/--Kette)");
                    free(term);
                    return NULL;
                }
                term->is_peek = 1; term->peek_addr = peek_addr; term->peek_width = peek_width;
                term->peek_offset_is_var = offset_is_var; term->peek_offset_var_index = offset_var_index;
            }
            else { term->is_var = 0; term->literal = lit; }
        } else if (p->cur.kind == TOK_INT) {
            term->is_var = 0;
            term->literal = p->cur.int_val;
            advance(p);
        } else if (p->cur.kind == TOK_IDENT) {
            int idx = parse_var_ref(p);
            if (idx < 0) { if (!p->failed) fail(p, "unbekannte Integer-Variable"); free(term); return NULL; }
            term->is_var = 1;
            term->var_index = (uint32_t)idx;
        } else {
            fail(p, "Ganzzahlliteral, Variable, AddressOf(...) oder PeekInt(...) erwartet");
            free(term);
            return NULL;
        }
        if (tail) tail->next = term; else head = term;
        tail = term;
        if (p->failed) return NULL;
        if (p->cur.kind == TOK_PLUS) { op = '+'; advance(p); continue; }
        if (p->cur.kind == TOK_MINUS) { op = '-'; advance(p); continue; }
        if (p->cur.kind == TOK_STAR) { op = '*'; advance(p); continue; }
        if (p->cur.kind == TOK_SLASH) { op = '/'; advance(p); continue; }
        if (p->cur.kind == TOK_PERCENT) { op = '%'; advance(p); continue; }
        break;
    }
    return head;
}

/* DblExpr := DblTerm (("+" | "-" | "*" | "/") DblTerm)* (v0.22, siehe
   NOVALANG_SPEC_v0.22.md) - echte Laufzeit-Gleitkomma-Arithmetik per
   SSE2 (siehe codegen_x86.c emit_dbl_expr()). Links-nach-rechts
   ausgewertet, OHNE Operator-Praezedenz (bewusst analog zu
   parse_int_expr() - eine spaetere Version koennte Praezedenz/Klammern
   nachruesten). DblTerm := FloatLiteral | IntLiteral (nach double
   promoviert) | Ident (muss eine bereits per "Dim ... As Double"
   deklarierte Laufzeit-Variable sein, siehe find_dbl_var()). */
static NcDblTerm *parse_dbl_expr(NcParser *p) {
    NcDblTerm *head = NULL, *tail = NULL;
    char op = '+';
    if (p->cur.kind == TOK_MINUS) {
        advance(p);
        if (p->failed) return NULL;
        NcDblTerm *zero = (NcDblTerm *)calloc(1, sizeof(NcDblTerm));
        zero->op = '+';
        zero->is_var = 0;
        zero->literal = 0.0;
        head = tail = zero;
        op = '-';
    }
    for (;;) {
        NcDblTerm *term = (NcDblTerm *)calloc(1, sizeof(NcDblTerm));
        term->op = op;
        if (is_ident(p, "ToDouble")) {
            /* "ToDouble(IntExpr)" (v0.26, siehe NOVALANG_SPEC_v0.26.md) -
               ECHTE cvtsi2sd-Hardwareinstruktion, die Umkehrung von
               ToInt() (v0.22). ANDERS als Sqrt darf das Argument ein
               BELIEBIGER IntExpr sein (nicht nur ein einzelner Wert). */
            advance(p);
            expect_kind(p, TOK_LPAREN, "'('");
            if (p->failed) { free(term); return NULL; }
            NcIntTerm *inner = parse_int_expr(p);
            if (p->failed || !inner) { free(term); return NULL; }
            expect_kind(p, TOK_RPAREN, "')'");
            if (p->failed) { free(term); return NULL; }
            term->is_to_double = 1;
            term->to_double_expr = inner;
        } else if (is_ident(p, "PeekDouble")) {
            /* "PeekDouble(buffer, byteOffset)" (v0.27, siehe
               NOVALANG_SPEC_v0.27.md) - analog zu PeekInt/PeekByte
               (benannter Puffer, Literal- ODER Variable-Offset), aber
               8 Byte breit (movsd statt mov/movzx). Nur als EINZIGER
               Term einer Expression erlaubt (einfachste, sichere
               Grenze - vermeidet jede Diskussion um XMM1-Akkumulator-
               Kollisionen analog zum Peek-Variable-Offset-Fall in
               parse_int_expr()). */
            if (tail != NULL) {
                fail(p, "PeekDouble nur als einziger Term erlaubt (nicht in einer +/--/*//-Kette)");
                free(term);
                return NULL;
            }
            advance(p);
            expect_kind(p, TOK_LPAREN, "'('");
            if (p->failed) { free(term); return NULL; }
            if (p->cur.kind != TOK_IDENT) { fail(p, "Puffername erwartet (PeekDouble)"); free(term); return NULL; }
            int bidx = find_buffer(p, p->cur.text, p->cur.len);
            if (bidx < 0) { fail(p, "unbekannter Puffer (nicht per 'Dim ... As Buffer' definiert)"); free(term); return NULL; }
            advance(p);
            expect_kind(p, TOK_COMMA, "','");
            if (p->failed) { free(term); return NULL; }
            if (p->cur.kind == TOK_INT) {
                int64_t offset = p->cur.int_val;
                if (offset < 0 || offset + 8 > (int64_t)p->mod->buf_size[bidx]) {
                    fail(p, "PeekDouble-Offset ausserhalb des Puffers");
                    free(term);
                    return NULL;
                }
                term->peek_dbl_addr = buffer_addr(p, bidx) + (uint32_t)offset;
                term->peek_dbl_offset_is_var = 0;
                advance(p);
            } else if (p->cur.kind == TOK_IDENT) {
                int vidx = lookup_var(p, p->cur.text, p->cur.len);
                if (vidx < 0) { fail(p, "unbekannte Integer-Variable als PeekDouble-Offset"); free(term); return NULL; }
                term->peek_dbl_addr = buffer_addr(p, bidx);
                term->peek_dbl_offset_is_var = 1;
                term->peek_dbl_offset_var_index = (uint32_t)vidx;
                advance(p);
            } else {
                fail(p, "Ganzzahl-Byteoffset oder Integer-Variable erwartet (PeekDouble)");
                free(term);
                return NULL;
            }
            expect_kind(p, TOK_RPAREN, "')'");
            if (p->failed) { free(term); return NULL; }
            term->is_peek_double = 1;
        } else if (is_ident(p, "PeekDoubleAt")) {
            /* "PeekDoubleAt(AddrExpr, OffsetExpr)" (v0.27) -
               generalisiert wie PeekIntAt (parse_int_expr()), aber fuer
               Double (movsd statt mov). Nur als EINZIGER Term erlaubt. */
            if (tail != NULL) {
                fail(p, "PeekDoubleAt nur als einziger Term erlaubt (nicht in einer +/--/*//-Kette)");
                free(term);
                return NULL;
            }
            advance(p);
            expect_kind(p, TOK_LPAREN, "'('");
            if (p->failed) { free(term); return NULL; }
            NcIntTerm *addrExpr = parse_int_expr(p);
            if (p->failed || !addrExpr) { free(term); return NULL; }
            expect_kind(p, TOK_COMMA, "','");
            if (p->failed) { free(term); return NULL; }
            NcIntTerm *offsetExpr = parse_int_expr(p);
            if (p->failed || !offsetExpr) { free(term); return NULL; }
            expect_kind(p, TOK_RPAREN, "')'");
            if (p->failed) { free(term); return NULL; }
            term->is_peek_dbl_at = 1;
            term->peek_dbl_at_addr_expr = addrExpr;
            term->peek_dbl_at_offset_expr = offsetExpr;
        } else if (is_ident(p, "Sqrt")) {
            /* "Sqrt(Literal|Variable)" (v0.24, siehe NOVALANG_SPEC_v0.24.md)
               - ECHTE sqrtsd-Hardwareinstruktion (siehe codegen_x86.c
               emit_dbl_expr()). Bewusst NUR ein einzelner Wert als
               Argument, KEIN verschachtelter Ausdruck - "Sqrt(a*a+b*b)"
               braucht einen Dim-Zwischenschritt (siehe Spec). */
            advance(p);
            expect_kind(p, TOK_LPAREN, "'('");
            if (p->failed) { free(term); return NULL; }
            if (p->cur.kind == TOK_FLOAT) {
                term->is_var = 0;
                term->literal = p->cur.float_val;
                advance(p);
            } else if (p->cur.kind == TOK_INT) {
                term->is_var = 0;
                term->literal = (double)p->cur.int_val;
                advance(p);
            } else if (p->cur.kind == TOK_IDENT) {
                int idx = lookup_dbl_var(p, p->cur.text, p->cur.len);
                if (idx < 0) { fail(p, "unbekannte Double-Variable (Sqrt-Argument)"); free(term); return NULL; }
                term->is_var = 1;
                term->var_index = (uint32_t)idx;
                advance(p);
            } else {
                fail(p, "Gleitkommaliteral, Ganzzahlliteral oder Double-Variable erwartet (Sqrt-Argument)");
                free(term);
                return NULL;
            }
            expect_kind(p, TOK_RPAREN, "')'");
            if (p->failed) { free(term); return NULL; }
            term->is_sqrt = 1;
        } else if (p->cur.kind == TOK_FLOAT) {
            term->is_var = 0;
            term->literal = p->cur.float_val;
            advance(p);
        } else if (p->cur.kind == TOK_INT) {
            term->is_var = 0;
            term->literal = (double)p->cur.int_val;
            advance(p);
        } else if (p->cur.kind == TOK_IDENT) {
            int idx = lookup_dbl_var(p, p->cur.text, p->cur.len);
            if (idx < 0) { fail(p, "unbekannte Double-Variable (nicht per 'Dim ... As Double' definiert, und kein Double-Parameter)"); free(term); return NULL; }
            term->is_var = 1;
            term->var_index = (uint32_t)idx;
            advance(p);
        } else {
            fail(p, "Gleitkommaliteral, Ganzzahlliteral, Double-Variable oder Sqrt(...) erwartet");
            free(term);
            return NULL;
        }
        if (tail) tail->next = term; else head = term;
        tail = term;
        if (p->failed) return NULL;
        if (p->cur.kind == TOK_PLUS) { op = '+'; advance(p); continue; }
        if (p->cur.kind == TOK_MINUS) { op = '-'; advance(p); continue; }
        if (p->cur.kind == TOK_STAR) { op = '*'; advance(p); continue; }
        if (p->cur.kind == TOK_SLASH) { op = '/'; advance(p); continue; }
        break;
    }
    return head;
}

static int is_cmp_token(NcTokenKind k) {
    return k == TOK_EQUALS || k == TOK_NE || k == TOK_LT ||
           k == TOK_GT || k == TOK_LE || k == TOK_GE;
}

static NcCmpOp token_to_cmp(NcTokenKind k) {
    switch (k) {
        case TOK_EQUALS: return CMP_EQ;
        case TOK_NE: return CMP_NE;
        case TOK_LT: return CMP_LT;
        case TOK_GT: return CMP_GT;
        case TOK_LE: return CMP_LE;
        default: return CMP_GE;
    }
}

static NcStmt *parse_stmt_list(NcParser *p, int allow_else_stop, int allow_catch_stop);
static int parse_sys_arg(NcParser *p, NcSysArg *out);

/* ConsoleStmt := "Console" "." ("WriteLine" "(" StringExpr ")" |
                                  "WriteBuffer" "(" Ident "," SysArg ")") NEWLINE
   WriteBuffer (v0.7, siehe NOVALANG_SPEC_v0.7.md): gibt `laenge` Byte
   aus `puffer` 1:1 aus - KEIN automatisches "\r\n" (anders als
   WriteLine) und die Laenge ist haeufig eine LAUFZEIT-Groesse (Variable),
   nicht wie bei WriteLine aus einem Compile-Zeit-Literal abgeleitet. */
static NcStmt *parse_writeline(NcParser *p) {
    advance(p); /* "Console" */
    expect_kind(p, TOK_DOT, "'.'");
    if (p->failed) return NULL;

    if (is_ident(p, "WriteBuffer")) {
        advance(p);
        expect_kind(p, TOK_LPAREN, "'('");
        if (p->failed) return NULL;
        if (p->cur.kind != TOK_IDENT) { fail(p, "Puffername erwartet (WriteBuffer)"); return NULL; }
        int idx = find_buffer(p, p->cur.text, p->cur.len);
        if (idx < 0) { fail(p, "unbekannter Puffer (nicht per 'Dim ... As Buffer' definiert)"); return NULL; }
        uint32_t buf_addr = buffer_addr(p, idx);
        advance(p);
        expect_kind(p, TOK_COMMA, "','");
        if (p->failed) return NULL;
        NcSysArg len_arg;
        memset(&len_arg, 0, sizeof(len_arg));
        if (parse_sys_arg(p, &len_arg) != 0) return NULL;
        expect_kind(p, TOK_RPAREN, "')'");
        if (p->failed) return NULL;
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) return NULL;

        NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
        st->kind = STMT_WRITEBUFFER;
        st->writebuf_addr = buf_addr;
        st->writebuf_len = len_arg;
        return st;
    }

    if (!is_ident(p, "WriteLine")) { fail(p, "'WriteLine' oder 'WriteBuffer' erwartet"); return NULL; }
    advance(p);
    expect_kind(p, TOK_LPAREN, "'('");
    if (p->failed) return NULL;
    uint32_t slen = 0;
    char *str = parse_string_expr(p, &slen);
    if (p->failed || !str) return NULL;
    expect_kind(p, TOK_RPAREN, "')'");
    if (p->failed) { free(str); return NULL; }
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) { free(str); return NULL; }

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_WRITELINE;
    st->string_arg = str;
    st->string_len = slen;
    return st;
}

/* ReturnStmt (v0.9, siehe NOVALANG_SPEC_v0.9.md): in Main unveraendert
   "Return" IntLiteral NEWLINE (STMT_RETURN - geht in die dauerhafte
   YIELD-Schleife, siehe codegen_x86.c, Rueckgabewert wird NICHT
   kodiert). In jeder ANDEREN Function: "Return" IntExpr NEWLINE
   (STMT_FUNC_RETURN - echter Funktionsrueckgabewert in EAX, echtes
   "ret") - ODER, seit v0.23 (siehe NOVALANG_SPEC_v0.23.md), wenn die
   umschliessende Function "As Double" deklariert (p->current_func_
   returns_double, von parse_function() VOR dem Body gesetzt): "Return"
   DblExpr NEWLINE (XMM0 statt EAX, echtes "ret"). Main selbst kann
   NIEMALS "As Double" deklarieren (siehe parse_function()), der
   p->in_main-Zweig oben bleibt daher unveraendert Integer-only. */
static NcStmt *parse_return(NcParser *p) {
    advance(p); /* "Return" */
    if (p->in_main) {
        if (p->cur.kind != TOK_INT) { fail(p, "Ganzzahlliteral erwartet (Return in Main kennt keine Ausdruecke)"); return NULL; }
        int64_t val = p->cur.int_val;
        advance(p);
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) return NULL;

        NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
        st->kind = STMT_RETURN;
        st->int_arg = val;
        return st;
    }

    if (p->current_func_returns_double) {
        NcDblTerm *dexpr = parse_dbl_expr(p);
        if (p->failed || !dexpr) return NULL;
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) return NULL;

        NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
        st->kind = STMT_FUNC_RETURN;
        st->return_is_double = 1;
        st->return_dexpr = dexpr;
        return st;
    }

    NcIntTerm *expr = parse_int_expr(p);
    if (p->failed || !expr) return NULL;
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_FUNC_RETURN;
    st->return_expr = expr;
    return st;
}

/* ThrowStmt (v0.19, siehe NOVALANG_SPEC_v0.19.md): "Throw" "New" Ident
   "(" StringExpr ")" NEWLINE. Der Exception-Typname (Ident nach "New")
   wird NUR geparst und verworfen - es gibt kein Exception-Typsystem.
   NovaOS kennt kein Stack-Unwinding/Catch: Throw gibt die Nachricht aus
   und haelt den Prozess danach PERMANENT an (siehe codegen_x86.c). */
static NcStmt *parse_throw(NcParser *p) {
    advance(p); /* "Throw" */
    expect_kind(p, TOK_KW_NEW, "'New'");
    if (p->failed) return NULL;
    if (p->cur.kind != TOK_IDENT) { fail(p, "Exception-Typname erwartet (Throw New ...)"); return NULL; }
    advance(p); /* Exception-Typname - bewusst verworfen, siehe Kommentar oben */
    expect_kind(p, TOK_LPAREN, "'('");
    if (p->failed) return NULL;
    uint32_t slen = 0;
    char *str = parse_string_expr(p, &slen);
    if (p->failed || !str) return NULL;
    expect_kind(p, TOK_RPAREN, "')'");
    if (p->failed) { free(str); return NULL; }
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) { free(str); return NULL; }

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_THROW;
    st->string_arg = str;
    st->string_len = slen;
    return st;
}

/* TryStmt (v0.21, siehe NOVALANG_SPEC_v0.21.md): "Try" NEWLINE
   Statement* "Catch" (Ident "As" Ident)? NEWLINE Statement* "End" "Try"
   NEWLINE. EINFACHE, NICHT verschachtelbare Version (siehe p->in_try):
   faengt JEDEN "Throw" innerhalb des Try-Koerpers ab (kein Exception-
   Typsystem, daher kein typselektives Catch, siehe codegen_x86.c
   NcCodegenCtx::catch_active) und fuehrt dann den Catch-Koerper aus,
   statt den Prozess anzuhalten. Der optionale "Catch <Name> As <Typ>"
   wird geparst, aber NICHT gespeichert/nutzbar gemacht (kein Exception-
   Objektmodell) - wie der Exception-Typname bei "Throw New ...". KEIN
   Stack-Unwinding ueber Funktionsgrenzen: ein Throw in einer
   AUFGERUFENEN Function wird von einem Try in der aufrufenden Function
   NICHT abgefangen. */
static NcStmt *parse_try(NcParser *p) {
    if (p->in_try) { fail(p, "verschachteltes Try nicht unterstuetzt (v0.21-Grenze)"); return NULL; }
    advance(p); /* "Try" */
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;
    skip_newlines(p);

    p->in_try = 1;
    NcStmt *try_body = parse_stmt_list(p, 0, 1 /* bei 'Catch' anhalten */);
    p->in_try = 0;
    if (p->failed) return NULL;

    expect_kind(p, TOK_KW_CATCH, "'Catch'");
    if (p->failed) return NULL;
    if (p->cur.kind == TOK_IDENT) {
        advance(p); /* Exception-Variablenname - verworfen, siehe Kommentar oben */
        expect_kind(p, TOK_KW_AS, "'As'");
        if (p->failed) return NULL;
        if (p->cur.kind != TOK_IDENT) { fail(p, "Exception-Typname erwartet (Catch ... As ...)"); return NULL; }
        advance(p); /* Exception-Typname - verworfen */
    }
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;
    skip_newlines(p);

    NcStmt *catch_body = parse_stmt_list(p, 0, 0);
    if (p->failed) return NULL;

    expect_kind(p, TOK_KW_END, "'End'");
    expect_kind(p, TOK_KW_TRY, "'Try'");
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_TRY;
    st->if_then_body = try_body;
    st->if_else_body = catch_body;
    return st;
}

/* Ein Operand von SysCall(...)/PokeInt(...) - Literal/Variable/
   "AddressOf(...)"/"PeekInt(...)", bewusst KEIN verschachtelter
   Ausdruck (siehe NOVALANG_SPEC_v0.4.md Abschnitt 3). */
static int parse_sys_arg(NcParser *p, NcSysArg *out) {
    int is_peek = 0; uint32_t peek_addr = 0; int peek_width = 0; int64_t lit = 0;
    int offset_is_var = 0; uint32_t offset_var_index = 0;
    int special = try_parse_special_term(p, &is_peek, &peek_addr, &peek_width, &lit,
                                          &offset_is_var, &offset_var_index);
    if (special < 0) return -1;
    if (special == 1) {
        if (is_peek) {
            out->is_peek = 1; out->peek_addr = peek_addr; out->peek_width = peek_width;
            out->peek_offset_is_var = offset_is_var; out->peek_offset_var_index = offset_var_index;
        }
        else { out->is_var = 0; out->literal = lit; }
        return 0;
    }
    if (p->cur.kind == TOK_INT) {
        out->is_var = 0;
        out->literal = p->cur.int_val;
        advance(p);
        return 0;
    }
    if (p->cur.kind == TOK_IDENT) {
        int idx = parse_var_ref(p);
        if (idx < 0) { if (!p->failed) fail(p, "unbekannte Integer-Variable in SysCall-Argument"); return -1; }
        out->is_var = 1;
        out->var_index = (uint32_t)idx;
        return 0;
    }
    fail(p, "Ganzzahlliteral, Variable, AddressOf(...) oder PeekInt(...) erwartet (SysCall-Argument)");
    return -1;
}

/* PokeStmt := "PokeInt" "(" Ident "," (IntLiteral | Ident) "," SysArg ")"
   NEWLINE - schreibt 4 Byte (PokeInt) bzw. 1 Byte (PokeByte, v0.7 - nur
   das niedrigste Byte des Werts) in einen Puffer, siehe
   NOVALANG_SPEC_v0.5.md/v0.7.md. width_name ist "PokeInt" oder
   "PokeByte" (bereits per is_ident() erkannt, siehe Aufrufer).
   Der Byteoffset ist seit v0.12 (siehe NOVALANG_SPEC_v0.12.md) ENTWEDER
   ein Ganzzahlliteral (unveraendert - Adresse komplett zur Compile-Zeit
   aufgeloest, inkl. Bereichspruefung) ODER eine bereits deklarierte
   Integer-Variable (NEU - z.B. eine mitgefuehrte Laufzeit-Zeilenlaenge;
   KEINE Bereichspruefung moeglich, der Offset ist erst zur Laufzeit
   bekannt). */
static NcStmt *parse_poke(NcParser *p, int width) {
    advance(p); /* "PokeInt" oder "PokeByte" */
    expect_kind(p, TOK_LPAREN, "'('");
    if (p->failed) return NULL;
    if (p->cur.kind != TOK_IDENT) { fail(p, "Puffername erwartet (Poke)"); return NULL; }
    int idx = find_buffer(p, p->cur.text, p->cur.len);
    if (idx < 0) { fail(p, "unbekannter Puffer (nicht per 'Dim ... As Buffer' definiert)"); return NULL; }
    advance(p);
    expect_kind(p, TOK_COMMA, "','");
    if (p->failed) return NULL;

    int offset_is_var = 0;
    uint32_t offset_var_index = 0;
    uint32_t resolved_addr = 0;
    if (p->cur.kind == TOK_INT) {
        int64_t offset = p->cur.int_val;
        if (offset < 0 || offset + width > (int64_t)p->mod->buf_size[idx]) { fail(p, "Poke-Offset ausserhalb des Puffers"); return NULL; }
        resolved_addr = buffer_addr(p, idx) + (uint32_t)offset;
        advance(p);
    } else if (p->cur.kind == TOK_IDENT) {
        int vidx = lookup_var(p, p->cur.text, p->cur.len);
        if (vidx < 0) { fail(p, "unbekannte Integer-Variable als Poke-Offset"); return NULL; }
        offset_is_var = 1;
        offset_var_index = (uint32_t)vidx;
        resolved_addr = buffer_addr(p, idx); /* nur die Basisadresse, siehe ast.h */
        advance(p);
    } else {
        fail(p, "Ganzzahl-Byteoffset oder Integer-Variable erwartet (Poke)");
        return NULL;
    }

    expect_kind(p, TOK_COMMA, "','");
    if (p->failed) return NULL;
    NcSysArg value;
    memset(&value, 0, sizeof(value));
    if (parse_sys_arg(p, &value) != 0) return NULL;
    expect_kind(p, TOK_RPAREN, "')'");
    if (p->failed) return NULL;
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_POKE;
    st->poke_addr = resolved_addr;
    st->poke_width = width;
    st->poke_offset_is_var = offset_is_var;
    st->poke_offset_var_index = offset_var_index;
    st->poke_value = value;
    return st;
}

/* "PokeDouble(buffer, byteOffset, DblExpr)" (v0.27, siehe
   NOVALANG_SPEC_v0.27.md) - 8-Byte-Variante von PokeInt/PokeByte fuer
   einen BENANNTEN Puffer (gleiche Literal-/Variable-Offset-Logik wie
   parse_poke() oben), aber der Wert ist ein VOLLER DblExpr statt eines
   einzelnen NcSysArg (Doubles kommen aus XMM0, nicht EAX). */
static NcStmt *parse_poke_double(NcParser *p) {
    advance(p); /* "PokeDouble" */
    expect_kind(p, TOK_LPAREN, "'('");
    if (p->failed) return NULL;
    if (p->cur.kind != TOK_IDENT) { fail(p, "Puffername erwartet (PokeDouble)"); return NULL; }
    int idx = find_buffer(p, p->cur.text, p->cur.len);
    if (idx < 0) { fail(p, "unbekannter Puffer (nicht per 'Dim ... As Buffer' definiert)"); return NULL; }
    advance(p);
    expect_kind(p, TOK_COMMA, "','");
    if (p->failed) return NULL;

    int offset_is_var = 0;
    uint32_t offset_var_index = 0;
    uint32_t resolved_addr = 0;
    if (p->cur.kind == TOK_INT) {
        int64_t offset = p->cur.int_val;
        if (offset < 0 || offset + 8 > (int64_t)p->mod->buf_size[idx]) { fail(p, "PokeDouble-Offset ausserhalb des Puffers"); return NULL; }
        resolved_addr = buffer_addr(p, idx) + (uint32_t)offset;
        advance(p);
    } else if (p->cur.kind == TOK_IDENT) {
        int vidx = lookup_var(p, p->cur.text, p->cur.len);
        if (vidx < 0) { fail(p, "unbekannte Integer-Variable als PokeDouble-Offset"); return NULL; }
        offset_is_var = 1;
        offset_var_index = (uint32_t)vidx;
        resolved_addr = buffer_addr(p, idx);
        advance(p);
    } else {
        fail(p, "Ganzzahl-Byteoffset oder Integer-Variable erwartet (PokeDouble)");
        return NULL;
    }

    expect_kind(p, TOK_COMMA, "','");
    if (p->failed) return NULL;
    NcDblTerm *value = parse_dbl_expr(p);
    if (p->failed || !value) return NULL;
    expect_kind(p, TOK_RPAREN, "')'");
    if (p->failed) return NULL;
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_POKE_DOUBLE;
    st->poke_dbl_addr = resolved_addr;
    st->poke_dbl_offset_is_var = offset_is_var;
    st->poke_dbl_offset_var_index = offset_var_index;
    st->poke_dbl_value = value;
    return st;
}

/* "PokeIntAt(AddrExpr, OffsetExpr, ValueExpr)" bzw. "PokeDoubleAt(...,
   DblExpr)" (v0.27, siehe NOVALANG_SPEC_v0.27.md) - generalisierte
   Speicherschreib-Operation mit LAUFZEIT-berechneter Adresse (kein
   benannter Puffer, siehe ast.h is_peek_at-Kommentar) - macht Arrays/
   Mehrfach-Rueckgabewerte ueber Funktionsgrenzen hinweg moeglich
   (Aufrufer uebergibt AddressOf(buf) als gewoehnliches Integer-
   Argument). is_double waehlt zwischen den beiden Varianten. */
static NcStmt *parse_poke_at(NcParser *p, int is_double) {
    advance(p); /* "PokeIntAt" oder "PokeDoubleAt" */
    expect_kind(p, TOK_LPAREN, "'('");
    if (p->failed) return NULL;
    NcIntTerm *addrExpr = parse_int_expr(p);
    if (p->failed || !addrExpr) return NULL;
    expect_kind(p, TOK_COMMA, "','");
    if (p->failed) return NULL;
    NcIntTerm *offsetExpr = parse_int_expr(p);
    if (p->failed || !offsetExpr) return NULL;
    expect_kind(p, TOK_COMMA, "','");
    if (p->failed) return NULL;

    NcIntTerm *intValue = NULL;
    NcDblTerm *dblValue = NULL;
    if (is_double) {
        dblValue = parse_dbl_expr(p);
        if (p->failed || !dblValue) return NULL;
    } else {
        intValue = parse_int_expr(p);
        if (p->failed || !intValue) return NULL;
    }
    expect_kind(p, TOK_RPAREN, "')'");
    if (p->failed) return NULL;
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = is_double ? STMT_POKE_DOUBLE_AT : STMT_POKE_INT_AT;
    st->poke_at_addr_expr = addrExpr;
    st->poke_at_offset_expr = offsetExpr;
    st->poke_at_int_value = intValue;
    st->poke_at_dbl_value = dblValue;
    return st;
}

/* "PokeString(buf, byteOffset, StringExpr)" - schreibt compile-time-
   bekannte String-Bytes in einen Puffer (siehe NOVALANG_SPEC_v0.5.md).
   Erzeugt KEINEN Statement-Knoten (reine Daten-Initialisierung, wie
   String-"Dim") - traegt sich direkt in mod->patch_* ein. */
static void parse_poke_string(NcParser *p) {
    advance(p); /* "PokeString" */
    expect_kind(p, TOK_LPAREN, "'('");
    if (p->failed) return;
    if (p->cur.kind != TOK_IDENT) { fail(p, "Puffername erwartet (PokeString)"); return; }
    int idx = find_buffer(p, p->cur.text, p->cur.len);
    if (idx < 0) { fail(p, "unbekannter Puffer (nicht per 'Dim ... As Buffer' definiert)"); return; }
    advance(p);
    expect_kind(p, TOK_COMMA, "','");
    if (p->failed) return;
    if (p->cur.kind != TOK_INT) { fail(p, "Ganzzahl-Byteoffset erwartet (PokeString)"); return; }
    int64_t offset = p->cur.int_val;
    advance(p);
    expect_kind(p, TOK_COMMA, "','");
    if (p->failed) return;
    uint32_t slen = 0;
    char *str = parse_string_expr(p, &slen);
    if (p->failed || !str) return;
    if (offset < 0 || offset + (int64_t)slen > (int64_t)p->mod->buf_size[idx]) {
        fail(p, "PokeString ueberschreitet den Puffer");
        free(str);
        return;
    }
    expect_kind(p, TOK_RPAREN, "')'");
    if (p->failed) { free(str); return; }
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) { free(str); return; }

    if (p->mod->patch_count >= 16u) { fail(p, "zu viele PokeString-Aufrufe (v0.5-Limit 16)"); free(str); return; }
    p->mod->patch_bytes[p->mod->patch_count] = str;
    p->mod->patch_addr[p->mod->patch_count] = buffer_addr(p, idx) + (uint32_t)offset;
    p->mod->patch_len[p->mod->patch_count] = slen;
    p->mod->patch_count++;
}

/* SysCallAssignStmt := Ident "=" "SysCall" "(" SysArg "," SysArg ","
   SysArg "," SysArg ")" NEWLINE - direkter Zugriff auf den NovaOS-
   Syscall-Mechanismus (service/operation/arg1/arg2, siehe syscall.c
   syscall_dispatch() - EAX/EBX/ECX/EDX/ESI, int 0x80, Ergebnis in EAX),
   siehe NOVALANG_SPEC_v0.4.md. target_idx ist der Index der bereits per
   find_int_var() aufgeloesten Ziel-Variable. */
static NcStmt *parse_assign_syscall(NcParser *p, int target_idx) {
    advance(p); /* "SysCall" */
    expect_kind(p, TOK_LPAREN, "'('");
    if (p->failed) return NULL;
    NcSysArg args[4];
    memset(args, 0, sizeof(args));
    for (int i = 0; i < 4; ++i) {
        if (parse_sys_arg(p, &args[i]) != 0) return NULL;
        if (i < 3) expect_kind(p, TOK_COMMA, "','");
        if (p->failed) return NULL;
    }
    expect_kind(p, TOK_RPAREN, "')'");
    if (p->failed) return NULL;
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_ASSIGN_SYSCALL;
    st->assign_var_index = (uint32_t)target_idx;
    for (int i = 0; i < 4; ++i) st->syscall_args[i] = args[i];
    return st;
}

/* CallAssignStmt (v0.9, siehe NOVALANG_SPEC_v0.9.md): "x = FuncName(arg1,
   ...)" - Aufruf einer anderen, bereits bekannten Function (echtes
   "call rel32"/"ret", siehe codegen_x86.c). Arguments nutzen dieselbe
   eingeschraenkte SysArg-Grammatik wie SysCall(...) (Literal/Variable/
   AddressOf/Peek, kein verschachtelter Ausdruck) - v0.23 ERGAENZT um
   Double-Argumente (siehe NOVALANG_SPEC_v0.23.md): ein Gleitkomma-
   literal (TOK_FLOAT) ODER eine bereits bekannte Double-Variable wird
   OHNE Kenntnis der Callee-Signatur als Double-Argument erkannt (die
   Callee-Function ist beim Parsen von Main's Aufrufen typischerweise
   noch nicht vollstaendig geparst, nur per Namen vorab bekannt - siehe
   all_func_names-Kommentar oben) - der Parser verlaesst sich bewusst
   darauf, dass Aufrufer und Callee an dieser Position uebereinstimmen
   (keine Signaturpruefung in dieser Version, wie schon bei Arity, siehe
   emit_stmt_list()). target_is_double waehlt, ob der Rueckgabewert (bei
   1: XMM0/movsd in einen Double-Slot, bei 0: EAX wie bisher) geschrieben
   wird - target_idx indiziert dann dbl_var_* statt int_var_*. */
static NcStmt *parse_call(NcParser *p, int target_idx, int target_is_double) {
    int func_idx = find_function_any(p, p->cur.text, p->cur.len);
    advance(p); /* Funktionsname */
    expect_kind(p, TOK_LPAREN, "'('");
    if (p->failed) return NULL;

    NcSysArg args[8];
    NcDblArg dargs[8];
    int arg_is_double[8];
    memset(args, 0, sizeof(args));
    memset(dargs, 0, sizeof(dargs));
    memset(arg_is_double, 0, sizeof(arg_is_double));
    uint32_t arg_count = 0;
    if (p->cur.kind != TOK_RPAREN) {
        for (;;) {
            if (arg_count >= 8u) { fail(p, "zu viele Argumente (v0.9-Limit 8)"); return NULL; }
            if (p->cur.kind == TOK_FLOAT) {
                arg_is_double[arg_count] = 1;
                dargs[arg_count].is_var = 0;
                dargs[arg_count].literal = p->cur.float_val;
                advance(p);
            } else if (p->cur.kind == TOK_IDENT && lookup_dbl_var(p, p->cur.text, p->cur.len) >= 0) {
                int didx = lookup_dbl_var(p, p->cur.text, p->cur.len);
                arg_is_double[arg_count] = 1;
                dargs[arg_count].is_var = 1;
                dargs[arg_count].var_index = (uint32_t)didx;
                advance(p);
            } else {
                if (parse_sys_arg(p, &args[arg_count]) != 0) return NULL;
            }
            arg_count++;
            if (p->cur.kind == TOK_COMMA) { advance(p); continue; }
            break;
        }
    }
    expect_kind(p, TOK_RPAREN, "')'");
    if (p->failed) return NULL;
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_ASSIGN_CALL;
    st->assign_var_index = (uint32_t)target_idx;
    st->assign_is_double = target_is_double;
    st->call_func_index = (uint32_t)func_idx;
    for (uint32_t i = 0; i < arg_count; ++i) {
        st->call_args[i] = args[i];
        st->call_dbl_args[i] = dargs[i];
        st->call_arg_is_double[i] = arg_is_double[i];
    }
    st->call_arg_count = arg_count;
    return st;
}

/* AssignStmt := Ident "=" (IntExpr | SysCallExpr | CallExpr) NEWLINE
   (Ident muss bereits per "Dim ... As Integer" deklariert sein, oder
   ein per Namensmangling aufgeloester Parameter, siehe lookup_var()). */
static NcStmt *parse_assign(NcParser *p) {
    int idx = lookup_var(p, p->cur.text, p->cur.len);
    if (idx >= 0 && p->mod->int_var_is_const[idx]) {
        fail(p, "Zuweisung an eine Const-Variable nicht erlaubt");
        return NULL;
    }
    advance(p); /* Ident */
    expect_kind(p, TOK_EQUALS, "'='");
    if (p->failed) return NULL;

    if (is_ident(p, "SysCall")) return parse_assign_syscall(p, idx);
    if (p->cur.kind == TOK_IDENT && find_function_any(p, p->cur.text, p->cur.len) >= 0) {
        return parse_call(p, idx, 0);
    }
    if (is_ident(p, "ToInt")) {
        /* "x = ToInt(DblExpr)" (v0.22, siehe NOVALANG_SPEC_v0.22.md) -
           echte Gleitkomma-nach-Ganzzahl-Konvertierung (cvttsd2si,
           Abschneiden Richtung Null, siehe codegen_x86.c) in eine
           bereits per "Dim x As Integer" deklarierte Ganzzahlvariable. */
        advance(p);
        expect_kind(p, TOK_LPAREN, "'('");
        if (p->failed) return NULL;
        NcDblTerm *dexpr = parse_dbl_expr(p);
        if (p->failed || !dexpr) return NULL;
        expect_kind(p, TOK_RPAREN, "')'");
        if (p->failed) return NULL;
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) return NULL;

        NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
        st->kind = STMT_ASSIGN_INT_FROM_DBL;
        st->assign_var_index = (uint32_t)idx;
        st->assign_dbl_expr = dexpr;
        return st;
    }

    NcIntTerm *expr = parse_int_expr(p);
    if (p->failed || !expr) return NULL;
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_ASSIGN_INT;
    st->assign_var_index = (uint32_t)idx;
    st->assign_expr = expr;
    return st;
}

/* DblAssignStmt := Ident "=" DblExpr NEWLINE (v0.22, siehe
   NOVALANG_SPEC_v0.22.md) - Ident muss bereits per "Dim ... As Double"
   deklariert sein (siehe Aufrufer in parse_stmt_list(), der find_dbl_var()
   VOR dem Aufruf prueft). Keine Const-Variante fuer Laufzeit-Doubles in
   dieser Version (siehe ast.h dbl_var_*-Kommentar), daher anders als
   parse_assign() keine Const-Schreibschutzpruefung noetig. */
static NcStmt *parse_assign_dbl(NcParser *p) {
    int idx = lookup_dbl_var(p, p->cur.text, p->cur.len);
    advance(p); /* Ident */
    expect_kind(p, TOK_EQUALS, "'='");
    if (p->failed) return NULL;
    /* v0.23 (siehe NOVALANG_SPEC_v0.23.md): "y = FuncName(...)", wobei
       FuncName eine Double zurueckgibt (XMM0 statt EAX, siehe
       parse_call()/emit_stmt_list()) - dieselbe Erkennung wie in
       parse_assign() fuer den Integer-Fall. */
    if (p->cur.kind == TOK_IDENT && find_function_any(p, p->cur.text, p->cur.len) >= 0) {
        return parse_call(p, idx, 1);
    }
    NcDblTerm *expr = parse_dbl_expr(p);
    if (p->failed || !expr) return NULL;
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_ASSIGN_DBL;
    st->assign_dbl_var_index = (uint32_t)idx;
    st->assign_dbl_expr = expr;
    return st;
}

/* Cond := Ident CmpOp (IntLiteral | Ident) - gemeinsame Bedingungs-
   Grammatik von If UND While (siehe NOVALANG_SPEC_v0.3.md/v0.6.md). Die
   linke Seite MUSS eine bereits deklarierte Integer-Variable sein (kein
   beliebiger Ausdruck). 0 = Erfolg, -1 = Fehler (p->failed gesetzt). */
static int parse_cond(NcParser *p, uint32_t *lhs_idx, NcCmpOp *cmp,
                       int *rhs_is_var, int64_t *rhs_lit, uint32_t *rhs_idx) {
    if (p->cur.kind != TOK_IDENT) { fail(p, "Integer-Variable erwartet (Bedingung)"); return -1; }
    int lidx = parse_var_ref(p);
    if (lidx < 0) { if (!p->failed) fail(p, "unbekannte Integer-Variable in Bedingung"); return -1; }
    *lhs_idx = (uint32_t)lidx;
    if (!is_cmp_token(p->cur.kind)) { fail(p, "Vergleichsoperator erwartet (=, <>, <, >, <=, >=)"); return -1; }
    *cmp = token_to_cmp(p->cur.kind);
    advance(p);

    *rhs_is_var = 0;
    *rhs_lit = 0;
    *rhs_idx = 0;
    if (p->cur.kind == TOK_INT) {
        *rhs_lit = p->cur.int_val;
        advance(p);
    } else if (p->cur.kind == TOK_IDENT) {
        int idx = parse_var_ref(p);
        if (idx < 0) { if (!p->failed) fail(p, "unbekannte Integer-Variable in Bedingung"); return -1; }
        *rhs_is_var = 1;
        *rhs_idx = (uint32_t)idx;
    } else {
        fail(p, "Ganzzahlliteral oder Variable erwartet");
        return -1;
    }
    return 0;
}

/* IfStmt := "If" Cond "Then" NEWLINE
              Statement*
            ("Else" NEWLINE Statement*)?
            "End" "If" NEWLINE */
static NcStmt *parse_if(NcParser *p) {
    advance(p); /* "If" */
    uint32_t lhs_idx; NcCmpOp cmp; int rhs_is_var; int64_t rhs_lit; uint32_t rhs_idx;
    if (parse_cond(p, &lhs_idx, &cmp, &rhs_is_var, &rhs_lit, &rhs_idx) != 0) return NULL;

    expect_kind(p, TOK_KW_THEN, "'Then'");
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;
    skip_newlines(p);

    NcStmt *then_body = parse_stmt_list(p, 1 /* Else darf hier abbrechen */, 0);
    if (p->failed) return NULL;

    NcStmt *else_body = NULL;
    if (p->cur.kind == TOK_KW_ELSE) {
        advance(p);
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) return NULL;
        skip_newlines(p);
        else_body = parse_stmt_list(p, 0, 0);
        if (p->failed) return NULL;
    }

    expect_kind(p, TOK_KW_END, "'End'");
    expect_kind(p, TOK_KW_IF, "'If'");
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_IF;
    st->if_lhs_var_index = lhs_idx;
    st->if_cmp_op = cmp;
    st->if_rhs_is_var = rhs_is_var;
    st->if_rhs_literal = rhs_lit;
    st->if_rhs_var_index = rhs_idx;
    st->if_then_body = then_body;
    st->if_else_body = else_body;
    return st;
}

/* WhileStmt := "While" Cond NEWLINE Statement* "End" "While" NEWLINE
   (siehe NOVALANG_SPEC_v0.6.md) - kein "Exit While" in dieser Version. */
static NcStmt *parse_while(NcParser *p) {
    advance(p); /* "While" */
    uint32_t lhs_idx; NcCmpOp cmp; int rhs_is_var; int64_t rhs_lit; uint32_t rhs_idx;
    if (parse_cond(p, &lhs_idx, &cmp, &rhs_is_var, &rhs_lit, &rhs_idx) != 0) return NULL;

    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;
    skip_newlines(p);

    NcStmt *body = parse_stmt_list(p, 0, 0);
    if (p->failed) return NULL;

    expect_kind(p, TOK_KW_END, "'End'");
    expect_kind(p, TOK_KW_WHILE, "'While'");
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) return NULL;

    NcStmt *st = (NcStmt *)calloc(1, sizeof(NcStmt));
    st->kind = STMT_WHILE;
    st->if_lhs_var_index = lhs_idx;
    st->if_cmp_op = cmp;
    st->if_rhs_is_var = rhs_is_var;
    st->if_rhs_literal = rhs_lit;
    st->if_rhs_var_index = rhs_idx;
    st->if_then_body = body;
    return st;
}

/* DimStmt := "Dim" Ident "As" ("String" "=" StringExpr | "Integer" "=" IntLiteral
                                 | "Double" "=" DblExpr | "Buffer" "(" IntLiteral ")") NEWLINE
   Erzeugt fuer String/Integer/Buffer KEINEN Statement-Knoten (rein
   compile-time bzw. reine DATA-Section-Eintraege, *out_init_stmt bleibt
   NULL) - NUR "Dim ... As Double = DblExpr" (v0.22) liefert ueber
   *out_init_stmt einen echten STMT_ASSIGN_DBL-Initialisierungsknoten
   zurueck (siehe dortigen Kommentar), da ihr Initialwert ein beliebiger
   Laufzeit-Ausdruck sein darf. *out_init_stmt MUSS vom Aufrufer VORHER
   auf NULL gesetzt sein. p->failed statt eines Rueckgabewerts anzeigt
   einen Fehler. */
static void parse_dim(NcParser *p, NcStmt **out_init_stmt) {
    advance(p); /* "Dim" */
    if (p->cur.kind != TOK_IDENT) { fail(p, "Variablenname erwartet"); return; }
    if (find_symbol(p, p->cur.text, p->cur.len) || find_int_var(p, p->cur.text, p->cur.len) >= 0 ||
        find_buffer(p, p->cur.text, p->cur.len) >= 0 || find_double_var(p, p->cur.text, p->cur.len) >= 0 ||
        find_dbl_var(p, p->cur.text, p->cur.len) >= 0) {
        fail(p, "Variable bereits definiert (keine Neudeklaration/-zuweisung per Dim)");
        return;
    }
    char *name = dup_ident(p);
    advance(p);
    expect_kind(p, TOK_KW_AS, "'As'");
    if (p->failed) { free(name); return; }

    if (is_ident(p, "String")) {
        advance(p);
        expect_kind(p, TOK_EQUALS, "'='");
        if (p->failed) { free(name); return; }
        uint32_t vlen = 0;
        char *value = parse_string_expr(p, &vlen);
        if (p->failed || !value) { free(name); return; }
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) { free(name); free(value); return; }
        if (p->symbol_count >= NC_MAX_SYMBOLS) { fail(p, "zu viele String-Variablen (Limit)"); free(name); free(value); return; }
        p->symbols[p->symbol_count].name = name;
        p->symbols[p->symbol_count].value = value;
        p->symbols[p->symbol_count].len = vlen;
        p->symbol_count++;
    } else if (is_ident(p, "Integer")) {
        advance(p);
        expect_kind(p, TOK_EQUALS, "'='");
        if (p->failed) { free(name); return; }
        if (p->cur.kind != TOK_INT) { fail(p, "Ganzzahlliteral erwartet (Dim-Integer-Initialwert, kein Ausdruck)"); free(name); return; }
        int64_t initial = p->cur.int_val;
        advance(p);
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) { free(name); return; }
        if (p->mod->int_var_count >= 64u) { fail(p, "zu viele Integer-Variablen (v0.3-Limit 64)"); free(name); return; }
        p->mod->int_var_names[p->mod->int_var_count] = name;
        p->mod->int_var_initial[p->mod->int_var_count] = initial;
        p->mod->int_var_count++;
    } else if (is_ident(p, "Double")) {
        /* "Dim x As Double = DblExpr" (v0.22, siehe NOVALANG_SPEC_v0.22.md)
           - ECHTE Laufzeit-Gleitkommavariable (SSE2-Codegen), anders als
           "Const x As Double = Literal" (rein compile-time, siehe
           parse_const_decl() oben). Der Initialwert darf ein beliebiger
           DblExpr sein (nicht nur ein Literal wie bei Dim-Integer) - die
           Deklaration erzeugt deshalb, ANDERS als Dim-Integer/-String/
           -Buffer, einen echten STMT_ASSIGN_DBL-Knoten (ueber
           *out_init_stmt), der die Initialisierung als Laufzeit-Code
           ausfuehrt. Der DATA-Section-Slot selbst startet immer mit
           0.0 (siehe nc_codegen_x86()) - der Init-Code ueberschreibt ihn
           beim allerersten Ausfuehren. */
        advance(p);
        expect_kind(p, TOK_EQUALS, "'='");
        if (p->failed) { free(name); return; }
        NcDblTerm *expr = parse_dbl_expr(p);
        if (p->failed || !expr) { free(name); return; }
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) { free(name); return; }
        if (p->mod->dbl_var_count >= 128u) { fail(p, "zu viele Double-Variablen (v0.26-Limit 128)"); free(name); return; }
        uint32_t didx = p->mod->dbl_var_count;
        p->mod->dbl_var_names[didx] = name;
        p->mod->dbl_var_initial[didx] = 0.0;
        p->mod->dbl_var_count++;
        NcStmt *init_st = (NcStmt *)calloc(1, sizeof(NcStmt));
        init_st->kind = STMT_ASSIGN_DBL;
        init_st->assign_dbl_var_index = didx;
        init_st->assign_dbl_expr = expr;
        *out_init_stmt = init_st;
    } else if (is_ident(p, "Buffer")) {
        /* "Dim buf As Buffer(N)" - N zero-initialisierte Byte in der
           Puffer-Unterregion (siehe NOVALANG_SPEC_v0.5.md), fuer
           Syscall-Argument-Structs. KEIN "=" (anders als String/
           Integer) - ein Puffer hat keinen sinnvollen Literalwert. */
        advance(p);
        expect_kind(p, TOK_LPAREN, "'('");
        if (p->failed) { free(name); return; }
        if (p->cur.kind != TOK_INT || p->cur.int_val <= 0) { fail(p, "positive Ganzzahl-Puffergroesse erwartet"); free(name); return; }
        uint32_t size = (uint32_t)p->cur.int_val;
        advance(p);
        expect_kind(p, TOK_RPAREN, "')'");
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) { free(name); return; }
        if (p->mod->buf_count >= 16u) { fail(p, "zu viele Puffer (v0.5-Limit 16)"); free(name); return; }
        uint32_t used = 0;
        for (uint32_t i = 0; i < p->mod->buf_count; ++i) used += p->mod->buf_size[i];
        if (used + size > NC_BUFFER_REGION_SIZE) { fail(p, "Puffer-Region voll (v0.5-Limit 4 KiB gesamt)"); free(name); return; }
        p->mod->buf_names[p->mod->buf_count] = name;
        p->mod->buf_byte_offset[p->mod->buf_count] = used;
        p->mod->buf_size[p->mod->buf_count] = size;
        p->mod->buf_count++;
    } else {
        fail(p, "'String', 'Integer' oder 'Buffer' erwartet");
        free(name);
    }
}

/* Parst eine Statement-Folge bis TOK_KW_END (immer), zusaetzlich bis
   TOK_KW_ELSE wenn allow_else_stop gesetzt ist (Then-Zweig eines If),
   und zusaetzlich bis TOK_KW_CATCH wenn allow_catch_stop gesetzt ist
   (Try-Koerper, v0.21, siehe NOVALANG_SPEC_v0.21.md). Wird fuer
   Function-Body, If-Then/Else- UND Try/Catch-Koerper gleichermassen
   verwendet - rekursiv fuer Verschachtelung. */
static NcStmt *parse_stmt_list(NcParser *p, int allow_else_stop, int allow_catch_stop) {
    NcStmt *head = NULL, *tail = NULL;
    while (!p->failed && p->cur.kind != TOK_KW_END &&
           !(allow_else_stop && p->cur.kind == TOK_KW_ELSE) &&
           !(allow_catch_stop && p->cur.kind == TOK_KW_CATCH)) {
        if (p->cur.kind == TOK_KW_DIM) {
            NcStmt *init_st = NULL;
            parse_dim(p, &init_st);
            if (p->failed) return head;
            if (init_st) {
                if (tail) tail->next = init_st; else head = init_st;
                tail = init_st;
            }
            skip_newlines(p);
            continue;
        }
        if (p->cur.kind == TOK_IDENT && lookup_dbl_var(p, p->cur.text, p->cur.len) >= 0) {
            NcStmt *st = parse_assign_dbl(p);
            if (p->failed) return head;
            if (tail) tail->next = st; else head = st;
            tail = st;
            skip_newlines(p);
            continue;
        }
        if (p->cur.kind == TOK_KW_CONST) {
            parse_const_decl(p);
            if (p->failed) return head;
            skip_newlines(p);
            continue;
        }
        if (is_ident(p, "PokeString")) {
            parse_poke_string(p);
            if (p->failed) return head;
            skip_newlines(p);
            continue;
        }
        NcStmt *st;
        if (is_ident(p, "Console")) {
            st = parse_writeline(p);
        } else if (p->cur.kind == TOK_KW_RETURN) {
            st = parse_return(p);
        } else if (p->cur.kind == TOK_KW_THROW) {
            st = parse_throw(p);
        } else if (p->cur.kind == TOK_KW_TRY) {
            st = parse_try(p);
        } else if (p->cur.kind == TOK_KW_IF) {
            st = parse_if(p);
        } else if (p->cur.kind == TOK_KW_WHILE) {
            st = parse_while(p);
        } else if (is_ident(p, "PokeInt")) {
            st = parse_poke(p, 4);
        } else if (is_ident(p, "PokeByte")) {
            st = parse_poke(p, 1);
        } else if (is_ident(p, "PokeDouble")) {
            st = parse_poke_double(p);
        } else if (is_ident(p, "PokeIntAt")) {
            st = parse_poke_at(p, 0);
        } else if (is_ident(p, "PokeDoubleAt")) {
            st = parse_poke_at(p, 1);
        } else if (p->cur.kind == TOK_IDENT && lookup_var(p, p->cur.text, p->cur.len) >= 0) {
            st = parse_assign(p);
        } else {
            fail(p, "Anweisung erwartet (Dim/Const/Console.WriteLine/Return/Throw/Try/If/While/Zuweisung/PokeInt/PokeByte/PokeDouble/PokeIntAt/PokeDoubleAt/PokeString)");
            return head;
        }
        if (p->failed) return head;
        if (tail) tail->next = st; else head = st;
        tail = st;
        skip_newlines(p);
    }
    return head;
}

/* FunctionDecl (v0.9, erweitert v0.23 siehe NOVALANG_SPEC_v0.23.md):
   "Function" Ident "(" (Ident "As" ("Integer"|"Double") ("," ...)*)? ")"
   "As" ("Int32"|"Double") NEWLINE Statement* "End" "Function" NEWLINE.
   Main MUSS "Int32" bleiben.
   is_first_in_module == 1 erzwingt, dass dies "Main" ist (Main MUSS die
   erste Function im Module sein - haelt entry_offset=0 trivial, siehe
   codegen_x86.c). Jeder Parameter wird wie eine "Dim ... As Integer"-
   Variable registriert, nur mit gemangeltem Namen ("<FuncName>.<Param>",
   siehe lookup_var()) - dadurch braucht die restliche Parser-/Codegen-
   Maschinerie (Zuweisung, Bedingung, SysCall-/Call-Argument) KEINE
   Sonderbehandlung fuer Parameter. */
static NcFunction *parse_function(NcParser *p, int is_first_in_module) {
    advance(p); /* "Function" */
    if (p->cur.kind != TOK_IDENT) { fail(p, "Funktionsname erwartet"); return NULL; }
    int is_main = (p->cur.len == 4 && strncmp(p->cur.text, "Main", 4) == 0);
    if (is_first_in_module && !is_main) { fail(p, "die erste Function im Module muss 'Main' heissen"); return NULL; }
    if (!is_first_in_module && is_main) { fail(p, "'Main' darf nur einmal, als erste Function, deklariert werden"); return NULL; }
    if (!is_first_in_module && find_function(p, p->cur.text, p->cur.len) >= 0) { fail(p, "Function bereits definiert"); return NULL; }
    char *name = dup_ident(p);
    advance(p);
    expect_kind(p, TOK_LPAREN, "'('");
    if (p->failed) { free(name); return NULL; }

    NcFunction *fn = (NcFunction *)calloc(1, sizeof(NcFunction));
    fn->name = name;
    fn->is_main = is_main;
    p->current_func_name = name;

    if (p->cur.kind != TOK_RPAREN) {
        for (;;) {
            if (p->cur.kind != TOK_IDENT) { fail(p, "Parametername erwartet"); p->current_func_name = NULL; return fn; }
            char pname[160];
            int n = snprintf(pname, sizeof(pname), "%s.%.*s", name, (int)p->cur.len, p->cur.text);
            advance(p);
            expect_kind(p, TOK_KW_AS, "'As'");
            if (p->failed) { p->current_func_name = NULL; return fn; }
            /* v0.23 (siehe NOVALANG_SPEC_v0.23.md): Parametertyp ist
               "Integer" (unveraendert, int_var_*) ODER NEU "Double"
               (dbl_var_*) - fn->param_is_double[i] merkt sich, welche
               Tabelle param_var_index[i] indiziert. */
            int is_double_param;
            if (is_ident(p, "Double")) { is_double_param = 1; advance(p); }
            else if (is_ident(p, "Integer")) { is_double_param = 0; advance(p); }
            else { fail(p, "'Integer' oder 'Double' erwartet (Parametertyp)"); p->current_func_name = NULL; return fn; }
            if (n <= 0 || (size_t)n >= sizeof(pname)) { fail(p, "Parametername zu lang"); p->current_func_name = NULL; return fn; }
            if (fn->param_count >= 8u) { fail(p, "zu viele Parameter (v0.9-Limit 8)"); p->current_func_name = NULL; return fn; }
            uint32_t var_idx;
            if (is_double_param) {
                if (p->mod->dbl_var_count >= 128u) { fail(p, "zu viele Double-Variablen (v0.26-Limit 128)"); p->current_func_name = NULL; return fn; }
                char *pname_dup = (char *)malloc((size_t)n + 1);
                memcpy(pname_dup, pname, (size_t)n + 1);
                var_idx = p->mod->dbl_var_count;
                p->mod->dbl_var_names[var_idx] = pname_dup;
                p->mod->dbl_var_initial[var_idx] = 0.0;
                p->mod->dbl_var_count++;
            } else {
                if (p->mod->int_var_count >= 64u) { fail(p, "zu viele Integer-Variablen (v0.3-Limit 64)"); p->current_func_name = NULL; return fn; }
                char *pname_dup = (char *)malloc((size_t)n + 1);
                memcpy(pname_dup, pname, (size_t)n + 1);
                var_idx = p->mod->int_var_count;
                p->mod->int_var_names[var_idx] = pname_dup;
                p->mod->int_var_initial[var_idx] = 0;
                p->mod->int_var_count++;
            }
            fn->param_var_index[fn->param_count] = var_idx;
            fn->param_is_double[fn->param_count] = is_double_param;
            fn->param_count++;
            if (p->cur.kind == TOK_COMMA) { advance(p); continue; }
            break;
        }
    }
    expect_kind(p, TOK_RPAREN, "')'");
    expect_kind(p, TOK_KW_AS, "'As'");
    if (p->failed) { p->current_func_name = NULL; return fn; }
    /* v0.23: Rueckgabetyp ist "Int32" (unveraendert) ODER NEU "Double".
       Main MUSS "Int32" bleiben (ihr "Return" kennt sowieso nur ein
       Literal, siehe parse_return() - "As Double" fuer Main waere
       bedeutungslos und wird deshalb abgelehnt statt stillschweigend
       ignoriert). */
    int fn_returns_double;
    if (is_ident(p, "Double")) {
        if (is_main) { fail(p, "'Main' muss 'Int32' zurueckgeben (kein 'Double')"); p->current_func_name = NULL; return fn; }
        fn_returns_double = 1;
        advance(p);
    } else if (is_ident(p, "Int32")) {
        fn_returns_double = 0;
        advance(p);
    } else {
        fail(p, "'Int32' oder 'Double' erwartet (Rueckgabetyp)");
        p->current_func_name = NULL;
        return fn;
    }
    fn->returns_double = fn_returns_double;
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) { p->current_func_name = NULL; return fn; }
    skip_newlines(p);

    p->in_main = is_main;
    p->current_func_returns_double = fn_returns_double;
    fn->body = parse_stmt_list(p, 0, 0);
    p->current_func_name = NULL;
    p->current_func_returns_double = 0;
    if (p->failed) return fn;

    expect_kind(p, TOK_KW_END, "'End'");
    expect_kind(p, TOK_KW_FUNCTION, "'Function'");
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    skip_newlines(p);
    return fn;
}

/* NamespaceName (v0.17, siehe NOVALANG_SPEC_v0.17.md): Ident ("." Ident)*
   - z.B. "Nova" oder "Nova.Types". Rein als zusammengesetzter String
   gesammelt (mod->namespace_name), keine echte Mehrteil-Aufloesung in
   dieser Version. */
static char *parse_namespace_name(NcParser *p) {
    char buf[256];
    uint32_t blen = 0;
    for (;;) {
        if (p->cur.kind != TOK_IDENT) { fail(p, "Namespace-Name erwartet"); return NULL; }
        if (blen + p->cur.len + 2 > sizeof(buf)) { fail(p, "Namespace-Name zu lang"); return NULL; }
        memcpy(buf + blen, p->cur.text, p->cur.len);
        blen += p->cur.len;
        advance(p);
        if (p->failed) return NULL;
        if (p->cur.kind != TOK_DOT) break;
        buf[blen++] = '.';
        advance(p);
        if (p->failed) return NULL;
    }
    char *name = (char *)malloc((size_t)blen + 1u);
    memcpy(name, buf, blen);
    name[blen] = '\0';
    return name;
}

/* Const-Bibliothek-Scan (v0.18, siehe NOVALANG_SPEC_v0.18.md): verarbeitet
   EINE "--ref"-Referenzdatei komplett auf dem bereits vorhandenen Parser
   p (p->mod MUSS schon ein gueltiges, allokiertes NcModule sein) - tauscht
   dafuer VORUEBERGEHEND p->lx/p->cur auf einen eigenen Sub-Lexer ueber
   `src` aus und stellt beides am Ende wieder her, damit der Aufrufer
   (nc_parse_module()) danach exakt dort weiterparsen kann, wo er war.
   Erkennt NUR die schmale Grammatik "Namespace X.Y ((Public|Private)?
   Structure Name ((Public|Private)? Const Ident As Integer =
   ConstIntExpr NEWLINE)* End Structure NEWLINE)* End Namespace" -
   JEDER andere Inhalt (z.B. ein Module, eine Function) ist ein ECHTER
   Fehler, KEIN stillschweigend ignoriertes "unbekanntes Konstrukt". Jede
   gefundene Const wird unter ihrem VOLL QUALIFIZIERTEN Namen
   ("Namespace.Structure.Const") in p->mod->int_var_* eingetragen -
   codegen-seitig IDENTISCH zu einer gewoehnlichen Const (siehe ast.h). */
static void scan_const_library(NcParser *p, const char *src, uint32_t len) {
    NcLexer sub_lx;
    nc_lexer_init(&sub_lx, src, len);
    NcLexer *saved_lx = p->lx;
    NcToken saved_cur = p->cur;
    p->lx = &sub_lx;
    advance(p);
    skip_newlines(p);

    char *ns_name = NULL;
    if (p->cur.kind != TOK_KW_NAMESPACE) { fail(p, "'Namespace' erwartet (Referenz-/Bibliotheksdatei)"); goto restore; }
    advance(p);
    if (p->failed) goto restore;
    ns_name = parse_namespace_name(p);
    if (p->failed) goto restore;
    expect_kind(p, TOK_NEWLINE, "Zeilenende");
    if (p->failed) goto restore;
    skip_newlines(p);

    for (;;) {
        skip_optional_visibility(p);
        if (p->failed) goto restore;
        if (p->cur.kind != TOK_KW_STRUCTURE) break;
        advance(p); /* "Structure" */
        if (p->cur.kind != TOK_IDENT) { fail(p, "Structure-Name erwartet"); goto restore; }
        char struct_name[128];
        if (p->cur.len >= sizeof(struct_name)) { fail(p, "Structure-Name zu lang"); goto restore; }
        uint32_t sn_len = p->cur.len;
        memcpy(struct_name, p->cur.text, sn_len);
        struct_name[sn_len] = '\0';
        advance(p);
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) goto restore;
        skip_newlines(p);

        for (;;) {
            skip_optional_visibility(p);
            if (p->failed) goto restore;
            if (p->cur.kind != TOK_KW_CONST) break;
            advance(p); /* "Const" */
            if (p->cur.kind != TOK_IDENT) { fail(p, "Konstantenname erwartet"); goto restore; }
            char qualified[256];
            int n = snprintf(qualified, sizeof(qualified), "%s.%s.%.*s",
                              ns_name, struct_name, (int)p->cur.len, p->cur.text);
            if (n <= 0 || (size_t)n >= (int)sizeof(qualified)) { fail(p, "Konstantenname zu lang"); goto restore; }
            advance(p);
            expect_kind(p, TOK_KW_AS, "'As'");
            if (p->failed) goto restore;
            if (!is_ident(p, "Integer")) { fail(p, "'Integer' erwartet (einzig unterstuetzter Const-Typ in dieser Version)"); goto restore; }
            advance(p);
            expect_kind(p, TOK_EQUALS, "'='");
            if (p->failed) goto restore;
            int64_t val;
            if (parse_const_int_literal_expr(p, &val) != 0) goto restore;
            expect_kind(p, TOK_NEWLINE, "Zeilenende");
            if (p->failed) goto restore;
            if (find_int_var(p, qualified, (uint32_t)n) >= 0) { fail(p, "Konstante bereits definiert"); goto restore; }
            if (p->mod->int_var_count >= 64u) { fail(p, "zu viele Integer-Variablen (v0.3-Limit 64)"); goto restore; }
            uint32_t idx = p->mod->int_var_count;
            char *name_dup = (char *)malloc((size_t)n + 1u);
            memcpy(name_dup, qualified, (size_t)n + 1u);
            p->mod->int_var_names[idx] = name_dup;
            p->mod->int_var_initial[idx] = val;
            p->mod->int_var_is_const[idx] = 1;
            p->mod->int_var_count++;
            skip_newlines(p);
        }

        expect_kind(p, TOK_KW_END, "'End'");
        expect_kind(p, TOK_KW_STRUCTURE, "'Structure'");
        expect_kind(p, TOK_NEWLINE, "Zeilenende");
        if (p->failed) goto restore;
        skip_newlines(p);
    }

    expect_kind(p, TOK_KW_END, "'End'");
    expect_kind(p, TOK_KW_NAMESPACE, "'Namespace'");
    if (!p->failed && p->cur.kind != TOK_EOF) expect_kind(p, TOK_NEWLINE, "Zeilenende");
    skip_newlines(p);
    if (!p->failed && p->cur.kind != TOK_EOF) fail(p, "unerwarteter Inhalt nach 'End Namespace' (Referenzdatei erlaubt NUR Namespace/Structure/Const)");

restore:
    free(ns_name);
    p->lx = saved_lx;
    p->cur = saved_cur;
}

NcModule *nc_parse_module(NcLexer *lx, char *out_error, uint32_t out_error_cap,
                           const NcRefSource *refs, uint32_t ref_count) {
    NcParser p;
    memset(&p, 0, sizeof(p));

    /* v0.18: mod wird JETZT SCHON allokiert (statt erst nach dem
       Hauptdatei-Modulnamen, wie in v0.1-v0.17) - die Referenzdateien
       (siehe scan_const_library()) muessen ihre Const-Eintraege VOR dem
       eigentlichen Parsen der Hauptdatei eintragen, damit ein
       punktgetrennter Verweis wie "Nova.Types.Int32.MinValue" INNERHALB
       der Hauptdatei bereits aufloesbar ist. mod->name bleibt bis zur
       Hauptdatei-Modulnamen-Zeile NULL. */
    NcModule *mod = (NcModule *)calloc(1, sizeof(NcModule));
    p.mod = mod;

    for (uint32_t i = 0; i < ref_count; ++i) {
        scan_const_library(&p, refs[i].src, refs[i].len);
        if (p.failed) {
            char tmp[512];
            snprintf(tmp, sizeof(tmp), "%s: %s", refs[i].filename, p.error);
            snprintf(out_error, out_error_cap, "%s", tmp);
            return NULL;
        }
    }

    p.lx = lx;
    advance(&p);
    skip_newlines(&p);

    /* v0.17 (siehe NOVALANG_SPEC_v0.17.md): optionale "Namespace X.Y"-
       Umschliessung GENAU EINES Module - wird am Ende durch ein
       passendes "End Namespace" geschlossen (siehe unten). */
    char *namespace_name = NULL;
    int has_namespace = 0;
    if (p.cur.kind == TOK_KW_NAMESPACE) {
        advance(&p);
        if (p.failed) goto error;
        namespace_name = parse_namespace_name(&p);
        if (p.failed) goto error;
        has_namespace = 1;
        expect_kind(&p, TOK_NEWLINE, "Zeilenende");
        if (p.failed) { free(namespace_name); goto error; }
        skip_newlines(&p);
    }

    skip_optional_visibility(&p);
    expect_kind(&p, TOK_KW_MODULE, "'Module'");
    if (p.failed) { free(namespace_name); goto error; }
    if (p.cur.kind != TOK_IDENT) { fail(&p, "Modulname erwartet"); goto error; }
    char *mod_name = dup_ident(&p);
    advance(&p);
    expect_kind(&p, TOK_NEWLINE, "Zeilenende");
    if (p.failed) { free(mod_name); goto error; }
    skip_newlines(&p);

    mod->name = mod_name;

    /* v0.9-Vorab-Scan (siehe NcParser::all_func_names-Kommentar oben):
       sammelt die Namen ALLER "Function <Ident>(..." im Quelltext, BEVOR
       irgendein Funktionskoerper geparst wird - auf einem EIGENEN,
       unabhaengigen Lexer ueber denselben Quelltext (lx->src/lx->len),
       der eigentliche Parser-Lexer `lx` bleibt davon unberuehrt. Ohne
       das koennte Main() keine spaeter im Modul deklarierte Helfer-
       Function per Vorwaertsreferenz aufrufen. */
    {
        NcLexer prelex;
        nc_lexer_init(&prelex, lx->src, lx->len);
        for (;;) {
            NcToken t = nc_lexer_next(&prelex);
            if (prelex.has_error || t.kind == TOK_EOF) break;
            if (t.kind != TOK_KW_FUNCTION) continue;
            NcToken name_tok = nc_lexer_next(&prelex);
            if (prelex.has_error) break;
            if (name_tok.kind == TOK_IDENT && p.all_func_count < 16u) {
                char *nm = (char *)malloc((size_t)name_tok.len + 1u);
                memcpy(nm, name_tok.text, name_tok.len);
                nm[name_tok.len] = '\0';
                p.all_func_names[p.all_func_count++] = nm;
            }
        }
    }

    /* v0.17: Module-Koerper darf jetzt auch "Const"-Deklarationen VOR/
       ZWISCHEN den Functions enthalten (z.B. "Public Const PI As
       Integer = ..." direkt im Module, nicht nur innerhalb eines
       Funktionskoerpers) - siehe parse_const_decl(). */
    for (;;) {
        skip_optional_visibility(&p);
        if (p.failed) goto error;
        if (p.cur.kind == TOK_KW_CONST) {
            parse_const_decl(&p);
            if (p.failed) goto error;
            skip_newlines(&p);
            continue;
        }
        if (p.cur.kind == TOK_KW_FUNCTION) {
            int is_first = (mod->function_count == 0);
            NcFunction *fn = parse_function(&p, is_first);
            if (p.failed) goto error;
            if (mod->function_count >= 16u) { fail(&p, "zu viele Functions (v0.9-Limit 16)"); goto error; }
            mod->functions[mod->function_count] = fn;
            mod->function_count++;
            skip_newlines(&p);
            continue;
        }
        break;
    }

    expect_kind(&p, TOK_KW_END, "'End'");
    expect_kind(&p, TOK_KW_MODULE, "'Module'");
    if (!p.failed && p.cur.kind != TOK_EOF) {
        expect_kind(&p, TOK_NEWLINE, "Zeilenende");
    }
    skip_newlines(&p);
    if (p.failed) goto error;

    /* v0.17: bei "Namespace"-Umschliessung MUSS hier passend "End
       Namespace" folgen, statt direkt EOF/Folgeinhalt zu erwarten. */
    if (has_namespace) {
        expect_kind(&p, TOK_KW_END, "'End'");
        expect_kind(&p, TOK_KW_NAMESPACE, "'Namespace'");
        if (!p.failed && p.cur.kind != TOK_EOF) {
            expect_kind(&p, TOK_NEWLINE, "Zeilenende");
        }
        skip_newlines(&p);
        if (p.failed) goto error;
    }

    if (p.cur.kind != TOK_EOF) { fail(&p, "unerwarteter Inhalt nach 'End Module'/'End Namespace' (nur ein Module pro Datei)"); }
    if (p.failed) goto error;
    if (mod->function_count == 0) { fail(&p, "'Function Main' fehlt"); goto error; }

    mod->namespace_name = namespace_name;
    return mod;

error:
    snprintf(out_error, out_error_cap, "%s", p.error);
    return NULL;
}
