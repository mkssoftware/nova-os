#ifndef NOVAC_LEXER_H
#define NOVAC_LEXER_H

#include <stdint.h>

/* NovaLang v0.1 Lexer - siehe specifications/NOVALANG_SPEC_v0.1.md Abschnitt 2
   fuer die vollstaendige, bewusst kleine Grammatik dieser Version. */

typedef enum NcTokenKind {
    TOK_EOF,
    TOK_NEWLINE,
    TOK_IDENT,
    TOK_STRING,
    TOK_INT,
    /* v0.20 (siehe NOVALANG_SPEC_v0.20.md): Gleitkommaliteral ("3.14159")
       - NUR fuer "Const ... As Double", siehe parser.c parse_const_decl().
       Ein Punkt, der NICHT von einer Ziffer gefolgt wird (z.B. bei einem
       qualifizierten Bezeichnerpfad "Nova.Types"), bleibt weiterhin
       TOK_DOT - keine Interferenz. */
    TOK_FLOAT,
    TOK_DOT,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_COMMA,
    TOK_AMP,    /* '&' - String-Verkettung, siehe NOVALANG_SPEC_v0.2.md */
    TOK_EQUALS, /* '=' - Zuweisung UND Vergleich "=" (v0.2/v0.3) */
    TOK_PLUS,   /* '+' - siehe NOVALANG_SPEC_v0.3.md */
    TOK_MINUS,  /* '-' */
    TOK_STAR,   /* '*' (v0.22 fuer DblExpr, v0.25 auch fuer IntExpr - siehe NOVALANG_SPEC_v0.22.md/v0.25.md) */
    TOK_SLASH,  /* '/' (v0.22 fuer DblExpr, v0.25 auch fuer IntExpr) */
    TOK_PERCENT, /* '%' (v0.25, siehe NOVALANG_SPEC_v0.25.md) - NUR fuer IntExpr (Mod), Double kennt keinen Modulo */
    TOK_LT,     /* '<' */
    TOK_GT,     /* '>' */
    TOK_NE,     /* '<>' */
    TOK_LE,     /* '<=' */
    TOK_GE,     /* '>=' */

    /* Schluesselwoerter (als eigene Kinds, damit der Parser nicht staendig
       strcmp() gegen Ident-Text machen muss). */
    TOK_KW_MODULE,
    TOK_KW_END,
    TOK_KW_FUNCTION,
    TOK_KW_AS,
    TOK_KW_RETURN,
    TOK_KW_DIM,
    TOK_KW_IF,
    TOK_KW_THEN,
    TOK_KW_ELSE,
    TOK_KW_WHILE,

    /* v0.17 (siehe NOVALANG_SPEC_v0.17.md): Namespace-Umschliessung,
       Public/Private-Sichtbarkeitsmodifikatoren (geparst, aber noch
       NICHT erzwungen - es gibt noch kein Zugriffskontrollsystem ueber
       Modul-/Namespace-Grenzen hinweg) und Const-Deklarationen (ECHT
       gegen erneute Zuweisung geschuetzt, siehe ast.h). */
    TOK_KW_NAMESPACE,
    TOK_KW_PUBLIC,
    TOK_KW_PRIVATE,
    TOK_KW_CONST,

    /* v0.18 (siehe NOVALANG_SPEC_v0.18.md): "Structure" - NUR in
       Referenzdateien (--ref, siehe parser.h NcRefSource) als reiner
       Const-Behaelter erkannt, NICHT im eigentlichen Hauptmodul. */
    TOK_KW_STRUCTURE,

    /* v0.19 (siehe NOVALANG_SPEC_v0.19.md): "Throw New <Typname>(Msg)" -
       NovaOS hat keinen allgemeinen Stack-Unwinding-/Exception-
       Mechanismus (siehe NOVALANG_SPEC_v0.1.md Abschnitt 3), daher gibt
       es auch KEIN echtes "Catch" - Throw gibt die Nachricht aus und
       haelt den Prozess danach dauerhaft an. */
    TOK_KW_THROW,
    TOK_KW_NEW,

    /* v0.21 (siehe NOVALANG_SPEC_v0.21.md): "Try ... Catch ... End Try" -
       einfache, NICHT verschachtelbare Variante, faengt jeden "Throw"
       innerhalb des Try-Koerpers ab (siehe codegen_x86.c NcCodegenCtx::
       catch_active). */
    TOK_KW_TRY,
    TOK_KW_CATCH
} NcTokenKind;

typedef struct NcToken {
    NcTokenKind kind;
    const char *text;   /* Zeiger in den Quelltext (nicht NUL-terminiert fuer Ident/Keyword) */
    uint32_t    len;
    int64_t     int_val; /* nur TOK_INT */
    double      float_val; /* nur TOK_FLOAT (v0.20) */
    char       *str_val; /* nur TOK_STRING: entschachtelte, malloc'te Bytes (ohne Anfuehrungszeichen) */
    uint32_t    str_len;
    uint32_t    line;
} NcToken;

typedef struct NcLexer {
    const char *src;
    uint32_t    len;
    uint32_t    pos;
    uint32_t    line;
    char        error[256];
    int         has_error;
    /* v0.17 (siehe NOVALANG_SPEC_v0.17.md): Klammertiefe fuer mehrzeilige
       Parameterlisten/Aufrufe - solange paren_depth > 0, wird ein
       Zeilenumbruch wie gewoehnlicher Leerraum behandelt (KEIN
       TOK_NEWLINE emittiert), siehe nc_lexer_next(). */
    uint32_t    paren_depth;
} NcLexer;

void    nc_lexer_init(NcLexer *lx, const char *src, uint32_t len);
/* Liefert das naechste Token. Bei Fehlern wird lx->has_error gesetzt und
   TOK_EOF zurueckgegeben - der Aufrufer MUSS has_error nach jedem Aufruf
   pruefen, bevor er das Token weiterverwendet. */
NcToken nc_lexer_next(NcLexer *lx);

#endif
