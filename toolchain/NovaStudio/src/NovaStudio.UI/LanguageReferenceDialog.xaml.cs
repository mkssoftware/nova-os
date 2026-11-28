using System.Windows;
using System.Windows.Controls;

namespace NovaStudio.UI;

/// <summary>
/// Zeigt die echte NovaLang-Sprachreferenz (siehe Kommentar in der XAML-
/// Datei) - dieselbe Liste wie Syntax/NovaLang.xshd, direkt aus dem
/// Compiler-Quellcode abgeglichen statt erfunden.
/// </summary>
public partial class LanguageReferenceDialog : Window
{
    private static readonly (string Name, string Desc)[] Keywords =
    {
        ("Module", "Beginnt ein Modul."),
        ("End", "Schließt Module/Function/If/While/Namespace (z. B. 'End Function')."),
        ("Function", "Deklariert eine Funktion."),
        ("As", "Trennt Name und Typ (z. B. 'Dim x As Integer', 'Function Main() As Int32')."),
        ("Return", "Beendet eine Funktion mit einem Rückgabewert."),
        ("Dim", "Deklariert eine lokale Variable."),
        ("If / Then / Else", "Bedingte Verzweigung."),
        ("While", "Schleife mit Vorabbedingung."),
        ("Namespace", "Umschließt genau ein Module (rein strukturell, noch keine Mehrdatei-Auflösung)."),
        ("Public / Private", "Sichtbarkeitsmodifikator vor Module/Function/Const (geparst, noch nicht erzwungen)."),
        ("Const", "Compile-time-konstante Integer-Variable - Zuweisung wird vom Compiler abgelehnt."),
        ("Structure", "Reiner Const-Behälter, NUR in einer per '--ref' eingebundenen Referenzdatei erkannt (kein echter Typ, keine Felder/Instanzen)."),
        ("Throw New <Typ>(Nachricht)", "Gibt die Nachricht aus - innerhalb eines Try abgefangen (siehe 'Try / Catch'), sonst hält der Prozess danach DAUERHAFT an (NovaOS kennt kein Stack-Unwinding über Funktionsgrenzen)."),
        ("Try / Catch", "Fängt JEDEN 'Throw' im Try-Körper ab und führt den Catch-Körper statt des Anhaltens aus. NICHT verschachtelbar, kein Exception-Typ/-Objektmodell, kein Abfangen über Funktionsgrenzen hinweg."),
    };

    private static readonly (string Name, string Desc)[] Types =
    {
        ("Integer", "Ganzzahl-Variablentyp bei 'Dim'/Parametern."),
        ("String", "Zeichenketten-Variablentyp bei 'Dim'."),
        ("Buffer", "Roher Speicherpuffer-Typ."),
        ("Int32", "EINZIG unterstützter Function-Rückgabetyp (nicht 'Integer')."),
        ("Double", "NUR als 'Const ... As Double' - eine reine Compile-Zeit-Konstante ohne Laufzeittyp, lesbar nur per Zeichenkettenverkettung ('&')."),
    };

    private static readonly (string Name, string Desc)[] Builtins =
    {
        ("Console.WriteLine(s)", "Gibt eine Zeichenkette aus (siehe hello_nova.nova)."),
        ("WriteBuffer", "Schreibt einen Puffer direkt."),
        ("AddressOf", "Liefert die Adresse einer Variable/Funktion."),
        ("PeekInt / PeekByte", "Liest 4/1 Byte aus einer Speicheradresse."),
        ("PokeInt / PokeByte / PokeString", "Schreibt Werte an eine Speicheradresse."),
        ("SysCall", "Direkter, allgemeiner Syscall-Aufruf (service/operation/Argumente)."),
    };

    public LanguageReferenceDialog()
    {
        InitializeComponent();
        Fill(KeywordsList, Keywords);
        Fill(TypesList, Types);
        Fill(BuiltinsList, Builtins);
    }

    private static void Fill(ItemsControl target, (string Name, string Desc)[] entries)
    {
        foreach (var (name, desc) in entries)
        {
            var panel = new StackPanel { Margin = new Thickness(0, 2, 0, 2) };
            panel.Children.Add(new TextBlock { Text = name, FontFamily = (System.Windows.Media.FontFamily)Application.Current.FindResource("NovaEditorFontFamily") });
            panel.Children.Add(new TextBlock
            {
                Text = desc,
                FontSize = 12,
                Foreground = (System.Windows.Media.Brush)Application.Current.FindResource("SecondaryTextBrush"),
                TextWrapping = TextWrapping.Wrap,
            });
            target.Items.Add(panel);
        }
    }

    private void OnCloseClick(object sender, RoutedEventArgs e) => Close();
}
