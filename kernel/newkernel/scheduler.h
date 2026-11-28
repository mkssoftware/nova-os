/* NovaOS C-Kernel - Scheduler-Familie (Port aus scheduler32.inc,
   NPSPEC-SCHEDULER-FAIR-0001 / NPSPEC-SCHEDULER-REALTIME-0001 /
   NPSPEC-SCHEDULER-QOS-0001 / NPSPEC-CONCURRENCY-WORKSTEALING-0001).

   WICHTIG (2026-10-27): `scheduler_on_tick` ist jetzt ein echter,
   vereinfachter (Single-CPU, kein SMP/AP) Port des Round-Robin-
   Taskwechsels und wird von `interrupt_dispatch_c` bei jedem Timer-Tick
   aufgerufen (siehe interrupt.c). Er bleibt aber bis zum expliziten
   Aufruf von `scheduler_enable()` inaktiv (No-Op) - erst DANACH kann
   jeder weitere Tick die aktuell laufende Ausfuehrung permanent zugunsten
   von scheduler_thread1/2 verdraengen (genau wie `ring3_enter`: eine
   EINWEG-Uebergabe an einen fortlaufenden Betriebszustand, kein
   normaler Funktionsaufruf, der zur sequentiellen Boot-Logik
   zurueckkehrt). Deshalb wird `scheduler_enable()` erst als allerletzte
   Aktion aufgerufen (aus `syscall.c`s `syscall_userspace_exit`, NACH dem
   Ring-3-Rundweg - siehe dort). `scheduler_initialize`/`create_frame`
   bauen weiterhin nur die Datenstrukturen/Frames auf, OHNE den
   Taskwechsel scharf zu schalten. Fehlend gegenueber dem alten ASM:
   SMP/AP-Bringup (per_cpu_current_thread wird durch eine einzelne
   Variable ersetzt, da nur 1 CPU existiert; scheduler_lock/
   scheduler_caller_cpu/scheduler_bsp_boot_lock entfallen ganz - ohne
   SMP gibt es keine Nebenlaeufigkeit in scheduler_on_tick, das IDT-
   Interrupt-Gate deaktiviert IF schon automatisch) und die
   Thread-Manager-Synchronisation (`thread_manager_ready`-Zweige, da der
   Thread Manager aus sync32.inc weiterhin nicht portiert ist - siehe
   project_c_kernel_migration_status).

   WICHTIG (2026-11-02): `scheduler_on_tick` wechselt jetzt beim
   Slot-Wechsel zusaetzlich das echte Hardware-CR3 (siehe paging.h
   paging_switch_address_space), falls sich der neu eingelastete Slot und
   der zuvor aktive Adressraum unterscheiden - jeder Slot traegt dafuer
   einen eigenen Adressraum (siehe scheduler_set_slot_directory unten,
   Default fuer alle Slots: der Kernel-Basis-Adressraum). Das ist der
   fehlende Baustein fuer echte Mehrprozess-Nebenlaeufigkeit (siehe
   paging.h/ring3.c fuer den dort bereits vorhandenen Adressraum-pro-
   Prozess-Mechanismus): ein Prozess muss dafuer lediglich per
   scheduler_claim_dynamic_slot() einen Slot belegen und per
   scheduler_set_slot_directory(slot, process_get_cr3(pid)) seinen
   eigenen Adressraum eintragen - scheduler_on_tick() wechselt dann bei
   jedem Tick automatisch mit. Ein unnoetiger CR3-Reload (und damit TLB-
   Flush) zwischen zwei Slots mit DEMSELBEN Adressraum (der Normalfall
   fuer alle bisherigen, rein kernelseitigen Threads) wird dabei vermieden -
   der zuletzt geladene Adressraum wird separat gemerkt. */
#ifndef NOVA_SCHEDULER_H
#define NOVA_SCHEDULER_H

#include <stdint.h>

/* War 8, seit der Userspace-Taskbar (ushell_process.c) auf 9 angehoben:
   Slot 0 reserviert, 1/2 = scheduler_thread1/2, 3-7 waren bereits durch
   thread_manager_self_test()s eigenen (bewusst nie wieder freigegebenen,
   siehe dortigen Kommentar "Laufzeit: einen zusaetzlichen Thread...")
   Testthread sowie Compositor-/Desktop-Shell-/Input-/Readiness-Thread
   voll belegt - fuer einen weiteren, DAUERHAFTEN Ring-3-Prozess blieb
   kein Slot mehr frei (siehe feedback_bss_paging_limit.md-Stil: durch
   echten Boot-Test gefunden, nicht theoretisch). threadmgr.h's
   THREAD_CAPACITY bleibt bewusst bei 8 - der neue Slot 8 wird NICHT ueber
   thread_create_dynamic()/thread_table[] verwaltet (siehe scheduler_claim_
   dynamic_user_slot(), direkt von ushell_process.c aufgerufen), braucht
   dort also keinen Platz. Nochmals auf 10 angehoben fuer den zweiten
   Userspace-Prozess (Startmenue, siehe ushell/startmenu_main.c), und auf
   11 fuer den dritten (Desktop-Icons, siehe ushell/icons_main.c), und auf
   12 fuer den vierten (Dateiexplorer, siehe ushell/explorer_main.c,
   2026-11-19 - real durch denselben Boot-Test gefunden: ushell_process_
   initialize() scheiterte sonst bei scheduler_claim_dynamic_user_slot()
   fuer den Explorer, da alle 11 Slots bereits belegt waren), und
   proaktiv auf 13 fuer den fuenften (Systemeinstellungen, siehe
   ushell/settings_main.c, 2026-11-19 - diesmal VORAB angehoben statt
   erst nach einem fehlschlagenden Boot-Test, da das Muster inzwischen
   bekannt ist) - jeder weitere dauerhafte Ring-3-Prozess braucht einen
   eigenen Slot.

   2026-11-21 auf 20 angehoben: die 5 dauerhaften NEF-Testprogramme
   (Hello Nova/Library/Memory/File/Thread Test, siehe kmain.c und
   project_nef_executable_format.md) brauchten je einen weiteren Slot -
   ECHTER, durch Boot-Test gefundener Vorfall (NICHT theoretisch): der
   Explorer-Spawn scheiterte scheinbar an PMM-Fragmentierung (siehe
   project_pmm_capacity_increase.md), bis eine gezielte Diagnose in
   ushell_process.c (serial_puts bei jedem goto cleanup;) den WAHREN
   Grund zeigte - `scheduler_claim_dynamic_user_slot` lieferte -1, weil
   alle 13 Slots bereits durch die NEF-Testprozesse + die beiden
   statischen Scheduler-Threads + den dynamischen Thread-Test belegt
   waren. Lehrstueck: ein scheinbar passender erster Befund (PMM-Leck +
   Fragmentierung, beide echt und sinnvoll behoben) ist nicht automatisch
   die Ursache DES konkreten Symptoms - erst die Fehlerursache direkt an
   der Fehlerstelle protokollieren, dann schliessen, nicht umgekehrt. */
/* 2026-11-21 (spaeter am selben Tag) auf 40 angehoben: der NovaLang-
   Entwicklungsauftrag (novalang/, Masterauftrag "NovaLang 1.0"/
   "NovaShell 1.0") fuegt laufend WEITERE dauerhafte Testprogramme hinzu
   (jedes neue novac-Testprogramm bekommt einen eigenen Scheduler-Slot,
   genau wie die NEF-Testprogramme oben) - diesmal bewusst mit groesserer
   Reserve statt wieder nur +1, um das wiederholte "Boot schlaegt fehl,
   Konstante um eins erhoehen"-Muster nicht fuer jedes einzelne neue
   Testprogramm zu wiederholen. `scheduler_contexts[]` und die
   parallelen Arrays (thread_cpu_affinity/thread_running_on/
   thread_directory_phys/thread_kernel_stack_top) sind weiterhin FESTE
   C-Arrays, keine dynamisch wachsende Tabelle wie `process.c`s
   `process_table` (siehe project_general_allocator.md) - eine echte
   dynamische Konvertierung waere der sauberere Langzeit-Fix, ist aber
   bewusst NICHT Teil dieser Aenderung (Scope-Grenze, keine
   Ueberkonstruktion mitten in einer anderen Aufgabe). */
#define SCHEDULER_THREAD_COUNT 40u
/* Gemeinsame Standard-Prioritaet fuer scheduler_admit_slot() - siehe dort
   und scheduler.c's SCHEDULER_DEFAULT_PRIORITY-Kommentar (gleiche
   Prioritaet fuer alle dauerhaften Produktions-Slots, da RT_POLICY_EDF
   keine Deadline-Auffrischung kennt und CFS bei gleichem Gewicht echt
   fair rotiert). */
#define SCHEDULER_DEFAULT_PRIORITY 100u
#define SCHEDULER_FRAME_SIZE   68u
/* Wie SCHEDULER_FRAME_SIZE, aber fuer einen Slot, der NACH Ring 3 wechselt
   (siehe scheduler_claim_dynamic_user_slot) - 8 Byte groesser, weil ein
   privilegstufenaendernder `iretd` zusaetzlich ESP und SS vom Stack liest
   (x86-Hardwareverhalten: iretd zieht automatisch 5 statt 3 Dwords, sobald
   die gerade gelesene CS einen hoeheren RPL als die aktuelle CPL traegt -
   interrupt_isr.asm's Epilog muss dafuer NICHT geaendert werden, er
   positioniert ESP nur auf den Rahmenanfang und ueberlaesst iretd den Rest). */
#define SCHEDULER_USER_FRAME_SIZE 76u

/* Erzeugt zwei synthetische Thread-Kontexte (scheduler_thread1/2). */
void scheduler_initialize(void);
/* Prueft Initialisierung und dass beide Thread-Frames gueltig aufgebaut
   wurden (EIP/CS/EFLAGS) - NICHT dass die Threads real liefen (echter
   Taskwechsel ist zu diesem Zeitpunkt noch nicht aktiviert, siehe
   Hinweis oben). 0 = ok. */
int scheduler_self_test(void);

/* Alloziert eine Seite und baut darin einen synthetischen Interrupt-Frame
   (SCHEDULER_FRAME_SIZE Bytes, endend am Seitenende) fuer entry_point auf.
   0 = Fehler, sonst Zeiger auf den Frame-Anfang. */
uint32_t scheduler_create_frame(uint32_t entry_point);

/* EINWEG: schaltet den echten Taskwechsel scharf (siehe Hinweis oben). */
void scheduler_enable(void);

/* Von interrupt_dispatch_c bei jedem Timer-Tick (Vektor 32) aufgerufen.
   frame_ptr ist der unterbrochene Trap-Frame; der Rueckgabewert wird an
   iretd weitergereicht (Round-Robin ueber alle Slots mit gueltigem
   Kontext, Slot 0 bleibt dauerhaft reserviert). No-Op (gibt frame_ptr
   unveraendert zurueck), solange scheduler_enable() noch nicht
   aufgerufen wurde. */
uint32_t scheduler_on_tick(uint32_t frame_ptr);

/* Thread-Koerper (scheduler_thread1/2 fuer threadmgr.c's statische
   Registrierung, scheduler_dynamic_thread als Einstiegspunkt fuer per
   threadmgr.c's thread_create_dynamic erzeugte Threads). Nicht direkt
   aufzurufen - nur ihre Adresse wird gebraucht (scheduler_create_frame/
   thread_register). */
void scheduler_thread1(void);
void scheduler_thread2(void);
void scheduler_dynamic_thread(void);

/* Fuer threadmgr.c (NPSPEC-KERNEL-0016-Thread-Manager, sync32.inc):
   kontrollierter Zugriff auf scheduler.c's sonst private Slot-Tabellen,
   ohne sie direkt offenzulegen. */

/* 0 = Erfolg (*out_slot gesetzt, Kontext gebaut, Affinitaet gesetzt,
   als frei-aber-belegt markiert), -1 wenn kein freier Slot (1..COUNT-1)
   mehr frei ist oder scheduler_create_frame fehlschlaegt. Slot 0 bleibt
   dauerhaft reserviert (siehe scheduler_initialize) und wird nie
   vergeben. */
int scheduler_claim_dynamic_slot(uint32_t entry_point, int32_t cpu_affinity, uint32_t *out_slot);
/* Wie scheduler_claim_dynamic_slot(), baut aber einen SCHEDULER_USER_
   FRAME_SIZE-grossen Rahmen fuer einen Sprung nach Ring 3 (CS/SS =
   code_selector/data_selector - beide MIT gesetztem RPL=3, siehe
   ring3.h), startet mit Stack user_stack_top und ordnet den Slot
   sofort directory_phys zu (scheduler_set_slot_directory) - der naechste
   scheduler_on_tick(), der diesen Slot einlastet, laedt dieses CR3 also
   automatisch mit. 0 = Erfolg (*out_slot gesetzt), -1 wenn kein freier
   Slot mehr frei ist oder die Rahmenallokation fehlschlaegt. */
/* kernel_stack_top: ESP0, das beim Einlasten dieses Slots per
   ring3_set_kernel_stack() in die (einzige, geteilte) TSS geschrieben
   wird - MUSS ein eigener, nur fuer diesen Slot reservierter Kernel-
   Stack sein (siehe ring3.h fuer die volle Begruendung: ohne eigenes
   ESP0 teilen sich mehrere gleichzeitig laufende Ring-3-Slots denselben
   Interrupt-Landeplatz und ueberschreiben sich gegenseitig). */
int scheduler_claim_dynamic_user_slot(uint32_t entry_point, uint32_t user_stack_top,
                                       uint32_t code_selector, uint32_t data_selector,
                                       int32_t cpu_affinity, uint32_t directory_phys,
                                       uint32_t kernel_stack_top, uint32_t *out_slot);
/* Gibt einen per scheduler_claim_dynamic_slot belegten Slot wieder frei
   (Fehlerpfad in thread_create_dynamic). */
void scheduler_release_dynamic_slot(uint32_t slot);
/* Liest scheduler_contexts[slot]/thread_cpu_affinity[slot]/
   thread_running_on[slot], oder 0/-1 wenn slot ausserhalb des gueltigen
   Bereichs liegt. */
uint32_t scheduler_context_at(uint32_t slot);
int32_t scheduler_affinity_at(uint32_t slot);
int32_t scheduler_running_on_at(uint32_t slot);

/* Ordnet Slot den Hardware-Adressraum directory_phys zu (physische
   Page-Directory-Adresse, siehe paging_create_address_space/
   process_get_cr3) - scheduler_on_tick() laedt ihn automatisch, sobald
   dieser Slot eingelastet wird. Slot >= SCHEDULER_THREAD_COUNT ist ein
   No-Op. Jeder Slot startet (scheduler_initialize()/
   scheduler_claim_dynamic_slot()) mit dem Kernel-Basis-Adressraum. */
void scheduler_set_slot_directory(uint32_t slot, uint32_t directory_phys);
/* 0 wenn slot ausserhalb des gueltigen Bereichs liegt. */
uint32_t scheduler_slot_directory(uint32_t slot);

#define WS_SLOT_COUNT      SCHEDULER_THREAD_COUNT
#define WS_QUEUE_DEPTH     4u
#define WS_TASK_FLAG_RT       0x01u
#define WS_TASK_FLAG_HARD_AFF 0x02u

typedef struct {
    uint32_t entry_point;
    uint32_t pid;
    uint32_t cpu_mask;
    uint32_t flags;
} ws_task_entry_t;

void worksteal_initialize(void);
int worksteal_self_test(void); /* 0 = ok */

/* 0 = Erfolg, -1 wenn Slot ungueltig oder Queue voll. */
int worksteal_enqueue(uint32_t slot, const ws_task_entry_t *task);
/* 0 = gestohlen (*out_task gefuellt), -1 wenn kein stehlfaehiger Task
   (RT-Bit gesetzt, inkompatible harte Affinitaet, oder Victim-Queue leer). */
int worksteal_try_steal(uint32_t victim_slot, uint32_t thief_slot, ws_task_entry_t *out_task);

/* War 8 (eigener, von scheduler_contexts[] getrennter Nummernraum ohne
   jede Bruecke dazwischen - siehe project_vision_wiring_cap_core_shutdown
   fuer den urspruenglichen Befund). Auf SCHEDULER_THREAD_COUNT angehoben
   (2026-11-27, Vision-"verdrahte alles"-Auftrag), weil scheduler_on_tick()
   RT/CFS jetzt bei JEDEM Tick ECHT als primaere Auswahl befragt (siehe
   scheduler_admit_slot/scheduler_withdraw_slot unten) - bei nur 8 Plaetzen
   fuer real ueber 20 gleichzeitig laufende Produktionsprozesse wuerde die
   Tabelle sofort voll sein und nicht registrierte Slots wuerden fuer immer
   verhungern (der eingetragene Rest wird bevorzugt, der alte Round-Robin-
   Fallback kaeme fuer sie nie mehr zum Zug). Mit 40 passt jeder reale Slot
   hinein. */
#define RT_CAPACITY    SCHEDULER_THREAD_COUNT
#define RT_POLICY_EDF  1u
#define RT_POLICY_FIFO 2u
#define RT_POLICY_RR   3u

void rt_scheduler_initialize(void);
int rt_scheduler_self_test(void); /* 0 = ok */

/* 0 = Erfolg (*out_slot gesetzt), -1 wenn Tabelle voll. */
int rt_task_register(uint32_t owner, uint32_t deadline_ticks, uint32_t priority,
                      uint32_t policy, uint32_t *out_slot);
/* 0 = Erfolg (*out_slot gesetzt, EDF: fruehste Deadline; FIFO: erster
   READY-Slot), -1 wenn keine Task bereit. */
int rt_select_next(uint32_t *out_slot);
/* 0 = Deadline eingehalten, -1 = verpasst (erhoeht den Miss-Counter). */
int rt_check_deadline(uint32_t slot, uint32_t current_tick);
/* Gibt rt_table[slot] frei (state=FREE) - fuer Selbsttests, die ihre
   eigenen synthetischen Eintraege NICHT in der echten, von
   scheduler_on_tick() gelesenen Tabelle hinterlassen duerfen. */
void rt_task_release(uint32_t slot);

/* Siehe RT_CAPACITY-Kommentar oben - dieselbe Begruendung. */
#define CFS_CAPACITY SCHEDULER_THREAD_COUNT

void cfs_initialize(void);
int cfs_self_test(void); /* 0 = ok */

/* 0 = Erfolg (*out_slot gesetzt), -1 wenn Tabelle voll. */
int cfs_task_enqueue(uint32_t owner, uint32_t weight, uint32_t *out_slot);
/* 0 = Erfolg (*out_slot = Slot mit kleinster vruntime), -1 wenn keiner runnable. */
int cfs_pick_next(uint32_t *out_slot);
void cfs_update_vruntime(uint32_t slot, uint32_t elapsed_ticks);
/* Wie rt_task_release(), fuer die CFS-Tabelle. */
void cfs_task_release(uint32_t slot);

#define QOS_CLASS_COUNT  4u
#define QOS_CLASS_RT     0u
#define QOS_CLASS_HIGH   1u
#define QOS_CLASS_NORMAL 2u
#define QOS_CLASS_IDLE   3u

void qos_initialize(void);
int qos_self_test(void); /* 0 = ok */

/* 0 = Budget vorhanden (dekrementiert), -1 = ausgeschoepft (throttled). */
int qos_consume(uint32_t qos_class);
void qos_new_epoch(void); /* setzt alle Budgets auf ihr Max zurueck */
/* 0 = Erfolg (Budget und Max gesetzt), -1 wenn class ungueltig. */
int qos_query(uint32_t qos_class, uint32_t *out_budget, uint32_t *out_max);

/* Pipeline 3 (Port aus integration32.inc, NPSPEC-INTEGRATION-0001):
   Scheduler Task Admission. priority>=200 -> RT (EDF, Deadline =
   aktuelle Ticks + 500); sonst QoS-Budget pruefen -> CFS-Enqueue mit
   invertiertem Gewicht (256-priority, min. 1). 0 = Erfolg (*out_slot
   gesetzt), -1 wenn kein Platz/Budget. */
int scheduler_admit_task(uint32_t owner, uint32_t priority, uint32_t qos_class, uint32_t *out_slot);

/* Bruecke zwischen RT/CFS' eigenem Nummernraum und den echten
   scheduler_contexts[]-Slots (2026-11-27, Vision-"verdrahte alles"-
   Auftrag): registriert den schon per scheduler_claim_dynamic_slot()/
   scheduler_claim_dynamic_user_slot() belegten echten slot zusaetzlich
   bei RT (falls priority >= SCHED_RT_THRESHOLD) oder CFS, indem `owner`
   bewusst auf die echte Slot-Nummer gesetzt wird statt auf eine PID -
   scheduler_on_tick() liest genau dieses owner-Feld zurueck, um von
   rt_select_next()/cfs_pick_next()s Tabellen-Index auf den echten Slot
   zu kommen. Rein additiv: ein Slot, der NIE admittiert wird, verhaelt
   sich exakt wie vor dieser Aenderung (reiner Round-Robin-Fallback).
   0 = Erfolg, -1 wenn slot ungueltig oder RT/CFS-Tabelle voll (nicht
   fatal - der Slot bleibt dann einfach unregistriert). */
int scheduler_admit_slot(uint32_t slot, uint32_t priority, uint32_t qos_class);
/* Entfernt eine per scheduler_admit_slot() angelegte RT/CFS-Registrierung
   wieder (von scheduler_release_dynamic_slot() aufgerufen) - No-Op, wenn
   der Slot nie registriert war. */
void scheduler_withdraw_slot(uint32_t slot);

#endif
