/* NovaOS C-Kernel - Scheduler-Familie (Port aus scheduler32.inc). Siehe
   scheduler.h fuer den Hinweis zum jetzt verdrahteten, aber bewusst erst
   spaet aktivierten echten Taskwechsel. */
#include "scheduler.h"
#include "pmm.h"
#include "ipc.h"
#include "serial.h"
#include "resilience.h"
#include "paging.h"
#include "ring3.h"
#include "sync.h"

extern uint8_t stack_top[] __asm__("stack_top");

#define CODE_SEGMENT 0x08u
#define DATA_SEGMENT 0x10u

/* SCHEDULER_DEFAULT_PRIORITY: siehe scheduler.h (von kmain.c und dieser
   Datei gemeinsam genutzt). Bewusst eine einzige, gleiche Prioritaet fuer
   alle dauerhaften Produktions-Slots (< SCHED_RT_THRESHOLD, siehe dort),
   da RT_POLICY_EDF hier KEINE Deadline-Auffrischung kennt
   (rt_check_deadline markiert nur Misses, erzeugt aber nie eine neue
   Deadline) - mehr als ein dauerhaft dort eingetragener Prozess wuerde
   die anderen RT-Eintraege fuer immer verhungern lassen (statische, nie
   steigende Deadline gewinnt ewig gegen alle spaeter registrierten). CFS
   dagegen rotiert bei gleichem Gewicht ueber die jeweils kleinste
   vruntime echt und sicher - siehe scheduler_on_tick()s CFS-Zweig fuer
   die Begruendung von CFS_VRUNTIME_QUANTUM. */
#define CFS_VRUNTIME_QUANTUM 1000u

/* --------------------------------------------------------------------- */
/* Haupt-Scheduler (Frame-Aufbau + echter Round-Robin-Taskwechsel)        */
/* --------------------------------------------------------------------- */

/* Vorgezogen aus den RT-/CFS-Abschnitten weiter unten (2026-11-27): die
   Typen/Tabellen muessen vor scheduler_on_tick() sichtbar sein, da dessen
   neue RT/CFS-Bruecke rt_table[]/cfs_table[] direkt liest (siehe dort). */
#define RT_STATE_FREE 0u
#define RT_STATE_READY 1u

typedef struct {
    uint32_t id;
    uint32_t state;
    uint32_t owner;
    uint32_t deadline;
    uint32_t priority;
    uint32_t policy;
} rt_record_t;

static rt_record_t rt_table[RT_CAPACITY];
static uint32_t rt_next_id = 0;
static uint32_t rt_miss_count = 0;
static int rt_ready = 0;

#define CFS_STATE_FREE     0u
#define CFS_STATE_RUNNABLE 1u

typedef struct {
    uint32_t id;
    uint32_t state;
    uint32_t owner;
    uint32_t vruntime;
    uint32_t weight;
    uint32_t last_run;
} cfs_record_t;

static cfs_record_t cfs_table[CFS_CAPACITY];
static uint32_t cfs_next_id = 0;
static int cfs_ready = 0;

static uint32_t scheduler_contexts[SCHEDULER_THREAD_COUNT];
static int32_t thread_cpu_affinity[SCHEDULER_THREAD_COUNT]; /* -1 = beliebige CPU */
static int32_t thread_running_on[SCHEDULER_THREAD_COUNT];   /* -1 = frei, 0 = CPU0 */
static uint32_t thread_directory_phys[SCHEDULER_THREAD_COUNT]; /* CR3 je Slot, siehe scheduler.h */
static uint32_t thread_kernel_stack_top[SCHEDULER_THREAD_COUNT]; /* ESP0 je Slot, siehe scheduler.h */
static uint32_t scheduler_active_kernel_stack_top = 0; /* zuletzt in die TSS geschriebenes ESP0 */
static int32_t scheduler_current_thread = -1; /* Pendant zu per_cpu_current_thread[0] - nur 1 CPU */
static int scheduler_frames_ready = 0; /* Frames gueltig aufgebaut (fuer scheduler_self_test) */
static int scheduler_enabled = 0;      /* echter Taskwechsel aktiv (siehe scheduler_enable) */
static uint32_t scheduler_thread1_runs = 0;
static uint32_t scheduler_thread2_runs = 0;

static uint32_t ipc_sent = 0;
static uint32_t ipc_received = 0;
static uint32_t ipc_error = 0;
static uint32_t ipc_last_sequence = 0;
static int preempt_thread1_logged = 0;
static int preempt_thread2_logged = 0;
static uint32_t scheduler_dynamic_runs = 0;
static int preempt_dynamic_logged = 0;

/* Laufen erst, sobald scheduler_on_tick sie tatsaechlich einlastet (siehe
   scheduler_enable) - bis dahin bleiben ihre Frames unbenutztes, aber
   gueltiges Datenmaterial fuer scheduler_self_test. Nicht static, da
   threadmgr.c ihre Adresse fuer thread_register braucht. */
void scheduler_thread1(void) {
    for (;;) {
        ++scheduler_thread1_runs;
        if (!preempt_thread1_logged) {
            preempt_thread1_logged = 1;
            serial_puts("NOVA: Praeemptiver Taskwechsel aktiv - Thread 1 lief\r\n");
        }
        uint32_t seq = ipc_sent + 1;
        ipc_message_t msg = {{1, seq, 0x4E4F5641u, 0}};
        if (ipc_send(&msg) != 0) {
            ++ipc_sent;
        }
        __asm__ volatile ("pause");
    }
}

void scheduler_thread2(void) {
    for (;;) {
        ++scheduler_thread2_runs;
        if (!preempt_thread2_logged) {
            preempt_thread2_logged = 1;
            serial_puts("NOVA: Praeemptiver Taskwechsel aktiv - Thread 2 lief\r\n");
        }
        ipc_message_t msg;
        if (ipc_receive(&msg) != 0) {
            if (msg.words[0] != 1 || msg.words[2] != 0x4E4F5641u) {
                ipc_error = 1;
            } else if (msg.words[1] > ipc_last_sequence) {
                ipc_last_sequence = msg.words[1];
                ++ipc_received;
            } else {
                ipc_error = 1;
            }
        }
        __asm__ volatile ("pause");
    }
}

/* Einstiegspunkt fuer dynamisch erzeugte Threads (threadmgr.c's
   thread_create_dynamic) - minimaler Platzhalter-Koerper, 1:1 wie im
   alten ASM (nur Lebenszeichen, kein eigener Zweck). */
void scheduler_dynamic_thread(void) {
    for (;;) {
        ++scheduler_dynamic_runs;
        if (!preempt_dynamic_logged) {
            preempt_dynamic_logged = 1;
            serial_puts("NOVA: Praeemptiver Taskwechsel aktiv - dynamischer Thread lief\r\n");
        }
        __asm__ volatile ("pause");
    }
}

uint32_t scheduler_create_frame(uint32_t entry_point) {
    uint32_t numa;
    uint32_t page = pmm_alloc_page(&numa);
    if (page == 0) {
        return 0;
    }
    for (uint32_t i = 0; i < PMM_PAGE_SIZE; ++i) {
        ((uint8_t *)page)[i] = 0;
    }

    uint32_t frame = page + PMM_PAGE_SIZE - SCHEDULER_FRAME_SIZE;
    uint32_t *f = (uint32_t *)frame;
    f[0] = DATA_SEGMENT; /* DS */
    f[1] = DATA_SEGMENT; /* ES */
    f[2] = DATA_SEGMENT; /* FS */
    f[3] = DATA_SEGMENT; /* GS */
    f[4] = 0;  /* EDI */
    f[5] = 0;  /* ESI */
    f[6] = 0;  /* EBP */
    f[7] = 0;  /* ESP-Platzhalter von PUSHAD */
    f[8] = 0;  /* EBX */
    f[9] = 0;  /* EDX */
    f[10] = 0; /* ECX */
    f[11] = 0; /* EAX */
    f[12] = 32; /* normalisierter Vektor */
    f[13] = 0;  /* Fehlercode */
    f[14] = entry_point; /* EIP */
    f[15] = CODE_SEGMENT; /* CS */
    f[16] = 0x00000202u;  /* EFLAGS, IF gesetzt */

    return frame;
}

/* Wie scheduler_create_frame(), aber fuer einen Rahmen, der per `iretd`
   NACH RING 3 wechselt (SCHEDULER_USER_FRAME_SIZE statt SCHEDULER_
   FRAME_SIZE - siehe scheduler.h fuer die x86-Hardware-Begruendung: ein
   privilegstufenaendernder iretd liest zusaetzlich ESP/SS vom Stack).
   DS/ES/FS/GS werden bewusst bereits hier auf data_selector (Ring 3)
   gesetzt - isr_common's Epilog laedt sie NOCH BEI CPL=0, bevor iretd
   tatsaechlich nach Ring 3 wechselt (exakt das bereits bewiesene Muster
   aus ring3.c's eigenem direktem iret). */
static uint32_t scheduler_create_user_frame(uint32_t entry_point, uint32_t user_stack_top,
                                             uint32_t code_selector, uint32_t data_selector) {
    uint32_t numa;
    uint32_t page = pmm_alloc_page(&numa);
    if (page == 0) {
        return 0;
    }
    for (uint32_t i = 0; i < PMM_PAGE_SIZE; ++i) {
        ((uint8_t *)page)[i] = 0;
    }

    uint32_t frame = page + PMM_PAGE_SIZE - SCHEDULER_USER_FRAME_SIZE;
    uint32_t *f = (uint32_t *)frame;
    f[0] = data_selector; /* DS */
    f[1] = data_selector; /* ES */
    f[2] = data_selector; /* FS */
    f[3] = data_selector; /* GS */
    f[4] = 0;  /* EDI */
    f[5] = 0;  /* ESI */
    f[6] = 0;  /* EBP */
    f[7] = 0;  /* ESP-Platzhalter von PUSHAD */
    f[8] = 0;  /* EBX */
    f[9] = 0;  /* EDX */
    f[10] = 0; /* ECX */
    f[11] = 0; /* EAX */
    f[12] = 32; /* normalisierter Vektor */
    f[13] = 0;  /* Fehlercode */
    f[14] = entry_point;  /* EIP */
    f[15] = code_selector; /* CS (RPL=3) */
    f[16] = 0x00000202u;  /* EFLAGS, IF gesetzt */
    f[17] = user_stack_top; /* ESP (nur von iretd bei Privilegwechsel gelesen) */
    f[18] = data_selector;  /* SS (RPL=3) */

    return frame;
}

void scheduler_initialize(void) {
    scheduler_enabled = 0;
    scheduler_frames_ready = 0;
    scheduler_current_thread = -1;

    /* Jeder Slot startet im Kernel-Basis-Adressraum (siehe scheduler.h) -
       und das echte CR3 wird hier synchron dazu gesetzt, falls es (z.B.
       durch einen vorangegangenen Selbsttest, der zwischen Adressraeumen
       hin- und herschaltet) gerade woanders steht. paging_kernel_
       directory_physical() liefert 0, falls Paging noch nie erfolgreich
       initialisiert wurde (siehe fb_ok/paging_ok-Gating in kmain.c) - ein
       CR3-Load mit 0 waere ein sofortiger Tripelfehler, daher der Guard. */
    uint32_t kernel_dir = paging_kernel_directory_physical();
    if (kernel_dir != 0) {
        paging_switch_address_space(kernel_dir);
    }

    /* Jeder Slot startet mit dem EINEN globalen Boot-Kernel-Stack
       (stack_top, boot.asm) als ESP0 - der echte Wert in der TSS wird
       hier synchron dazu gesetzt (siehe CR3-Kommentar oben: gleiches
       Muster, inkl. Wiederherstellung nach einem Selbsttest, der
       zwischenzeitlich auf einen Ring-3-Slot mit eigenem ESP0
       umgeschaltet hatte). */
    uint32_t default_kernel_stack = (uint32_t)(uintptr_t)stack_top;
    ring3_set_kernel_stack(default_kernel_stack);
    scheduler_active_kernel_stack_top = default_kernel_stack;

    for (uint32_t i = 0; i < SCHEDULER_THREAD_COUNT; ++i) {
        scheduler_contexts[i] = 0;
        thread_cpu_affinity[i] = -1;
        thread_running_on[i] = -1;
        thread_directory_phys[i] = kernel_dir;
        thread_kernel_stack_top[i] = default_kernel_stack;
    }
    /* §133: Slot 0 (BSP-Idle/Kernel-Thread) auf CPU 0 pinnen - belegt
       reserviert diesen Slot permanent, scheduler_on_tick wird ihn daher
       nie als Ziel waehlen. */
    thread_cpu_affinity[0] = 0;
    thread_running_on[0] = 0;

    scheduler_thread1_runs = 0;
    scheduler_thread2_runs = 0;

    uint32_t frame1 = scheduler_create_frame((uint32_t)scheduler_thread1);
    if (frame1 == 0) return;
    scheduler_contexts[1] = frame1;

    uint32_t frame2 = scheduler_create_frame((uint32_t)scheduler_thread2);
    if (frame2 == 0) return;
    scheduler_contexts[2] = frame2;

    scheduler_frames_ready = 1;
}

/* EINWEG-Freigabe des echten Taskwechsels (siehe scheduler.h) - erst
   aufzurufen, wenn nichts im Aufrufer mehr sequentiell weiterlaufen
   muss, danach kann jeder Timer-Tick die aktuelle Ausfuehrung permanent
   zugunsten von scheduler_thread1/2 verdraengen. */
void scheduler_enable(void) {
    scheduler_enabled = 1;
}

uint32_t scheduler_on_tick(uint32_t frame_ptr) {
    if (!scheduler_enabled) return frame_ptr;

    int32_t previous_slot;
    int32_t current = scheduler_current_thread;

    if (current == -1) {
        /* CPU war idle - Slot 0 nur als Suchstartpunkt, kein Frame zu sichern. */
        previous_slot = 0;
    } else {
        scheduler_contexts[current] = frame_ptr;
        thread_running_on[current] = -1;
        previous_slot = current;
    }

    /* RT/CFS-Bruecke (2026-11-27, Vision-"verdrahte alles"-Auftrag,
       volle Ersetzung statt reinem Zusatzgewicht - siehe
       project_vision_wiring_scheduler_rt_cfs.md fuer die volle
       Begruendung inkl. der zwei dabei gefundenen, hier bereits
       behobenen Gefahren: Verhungerungsluecke bei nur 8 RT/CFS-Plaetzen
       fuer >20 reale Slots [behoben durch RT_CAPACITY/CFS_CAPACITY=
       SCHEDULER_THREAD_COUNT], und der Elapsed/Weight-Rundung-auf-Null
       Bug bei woertlich 1 Tick Elapsed-Wert [behoben durch das feste
       CFS_VRUNTIME_QUANTUM unten]. rt_table[i].owner/cfs_table[i].owner
       tragen hier bewusst die ECHTE scheduler_contexts[]-Slot-Nummer
       statt einer PID - das IST die Bruecke zwischen beiden
       Nummernraeumen. Bei leerer RT/CFS-Tabelle (unveraendert bis zum
       ersten scheduler_admit_slot()-Aufruf) liefern beide Picks sofort
       -1 und das Verhalten ist exakt wie vorher: reiner Round-Robin. */
    int32_t selected = -1;
    int32_t via_rt_slot = -1;
    int32_t via_cfs_slot = -1;

    uint32_t rt_pick;
    if (rt_select_next(&rt_pick) == 0) {
        uint32_t candidate = rt_table[rt_pick].owner;
        if (candidate != 0 && candidate < SCHEDULER_THREAD_COUNT &&
            scheduler_contexts[candidate] != 0 && thread_running_on[candidate] == -1 &&
            (thread_cpu_affinity[candidate] == -1 || thread_cpu_affinity[candidate] == 0)) {
            selected = (int32_t)candidate;
            via_rt_slot = (int32_t)rt_pick;
        }
    }

    if (selected == -1) {
        uint32_t cfs_pick;
        if (cfs_pick_next(&cfs_pick) == 0) {
            uint32_t candidate = cfs_table[cfs_pick].owner;
            if (candidate != 0 && candidate < SCHEDULER_THREAD_COUNT &&
                scheduler_contexts[candidate] != 0 && thread_running_on[candidate] == -1 &&
                (thread_cpu_affinity[candidate] == -1 || thread_cpu_affinity[candidate] == 0)) {
                selected = (int32_t)candidate;
                via_cfs_slot = (int32_t)cfs_pick;
            }
        }
    }

    int32_t search_start = previous_slot;
    int32_t slot = previous_slot;
    while (selected == -1) {
        slot = (slot + 1 >= (int32_t)SCHEDULER_THREAD_COUNT) ? 0 : slot + 1;
        if (slot == search_start) break; /* alle Slots geprueft, keiner passt */

        if (thread_cpu_affinity[slot] != -1 && thread_cpu_affinity[slot] != 0) continue;
        if (thread_running_on[slot] != -1) continue;
        if (scheduler_contexts[slot] == 0) continue;

        selected = slot;
        break;
    }

    if (selected != -1) {
        if (via_rt_slot != -1) {
            /* Reine Beobachtung/Statistik (Miss-Counter) - keine
               Deadline-Auffrischung vorhanden, siehe SCHEDULER_DEFAULT_
               PRIORITY-Kommentar oben: deshalb bewusst kein dauerhafter
               Produktions-Verwender von RT, der Zweig bleibt aber echt
               funktionsfaehig und getestet. */
            rt_check_deadline((uint32_t)via_rt_slot, resilience_global_tick());
        }
        if (via_cfs_slot != -1) {
            /* CFS_VRUNTIME_QUANTUM statt der rohen "1 Tick pro Aufruf":
               cfs_update_vruntime() teilt elapsed_ticks durch das Gewicht
               (1..256) - mit elapsed=1 wuerde jede ganzzahlige Division
               bei Gewicht>1 IMMER auf 0 abrunden (vruntime wuerde nie
               steigen, derselbe kleinste Index wuerde fuer immer
               gewinnen - real genauso eine Verhungerungs-Falle wie die
               Kapazitaetsluecke oben, nur spaeter beim Testen gefunden).
               1000 ist gross genug, dass selbst das maximale Gewicht 256
               noch einen von 0 verschiedenen Fortschritt (>=3) ergibt. */
            cfs_update_vruntime((uint32_t)via_cfs_slot, CFS_VRUNTIME_QUANTUM);
        }

        scheduler_current_thread = selected;
        thread_running_on[selected] = 0;

        /* Echter Adressraumwechsel (siehe scheduler.h-Hinweis): nur
           tatsaechlich reloaden, wenn sich der Adressraum des neu
           eingelasteten Slots vom zuletzt aktiven unterscheidet - erspart
           einen unnoetigen TLB-Flush beim Wechsel zwischen zwei Slots mit
           demselben (meist: Kernel-Basis-)Adressraum. */
        uint32_t target_dir = thread_directory_phys[selected];
        /* `ring3_enter()` wechselt den CR3 ausserhalb des Schedulers. Der
           bislang nur intern fortgeschriebene Cache kann deshalb beim
           allerersten Tick noch "Kernel-Directory" melden, obwohl die CPU
           real im Bootstrap-Userspace-Directory laeuft. Vergleiche mit
           paging_root_physical(), der einzigen Quelle fuer den aktuell
           per paging_switch_address_space() gesetzten Adressraum. Sonst
           wird gerade beim ersten Ring-3->Scheduler-Handoff der notwendige
           Rueckwechsel zum Kernel-Adressraum uebersprungen. */
        uint32_t active_dir = paging_root_physical();
        if (target_dir != 0 && target_dir != active_dir) {
            paging_switch_address_space(target_dir);
        }

        /* Eigenes ESP0 fuer diesen Slot in die TSS schreiben (siehe
           ring3.h fuer die volle Begruendung) - unverzichtbar, sobald
           MEHR ALS EIN Ring-3-Slot gleichzeitig laeuft: ein aus Ring 3
           kommender Interrupt laedt IMMER SS0:ESP0 aus der (einzigen)
           TSS, bevor der Trap-Frame gesichert wird - ohne slot-eigenes
           ESP0 wuerden zwei nacheinander unterbrochene Ring-3-Prozesse
           denselben Landeplatz teilen und sich gegenseitig
           ueberschreiben. Fuer Ring-0-Slots wirkungslos (ESP0 wird dort
           nie gelesen), daher keine Fallunterscheidung noetig. */
        uint32_t target_stack = thread_kernel_stack_top[selected];
        if (target_stack != 0 && target_stack != scheduler_active_kernel_stack_top) {
            ring3_set_kernel_stack(target_stack);
            scheduler_active_kernel_stack_top = target_stack;
        }

        return scheduler_contexts[selected];
    }

    /* Kein kompatibler Slot gefunden. */
    if (current == -1) {
        return frame_ptr; /* war idle, bleibt idle */
    }
    thread_running_on[previous_slot] = 0;
    scheduler_current_thread = previous_slot;
    return frame_ptr; /* gleicher Thread laeuft unveraendert weiter */
}

int scheduler_claim_dynamic_slot(uint32_t entry_point, int32_t cpu_affinity, uint32_t *out_slot) {
    for (uint32_t slot = 1; slot < SCHEDULER_THREAD_COUNT; ++slot) {
        if (scheduler_contexts[slot] != 0) continue;

        uint32_t context = scheduler_create_frame(entry_point);
        if (context == 0) return -1;

        scheduler_contexts[slot] = context;
        thread_cpu_affinity[slot] = cpu_affinity;
        thread_running_on[slot] = -1;
        /* Startet im Kernel-Basis-Adressraum, nicht im Adressraum eines
           etwaigen fruheren Belegers dieses Slots (siehe
           scheduler_release_dynamic_slot) - ein Prozess, der einen
           eigenen Adressraum braucht, ruft danach explizit
           scheduler_set_slot_directory() auf. */
        thread_directory_phys[slot] = paging_kernel_directory_physical();
        /* Ring-0-Slot: braucht kein eigenes ESP0 (kein Privilegwechsel
           beim Interrupt), bleibt aber konsistent auf dem globalen
           Boot-Kernel-Stack, nicht auf einem etwaigen fruheren ESP0-Wert
           dieses Slots (analog zur CR3-Zuruecksetzung oben). */
        thread_kernel_stack_top[slot] = (uint32_t)(uintptr_t)stack_top;
        *out_slot = slot;
        /* Bei RT/CFS anmelden (siehe scheduler_admit_slot()) - Fehlschlag
           ist NICHT fatal (Slot bleibt einfach unregistriert, faellt auf
           den alten Round-Robin-Fallback zurueck), daher Rueckgabewert
           bewusst ignoriert. */
        scheduler_admit_slot(slot, SCHEDULER_DEFAULT_PRIORITY, QOS_CLASS_NORMAL);
        return 0;
    }
    return -1;
}

int scheduler_claim_dynamic_user_slot(uint32_t entry_point, uint32_t user_stack_top,
                                       uint32_t code_selector, uint32_t data_selector,
                                       int32_t cpu_affinity, uint32_t directory_phys,
                                       uint32_t kernel_stack_top, uint32_t *out_slot) {
    for (uint32_t slot = 1; slot < SCHEDULER_THREAD_COUNT; ++slot) {
        if (scheduler_contexts[slot] != 0) continue;

        uint32_t context = scheduler_create_user_frame(entry_point, user_stack_top,
                                                         code_selector, data_selector);
        if (context == 0) return -1;

        scheduler_contexts[slot] = context;
        thread_cpu_affinity[slot] = cpu_affinity;
        thread_running_on[slot] = -1;
        thread_directory_phys[slot] = directory_phys;
        thread_kernel_stack_top[slot] = kernel_stack_top;
        *out_slot = slot;
        scheduler_admit_slot(slot, SCHEDULER_DEFAULT_PRIORITY, QOS_CLASS_NORMAL);
        return 0;
    }
    return -1;
}

void scheduler_release_dynamic_slot(uint32_t slot) {
    if (slot == 0 || slot >= SCHEDULER_THREAD_COUNT) return;
    scheduler_withdraw_slot(slot);
    scheduler_contexts[slot] = 0;
    thread_cpu_affinity[slot] = -1;
    thread_running_on[slot] = -1;
    thread_directory_phys[slot] = paging_kernel_directory_physical();
    thread_kernel_stack_top[slot] = (uint32_t)(uintptr_t)stack_top;
}

uint32_t scheduler_context_at(uint32_t slot) {
    if (slot >= SCHEDULER_THREAD_COUNT) return 0;
    return scheduler_contexts[slot];
}

int32_t scheduler_affinity_at(uint32_t slot) {
    if (slot >= SCHEDULER_THREAD_COUNT) return -1;
    return thread_cpu_affinity[slot];
}

int32_t scheduler_running_on_at(uint32_t slot) {
    if (slot >= SCHEDULER_THREAD_COUNT) return -1;
    return thread_running_on[slot];
}

void scheduler_set_slot_directory(uint32_t slot, uint32_t directory_phys) {
    if (slot >= SCHEDULER_THREAD_COUNT) return;
    thread_directory_phys[slot] = directory_phys;
}

uint32_t scheduler_slot_directory(uint32_t slot) {
    if (slot >= SCHEDULER_THREAD_COUNT) return 0;
    return thread_directory_phys[slot];
}

/* Bootstrap-Lock NUR fuer das unten beschriebene Zeitfenster - siehe
   dort fuer die vollstaendige Begruendung (echtes, vor dieser Aenderung
   unentdecktes Race Condition zwischen diesem Selbsttest und einem
   realen Timer-Interrupt). */
static volatile uint32_t scheduler_self_test_lock = SYNC_SPIN_UNLOCKED;

int scheduler_self_test(void) {
    if (scheduler_frames_ready != 1) return -1;
    if (scheduler_contexts[1] == 0 || scheduler_contexts[2] == 0) return -1;

    /* Frame-Inhalt pruefen (EIP/CS/EFLAGS an den erwarteten Offsets). */
    uint32_t *f1 = (uint32_t *)scheduler_contexts[1];
    if (f1[14] != (uint32_t)scheduler_thread1) return -1;
    if (f1[15] != CODE_SEGMENT) return -1;
    if (f1[16] != 0x00000202u) return -1;

    /* ECHTES RACE CONDITION, hier behoben (2026-11-27, gefunden bei der
       Untersuchung einer sporadischen, manchmal sogar dauerhaften Boot-
       Verzoegerung "im Timer-/Interrupt-Bereich"): zum Zeitpunkt dieses
       Aufrufs laufen bereits seit kmain.c's timer_initialize()+
       interrupt_enable() (weit frueher im Boot) ECHTE PIT-IRQ0-Ticks -
       interrupt_enable() wird nie wieder zurueckgenommen. Unten wird
       scheduler_enabled KURZZEITIG auf 1 gesetzt, um scheduler_on_tick()
       synchron und deterministisch zweimal direkt aufzurufen. OHNE
       Interrupt-Sperre kann GENAU IN DIESEM Fenster ein REALER PIT-Tick
       dazwischenfunken und seinerseits scheduler_on_tick() ueber den
       Interrupt-Pfad aufrufen - mit denselben globalen Variablen
       (scheduler_current_thread/thread_running_on/scheduler_contexts),
       die der Selbsttest gerade synchron manipuliert. Da der Boot-Thread
       (dieser Aufruf hier) selbst NIE ein registrierter Scheduler-Slot
       ist (scheduler_current_thread bleibt bis zum spaeteren, echten
       scheduler_enable()-Handoff -1, siehe scheduler.h), wuerde ein
       solcher Wettlauf-Treffer den unterbrechenden Interrupt-Rueckweg
       dauerhaft in scheduler_thread1/2 statt zurueck in diesen Selbsttest
       lenken - der Boot-Thread verliert seinen Kontext fuer immer, OHNE
       Absturz, nur sichtbar als Verzoegerung/Haengenbleiben genau an
       dieser Stelle. Der Treffer ist selten (PIT taktet alle ~10ms, das
       Zeitfenster hier ist wenige Mikrosekunden lang), was exakt die
       beobachtete Sporadik erklaert. Fix: ECHTE Interrupt-Sperre (nicht
       nur ein Lock-Wort - es gibt noch keinen zweiten Kern, der hier
       konkurrieren koennte, die Gefahr ist ausschliesslich der
       Interrupt-Pfad auf DIESER CPU) fuer die GESAMTE Dauer der
       scheduler_enabled=1-Manipulation, inklusive des abschliessenden
       scheduler_initialize()-Resets. sync_spin_lock_irqsave() liefert
       dafuer exakt das richtige Primitiv (cli + gesichertes EFLAGS, hier
       nur als IRQ-Schalter genutzt - der Lock selbst kann auf dieser
       einzigen CPU nie contended sein). */
    uint32_t self_test_irq_flags = sync_spin_lock_irqsave(&scheduler_self_test_lock);

    /* Beweis, dass scheduler_on_tick() beim Slot-Wechsel wirklich das
       Hardware-CR3 mitwechselt (siehe scheduler.h-Hinweis oben): Slot 1
       und Slot 2 bekommen zwei frische, unabhaengige Adressraeume
       zugewiesen, dann wird zweimal direkt getickt. scheduler_on_tick()
       selbst ist bis zum echten scheduler_enable() ein No-Op (eigene
       fruehe Sperre, siehe dort) - fuer DIESEN gezielten Test wird sie
       kurzzeitig scharf geschaltet und am Ende, zusammen mit allem
       anderen, per scheduler_initialize() wieder auf 0 zurueckgesetzt,
       BEVOR der Rest des Boots fortfaehrt (echter Taskwechsel bleibt bis
       zum spaeteren, eigentlichen scheduler_enable()-Aufruf inaktiv). Nach
       jedem Wechsel MUSS paging_root_physical() exakt den Adressraum des
       gerade eingelasteten Slots widerspiegeln. */
    uint32_t kernel_dir = paging_kernel_directory_physical();
    uint32_t dir_a, dir_b;
    if (paging_create_address_space(&dir_a) != 0) {
        sync_spin_unlock_irqrestore(&scheduler_self_test_lock, self_test_irq_flags);
        return -1;
    }
    if (paging_create_address_space(&dir_b) != 0) {
        sync_spin_unlock_irqrestore(&scheduler_self_test_lock, self_test_irq_flags);
        return -1;
    }
    scheduler_set_slot_directory(1, dir_a);
    scheduler_set_slot_directory(2, dir_b);
    scheduler_current_thread = -1;
    thread_running_on[1] = -1;
    thread_running_on[2] = -1;
    scheduler_enabled = 1;

    uint32_t frame_a = scheduler_on_tick(0);
    if (frame_a != scheduler_contexts[1]) {
        scheduler_initialize();
        sync_spin_unlock_irqrestore(&scheduler_self_test_lock, self_test_irq_flags);
        return -1;
    }
    if (paging_root_physical() != dir_a) {
        scheduler_initialize();
        sync_spin_unlock_irqrestore(&scheduler_self_test_lock, self_test_irq_flags);
        return -1;
    }

    uint32_t frame_b = scheduler_on_tick(frame_a);
    if (frame_b != scheduler_contexts[2]) {
        scheduler_initialize();
        sync_spin_unlock_irqrestore(&scheduler_self_test_lock, self_test_irq_flags);
        return -1;
    }
    if (paging_root_physical() != dir_b) {
        scheduler_initialize();
        sync_spin_unlock_irqrestore(&scheduler_self_test_lock, self_test_irq_flags);
        return -1;
    }

    scheduler_initialize(); /* setzt scheduler_enabled auch wieder auf 0 */

    /* Ab hier ist scheduler_enabled wieder 0 - ein realer Tick waere
       wieder ein harmloses No-Op. Die Sperre kann also schon vor den
       beiden letzten, rein lesenden Pruefungen fallen; sie bewusst erst
       jetzt (statt frueher) zu loesen vereinfacht nur den Code (ein
       einziger Entsperrpunkt fuer den Erfolgsfall), ohne das Zeitfenster
       der eigentlichen Gefahr zu verlaengern. */
    sync_spin_unlock_irqrestore(&scheduler_self_test_lock, self_test_irq_flags);

    if (paging_root_physical() != kernel_dir) return -1;
    if (scheduler_slot_directory(1) != kernel_dir || scheduler_slot_directory(2) != kernel_dir) return -1;

    return 0;
}

/* --------------------------------------------------------------------- */
/* Work-Stealing-Scheduler                                                */
/* --------------------------------------------------------------------- */

typedef struct {
    uint32_t head;
    uint32_t tail;
    uint32_t count;
    uint32_t cpu_mask;
    uint32_t flags;
    uint32_t steal_count;
} ws_slot_t;

static ws_slot_t ws_slot_queues[WS_SLOT_COUNT];
static ws_task_entry_t ws_task_storage[WS_SLOT_COUNT][WS_QUEUE_DEPTH];
static int ws_initialized = 0;
static uint32_t ws_total_steals = 0;

void worksteal_initialize(void) {
    for (uint32_t i = 0; i < WS_SLOT_COUNT; ++i) {
        ws_slot_queues[i] = (ws_slot_t){0};
        ws_slot_queues[i].cpu_mask = 0xFFFFFFFFu; /* keine harte Affinitaet bekannt */
        for (uint32_t j = 0; j < WS_QUEUE_DEPTH; ++j) {
            ws_task_storage[i][j] = (ws_task_entry_t){0};
        }
    }
    ws_initialized = 1;
    ws_total_steals = 0;
}

int worksteal_enqueue(uint32_t slot, const ws_task_entry_t *task) {
    if (slot >= WS_SLOT_COUNT) return -1;
    ws_slot_t *q = &ws_slot_queues[slot];
    if (q->count >= WS_QUEUE_DEPTH) return -1;

    ws_task_storage[slot][q->tail] = *task;
    q->tail = (q->tail + 1 >= WS_QUEUE_DEPTH) ? 0 : q->tail + 1;
    ++q->count;
    return 0;
}

int worksteal_try_steal(uint32_t victim_slot, uint32_t thief_slot, ws_task_entry_t *out_task) {
    if (victim_slot >= WS_SLOT_COUNT || thief_slot >= WS_SLOT_COUNT) return -1;
    if (victim_slot == thief_slot) return -1;

    ws_slot_t *victim = &ws_slot_queues[victim_slot];
    if (victim->count == 0) return -1;

    ws_task_entry_t *task = &ws_task_storage[victim_slot][victim->head];

    if (task->flags & WS_TASK_FLAG_RT) return -1; /* RT-Bit: niemals stehlen */
    if (task->flags & WS_TASK_FLAG_HARD_AFF) {
        if ((ws_slot_queues[thief_slot].cpu_mask & task->cpu_mask) == 0) return -1;
    }

    *out_task = *task;
    victim->head = (victim->head + 1 >= WS_QUEUE_DEPTH) ? 0 : victim->head + 1;
    --victim->count;
    ++victim->steal_count;
    ++ws_total_steals;
    return 0;
}

int worksteal_self_test(void) {
    if (ws_initialized != 1) return -1;
    if (ws_slot_queues[0].count != 0) return -1;

    ws_task_entry_t normal_task = {(uint32_t)scheduler_thread1 /* Platzhalter-Entry */, 1, 0xFFFFFFFFu, 0};
    if (worksteal_enqueue(0, &normal_task) != 0) return -1;
    if (ws_slot_queues[0].count != 1) return -1;

    ws_task_entry_t rt_task = {(uint32_t)scheduler_thread2, 1, 0xFFFFFFFFu, WS_TASK_FLAG_RT};
    if (worksteal_enqueue(1, &rt_task) != 0) return -1;

    ws_task_entry_t stolen;
    if (worksteal_try_steal(1, 0, &stolen) == 0) return -1; /* RT-Schutz: muss fehlschlagen */

    if (worksteal_try_steal(0, 1, &stolen) != 0) return -1;

    if (ws_slot_queues[0].count != 0) return -1;

    return 0;
}

/* --------------------------------------------------------------------- */
/* RT-Scheduler (EDF / FIFO)                                             */
/* --------------------------------------------------------------------- */

void rt_scheduler_initialize(void) {
    for (uint32_t i = 0; i < RT_CAPACITY; ++i) {
        rt_table[i] = (rt_record_t){0};
    }
    rt_next_id = 0;
    rt_miss_count = 0;
    rt_ready = 1;
}

int rt_task_register(uint32_t owner, uint32_t deadline_ticks, uint32_t priority,
                      uint32_t policy, uint32_t *out_slot) {
    for (uint32_t i = 0; i < RT_CAPACITY; ++i) {
        if (rt_table[i].state == RT_STATE_FREE) {
            rt_table[i].id = rt_next_id++;
            rt_table[i].owner = owner;
            rt_table[i].state = RT_STATE_READY;
            rt_table[i].deadline = deadline_ticks;
            rt_table[i].priority = priority;
            rt_table[i].policy = policy;
            *out_slot = i;
            return 0;
        }
    }
    return -1;
}

int rt_select_next(uint32_t *out_slot) {
    int32_t best_slot = -1;
    uint32_t best_deadline = 0xFFFFFFFFu;

    for (uint32_t i = 0; i < RT_CAPACITY; ++i) {
        if (rt_table[i].state != RT_STATE_READY) continue;
        if (rt_table[i].policy == RT_POLICY_EDF) {
            if (rt_table[i].deadline < best_deadline) {
                best_deadline = rt_table[i].deadline;
                best_slot = (int32_t)i;
            }
        } else {
            /* FIFO: erster gefundener READY-Slot gewinnt. */
            if (best_slot == -1) {
                best_slot = (int32_t)i;
            }
        }
    }

    if (best_slot == -1) return -1;
    *out_slot = (uint32_t)best_slot;
    return 0;
}

int rt_check_deadline(uint32_t slot, uint32_t current_tick) {
    if (slot >= RT_CAPACITY) return -1;
    if (rt_table[slot].state == RT_STATE_FREE) return -1;
    if (current_tick <= rt_table[slot].deadline) return 0;
    ++rt_miss_count;
    return -1;
}

void rt_task_release(uint32_t slot) {
    if (slot >= RT_CAPACITY) return;
    rt_table[slot] = (rt_record_t){0};
}

int rt_scheduler_self_test(void) {
    if (rt_ready != 1) return -1;

    uint32_t slot_a;
    if (rt_task_register(1, 1000, 0, RT_POLICY_EDF, &slot_a) != 0) return -1;

    uint32_t slot_b;
    if (rt_task_register(2, 500, 0, RT_POLICY_EDF, &slot_b) != 0) return -1;

    uint32_t selected;
    if (rt_select_next(&selected) != 0) return -1;
    if (selected != slot_b) return -1; /* fruehere Deadline gewinnt */

    if (rt_check_deadline(slot_b, 300) != 0) return -1; /* 300 <= 500: ok */
    if (rt_check_deadline(slot_b, 600) == 0) return -1; /* 600 > 500: miss */
    if (rt_miss_count != 1) return -1;

    /* AUFRAEUMEN (2026-11-27, wichtig): rt_table ist jetzt dieselbe,
       echte Tabelle, die scheduler_on_tick() bei jedem Tick befragt
       (siehe RT_CAPACITY-Kommentar in scheduler.h). slot_a/slot_b tragen
       hier die synthetischen "PIDs" 1/2, die mit den echten
       scheduler_contexts[]-Slots 1/2 (scheduler_thread1/2) KOLLIDIEREN
       wuerden - ohne diese Freigabe wuerde der Selbsttest fuer immer
       zwei falsche, nie neu berechnete Deadlines in der Produktions-
       Tabelle hinterlassen und scheduler_thread2 dauerhaft bevorzugen,
       alles andere verhungert. */
    rt_task_release(slot_a);
    rt_task_release(slot_b);

    return 0;
}

/* --------------------------------------------------------------------- */
/* Fair-Scheduler (CFS-Analogon)                                          */
/* --------------------------------------------------------------------- */

void cfs_initialize(void) {
    for (uint32_t i = 0; i < CFS_CAPACITY; ++i) {
        cfs_table[i] = (cfs_record_t){0};
    }
    cfs_next_id = 0;
    cfs_ready = 1;
}

int cfs_task_enqueue(uint32_t owner, uint32_t weight, uint32_t *out_slot) {
    for (uint32_t i = 0; i < CFS_CAPACITY; ++i) {
        if (cfs_table[i].state == CFS_STATE_FREE) {
            cfs_table[i].id = cfs_next_id++;
            cfs_table[i].state = CFS_STATE_RUNNABLE;
            cfs_table[i].owner = owner;
            cfs_table[i].vruntime = 0;
            cfs_table[i].weight = weight;
            cfs_table[i].last_run = 0;
            *out_slot = i;
            return 0;
        }
    }
    return -1;
}

int cfs_pick_next(uint32_t *out_slot) {
    uint32_t best_vruntime = 0xFFFFFFFFu;
    int32_t best_slot = -1;

    for (uint32_t i = 0; i < CFS_CAPACITY; ++i) {
        if (cfs_table[i].state != CFS_STATE_RUNNABLE) continue;
        if (cfs_table[i].vruntime < best_vruntime) {
            best_vruntime = cfs_table[i].vruntime;
            best_slot = (int32_t)i;
        }
    }

    if (best_slot == -1) return -1;
    *out_slot = (uint32_t)best_slot;
    return 0;
}

void cfs_update_vruntime(uint32_t slot, uint32_t elapsed_ticks) {
    if (slot >= CFS_CAPACITY) return;
    if (cfs_table[slot].state == CFS_STATE_FREE) return;

    uint32_t weight = cfs_table[slot].weight;
    uint32_t delta = (weight != 0) ? (elapsed_ticks / weight) : elapsed_ticks;
    cfs_table[slot].vruntime += delta;
    cfs_table[slot].last_run = resilience_global_tick();
}

void cfs_task_release(uint32_t slot) {
    if (slot >= CFS_CAPACITY) return;
    cfs_table[slot] = (cfs_record_t){0};
}

int cfs_self_test(void) {
    if (cfs_ready != 1) return -1;

    uint32_t slot_a, slot_b;
    if (cfs_task_enqueue(1, 1, &slot_a) != 0) return -1;
    if (cfs_task_enqueue(2, 2, &slot_b) != 0) return -1;

    uint32_t selected;
    if (cfs_pick_next(&selected) != 0) return -1; /* beide vruntime=0, kleinster Index */

    cfs_update_vruntime(slot_a, 10); /* 10 / weight=1 = 10 */
    if (cfs_pick_next(&selected) != 0) return -1;
    if (selected != slot_b) return -1; /* vruntime 0 < 10 */

    /* AUFRAEUMEN - siehe rt_scheduler_self_test()-Kommentar: dieselbe
       Kollisionsgefahr mit den echten Slots 1/2 (owner=1/2), seit
       cfs_table die echte, von scheduler_on_tick() befragte Produktions-
       tabelle ist. */
    cfs_task_release(slot_a);
    cfs_task_release(slot_b);

    return 0;
}

/* --------------------------------------------------------------------- */
/* QoS-Scheduler                                                         */
/* --------------------------------------------------------------------- */

typedef struct {
    uint32_t id;
    uint32_t qos_class;
    uint32_t budget;
    uint32_t max_budget;
    uint32_t used;
} qos_record_t;

static qos_record_t qos_table[QOS_CLASS_COUNT];
static int qos_ready = 0;
static uint32_t qos_epoch = 0;
static uint32_t qos_throttled = 0;

void qos_initialize(void) {
    static const uint32_t budgets[QOS_CLASS_COUNT] = {100, 70, 40, 10};
    for (uint32_t i = 0; i < QOS_CLASS_COUNT; ++i) {
        qos_table[i].id = i;
        qos_table[i].qos_class = i;
        qos_table[i].budget = budgets[i];
        qos_table[i].max_budget = budgets[i];
        qos_table[i].used = 0;
    }
    qos_ready = 1;
    qos_epoch = 0;
    qos_throttled = 0;
}

int qos_consume(uint32_t qos_class) {
    if (qos_class >= QOS_CLASS_COUNT) return -1;
    qos_record_t *q = &qos_table[qos_class];
    if (q->budget == 0) {
        ++qos_throttled;
        return -1;
    }
    --q->budget;
    ++q->used;
    return 0;
}

void qos_new_epoch(void) {
    for (uint32_t i = 0; i < QOS_CLASS_COUNT; ++i) {
        qos_table[i].budget = qos_table[i].max_budget;
    }
    ++qos_epoch;
}

int qos_query(uint32_t qos_class, uint32_t *out_budget, uint32_t *out_max) {
    if (qos_class >= QOS_CLASS_COUNT) return -1;
    *out_budget = qos_table[qos_class].budget;
    *out_max = qos_table[qos_class].max_budget;
    return 0;
}

int qos_self_test(void) {
    if (qos_ready != 1) return -1;

    uint32_t budget, max;
    if (qos_query(QOS_CLASS_RT, &budget, &max) != 0) return -1;
    if (budget != 100) return -1;

    for (uint32_t i = 0; i < 100; ++i) {
        qos_consume(QOS_CLASS_RT);
    }
    if (qos_consume(QOS_CLASS_RT) == 0) return -1; /* ausgeschoepft */
    if (qos_throttled != 1) return -1;

    qos_new_epoch();
    if (qos_query(QOS_CLASS_RT, &budget, &max) != 0) return -1;
    if (budget != 100) return -1;
    if (qos_epoch != 1) return -1;

    return 0;
}

#define SCHED_RT_THRESHOLD 200u

int scheduler_admit_task(uint32_t owner, uint32_t priority, uint32_t qos_class, uint32_t *out_slot) {
    if (priority >= SCHED_RT_THRESHOLD) {
        uint32_t deadline = resilience_global_tick() + 500u;
        return rt_task_register(owner, deadline, priority, RT_POLICY_EDF, out_slot);
    }

    if (qos_consume(qos_class) != 0) return -1;

    uint32_t weight = (priority >= 256u) ? 1u : (256u - priority);
    if (weight < 1u) weight = 1u;

    return cfs_task_enqueue(owner, weight, out_slot);
}

int scheduler_admit_slot(uint32_t slot, uint32_t priority, uint32_t qos_class) {
    if (slot == 0 || slot >= SCHEDULER_THREAD_COUNT) return -1;
    uint32_t policy_slot;
    /* owner = die echte Slot-Nummer (siehe scheduler.h-Kommentar) - das
       ist die gesamte Bruecke. */
    return scheduler_admit_task(slot, priority, qos_class, &policy_slot);
}

void scheduler_withdraw_slot(uint32_t slot) {
    if (slot == 0 || slot >= SCHEDULER_THREAD_COUNT) return;
    for (uint32_t i = 0; i < RT_CAPACITY; ++i) {
        if (rt_table[i].state != RT_STATE_FREE && rt_table[i].owner == slot) {
            rt_task_release(i);
        }
    }
    for (uint32_t i = 0; i < CFS_CAPACITY; ++i) {
        if (cfs_table[i].state != CFS_STATE_FREE && cfs_table[i].owner == slot) {
            cfs_task_release(i);
        }
    }
}
