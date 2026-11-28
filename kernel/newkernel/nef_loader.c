/* NovaOS C-Kernel - NEF 1.0 Nativer Loader (Phase 4, siehe nef_loader.h
   fuer Scope/Architektur-Begruendung). */
#include "nef_loader.h"
#include "nef.h"
#include "vfsapi.h"
#include "pmm.h"
#include "paging.h"
#include "process.h"
#include "scheduler.h"
#include "ring3.h"
#include "security.h"
#include "kalloc.h"
#include "novafs.h"

static int set_err(int *out_err, int code) {
    if (out_err) *out_err = code;
    return code;
}

/* Rundet vsize (On-Disk uint64_t) auf volle Seiten AUF und liefert das
   Ergebnis als uint32_t-Seitenzahl. vsize wird VORHER explizit auf das
   32-Bit-Wertespektrum geprueft (-1 bei Ueberschreitung, statt eine
   echte 64-Bit-Division auszufuehren oder einen zu grossen Wert
   stillschweigend abzuschneiden) - realistische NEF-Programme in diesem
   Kernel bleiben weit unter 4 GiB (PMM hat insgesamt nur 64 MiB, siehe
   project_pmm_capacity_increase.md), ein vsize jenseits davon ist also
   ohnehin immer ein ungueltiges/boesartiges File. Vermeidet zugleich den
   nicht linkbaren __udivmoddi4-Aufruf, den eine echte 64-Bit-Division
   bei manchen Optimierungsstufen erzeugt (siehe scripts/build-novaos.ps1
   -Os-Kommentar; keine libgcc im Freestanding-Build). 0 = Erfolg
   (*out_pages gesetzt), -1 bei vsize > UINT32_MAX. */
static int vsize_to_pages32(uint64_t vsize, uint32_t *out_pages) {
    if (vsize > 0xFFFFFFFFu) return -1;
    uint32_t v = (uint32_t)vsize;
    *out_pages = (v + (uint32_t)PMM_PAGE_SIZE - 1u) / (uint32_t)PMM_PAGE_SIZE;
    return 0;
}

static uint32_t cstr_len(const char *s) {
    uint32_t n = 0;
    while (s[n] != '\0') ++n;
    return n;
}

/* Mappt jede Section mit vaddr!=0 aus file_buf (file_len Byte) in
   dir_phys, kopiert die Datei-Bytes (BSS-Wachstum nullgefuellt), haengt
   jeden allozierten Rahmen an out_proc->pages[] an (fuer nef_unload()
   bzw. den Fehlerpfad) und aktualisiert *inout_max_end mit dem
   hoechsten belegten Adressende. Wird fuer das Executable UND (Phase 5)
   fuer eine nachgemappte Bibliothek gleichermassen verwendet - EIN Satz
   Mapping-Logik statt Code-Duplikation. 0 = Erfolg, sonst ein
   NEF_LOAD_ERR_*-Code (Ressourcen bis zum Fehlerpunkt bleiben in
   out_proc->pages[] stehen - der Aufrufer rollt im Gesamtfehlerpfad
   zurueck, siehe nef_load_and_spawn()). */
static int map_sections(uint32_t dir_phys, const uint8_t *file_buf,
                         const nef_section_entry_t *secs, uint32_t count,
                         nef_process_t *out_proc, uint64_t *inout_max_end) {
    for (uint32_t i = 0; i < count; ++i) {
        if (secs[i].vaddr == 0u) continue;
        uint32_t page_count32;
        if (vsize_to_pages32(secs[i].vsize, &page_count32) != 0) return NEF_LOAD_ERR_IMAGE_TOO_LARGE;
        uint64_t page_count = page_count32;
        uint32_t page_flags = PAGING_PAGE_PRESENT | PAGING_PAGE_USER;
        /* NEF_SEC_FLAG_WRITE steuert die einzige hier tatsaechlich
           durchsetzbare Grenze (PAGING_PAGE_WRITE) - EXEC ist auf dieser
           32-Bit-Non-PAE-Paging-Implementierung mangels NX-Bit NICHT
           hardwaredurchsetzbar, siehe nef_loader.h Dateikopf. */
        if ((secs[i].flags & NEF_SEC_FLAG_WRITE) != 0u) page_flags |= PAGING_PAGE_WRITE;

        for (uint64_t p = 0; p < page_count; ++p) {
            if (out_proc->page_count >= NEF_LOADER_MAX_TRACKED_PAGES) return NEF_LOAD_ERR_IMAGE_TOO_LARGE;
            uint32_t numa;
            uint32_t frame = pmm_alloc_page(&numa);
            if (frame == 0u) return NEF_LOAD_ERR_NO_MEMORY;
            out_proc->pages[out_proc->page_count++] = frame;

            uint8_t *dst = (uint8_t *)(uintptr_t)frame;
            uint64_t page_off = p * (uint64_t)PMM_PAGE_SIZE;
            for (uint32_t b = 0; b < PMM_PAGE_SIZE; ++b) {
                uint64_t file_local = page_off + (uint64_t)b;
                dst[b] = (file_local < secs[i].file_size) ?
                         file_buf[(uint32_t)(secs[i].file_offset + file_local)] : 0u;
            }
            uint32_t vpage = (uint32_t)(secs[i].vaddr + page_off);
            if (paging_map_page_into(dir_phys, vpage, frame, page_flags) != 0) return NEF_LOAD_ERR_MAP;
        }

        uint64_t end = secs[i].vaddr + page_count * (uint64_t)PMM_PAGE_SIZE;
        if (end > *inout_max_end) *inout_max_end = end;
    }
    return NEF_LOAD_OK;
}

/* Schreibt value (little-endian u32) an iat_vaddr IM Adressraum
   dir_phys - findet den tatsaechlich dahinterliegenden physischen Rahmen
   per paging_query_page_in() (SMP-sicher, unabhaengig vom aktuell per
   CR3 aktiven Adressraum) statt per paging_switch_address_space() kurz
   umzuschalten. 0 = Erfolg, -1 wenn die Adresse nicht gemappt ist oder
   der 4-Byte-Slot eine Seitengrenze ueberschreiten wuerde. */
static int patch_iat_slot(uint32_t dir_phys, uint32_t iat_vaddr, uint32_t value) {
    uint32_t page = iat_vaddr & ~(PMM_PAGE_SIZE - 1u);
    uint32_t offset_in_page = iat_vaddr & (PMM_PAGE_SIZE - 1u);
    if (offset_in_page + 4u > PMM_PAGE_SIZE) return -1;

    uint32_t phys, flags;
    if (paging_query_page_in(dir_phys, page, &phys, &flags) != 0) return -1;

    uint8_t *dst = (uint8_t *)(uintptr_t)(phys + offset_in_page);
    dst[0] = (uint8_t)(value & 0xFFu);
    dst[1] = (uint8_t)((value >> 8) & 0xFFu);
    dst[2] = (uint8_t)((value >> 16) & 0xFFu);
    dst[3] = (uint8_t)((value >> 24) & 0xFFu);
    return 0;
}

/* Findet die EINE Section vom gegebenen Typ mit passender Groesse
   (file_size muss ein Vielfaches von entry_size sein, wenn entry_size
   != 0; bei entry_size == 0 ist jede file_size zulaessig - genutzt fuer
   die exakt 64 Byte grosse MANIFEST-Section). 0 = gefunden (*out
   gesetzt), -1 sonst. */
static int find_section(const nef_section_entry_t *secs, uint32_t count, uint32_t type,
                         uint32_t entry_size, nef_section_entry_t *out) {
    for (uint32_t i = 0; i < count; ++i) {
        if (secs[i].type != type) continue;
        /* file_size ist im On-Disk-Format uint64_t, passt hier aber immer
           in 32 Bit (die ganze Datei wurde bereits per kalloc(uint32_t
           file_size) eingelesen, siehe open_validate_nef) - der Cast
           vermeidet eine ECHTE 64-Bit-Modulo-Operation, die bei manchen
           Optimierungsstufen (z.B. -Os, siehe scripts/build-novaos.ps1-
           Kommentar) einen nicht linkbaren __umoddi3/__udivmoddi4-Aufruf
           erzeugt (keine libgcc im Freestanding-Build, gleiche Regel wie
           bei serial.c/time.c's Hand-Division). */
        if (entry_size != 0u && ((uint32_t)secs[i].file_size % entry_size) != 0u) continue;
        *out = secs[i];
        return 0;
    }
    return -1;
}

/* Oeffnet+liest+validiert eine NEF-Datei VOLLSTAENDIG (Struktur+Version+
   Architektur+ABI) - gemeinsame Pipeline fuer das Haupt-Executable UND
   (Phase 5) fuer eine nachgemappte Bibliothek, statt sie zweimal
   auszuschreiben. *out_buf ist bei Erfolg per kalloc() alloziert (MUSS
   vom Aufrufer per kfree() freigegeben werden) und bei JEDEM Fehler
   bereits NULL (kein halb-alloziertes Teilergebnis haengen lassen).
   Parst zusaetzlich das Section-Directory nach out_secs (Kapazitaet
   max_secs) - ueberschreitet section_count max_secs, ist das
   NEF_LOAD_ERR_TOO_MANY_SECTIONS. */
static int open_validate_nef(uint32_t loader_pid, const char *path, uint32_t path_len,
                              uint8_t **out_buf, uint32_t *out_file_size, nef_header_t *out_hdr,
                              nef_section_entry_t *out_secs, uint32_t max_secs,
                              int *out_validate_err) {
    *out_buf = 0;

    uint32_t handle;
    if (vfsapi_lookup(loader_pid, 0u, path, path_len, 0u, &handle) != 0) return NEF_LOAD_ERR_OPEN;

    vfsapi_info_t info;
    if (vfsapi_query(loader_pid, handle, &info) != 0) {
        vfsapi_close(loader_pid, handle);
        return NEF_LOAD_ERR_QUERY;
    }
    if (info.size_hi != 0u || info.size_lo == 0u || info.size_lo > NEF_LOADER_MAX_FILE_SIZE) {
        vfsapi_close(loader_pid, handle);
        return NEF_LOAD_ERR_TOO_LARGE;
    }

    uint32_t file_size = info.size_lo;
    uint8_t *buf = (uint8_t *)kalloc(file_size);
    if (buf == 0) {
        vfsapi_close(loader_pid, handle);
        return NEF_LOAD_ERR_OOM;
    }

    uint32_t total_read = 0u;
    while (total_read < file_size) {
        uint32_t chunk = file_size - total_read;
        if (chunk > VFSAPI_IO_MAX) chunk = VFSAPI_IO_MAX;
        uint32_t transferred = 0u;
        if (vfsapi_read(loader_pid, handle, total_read, buf + total_read, chunk, &transferred) != 0 ||
            transferred == 0u) {
            kfree(buf);
            vfsapi_close(loader_pid, handle);
            return NEF_LOAD_ERR_READ;
        }
        total_read += transferred;
    }
    vfsapi_close(loader_pid, handle);

    int verr = NEF_VALIDATE_OK;
    if (nef_validate_header(buf, file_size, out_hdr, &verr) != 0) {
        kfree(buf);
        if (out_validate_err) *out_validate_err = verr;
        return NEF_LOAD_ERR_VALIDATE;
    }
    if (nef_header_version_supported(out_hdr) == 0) {
        kfree(buf);
        return NEF_LOAD_ERR_VERSION;
    }
    if (out_hdr->target_arch != NEF_ARCH_X86_32) {
        /* Siehe nef.h Dateikopf: NUR X86_32 hat in diesem Kernel einen
           echten Ausfuehrungspfad - eine Datei mit anderer Zielarch
           wird kontrolliert abgelehnt, NIEMALS so behandelt, als liefe
           sie. */
        kfree(buf);
        return NEF_LOAD_ERR_ARCH;
    }
    if (out_hdr->abi_id != NEF_ABI_NOVA_NATIVE) {
        kfree(buf);
        return NEF_LOAD_ERR_ABI;
    }
    if (out_hdr->section_count > max_secs) {
        kfree(buf);
        return NEF_LOAD_ERR_TOO_MANY_SECTIONS;
    }

    for (uint32_t i = 0; i < out_hdr->section_count; ++i) {
        uint64_t off = out_hdr->section_dir_offset + (uint64_t)i * NEF_SECTION_ENTRY_SIZE;
        nef_section_entry_parse(buf + (uint32_t)off, &out_secs[i]);
    }

    *out_buf = buf;
    *out_file_size = file_size;
    return NEF_LOAD_OK;
}

static uint32_t read_u32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t read_u64le(const uint8_t *p) {
    uint64_t lo = read_u32le(p);
    uint64_t hi = read_u32le(p + 4u);
    return lo | (hi << 32);
}

/* ===================================================================== */
/* Mehrfach-Bibliotheken/Transitivitaet/echtes Seiten-Teilen (2026-11-28,
   siehe nef_loader.h Dateikopf). EIN boot-lebenslanger Cache, keyed per
   Bibliothekspfad: eine Bibliothek wird NUR BEIM ERSTEN Import echt
   geoeffnet/validiert/aufgeloest, jeder weitere Import (auch transitiv
   erreicht) referenziert denselben Eintrag per Refcount. Ihre
   NEF_SEC_FLAG_SHARED-Sections werden GENAU EINMAL physisch alloziert
   (e->file_buf bleibt dafuer absichtlich fuer die Lebensdauer des
   Eintrags alloziert, NICHT per kfree() freigegeben wie bei einem
   einmaligen Load) und bei jedem weiteren Import als DIESELBE
   physische Seite in den neuen Adressraum nachgemappt - echtes
   Seiten-Teilen, kein Vortaeuschen. Nicht-geteilte Sections (private_
   secs[]) werden dagegen bei JEDER Zuordnung zu einem Prozess frisch
   alloziert+gefuellt (map_library_into_process()), ihre eigenen,
   bereits aufgeloesten Importe (patch_*[]) werden dabei jedes Mal neu
   in die frische private Kopie geschrieben. */
#define NEF_LOADER_MAX_OVERLAP_RANGES 256u

typedef struct {
    uint32_t in_use;
    uint32_t refcount;
    char path[NEF_LIBRARY_PATH_MAX + 1u];
    uint32_t path_len;

    uint32_t shared_vaddr[NEF_LOADER_MAX_SHARED_PAGES];
    uint32_t shared_frame[NEF_LOADER_MAX_SHARED_PAGES];
    uint32_t shared_flags[NEF_LOADER_MAX_SHARED_PAGES];
    uint32_t shared_page_count;

    nef_section_entry_t private_secs[NEF_LOADER_MAX_PRIVATE_SECTIONS];
    uint32_t private_sec_count;

    uint8_t *file_buf; /* Besitz liegt beim Cache-Eintrag, NICHT kfree()en
                           solange in_use - Quelle fuer private_secs-Bytes
                           bei jeder erneuten Zuordnung. */
    uint32_t file_size;

    uint32_t patch_iat_vaddr[NEF_LOADER_MAX_IMPORTS];
    uint32_t patch_target_vaddr[NEF_LOADER_MAX_IMPORTS];
    uint32_t patch_count;

    uint32_t export_vaddr[NEF_LOADER_MAX_EXPORTS];
    uint32_t export_count;

    /* Signaturpflicht (Phase 5, 2026-11-28) - 1, sobald diese Bibliothek
       MINDESTENS EINMAL per blossem Namen erfolgreich signatur-gepruft
       wurde. Verhindert die sonst bestehende Luecke "zuerst per
       explizitem Pfad ungeprueft gecacht, danach per Namen referenziert
       -> Cache-Treffer uebergeht die Pruefung": resolve_library()
       prueft bei einem Cache-Treffer MIT via_name==1 und noch 0 hier
       nachtraeglich (aus dem bereits gehaltenen file_buf, kein erneutes
       Oeffnen noetig). */
    uint32_t signature_verified;
} nef_shared_library_t;

static nef_shared_library_t g_shared_libraries[NEF_LOADER_MAX_SHARED_CACHE];

static int find_cached_library(const char *path, uint32_t path_len) {
    for (uint32_t i = 0; i < NEF_LOADER_MAX_SHARED_CACHE; ++i) {
        if (!g_shared_libraries[i].in_use) continue;
        if (g_shared_libraries[i].path_len != path_len) continue;
        int eq = 1;
        for (uint32_t j = 0; j < path_len; ++j) {
            if (g_shared_libraries[i].path[j] != path[j]) { eq = 0; break; }
        }
        if (eq) return (int)i;
    }
    return -1;
}

static void evict_cached_library(uint32_t idx) {
    nef_shared_library_t *e = &g_shared_libraries[idx];
    for (uint32_t i = 0; i < e->shared_page_count; ++i) pmm_free_page(e->shared_frame[i]);
    if (e->file_buf) kfree(e->file_buf);
    e->file_buf = 0;
    e->in_use = 0u;
    e->refcount = 0u;
    e->shared_page_count = 0u;
    e->private_sec_count = 0u;
    e->patch_count = 0u;
    e->export_count = 0u;
}

/* Gegenstueck zur Referenznahme in resolve_library()/nef_load_and_spawn()
   - dekrementiert und gibt die Bibliothek (Seiten+Puffer) NUR frei, wenn
   dadurch wirklich der letzte Referent verschwindet. Genutzt sowohl von
   nef_unload() (normaler Prozessabbau) als auch vom Fehlerpfad eines
   abgebrochenen nef_load_and_spawn()-Aufrufs (identische Semantik - ein
   abgebrochener Load darf keine der 8 Cache-Slots dauerhaft verbrennen). */
static void release_cached_library(uint32_t idx) {
    if (idx >= NEF_LOADER_MAX_SHARED_CACHE || !g_shared_libraries[idx].in_use) return;
    if (g_shared_libraries[idx].refcount > 0u) --g_shared_libraries[idx].refcount;
    if (g_shared_libraries[idx].refcount == 0u) evict_cached_library(idx);
}

/* Liest die MANIFEST-Section als EINEN ODER MEHRERE NEF_LIBRARY_PATH_
   MAX-Byte-Pfade (file_size muss ein exaktes Vielfaches davon sein) -
   loader-interne Policy-Lockerung gegenueber der fruehen Minimalversion
   (GENAU 64 Byte), KEINE Aenderung an nef.h/dem binaeren Format selbst
   (siehe nef_loader.h Dateikopf). */
static int read_manifest_paths(const uint8_t *buf, const nef_section_entry_t *secs, uint32_t count,
                                char out_paths[][NEF_LIBRARY_PATH_MAX + 1u], uint32_t *out_path_lens,
                                uint32_t max_paths, uint32_t *out_count) {
    nef_section_entry_t manifest_sec;
    if (find_section(secs, count, NEF_SECTION_MANIFEST, 0u, &manifest_sec) != 0) {
        return NEF_LOAD_ERR_LIBRARY_MANIFEST;
    }
    if (manifest_sec.file_size == 0u ||
        ((uint32_t)manifest_sec.file_size % NEF_LIBRARY_PATH_MAX) != 0u) {
        return NEF_LOAD_ERR_LIBRARY_MANIFEST;
    }
    uint32_t n = (uint32_t)manifest_sec.file_size / NEF_LIBRARY_PATH_MAX;
    if (n > max_paths) return NEF_LOAD_ERR_TOO_MANY_LIBRARIES;

    uint32_t mo = (uint32_t)manifest_sec.file_offset;
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t base = mo + i * NEF_LIBRARY_PATH_MAX;
        uint32_t len = 0u;
        for (uint32_t j = 0; j < NEF_LIBRARY_PATH_MAX; ++j) {
            uint8_t c = buf[base + j];
            if (c == 0u) break;
            out_paths[i][j] = (char)c;
            ++len;
        }
        out_paths[i][len] = '\0';
        out_path_lens[i] = len;
    }
    *out_count = n;
    return NEF_LOAD_OK;
}

/* Scratch-Speicher PRO Rekursionstiefe (2026-11-28) - resolve_library()
   ist rekursiv (bis NEF_LOADER_MAX_IMPORT_DEPTH tief), seine grossen
   Arrays (Section-Verzeichnis, MANIFEST-Pfade, Patch-Listen) duerfen
   deshalb NICHT als echte Stack-Variablen deklariert werden: MinGW
   fuegt fuer Funktionen mit grossem Stackframe einen Aufruf von
   __chkstk_ms ein (Stack-Probing), das in diesem freistehenden Build
   OHNE libgcc nicht linkbar ist (exakt dasselbe bereits an anderer
   Stelle in kmain.c geloeste Problem, siehe dortigen __chkstk_ms-
   Kommentar - dort per "static statt Stackvariable", hier aber WEGEN
   der Rekursion per EINEM Slot PRO Tiefe statt EINER globalen Variable,
   da jede Rekursionsebene ihre EIGENEN Section-/Pfad-Daten braucht,
   waehrend die tiefere Ebene noch laeuft). depth ist bei Eintritt immer
   <= NEF_LOADER_MAX_IMPORT_DEPTH (per Pruefung oben), die Tabelle hat
   deshalb NEF_LOADER_MAX_IMPORT_DEPTH+1 Slots (Index 0 bleibt ungenutzt,
   der allererste Aufruf kommt bereits mit depth==1 herein). */
typedef struct {
    nef_header_t hdr;
    nef_section_entry_t secs[NEF_LOADER_MAX_SECTIONS];
    char dep_paths[NEF_LOADER_MAX_IMPORTED_LIBRARIES][NEF_LIBRARY_PATH_MAX + 1u];
    uint32_t dep_path_lens[NEF_LOADER_MAX_IMPORTED_LIBRARIES];
    uint32_t dep_cache_idx[NEF_LOADER_MAX_IMPORTED_LIBRARIES];
    uint32_t patch_iat[NEF_LOADER_MAX_IMPORTS];
    uint32_t patch_target[NEF_LOADER_MAX_IMPORTS];
    char resolved_path[NEF_LIBRARY_PATH_MAX + 1u];
    uint32_t resolved_path_len;
    int resolved_via_name;
} nef_resolve_scratch_t;

/* Automatisches Bibliotheks-Auffinden (siehe nef_loader.h NEF_LOADER_
   STDLIB_DIR) - ein MANIFEST-Eintrag ohne fuehrendes '/' wird zu
   NEF_LOADER_STDLIB_DIR + "/" + Eintrag (+ ".nlm" falls die Endung
   fehlt) erweitert, BEVOR irgendetwas davon geoeffnet/gecacht wird -
   Cache-Lookups/Zyklenerkennung/Pfadvergleiche arbeiten dadurch immer
   auf der KANONISCHEN (absoluten) Form, egal ob ein Aufrufer die
   Bibliothek per Namen oder per explizitem Pfad referenziert hat. Ein
   Eintrag MIT fuehrendem '/' wird unveraendert durchgereicht (expliziter
   absoluter Pfad, z.B. fuer Testbibliotheken). 0 = Erfolg (*out_len
   gesetzt), -1 wenn das Ergebnis nicht in out_cap passt.

   *out_via_name wird auf 1 gesetzt, wenn der Eintrag per blossem Namen
   (automatisches Auffinden) aufgeloest wurde - NICHT bei einem
   expliziten absoluten Pfad. Steuert in resolve_library() die
   Signaturpflicht (Phase 5, 2026-11-28): NUR eine echte, per Namen als
   "die/eine Standardbibliothek" referenzierte Datei MUSS gueltig
   signiert sein - ein expliziter absoluter Pfad (z.B. fuer Test-
   bibliotheken wie nef_loader_selftest_libshared.bin) bleibt davon
   unberuehrt, sonst wuerden alle bestehenden, unsignierten Selbsttests
   brechen. */
static int expand_library_path(const char *path, uint32_t path_len, char *out, uint32_t out_cap,
                                uint32_t *out_len, int *out_via_name) {
    if (path_len > 0u && path[0] == '/') {
        if (path_len >= out_cap) return -1;
        for (uint32_t i = 0; i < path_len; ++i) out[i] = path[i];
        out[path_len] = '\0';
        *out_len = path_len;
        *out_via_name = 0;
        return 0;
    }

    static const char stdlib_dir[] = NEF_LOADER_STDLIB_DIR;
    uint32_t dir_len = (uint32_t)(sizeof(stdlib_dir) - 1u);
    int has_ext = (path_len >= 4u && path[path_len - 4u] == '.' && path[path_len - 3u] == 'n' &&
                   path[path_len - 2u] == 'l' && path[path_len - 1u] == 'm');
    uint32_t ext_len = has_ext ? 0u : 4u; /* ".nlm" */
    uint32_t total = dir_len + 1u + path_len + ext_len;
    if (total >= out_cap) return -1;

    uint32_t o = 0u;
    for (uint32_t i = 0; i < dir_len; ++i) out[o++] = stdlib_dir[i];
    out[o++] = '/';
    for (uint32_t i = 0; i < path_len; ++i) out[o++] = path[i];
    if (!has_ext) { out[o++] = '.'; out[o++] = 'n'; out[o++] = 'l'; out[o++] = 'm'; }
    out[o] = '\0';
    *out_len = o;
    *out_via_name = 1;
    return 0;
}

static int ensure_subdir(uint32_t loader_pid, uint32_t parent_handle, const char *name,
                          uint32_t name_len, uint32_t *out_handle) {
    if (vfsapi_lookup(loader_pid, parent_handle, name, name_len, VFSAPI_LOOKUP_FLAG_WRITE,
                       out_handle) == 0) {
        return 0; /* bereits vorhanden - idempotent, siehe nef_loader.h */
    }
    return vfsapi_create(loader_pid, parent_handle, name, name_len, NOVAFS_TYPE_DIRECTORY, out_handle);
}

int nef_loader_ensure_stdlib_directory(void) {
    uint32_t root_handle, system_handle, libraries_handle, novalang_handle;
    if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) != 0) return -1;

    int rc = ensure_subdir(1u, root_handle, "System", cstr_len("System"), &system_handle);
    vfsapi_close(1u, root_handle);
    if (rc != 0) return -1;

    rc = ensure_subdir(1u, system_handle, "Libraries", cstr_len("Libraries"), &libraries_handle);
    vfsapi_close(1u, system_handle);
    if (rc != 0) return -1;

    rc = ensure_subdir(1u, libraries_handle, "NovaLang", cstr_len("NovaLang"), &novalang_handle);
    vfsapi_close(1u, libraries_handle);
    if (rc != 0) return -1;

    vfsapi_close(1u, novalang_handle);
    return 0;
}

static nef_resolve_scratch_t g_resolve_scratch[NEF_LOADER_MAX_IMPORT_DEPTH + 1u];

/* Laedt (Cache-Treffer: referenziert nur) die Bibliothek unter path und
   loest dabei rekursiv ihre EIGENEN MANIFEST-Importe auf (Transitivitaet,
   Zyklenerkennung ueber resolving[] + *resolving_count - gleiches Muster
   wie capreg_resolve_chain()s visited[]). Jede im GESAMTEN Aufruf
   verwendete Bibliothek (direkt oder transitiv) wird GENAU EINMAL in
   used_cache[] + *used_cache_count dedupliziert eingetragen und bekommt
   GENAU EINE Referenznahme (Diamant-Abhaengigkeiten zaehlen pro Prozess,
   nicht pro Pfad im Graphen). 0 = Erfolg (*out_cache_index gesetzt),
   sonst ein NEF_LOAD_ERR_*-Code. */
static int resolve_library(uint32_t loader_pid, const char *path, uint32_t path_len, uint32_t depth,
                            char resolving[][NEF_LIBRARY_PATH_MAX + 1u], uint32_t *resolving_paths_len,
                            uint32_t *resolving_count,
                            uint32_t used_cache[], uint32_t *used_cache_count,
                            uint32_t *out_cache_index) {
    if (depth > NEF_LOADER_MAX_IMPORT_DEPTH) return NEF_LOAD_ERR_IMPORT_DEPTH;

    nef_resolve_scratch_t *scr = &g_resolve_scratch[depth];
    /* Automatisches Auffinden (siehe expand_library_path()-Kommentar) -
       JEDE weitere Pruefung/Vergleich/Speicherung in dieser Funktion
       arbeitet ab hier NUR noch mit der kanonischen (absoluten) Form
       rpath/rpath_len, NIE mehr mit dem rohen path/path_len-Parameter. */
    if (expand_library_path(path, path_len, scr->resolved_path, sizeof(scr->resolved_path),
                             &scr->resolved_path_len, &scr->resolved_via_name) != 0) {
        return NEF_LOAD_ERR_LIBRARY_OPEN;
    }
    const char *rpath = scr->resolved_path;
    uint32_t rpath_len = scr->resolved_path_len;
    int via_name = scr->resolved_via_name;

    for (uint32_t i = 0; i < *resolving_count; ++i) {
        if (resolving_paths_len[i] != rpath_len) continue;
        int eq = 1;
        for (uint32_t j = 0; j < rpath_len; ++j) {
            if (resolving[i][j] != rpath[j]) { eq = 0; break; }
        }
        if (eq) return NEF_LOAD_ERR_LIBRARY_CYCLE;
    }

    int cached = find_cached_library(rpath, rpath_len);
    if (cached >= 0) {
        /* Signaturpflicht nachtraeglich pruefen (siehe nef_shared_
           library_t::signature_verified-Kommentar): schliesst die
           Luecke "zuerst per explizitem Pfad ungeprueft gecacht, dann
           per Namen referenziert". Nur EINMAL pro Cache-Eintrag noetig -
           danach bleibt sie fuer die Lebensdauer des Eintrags gueltig
           (dieselben Bytes, dieselbe Signatur). */
        if (via_name && g_shared_libraries[cached].signature_verified == 0u) {
            nef_shared_library_t *ce = &g_shared_libraries[cached];
            nef_header_t vhdr;
            int verr = NEF_VALIDATE_OK;
            if (nef_validate_header(ce->file_buf, ce->file_size, &vhdr, &verr) != 0) {
                return NEF_LOAD_ERR_LIBRARY_INVALID;
            }
            if ((vhdr.format_flags & NEF_FLAG_SIGNED) == 0u) return NEF_LOAD_ERR_LIBRARY_UNSIGNED;
            nef_section_entry_t vsecs[NEF_LOADER_MAX_SECTIONS];
            uint32_t vcount = vhdr.section_count;
            if (vcount > NEF_LOADER_MAX_SECTIONS) vcount = NEF_LOADER_MAX_SECTIONS;
            for (uint32_t i = 0; i < vcount; ++i) {
                uint64_t off = vhdr.section_dir_offset + (uint64_t)i * NEF_SECTION_ENTRY_SIZE;
                nef_section_entry_parse(ce->file_buf + (uint32_t)off, &vsecs[i]);
            }
            if (nef_verify_signature(ce->file_buf, ce->file_size, &vhdr, vsecs, vcount) != NEF_SIG_OK) {
                return NEF_LOAD_ERR_SIGNATURE_INVALID;
            }
            ce->signature_verified = 1u;
        }

        int already_used = 0;
        for (uint32_t i = 0; i < *used_cache_count; ++i) {
            if (used_cache[i] == (uint32_t)cached) { already_used = 1; break; }
        }
        if (!already_used) {
            if (*used_cache_count >= NEF_LOADER_MAX_SHARED_CACHE) return NEF_LOAD_ERR_TOO_MANY_SHARED_LIBS;
            used_cache[(*used_cache_count)++] = (uint32_t)cached;
            ++g_shared_libraries[cached].refcount;
        }
        *out_cache_index = (uint32_t)cached;
        return NEF_LOAD_OK;
    }

    if (*resolving_count >= NEF_LOADER_MAX_IMPORT_DEPTH) return NEF_LOAD_ERR_IMPORT_DEPTH;
    uint32_t stack_slot = (*resolving_count)++;
    for (uint32_t j = 0; j < rpath_len; ++j) resolving[stack_slot][j] = rpath[j];
    resolving_paths_len[stack_slot] = rpath_len;

    uint8_t *lbuf = 0;
    uint32_t lsize = 0;
    int rc = open_validate_nef(loader_pid, rpath, rpath_len, &lbuf, &lsize, &scr->hdr, scr->secs,
                                NEF_LOADER_MAX_SECTIONS, 0);
    if (rc != NEF_LOAD_OK) {
        --(*resolving_count);
        return (rc == NEF_LOAD_ERR_VALIDATE) ? NEF_LOAD_ERR_LIBRARY_INVALID : rc;
    }
    if ((scr->hdr.format_flags & NEF_FLAG_DYNAMIC_LIBRARY) == 0u) {
        kfree(lbuf); --(*resolving_count);
        return NEF_LOAD_ERR_LIBRARY_NOT_DYNAMIC;
    }

    /* Signaturpflicht (Phase 5, 2026-11-28, siehe expand_library_path()-
       Kommentar): NUR eine per blossem Namen (automatisches Auffinden,
       siehe nef_loader_ensure_stdlib_directory()) referenzierte Datei
       MUSS gueltig signiert sein - echte Durchsetzung, nicht nur eine
       optionale Pruefung wie beim bisherigen NEF_FLAG_SIGNED-Verhalten
       (das nur prueft, WENN eine Datei SELBST behauptet signiert zu
       sein). Ein expliziter absoluter Pfad bleibt unberuehrt (siehe
       Kommentar oben - sonst wuerden alle bestehenden, unsignierten
       Selbsttest-Bibliotheken brechen). */
    if (via_name) {
        if ((scr->hdr.format_flags & NEF_FLAG_SIGNED) == 0u) {
            kfree(lbuf); --(*resolving_count);
            return NEF_LOAD_ERR_LIBRARY_UNSIGNED;
        }
        if (nef_verify_signature(lbuf, lsize, &scr->hdr, scr->secs, scr->hdr.section_count) != NEF_SIG_OK) {
            kfree(lbuf); --(*resolving_count);
            return NEF_LOAD_ERR_SIGNATURE_INVALID;
        }
    }

    uint32_t limport_count = 0u;
    nef_section_entry_t limports_sec = {0};
    for (uint32_t i = 0; i < scr->hdr.section_count; ++i) {
        uint32_t type = scr->secs[i].type;
        if ((type == NEF_SECTION_RELOCATIONS || type == NEF_SECTION_TLS) &&
            (scr->secs[i].file_size > 0u || scr->secs[i].vsize > 0u)) {
            kfree(lbuf); --(*resolving_count);
            return NEF_LOAD_ERR_UNSUPPORTED_DYNAMIC;
        }
        if (type == NEF_SECTION_IMPORTS && scr->secs[i].file_size > 0u) {
            if (((uint32_t)scr->secs[i].file_size % NEF_IMPORT_ENTRY_SIZE) != 0u) {
                kfree(lbuf); --(*resolving_count);
                return NEF_LOAD_ERR_IMPORT_FORMAT;
            }
            limports_sec = scr->secs[i];
            limport_count = (uint32_t)scr->secs[i].file_size / NEF_IMPORT_ENTRY_SIZE;
        }
    }
    if (limport_count > NEF_LOADER_MAX_IMPORTS) {
        kfree(lbuf); --(*resolving_count);
        return NEF_LOAD_ERR_TOO_MANY_IMPORTS;
    }

    nef_section_entry_t lexports_sec;
    if (find_section(scr->secs, scr->hdr.section_count, NEF_SECTION_EXPORTS, NEF_EXPORT_ENTRY_SIZE,
                      &lexports_sec) != 0) {
        kfree(lbuf); --(*resolving_count);
        return NEF_LOAD_ERR_EXPORT_MISSING;
    }
    uint32_t lexport_count = (uint32_t)lexports_sec.file_size / NEF_EXPORT_ENTRY_SIZE;
    if (lexport_count > NEF_LOADER_MAX_EXPORTS) {
        kfree(lbuf); --(*resolving_count);
        return NEF_LOAD_ERR_TOO_MANY_EXPORTS;
    }
    if (scr->hdr.section_count > NEF_LOADER_MAX_SECTIONS) {
        kfree(lbuf); --(*resolving_count);
        return NEF_LOAD_ERR_TOO_MANY_SECTIONS;
    }

    uint32_t dep_count = 0u;
    uint32_t own_patch_count = 0u;

    if (limport_count > 0u) {
        int mrc = read_manifest_paths(lbuf, scr->secs, scr->hdr.section_count, scr->dep_paths,
                                       scr->dep_path_lens, NEF_LOADER_MAX_IMPORTED_LIBRARIES, &dep_count);
        if (mrc != NEF_LOAD_OK) {
            kfree(lbuf); --(*resolving_count);
            return mrc;
        }
        for (uint32_t i = 0; i < dep_count; ++i) {
            /* scr->dep_paths[i] wird HIER kopiert gelesen (resolve_library()
               liest nur path/path_len-Parameter, keine spaetere Ruecklese
               aus scr->dep_paths) - eine tiefere Rekursionsebene darf
               scr (jetzt g_resolve_scratch[depth+1]) also unbesorgt
               ueberschreiben, OHNE scr->dep_paths[i] fuer dieses i zu
               verlieren, da die Kopie bereits als Funktionsargument
               uebergeben wurde. */
            int drc = resolve_library(loader_pid, scr->dep_paths[i], scr->dep_path_lens[i], depth + 1u,
                                       resolving, resolving_paths_len, resolving_count,
                                       used_cache, used_cache_count, &scr->dep_cache_idx[i]);
            if (drc != NEF_LOAD_OK) {
                kfree(lbuf); --(*resolving_count);
                return drc;
            }
        }
        for (uint32_t i = 0; i < limport_count; ++i) {
            uint32_t eo = (uint32_t)limports_sec.file_offset + i * NEF_IMPORT_ENTRY_SIZE;
            uint32_t ordinal = read_u32le(lbuf + eo);
            uint64_t iat_vaddr = read_u64le(lbuf + eo + 4u);

            uint32_t remaining = ordinal;
            int resolved = 0;
            for (uint32_t d = 0; d < dep_count; ++d) {
                uint32_t dcount = g_shared_libraries[scr->dep_cache_idx[d]].export_count;
                if (remaining < dcount) {
                    if (own_patch_count >= NEF_LOADER_MAX_IMPORTS) {
                        kfree(lbuf); --(*resolving_count);
                        return NEF_LOAD_ERR_TOO_MANY_IMPORTS;
                    }
                    scr->patch_iat[own_patch_count] = (uint32_t)iat_vaddr;
                    scr->patch_target[own_patch_count] =
                        g_shared_libraries[scr->dep_cache_idx[d]].export_vaddr[remaining];
                    ++own_patch_count;
                    resolved = 1;
                    break;
                }
                remaining -= dcount;
            }
            if (!resolved) {
                kfree(lbuf); --(*resolving_count);
                return NEF_LOAD_ERR_IMPORT_UNRESOLVED;
            }
        }
    }

    uint32_t new_idx = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < NEF_LOADER_MAX_SHARED_CACHE; ++i) {
        if (!g_shared_libraries[i].in_use) { new_idx = i; break; }
    }
    if (new_idx == 0xFFFFFFFFu) {
        kfree(lbuf); --(*resolving_count);
        return NEF_LOAD_ERR_TOO_MANY_SHARED_LIBS;
    }

    nef_shared_library_t *e = &g_shared_libraries[new_idx];
    e->shared_page_count = 0u;
    e->private_sec_count = 0u;

    for (uint32_t i = 0; i < scr->hdr.section_count; ++i) {
        if (scr->secs[i].vaddr == 0u) continue;
        if ((scr->secs[i].flags & NEF_SEC_FLAG_SHARED) == 0u) {
            if (e->private_sec_count >= NEF_LOADER_MAX_PRIVATE_SECTIONS) {
                kfree(lbuf); --(*resolving_count);
                return NEF_LOAD_ERR_LIBRARY_SECTIONS;
            }
            e->private_secs[e->private_sec_count++] = scr->secs[i];
            continue;
        }
        uint32_t page_count32;
        if (vsize_to_pages32(scr->secs[i].vsize, &page_count32) != 0) {
            kfree(lbuf); --(*resolving_count);
            return NEF_LOAD_ERR_IMAGE_TOO_LARGE;
        }
        uint32_t page_flags = PAGING_PAGE_PRESENT | PAGING_PAGE_USER;
        if ((scr->secs[i].flags & NEF_SEC_FLAG_WRITE) != 0u) page_flags |= PAGING_PAGE_WRITE;
        for (uint32_t p = 0; p < page_count32; ++p) {
            if (e->shared_page_count >= NEF_LOADER_MAX_SHARED_PAGES) {
                kfree(lbuf); --(*resolving_count);
                return NEF_LOAD_ERR_LIBRARY_SECTIONS;
            }
            uint32_t numa;
            uint32_t frame = pmm_alloc_page(&numa);
            if (frame == 0u) {
                kfree(lbuf); --(*resolving_count);
                return NEF_LOAD_ERR_NO_MEMORY;
            }
            uint8_t *dst = (uint8_t *)(uintptr_t)frame;
            uint64_t page_off = (uint64_t)p * (uint64_t)PMM_PAGE_SIZE;
            for (uint32_t b = 0; b < PMM_PAGE_SIZE; ++b) {
                uint64_t file_local = page_off + (uint64_t)b;
                dst[b] = (file_local < scr->secs[i].file_size) ?
                         lbuf[(uint32_t)(scr->secs[i].file_offset + file_local)] : 0u;
            }
            e->shared_vaddr[e->shared_page_count] = (uint32_t)(scr->secs[i].vaddr + page_off);
            e->shared_frame[e->shared_page_count] = frame;
            e->shared_flags[e->shared_page_count] = page_flags;
            ++e->shared_page_count;
        }
    }

    for (uint32_t i = 0; i < lexport_count; ++i) {
        uint32_t xo = (uint32_t)lexports_sec.file_offset + i * NEF_EXPORT_ENTRY_SIZE;
        e->export_vaddr[i] = (uint32_t)read_u64le(lbuf + xo);
    }
    e->export_count = lexport_count;

    e->patch_count = own_patch_count;
    for (uint32_t i = 0; i < own_patch_count; ++i) {
        e->patch_iat_vaddr[i] = scr->patch_iat[i];
        e->patch_target_vaddr[i] = scr->patch_target[i];
    }

    e->file_buf = lbuf; /* Besitz geht an den Cache-Eintrag ueber. */
    e->file_size = lsize;
    for (uint32_t i = 0; i < rpath_len; ++i) e->path[i] = rpath[i];
    e->path[rpath_len] = '\0';
    e->path_len = rpath_len;
    e->refcount = 0u;
    e->signature_verified = (uint32_t)via_name; /* siehe Signaturpruefung oben - nur via_name verifiziert bereits an dieser Stelle */
    e->in_use = 1u;

    --(*resolving_count);

    if (*used_cache_count >= NEF_LOADER_MAX_SHARED_CACHE) {
        evict_cached_library(new_idx);
        return NEF_LOAD_ERR_TOO_MANY_SHARED_LIBS;
    }
    used_cache[(*used_cache_count)++] = new_idx;
    ++e->refcount;
    *out_cache_index = new_idx;
    return NEF_LOAD_OK;
}

/* Mappt eine bereits aufgeloeste (gecachte) Bibliothek in dir_phys:
   geteilte Sections werden als DIESELBE physische Seite nachgemappt
   (kein neues pmm_alloc_page), private Sections werden frisch alloziert
   +gefuellt (ueber dasselbe map_sections() wie fuer das Executable
   selbst) und wandern wie jede andere Prozess-Seite in out_proc->
   pages[] (von nef_unload() normal freigegeben). Die eigenen,
   vorberechneten Importe der Bibliothek (patch_*[]) werden auf die
   GERADE frisch gemappte private Kopie angewendet. */
static int map_library_into_process(uint32_t dir_phys, uint32_t cache_idx, nef_process_t *out_proc,
                                     uint64_t *inout_max_end) {
    nef_shared_library_t *e = &g_shared_libraries[cache_idx];

    for (uint32_t i = 0; i < e->shared_page_count; ++i) {
        if (paging_map_page_into(dir_phys, e->shared_vaddr[i], e->shared_frame[i],
                                  e->shared_flags[i]) != 0) {
            return NEF_LOAD_ERR_MAP;
        }
        uint64_t end = (uint64_t)e->shared_vaddr[i] + (uint64_t)PMM_PAGE_SIZE;
        if (end > *inout_max_end) *inout_max_end = end;
    }

    int rc = map_sections(dir_phys, e->file_buf, e->private_secs, e->private_sec_count,
                           out_proc, inout_max_end);
    if (rc != NEF_LOAD_OK) return rc;

    for (uint32_t i = 0; i < e->patch_count; ++i) {
        if (patch_iat_slot(dir_phys, e->patch_iat_vaddr[i], e->patch_target_vaddr[i]) != 0) {
            return NEF_LOAD_ERR_IAT_PATCH;
        }
    }
    return NEF_LOAD_OK;
}

typedef struct { uint64_t start; uint64_t end; } nef_range_t;

static int add_section_ranges(const nef_section_entry_t *secs, uint32_t count,
                               nef_range_t *ranges, uint32_t *range_count, uint32_t max_ranges) {
    for (uint32_t i = 0; i < count; ++i) {
        if (secs[i].vaddr == 0u) continue;
        uint32_t pages32;
        if (vsize_to_pages32(secs[i].vsize, &pages32) != 0) return NEF_LOAD_ERR_IMAGE_TOO_LARGE;
        if (*range_count >= max_ranges) return NEF_LOAD_ERR_TOO_MANY_SECTIONS;
        ranges[*range_count].start = secs[i].vaddr;
        ranges[*range_count].end = secs[i].vaddr + (uint64_t)pages32 * (uint64_t)PMM_PAGE_SIZE;
        ++(*range_count);
    }
    return NEF_LOAD_OK;
}

static int add_cached_library_ranges(uint32_t cache_idx, nef_range_t *ranges, uint32_t *range_count,
                                      uint32_t max_ranges) {
    nef_shared_library_t *e = &g_shared_libraries[cache_idx];
    for (uint32_t i = 0; i < e->shared_page_count; ++i) {
        if (*range_count >= max_ranges) return NEF_LOAD_ERR_TOO_MANY_SECTIONS;
        ranges[*range_count].start = e->shared_vaddr[i];
        ranges[*range_count].end = (uint64_t)e->shared_vaddr[i] + (uint64_t)PMM_PAGE_SIZE;
        ++(*range_count);
    }
    return add_section_ranges(e->private_secs, e->private_sec_count, ranges, range_count, max_ranges);
}

/* Echte Sicherheitspruefung (siehe alte Einzelbibliotheks-Fassung
   weiter oben im Dateikopf-Kommentar): JEDES Paar von Sections, die am
   Ende in DENSELBEN Adressraum gemappt werden (Executable + alle
   benutzten Bibliotheken, egal ob geteilt oder privat), darf sich nicht
   ueberlappen - sonst wuerde das letzte Mapping ein frueheres
   stillschweigend ueberschreiben. */
static int ranges_overlap_any(const nef_range_t *ranges, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t j = i + 1u; j < count; ++j) {
            if (ranges[i].start < ranges[j].end && ranges[j].start < ranges[i].end) return 1;
        }
    }
    return 0;
}

int nef_load_and_spawn(uint32_t loader_pid, const char *path, uint32_t path_len,
                        nef_process_t *out_proc, int *out_err, int *out_validate_err) {
    if (out_proc) {
        out_proc->pid = 0u;
        out_proc->directory_phys = 0u;
        out_proc->scheduler_slot = 0xFFFFFFFFu;
        out_proc->page_count = 0u;
        out_proc->stack_vaddr = 0u;
        out_proc->shared_cache_count = 0u;
    }
    if (out_proc == 0) return set_err(out_err, NEF_LOAD_ERR_OPEN);

    nef_header_t hdr;
    nef_section_entry_t secs[NEF_LOADER_MAX_SECTIONS];
    uint8_t *buf = 0;
    uint32_t file_size = 0u;
    int rc = open_validate_nef(loader_pid, path, path_len, &buf, &file_size, &hdr, secs,
                                NEF_LOADER_MAX_SECTIONS, out_validate_err);
    if (rc != NEF_LOAD_OK) return set_err(out_err, rc);

    if ((hdr.format_flags & NEF_FLAG_EXECUTABLE) == 0u) {
        kfree(buf);
        return set_err(out_err, NEF_LOAD_ERR_NOT_EXECUTABLE);
    }

    /* Mehrfach-Bibliotheken/Transitivitaet (2026-11-28, siehe
       nef_loader.h/nef.h Dateikopf) - nur aufgeloest, falls das
       Executable selbst eine nichtleere IMPORTS-Section hat.
       used_cache[]/used_cache_count sammelt JEDE direkt oder transitiv
       verwendete Bibliothek dieses EINEN Aufrufs (dedupliziert,
       Diamant-Abhaengigkeiten zaehlen nur einmal) - bei JEDEM Fehlerpfad
       ab hier MUSS jede bereits referenzierte Bibliothek wieder per
       release_cached_library() freigegeben werden, sonst wuerde ein
       abgebrochener Load einen der nur NEF_LOADER_MAX_SHARED_CACHE
       Cache-Slots dauerhaft verbrennen. */
    uint32_t import_count = 0u;
    nef_section_entry_t imports_sec = {0};
    uint32_t used_cache[NEF_LOADER_MAX_SHARED_CACHE];
    uint32_t used_cache_count = 0u;
    uint32_t exe_patch_iat[NEF_LOADER_MAX_IMPORTS];
    uint32_t exe_patch_target[NEF_LOADER_MAX_IMPORTS];
    uint32_t exe_patch_count = 0u;

    for (uint32_t i = 0; i < hdr.section_count; ++i) {
        uint32_t type = secs[i].type;
        /* Ehrliche Ablehnung statt Vortaeuschung: RELOCATIONS/TLS
           brauchen Mechanismen (Rebasing-Bedarf bzw. Segment-Register-
           Setup), die dieses Prozessmodell (noch) nicht hat - siehe
           nef_loader.h Dateikopf. Eine LEERE Section dieses Typs ist
           harmlos und wird NICHT abgelehnt. */
        if ((type == NEF_SECTION_RELOCATIONS || type == NEF_SECTION_TLS) &&
            (secs[i].file_size > 0u || secs[i].vsize > 0u)) {
            kfree(buf);
            return set_err(out_err, NEF_LOAD_ERR_UNSUPPORTED_DYNAMIC);
        }
        if (type == NEF_SECTION_IMPORTS && secs[i].file_size > 0u) {
            /* Siehe find_section()-Kommentar: 32-Bit-Cast statt echter
               64-Bit-Division/Modulo. */
            if (((uint32_t)secs[i].file_size % NEF_IMPORT_ENTRY_SIZE) != 0u) {
                kfree(buf);
                return set_err(out_err, NEF_LOAD_ERR_IMPORT_FORMAT);
            }
            imports_sec = secs[i];
            import_count = (uint32_t)secs[i].file_size / NEF_IMPORT_ENTRY_SIZE;
        }
    }
    if (import_count > NEF_LOADER_MAX_IMPORTS) {
        kfree(buf);
        return set_err(out_err, NEF_LOAD_ERR_TOO_MANY_IMPORTS);
    }

    if (import_count > 0u) {
        /* static statt Stackvariable - siehe nef_resolve_scratch_t-
           Kommentar oben (__chkstk_ms, kein libgcc im Freestanding-
           Build). nef_load_and_spawn() ist NICHT rekursiv, ein
           einzelner static-Satz genuegt (gleiches Muster wie kmain.c). */
        static char dep_paths[NEF_LOADER_MAX_IMPORTED_LIBRARIES][NEF_LIBRARY_PATH_MAX + 1u];
        static uint32_t dep_path_lens[NEF_LOADER_MAX_IMPORTED_LIBRARIES];
        uint32_t dep_count = 0u;
        int mrc = read_manifest_paths(buf, secs, hdr.section_count, dep_paths, dep_path_lens,
                                       NEF_LOADER_MAX_IMPORTED_LIBRARIES, &dep_count);
        if (mrc != NEF_LOAD_OK) {
            kfree(buf);
            return set_err(out_err, mrc);
        }

        static char resolving[NEF_LOADER_MAX_IMPORT_DEPTH][NEF_LIBRARY_PATH_MAX + 1u];
        static uint32_t resolving_lens[NEF_LOADER_MAX_IMPORT_DEPTH];
        uint32_t resolving_count = 0u;
        static uint32_t dep_cache_idx[NEF_LOADER_MAX_IMPORTED_LIBRARIES];

        int rrc = NEF_LOAD_OK;
        for (uint32_t i = 0; i < dep_count; ++i) {
            rrc = resolve_library(loader_pid, dep_paths[i], dep_path_lens[i], 1u,
                                   resolving, resolving_lens, &resolving_count,
                                   used_cache, &used_cache_count, &dep_cache_idx[i]);
            if (rrc != NEF_LOAD_OK) break;
        }
        if (rrc != NEF_LOAD_OK) {
            for (uint32_t i = 0; i < used_cache_count; ++i) release_cached_library(used_cache[i]);
            kfree(buf);
            return set_err(out_err, rrc);
        }

        /* Flacher, in MANIFEST-Reihenfolge aufsummierter Ordinalraum ueber
           dep_cache_idx[0..dep_count) - siehe nef_loader.h Dateikopf. */
        for (uint32_t i = 0; i < import_count; ++i) {
            uint32_t eo = (uint32_t)imports_sec.file_offset + i * NEF_IMPORT_ENTRY_SIZE;
            uint32_t ordinal = read_u32le(buf + eo);
            uint64_t iat_vaddr = read_u64le(buf + eo + 4u);

            uint32_t remaining = ordinal;
            int resolved = 0;
            for (uint32_t d = 0; d < dep_count; ++d) {
                uint32_t dcount = g_shared_libraries[dep_cache_idx[d]].export_count;
                if (remaining < dcount) {
                    exe_patch_iat[exe_patch_count] = (uint32_t)iat_vaddr;
                    exe_patch_target[exe_patch_count] =
                        g_shared_libraries[dep_cache_idx[d]].export_vaddr[remaining];
                    ++exe_patch_count;
                    resolved = 1;
                    break;
                }
                remaining -= dcount;
            }
            if (!resolved) {
                for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
                kfree(buf);
                return set_err(out_err, NEF_LOAD_ERR_IMPORT_UNRESOLVED);
            }
        }
    }

    for (uint32_t i = 0; i < hdr.extension_count; ++i) {
        uint64_t off = hdr.extension_dir_offset + (uint64_t)i * NEF_EXTENSION_ENTRY_SIZE;
        nef_extension_entry_t ext;
        nef_extension_entry_parse(buf + (uint32_t)off, &ext);
        /* Dieser Loader kennt (noch) KEINE Extension-Type-IDs (siehe
           nef.h: nur der RESERVED_NONE-Platzhalter existiert bisher) -
           unbekannt+required MUSS abgelehnt werden (siehe nef.h
           Kommentar zu nef_compat_resolve). */
        if (ext.required != 0u) {
            for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
            kfree(buf);
            return set_err(out_err, NEF_LOAD_ERR_EXTENSION);
        }
    }

    /* Signaturpruefung (Phase 5, siehe nef.h fuer die ehrliche Einordnung
       "symmetrische Dev-Signatur, keine PKI") - NUR erzwungen, wenn die
       Datei SELBST behauptet, signiert zu sein (NEF_FLAG_SIGNED). Dieser
       Kernel hat noch keine Mandatory-Signing-Policy (z.B. "nur
       signierte Programme duerfen aus /System laufen") - das waere eine
       eigene, hier bewusst nicht erfundene Entscheidung. */
    if ((hdr.format_flags & NEF_FLAG_SIGNED) != 0u) {
        if (nef_verify_signature(buf, file_size, &hdr, secs, hdr.section_count) != NEF_SIG_OK) {
            for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
            kfree(buf);
            return set_err(out_err, NEF_LOAD_ERR_SIGNATURE_INVALID);
        }
    }

    /* Capability-Manifest (Phase 5) - siehe nef_loader.h fuer das
       4-Byte-Format und das Confinement-Prinzip (loader_pid kann nur
       Rechte weitergeben, die es selbst hat). */
    uint32_t requested_caps = 0u;
    for (uint32_t i = 0; i < hdr.section_count; ++i) {
        if (secs[i].type != NEF_SECTION_CAPABILITIES || secs[i].file_size != 4u) continue;
        uint32_t off = (uint32_t)secs[i].file_offset;
        requested_caps = (uint32_t)buf[off] | ((uint32_t)buf[off + 1u] << 8) |
                          ((uint32_t)buf[off + 2u] << 16) | ((uint32_t)buf[off + 3u] << 24);
        break;
    }
    if (requested_caps != 0u && security_check(loader_pid, requested_caps) != 1) {
        for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
        kfree(buf);
        return set_err(out_err, NEF_LOAD_ERR_CAPABILITY_DENIED);
    }

    /* Gesamten Seitenbedarf (Executable-Sections + private, pro Prozess
       frisch zu allozierende Bibliotheks-Sections + Stack) VOR jeder
       Allokation abschaetzen (geteilte NEF_SEC_FLAG_SHARED-Seiten
       bereits benutzter Bibliotheken kosten KEINE neue Allokation - sie
       werden nur nachgemappt, siehe map_library_into_process()). Die
       EINMALIGEN Kosten einer gerade NEU in den Cache aufgenommenen
       Bibliothek (Cache-Miss) wurden bereits innerhalb resolve_library()
       alloziert, bevor dieser Check ueberhaupt laeuft - bewusst bounded
       durch NEF_LOADER_MAX_SHARED_PAGES * NEF_LOADER_MAX_SHARED_CACHE,
       keine unbegrenzte Umgehung dieses Budgets. */
    uint64_t needed_pages = 1u; /* Stack */
    uint64_t max_end = 0u;
    for (uint32_t i = 0; i < hdr.section_count; ++i) {
        if (secs[i].vaddr == 0u) continue;
        uint32_t pages32;
        if (vsize_to_pages32(secs[i].vsize, &pages32) != 0) {
            for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
            kfree(buf);
            return set_err(out_err, NEF_LOAD_ERR_IMAGE_TOO_LARGE);
        }
        uint64_t pages = pages32;
        needed_pages += pages;
        uint64_t end = secs[i].vaddr + pages * (uint64_t)PMM_PAGE_SIZE;
        if (end > max_end) max_end = end;
    }
    for (uint32_t u = 0; u < used_cache_count; ++u) {
        nef_shared_library_t *ue = &g_shared_libraries[used_cache[u]];
        for (uint32_t i = 0; i < ue->private_sec_count; ++i) {
            uint32_t pages32;
            if (vsize_to_pages32(ue->private_secs[i].vsize, &pages32) != 0) {
                for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
                kfree(buf);
                return set_err(out_err, NEF_LOAD_ERR_IMAGE_TOO_LARGE);
            }
            needed_pages += pages32;
        }
    }
    if (needed_pages > NEF_LOADER_MAX_PAGES) {
        for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
        kfree(buf);
        return set_err(out_err, NEF_LOAD_ERR_IMAGE_TOO_LARGE);
    }

    /* Echte Sicherheitspruefung, kein Dekorationscode: JEDES Paar von
       Sections, die am Ende in DENSELBEN Adressraum gemappt werden
       (Executable + alle benutzten Bibliotheken, geteilt wie privat),
       darf sich nicht ueberlappen - sonst wuerde das letzte Mapping ein
       frueheres stillschweigend ueberschreiben (siehe paging_map_page_
       into). */
    {
        /* static statt Stackvariable (4 KiB allein durch dieses Array -
           siehe nef_resolve_scratch_t-Kommentar, __chkstk_ms). */
        static nef_range_t ranges[NEF_LOADER_MAX_OVERLAP_RANGES];
        uint32_t range_count = 0u;
        int orc = add_section_ranges(secs, hdr.section_count, ranges, &range_count,
                                      NEF_LOADER_MAX_OVERLAP_RANGES);
        for (uint32_t u = 0; orc == NEF_LOAD_OK && u < used_cache_count; ++u) {
            orc = add_cached_library_ranges(used_cache[u], ranges, &range_count,
                                             NEF_LOADER_MAX_OVERLAP_RANGES);
        }
        if (orc != NEF_LOAD_OK) {
            for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
            kfree(buf);
            return set_err(out_err, orc);
        }
        if (ranges_overlap_any(ranges, range_count)) {
            for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
            kfree(buf);
            return set_err(out_err, NEF_LOAD_ERR_LIBRARY_OVERLAP);
        }
    }

    uint32_t dir_phys;
    if (paging_create_address_space(&dir_phys) != 0) {
        for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
        kfree(buf);
        return set_err(out_err, NEF_LOAD_ERR_ADDRESS_SPACE);
    }

    uint32_t pid = 0u;
    uint32_t slot = 0xFFFFFFFFu;
    int slot_claimed = 0;
    uint32_t stack_vaddr = 0u;
    uint32_t stack_top = 0u;

    int err = map_sections(dir_phys, buf, secs, hdr.section_count, out_proc, &max_end);
    for (uint32_t u = 0; err == NEF_LOAD_OK && u < used_cache_count; ++u) {
        err = map_library_into_process(dir_phys, used_cache[u], out_proc, &max_end);
    }
    if (err == NEF_LOAD_OK && import_count > 0u) {
        /* Importe des Executables aufloesen (bereits in exe_patch_*[]
           vorberechnet) - letzter Schritt, da die IAT-Zielseite jetzt
           garantiert gemappt ist. */
        for (uint32_t i = 0; i < exe_patch_count && err == NEF_LOAD_OK; ++i) {
            if (patch_iat_slot(dir_phys, exe_patch_iat[i], exe_patch_target[i]) != 0) {
                err = NEF_LOAD_ERR_IAT_PATCH;
                break;
            }
        }
    }

    if (err == NEF_LOAD_OK) {
        uint64_t aligned_end = (max_end + (uint64_t)PMM_PAGE_SIZE - 1u) &
                                ~((uint64_t)PMM_PAGE_SIZE - 1u);
        /* Eine Seite Luecke zwischen hoechster Section und Stack - rein
           kosmetisch (kein Guard-Page-Schutz, dieser Kernel hat kein
           Demand-Paging fuer einen Stack-Ueberlauf), aber verhindert,
           dass ein Image mit knapp passender vsize den Stack ueberlappt,
           falls eine kuenftige Phase vsize nicht mehr strikt
           seitenaufgerundet behandelt. */
        stack_vaddr = (uint32_t)(aligned_end + (uint64_t)PMM_PAGE_SIZE);
        uint32_t numa;
        uint32_t stack_page = pmm_alloc_page(&numa);
        if (stack_page == 0u) {
            err = NEF_LOAD_ERR_NO_MEMORY;
        } else {
            out_proc->pages[out_proc->page_count++] = stack_page;
            uint8_t *sdst = (uint8_t *)(uintptr_t)stack_page;
            for (uint32_t b = 0; b < PMM_PAGE_SIZE; ++b) sdst[b] = 0u;
            if (paging_map_page_into(dir_phys, stack_vaddr, stack_page,
                                      PAGING_PAGE_PRESENT | PAGING_PAGE_WRITE | PAGING_PAGE_USER) != 0) {
                err = NEF_LOAD_ERR_MAP;
            } else {
                stack_top = stack_vaddr + PMM_PAGE_SIZE - 16u;
            }
        }
    }

    if (err == NEF_LOAD_OK) {
        pid = process_create(0x4 /* PROCESS_FLAG_USERSPACE, siehe ring3.c/ushell_process.c */, dir_phys);
        if (pid == 0u) err = NEF_LOAD_ERR_PROCESS;
        else if (requested_caps != 0u) {
            /* loader_pid wurde oben bereits per security_check() als
               Obergrenze bestaetigt - security_grant() selbst kann
               theoretisch nur noch an einer vollen security.h-Tabelle
               scheitern (SECURITY_CAPACITY Slots), was bei einem gerade
               frisch erzeugten Prozess praktisch nicht vorkommt, aber
               trotzdem nicht stillschweigend ignoriert wird. */
            if (security_grant(pid, requested_caps) != 0) err = NEF_LOAD_ERR_CAPABILITY_DENIED;
        }
    }

    if (err == NEF_LOAD_OK) {
        uint32_t kstack_numa;
        uint32_t kstack_page = pmm_alloc_page(&kstack_numa);
        if (kstack_page == 0u) {
            err = NEF_LOAD_ERR_NO_MEMORY;
        } else {
            out_proc->pages[out_proc->page_count++] = kstack_page;
            uint8_t *kdst = (uint8_t *)(uintptr_t)kstack_page;
            for (uint32_t b = 0; b < PMM_PAGE_SIZE; ++b) kdst[b] = 0u;
            uint32_t kernel_stack_top = kstack_page + PMM_PAGE_SIZE - 16u;
            /* entry_point_ref ist per Konvention (siehe tools/nef/
               nef_main.c cmd_build) eine ABSOLUTE virtuelle Adresse
               innerhalb des neuen Adressraums, kein Dateioffset. */
            if (scheduler_claim_dynamic_user_slot((uint32_t)hdr.entry_point_ref, stack_top,
                                                   RING3_CODE_SELECTOR, RING3_DATA_SELECTOR,
                                                   -1, dir_phys, kernel_stack_top, &slot) != 0) {
                err = NEF_LOAD_ERR_SCHEDULER;
            } else {
                slot_claimed = 1;
            }
        }
    }

    kfree(buf);

    if (err != NEF_LOAD_OK) {
        if (slot_claimed) scheduler_release_dynamic_slot(slot);
        if (pid != 0u) { process_terminate(pid, 0xFFFFFFFFu); process_reap(pid); }
        for (uint32_t i = 0; i < out_proc->page_count; ++i) pmm_free_page(out_proc->pages[i]);
        out_proc->page_count = 0u;
        for (uint32_t j = 0; j < used_cache_count; ++j) release_cached_library(used_cache[j]);
        return set_err(out_err, err);
    }

    out_proc->pid = pid;
    out_proc->directory_phys = dir_phys;
    out_proc->scheduler_slot = slot;
    out_proc->stack_vaddr = stack_vaddr;
    for (uint32_t j = 0; j < used_cache_count; ++j) out_proc->shared_cache_slots[j] = used_cache[j];
    out_proc->shared_cache_count = used_cache_count;
    return set_err(out_err, NEF_LOAD_OK);
}

void nef_unload(nef_process_t *proc) {
    if (proc == 0 || proc->pid == 0u) return;

    for (uint32_t i = 0; i < proc->shared_cache_count; ++i) release_cached_library(proc->shared_cache_slots[i]);
    proc->shared_cache_count = 0u;

    process_terminate(proc->pid, 0u);
    process_reap(proc->pid);
    if (proc->scheduler_slot != 0xFFFFFFFFu) {
        scheduler_release_dynamic_slot(proc->scheduler_slot);
    }
    for (uint32_t i = 0; i < proc->page_count; ++i) pmm_free_page(proc->pages[i]);

    proc->pid = 0u;
    proc->directory_phys = 0u;
    proc->scheduler_slot = 0xFFFFFFFFu;
    proc->page_count = 0u;
}

/* ===================================================================== */
/* Selbsttest: echter Rundweg Datei->Laden->Spawnen->Pruefen->Abbauen.    */
/* ===================================================================== */

#define NEF_LOADER_SELFTEST_PATH "/nef_loader_selftest.bin"
#define NEF_LOADER_SELFTEST_NAME "nef_loader_selftest.bin"
#define NEF_LOADER_SELFTEST_VADDR 0x00500000u

#define NEF_LOADER_SELFTEST_LIB_PATH "/nef_loader_selftest_lib.bin"
#define NEF_LOADER_SELFTEST_LIB_NAME "nef_loader_selftest_lib.bin"
#define NEF_LOADER_SELFTEST_DYN_PATH "/nef_loader_selftest_dyn.bin"
#define NEF_LOADER_SELFTEST_DYN_NAME "nef_loader_selftest_dyn.bin"
#define NEF_LOADER_SELFTEST_LIB_VADDR 0x00600000u
#define NEF_LOADER_SELFTEST_DATA_VADDR 0x00501000u

static void write_u64le(uint8_t *buf, uint64_t v) {
    for (uint32_t i = 0; i < 8u; ++i) buf[i] = (uint8_t)(v >> (8u * i));
}
static void write_u32le(uint8_t *buf, uint32_t v) {
    for (uint32_t i = 0; i < 4u; ++i) buf[i] = (uint8_t)(v >> (8u * i));
}

/* 1 = ok, 0 = Fehlschlag (Aufrufkonvention passend zu nef_loader_self_
   test()s lokaler `ok`-Variable). Baut ECHT eine Bibliothek (1 Export)
   + ein Executable (1 Import darauf), schreibt beide auf NovaFS, laedt
   das Executable per nef_load_and_spawn() und prueft, dass die per
   IAT-Patching geschriebene Adresse tatsaechlich im Speicher des neuen
   Prozesses steht - kein reiner Formatcheck, sondern der volle Rundweg. */
static int nef_loader_self_test_dynlink(void) {
    static const uint8_t lib_payload[16] = {
        0x90u, 0x90u, 0x90u, 0x90u, 0xEBu, 0xFEu, 0x00u, 0x00u,
        0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };

    /* -- Bibliothek: CODE(0) + EXPORTS(1), Ordinal 0 = CODE-vaddr. -- */
    uint8_t lib_img[NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 2u + 16u + NEF_EXPORT_ENTRY_SIZE];
    for (uint32_t i = 0; i < sizeof(lib_img); ++i) lib_img[i] = 0u;

    nef_header_t lib_hdr;
    lib_hdr.version_major = NEF_VERSION_MAJOR_CURRENT;
    lib_hdr.version_minor = NEF_VERSION_MINOR_CURRENT;
    lib_hdr.header_size = NEF_HEADER_SIZE;
    lib_hdr.file_size = sizeof(lib_img);
    lib_hdr.format_flags = NEF_FLAG_DYNAMIC_LIBRARY;
    lib_hdr.target_arch = NEF_ARCH_X86_32;
    lib_hdr.abi_id = NEF_ABI_NOVA_NATIVE;
    lib_hdr.min_os_version = 0u;
    lib_hdr.entry_point_ref = 0u; /* Bibliotheken werden nicht selbst gestartet */
    lib_hdr.section_dir_offset = NEF_HEADER_SIZE;
    lib_hdr.section_count = 2u;
    lib_hdr.extension_dir_offset = NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 2u + 16u +
                                    NEF_EXPORT_ENTRY_SIZE;
    lib_hdr.extension_count = 0u;
    lib_hdr.manifest_ref = 0u;
    lib_hdr.signature_dir_ref = 0u;
    lib_hdr.integrity_ref = 0u;
    if (nef_header_serialize(&lib_hdr, lib_img, sizeof(lib_img)) != 0) return 0;

    nef_section_entry_t lib_code;
    lib_code.type = NEF_SECTION_CODE;
    lib_code.flags = NEF_SEC_FLAG_READ | NEF_SEC_FLAG_EXEC;
    lib_code.file_offset = NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 2u;
    lib_code.file_size = sizeof(lib_payload);
    lib_code.vaddr = NEF_LOADER_SELFTEST_LIB_VADDR;
    lib_code.vsize = sizeof(lib_payload);
    lib_code.alignment = 4096u;
    nef_section_entry_serialize(&lib_code, lib_img + NEF_HEADER_SIZE);
    for (uint32_t i = 0; i < sizeof(lib_payload); ++i) {
        lib_img[(uint32_t)lib_code.file_offset + i] = lib_payload[i];
    }

    nef_section_entry_t lib_exports;
    lib_exports.type = NEF_SECTION_EXPORTS;
    lib_exports.flags = NEF_SEC_FLAG_READ;
    lib_exports.file_offset = lib_code.file_offset + lib_code.file_size;
    lib_exports.file_size = NEF_EXPORT_ENTRY_SIZE;
    lib_exports.vaddr = 0u;
    lib_exports.vsize = NEF_EXPORT_ENTRY_SIZE;
    lib_exports.alignment = 1u;
    nef_section_entry_serialize(&lib_exports, lib_img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE);
    write_u64le(lib_img + (uint32_t)lib_exports.file_offset, (uint64_t)NEF_LOADER_SELFTEST_LIB_VADDR);

    /* -- Executable: CODE(0) + DATA(1, = IAT-Slot) + IMPORTS(2) +
       MANIFEST(3, = Bibliothekspfad). -- */
    uint8_t exe_img[NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 4u + 16u + 4u +
                     NEF_IMPORT_ENTRY_SIZE + NEF_LIBRARY_PATH_MAX];
    for (uint32_t i = 0; i < sizeof(exe_img); ++i) exe_img[i] = 0u;

    nef_header_t exe_hdr;
    exe_hdr.version_major = NEF_VERSION_MAJOR_CURRENT;
    exe_hdr.version_minor = NEF_VERSION_MINOR_CURRENT;
    exe_hdr.header_size = NEF_HEADER_SIZE;
    exe_hdr.file_size = sizeof(exe_img);
    exe_hdr.format_flags = NEF_FLAG_EXECUTABLE;
    exe_hdr.target_arch = NEF_ARCH_X86_32;
    exe_hdr.abi_id = NEF_ABI_NOVA_NATIVE;
    exe_hdr.min_os_version = 0u;
    exe_hdr.entry_point_ref = NEF_LOADER_SELFTEST_VADDR;
    exe_hdr.section_dir_offset = NEF_HEADER_SIZE;
    exe_hdr.section_count = 4u;
    exe_hdr.extension_dir_offset = NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 4u + 16u + 4u +
                                    NEF_IMPORT_ENTRY_SIZE + NEF_LIBRARY_PATH_MAX;
    exe_hdr.extension_count = 0u;
    exe_hdr.manifest_ref = 0u;
    exe_hdr.signature_dir_ref = 0u;
    exe_hdr.integrity_ref = 0u;
    if (nef_header_serialize(&exe_hdr, exe_img, sizeof(exe_img)) != 0) return 0;

    static const uint8_t exe_payload[16] = {
        0x90u, 0x90u, 0x90u, 0x90u, 0xEBu, 0xFEu, 0x00u, 0x00u,
        0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };

    nef_section_entry_t exe_code;
    exe_code.type = NEF_SECTION_CODE;
    exe_code.flags = NEF_SEC_FLAG_READ | NEF_SEC_FLAG_EXEC;
    exe_code.file_offset = NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 4u;
    exe_code.file_size = sizeof(exe_payload);
    exe_code.vaddr = NEF_LOADER_SELFTEST_VADDR;
    exe_code.vsize = sizeof(exe_payload);
    exe_code.alignment = 4096u;
    nef_section_entry_serialize(&exe_code, exe_img + NEF_HEADER_SIZE);
    for (uint32_t i = 0; i < sizeof(exe_payload); ++i) {
        exe_img[(uint32_t)exe_code.file_offset + i] = exe_payload[i];
    }

    nef_section_entry_t exe_data;
    exe_data.type = NEF_SECTION_DATA;
    exe_data.flags = NEF_SEC_FLAG_READ | NEF_SEC_FLAG_WRITE;
    exe_data.file_offset = exe_code.file_offset + exe_code.file_size;
    exe_data.file_size = 4u;
    exe_data.vaddr = NEF_LOADER_SELFTEST_DATA_VADDR;
    exe_data.vsize = 4u;
    exe_data.alignment = 4096u;
    nef_section_entry_serialize(&exe_data, exe_img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE);

    nef_section_entry_t exe_imports;
    exe_imports.type = NEF_SECTION_IMPORTS;
    exe_imports.flags = NEF_SEC_FLAG_READ;
    exe_imports.file_offset = exe_data.file_offset + exe_data.file_size;
    exe_imports.file_size = NEF_IMPORT_ENTRY_SIZE;
    exe_imports.vaddr = 0u;
    exe_imports.vsize = NEF_IMPORT_ENTRY_SIZE;
    exe_imports.alignment = 1u;
    nef_section_entry_serialize(&exe_imports, exe_img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 2u);
    {
        uint32_t eo = (uint32_t)exe_imports.file_offset;
        write_u32le(exe_img + eo, 0u); /* Ordinal 0 */
        write_u64le(exe_img + eo + 4u, (uint64_t)NEF_LOADER_SELFTEST_DATA_VADDR);
    }

    nef_section_entry_t exe_manifest;
    exe_manifest.type = NEF_SECTION_MANIFEST;
    exe_manifest.flags = NEF_SEC_FLAG_READ;
    exe_manifest.file_offset = exe_imports.file_offset + exe_imports.file_size;
    exe_manifest.file_size = NEF_LIBRARY_PATH_MAX;
    exe_manifest.vaddr = 0u;
    exe_manifest.vsize = NEF_LIBRARY_PATH_MAX;
    exe_manifest.alignment = 1u;
    nef_section_entry_serialize(&exe_manifest, exe_img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 3u);
    {
        uint32_t mo = (uint32_t)exe_manifest.file_offset;
        uint32_t lib_path_len = cstr_len(NEF_LOADER_SELFTEST_LIB_PATH);
        for (uint32_t i = 0; i < lib_path_len; ++i) {
            exe_img[mo + i] = (uint8_t)NEF_LOADER_SELFTEST_LIB_PATH[i];
        }
    }

    /* Beide Testdateien auf NovaFS schreiben. */
    uint32_t root_handle;
    if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) != 0) return 0;

    uint32_t lib_handle;
    uint32_t lib_name_len = cstr_len(NEF_LOADER_SELFTEST_LIB_NAME);
    if (vfsapi_create(1u, root_handle, NEF_LOADER_SELFTEST_LIB_NAME, lib_name_len,
                       NOVAFS_TYPE_FILE, &lib_handle) != 0 &&
        vfsapi_lookup(1u, root_handle, NEF_LOADER_SELFTEST_LIB_NAME, lib_name_len,
                      VFSAPI_LOOKUP_FLAG_WRITE, &lib_handle) != 0) {
        vfsapi_close(1u, root_handle);
        return 0;
    }
    uint32_t written = 0u;
    int lib_write_rc = vfsapi_write(1u, lib_handle, 0u, lib_img, sizeof(lib_img), &written);
    vfsapi_close(1u, lib_handle);
    if (lib_write_rc != 0 || written != sizeof(lib_img)) {
        vfsapi_close(1u, root_handle);
        return 0;
    }

    uint32_t dyn_handle;
    uint32_t dyn_name_len = cstr_len(NEF_LOADER_SELFTEST_DYN_NAME);
    if (vfsapi_create(1u, root_handle, NEF_LOADER_SELFTEST_DYN_NAME, dyn_name_len,
                       NOVAFS_TYPE_FILE, &dyn_handle) != 0 &&
        vfsapi_lookup(1u, root_handle, NEF_LOADER_SELFTEST_DYN_NAME, dyn_name_len,
                      VFSAPI_LOOKUP_FLAG_WRITE, &dyn_handle) != 0) {
        vfsapi_close(1u, root_handle);
        return 0;
    }
    written = 0u;
    int dyn_write_rc = vfsapi_write(1u, dyn_handle, 0u, exe_img, sizeof(exe_img), &written);
    vfsapi_close(1u, dyn_handle);
    vfsapi_close(1u, root_handle);
    if (dyn_write_rc != 0 || written != sizeof(exe_img)) return 0;

    nef_process_t proc;
    int err = 0;
    int verr = 0;
    int rc = nef_load_and_spawn(1u, NEF_LOADER_SELFTEST_DYN_PATH,
                                 cstr_len(NEF_LOADER_SELFTEST_DYN_PATH), &proc, &err, &verr);

    int ok = (rc == 0 && err == NEF_LOAD_OK && proc.pid != 0u);
    if (ok) {
        uint32_t kernel_dir = paging_kernel_directory_physical();
        paging_switch_address_space(proc.directory_phys);
        const uint8_t *iat = (const uint8_t *)(uintptr_t)NEF_LOADER_SELFTEST_DATA_VADDR;
        uint32_t resolved = (uint32_t)iat[0] | ((uint32_t)iat[1] << 8) |
                             ((uint32_t)iat[2] << 16) | ((uint32_t)iat[3] << 24);
        paging_switch_address_space(kernel_dir);
        if (resolved != NEF_LOADER_SELFTEST_LIB_VADDR) ok = 0;
    }
    if (proc.pid != 0u) nef_unload(&proc);

    if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) == 0) {
        vfsapi_delete(1u, root_handle, NEF_LOADER_SELFTEST_DYN_NAME, dyn_name_len);
        vfsapi_delete(1u, root_handle, NEF_LOADER_SELFTEST_LIB_NAME, lib_name_len);
        vfsapi_close(1u, root_handle);
    }

    return ok;
}

/* ===================================================================== */
/* Selbsttest (2026-11-28): Mehrfach-Import/Transitivitaet/echtes        */
/* Seiten-Teilen - siehe nef_loader.h Dateikopf.                         */
/* ===================================================================== */

#define NEF_LOADER_ML_LIBSHARED_PATH "/nef_loader_selftest_libshared.bin"
#define NEF_LOADER_ML_LIBSHARED_NAME "nef_loader_selftest_libshared.bin"
#define NEF_LOADER_ML_LIBSHARED_VADDR 0x00600000u

#define NEF_LOADER_ML_LIBDEP_PATH "/nef_loader_selftest_libdep.bin"
#define NEF_LOADER_ML_LIBDEP_NAME "nef_loader_selftest_libdep.bin"
#define NEF_LOADER_ML_LIBDEP_VADDR 0x00610000u

#define NEF_LOADER_ML_LIBMID_PATH "/nef_loader_selftest_libmid.bin"
#define NEF_LOADER_ML_LIBMID_NAME "nef_loader_selftest_libmid.bin"
#define NEF_LOADER_ML_LIBMID_CODE_VADDR 0x00620000u
#define NEF_LOADER_ML_LIBMID_DATA_VADDR 0x00621000u

#define NEF_LOADER_ML_EXEP_PATH "/nef_loader_selftest_exep.bin"
#define NEF_LOADER_ML_EXEP_NAME "nef_loader_selftest_exep.bin"
#define NEF_LOADER_ML_EXEQ_PATH "/nef_loader_selftest_exeq.bin"
#define NEF_LOADER_ML_EXEQ_NAME "nef_loader_selftest_exeq.bin"
#define NEF_LOADER_ML_EXER_PATH "/nef_loader_selftest_exer.bin"
#define NEF_LOADER_ML_EXER_NAME "nef_loader_selftest_exer.bin"
#define NEF_LOADER_ML_EXE_CODE_VADDR 0x00500000u
#define NEF_LOADER_ML_EXE_DATA_A_VADDR 0x00501000u
#define NEF_LOADER_ML_EXE_DATA_B_VADDR 0x00502000u

static const uint8_t nef_loader_ml_payload[16] = {
    0x90u, 0x90u, 0x90u, 0x90u, 0xEBu, 0xFEu, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
};

/* Blatt-Bibliothek: EINE CODE-Section (optional NEF_SEC_FLAG_SHARED) +
   EINE EXPORTS-Section (1 Eintrag = die eigene CODE-vaddr), KEINE
   eigenen Importe. */
/* add_signature (Phase 5, 2026-11-28): fuegt eine ECHT signierte
   SIGNATURES-Section hinzu (LETZTE Section per Konvention) - noetig,
   weil der Loader jetzt von JEDER per blossem Namen (automatisches
   Auffinden) referenzierten Bibliothek eine gueltige Signatur verlangt
   (siehe expand_library_path()/resolve_library()-Kommentare). KEIN
   Vortaeuschen: dieselbe nef_compute_signature()-Funktion wie beim
   echten "nef sign"-Host-Werkzeug, mit derselben kritischen Reihenfolge
   (Flag setzen + Header serialisieren VOR der Digest-Berechnung, siehe
   tools/nef/nef_main.c cmd_sign-Kommentar). */
static uint32_t nef_loader_ml_build_leaf_lib(uint8_t *img, uint32_t code_vaddr, int shared,
                                              int add_signature) {
    uint32_t off = 0u;
    nef_header_t h;
    h.version_major = NEF_VERSION_MAJOR_CURRENT;
    h.version_minor = NEF_VERSION_MINOR_CURRENT;
    h.header_size = NEF_HEADER_SIZE;
    h.format_flags = NEF_FLAG_DYNAMIC_LIBRARY;
    h.target_arch = NEF_ARCH_X86_32;
    h.abi_id = NEF_ABI_NOVA_NATIVE;
    h.min_os_version = 0u;
    h.entry_point_ref = 0u;
    h.section_dir_offset = NEF_HEADER_SIZE;
    h.section_count = add_signature ? 3u : 2u;
    h.extension_count = 0u;
    h.manifest_ref = 0u;
    h.signature_dir_ref = 0u;
    h.integrity_ref = 0u;

    off = NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * h.section_count;
    nef_section_entry_t code_sec;
    code_sec.type = NEF_SECTION_CODE;
    code_sec.flags = NEF_SEC_FLAG_READ | NEF_SEC_FLAG_EXEC | (shared ? NEF_SEC_FLAG_SHARED : 0u);
    code_sec.file_offset = off;
    code_sec.file_size = sizeof(nef_loader_ml_payload);
    code_sec.vaddr = code_vaddr;
    code_sec.vsize = sizeof(nef_loader_ml_payload);
    code_sec.alignment = 4096u;
    off += code_sec.file_size;

    nef_section_entry_t exports_sec;
    exports_sec.type = NEF_SECTION_EXPORTS;
    exports_sec.flags = NEF_SEC_FLAG_READ;
    exports_sec.file_offset = off;
    exports_sec.file_size = NEF_EXPORT_ENTRY_SIZE;
    exports_sec.vaddr = 0u;
    exports_sec.vsize = NEF_EXPORT_ENTRY_SIZE;
    exports_sec.alignment = 1u;
    off += exports_sec.file_size;

    nef_section_entry_t sig_sec;
    sig_sec.type = NEF_SECTION_SIGNATURES;
    sig_sec.flags = NEF_SEC_FLAG_READ;
    sig_sec.file_offset = off;
    sig_sec.file_size = NEF_SIGNATURE_DIGEST_SIZE;
    sig_sec.vaddr = 0u;
    sig_sec.vsize = NEF_SIGNATURE_DIGEST_SIZE;
    sig_sec.alignment = 1u;
    if (add_signature) off += sig_sec.file_size;

    if (add_signature) h.format_flags |= NEF_FLAG_SIGNED;
    h.file_size = off;
    h.extension_dir_offset = off;
    nef_header_serialize(&h, img, off);
    nef_section_entry_serialize(&code_sec, img + NEF_HEADER_SIZE);
    nef_section_entry_serialize(&exports_sec, img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE);
    for (uint32_t i = 0; i < sizeof(nef_loader_ml_payload); ++i) {
        img[(uint32_t)code_sec.file_offset + i] = nef_loader_ml_payload[i];
    }
    write_u64le(img + (uint32_t)exports_sec.file_offset, (uint64_t)code_vaddr);

    if (add_signature) {
        nef_section_entry_serialize(&sig_sec, img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 2u);
        uint8_t digest[NEF_SIGNATURE_DIGEST_SIZE];
        nef_compute_signature(img, (uint32_t)sig_sec.file_offset, digest);
        for (uint32_t i = 0; i < NEF_SIGNATURE_DIGEST_SIZE; ++i) {
            img[(uint32_t)sig_sec.file_offset + i] = digest[i];
        }
    }
    return off;
}

/* Bibliothek mit genau EINEM eigenen Import (Transitivitaet): CODE
   (SHARED) + DATA (4 Byte, NICHT geteilt - eigene private IAT-Zelle) +
   IMPORTS (1 Eintrag, Ordinal 0 -> data_vaddr) + MANIFEST (1 Pfad =
   dep_path) + EXPORTS (1 Eintrag = die eigene CODE-vaddr). */
static uint32_t nef_loader_ml_build_mid_lib(uint8_t *img, uint32_t code_vaddr, uint32_t data_vaddr,
                                             const char *dep_path) {
    uint32_t dep_path_len = cstr_len(dep_path);
    uint32_t off;
    nef_header_t h;
    h.version_major = NEF_VERSION_MAJOR_CURRENT;
    h.version_minor = NEF_VERSION_MINOR_CURRENT;
    h.header_size = NEF_HEADER_SIZE;
    h.format_flags = NEF_FLAG_DYNAMIC_LIBRARY;
    h.target_arch = NEF_ARCH_X86_32;
    h.abi_id = NEF_ABI_NOVA_NATIVE;
    h.min_os_version = 0u;
    h.entry_point_ref = 0u;
    h.section_dir_offset = NEF_HEADER_SIZE;
    h.section_count = 5u;
    h.extension_count = 0u;
    h.manifest_ref = 0u;
    h.signature_dir_ref = 0u;
    h.integrity_ref = 0u;

    off = NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 5u;

    nef_section_entry_t code_sec;
    code_sec.type = NEF_SECTION_CODE;
    code_sec.flags = NEF_SEC_FLAG_READ | NEF_SEC_FLAG_EXEC | NEF_SEC_FLAG_SHARED;
    code_sec.file_offset = off;
    code_sec.file_size = sizeof(nef_loader_ml_payload);
    code_sec.vaddr = code_vaddr;
    code_sec.vsize = sizeof(nef_loader_ml_payload);
    code_sec.alignment = 4096u;
    off += code_sec.file_size;

    nef_section_entry_t data_sec;
    data_sec.type = NEF_SECTION_DATA;
    data_sec.flags = NEF_SEC_FLAG_READ | NEF_SEC_FLAG_WRITE;
    data_sec.file_offset = off;
    data_sec.file_size = 4u;
    data_sec.vaddr = data_vaddr;
    data_sec.vsize = 4u;
    data_sec.alignment = 4096u;
    off += data_sec.file_size;

    nef_section_entry_t imports_sec;
    imports_sec.type = NEF_SECTION_IMPORTS;
    imports_sec.flags = NEF_SEC_FLAG_READ;
    imports_sec.file_offset = off;
    imports_sec.file_size = NEF_IMPORT_ENTRY_SIZE;
    imports_sec.vaddr = 0u;
    imports_sec.vsize = NEF_IMPORT_ENTRY_SIZE;
    imports_sec.alignment = 1u;
    off += imports_sec.file_size;

    nef_section_entry_t manifest_sec;
    manifest_sec.type = NEF_SECTION_MANIFEST;
    manifest_sec.flags = NEF_SEC_FLAG_READ;
    manifest_sec.file_offset = off;
    manifest_sec.file_size = NEF_LIBRARY_PATH_MAX;
    manifest_sec.vaddr = 0u;
    manifest_sec.vsize = NEF_LIBRARY_PATH_MAX;
    manifest_sec.alignment = 1u;
    off += manifest_sec.file_size;

    nef_section_entry_t exports_sec;
    exports_sec.type = NEF_SECTION_EXPORTS;
    exports_sec.flags = NEF_SEC_FLAG_READ;
    exports_sec.file_offset = off;
    exports_sec.file_size = NEF_EXPORT_ENTRY_SIZE;
    exports_sec.vaddr = 0u;
    exports_sec.vsize = NEF_EXPORT_ENTRY_SIZE;
    exports_sec.alignment = 1u;
    off += exports_sec.file_size;

    h.file_size = off;
    h.extension_dir_offset = off;
    nef_header_serialize(&h, img, off);
    nef_section_entry_serialize(&code_sec, img + NEF_HEADER_SIZE);
    nef_section_entry_serialize(&data_sec, img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE);
    nef_section_entry_serialize(&imports_sec, img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 2u);
    nef_section_entry_serialize(&manifest_sec, img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 3u);
    nef_section_entry_serialize(&exports_sec, img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 4u);

    for (uint32_t i = 0; i < sizeof(nef_loader_ml_payload); ++i) {
        img[(uint32_t)code_sec.file_offset + i] = nef_loader_ml_payload[i];
    }
    write_u32le(img + (uint32_t)imports_sec.file_offset, 0u);
    write_u64le(img + (uint32_t)imports_sec.file_offset + 4u, (uint64_t)data_vaddr);
    for (uint32_t i = 0; i < dep_path_len; ++i) {
        img[(uint32_t)manifest_sec.file_offset + i] = (uint8_t)dep_path[i];
    }
    write_u64le(img + (uint32_t)exports_sec.file_offset, (uint64_t)code_vaddr);
    return off;
}

/* Executable mit N (1 oder 2) direkten Bibliotheks-Importen: CODE + N
   DATA-Zellen (eigene IAT-Slots) + N IMPORTS-Eintraege (Ordinal i ->
   DATA-Zelle i) + MANIFEST (N Pfade). import_count==2 beweist
   Mehrfach-Import (ein Modul, zwei direkte Bibliotheken) in EINEM
   Zug mit der Transitivitaet von lib_paths[0] (siehe Aufrufer). */
static uint32_t nef_loader_ml_build_exe(uint8_t *img, uint32_t import_count,
                                         const char *lib_paths[]) {
    uint32_t off;
    nef_header_t h;
    h.version_major = NEF_VERSION_MAJOR_CURRENT;
    h.version_minor = NEF_VERSION_MINOR_CURRENT;
    h.header_size = NEF_HEADER_SIZE;
    h.format_flags = NEF_FLAG_EXECUTABLE;
    h.target_arch = NEF_ARCH_X86_32;
    h.abi_id = NEF_ABI_NOVA_NATIVE;
    h.min_os_version = 0u;
    h.entry_point_ref = NEF_LOADER_ML_EXE_CODE_VADDR;
    h.section_dir_offset = NEF_HEADER_SIZE;
    h.section_count = 3u + import_count; /* CODE + import_count*DATA + IMPORTS + MANIFEST */
    h.extension_count = 0u;
    h.manifest_ref = 0u;
    h.signature_dir_ref = 0u;
    h.integrity_ref = 0u;

    off = NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * (3u + import_count);

    nef_section_entry_t code_sec;
    code_sec.type = NEF_SECTION_CODE;
    code_sec.flags = NEF_SEC_FLAG_READ | NEF_SEC_FLAG_EXEC;
    code_sec.file_offset = off;
    code_sec.file_size = sizeof(nef_loader_ml_payload);
    code_sec.vaddr = NEF_LOADER_ML_EXE_CODE_VADDR;
    code_sec.vsize = sizeof(nef_loader_ml_payload);
    code_sec.alignment = 4096u;
    off += code_sec.file_size;

    nef_section_entry_t data_secs[2];
    uint32_t data_vaddrs[2] = { NEF_LOADER_ML_EXE_DATA_A_VADDR, NEF_LOADER_ML_EXE_DATA_B_VADDR };
    for (uint32_t i = 0; i < import_count; ++i) {
        data_secs[i].type = NEF_SECTION_DATA;
        data_secs[i].flags = NEF_SEC_FLAG_READ | NEF_SEC_FLAG_WRITE;
        data_secs[i].file_offset = off;
        data_secs[i].file_size = 4u;
        data_secs[i].vaddr = data_vaddrs[i];
        data_secs[i].vsize = 4u;
        data_secs[i].alignment = 4096u;
        off += data_secs[i].file_size;
    }

    nef_section_entry_t imports_sec;
    imports_sec.type = NEF_SECTION_IMPORTS;
    imports_sec.flags = NEF_SEC_FLAG_READ;
    imports_sec.file_offset = off;
    imports_sec.file_size = (uint64_t)import_count * NEF_IMPORT_ENTRY_SIZE;
    imports_sec.vaddr = 0u;
    imports_sec.vsize = imports_sec.file_size;
    imports_sec.alignment = 1u;
    off += (uint32_t)imports_sec.file_size;

    nef_section_entry_t manifest_sec;
    manifest_sec.type = NEF_SECTION_MANIFEST;
    manifest_sec.flags = NEF_SEC_FLAG_READ;
    manifest_sec.file_offset = off;
    manifest_sec.file_size = (uint64_t)import_count * NEF_LIBRARY_PATH_MAX;
    manifest_sec.vaddr = 0u;
    manifest_sec.vsize = manifest_sec.file_size;
    manifest_sec.alignment = 1u;
    off += (uint32_t)manifest_sec.file_size;

    h.file_size = off;
    h.extension_dir_offset = off;
    nef_header_serialize(&h, img, off);
    nef_section_entry_serialize(&code_sec, img + NEF_HEADER_SIZE);
    for (uint32_t i = 0; i < import_count; ++i) {
        nef_section_entry_serialize(&data_secs[i], img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * (1u + i));
    }
    nef_section_entry_serialize(&imports_sec,
                                 img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * (1u + import_count));
    nef_section_entry_serialize(&manifest_sec,
                                 img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * (2u + import_count));

    for (uint32_t i = 0; i < sizeof(nef_loader_ml_payload); ++i) {
        img[(uint32_t)code_sec.file_offset + i] = nef_loader_ml_payload[i];
    }
    for (uint32_t i = 0; i < import_count; ++i) {
        uint32_t eo = (uint32_t)imports_sec.file_offset + i * NEF_IMPORT_ENTRY_SIZE;
        write_u32le(img + eo, i); /* Ordinal i - flacher Ordinalraum ueber die MANIFEST-Reihenfolge */
        write_u64le(img + eo + 4u, (uint64_t)data_vaddrs[i]);
        uint32_t mo = (uint32_t)manifest_sec.file_offset + i * NEF_LIBRARY_PATH_MAX;
        uint32_t plen = cstr_len(lib_paths[i]);
        for (uint32_t j = 0; j < plen; ++j) img[mo + j] = (uint8_t)lib_paths[i][j];
    }
    return off;
}

static int nef_loader_ml_write_file(uint32_t root_handle, const char *name, uint32_t name_len,
                                     const uint8_t *img, uint32_t len) {
    uint32_t handle;
    if (vfsapi_create(1u, root_handle, name, name_len, NOVAFS_TYPE_FILE, &handle) != 0 &&
        vfsapi_lookup(1u, root_handle, name, name_len, VFSAPI_LOOKUP_FLAG_WRITE, &handle) != 0) {
        return -1;
    }
    uint32_t written = 0u;
    int rc = vfsapi_write(1u, handle, 0u, img, len, &written);
    vfsapi_close(1u, handle);
    return (rc == 0 && written == len) ? 0 : -1;
}

static void nef_loader_ml_cleanup(uint32_t root_handle) {
    vfsapi_delete(1u, root_handle, NEF_LOADER_ML_EXEP_NAME, cstr_len(NEF_LOADER_ML_EXEP_NAME));
    vfsapi_delete(1u, root_handle, NEF_LOADER_ML_EXEQ_NAME, cstr_len(NEF_LOADER_ML_EXEQ_NAME));
    vfsapi_delete(1u, root_handle, NEF_LOADER_ML_EXER_NAME, cstr_len(NEF_LOADER_ML_EXER_NAME));
    vfsapi_delete(1u, root_handle, NEF_LOADER_ML_LIBMID_NAME, cstr_len(NEF_LOADER_ML_LIBMID_NAME));
    vfsapi_delete(1u, root_handle, NEF_LOADER_ML_LIBDEP_NAME, cstr_len(NEF_LOADER_ML_LIBDEP_NAME));
    vfsapi_delete(1u, root_handle, NEF_LOADER_ML_LIBSHARED_NAME, cstr_len(NEF_LOADER_ML_LIBSHARED_NAME));
}

/* 1 = ok, 0 = Fehlschlag. Beweist in EINEM Rundweg:
   (a) echtes Seiten-Teilen: ExeP und ExeQ importieren BEIDE dieselbe
       Bibliothek (LibShared) - die physische Seite hinter deren
       CODE-vaddr MUSS in BEIDEN Prozess-Adressraeumen IDENTISCH sein.
   (b) Mehrfach-Import UND Transitivitaet in einem Modul: ExeR
       importiert DIREKT LibMid UND LibShared (2 MANIFEST-Eintraege);
       LibMid importiert SELBST wieder LibDep (Transitivitaet) - beide
       IAT-Patches (ExeRs eigene UND LibMids eigene) muessen stimmen. */
static int nef_loader_self_test_multilib(void) {
    /* static statt Stackvariable (__chkstk_ms, siehe nef_resolve_
       scratch_t-Kommentar weiter oben) UND - wichtiger - damit jeder
       Puffer bei Programmstart garantiert nullinitialisiert ist: ein
       Pfad ist meist kuerzer als sein 64-Byte-MANIFEST-Slot, die
       restlichen Bytes MUESSEN 0 sein (read_manifest_paths() sucht den
       NUL-Terminator), sonst wuerde echter Stack-Muell als Pfad-Suffix
       gelesen (genau der Bug, der den ersten Boot-Testlauf dieser
       Aenderung mit einer Kernel-Exception abstuerzen liess - cr2 zeigte
       woertlich Bytes aus einem benachbarten Pfadstring). */
    static uint8_t libshared_img[256];
    uint32_t libshared_len = nef_loader_ml_build_leaf_lib(libshared_img, NEF_LOADER_ML_LIBSHARED_VADDR, 1, 0);
    static uint8_t libdep_img[256];
    uint32_t libdep_len = nef_loader_ml_build_leaf_lib(libdep_img, NEF_LOADER_ML_LIBDEP_VADDR, 1, 0);
    static uint8_t libmid_img[512]; /* 96 Header + 5*48 Verzeichnis + 16+4+12+64+8 Payload = 440 */
    uint32_t libmid_len = nef_loader_ml_build_mid_lib(libmid_img, NEF_LOADER_ML_LIBMID_CODE_VADDR,
                                                       NEF_LOADER_ML_LIBMID_DATA_VADDR,
                                                       NEF_LOADER_ML_LIBDEP_PATH);

    const char *libshared_only[1] = { NEF_LOADER_ML_LIBSHARED_PATH };
    static uint8_t exep_img[512]; /* 96 Header + 4*48 Verzeichnis + 16+4+12+64 Payload = 384 */
    uint32_t exep_len = nef_loader_ml_build_exe(exep_img, 1u, libshared_only);
    static uint8_t exeq_img[512];
    uint32_t exeq_len = nef_loader_ml_build_exe(exeq_img, 1u, libshared_only);

    const char *libmid_then_shared[2] = { NEF_LOADER_ML_LIBMID_PATH, NEF_LOADER_ML_LIBSHARED_PATH };
    static uint8_t exer_img[640]; /* 96 Header + 5*48 Verzeichnis + 16+8+24+128 Payload = 512 */
    uint32_t exer_len = nef_loader_ml_build_exe(exer_img, 2u, libmid_then_shared);

    uint32_t root_handle;
    if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) != 0) return 0;

    int write_ok =
        nef_loader_ml_write_file(root_handle, NEF_LOADER_ML_LIBSHARED_NAME,
                                  cstr_len(NEF_LOADER_ML_LIBSHARED_NAME), libshared_img, libshared_len) == 0 &&
        nef_loader_ml_write_file(root_handle, NEF_LOADER_ML_LIBDEP_NAME,
                                  cstr_len(NEF_LOADER_ML_LIBDEP_NAME), libdep_img, libdep_len) == 0 &&
        nef_loader_ml_write_file(root_handle, NEF_LOADER_ML_LIBMID_NAME,
                                  cstr_len(NEF_LOADER_ML_LIBMID_NAME), libmid_img, libmid_len) == 0 &&
        nef_loader_ml_write_file(root_handle, NEF_LOADER_ML_EXEP_NAME,
                                  cstr_len(NEF_LOADER_ML_EXEP_NAME), exep_img, exep_len) == 0 &&
        nef_loader_ml_write_file(root_handle, NEF_LOADER_ML_EXEQ_NAME,
                                  cstr_len(NEF_LOADER_ML_EXEQ_NAME), exeq_img, exeq_len) == 0 &&
        nef_loader_ml_write_file(root_handle, NEF_LOADER_ML_EXER_NAME,
                                  cstr_len(NEF_LOADER_ML_EXER_NAME), exer_img, exer_len) == 0;
    vfsapi_close(1u, root_handle);
    if (!write_ok) {
        if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) == 0) {
            nef_loader_ml_cleanup(root_handle);
            vfsapi_close(1u, root_handle);
        }
        return 0;
    }

    int ok = 1;
    nef_process_t proc_p = {0}, proc_q = {0}, proc_r = {0};
    int err = 0, verr = 0;

    if (nef_load_and_spawn(1u, NEF_LOADER_ML_EXEP_PATH, cstr_len(NEF_LOADER_ML_EXEP_PATH),
                            &proc_p, &err, &verr) != 0 || proc_p.pid == 0u) ok = 0;
    if (ok && (nef_load_and_spawn(1u, NEF_LOADER_ML_EXEQ_PATH, cstr_len(NEF_LOADER_ML_EXEQ_PATH),
                                   &proc_q, &err, &verr) != 0 || proc_q.pid == 0u)) ok = 0;
    if (ok) {
        /* (a) echtes Seiten-Teilen: dieselbe physische Seite hinter
           LibShareds CODE-vaddr in BEIDEN, unabhaengigen Adressraeumen -
           UND ein zweiter Cache-Treffer darf KEINE zweite physische
           Seite alloziert haben (genau 1 Referenz mehr, kein neuer
           Frame). */
        uint32_t phys_p = 0u, phys_q = 0u, flags_p = 0u, flags_q = 0u;
        if (paging_query_page_in(proc_p.directory_phys, NEF_LOADER_ML_LIBSHARED_VADDR,
                                  &phys_p, &flags_p) != 0) ok = 0;
        if (ok && paging_query_page_in(proc_q.directory_phys, NEF_LOADER_ML_LIBSHARED_VADDR,
                                        &phys_q, &flags_q) != 0) ok = 0;
        if (ok && (phys_p == 0u || phys_p != phys_q)) ok = 0;
        if (ok && proc_q.shared_cache_count != 1u) ok = 0;
        if (ok && proc_q.shared_cache_slots[0] >= NEF_LOADER_MAX_SHARED_CACHE) ok = 0;
        if (ok && g_shared_libraries[proc_q.shared_cache_slots[0]].refcount < 2u) ok = 0;
    }
    if (proc_p.pid != 0u) nef_unload(&proc_p);
    if (proc_q.pid != 0u) nef_unload(&proc_q);

    if (ok && (nef_load_and_spawn(1u, NEF_LOADER_ML_EXER_PATH, cstr_len(NEF_LOADER_ML_EXER_PATH),
                                   &proc_r, &err, &verr) != 0 || proc_r.pid == 0u)) ok = 0;
    if (ok) {
        /* (b) Mehrfach-Import+Transitivitaet: ExeRs eigene IAT-Zellen
           muessen auf LibMid (ordinal 0) bzw. LibShared (ordinal 1)
           zeigen, UND LibMids EIGENE (transitiv aufgeloeste) IAT-Zelle
           muss auf LibDep zeigen - alles im SELBEN Adressraum von ExeR
           tatsaechlich nachpruefbar. */
        uint32_t kernel_dir = paging_kernel_directory_physical();
        paging_switch_address_space(proc_r.directory_phys);
        const uint8_t *a = (const uint8_t *)(uintptr_t)NEF_LOADER_ML_EXE_DATA_A_VADDR;
        const uint8_t *b = (const uint8_t *)(uintptr_t)NEF_LOADER_ML_EXE_DATA_B_VADDR;
        const uint8_t *mid_iat = (const uint8_t *)(uintptr_t)NEF_LOADER_ML_LIBMID_DATA_VADDR;
        uint32_t resolved_a = read_u32le(a);
        uint32_t resolved_b = read_u32le(b);
        uint32_t resolved_mid = read_u32le(mid_iat);
        paging_switch_address_space(kernel_dir);
        if (resolved_a != NEF_LOADER_ML_LIBMID_CODE_VADDR) ok = 0;
        if (resolved_b != NEF_LOADER_ML_LIBSHARED_VADDR) ok = 0;
        if (resolved_mid != NEF_LOADER_ML_LIBDEP_VADDR) ok = 0;
        /* 3, nicht 2: used_cache[]/shared_cache_slots[] dedupliziert ueber
           den GESAMTEN Aufruf (direkt UND transitiv erreichte
           Bibliotheken, siehe resolve_library()-Kommentar) - ExeR
           importiert DIREKT LibMid+LibShared (2), LibMid importiert
           SELBST wieder LibDep (Transitivitaet, 3. Referenz). Jede der
           drei MUSS beim nef_unload() einzeln dekrementiert werden. */
        if (ok && proc_r.shared_cache_count != 3u) ok = 0;
    }
    if (proc_r.pid != 0u) nef_unload(&proc_r);

    if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) == 0) {
        nef_loader_ml_cleanup(root_handle);
        vfsapi_close(1u, root_handle);
    }
    return ok;
}

/* ===================================================================== */
/* Selbsttest (2026-11-28): automatisches Bibliotheks-Auffinden - siehe  */
/* nef_loader.h NEF_LOADER_STDLIB_DIR.                                   */
/* ===================================================================== */

#define NEF_LOADER_DISCO_LIB_NAME "DiscoTest"
#define NEF_LOADER_DISCO_LIB_FILE "DiscoTest.nlm"
#define NEF_LOADER_DISCO_LIB_VADDR 0x00630000u
#define NEF_LOADER_DISCO_EXE_PATH "/nef_loader_selftest_discoexe.bin"
#define NEF_LOADER_DISCO_EXE_NAME "nef_loader_selftest_discoexe.bin"

/* Negativ-Probe (Phase 5, 2026-11-28): eine UNSIGNIERTE Bibliothek unter
   demselben Standardverzeichnis, per blossem Namen referenziert, MUSS
   der Loader zuverlaessig ABLEHNEN (NEF_LOAD_ERR_LIBRARY_UNSIGNED) -
   sonst waere die Signaturpflicht nur Dekoration. */
#define NEF_LOADER_UNSIGNED_LIB_NAME "UnsignedTest"
#define NEF_LOADER_UNSIGNED_LIB_FILE "UnsignedTest.nlm"
#define NEF_LOADER_UNSIGNED_LIB_VADDR 0x00640000u
#define NEF_LOADER_UNSIGNED_EXE_PATH "/nef_loader_selftest_unsignedexe.bin"
#define NEF_LOADER_UNSIGNED_EXE_NAME "nef_loader_selftest_unsignedexe.bin"

int nef_loader_self_test_stdlib_discovery(void) {
    if (nef_loader_ensure_stdlib_directory() != 0) return -1;

    static uint8_t lib_img[320]; /* 96 Header + 3*48 Verzeichnis + 16+8+32 Payload = 296, siehe add_signature */
    uint32_t lib_len = nef_loader_ml_build_leaf_lib(lib_img, NEF_LOADER_DISCO_LIB_VADDR, 1, 1);

    /* Echte Installation unter dem Standardverzeichnis - KEIN simulierter
       Dateisystemeintrag, dieselbe vfsapi.h-Schreibpipeline wie jede
       andere NovaFS-Datei. */
    uint32_t novalang_dir_handle;
    if (vfsapi_lookup(1u, 0u, NEF_LOADER_STDLIB_DIR, cstr_len(NEF_LOADER_STDLIB_DIR),
                       VFSAPI_LOOKUP_FLAG_WRITE, &novalang_dir_handle) != 0) return -1;

    int write_ok = nef_loader_ml_write_file(novalang_dir_handle, NEF_LOADER_DISCO_LIB_FILE,
                                             cstr_len(NEF_LOADER_DISCO_LIB_FILE), lib_img, lib_len) == 0;
    vfsapi_close(1u, novalang_dir_handle);
    if (!write_ok) return -1;

    /* Executable, dessen MANIFEST-Eintrag NUR der blosse Name ist (kein
       '/', keine ".nlm"-Endung) - genau das, was ein Entwickler ohne
       absoluten Pfad schreiben wuerde. */
    const char *disco_name_only[1] = { NEF_LOADER_DISCO_LIB_NAME };
    static uint8_t exe_img[512];
    uint32_t exe_len = nef_loader_ml_build_exe(exe_img, 1u, disco_name_only);

    uint32_t root_handle;
    if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) != 0) return -1;
    write_ok = nef_loader_ml_write_file(root_handle, NEF_LOADER_DISCO_EXE_NAME,
                                         cstr_len(NEF_LOADER_DISCO_EXE_NAME), exe_img, exe_len) == 0;
    vfsapi_close(1u, root_handle);
    if (!write_ok) {
        if (vfsapi_lookup(1u, 0u, NEF_LOADER_STDLIB_DIR, cstr_len(NEF_LOADER_STDLIB_DIR),
                           VFSAPI_LOOKUP_FLAG_WRITE, &novalang_dir_handle) == 0) {
            vfsapi_delete(1u, novalang_dir_handle, NEF_LOADER_DISCO_LIB_FILE,
                          cstr_len(NEF_LOADER_DISCO_LIB_FILE));
            vfsapi_close(1u, novalang_dir_handle);
        }
        return -1;
    }

    nef_process_t proc = {0};
    int err = 0, verr = 0;
    int ok = (nef_load_and_spawn(1u, NEF_LOADER_DISCO_EXE_PATH, cstr_len(NEF_LOADER_DISCO_EXE_PATH),
                                  &proc, &err, &verr) == 0 && proc.pid != 0u);
    if (ok) {
        uint32_t kernel_dir = paging_kernel_directory_physical();
        paging_switch_address_space(proc.directory_phys);
        const uint8_t *iat = (const uint8_t *)(uintptr_t)NEF_LOADER_ML_EXE_DATA_A_VADDR;
        uint32_t resolved = read_u32le(iat);
        paging_switch_address_space(kernel_dir);
        if (resolved != NEF_LOADER_DISCO_LIB_VADDR) ok = 0;
    }
    if (proc.pid != 0u) nef_unload(&proc);

    if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) == 0) {
        vfsapi_delete(1u, root_handle, NEF_LOADER_DISCO_EXE_NAME, cstr_len(NEF_LOADER_DISCO_EXE_NAME));
        vfsapi_close(1u, root_handle);
    }

    /* Negativ-Probe: dieselbe Installations-/Auffindungs-Pipeline, aber
       OHNE add_signature - muss zuverlaessig scheitern. */
    if (ok) {
        static uint8_t unsigned_lib_img[256];
        uint32_t unsigned_lib_len = nef_loader_ml_build_leaf_lib(unsigned_lib_img,
                                                                   NEF_LOADER_UNSIGNED_LIB_VADDR, 1, 0);
        if (vfsapi_lookup(1u, 0u, NEF_LOADER_STDLIB_DIR, cstr_len(NEF_LOADER_STDLIB_DIR),
                           VFSAPI_LOOKUP_FLAG_WRITE, &novalang_dir_handle) != 0) {
            ok = 0;
        } else {
            int uwrite_ok = nef_loader_ml_write_file(novalang_dir_handle, NEF_LOADER_UNSIGNED_LIB_FILE,
                                                      cstr_len(NEF_LOADER_UNSIGNED_LIB_FILE),
                                                      unsigned_lib_img, unsigned_lib_len) == 0;
            vfsapi_close(1u, novalang_dir_handle);
            if (!uwrite_ok) ok = 0;
        }

        if (ok) {
            const char *unsigned_name_only[1] = { NEF_LOADER_UNSIGNED_LIB_NAME };
            static uint8_t unsigned_exe_img[512];
            uint32_t unsigned_exe_len = nef_loader_ml_build_exe(unsigned_exe_img, 1u, unsigned_name_only);
            if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) != 0) {
                ok = 0;
            } else {
                int ewrite_ok = nef_loader_ml_write_file(root_handle, NEF_LOADER_UNSIGNED_EXE_NAME,
                                                          cstr_len(NEF_LOADER_UNSIGNED_EXE_NAME),
                                                          unsigned_exe_img, unsigned_exe_len) == 0;
                vfsapi_close(1u, root_handle);
                if (!ewrite_ok) ok = 0;
            }
        }

        if (ok) {
            nef_process_t uproc = {0};
            int uerr = 0, uverr = 0;
            int urc = nef_load_and_spawn(1u, NEF_LOADER_UNSIGNED_EXE_PATH,
                                          cstr_len(NEF_LOADER_UNSIGNED_EXE_PATH), &uproc, &uerr, &uverr);
            /* MUSS fehlschlagen, UND zwar explizit mit NEF_LOAD_ERR_
               LIBRARY_UNSIGNED - jeder andere Fehlercode (z.B. ein Open-
               Fehler) waere eine andere, unbeabsichtigte Ursache und
               wuerde die Pruefung nicht wirklich beweisen. */
            if (urc == 0 || uerr != NEF_LOAD_ERR_LIBRARY_UNSIGNED) ok = 0;
            if (uproc.pid != 0u) nef_unload(&uproc);
        }

        if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) == 0) {
            vfsapi_delete(1u, root_handle, NEF_LOADER_UNSIGNED_EXE_NAME,
                          cstr_len(NEF_LOADER_UNSIGNED_EXE_NAME));
            vfsapi_close(1u, root_handle);
        }
        if (vfsapi_lookup(1u, 0u, NEF_LOADER_STDLIB_DIR, cstr_len(NEF_LOADER_STDLIB_DIR),
                           VFSAPI_LOOKUP_FLAG_WRITE, &novalang_dir_handle) == 0) {
            vfsapi_delete(1u, novalang_dir_handle, NEF_LOADER_UNSIGNED_LIB_FILE,
                          cstr_len(NEF_LOADER_UNSIGNED_LIB_FILE));
            vfsapi_close(1u, novalang_dir_handle);
        }
    }

    /* Aufraeumen: NUR die Testdateien (die eigene Testbibliothek im
       Standardverzeichnis) - das Standardverzeichnis SELBST bleibt
       bestehen, es ist dauerhafte Infrastruktur, kein Testartefakt. */
    if (vfsapi_lookup(1u, 0u, NEF_LOADER_STDLIB_DIR, cstr_len(NEF_LOADER_STDLIB_DIR),
                       VFSAPI_LOOKUP_FLAG_WRITE, &novalang_dir_handle) == 0) {
        vfsapi_delete(1u, novalang_dir_handle, NEF_LOADER_DISCO_LIB_FILE,
                      cstr_len(NEF_LOADER_DISCO_LIB_FILE));
        vfsapi_close(1u, novalang_dir_handle);
    }

    return ok ? 0 : -1;
}

int nef_loader_self_test(void) {
    /* 3 Sections: CODE (ausgefuehrt/geprueft), CAPABILITIES (4 Byte -
       fordert SECURITY_CAP_FS_READ, das PID 1 als Kernel besitzt),
       SIGNATURES (32 Byte, als LETZTE Section - deckt per Konvention
       alles Vorherige inkl. CAPABILITIES ab). Prueft damit Phase 4
       (Mapping/Scheduler) UND Phase 5 (Signatur+Capability-Gate) in
       einem echten Rundweg. */
    uint8_t img[NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 3u + 16u + 4u +
                NEF_SIGNATURE_DIGEST_SIZE];
    for (uint32_t i = 0; i < sizeof(img); ++i) img[i] = 0u;

    static const uint8_t payload[16] = {
        0x90u, 0x90u, 0x90u, 0x90u, 0xEBu, 0xFEu, 0x00u, 0x00u,
        0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u
    };

    nef_header_t hdr;
    hdr.version_major = NEF_VERSION_MAJOR_CURRENT;
    hdr.version_minor = NEF_VERSION_MINOR_CURRENT;
    hdr.header_size = NEF_HEADER_SIZE;
    hdr.file_size = sizeof(img);
    hdr.format_flags = NEF_FLAG_EXECUTABLE | NEF_FLAG_SIGNED;
    hdr.target_arch = NEF_ARCH_X86_32;
    hdr.abi_id = NEF_ABI_NOVA_NATIVE;
    hdr.min_os_version = 0u;
    hdr.entry_point_ref = NEF_LOADER_SELFTEST_VADDR;
    hdr.section_dir_offset = NEF_HEADER_SIZE;
    hdr.section_count = 3u;
    hdr.extension_dir_offset = NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 3u + 16u + 4u +
                                NEF_SIGNATURE_DIGEST_SIZE;
    hdr.extension_count = 0u;
    hdr.manifest_ref = 0u;
    hdr.signature_dir_ref = 0u;
    hdr.integrity_ref = 0u;
    if (nef_header_serialize(&hdr, img, sizeof(img)) != 0) return -1;

    nef_section_entry_t code_sec;
    code_sec.type = NEF_SECTION_CODE;
    code_sec.flags = NEF_SEC_FLAG_READ | NEF_SEC_FLAG_EXEC;
    code_sec.file_offset = NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 3u;
    code_sec.file_size = sizeof(payload);
    code_sec.vaddr = NEF_LOADER_SELFTEST_VADDR;
    code_sec.vsize = sizeof(payload);
    code_sec.alignment = 4096u;
    nef_section_entry_serialize(&code_sec, img + NEF_HEADER_SIZE);
    for (uint32_t i = 0; i < sizeof(payload); ++i) {
        img[(uint32_t)code_sec.file_offset + i] = payload[i];
    }

    nef_section_entry_t cap_sec;
    cap_sec.type = NEF_SECTION_CAPABILITIES;
    cap_sec.flags = NEF_SEC_FLAG_READ;
    cap_sec.file_offset = code_sec.file_offset + code_sec.file_size;
    cap_sec.file_size = 4u;
    cap_sec.vaddr = 0u;
    cap_sec.vsize = 4u;
    cap_sec.alignment = 1u;
    nef_section_entry_serialize(&cap_sec, img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE);
    {
        uint32_t off = (uint32_t)cap_sec.file_offset;
        img[off] = (uint8_t)(SECURITY_CAP_FS_READ & 0xFFu);
        img[off + 1u] = (uint8_t)((SECURITY_CAP_FS_READ >> 8) & 0xFFu);
        img[off + 2u] = (uint8_t)((SECURITY_CAP_FS_READ >> 16) & 0xFFu);
        img[off + 3u] = (uint8_t)((SECURITY_CAP_FS_READ >> 24) & 0xFFu);
    }

    nef_section_entry_t sig_sec;
    sig_sec.type = NEF_SECTION_SIGNATURES;
    sig_sec.flags = NEF_SEC_FLAG_READ;
    sig_sec.file_offset = cap_sec.file_offset + cap_sec.file_size;
    sig_sec.file_size = NEF_SIGNATURE_DIGEST_SIZE;
    sig_sec.vaddr = 0u;
    sig_sec.vsize = NEF_SIGNATURE_DIGEST_SIZE;
    sig_sec.alignment = 1u;
    nef_section_entry_serialize(&sig_sec, img + NEF_HEADER_SIZE + NEF_SECTION_ENTRY_SIZE * 2u);

    uint8_t digest[NEF_SIGNATURE_DIGEST_SIZE];
    nef_compute_signature(img, (uint32_t)sig_sec.file_offset, digest);
    for (uint32_t i = 0; i < NEF_SIGNATURE_DIGEST_SIZE; ++i) {
        img[(uint32_t)sig_sec.file_offset + i] = digest[i];
    }

    /* Testdatei unter NovaFS-Wurzel anlegen (PID 1 = Kernel, hat
       SECURITY_KERNEL_CAPS inkl. FS_SYSTEM_WRITE, siehe security.h). */
    uint32_t root_handle;
    if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) != 0) return -1;

    uint32_t file_handle;
    uint32_t name_len = cstr_len(NEF_LOADER_SELFTEST_NAME);
    int create_rc = vfsapi_create(1u, root_handle, NEF_LOADER_SELFTEST_NAME, name_len,
                                   NOVAFS_TYPE_FILE, &file_handle);
    if (create_rc != 0) {
        /* Von einem fruehen, abgebrochenen Lauf uebrig geblieben -
           existierende Testdatei per Lookup (mit Schreibrecht) oeffnen
           statt den Selbsttest daran scheitern zu lassen. */
        if (vfsapi_lookup(1u, root_handle, NEF_LOADER_SELFTEST_NAME, name_len,
                           VFSAPI_LOOKUP_FLAG_WRITE, &file_handle) != 0) {
            vfsapi_close(1u, root_handle);
            return -1;
        }
    }

    /* 1) Negativtest: EIN verfaelschtes Digest-Byte MUSS den Load
       zuverlaessig mit NEF_LOAD_ERR_SIGNATURE_INVALID ablehnen - sonst
       waere die Signaturpruefung nur Dekoration. */
    {
        uint8_t bad_img[sizeof(img)];
        for (uint32_t i = 0; i < sizeof(img); ++i) bad_img[i] = img[i];
        bad_img[(uint32_t)sig_sec.file_offset] ^= 0xFFu;

        uint32_t written = 0u;
        if (vfsapi_write(1u, file_handle, 0u, bad_img, sizeof(bad_img), &written) != 0 ||
            written != sizeof(bad_img)) {
            vfsapi_close(1u, file_handle);
            vfsapi_close(1u, root_handle);
            return -1;
        }

        nef_process_t bad_proc;
        int bad_err = 0, bad_verr = 0;
        int bad_rc = nef_load_and_spawn(1u, NEF_LOADER_SELFTEST_PATH,
                                         cstr_len(NEF_LOADER_SELFTEST_PATH), &bad_proc,
                                         &bad_err, &bad_verr);
        if (bad_rc == 0 || bad_err != NEF_LOAD_ERR_SIGNATURE_INVALID || bad_proc.pid != 0u) {
            if (bad_proc.pid != 0u) nef_unload(&bad_proc);
            vfsapi_close(1u, file_handle);
            vfsapi_close(1u, root_handle);
            return -1;
        }
    }

    /* 2) Positivtest: gueltig signierte Datei mit CAPABILITIES-Section -
       muss laden UND die angeforderte Capability tatsaechlich auf den
       neuen Prozess uebertragen (nicht nur "laedt durch"). */
    uint32_t written = 0u;
    int write_rc = vfsapi_write(1u, file_handle, 0u, img, sizeof(img), &written);
    vfsapi_close(1u, file_handle);
    vfsapi_close(1u, root_handle);
    if (write_rc != 0 || written != sizeof(img)) return -1;

    nef_process_t proc;
    int err = 0;
    int verr = 0;
    int rc = nef_load_and_spawn(1u, NEF_LOADER_SELFTEST_PATH,
                                 cstr_len(NEF_LOADER_SELFTEST_PATH), &proc, &err, &verr);
    if (rc != 0 || err != NEF_LOAD_OK || proc.pid == 0u) {
        vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle);
        vfsapi_delete(1u, root_handle, NEF_LOADER_SELFTEST_NAME, name_len);
        vfsapi_close(1u, root_handle);
        return -1;
    }

    int ok = 1;
    if (proc.directory_phys == 0u) ok = 0;
    if (process_get_cr3(proc.pid) != proc.directory_phys) ok = 0;
    if (proc.scheduler_slot == 0xFFFFFFFFu) ok = 0;
    if (ok && scheduler_slot_directory(proc.scheduler_slot) != proc.directory_phys) ok = 0;
    if (ok && scheduler_context_at(proc.scheduler_slot) == 0u) ok = 0;
    if (ok && proc.page_count == 0u) ok = 0;
    if (ok && security_check(proc.pid, SECURITY_CAP_FS_READ) != 1) ok = 0;

    if (ok) {
        /* Kurzzeitig in den neuen Adressraum wechseln, um den
           tatsaechlich gemappten Code gegen die Quelle zu pruefen -
           dasselbe Verfahren wie ushell_process.c's
           ushell_instance_self_test(). Schaltet in JEDEM Fall zurueck. */
        uint32_t kernel_dir = paging_kernel_directory_physical();
        paging_switch_address_space(proc.directory_phys);
        const uint8_t *code = (const uint8_t *)(uintptr_t)NEF_LOADER_SELFTEST_VADDR;
        for (uint32_t i = 0; i < sizeof(payload); ++i) {
            if (code[i] != payload[i]) { ok = 0; break; }
        }
        paging_switch_address_space(kernel_dir);
    }

    nef_unload(&proc);

    if (vfsapi_lookup(1u, 0u, "/", 1u, VFSAPI_LOOKUP_FLAG_WRITE, &root_handle) == 0) {
        vfsapi_delete(1u, root_handle, NEF_LOADER_SELFTEST_NAME, name_len);
        vfsapi_close(1u, root_handle);
    }

    /* 3) Dynamisches Linken (Phase 5, Minimalversion - echter Rundweg):
       eine Bibliothek mit EINEM Export + ein Executable mit EINEM Import
       darauf bauen, laden, und pruefen, dass die aufgeloeste Adresse
       tatsaechlich in die Import-Adresstabelle des Executables
       geschrieben wurde. */
    if (ok) {
        ok = nef_loader_self_test_dynlink();
    }

    /* 4) Mehrfach-Bibliotheken/Transitivitaet/echtes Seiten-Teilen
       (2026-11-28, siehe nef_loader.h Dateikopf) - echter Rundweg, kein
       reiner Formatcheck. */
    if (ok) {
        ok = nef_loader_self_test_multilib();
    }

    return ok ? 0 : -1;
}
