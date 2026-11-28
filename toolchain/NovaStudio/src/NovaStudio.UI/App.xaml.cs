using System;
using System.Configuration;
using System.Data;
using System.IO;
using System.Windows;
using System.Windows.Threading;

namespace NovaStudio.UI;

/// <summary>
/// Interaction logic for App.xaml
/// </summary>
public partial class App : Application
{
    public App()
    {
        DispatcherUnhandledException += OnDispatcherUnhandledException;
        AppDomain.CurrentDomain.UnhandledException += (s, e) =>
            File.WriteAllText("crash.log", e.ExceptionObject?.ToString() ?? "unknown");
    }

    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        // Verknuepft .nlf/.nui/.nef/.nlm/.ndb/.nds mit echten Icons im
        // Explorer (siehe FileAssociations.cs) - bei jedem Start, damit
        // eine Neuinstallation an einem anderen Pfad den Registry-Eintrag
        // automatisch nachzieht.
        FileAssociations.EnsureRegistered();
    }

    private void OnDispatcherUnhandledException(object sender, DispatcherUnhandledExceptionEventArgs e)
    {
        File.WriteAllText("crash.log", e.Exception.ToString());
        e.Handled = true;
        Shutdown();
    }
}

