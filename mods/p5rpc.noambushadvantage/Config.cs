using System.ComponentModel;
using System.ComponentModel.DataAnnotations;

namespace P5RMods.Shim;

public class Config : Configurable<Config>
{
    [Category("01. Ambush")]
    [DisplayName("Remove the ambush advantage")]
    [Description("On = when you ambush a Shadow, the battle starts as a normal battle instead of with the advantage. " +
                 "Enemy ambushes stay as they are. A change applies from the next battle. Off = vanilla.")]
    [DefaultValue(true)]
    [Display(Order = 0)]
    public bool RemoveAmbushAdvantage { get; set; } = true;
}
