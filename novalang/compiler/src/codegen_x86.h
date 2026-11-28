#ifndef NOVAC_CODEGEN_X86_H
#define NOVAC_CODEGEN_X86_H

#include "ast.h"
#include <stdint.h>

/* Erzeugt rohe x86-32-Maschinencode-Bytes fuer mod, AUFGETEILT in BIS ZU
   VIER Sections (siehe specifications/NOVALANG_SPEC_v0.1.md Abschnitt 4
   fuer die urspruengliche CODE/RODATA-Begruendung, v0.3.md fuer DATA und
   v0.5.md fuer BUFFER):
   - CODE   (R|X) bei NC_CODE_VADDR   - Instruktionen, uebliche NEF-/
     ushell-Konvention.
   - RODATA (R)   bei NC_RODATA_VADDR - NUR String-Literale (bis zu
     NC_RODATA_MAX_SIZE Byte) - MUSS im validierten Syscall-Pointer-
     Fenster [USER_ADDRESS_MIN,_MAX) liegen (syscall.h), ist aber bewusst
     READ-ONLY.
   - BUFFER (R|W) bei NC_BUFFER_VADDR (NUR falls mod->buf_count > 0) -
     "Dim buf As Buffer(N)"-Puffer fuer Syscall-Argument-Structs. MUSS
     EBENFALLS im validierten Fenster liegen (daher die feste Adresse
     direkt hinter RODATA, NICHT aus Bequemlichkeit verschieben - siehe
     feedback_syscall_pointer_window.md), MUSS ABER SCHREIBBAR sein
     (anders als RODATA): sowohl `PokeInt(...)` als auch viele Syscalls
     selbst (z.B. VFS_OP_LOOKUPs result_handle, siehe syscall.h
     syscall_vfs_lookup_args_t) SCHREIBEN in diese Struct zurueck. Eine
     fruehere Version legte Puffer faelschlich in die READ-ONLY-RODATA-
     Section - das fuehrte bei jedem Schreibzugriff zu einem echten
     Seitenfehler (boot-verifiziert gefunden: "EXCEPTION ... HALT").
     EIGENE Section statt nur andere Flags auf RODATA, damit String-
     Literale weiterhin echt read-only bleiben.
   - DATA   (R|W) bei NC_DATA_VADDR   - echte Laufzeit-Integer-Variablen
     (v0.3). Braucht KEINE Pointer-Validierung (wird nie an einen
     Syscall uebergeben, nur vom eigenen Code per direkter
     Speicheradressierung gelesen/geschrieben) - Adresse daher frei
     waehlbar, solange sie nicht mit CODE/RODATA/BUFFER/Stack ueberlappt.
   out_*_buf werden malloc't (vom Aufrufer freizugeben); *out_buffer_len
   ist 0 (und *out_buffer_buf NULL), wenn mod->buf_count == 0 - der
   Aufrufer fuegt dann keine BUFFER-Section hinzu. Gibt 0 bei Erfolg
   zurueck, -1 bei einem Codegen-Fehler (z.B. ein If-Koerper zu gross
   fuer einen kurzen Sprung, RODATA-Limit ueberschritten, oder Puffer-
   Region voll - siehe codegen_x86.c). */
#define NC_CODE_VADDR   0x00500000u
#define NC_RODATA_VADDR 0x00400000u /* = USER_ADDRESS_MIN, syscall.h */
#define NC_RODATA_MAX_SIZE   0x3000u /* 12 KiB fuer String-Literale */
#define NC_BUFFER_VADDR      (NC_RODATA_VADDR + NC_RODATA_MAX_SIZE) /* 0x403000, noch im Fenster */
#define NC_BUFFER_REGION_SIZE 0x1000u /* 4 KiB fuer alle "Dim ... As Buffer(N)" zusammen */
#define NC_DATA_VADDR   0x00480000u /* frei gewaehlt, siehe Kommentar oben */

/* Bibliotheks-Adressen (2026-11-28, "NovaLang Standard Library"-Auftrag
   Phase 4) - DIESER Compiler hat KEIN Rebasing (jede Section wird
   IMMER exakt an ihrer festen Ziel-vaddr gemappt, siehe nef_loader.h).
   Eine Bibliothek wird aber in DENSELBEN Adressraum wie das
   importierende Executable gemappt (NEF_LOAD_ERR_LIBRARY_OVERLAP,
   boot-verifiziert gefunden: Math.nova und ein Testprogramm kollidierten,
   weil BEIDE denselben NC_DATA_VADDR benutzten) - eine mit "novac
   --library" compilierte Datei bekommt deshalb bewusst ANDERE DATA/
   RODATA/BUFFER-Adressen als ein normales Executable (CODE braucht
   KEINE eigene Bibliotheksadresse: Aufrufe zwischen Functions sind
   relative rel32-Spruenge, keine absolute CODE-Adresse wird jemals in
   den Code selbst eingebacken - nef_main.c waehlt die CODE-vaddr frei
   beim Linken). */
#define NC_LIB_RODATA_VADDR 0x00410000u
#define NC_LIB_BUFFER_VADDR (NC_LIB_RODATA_VADDR + NC_RODATA_MAX_SIZE) /* 0x413000 */
#define NC_LIB_DATA_VADDR   0x00490000u
/* CODE braucht TROTZDEM eine eigene Bibliotheks-vaddr: zwar bettet der
   Code selbst keine absolute Selbstreferenz ein (siehe oben), aber die
   Section wird beim Laden GENAU an ihrer vaddr in DENSELBEN Adressraum
   gemappt wie das Executable - 0x00500000 wie jedes Executable wuerde
   also trotzdem ueberlappen (boot-verifiziert gefunden: NEF_LOAD_ERR_
   LIBRARY_OVERLAP trat bei der ERSTEN echten Math.nova-Bibliothek real
   auf, bevor dieser Wert eingefuehrt wurde). Dieselbe Adresse, die
   bereits die handgebauten Testbibliotheken in nef_loader.c (siehe
   nef_loader_self_test_dynlink()) verwenden. NUR main.c's Link-Befehls-
   VORSCHLAG nutzt diesen Wert - novac selbst (codegen_x86.c) braucht
   ihn nicht, CODE-Bytes sind davon unabhaengig. */
#define NC_LIB_CODE_VADDR   0x00600000u

/* out_func_offsets (optional, NULL erlaubt): vom Aufrufer alloziertes
   Array mit mindestens 16 Eintraegen (gleiche Obergrenze wie
   NcCodegenCtx::func_offset in codegen_x86.c) - bei Erfolg mit dem
   CODE-Offset jeder Function gefuellt (Index == mod->functions[index],
   0 = Main, siehe NOVALANG_SPEC_v0.9.md). Ermoeglicht es einem
   Aufrufer (z.B. novac.exe mit "--symbols", siehe main.c), die
   ABSOLUTE Adresse einer bestimmten Function (NC_CODE_VADDR + Offset)
   zu bestimmen - gebraucht, um eine Bibliothek mit mehreren echten
   NovaLang-Functions als NEF-EXPORTS-Tabelle zu verpacken (siehe
   NovaLang-Standardbibliothek-Auftrag, "NovaLang Standard Library"). */
/* is_library (0/1): waehlt NC_LIB_*_VADDR statt der Executable-Default-
   Adressen fuer RODATA/BUFFER/DATA - siehe Kommentar oben. Betrifft
   NICHT CODE (keine eigene Bibliotheks-CODE-vaddr noetig). */
int nc_codegen_x86(const NcModule *mod, int is_library,
                    uint8_t **out_code_buf, uint32_t *out_code_len,
                    uint8_t **out_rodata_buf, uint32_t *out_rodata_len,
                    uint8_t **out_data_buf, uint32_t *out_data_len,
                    uint8_t **out_buffer_buf, uint32_t *out_buffer_len,
                    uint32_t *out_func_offsets);

#endif
