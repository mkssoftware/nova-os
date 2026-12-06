/* NovaOS C-Kernel - §011 System Call Interface (Port aus integration32.inc,
   NPSPEC-KERNEL-0011).

   WICHTIG: `sysenter_entry` (echter SYSENTER-Trampolin, baut einen zu
   isr_common identischen synthetischen Frame auf und ruft syscall_dispatch)
   und `syscall_dispatch`/`syscall_handler_query_abi` (Dispatch-Logik
   selbst, haengt an `syscall_frame`/userspace-Puffern) sind NICHT portiert:
   es gibt noch keine Ring-3-Userspace-Ausfuehrung, die SYSENTER ausloesen
   koennte, und `syscall_dispatch` ist ohnehin in io_qos32.inc definiert
   (noch nicht portiert). Deshalb werden die IA32_SYSENTER_*-MSRs auch NICHT
   programmiert (haette sonst auf eine nicht existierende Trampolin-Adresse
   gezeigt) - `syscall_sysenter_available` spiegelt nur die CPUID-Erkennung.
   `syscall_validate_user_range` kommt eigentlich aus io_qos32.inc, wird
   hier aber portiert, da `syscall_manager_self_test` sie direkt braucht. */
#ifndef NOVA_SYSCALL_H
#define NOVA_SYSCALL_H

#include <stdint.h>

/* Bootstrap-Userspace-Fenster (NPSPEC, io_qos32.inc): 0x400000-0x404000. */
#define USER_ADDRESS_MIN 0x00400000u
#define USER_ADDRESS_MAX 0x00404000u

#define SYSCALL_CALL_DEPTH_MAX 8u

#define SYSCALL_STATUS_OK        0
#define SYSCALL_STATUS_ABI       (-1)
#define SYSCALL_STATUS_SIZE      (-4)
#define SYSCALL_STATUS_SERVICE   (-8)
#define SYSCALL_STATUS_OPERATION (-9)
#define SYSCALL_STATUS_POINTER   (-15)
#define SYSCALL_STATUS_SURFACE   (-16) /* surface.c hat die Operation abgelehnt (unbekanntes Handle/ungueltiger Zustand) */
#define SYSCALL_STATUS_CAP       (-17) /* Capability-Pruefung (cap.h/cap_core.c) hat die Operation abgelehnt (fail-closed) */

#define SYSCALL_ABI_VERSION   1u
#define SYSCALL_SERVICE_CORE  1u
#define SYSCALL_CORE_EXIT     1u
#define SYSCALL_CORE_READY    2u
/* Fuer Ring-3-Code ohne eigenen Zugriff auf display.c/time.c/powermgr.c
   (siehe ushell/shell_main.c, ushell/startmenu_main.c): EDI/ESI liefern
   bei GET_DISPLAY_INFO Breite/Hoehe, bei GET_TIME Stunde/Minute (aus der
   CMOS-RTC - ein Ring-3-Prozess hat keine IOPB-Freigabe fuer die noetigen
   in/out-Befehle, siehe ring3.c's TSS-Setup "keine IOPB"). TOGGLE_START_
   MENU/GET_START_MENU_VISIBLE bilden zusammen ein winziges, rein
   kernelseitiges Sichtbarkeits-Flag (KEIN Fenster mehr, siehe
   syscall.c) - die Taskbar (Start-Klick) schaltet es um, der separate
   Startmenue-Prozess fragt es jeden Umlauf ab und zeigt/verbirgt seine
   EIGENE Surface entsprechend (GUI_OP_COMMIT/_HIDE) - echte, minimale
   Zwei-Prozess-Koordination ohne eine volle IPC-Anbindung fuer Ring 3
   zu brauchen. SHUTDOWN ruft powermgr.c's bereits vorhandene, geordnete
   Abschaltsequenz auf (siehe desktop_shell.c's fruehere, jetzt entfernte
   Shutdown-Klick-Behandlung). */
#define SYSCALL_CORE_GET_DISPLAY_INFO      3u
#define SYSCALL_CORE_GET_TIME              4u
#define SYSCALL_CORE_TOGGLE_START_MENU     5u
#define SYSCALL_CORE_GET_START_MENU_VISIBLE 6u
#define SYSCALL_CORE_SHUTDOWN              7u
/* Gleiches Sichtbarkeits-Flag-Muster wie TOGGLE_START_MENU/_GET_START_
   MENU_VISIBLE (2026-11-19, Dateiexplorer-On-Demand-Start): der
   Startmenue-Prozess (ushell/startmenu_main.c) ruft TOGGLE_EXPLORER beim
   Klick auf den "Dateiexplorer"-Eintrag, der Explorer-Prozess (ushell/
   explorer_main.c) fragt GET_EXPLORER_VISIBLE jeden Umlauf ab und zeigt/
   verbirgt seine EIGENE Surface entsprechend (GUI_OP_COMMIT/_HIDE) -
   echte Zwei-Prozess-Koordination ohne volle IPC, exakt wie beim
   Startmenue selbst. */
#define SYSCALL_CORE_TOGGLE_EXPLORER        8u
#define SYSCALL_CORE_GET_EXPLORER_VISIBLE   9u
/* Gleiches Sichtbarkeits-Flag-Muster fuer die Systemeinstellungen
   (2026-11-19, ushell/settings_main.c). */
#define SYSCALL_CORE_TOGGLE_SETTINGS        10u
#define SYSCALL_CORE_GET_SETTINGS_VISIBLE   11u
/* Liefert ECHTE Systeminformationen fuer die Einstellungs-Oberflaeche -
   KEINE erfundenen Werte (siehe NovaOS-GUI-Verbot von "erfundenen
   Hardwareinformationen"). EDI = aktuell freie physische Rahmen
   (pmm_frame_count() - dieser PMM ist ein Freilisten-Stack, dessen
   Zaehler exakt die Anzahl noch freier Rahmen ist, siehe pmm.c), ESI =
   PMM_PAGE_SIZE (4096) - der Aufrufer multipliziert selbst, damit kein
   32-Bit-Byte-Overflow im Kernel verdeckt wird. Kein "Gesamtspeicher"-
   Feld, da der PMM dafuer aktuell keinen separaten, von Allokationen
   unabhaengigen Zaehler fuehrt - nur echte, sofort verfuegbare Werte
   anzeigen, nichts schaetzen oder erfinden. */
#define SYSCALL_CORE_GET_SYSTEM_INFO        12u
/* Freiwilliger Verzicht auf den Rest des aktuellen Zeitscheiben-Anteils
   (2026-11-19) - ruft direkt dieselbe Umschaltlogik wie ein echter
   Timer-Tick auf (scheduler_on_tick(), siehe scheduler.c), nur
   synchron per Syscall statt beim naechsten Interrupt ausgeloest.
   Ersetzt die bisherigen "for(volatile spin<400000){}"-Busy-Wait-
   Schleifen in den Ring-3-Desktop-Prozessen (ushell-Verzeichnis) - ein
   Prozess, der gerade nichts zu tun hat, gibt die CPU jetzt ECHT
   frei, statt leere Iterationen zu emulieren. Kein Rueckgabewert in
   EAX noetig - der zurueckgegebene Frame-Zeiger ist bereits die
   gesamte "Antwort" (entweder derselbe Frame, falls kein anderer
   Slot bereitstand, oder der eines anderen Prozesses). */
#define SYSCALL_CORE_YIELD                  13u

/* Benachrichtigungs-Toast fuer ein ECHTES, bereits abgeschlossenes
   Ereignis eines Ring-3-Clients (NPSPEC-SHELL-NOTIFY-0001/0002,
   desktop_shell.c's notify_push()/notify_tick() - Letzteres laeuft
   bereits dauerhaft in desktop_shell_thread_body(), nur bisher nie
   ausgeloest). EDX = eine der NOTIFY_EVENT_*-Konstanten - BEWUSST kein
   roher Text-Pointer vom Aufrufer: der Kernel waehlt selbst aus einer
   festen Liste ehrlicher, vorab bekannter Meldungen, keine beliebige
   Zeichenkette aus Ring 3 landet ungeprueft im Benachrichtigungs-
   Rendering. Ein Ring-3-Prozess ruft dies NUR nach einer tatsaechlich
   bereits erfolgreichen Operation auf (siehe explorer_main.c) - niemals
   vorab/optimistisch, sonst waere die Meldung eine Taeuschung. */
#define SYSCALL_CORE_NOTIFY                 14u
#define NOTIFY_EVENT_FOLDER_CREATED          1u
#define NOTIFY_EVENT_FILE_DELETED            2u

/* Gleiches Sichtbarkeits-Flag-Muster wie TOGGLE_START_MENU/_GET_START_
   MENU_VISIBLE (2026-11-20, erste echte Einstellung in settings_main.c):
   die Settings-App schaltet um, die Taskbar (ushell/shell_main.c) fragt
   jeden Umlauf ab und blendet sich entsprechend ein/aus (siehe dortigen
   Kommentar zum Auto-Hide-Zustandsautomaten). */
#define SYSCALL_CORE_TOGGLE_AUTOHIDE        15u
#define SYSCALL_CORE_GET_AUTOHIDE_ENABLED   16u

/* NovaLang-Bootstrap (2026-11-21, novalang/specifications/ Phase A-Fund):
   bis hierher gab es KEINEN Ring-3-Syscall fuer freie Textausgabe -
   SYSCALL_CORE_NOTIFY (oben) gibt bewusst nur eine feste Enum-Liste
   fester Meldungen aus, kein roher Pointer. NovaLangs erstes End-to-End-
   Testprogramm ("Hello NovaLang", Masterauftrag Abschnitt 28) braucht
   aber echte, vom Programm selbst gewaehlte Textausgabe fuer Console.
   WriteLine() - deshalb dieser neue, bewusst minimale Syscall: EDX =
   Pointer auf die Bytes (Ring-3-Adresse, per syscall_validate_user_
   range() geprueft, NIE ungeprueft dereferenziert), ESI = Laenge.
   Schreibt die Bytes 1:1 (keine automatische Formatierung/kein
   automatischer Zeilenumbruch - der Aufrufer haengt "\r\n" selbst an,
   falls gewuenscht, wie es NovaLangs Codegen fuer WriteLine tut) auf
   die serielle Konsole (serial.c, SMP-sicher per dortigem Spinlock).
   Laenge wird hart auf SYSCALL_DEBUG_WRITE_MAX_LEN gekappt (DoS-Schutz:
   ein einzelner Syscall darf den Kernel nicht beliebig lange blockieren,
   siehe syscall.c-Dispatch). KEINE Capability-Pruefung (analog YIELD/
   NOTIFY: reine Diagnose-/Debugausgabe, kein privilegierter Zugriff auf
   fremde Ressourcen, anders als z.B. SHUTDOWN). */
#define SYSCALL_CORE_DEBUG_WRITE             17u
#define SYSCALL_DEBUG_WRITE_MAX_LEN         1024u

/* NovaShell-Vorarbeit (2026-11-22, novalang/project_novashell.md Phase-A-
   Fund "Prozess-Spawn-Syscall fehlt komplett"): `nef_load_and_spawn()`
   existierte bisher NUR als kernelinterne C-Funktion (von kmain.c fuer
   alle NEF-Testprogramme aufgerufen, immer mit loader_pid=1/Kernel).
   Dieser Syscall macht sie Ring-3-aufrufbar, fuer NovaShells `run`-
   Befehl. EDX = Pointer auf syscall_spawn_args_t (Ring-3-Adresse, per
   syscall_validate_user_range() geprueft wie bei den VFS-Syscalls).
   loader_pid wird bewusst NICHT vom Aufrufer uebergeben, sondern IMMER
   auf den AUFRUFENDEN Prozess selbst (caller_pid) gesetzt - dasselbe
   Confinement-Prinzip wie bei NEF_FLAG_DYNAMIC_LIBRARY-Importen
   (nef_loader.h-Kommentar zur CAPABILITIES-Section): ein Prozess kann
   dem neu gestarteten Programm nie mehr Rechte verschaffen als er
   selbst hat, UND braucht selbst SECURITY_CAP_FS_READ, um die Zieldatei
   overhaupt oeffnen zu koennen (nef_load_and_spawn() prueft das intern
   bereits per vfsapi.h) - deshalb KEINE zusaetzliche, eigene Capability-
   Pruefung fuer SPAWN selbst noetig. */
#define SYSCALL_CORE_SPAWN                   18u

typedef struct {
    uint32_t path_addr;
    uint32_t path_len;
    uint32_t result_pid; /* out */
} syscall_spawn_args_t;

/* Capability-Registry (2026-11-27, kernel/newkernel/capreg.h) - macht
   capreg_register_process() Ring-3-aufrufbar: ein laufender NEF-Prozess
   kann sich selbst als Anbieter einer Vision-Capability eintragen.
   state wird DIREKT auf CAPREG_STATE_LOADED gesetzt (nicht REGISTERED) -
   anders als capreg_register() fuer eingebaute Kernel-Capabilities gibt
   es hier KEINE Discovery-vor-Ausfuehrung-Phase: da NEF (bewusst, siehe
   feedback_nef_format_frozen.md) KEIN Manifest-Format bekommt, kann der
   Kernel von einer Capability eines NEF-Programms erst erfahren, NACHDEM
   dessen Code bereits laeuft und diesen Syscall selbst aufruft - der
   Code ist zu diesem Zeitpunkt also per Definition schon geladen. Das
   ist eine bewusste, dauerhafte Architekturgrenze dieses Ansatzes, keine
   voruebergehende Luecke. owner_pid wird NICHT vom Aufrufer uebergeben,
   sondern IMMER auf caller_pid gesetzt (gleiches Confinement-Prinzip wie
   bei SYSCALL_CORE_SPAWN) - und beim Prozessende automatisch wieder
   entfernt (process_reap() -> capreg_release_owned(), siehe process.c).
   EDX = Pointer auf syscall_capreg_register_args_t. */
#define SYSCALL_CORE_CAPABILITY_REGISTER      19u

typedef struct {
    uint32_t name_addr;
    uint32_t name_len;
    uint32_t input_type;
    uint32_t output_type;
    uint32_t required_security_caps;
    uint32_t out_id; /* out */
} syscall_capreg_register_args_t;

/* Macht capreg_mark_active_owned()/_mark_idle_owned() Ring-3-aufrufbar -
   ein NEF-Prozess kann damit seiner per SYSCALL_CORE_CAPABILITY_REGISTER
   angemeldeten Capability den echten Laufzeit-Zustand ACTIVE (waehrend
   er die beworbene Funktion tatsaechlich ausfuehrt) bzw. wieder LOADED
   (danach) geben - derselbe Vision-Abschnitt-11-Lebenszyklus, der fuer
   die eingebauten Kernel-Capabilities bereits in svgicon.c/render2d.c/
   novafs.c verdrahtet ist (siehe capreg.h), jetzt auch fuer
   Prozess-Capabilities. EDX = Capability-ID, ESI = Richtung (0 =
   aktivieren, 1 = wieder inaktiv). owner_pid wird NICHT vom Aufrufer
   uebergeben, sondern IMMER caller_pid - capreg_mark_*_owned() lehnt
   jede ID ab, die nicht diesem Prozess gehoert (gleiches Confinement-
   Prinzip wie bei SYSCALL_CORE_CAPABILITY_REGISTER). */
#define SYSCALL_CORE_CAPABILITY_ACTIVATE      20u
#define SYSCALL_CAPABILITY_DIRECTION_ACTIVE   0u
#define SYSCALL_CAPABILITY_DIRECTION_IDLE     1u

/* Macht capreg_resolve_best_chain() (kernel/newkernel/capreg.h, Vision
   Abschnitt 4 - objektive Ketten-Bewertung) Ring-3-aufrufbar: ein
   NEF-Prozess kann damit fragen "welche Capability sollte ich zuerst
   aufrufen, um aus input_type letztlich target_type zu erhalten" - der
   erste echte Verbraucher der Ketten-Bewertung ausserhalb des Kernels
   selbst. Liefert bewusst NUR die erste ID der besten Kette plus deren
   Laenge/Bewertung zurueck, NICHT die komplette Pfad-ID-Liste - ein
   Mechanismus, mit dem ein Ring-3-Prozess eine beliebige Capability-ID
   tatsaechlich AUFRUFT, existiert noch nicht (eigenes, groesseres
   Folgeprojekt), ein mehrelementiges Array ueber das enge
   Syscall-Pointer-Fenster (siehe feedback_syscall_pointer_window.md)
   zurueckzugeben waere also Vorgriff auf eine Faehigkeit, die es noch
   nicht gibt. Die Pfad-Rekursion selbst laeuft komplett auf dem
   Kernel-Stack, nie in einem Ring-3-Puffer. EDX = Pointer auf
   syscall_capreg_resolve_args_t. */
#define SYSCALL_CORE_CAPABILITY_RESOLVE        21u

typedef struct {
    uint32_t input_type;
    uint32_t target_type;
    uint32_t out_first_id;  /* out: ID der zuerst aufzurufenden Capability */
    uint32_t out_chain_len; /* out */
    uint32_t out_score;     /* out */
} syscall_capreg_resolve_args_t;

/* NPSPEC-DISPLAY-ARCH-0003/0004 (Display-Protokoll/Client-Kommunikation),
   reduziert auf einen festen Satz Operationen ueber denselben int-0x80-
   Dispatch-Mechanismus wie SYSCALL_SERVICE_CORE (NICHT ueber die globale
   ipc.c-Queue - siehe surface.h fuer die Begruendung: deren Queue hat keine
   Client-Adressierung, fuer einen Request/Response-Pfad ungeeignet).
   Parameter-Uebergabe ueber zusaetzliche Trap-Frame-Register (siehe
   syscall.c): EDX = x|(y<<16), ESI = w|(h<<16) fuer CREATE_SURFACE; EDX =
   Handle fuer ATTACH_BUFFER/COMMIT/DESTROY. Rueckgabe: EAX = Status, EDI =
   neues Handle (nur bei CREATE_SURFACE). Der Pixel-Puffer liegt IMMER an
   der festen virtuellen Adresse RING3_GUI_BUFFER_VADDR (ring3.h) - OHNE
   Konflikt zwischen mehreren Clients, da jeder Prozess seit
   paging_create_address_space() einen eigenen Adressraum hat (dieselbe
   virtuelle Adresse meint dort jeweils eine eigene physische Seite). Der
   Dispatch loest sie EINMALIG auf die physische Adresse auf, noch
   waehrend das CR3 des Aufrufers aktiv ist - die bleibt danach unter
   JEDEM CR3 gueltig (siehe syscall.c). */
#define SYSCALL_SERVICE_GUI       2u
#define GUI_OP_CREATE_SURFACE     1u
#define GUI_OP_ATTACH_BUFFER      2u
#define GUI_OP_COMMIT             3u
#define GUI_OP_DESTROY            4u
/* Wie surface.h's surface_hide(): Surface bleibt bestehen (Inhalt/Handle
   gueltig), wird aber vom Compositor uebersprungen, bis GUI_OP_COMMIT sie
   erneut sichtbar macht - billiger als GUI_OP_DESTROY+erneutes
   GUI_OP_CREATE_SURFACE/_ATTACH_BUFFER fuer haeufig ein-/ausgeblendete
   Fenster wie das Startmenue (siehe ushell/startmenu_main.c). EDX =
   Handle. */
#define GUI_OP_HIDE               6u

/* NPSPEC-WINDOW-MANAGEMENT-0004 (Min/Maximize) + -0009 (Fullscreen), ueber
   denselben SYSCALL_SERVICE_GUI-Namespace statt eines eigenen Services
   (konsistent mit der window.c-Architekturentscheidung: ein Window ist nur
   Surface+Metadaten, kein eigenstaendiges Objekt mit eigenem Protokoll).
   EDX = Window-Handle (wie bei ATTACH/COMMIT/DESTROY), ESI = eine der
   GUI_WINDOW_STATE_*-Konstanten. */
#define GUI_OP_WINDOW_SET_STATE    5u
#define GUI_WINDOW_STATE_MINIMIZE   1u
#define GUI_WINDOW_STATE_MAXIMIZE   2u
#define GUI_WINDOW_STATE_FULLSCREEN 3u
#define GUI_WINDOW_STATE_RESTORE    4u

/* NPSPEC-WINDOW-MANAGEMENT-0003 (Verschieben): fuer Clients, die ihre
   eigene Kopfzeile statt der System-Titelleiste zeichnen (explorer_main.c/
   settings_main.c - decorated=0, siehe GUI_OP_CREATE_SURFACE-Kommentar in
   syscall.c) und deshalb nicht von input.c's Titelleisten-Drag erfasst
   werden. EDX = Window-Handle, ESI = neue Position (x | y<<16, identische
   Packung wie GUI_OP_CREATE_SURFACEs EDX) - der Client erkennt per eigenem
   INPUT_OP_POLL selbst, wann ein Ziehen auf seiner Kopfzeile beginnt/endet,
   und ruft diesen Syscall bei jeder Positionsaenderung waehrend des Ziehens
   auf. Der Kernel prueft wie bei allen handle-basierten GUI-Operationen,
   dass das Window dem aus dem aktiven CR3 ermittelten Aufrufer gehoert. */
#define GUI_OP_MOVE                7u

/* Liefert die AKTUELLE Breite/Hoehe eines Windows (EDI = Breite, ESI =
   Hoehe, identisches Register-Muster wie SYSCALL_CORE_GET_DISPLAY_INFO)
   - fuer Clients, die per Eckgriff (input.c) interaktiv in der Groesse
   veraendert werden koennen (explorer_main.c/settings_main.c) und ihre
   Inhaltsflaeche deshalb jeden Umlauf neu an die tatsaechliche Groesse
   anpassen muessen, statt blind mit einer Kompilierzeit-Konstante zu
   zeichnen. EDX = Window-Handle, gleiche Besitzpruefung wie GUI_OP_MOVE. */
#define GUI_OP_GET_RECT            8u

/* Aktiviert die zentrale Nova-Liquid-Glass-Fensterdarstellung. EDX =
   eigenes Window-Handle, ESI = RGB-Akzentfarbe. Die Anwendung liefert
   keine vorberechnete Dekoration; der Compositor bleibt verantwortlich. */
#define GUI_OP_SET_APPEARANCE      9u

/* Nur fuer synthetische Dispatch-Selbsttests, die im Kernel-Adressraum
   laufen und deshalb keine process.c-PID aus ihrem CR3 ableiten koennen.
   Echte Ring-3-Aufrufe verwenden immer process_find_by_cr3() und werden
   dadurch pro Prozess getrennt autorisiert. */
#define SYSCALL_KERNEL_TEST_PID 1u

/* NPSPEC-FILESYSTEM-NAMESPACE-0002/-PERMISSION-0001/NPSPEC-POLICY-
   SYSTEMWRITE-0001 (Port aus vfs32.inc), ueber vfsapi.c (siehe dort fuer
   den Scope-Hinweis zur Fehlercode-Reduktion). Wire-Protokoll: EDX =
   Zeiger auf eine der syscall_vfs_*_args_t-Strukturen im Bootstrap-
   Userspace-Fenster [USER_ADDRESS_MIN, USER_ADDRESS_MAX) - anders als
   SYSCALL_SERVICE_GUI's reinen Register-Parametern, da VFS-Operationen
   variable Pfad-/Puffer-Adressen UND -Laengen gleichzeitig brauchen, die
   nicht mehr in die verbleibenden Trap-Frame-Register passen. Es gibt
   KEIN separates Bounce-Page/copy-from-user (siehe vfsapi.h) - Zeiger
   werden nach syscall_validate_user_range() direkt dereferenziert.
   Rueckgabe: EAX = 0 oder ein negativer VFSAPI_STATUS_*-Code (direkt
   durchgereicht, siehe vfsapi.h) bzw. SYSCALL_STATUS_POINTER/_OPERATION
   fuer Dispatch-eigene Fehler (ungueltiger Args-/Puffer-Zeiger,
   unbekannte Operation). *-Felder mit Out-Parametern (z.B.
   result_handle) werden direkt in der User-Struktur aktualisiert - kein
   zusaetzlicher Rueckkopier-Schritt noetig, da keine echte Bounce-Kopie
   existiert. */
#define SYSCALL_SERVICE_VFS       3u
#define VFS_OP_LOOKUP             1u
#define VFS_OP_READ               2u
#define VFS_OP_WRITE              3u
#define VFS_OP_CREATE             4u
#define VFS_OP_READ_DIRECTORY     5u
#define VFS_OP_QUERY              6u
#define VFS_OP_DELETE             7u
#define VFS_OP_RENAME             8u
#define VFS_OP_CLOSE              9u

typedef struct {
    uint32_t dir_handle;
    uint32_t path_addr;
    uint32_t path_len;
    uint32_t flags;
    uint32_t result_handle; /* out */
} syscall_vfs_lookup_args_t;

typedef struct {
    uint32_t handle;
    uint32_t buffer_addr;
    uint32_t offset;
    uint32_t length;
    uint32_t transferred; /* out */
} syscall_vfs_io_args_t;

typedef struct {
    uint32_t dir_handle;
    uint32_t name_addr;
    uint32_t name_len;
    uint32_t object_type;
    uint32_t result_handle; /* out */
} syscall_vfs_create_args_t;

typedef struct {
    uint32_t dir_handle;
    uint32_t index;
    uint32_t entry_addr; /* vfsapi_dir_entry_t* */
} syscall_vfs_read_dir_args_t;

typedef struct {
    uint32_t handle;
    uint32_t info_addr; /* vfsapi_info_t* */
} syscall_vfs_query_args_t;

typedef struct {
    uint32_t dir_handle;
    uint32_t name_addr;
    uint32_t name_len;
} syscall_vfs_delete_args_t;

typedef struct {
    uint32_t src_dir_handle;
    uint32_t src_name_addr;
    uint32_t src_name_len;
    uint32_t dst_dir_handle;
    uint32_t dst_name_addr;
    uint32_t dst_name_len;
} syscall_vfs_rename_args_t;

typedef struct {
    uint32_t handle;
} syscall_vfs_close_args_t;

/* NPSPEC-INPUT-EVENT-0001..0004 (Port aus input.h ueber eine duenne
   Dispatch-Schicht, analog zu SYSCALL_SERVICE_VFS -> vfsapi.c). EDX
   zeigt wie bei VFS auf eine Args-Struktur im Bootstrap-Userspace-Fenster
   [USER_ADDRESS_MIN, USER_ADDRESS_MAX). Es gibt nur eine Operation -
   Polling statt eines Push-Modells, da dieser Kernel keinen Mechanismus
   hat, um einen schlafenden Ring-3-Client aktiv aufzuwecken (kein
   Wait/Notify-Syscall-Aequivalent portiert) - ein Client fragt also in
   einer eigenen Schleife wiederholt ab, ob ein neues Event vorliegt.
   has_event==0 bedeutet "Warteschlange aktuell leer", nicht ein Fehler -
   EAX bleibt in diesem Fall trotzdem SYSCALL_STATUS_OK. cursor_x/y
   werden bei JEDEM Poll-Aufruf aktualisiert (auch ohne neues Event), da
   ein Client die aktuelle Zeigerposition unabhaengig von einzelnen
   MOUSE_MOVE-Deltas kennen muss. */
#define SYSCALL_SERVICE_INPUT 4u
#define INPUT_OP_POLL         1u

typedef struct {
    uint32_t has_event; /* out: 1 = Event vorhanden, 0 = Warteschlange leer */
    uint32_t type;      /* out: input_event_type_t, nur gueltig wenn has_event!=0 */
    uint32_t timestamp_ticks;
    uint32_t key_vkey;
    uint32_t modifiers;
    int32_t mouse_dx, mouse_dy;
    uint32_t mouse_buttons;
    uint32_t cursor_x, cursor_y; /* out: immer gueltig, siehe oben */
} syscall_input_poll_args_t;

void syscall_manager_initialize(void);
int syscall_manager_self_test(void); /* 0 = ok */

/* 0 = gueltig (liegt vollstaendig in [USER_ADDRESS_MIN, USER_ADDRESS_MAX],
   kein Overflow, length!=0), -1 = ungueltig. */
int syscall_validate_user_range(uint32_t addr, uint32_t length);

/* Wertet einen von interrupt_dispatch_c (Vektor 0x80) hereingereichten
   Trap-Frame aus (Layout exakt wie in interrupt_isr.asm erzeugt: EAX an
   Byte-Offset 44 = Service, EBX an 32 = Operation, ECX an 40 =
   ABI-Version). Fuer SYSCALL_SERVICE_CORE/SYSCALL_CORE_READY wird nur
   EAX (Status) gesetzt und derselbe Frame zurueckgegeben (iretd kehrt
   nach Ring 3 zurueck). Fuer SYSCALL_CORE_EXIT wird der Frame so
   umgeschrieben (EIP/CS/EFLAGS), dass iretd statt dessen nach Ring 0
   zu einer dedizierten Rueckkehrstelle wechselt - eine echte
   Privilegstufen-Rueckkehr per Frame-Rewrite (1:1 wie im alten ASM
   `syscall_dispatch`, NPSPEC-KERNEL-0011 / io_qos32.inc, reduziert auf
   SYSCALL_SERVICE_CORE). Gibt den (ggf. umgeschriebenen) Frame-Zeiger
   zurueck. */
uint32_t syscall_dispatch(uint32_t frame_ptr);

/* NPSPEC-SECURITY-CAPABILITY-0001: erste echte Laufzeit-Verdrahtung des
   bis dahin nie ausserhalb seiner eigenen Selbsttests aufgerufenen §103
   Capability Frameworks (cap.h/cap_core.c). Vergibt dem gegebenen Prozess
   (per PID) das Shutdown-Capability - gedacht fuer GENAU den Prozess, der
   den Shutdown-Button zeichnet (siehe ushell_process_initialize()). 0 =
   Erfolg, -1 wenn cap.c voll/nicht initialisiert. Erneuter Aufruf ERSETZT
   den vorherigen Inhaber (keine Mehrfachvergabe vorgesehen - dieser
   Kernel hat genau einen Shutdown-Button). */
int syscall_grant_shutdown_capability(uint32_t pid);

/* Zweite cap_core-Verdrahtung nach demselben Muster: vergibt dem
   gegebenen Prozess ein Delegations-Capability fuer die vier
   SYSCALL_CORE_TOGGLE_*-Operationen (Defense in Depth zusaetzlich zur
   flachen SECURITY_CAP_DISPLAY_SYSTEM_UI-Bitmaske). Anders als Shutdown
   koennen hier bis zu 5 Prozesse gleichzeitig Inhaber sein (feste
   Tabelle, SYSCALL_DISPLAY_UI_CAP_CAPACITY). Idempotent: ein pid, der
   bereits eingetragen ist, wird nicht doppelt angelegt. 0 = Erfolg,
   -1 wenn cap.c voll/nicht initialisiert oder die Tabelle voll ist. */
int syscall_grant_display_ui_capability(uint32_t pid);

/* Testbarer Kern der SYSCALL_CORE_SHUTDOWN-Autorisierungspruefung, von
   syscall_dispatch() UND vom Selbsttest genutzt (der Selbsttest darf den
   echten syscall_dispatch()-Pfad fuer SHUTDOWN nicht durchlaufen - der
   kehrt im Erfolgsfall nicht zurueck). 1 = autorisiert, 0 = verweigert
   (keine Vergabe erfolgt, caller_cr3 gehoert zu keinem bekannten Prozess,
   oder der bekannte Prozess ist nicht der Capability-Inhaber). */
int syscall_shutdown_authorized(uint32_t caller_cr3);

/* Direkte C-Gegenstuecke zu SYSCALL_CORE_TOGGLE_START_MENU/_TOGGLE_
   EXPLORER fuer Aufrufer, die bereits im Kernel laufen (input.c's
   Tastatur-Kurzbefehle Super/Super+E) - siehe syscall.c fuer die
   Begruendung, warum hier kein echter Syscall-Trap noetig ist. */
void syscall_toggle_start_menu_from_kernel(void);
void syscall_toggle_explorer_from_kernel(void);

/* Reine Introspektion derselben beiden Flags, fuer input.c's Selbsttest
   (synthetische Super/Super+E-Events, ohne echten Syscall-Trap). */
int syscall_start_menu_visible_value(void);
int syscall_explorer_visible_value(void);

#endif
