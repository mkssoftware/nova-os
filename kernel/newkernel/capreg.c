/* NovaOS C-Kernel - Capability Registry. Siehe capreg.h fuer Scope und
   Abgrenzung zu den bestehenden Security-Cap-Mechanismen.

   Spinlock (2026-11-27, seit capreg_mark_active()/_mark_idle() aus
   ECHTEN Laufzeit-Hotpaths wie render2d_blit() aufgerufen werden, nicht
   mehr nur zur Boot-Zeit aus einem einzigen Kontext): IRQ-sicherer
   Spinlock nach demselben Muster wie serial.c (siehe dortigen
   Dateikopf) - schuetzt die gesamte Tabelle gegen echte Nebenlaeufigkeit
   zwischen Threads/Prozessen und Interrupt-Kontext. Keine Funktion ruft
   eine andere capreg_*-Funktion auf, WAEHREND sie den Lock haelt (das
   waere ein Selbst-Deadlock, da der Lock hier nicht rekursiv ist). */
#include "capreg.h"
#include "security.h"
#include "sync.h"

static capreg_record_t capreg_table[CAPREG_CAPACITY];
/* Statisch bereits auf 1 (NICHT 0) initialisiert - 0 bleibt ueberall in
   dieser Datei "ungueltig/frei". process_manager_self_test() (process.c)
   registriert inzwischen bereits VOR capreg_initialize() eine echte,
   prozessgebundene Capability (Boot-Reihenfolge in kmain.c, siehe dort) -
   ohne diesen Default waere deren allererste ID faelschlich 0. */
static uint32_t capreg_next_id = 1;
static int capreg_ready = 0;
static volatile uint32_t capreg_lock = SYNC_SPIN_UNLOCKED;

void capreg_initialize(void) {
    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        capreg_table[i] = (capreg_record_t){0};
    }
    capreg_next_id = 1; /* 0 bleibt "ungueltig" */
    capreg_ready = 1;
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
}

int capreg_register(const char *name, uint32_t input_type, uint32_t output_type,
                     uint32_t required_security_caps, uint32_t *out_id) {
    if (name == 0 || out_id == 0) return -1;

    uint32_t len = 0;
    while (name[len] != '\0') {
        ++len;
        if (len >= CAPREG_NAME_MAX) return -1; /* inkl. Platz fuer Nullbyte */
    }

    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        if (capreg_table[i].id != 0) continue;

        capreg_record_t *rec = &capreg_table[i];
        rec->id = capreg_next_id++;
        for (uint32_t c = 0; c <= len; ++c) {
            rec->name[c] = (uint8_t)name[c];
        }
        rec->input_type = input_type;
        rec->output_type = output_type;
        rec->required_security_caps = required_security_caps;
        rec->state = CAPREG_STATE_REGISTERED;

        *out_id = rec->id;
        sync_spin_unlock_irqrestore(&capreg_lock, flags);
        return 0;
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
    return -1;
}

int capreg_find_compatible(uint32_t type, uint32_t *out_ids, uint32_t out_capacity,
                            uint32_t *out_count) {
    if (out_ids == 0 || out_capacity == 0 || out_count == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    uint32_t found = 0;
    for (uint32_t i = 0; i < CAPREG_CAPACITY && found < out_capacity; ++i) {
        if (capreg_table[i].id == 0) continue;
        if (capreg_table[i].input_type != type) continue;

        /* NUR REGISTERED->DISCOVERED befoerdern (erste Entdeckung).
           Fortgeschrittenere Laufzeit-Zustaende (LOADED/ACTIVE/CACHED)
           NICHT zurueckstufen - sonst wuerde eine blosse Graph-Abfrage
           (z.B. aus capreg_resolve_best_chain()) den genauen
           Laufzeit-Zustand zerstoeren, den die Bewertung in
           capreg_score_chain() auswerten soll. Bug gefunden+behoben
           2026-11-27 beim ersten echten Ranking-Selbsttest. */
        if (capreg_table[i].state == CAPREG_STATE_REGISTERED) {
            capreg_table[i].state = CAPREG_STATE_DISCOVERED;
        }
        out_ids[found] = capreg_table[i].id;
        ++found;
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);

    *out_count = found;
    return 0;
}

int capreg_get(uint32_t id, capreg_record_t *out_record) {
    if (id == 0 || out_record == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        if (capreg_table[i].id == id) {
            *out_record = capreg_table[i];
            sync_spin_unlock_irqrestore(&capreg_lock, flags);
            return 0;
        }
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
    return -1;
}

int capreg_unregister(uint32_t id) {
    if (id == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        if (capreg_table[i].id == id) {
            capreg_table[i] = (capreg_record_t){0};
            sync_spin_unlock_irqrestore(&capreg_lock, flags);
            return 0;
        }
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
    return -1;
}

int capreg_register_process(const char *name, uint32_t input_type, uint32_t output_type,
                             uint32_t required_security_caps, uint32_t owner_pid,
                             uint32_t *out_id) {
    if (name == 0 || out_id == 0 || owner_pid == 0) return -1;

    uint32_t len = 0;
    while (name[len] != '\0') {
        ++len;
        if (len >= CAPREG_NAME_MAX) return -1;
    }

    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        if (capreg_table[i].id != 0) continue;

        capreg_record_t *rec = &capreg_table[i];
        rec->id = capreg_next_id++;
        for (uint32_t c = 0; c <= len; ++c) {
            rec->name[c] = (uint8_t)name[c];
        }
        rec->input_type = input_type;
        rec->output_type = output_type;
        rec->required_security_caps = required_security_caps;
        /* LOADED statt REGISTERED - siehe syscall.h SYSCALL_CORE_
           CAPABILITY_REGISTER und capreg.h-Kommentar: der aufrufende
           Prozess-Code ist per Definition schon resident/laufend. */
        rec->state = CAPREG_STATE_LOADED;
        rec->owner_pid = owner_pid;

        *out_id = rec->id;
        sync_spin_unlock_irqrestore(&capreg_lock, flags);
        return 0;
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
    return -1;
}

uint32_t capreg_release_owned(uint32_t owner_pid) {
    if (owner_pid == 0) return 0; /* 0 bleibt fuer Kernel-Builtins reserviert */

    uint32_t released = 0;
    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        if (capreg_table[i].id != 0 && capreg_table[i].owner_pid == owner_pid) {
            capreg_table[i] = (capreg_record_t){0};
            ++released;
        }
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
    return released;
}

int capreg_find_by_name(const char *name, uint32_t *out_id) {
    if (name == 0 || out_id == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        if (capreg_table[i].id == 0) continue;

        uint32_t c = 0;
        while (capreg_table[i].name[c] == (uint8_t)name[c] && name[c] != '\0' &&
               c < CAPREG_NAME_MAX) {
            ++c;
        }
        if (name[c] != '\0' || capreg_table[i].name[c] != 0) continue; /* kein vollstaendiger Treffer */

        *out_id = capreg_table[i].id;
        sync_spin_unlock_irqrestore(&capreg_lock, flags);
        return 0;
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
    return -1;
}

/* capreg_mark_active()/_mark_idle() - echte Laufzeit-Zustandsuebergaenge
   (Vision Abschnitt 11) fuer bereits im Kernel-Binary vorhandene
   (also immer schon "geladene") Capabilities: ACTIVE waehrend des
   tatsaechlichen Aufrufs der zugrundeliegenden Funktion, danach zurueck
   zu CACHED ("inaktiv, noch geladen" - passend, da der Code weiterhin
   im Binary resident bleibt, nicht wie bei einer echten NEF-Capability
   entladen wird). Beide sind bewusst still/non-fatal: ein ungueltiges id
   (z.B. 0, wenn der Aufrufer vor capreg_register_builtins() lief) wird
   mit -1 beantwortet, OHNE den eigentlichen Aufruf zu beeinflussen -
   siehe die Aufrufstellen in svgicon.c/render2d.c/novafs.c. */
int capreg_mark_active(uint32_t id) {
    if (id == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        if (capreg_table[i].id == id) {
            capreg_table[i].state = CAPREG_STATE_ACTIVE;
            sync_spin_unlock_irqrestore(&capreg_lock, flags);
            return 0;
        }
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
    return -1;
}

int capreg_mark_idle(uint32_t id) {
    if (id == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        if (capreg_table[i].id == id) {
            capreg_table[i].state = CAPREG_STATE_CACHED;
            sync_spin_unlock_irqrestore(&capreg_lock, flags);
            return 0;
        }
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
    return -1;
}

/* Besitzergeschuetzte Varianten, siehe capreg.h-Kommentar. owner_pid==0
   wird nie als Treffer gewertet, selbst wenn ein Eintrag zufaellig
   owner_pid==0 haette (eingebaute Kernel-Capability) - ein Aufrufer MUSS
   immer seine eigene, echte PID uebergeben (syscall.c tut das bereits
   mit caller_pid, niemals 0). */
int capreg_mark_active_owned(uint32_t id, uint32_t owner_pid) {
    if (id == 0 || owner_pid == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        if (capreg_table[i].id == id) {
            if (capreg_table[i].owner_pid != owner_pid) {
                sync_spin_unlock_irqrestore(&capreg_lock, flags);
                return -1;
            }
            capreg_table[i].state = CAPREG_STATE_ACTIVE;
            sync_spin_unlock_irqrestore(&capreg_lock, flags);
            return 0;
        }
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
    return -1;
}

int capreg_mark_idle_owned(uint32_t id, uint32_t owner_pid) {
    if (id == 0 || owner_pid == 0) return -1;

    uint32_t flags = sync_spin_lock_irqsave(&capreg_lock);
    for (uint32_t i = 0; i < CAPREG_CAPACITY; ++i) {
        if (capreg_table[i].id == id) {
            if (capreg_table[i].owner_pid != owner_pid) {
                sync_spin_unlock_irqrestore(&capreg_lock, flags);
                return -1;
            }
            /* LOADED statt CACHED (anders als capreg_mark_idle() fuer
               die eingebauten Capabilities): der NEF-Prozess, der diese
               Capability anbietet, bleibt dabei resident/geladen (siehe
               capreg_register_process()-Kommentar) - "inaktiv, aber
               weiterhin geladen" IST hier exakt der schon erreichte
               LOADED-Zustand, nicht ein separater CACHED-Zustand. */
            capreg_table[i].state = CAPREG_STATE_LOADED;
            sync_spin_unlock_irqrestore(&capreg_lock, flags);
            return 0;
        }
    }
    sync_spin_unlock_irqrestore(&capreg_lock, flags);
    return -1;
}

/* Registriert die drei ECHTEN, bereits produktiv existierenden Ketten-
   glieder als dauerhafte Produktions-Metadaten. required_security_caps
   ist rein deklarativ (siehe capreg.h-Dateikopf) - svgicon_render()
   selbst prueft in der Praxis keine Security-Caps (reine Berechnung
   auf einem Stack-Puffer), waehrend render2d_blit() als Bildschirm-
   Schreibzugriff dieselbe Cap traegt, mit der bereits bestehende
   Display-Syscalls gated sind (siehe syscall.c,
   SECURITY_CAP_DISPLAY_SYSTEM_UI), und novafs_read() die bestehende
   Dateisystem-Lese-Cap. */
int capreg_register_builtins(void) {
    uint32_t id;

    if (capreg_register("SVG-Icon-Renderer", CAPREG_TYPE_IMAGE_SVG,
                         CAPREG_TYPE_PIXELBUFFER, 0u, &id) != 0) return -1;

    if (capreg_register("PixelBuffer-Anzeige", CAPREG_TYPE_PIXELBUFFER,
                         CAPREG_TYPE_NONE, SECURITY_CAP_DISPLAY_SYSTEM_UI, &id) != 0) return -1;

    if (capreg_register("NovaFS-Datei-Lesen", CAPREG_TYPE_NONE,
                         CAPREG_TYPE_BYTES, SECURITY_CAP_FS_READ, &id) != 0) return -1;

    /* Vierte Produktions-Capability (2026-11-27): Gegenstueck zum
       Lesen, daher Ein-/Ausgabetyp genau umgekehrt - BYTES hinein
       (die zu schreibenden Daten), NONE heraus (kein Rueckgabewert
       ausser Erfolg/Fehler). Gleiches Wrapper-Anbindungsmuster wie
       novafs_read() -> novafs_write() in novafs.c. */
    if (capreg_register("NovaFS-Datei-Schreiben", CAPREG_TYPE_BYTES,
                         CAPREG_TYPE_NONE, SECURITY_CAP_FS_WRITE, &id) != 0) return -1;

    return 0;
}

static int capreg_id_in_path(const uint32_t *visited, uint32_t visited_count, uint32_t id) {
    for (uint32_t i = 0; i < visited_count; ++i) {
        if (visited[i] == id) return 1;
    }
    return 0;
}

/* Rekursiver Tiefensuche-Schritt. visited[] haelt genau die IDs der
   bereits auf DIESEM Pfad benutzten Capabilities (Zyklenerkennung);
   path[] ist die bisher gefundene Kette. depth zaehlt beide Arrays. */
static int capreg_resolve_step(uint32_t current_type, uint32_t target_type,
                                uint32_t *path, uint32_t *visited, uint32_t depth,
                                uint32_t max_depth, uint32_t *out_len) {
    if (depth > 0 && current_type == target_type) {
        *out_len = depth;
        return 0;
    }
    if (depth >= max_depth) return -1;

    uint32_t candidates[CAPREG_CAPACITY];
    uint32_t count = 0;
    if (capreg_find_compatible(current_type, candidates, CAPREG_CAPACITY, &count) != 0) return -1;

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t id = candidates[i];
        if (capreg_id_in_path(visited, depth, id)) continue; /* Zyklus - diesen Zweig abbrechen */

        capreg_record_t rec;
        if (capreg_get(id, &rec) != 0) continue;

        path[depth] = id;
        visited[depth] = id;
        if (capreg_resolve_step(rec.output_type, target_type, path, visited,
                                 depth + 1, max_depth, out_len) == 0) {
            return 0;
        }
    }
    return -1;
}

int capreg_resolve_chain(uint32_t input_type, uint32_t target_type,
                          uint32_t *out_path_ids, uint32_t out_capacity,
                          uint32_t *out_len) {
    if (out_path_ids == 0 || out_capacity == 0 || out_len == 0) return -1;
    if (out_capacity > CAPREG_CAPACITY) return -1; /* siehe capreg.h: Tiefenbegrenzung */

    uint32_t visited[CAPREG_CAPACITY];
    return capreg_resolve_step(input_type, target_type, out_path_ids, visited,
                                0, out_capacity, out_len);
}

/* Bewertet eine GEFUNDENE Kette nach objektiven Kriterien (Vision
   Abschnitt 4: "Bewertung nach Benutzerabsicht" - siehe capreg.h fuer
   die ehrliche Einschraenkung: dieser Kernel hat noch KEINE echte
   Benutzerabsichts-Eingabe/UI, siehe docs/kernel/
   NOVAOS_VISION_GAP_ANALYSIS.md. Diese Funktion ersetzt NICHT ein
   kuenftiges Benutzerabsichts-Modell, sondern liefert objektive,
   schon jetzt sinnvolle Kriterien, auf denen ein solches Modell
   spaeter aufbauen kann):
   - Kuerzere Ketten sind besser (weniger Zwischenschritte, weniger
     potenzielle Fehlerquellen).
   - Capabilities, die bereits ACTIVE oder LOADED sind, sind besser als
     nur REGISTERED/DISCOVERED (kein "kalter Start" noetig - bei den
     eingebauten Capabilities ist das zwar architekturell irrelevant,
     weil deren Code ohnehin immer im Kernel-Binary resident ist, aber
     bei NEF-Prozess-Capabilities macht es einen echten Unterschied: ein
     bereits laufender, ACTIVE/LOADED-Prozess ist sofort nutzbar, ein nur
     REGISTERED/DISCOVERED-Prozess waere das theoretisch auch, aber das
     ist fuer eingebaute Capabilities, die diesen Pfad aktuell dominieren,
     noch nicht unterscheidbar - siehe Dateikopf fuer die ehrliche
     Einordnung als erster, objektiver Baustein).
   - Weniger angeforderte Security-Capabilities (Bitmaske) sind besser
     (Least-Privilege-Praeferenz) - rein deklarativ bewertet, wie der
     gesamte required_security_caps-Mechanismus (siehe capreg.h-
     Dateikopf), KEINE echte Rechtepruefung. */
static uint32_t capreg_score_chain(const uint32_t *path, uint32_t len) {
    uint32_t score = (len <= 10u) ? (100u - len * 10u) : 0u;

    for (uint32_t i = 0; i < len; ++i) {
        capreg_record_t rec;
        if (capreg_get(path[i], &rec) != 0) continue;

        if (rec.state == CAPREG_STATE_ACTIVE || rec.state == CAPREG_STATE_LOADED) {
            score += 5u;
        }

        uint32_t caps = rec.required_security_caps;
        while (caps != 0u) {
            if ((caps & 1u) != 0u) {
                score = (score > 0u) ? score - 1u : 0u;
            }
            caps >>= 1u;
        }
    }
    return score;
}

/* Wie capreg_resolve_step(), aber bricht NICHT beim ersten Treffer ab -
   durchsucht ALLE einfachen Pfade bis max_depth (dieselbe Zyklen-
   erkennung wie oben) und merkt sich den mit der hoechsten
   capreg_score_chain()-Bewertung. best_found zeigt an, ob ueberhaupt
   schon ein Treffer gefunden wurde (0 beim ersten Aufruf). */
static void capreg_resolve_step_best(uint32_t current_type, uint32_t target_type,
                                      uint32_t *path, uint32_t *visited, uint32_t depth,
                                      uint32_t max_depth, uint32_t *best_path,
                                      uint32_t *best_len, uint32_t *best_score,
                                      int *best_found) {
    if (depth > 0 && current_type == target_type) {
        uint32_t score = capreg_score_chain(path, depth);
        if (!*best_found || score > *best_score) {
            *best_found = 1;
            *best_score = score;
            *best_len = depth;
            for (uint32_t i = 0; i < depth; ++i) best_path[i] = path[i];
        }
        return; /* kein return hier heraus aus der Rekursion - der
                    Aufrufer (die Schleife unten) probiert trotzdem
                    weitere Kandidaten ab dieser Tiefe, es gibt aber auf
                    DIESEM current_type==target_type-Pfad nichts mehr
                    hinzuzufuegen, daher einfach zurueckkehren. */
    }
    if (depth >= max_depth) return;

    uint32_t candidates[CAPREG_CAPACITY];
    uint32_t count = 0;
    if (capreg_find_compatible(current_type, candidates, CAPREG_CAPACITY, &count) != 0) return;

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t id = candidates[i];
        if (capreg_id_in_path(visited, depth, id)) continue;

        capreg_record_t rec;
        if (capreg_get(id, &rec) != 0) continue;

        path[depth] = id;
        visited[depth] = id;
        capreg_resolve_step_best(rec.output_type, target_type, path, visited,
                                  depth + 1, max_depth, best_path, best_len,
                                  best_score, best_found);
    }
}

/* Findet - anders als capreg_resolve_chain() - nicht die ERSTE
   funktionierende Kette, sondern die nach capreg_score_chain()
   BESTBEWERTETE unter ALLEN moeglichen (bis out_capacity Hops). 0 =
   Erfolg (*out_len gesetzt, *out_score falls != 0 gesetzt), -1 wenn
   keine Kette existiert oder bei ungueltigen Parametern. */
int capreg_resolve_best_chain(uint32_t input_type, uint32_t target_type,
                               uint32_t *out_path_ids, uint32_t out_capacity,
                               uint32_t *out_len, uint32_t *out_score) {
    if (out_path_ids == 0 || out_capacity == 0 || out_len == 0) return -1;
    if (out_capacity > CAPREG_CAPACITY) return -1;

    uint32_t path[CAPREG_CAPACITY];
    uint32_t visited[CAPREG_CAPACITY];
    uint32_t best_score = 0;
    int best_found = 0;

    capreg_resolve_step_best(input_type, target_type, path, visited, 0, out_capacity,
                              out_path_ids, out_len, &best_score, &best_found);

    if (!best_found) return -1;
    if (out_score) *out_score = best_score;
    return 0;
}

/* Selbsttest: bildet in Metadaten dasselbe zweistufige, ECHTE Muster
   nach, das svgicon.c/render2d.c bereits produktiv koennen (SVG ->
   svgicon_render() -> PixelBuffer -> render2d_blit() -> Bildschirm) -
   OHNE deren Code aufzurufen (siehe Dateikopf: rein deklarativ). Beweist
   die Kettenbildung aus Vision Abschnitt 3 Schritt 2-4 fuer einen Fall,
   der im System tatsaechlich existiert, statt einen frei erfundenen
   Typ zu testen. */
int capreg_self_test(void) {
    if (capreg_ready != 1) return -1;

    uint32_t renderer_id, display_id;
    if (capreg_register("SVG-Icon-Renderer", CAPREG_TYPE_IMAGE_SVG,
                         CAPREG_TYPE_PIXELBUFFER, 0u, &renderer_id) != 0) return -1;
    if (capreg_register("PixelBuffer-Anzeige", CAPREG_TYPE_PIXELBUFFER,
                         CAPREG_TYPE_NONE, 0u, &display_id) != 0) return -1;

    /* Schritt 1: ausgehend vom Objekt-Typ (SVG) die unmittelbar
       kompatible Capability finden (Vision Abschnitt 3, Schritt 2). */
    uint32_t hop1_ids[4];
    uint32_t hop1_count = 0;
    if (capreg_find_compatible(CAPREG_TYPE_IMAGE_SVG, hop1_ids, 4, &hop1_count) != 0) return -1;
    if (hop1_count != 1 || hop1_ids[0] != renderer_id) return -1;

    capreg_record_t renderer_rec;
    if (capreg_get(renderer_id, &renderer_rec) != 0) return -1;
    if (renderer_rec.state != CAPREG_STATE_DISCOVERED) return -1;

    /* Schritt 2: rekursiv mit der Ausgabe von Schritt 1 weitersuchen
       (Vision Abschnitt 3, Schritt 4/5) - der Aufrufer treibt die
       Rekursion, capreg selbst bleibt zustandslos pro Aufruf. */
    uint32_t hop2_ids[4];
    uint32_t hop2_count = 0;
    if (capreg_find_compatible(renderer_rec.output_type, hop2_ids, 4, &hop2_count) != 0) return -1;
    if (hop2_count != 1 || hop2_ids[0] != display_id) return -1;

    /* Negativ-Probe: ein Typ, fuer den nichts registriert ist, liefert
       0 Treffer statt eines Fehlers (Vision Abschnitt 3: der Graph muss
       deterministisch aufloesbar sein, auch wenn er "leer" endet). */
    uint32_t hop3_ids[4];
    uint32_t hop3_count = 0xFFFFFFFFu;
    if (capreg_find_compatible(CAPREG_TYPE_TEXT_UTF8, hop3_ids, 4, &hop3_count) != 0) return -1;
    if (hop3_count != 0) return -1;

    /* capreg_find_by_name()/_mark_active()/_mark_idle() - echte
       Laufzeit-Zustandsuebergaenge (Vision Abschnitt 11), siehe die
       Aufrufstellen in svgicon.c/render2d.c/novafs.c. */
    uint32_t found_id = 0;
    if (capreg_find_by_name("SVG-Icon-Renderer", &found_id) != 0) return -1;
    if (found_id != renderer_id) return -1;
    if (capreg_find_by_name("Nicht-Registrierte-Capability", &found_id) == 0) return -1;

    if (capreg_mark_active(renderer_id) != 0) return -1;
    capreg_record_t active_rec;
    if (capreg_get(renderer_id, &active_rec) != 0) return -1;
    if (active_rec.state != CAPREG_STATE_ACTIVE) return -1;

    if (capreg_mark_idle(renderer_id) != 0) return -1;
    capreg_record_t idle_rec;
    if (capreg_get(renderer_id, &idle_rec) != 0) return -1;
    if (idle_rec.state != CAPREG_STATE_CACHED) return -1;

    if (capreg_mark_active(0u) == 0) return -1; /* ungueltige ID -> -1, nicht 0 */

    /* capreg_register_process()/_release_owned() - echte Prozess-
       Eigentuemerschaft (siehe syscall.h SYSCALL_CORE_CAPABILITY_
       REGISTER und process.c process_reap()). Sentinel-PID wie bei
       anderen Selbsttests dieser Sitzung bewusst gross (keine Kollision
       mit realen kleinen PIDs). */
    uint32_t proc_cap_id = 0;
    if (capreg_register_process("Test-Prozess-Capability", CAPREG_TYPE_BYTES,
                                 CAPREG_TYPE_TEXT_UTF8, 0u, 0xBEEF0001u,
                                 &proc_cap_id) != 0) return -1;

    capreg_record_t proc_rec;
    if (capreg_get(proc_cap_id, &proc_rec) != 0) return -1;
    if (proc_rec.state != CAPREG_STATE_LOADED) return -1; /* sofort LOADED, nicht REGISTERED */
    if (proc_rec.owner_pid != 0xBEEF0001u) return -1;

    /* capreg_mark_active_owned()/_mark_idle_owned() - Besitzpruefung
       MUSS einen fremden (oder den Kernel-Builtin-)PID ablehnen, bevor
       sie fuer den echten Eigentuemer funktioniert. */
    if (capreg_mark_active_owned(proc_cap_id, 0xBEEF0002u) == 0) return -1; /* fremder PID */
    if (capreg_mark_active_owned(proc_cap_id, 0u) == 0) return -1; /* PID 0 (Kernel-Builtin-Konvention) */
    if (capreg_mark_active_owned(proc_cap_id, 0xBEEF0001u) != 0) return -1; /* echter Eigentuemer */
    if (capreg_get(proc_cap_id, &proc_rec) != 0) return -1;
    if (proc_rec.state != CAPREG_STATE_ACTIVE) return -1;

    if (capreg_mark_idle_owned(proc_cap_id, 0xBEEF0002u) == 0) return -1; /* fremder PID */
    if (capreg_mark_idle_owned(proc_cap_id, 0xBEEF0001u) != 0) return -1; /* echter Eigentuemer */
    if (capreg_get(proc_cap_id, &proc_rec) != 0) return -1;
    if (proc_rec.state != CAPREG_STATE_LOADED) return -1; /* zurueck zu LOADED, nicht CACHED - siehe capreg.c-Kommentar */

    if (capreg_register_process("Ungueltig", CAPREG_TYPE_NONE,
                                 CAPREG_TYPE_NONE, 0u, 0u, &proc_cap_id) == 0) return -1; /* owner_pid=0 -> -1 */

    if (capreg_release_owned(0xBEEF0001u) != 1u) return -1; /* genau 1 Eintrag entfernt */
    if (capreg_get(proc_cap_id, &proc_rec) == 0) return -1; /* proc_cap_id (alte, gueltige ID) jetzt weg */

    /* Mehrstufige Rekursion + Zyklenerkennung (Vision Abschnitt 3,
       Schritte 5-10 - nur die Rekursion, siehe capreg_resolve_chain()).
       A->C->D ist eine echte 3-Ketten-Loesung BYTES->PIXELBUFFER;
       B (TEXT_UTF8->BYTES) schliesst bewusst einen Ring mit A, um zu
       beweisen, dass die Tiefensuche den Ring verlaesst statt haengen
       zu bleiben. */
    uint32_t a_id, b_id, c_id, d_id;
    if (capreg_register("Test-Kette-A", CAPREG_TYPE_BYTES,
                         CAPREG_TYPE_TEXT_UTF8, 0u, &a_id) != 0) return -1;
    if (capreg_register("Test-Kette-B-Ring", CAPREG_TYPE_TEXT_UTF8,
                         CAPREG_TYPE_BYTES, 0u, &b_id) != 0) return -1;
    if (capreg_register("Test-Kette-C", CAPREG_TYPE_TEXT_UTF8,
                         CAPREG_TYPE_IMAGE_SVG, 0u, &c_id) != 0) return -1;
    if (capreg_register("Test-Kette-D", CAPREG_TYPE_IMAGE_SVG,
                         CAPREG_TYPE_PIXELBUFFER, 0u, &d_id) != 0) return -1;

    uint32_t chain_path[8];
    uint32_t chain_len = 0;
    if (capreg_resolve_chain(CAPREG_TYPE_BYTES, CAPREG_TYPE_PIXELBUFFER,
                              chain_path, 8, &chain_len) != 0) return -1;
    if (chain_len != 3) return -1;

    /* Negativ-Probe: ein garantiert nie als output_type vorkommender
       Zielwert MUSS trotz des A/B-Rings deterministisch mit -1
       beantwortet werden (Beweis gegen eine Endlosschleife), statt
       haengenzubleiben oder faelschlich Erfolg zu melden. */
    uint32_t unreachable_path[8];
    uint32_t unreachable_len = 0;
    if (capreg_resolve_chain(CAPREG_TYPE_BYTES, 0xFFFFFFFFu,
                              unreachable_path, 8, &unreachable_len) == 0) return -1;

    /* Vision Abschnitt 4 (Bewertung nach objektiven Kriterien statt nur
       "erster Treffer") - capreg_resolve_best_chain(). Zwei direkt
       konkurrierende Ketten fuer dieselbe TEXT_UTF8->IMAGE_SVG-Relation
       wie Test-Kette-C oben: rank_bad_id wird VOR rank_good_id
       registriert (haette bei reiner "erster Treffer"-Suche also
       Vorrang in der Tabelle) UND traegt mehrere required_security_
       caps-Bits (Least-Privilege-Abzug in capreg_score_chain());
       rank_good_id ist dagegen frei von Caps UND per capreg_mark_
       active() im ACTIVE-Zustand (Laufzeit-Bonus). Der Test beweist,
       dass capreg_resolve_best_chain() trotz niedrigerer Tabellen-ID
       und trotz der dritten, laenger existierenden Konkurrentin
       (Test-Kette-C) tatsaechlich rank_good_id waehlt - nicht nur die
       erste gefundene funktionierende Kette wie capreg_resolve_chain(). */
    uint32_t rank_bad_id, rank_good_id;
    if (capreg_register("Test-Rang-Schlecht", CAPREG_TYPE_TEXT_UTF8,
                         CAPREG_TYPE_IMAGE_SVG, 0x07u, &rank_bad_id) != 0) return -1;
    if (capreg_register("Test-Rang-Gut", CAPREG_TYPE_TEXT_UTF8,
                         CAPREG_TYPE_IMAGE_SVG, 0u, &rank_good_id) != 0) return -1;
    if (capreg_mark_active(rank_good_id) != 0) return -1;

    uint32_t best_path[4];
    uint32_t best_len = 0;
    uint32_t best_score = 0;
    if (capreg_resolve_best_chain(CAPREG_TYPE_TEXT_UTF8, CAPREG_TYPE_IMAGE_SVG,
                                   best_path, 4, &best_len, &best_score) != 0) return -1;
    if (best_len != 1 || best_path[0] != rank_good_id) return -1;
    if (best_score == 0) return -1;

    /* Eigene synthetische Eintraege wieder freigeben, damit sie die ab
       jetzt produktiv genutzte Tabelle nicht dauerhaft mit Test-Daten
       belegen (gleiches Muster wie rt_task_release()/cfs_task_release()
       in scheduler.c). */
    capreg_unregister(renderer_id);
    capreg_unregister(display_id);
    capreg_unregister(a_id);
    capreg_unregister(b_id);
    capreg_unregister(c_id);
    capreg_unregister(d_id);
    capreg_unregister(rank_bad_id);
    capreg_unregister(rank_good_id);

    return 0;
}
