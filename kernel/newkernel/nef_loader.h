/* NovaOS C-Kernel - Nova Executable Format (NEF) 1.0 - Nativer Loader
   (Phase 4 des NEF-Masterauftrags).

   Baut auf nef.h/nef.c (Phase 2, reine Formatvalidierung) auf und fuehrt
   eine bereits strukturell gueltige NEF-Datei tatsaechlich aus: Oeffnen
   ueber vfsapi.h, vollstaendiges Einlesen, Validierung (nef_validate_
   header), Versions-/Architektur-/ABI-Pruefung, eigener Hardware-
   Adressraum (paging_create_address_space), Section-fuer-Section-
   Abbildung inkl. Nullfuellung des BSS-Wachstums (vsize > file_size),
   Stack-Aufbau, echter praeemptiv geplanter Scheduler-Slot (scheduler_
   claim_dynamic_user_slot, dieselbe Infrastruktur wie ushell_process.c)
   und kontrollierter Rueckgabewert bei jedem Fehlerpfad.

   Dynamisches Linken (Phase 5 Minimalversion -> Phase 6 Mehrfach-
   Bibliotheken/Transitivitaet/echtes Seiten-Teilen, 2026-11-28, Auftrag
   "NovaLang Standard Library" Baustein 1 - siehe nef.h fuer das
   vollstaendige IMPORTS/EXPORTS/MANIFEST-Format): ein Executable (oder
   eine Bibliothek) kann MEHRERE Bibliotheken importieren (MANIFEST =
   ein oder mehrere NEF_LIBRARY_PATH_MAX-Byte-Pfade, bis zu
   NEF_LOADER_MAX_IMPORTED_LIBRARIES), und eine importierte Bibliothek
   kann selbst wieder Bibliotheken importieren (Transitivitaet, bis zu
   NEF_LOADER_MAX_IMPORT_DEPTH Ebenen tief, mit Zyklenerkennung ueber
   den aktuellen Abstiegspfad - gleiches Visited-Pfad-Muster wie
   capreg_resolve_chain()). Ordinal-Aufloesung bleibt wie bisher
   positions-basiert, aber jetzt ueber den FLACHEN, nach MANIFEST-
   Reihenfolge aufsummierten Export-Ordinalraum der direkt importierten
   Bibliotheken EINES Moduls (kein Namens-basiertes Symbol-Lookup).

   Echtes Seiten-Teilen: eine Bibliotheks-Section mit NEF_SEC_FLAG_SHARED
   (dieses Bit war im Format bereits seit Phase 5 fuer genau diesen Zweck
   reserviert, siehe nef.h - KEINE Formaterweiterung) wird NUR EINMAL
   physisch alloziert und von jedem weiteren Prozess, der dieselbe
   Bibliotheksdatei importiert, als DIESELBE physische Seite
   nachgemappt (refgezaehlter, boot-lebenslanger Cache
   g_shared_libraries[] in nef_loader.c - kein Eviction innerhalb eines
   Boots, die Lebensdauer ist ohnehin durch den Neustart begrenzt).
   Sections OHNE NEF_SEC_FLAG_SHARED (Konvention: schreibbare DATA/BSS,
   also der private, nicht teilbare globale Zustand einer Bibliothek)
   bekommen weiterhin JEDEN import eine frische private Kopie - eine
   Bibliothek mit eigenen, bereits aufgeloesten Importen (Transitivitaet)
   bekommt ihre IAT-Patches bei JEDER neuen privaten Kopie erneut
   angewendet (die Patches selbst sind im Cache-Eintrag hinterlegt).

   Bewusste Scope-Grenze dieser Phase (ehrlich, keine vorgetaeuschte
   Unterstuetzung - siehe Masterauftrag "keine Dummy-Implementierungen"):
   RELOCATIONS/TLS-Sections mit Inhalt (file_size>0 ODER vsize>0) werden
   weiterhin MIT EINEM EIGENEN FEHLERCODE abgelehnt, NICHT stillschweigend
   uebersprungen. Relocations sind fuer dieses Prozessmodell (Sections
   werden IMMER exakt an der im Header angegebenen vaddr gemappt, nie an
   einer anderen Basis - kein ASLR, keine Rebasing-Notwendigkeit) derzeit
   kein echter Bedarf; TLS braucht zusaetzlich ein Segment-Register-Setup
   (GS-Basis pro Thread), das dieser Kernel noch nicht hat. Beides bleibt
   einer spaeteren Phase vorbehalten, statt hier erfunden zu werden.
   Namens-basiertes Symbol-Lookup und automatische Pfad-Auffindung
   (statt eines im MANIFEST fest eingetragenen absoluten Pfads) bleiben
   ebenfalls spaeteren Bausteinen des Standard-Library-Auftrags
   vorbehalten.

   Architektur-Grenze (wie bei nef.c/ushell_process.c dokumentiert):
   NEF_SEC_FLAG_EXEC steuert NUR, ob nef_validate_section() eine Section
   als W^X-Verstoss ablehnt - dieser 32-Bit-Non-PAE-Kernel hat kein NX-Bit
   (siehe paging.h), kann also "nicht ausfuehrbar" fuer eine Datenseite
   NIE auf Hardware-Ebene erzwingen. Dieser Loader mappt Sections ohne
   NEF_SEC_FLAG_WRITE daher konsequent OHNE PAGING_PAGE_WRITE (das IST
   durchsetzbar und wird durchgesetzt), gibt sich aber nicht faelschlich
   als vollstaendige W^X-Hardware-Durchsetzung aus. */
#ifndef NOVA_NEF_LOADER_H
#define NOVA_NEF_LOADER_H

#include <stdint.h>

/* Obergrenze fuer die Dateigroesse einer ladbaren NEF-Datei (Bootstrap-
   Grenze, analog zu USHELL_CODE_PAGES - dieser Kernel hat keine
   Demand-Paging-Unterstuetzung fuer Programmdateien, die komplette Datei
   wird per kalloc() eingelesen, bevor irgendetwas gemappt wird). */
#define NEF_LOADER_MAX_FILE_SIZE 65536u

/* Obergrenze fuer die Anzahl Sections EINES Images - begrenzt die
   statische Section-Zwischentabelle in nef_loader.c. */
#define NEF_LOADER_MAX_SECTIONS 16u

/* Obergrenze fuer die Gesamtzahl physischer Seiten (alle Sections +
   Stack zusammen), die EIN nef_load_and_spawn()-Aufruf belegen darf -
   schuetzt den ohnehin knappen Bootstrap-PMM-Pool (siehe pmm.h,
   project_pmm_capacity_increase.md) vor einem einzelnen, zu grossen
   Image. */
#define NEF_LOADER_MAX_PAGES 64u

/* Groesse (Bytes) des User-Stacks, den der Loader fuer jeden gestarteten
   Prozess anlegt - eine Seite, wie bei ushell_process.c's Prozessen. */
#define NEF_LOADER_STACK_BYTES 4096u

/* Mehrfach-Import/Transitivitaet/Seiten-Teilen (2026-11-28, siehe
   Dateikopf) - alle Obergrenzen bewusst klein (wie NEF_LOADER_MAX_PAGES
   etc.): dieser Kernel hat einen knappen Bootstrap-PMM-Pool, keine
   dieser Grenzen soll "zur Sicherheit" grosszuegig gewaehlt werden. */
#define NEF_LOADER_MAX_IMPORTED_LIBRARIES 4u   /* MANIFEST-Eintraege PRO Modul */
#define NEF_LOADER_MAX_IMPORT_DEPTH       4u   /* max. Transitivitaets-Tiefe */
#define NEF_LOADER_MAX_SHARED_CACHE       8u   /* boot-lebenslange Cache-Kapazitaet */
#define NEF_LOADER_MAX_SHARED_PAGES       16u  /* NEF_SEC_FLAG_SHARED-Seiten PRO Bibliothek */
#define NEF_LOADER_MAX_EXPORTS            16u  /* Export-Eintraege PRO Bibliothek */
#define NEF_LOADER_MAX_IMPORTS            16u  /* Import-Eintraege PRO Modul */
#define NEF_LOADER_MAX_PRIVATE_SECTIONS   8u   /* nicht-geteilte Sections PRO Bibliothek */

#define NEF_LOAD_OK                       0
#define NEF_LOAD_ERR_OPEN                (-1)  /* vfsapi_lookup fehlgeschlagen */
#define NEF_LOAD_ERR_QUERY                (-2)  /* vfsapi_query fehlgeschlagen */
#define NEF_LOAD_ERR_TOO_LARGE            (-3)  /* Datei > NEF_LOADER_MAX_FILE_SIZE */
#define NEF_LOAD_ERR_READ                 (-4)  /* vfsapi_read fehlgeschlagen/unvollstaendig */
#define NEF_LOAD_ERR_OOM                  (-5)  /* kalloc() fuer den Datei-Puffer fehlgeschlagen */
#define NEF_LOAD_ERR_VALIDATE             (-6)  /* nef_validate_header lieferte != 0, siehe out_validate_err */
#define NEF_LOAD_ERR_VERSION              (-7)  /* nef_header_version_supported() == 0 */
#define NEF_LOAD_ERR_NOT_EXECUTABLE       (-8)  /* NEF_FLAG_EXECUTABLE fehlt */
#define NEF_LOAD_ERR_ARCH                 (-9)  /* target_arch != NEF_ARCH_X86_32 */
#define NEF_LOAD_ERR_ABI                  (-10) /* abi_id != NEF_ABI_NOVA_NATIVE */
#define NEF_LOAD_ERR_TOO_MANY_SECTIONS    (-11) /* section_count > NEF_LOADER_MAX_SECTIONS */
#define NEF_LOAD_ERR_UNSUPPORTED_DYNAMIC  (-12) /* nichtleere IMPORTS/EXPORTS/RELOCATIONS/TLS-Section */
#define NEF_LOAD_ERR_EXTENSION            (-13) /* unbekannte REQUIRED-Extension */
#define NEF_LOAD_ERR_IMAGE_TOO_LARGE      (-14) /* Gesamt-Seitenbedarf > NEF_LOADER_MAX_PAGES */
#define NEF_LOAD_ERR_ADDRESS_SPACE        (-15) /* paging_create_address_space fehlgeschlagen */
#define NEF_LOAD_ERR_NO_MEMORY            (-16) /* pmm_alloc_page waehrend des Mappens erschoepft */
#define NEF_LOAD_ERR_MAP                  (-17) /* paging_map_page_into fehlgeschlagen */
#define NEF_LOAD_ERR_PROCESS              (-18) /* process_create fehlgeschlagen (Tabelle voll) */
#define NEF_LOAD_ERR_SCHEDULER            (-19) /* scheduler_claim_dynamic_user_slot fehlgeschlagen */
#define NEF_LOAD_ERR_SIGNATURE_INVALID    (-20) /* NEF_FLAG_SIGNED gesetzt, aber nef_verify_signature() != OK */
#define NEF_LOAD_ERR_CAPABILITY_DENIED    (-21) /* CAPABILITIES-Section fordert Rechte, die loader_pid selbst nicht hat */
#define NEF_LOAD_ERR_IMPORT_FORMAT        (-22) /* IMPORTS-file_size kein Vielfaches von NEF_IMPORT_ENTRY_SIZE */
#define NEF_LOAD_ERR_LIBRARY_MANIFEST     (-23) /* IMPORTS nichtleer, aber keine 64-Byte-MANIFEST-Section mit Bibliothekspfad */
#define NEF_LOAD_ERR_LIBRARY_OPEN         (-24) /* Bibliotheksdatei nicht oeffenbar/lesbar */
#define NEF_LOAD_ERR_LIBRARY_INVALID      (-25) /* Bibliotheksdatei strukturell ungueltig oder Arch/ABI-Mismatch */
#define NEF_LOAD_ERR_LIBRARY_NOT_DYNAMIC  (-26) /* Bibliotheksdatei hat NEF_FLAG_DYNAMIC_LIBRARY nicht gesetzt */
#define NEF_LOAD_ERR_LIBRARY_TRANSITIVE   (-27) /* Bibliothek hat selbst eine nichtleere IMPORTS-Section (nicht unterstuetzt) */
#define NEF_LOAD_ERR_EXPORT_MISSING       (-28) /* Bibliothek hat keine (gueltige) EXPORTS-Section */
#define NEF_LOAD_ERR_IMPORT_UNRESOLVED    (-29) /* Ordinal >= Export-Anzahl der Bibliothek */
#define NEF_LOAD_ERR_LIBRARY_OVERLAP      (-30) /* Bibliotheks-Sections ueberlappen Executable-Sections im Adressraum */
#define NEF_LOAD_ERR_IAT_PATCH            (-31) /* iat_vaddr liegt nicht in einer gemappten, zusammenhaengenden Seite */
#define NEF_LOAD_ERR_LIBRARY_CYCLE        (-32) /* Bibliothek importiert sich selbst, direkt oder transitiv */
#define NEF_LOAD_ERR_TOO_MANY_LIBRARIES   (-33) /* MANIFEST-Eintraege > NEF_LOADER_MAX_IMPORTED_LIBRARIES */
#define NEF_LOAD_ERR_IMPORT_DEPTH         (-34) /* Importkette tiefer als NEF_LOADER_MAX_IMPORT_DEPTH */
#define NEF_LOAD_ERR_TOO_MANY_EXPORTS     (-35) /* Bibliothek exportiert mehr als NEF_LOADER_MAX_EXPORTS */
#define NEF_LOAD_ERR_TOO_MANY_IMPORTS     (-36) /* Modul importiert mehr als NEF_LOADER_MAX_IMPORTS Eintraege */
#define NEF_LOAD_ERR_TOO_MANY_SHARED_LIBS (-37) /* g_shared_libraries[]-Cache voll (NEF_LOADER_MAX_SHARED_CACHE) */
#define NEF_LOAD_ERR_LIBRARY_SECTIONS     (-38) /* Bibliothek hat mehr nicht-geteilte Sections als NEF_LOADER_MAX_PRIVATE_SECTIONS, oder mehr geteilte Seiten als NEF_LOADER_MAX_SHARED_PAGES */
#define NEF_LOAD_ERR_LIBRARY_UNSIGNED     (-39) /* per blossem Namen aufgeloeste Bibliothek hat NEF_FLAG_SIGNED nicht gesetzt (Phase 5 Signaturpflicht, siehe expand_library_path()) */

/* CAPABILITIES-Section (Phase 5, Masterauftrag Abschnitt 8): genau 4
   Byte (vaddr=0, reine Metadaten) - eine little-endian uint32_t-
   Bitmaske aus security.h's SECURITY_CAP_*-Konstanten. nef_load_and_
   spawn() gewaehrt diese Rechte dem NEUEN Prozess per security_grant()
   NUR, wenn loader_pid SELBST bereits JEDES angeforderte Bit haelt
   (security_check(), fail-closed) - ein geladenes Programm kann also
   NIE mehr Rechte bekommen als der Prozess, der es laedt (klassisches
   Confinement-Prinzip, keine Rechteausweitung). Fehlt die Section
   komplett, bekommt der neue Prozess KEINE zusaetzlichen Capabilities
   (0 ist kein Fehler - viele Programme brauchen keine). */

/* Beschreibt einen per nef_load_and_spawn() gestarteten Prozess - genug
   Zustand, um ihn spaeter VOLLSTAENDIG wieder abzubauen (nef_unload()).
   Masterauftrag Abschnitt 7 fordert ausdruecklich echte Ressourcen-
   bereinigung bei Programmende, nicht nur bei einem Lade-Fehler - ohne
   diese Struktur koennte ein Aufrufer den Scheduler-Slot und die
   gemappten physischen Seiten eines bereits laufenden Prozesses nicht
   mehr identifizieren (process.h's process_lookup() gibt bewusst keinen
   typisierten Zeiger auf interne Datensaetze heraus). */
#define NEF_LOADER_MAX_TRACKED_PAGES (NEF_LOADER_MAX_PAGES + 2u) /* Sections+Stack + eigener Kernel-Stack */

typedef struct {
    uint32_t pid;
    uint32_t directory_phys;
    uint32_t scheduler_slot;    /* 0xFFFFFFFFu = kein Slot belegt */
    uint32_t pages[NEF_LOADER_MAX_TRACKED_PAGES];
    uint32_t page_count;
    uint32_t stack_vaddr;       /* Virtuelle Adresse der Stack-Seite dieses
                                   Prozesses (siehe nef_loader.c) - fuer
                                   KERNEL_GAP_ANALYSIS.md Abschnitt 2.1:
                                   erlaubt einem Aufrufer (z. B. einem
                                   Isolations-Selbsttest), gezielt dieselbe
                                   virtuelle Adresse in zwei verschiedenen
                                   ECHTEN Prozess-Adressraeumen zu
                                   vergleichen, statt sie zu erraten. */
    /* Jeder Index in g_shared_libraries[] (nef_loader.c), auf den DIESER
       Prozess waehrend nef_load_and_spawn() eine Referenz genommen hat
       (direkt importiert ODER transitiv ueber eine andere Bibliothek
       erreicht) - EIN Eintrag pro distinkter Bibliothek, NICHT pro
       Seite. nef_unload() dekrementiert jeden genau einmal und gibt die
       zugehoerigen geteilten Seiten nur frei, wenn dadurch refcount auf 0
       faellt (siehe nef_loader.h Dateikopf). */
    uint32_t shared_cache_slots[NEF_LOADER_MAX_SHARED_CACHE];
    uint32_t shared_cache_count;
} nef_process_t;

/* Laedt die NEF-Datei unter path (path_len Byte, KEIN Nullterminator)
   und spawnt sie als neuen, eigenstaendigen Ring-3-Prozess mit echtem
   Scheduler-Slot (laeuft automatisch mit, sobald scheduler_enable()
   aktiv ist - identischer Mechanismus wie ushell_process.c). loader_pid
   ist die PID, unter der die vfsapi.h-Dateizugriffe erfolgen (braucht
   SECURITY_CAP_FS_READ, siehe security.h) - fuer Boot-Selbsttests/
   kernelinitiiertes Laden ist das PID 1 (Kernel, hat SECURITY_KERNEL_
   CAPS). 0 = Erfolg (*out_proc vollstaendig gefuellt), sonst ein
   NEF_LOAD_ERR_*-Code (*out_err, falls out_err != 0) - *out_validate_err
   erhaelt zusaetzlich den genauen NEF_VALIDATE_ERR_*-Code, wenn der
   Fehler NEF_LOAD_ERR_VALIDATE war (sonst unveraendert; dieser Parameter
   darf NULL sein). Bei JEDEM Fehler ab dem Oeffnen der Datei werden alle
   in diesem Aufruf bereits zugeteilten Ressourcen (Datei-Puffer,
   physische Seiten, Prozess, Scheduler-Slot) wieder freigegeben - siehe
   ushell_process.c fuer dieselbe Disziplin und deren eine bewusst
   verbleibende Ausnahme (das Page-Directory selbst kann nicht
   zurueckgegeben werden, paging.h bietet dafuer keine Gegenfunktion -
   nef_unload() unten erbt dieselbe Grenze). */
int nef_load_and_spawn(uint32_t loader_pid, const char *path, uint32_t path_len,
                        nef_process_t *out_proc, int *out_err, int *out_validate_err);

/* Programmende-Ressourcenbereinigung (Masterauftrag Abschnitt 7): beendet
   proc->pid (process_terminate+process_reap, NPSPEC-PROZESS-LIFECYCLE-
   0001), gibt proc->scheduler_slot frei (scheduler_release_dynamic_slot)
   und jede von proc->pages[] gehaltene physische Seite zurueck
   (pmm_free_page). proc wird danach auf den Leerzustand zurueckgesetzt.
   NICHT zurueckgegeben wird proc->directory_phys selbst (siehe
   nef_load_and_spawn()-Kommentar) - niemand schaltet nach diesem Aufruf
   je wieder per CR3 darauf um, die verbleibenden Stale-Mappings sind
   harmlos. Sicher mit proc==0 oder proc->pid==0 (No-Op). */
void nef_unload(nef_process_t *proc);

/* Baut zur Laufzeit ein winziges, eingebettetes Testprogramm (eine
   CODE-Section, kein Syscall-Bedarf) als echte NEF-Datei unter
   "/nef_loader_selftest.bin" (NovaFS, per vfsapi.h), laedt+spawnt sie
   ECHT ueber nef_load_and_spawn(), prueft Prozess/Adressraum/Scheduler-
   Slot/abgebildeten Code-Inhalt, terminiert+reapt den Testprozess
   wieder (NPSPEC-PROZESS-LIFECYCLE-0001) und loescht die Testdatei -
   hinterlaesst beim Boot KEINE dauerhaft belegten Ressourcen (wichtig:
   laeuft laut kmain.c VOR ushell_process_initialize(), das ohnehin
   schon knapp am Bootstrap-PMM-Limit liegt, siehe project_pmm_capacity_
   increase.md). 0 = Erfolg. */
/* Automatisches Bibliotheks-Auffinden (2026-11-28, "NovaLang Standard
   Library"-Auftrag Phase 2, siehe nef_loader.c expand_library_path()):
   ein MANIFEST-Eintrag OHNE fuehrendes '/' wird vom Loader NICHT als
   ungueltig abgelehnt, sondern automatisch zu
   NEF_LOADER_STDLIB_DIR + "/" + Eintrag (+ ".nlm" falls die Endung
   fehlt) erweitert - der Entwickler eines NovaLang-Programms muss also
   fuer eine Standardbibliothek keinen absoluten Pfad mehr angeben,
   sondern nur ihren Namen (z.B. "Math" statt "/System/Libraries/
   NovaLang/Math.nlm"). Ein Eintrag MIT fuehrendem '/' bleibt weiterhin
   als expliziter absoluter Pfad moeglich (z.B. fuer Testbibliotheken
   ausserhalb des Standard-Verzeichnisses) - beide Formen sind gueltig. */
#define NEF_LOADER_STDLIB_DIR "/System/Libraries/NovaLang"

/* Legt /System, /System/Libraries, /System/Libraries/NovaLang auf
   NovaFS an, FALLS NOCH NICHT VORHANDEN (idempotent - ein bereits
   existierendes Verzeichnis, z.B. aus einem fruehen Boot, wird nicht
   neu angelegt oder geleert). MUSS vor dem ersten Laden einer
   Standardbibliothek per Namen aufgerufen werden (sonst schlaegt die
   automatische Pfad-Aufloesung mit NEF_LOAD_ERR_LIBRARY_OPEN fehl, weil
   das Zielverzeichnis fehlt). 0 = Erfolg (Verzeichnis existiert
   danach garantiert), -1 bei einem echten NovaFS-Fehler. */
int nef_loader_ensure_stdlib_directory(void);

int nef_loader_self_test(void);

/* Echter Rundweg-Beweis fuer das automatische Bibliotheks-Auffinden
   (siehe NEF_LOADER_STDLIB_DIR/nef_loader_ensure_stdlib_directory()
   oben): installiert eine echte Testbibliothek unter dem ECHTEN
   Standardverzeichnis, baut ein Executable, dessen MANIFEST-Eintrag
   NUR der blosse Name ist (kein Pfad, keine Endung), und prueft, dass
   es trotzdem laedt. Ruft nef_loader_ensure_stdlib_directory() selbst
   auf (idempotent) - unabhaengig lauffaehig von der Boot-Reihenfolge in
   kmain.c. 0 = Erfolg. */
int nef_loader_self_test_stdlib_discovery(void);

#endif
