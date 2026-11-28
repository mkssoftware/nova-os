/* AUTOMATISCH GENERIERT von scripts/build-nova-stdlib.ps1 - NICHT BEARBEITEN.
   Quelle: toolchain/nova-stdlib/src, beliebig tief verschachtelte .nova-Dateien
   (Nova Standard Library-Auftrag, siehe project_nova_stdlib_mandate.md -
   GETRENNT vom frueheren
   stdlib_blobs.generated.*, das weiterhin fuer /System/Libraries/NovaLang
   zustaendig bleibt). Wird bei JEDEM Lauf komplett neu geschrieben. */
#ifndef NOVA_STDLIB2_BLOBS_GENERATED_H
#define NOVA_STDLIB2_BLOBS_GENERATED_H

#include <stdint.h>

typedef struct nova_stdlib_entry {
    const char    *install_rel_path; /* relativ zu /System/libary/standart/, z.B. "Math/Basic.nlm" */
    const uint8_t *data;
    uint32_t       len;
} nova_stdlib_entry_t;

extern const nova_stdlib_entry_t g_nova_stdlib_entries[];
extern const uint32_t g_nova_stdlib_entry_count;

#endif
