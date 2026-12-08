using System.ComponentModel;
using System.ComponentModel.DataAnnotations;

namespace P5RMods.Shim;

public class Config : Configurable<Config>
{
    [Category("01. Blur to remove")]
    [DisplayName("Sprinting")]
    [Description("On = sprinting no longer blurs the screen or washes out its colours. The white speed lines (in " +
                 "Palaces) and the camera's FOV change play as usual. Off = vanilla.")]
    [DefaultValue(true)]
    [Display(Order = 0)]
    public bool RemoveSprintBlur { get; set; } = true;

    [Category("01. Blur to remove")]
    [DisplayName("Turning the camera")]
    [Description("On = the camera no longer blurs the screen or washes out its colours while it swings round quickly, " +
                 "as when it recentres behind Joker. Off = vanilla.")]
    [DefaultValue(true)]
    [Display(Order = 1)]
    public bool RemoveTurnBlur { get; set; } = true;

    [Category("01. Blur to remove")]
    [DisplayName("Leaping to a target point")]
    [Description("On = the short dash effect played when Joker leaps to a target point (and scenes that use the same " +
                 "effect) loses its blur and washed-out colours too; its white lines stay. Off = vanilla.")]
    [DefaultValue(false)]
    [Display(Order = 2)]
    public bool RemoveTargetLeapBlur { get; set; } = false;

    [Category("02. Palaces")]
    [DisplayName("Hide low security filter")]
    [Description("On = below 60% security, the Palace security effect no longer tints the screen blue or pulses; its " +
                 "yellow, orange and red tints from 60% stay. Off = vanilla; applies at once.")]
    [DefaultValue(false)]
    [Display(Order = 3)]
    public bool RemoveLowSecurityEffect { get; set; } = false;

    [Category("02. Palaces")]
    [DisplayName("High security pulse")]
    [Description("On = a security level of 60% or more no longer pulses the screen's colours and noise. Off = vanilla; " +
                 "a change shows at the next area or change of security level.")]
    [DefaultValue(false)]
    [Display(Order = 4)]
    public bool RemoveHighSecurityPulse { get; set; } = false;
}
