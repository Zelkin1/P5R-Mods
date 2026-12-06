using System.Runtime.InteropServices;
using System.Text.Json;
using Reloaded.Mod.Interfaces;
using Reloaded.Mod.Interfaces.Internal;

namespace P5RMods.Shim;

public unsafe class Startup : IMod
{
    [StructLayout(LayoutKind.Sequential)]
    private struct NativeHost
    {
        public uint Size;
        public delegate* unmanaged<byte*, void> WriteLog;
        public byte* ModDirectory;
    }

    private static ILogger _logger = null!;
    private static string _logPrefix = "";

    private readonly object _nativeLock = new();
    private IModLoader _modLoader = null!;
    private Config _configuration = null!;
    private string _modDirectory = "";
    private delegate* unmanaged<NativeHost*, byte*, byte> _start;
    private delegate* unmanaged<byte*, void> _applySettings;
    private delegate* unmanaged<byte, void> _setSuspended;
    private bool _isStarted;
    private bool _isSuspended;

    public void StartEx(IModLoaderV1 loaderApi, IModConfigV1 modConfig)
    {
        _modLoader = (IModLoader)loaderApi;
        var config = (IModConfig)modConfig;
        _logger = (ILogger)_modLoader.GetLogger();
        _logPrefix = $"[{config.ModId}] ";

        var configurator = new Configurator(_modLoader.GetModConfigDirectory(config.ModId));
        configurator.SetContext(new() { Application = _modLoader.GetAppConfig() });
        _configuration = configurator.GetConfiguration<Config>(0);
        _configuration.ConfigurationUpdated += OnConfigurationUpdated;

        _modDirectory = _modLoader.GetDirectoryForModId(config.ModId);
        var library = NativeLibrary.Load(Path.Combine(_modDirectory, config.ModId + ".native.dll"));
        _start = (delegate* unmanaged<NativeHost*, byte*, byte>)NativeLibrary.GetExport(library, "mod_start");
        _applySettings = (delegate* unmanaged<byte*, void>)NativeLibrary.GetExport(library, "mod_apply_settings");
        _setSuspended = (delegate* unmanaged<byte, void>)NativeLibrary.GetExport(library, "mod_set_suspended");

        // WHY: other mods search the game code with Reloaded's start-up scanner, which runs once
        // every mod has started; the C++ part searches at the same point and sees the same code.
        _modLoader.OnModLoaderInitialized += StartNative;
    }

    private void StartNative()
    {
        lock (_nativeLock)
        {
            var directory = Marshal.StringToCoTaskMemUTF8(_modDirectory);
            var host = new NativeHost
            {
                Size = (uint)sizeof(NativeHost),
                WriteLog = &WriteLog,
                ModDirectory = (byte*)directory,
            };

            fixed (byte* settings = SerializeSettings())
                _isStarted = _start(&host, settings) != 0;
            Marshal.FreeCoTaskMem(directory);

            if (!_isStarted)
                _logger.WriteLine($"{_logPrefix}The mod could not start; the game stays vanilla.");
            else if (_isSuspended)
                _setSuspended(1);
        }
    }

    private byte[] SerializeSettings()
    {
        var json = JsonSerializer.SerializeToUtf8Bytes(_configuration, Configurable<Config>.SerializerOptions);
        Array.Resize(ref json, json.Length + 1);
        return json;
    }

    [UnmanagedCallersOnly]
    private static void WriteLog(byte* line) => _logger.WriteLine(_logPrefix + Marshal.PtrToStringUTF8((nint)line));

    private void OnConfigurationUpdated(IConfigurable configuration)
    {
        lock (_nativeLock)
        {
            _configuration = (Config)configuration;
            if (!_isStarted)
                return;

            fixed (byte* settings = SerializeSettings())
                _applySettings(settings);
        }
    }

    private void SetSuspended(bool isSuspended)
    {
        lock (_nativeLock)
        {
            _isSuspended = isSuspended;
            if (_isStarted)
                _setSuspended(isSuspended ? (byte)1 : (byte)0);
        }
    }

    public void Suspend() => SetSuspended(true);
    public void Resume() => SetSuspended(false);
    public void Unload() { }
    public bool CanUnload() => false;
    public bool CanSuspend() => true;
    public Action Disposing => () => { };
}
