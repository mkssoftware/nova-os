/* novac - NovaLang Compiler CLI (v0.1-v0.5, siehe
 * specifications/NOVALANG_SPEC_v0.*.md fuer den jeweiligen Scope).
 *
 * Verwendung:
 *   novac.exe <quelle.nova> -o <ausgabe_praefix>
 *
 * Erzeugt bis zu VIER rohe Maschinencode-/Daten-Dateien (siehe
 * codegen_x86.h fuer die Section-Begruendung):
 *   <ausgabe_praefix>.code.bin    - x86-32-Code, Ziel-Vaddr 0x00500000 (immer)
 *   <ausgabe_praefix>.rodata.bin  - String-Literale, Ziel-Vaddr 0x00400000 (immer)
 *   <ausgabe_praefix>.data.bin    - Integer-Variablen, Ziel-Vaddr 0x00480000 (nur falls welche deklariert)
 *   <ausgabe_praefix>.buffer.bin  - Syscall-Argument-Puffer, Ziel-Vaddr 0x00403000 (nur falls welche deklariert)
 *
 * WEITERVERARBEITUNG per bereits vorhandenem `tools/nef/nef_main.c`
 * (siehe die am Ende ausgegebene vollstaendige `nef link`-Befehlszeile).
 */
#include "lexer.h"
#include "parser.h"
#include "codegen_x86.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_file(const char *path, uint32_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    rewind(f);
    char *buf = (char *)malloc((size_t)sz + 1);
    size_t rd = fread(buf, 1, (size_t)sz, f);
    buf[rd] = '\0';
    fclose(f);
    *out_len = (uint32_t)rd;
    return buf;
}

static int write_file(const char *path, const uint8_t *data, uint32_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fwrite(data, 1, len, f);
    fclose(f);
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 4 || strcmp(argv[2], "-o") != 0) {
        fprintf(stderr, "novac (NovaLang Compiler, siehe specifications/NOVALANG_SPEC_v0.*.md)\n");
        fprintf(stderr, "Verwendung: %s <quelle.nova> -o <ausgabe_praefix> [--ref <referenz.nova>]...\n", argv[0]);
        fprintf(stderr, "  --ref: Referenz-/Bibliotheksdatei (NUR Namespace+Structure+Const, siehe\n"
                         "         NOVALANG_SPEC_v0.18.md) - wiederholbar, bis zu 16.\n");
        fprintf(stderr, "  --symbols <datei>: schreibt \"Name Adresse\" (hex, ABSOLUT - 0x00500000\n"
                         "         bzw. mit --library 0x00600000 + Offset) pro Function - gebraucht,\n"
                         "         um eine Bibliothek mit mehreren echten Functions als NEF-EXPORTS-\n"
                         "         Tabelle zu verpacken (siehe NovaLang Standard Library-Auftrag).\n");
        fprintf(stderr, "  --library: compiliert fuer eine Bibliothek statt ein Executable - DATA/\n"
                         "         RODATA/BUFFER bekommen andere Ziel-Adressen (siehe codegen_x86.h\n"
                         "         NC_LIB_*_VADDR), damit sie NICHT mit den Standardadressen des\n"
                         "         importierenden Executables kollidieren (NEF_LOAD_ERR_LIBRARY_\n"
                         "         OVERLAP).\n");
        return 2;
    }
    const char *input_path = argv[1];
    const char *output_path = argv[3];

    /* v0.18 (siehe NOVALANG_SPEC_v0.18.md): "--ref <datei>" ist nach dem
       Pflicht-"-o <praefix>"-Paar beliebig oft wiederholbar - jede
       Referenzdatei wird VOR der Hauptdatei eingelesen und per
       scan_const_library() (parser.c) nach Namespace/Structure/Const-
       Deklarationen durchsucht (siehe parser.h NcRefSource). */
    #define NC_MAX_REFS 16u
    const char *ref_paths[NC_MAX_REFS];
    uint32_t ref_count = 0;
    const char *symbols_path = NULL;
    int is_library = 0;
    for (int i = 4; i < argc; ++i) {
        if (strcmp(argv[i], "--ref") == 0 && i + 1 < argc) {
            if (ref_count >= NC_MAX_REFS) {
                fprintf(stderr, "novac: Fehler: zu viele --ref-Referenzdateien (Limit %u)\n", NC_MAX_REFS);
                return 2;
            }
            ref_paths[ref_count++] = argv[++i];
        } else if (strcmp(argv[i], "--symbols") == 0 && i + 1 < argc) {
            symbols_path = argv[++i];
        } else if (strcmp(argv[i], "--library") == 0) {
            is_library = 1;
        } else {
            fprintf(stderr, "novac: Fehler: unbekanntes Argument '%s'\n", argv[i]);
            return 2;
        }
    }

    uint32_t src_len = 0;
    char *src = read_file(input_path, &src_len);
    if (!src) {
        fprintf(stderr, "novac: Fehler: Datei nicht gefunden: %s\n", input_path);
        return 2;
    }

    NcRefSource refs[NC_MAX_REFS];
    char *ref_bufs[NC_MAX_REFS];
    for (uint32_t i = 0; i < ref_count; ++i) {
        uint32_t ref_len = 0;
        ref_bufs[i] = read_file(ref_paths[i], &ref_len);
        if (!ref_bufs[i]) {
            fprintf(stderr, "novac: Fehler: Referenzdatei nicht gefunden: %s\n", ref_paths[i]);
            free(src);
            for (uint32_t j = 0; j < i; ++j) free(ref_bufs[j]);
            return 2;
        }
        refs[i].filename = ref_paths[i];
        refs[i].src = ref_bufs[i];
        refs[i].len = ref_len;
    }

    NcLexer lx;
    nc_lexer_init(&lx, src, src_len);

    char error[256];
    NcModule *mod = nc_parse_module(&lx, error, sizeof(error), refs, ref_count);
    for (uint32_t i = 0; i < ref_count; ++i) free(ref_bufs[i]);
    if (!mod) {
        fprintf(stderr, "novac: Syntaxfehler: %s\n", error);
        free(src);
        return 1;
    }

    uint8_t *code_buf = NULL, *rodata_buf = NULL, *data_buf = NULL, *buffer_buf = NULL;
    uint32_t code_len = 0, rodata_len = 0, data_len = 0, buffer_len = 0;
    uint32_t func_offsets[16];
    if (nc_codegen_x86(mod, is_library, &code_buf, &code_len, &rodata_buf, &rodata_len,
                        &data_buf, &data_len, &buffer_buf, &buffer_len, func_offsets) != 0) {
        fprintf(stderr, "novac: Fehler: Codegenerierung fehlgeschlagen "
                         "(RODATA-/Puffer-Limit ueberschritten oder ein If-Koerper zu gross "
                         "fuer einen kurzen Sprung, siehe codegen_x86.h/.c).\n");
        free(src);
        return 1;
    }

    char code_path[4096], rodata_path[4096], data_path[4096], buffer_path[4096];
    snprintf(code_path, sizeof(code_path), "%s.code.bin", output_path);
    snprintf(rodata_path, sizeof(rodata_path), "%s.rodata.bin", output_path);
    snprintf(data_path, sizeof(data_path), "%s.data.bin", output_path);
    snprintf(buffer_path, sizeof(buffer_path), "%s.buffer.bin", output_path);

    if (write_file(code_path, code_buf, code_len) != 0 ||
        write_file(rodata_path, rodata_buf, rodata_len) != 0 ||
        (data_len > 0 && write_file(data_path, data_buf, data_len) != 0) ||
        (buffer_len > 0 && write_file(buffer_path, buffer_buf, buffer_len) != 0)) {
        fprintf(stderr, "novac: Fehler: kann eine Ausgabedatei nicht schreiben.\n");
        free(code_buf); free(rodata_buf); free(data_buf); free(buffer_buf); free(src);
        return 2;
    }

    uint32_t code_vaddr = is_library ? NC_LIB_CODE_VADDR : NC_CODE_VADDR;
    uint32_t rodata_vaddr = is_library ? NC_LIB_RODATA_VADDR : NC_RODATA_VADDR;
    uint32_t data_vaddr = is_library ? NC_LIB_DATA_VADDR : NC_DATA_VADDR;
    uint32_t buffer_vaddr = is_library ? NC_LIB_BUFFER_VADDR : NC_BUFFER_VADDR;

    printf("novac: %u Bytes Code -> %s (Ziel-Vaddr 0x%08X)\n", code_len, code_path, code_vaddr);
    printf("novac: %u Bytes Rodata -> %s (Ziel-Vaddr 0x%08X)\n", rodata_len, rodata_path, rodata_vaddr);
    if (data_len > 0) printf("novac: %u Bytes Data -> %s (Ziel-Vaddr 0x%08X)\n", data_len, data_path, data_vaddr);
    if (buffer_len > 0) printf("novac: %u Bytes Buffer -> %s (Ziel-Vaddr 0x%08X)\n", buffer_len, buffer_path, buffer_vaddr);

    /* CODE-Section-Flags: "rxs" statt "rx" fuer eine Bibliothek - setzt
       NEF_SEC_FLAG_SHARED (siehe nef.h/nef_loader.h, "NovaLang Standard
       Library"-Auftrag Phase 1) direkt im vorgeschlagenen Link-Befehl,
       damit echtes Seiten-Teilen nicht vergessen wird. Eigene CODE-
       vaddr fuer Bibliotheken (NC_LIB_CODE_VADDR) - siehe codegen_x86.h
       Kommentar: sonst wuerde die Bibliothek IMMER mit dem CODE jedes
       Executables kollidieren (beide bei 0x00500000), auch wenn der
       Code selbst keine absolute Selbstreferenz enthaelt. entry_point_
       ref einer Bibliothek ist irrelevant (wird nie selbst gestartet),
       bleibt hier aber konsistent mit ihrer eigenen CODE-vaddr. */
    char cmd[8192];
    int n = snprintf(cmd, sizeof(cmd),
        "nef link <ausgabe.nef> --entry 0x%08X%s "
        "--section CODE:%s:0x%08X:4096:%s --section RODATA:r:0x%08X:4096:%s",
        code_vaddr, is_library ? " --flags lib" : "",
        is_library ? "rxs" : "rx",
        code_vaddr, code_path, rodata_vaddr, rodata_path);
    if (data_len > 0) {
        n += snprintf(cmd + n, sizeof(cmd) - (size_t)n,
            " --section DATA:rw:0x%08X:4096:%s", data_vaddr, data_path);
    }
    if (buffer_len > 0) {
        n += snprintf(cmd + n, sizeof(cmd) - (size_t)n,
            " --section BUFFER:rw:0x%08X:4096:%s", buffer_vaddr, buffer_path);
    }
    printf("novac: naechster Schritt: %s\n", cmd);

    if (symbols_path != NULL) {
        FILE *sf = fopen(symbols_path, "w");
        if (!sf) {
            fprintf(stderr, "novac: Fehler: kann Symboldatei nicht schreiben: %s\n", symbols_path);
            free(code_buf); free(rodata_buf); free(data_buf); free(buffer_buf); free(src);
            return 2;
        }
        for (uint32_t i = 0; i < mod->function_count; ++i) {
            fprintf(sf, "%s 0x%08X\n", mod->functions[i]->name, code_vaddr + func_offsets[i]);
        }
        fclose(sf);
        printf("novac: %u Symbole -> %s\n", mod->function_count, symbols_path);
    }

    free(code_buf); free(rodata_buf); free(data_buf); free(buffer_buf); free(src);
    return 0;
}
