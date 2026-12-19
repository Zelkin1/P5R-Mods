using System.ComponentModel;
using System.ComponentModel.DataAnnotations;

namespace P5RMods.Shim;

public class Config : Configurable<Config>
{
    [Category("01. Upscaling")]
    [DisplayName("Use DLSS")]
    [Description("Replaces the game's scaling and anti-aliasing with NVIDIA DLSS on RTX GPUs; the in-game Rendering " +
                 "Scale picks the mode (100% = DLAA). Off = vanilla; applies straight away.")]
    [DefaultValue(true)]
    [Display(Order = 0)]
    public bool UseDlss { get; set; } = true;

    [Category("01. Upscaling")]
    [DisplayName("Sharper textures")]
    [Description("Samples textures at the detail of the output resolution while DLSS runs, as DLSS expects. " +
                 "Off = textures at the render resolution; applies straight away.")]
    [DefaultValue(true)]
    [Display(Order = 1)]
    public bool SharperTextures { get; set; } = true;

    [Category("01. Upscaling")]
    [DisplayName("Fix motion of attached objects")]
    [Description("Gives DLSS the right motion for objects held by characters, such as weapons, which the game " +
                 "reports wrongly. Off = the game's motion; applies straight away.")]
    [DefaultValue(true)]
    [Display(Order = 2)]
    public bool FixAttachedMotion { get; set; } = true;
}
