using System;
using System.IO;
using Microsoft.Win32;

namespace NovaStudio.UI;

/// <summary>
/// Verknuepft die NovaOS-eigenen Dateitypen im Explorer mit echten Icons
/// (siehe Assets/Icons/FileTypes/*.ico - aus den Inkscape-SVGs per
/// SharpVectors zu mehrgroessigen .ico-Dateien konvertiert). Schreibt NUR
/// unter HKEY_CURRENT_USER\Software\Classes (kein Administrator-Rechte
/// noetig, wirkt nur fuer den aktuellen Benutzer - identisch zum vom
/// Nutzer vorgegebenen .reg-Beispiel, nur zur Laufzeit per Registry-API
/// statt einer statischen .reg-Datei mit hartcodiertem Pfad, damit der
/// Pfad IMMER zum tatsaechlichen Installationsort passt).
///
/// Setzt BEWUSST NUR ProgID + Anzeigename + DefaultIcon - KEINEN
/// "shell\open\command" (kein Setzen von NovaStudio als Standardprogramm
/// fuer Doppelklick) - das wurde nicht verlangt und waere ein staerkerer,
/// ungefragter Eingriff in die Dateizuordnungen des Nutzers. Der Explorer
/// zeigt das Icon auch ohne Open-Handler korrekt an.
/// </summary>
public static class FileAssociations
{
    private sealed record Assoc(string Extension, string ProgId, string DisplayName, string IconFile);

    private static readonly Assoc[] Associations =
    {
        new(".nlf", "NovaLang.SourceFile",    "NovaLang-Quelldatei",        "nlf.ico"),
        new(".nui", "NovaLang.UiFile",        "NovaLang-Oberflächendatei",  "nui.ico"),
        new(".nef", "NovaLang.ExecutableFile","Nova Executable Format",     "nef.ico"),
        new(".nlm", "NovaLang.LibraryFile",   "Nova-Bibliothek",            "nlm.ico"),
        new(".ndb", "NovaLang.DebugSymbols",  "Nova-Debugsymbole",          "ndb.ico"),
        new(".nds", "NovaDOS.ScriptFile",     "NovaDOS-Skript",             "nds.ico"),
    };

    /// <summary>
    /// Traegt alle Zuordnungen ein, falls sie fehlen oder auf einen
    /// anderen (z.B. veralteten, von einer frueheren Installation
    /// stammenden) Pfad zeigen - schreibt NICHT bei jedem Start neu, wenn
    /// bereits alles korrekt ist (vermeidet unnoetige Registry-Zugriffe).
    /// Fehler (z.B. fehlende Rechte) werden bewusst verschluckt - eine
    /// fehlgeschlagene Icon-Verknuepfung darf den Programmstart nicht
    /// verhindern.
    /// </summary>
    public static void EnsureRegistered()
    {
        try
        {
            string iconDir = Path.Combine(AppContext.BaseDirectory, "Assets", "Icons", "FileTypes");
            foreach (var a in Associations)
            {
                string iconPath = Path.Combine(iconDir, a.IconFile);
                if (!File.Exists(iconPath)) continue; // Icon fehlt (z.B. unvollstaendiges Deployment) - diese Zuordnung ueberspringen statt mit falschem Pfad zu registrieren
                RegisterOne(a, iconPath);
            }
        }
        catch
        {
            // Icon-Verknuepfung ist rein kosmetisch - ein Fehlschlag (z.B.
            // Registry-Zugriff verweigert) darf den Start nicht stoeren.
        }
    }

    private static void RegisterOne(Assoc a, string iconPath)
    {
        string iconValue = $"{iconPath},0";

        using (var extKey = Registry.CurrentUser.CreateSubKey($@"Software\Classes\{a.Extension}"))
        {
            if (extKey.GetValue(null) as string != a.ProgId)
                extKey.SetValue(null, a.ProgId);
        }

        using (var progKey = Registry.CurrentUser.CreateSubKey($@"Software\Classes\{a.ProgId}"))
        {
            if (progKey.GetValue(null) as string != a.DisplayName)
                progKey.SetValue(null, a.DisplayName);

            using var iconKey = progKey.CreateSubKey("DefaultIcon");
            if (iconKey.GetValue(null) as string != iconValue)
                iconKey.SetValue(null, iconValue);
        }
    }
}
