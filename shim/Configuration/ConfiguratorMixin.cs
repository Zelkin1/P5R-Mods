using Reloaded.Mod.Interfaces;

namespace P5RMods.Shim;

/// <summary>
/// Creates the various different configurations used by the mod.
/// These configurations are available in the dropdown in Reloaded launcher.
/// </summary>
public class ConfiguratorMixin
{
    /// <summary>
    /// Defines the configuration items to create.
    /// </summary>
    /// <param name="configFolder">Folder storing the configuration.</param>
    public IUpdatableConfigurable[] MakeConfigurations(string configFolder)
    {
        return new IUpdatableConfigurable[]
        {
            Configurable<Config>.FromFile(Path.Combine(configFolder, "Config.json"), "Default Config")
        };
    }

    /// <summary>
    /// Allows for custom launcher/configurator implementation.
    /// If you have your own configuration program/code, run that code here and return true, else return false.
    /// </summary>
    public bool TryRunCustomConfiguration(Configurator configurator)
    {
        return false;
    }

    /// <summary>
    /// Migrates from the old config location (usually mod folder) to the newer config location (separate folder).
    /// The config has always been in the separate folder, so there is nothing to move.
    /// </summary>
    public void Migrate(string oldDirectory, string newDirectory)
    {
    }
}
