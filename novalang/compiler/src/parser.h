#ifndef NOVAC_PARSER_H
#define NOVAC_PARSER_H

#include "ast.h"
#include "lexer.h"

/* v0.18 (siehe NOVALANG_SPEC_v0.18.md): EINE "--ref"-Referenzdatei -
   NUR fuer Compile-Zeit-Const-Bibliotheken (Namespace+Structure+Const,
   siehe nc_parse_module()), KEINE allgemeine Mehrdatei-Kompilation
   (keine Functions/Dim/Laufzeitzustand aus einer Referenzdatei).
   filename ist NUR fuer Fehlermeldungen (wird dem Aufrufer-Fehlertext
   vorangestellt), src/len der bereits eingelesene Quelltext. */
typedef struct NcRefSource {
    const char *filename;
    const char *src;
    uint32_t    len;
} NcRefSource;

/* Parst eine komplette Datei (lx muss am Anfang stehen). refs/ref_count
   (v0.18, kann leer/0 sein) werden VOR der eigentlichen Datei gescannt -
   ihre Const-Deklarationen landen unter ihrem vollqualifizierten Namen
   ("Namespace.Structure.Const") im selben int_var_*-Namensraum wie
   gewoehnliche Const/Dim-Variablen, sodass das Hauptmodul sie per
   normalem punktgetrenntem Bezeichner referenzieren kann (siehe
   parse_var_ref() in parser.c). Gibt bei Erfolg ein malloc'tes
   NcModule* zurueck, bei einem Syntaxfehler NULL (Fehlertext in
   out_error, vom Aufrufer NICHT freizugeben - statischer Puffer). */
NcModule *nc_parse_module(NcLexer *lx, char *out_error, uint32_t out_error_cap,
                           const NcRefSource *refs, uint32_t ref_count);

#endif
