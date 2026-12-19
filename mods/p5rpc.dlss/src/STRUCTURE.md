# Structure of p5rpc.dlss/src/

Each file diagram lists the entry points (exports, hooks, callbacks, public functions) at the
left edge, with the file variables that each reads or writes after a colon, and the same-file
functions that it calls as a tree. `-- name (file)` lists calls into other files, `(core)` the
shared code in `core/`, and `&name` a function passed by address. "installs or calls" names the
entry points that a function installs as hooks or calls. A helper shows its calls only at its
first place.

```
core/mod_main.cpp -- mod::start, mod::applySettings, mod::setSuspended --> mod.cpp   (from outside the folder)
mod.cpp -- camera::setMotionFixEnabled, camera::install --> camera_jitter.cpp
mod.cpp -- render::setEnabled, render::install --> render_hooks.cpp
mod.cpp -- texture_bias::setEnabled, texture_bias::install --> texture_bias.cpp
post_process.cpp -- shaders::compile --> shaders.cpp
render_hooks.cpp -- camera::endScene, camera::beginGbuffer, camera::onFirstGbufferDraw, camera::endGbuffer --> camera_jitter.cpp
render_hooks.cpp -- post_process::endFrame, post_process::beginFrame, post_process::onDraw --> post_process.cpp
render_hooks.cpp -- texture_bias::update --> texture_bias.cpp
render_hooks.cpp -- upscaler::isUnavailable, upscaler::upscale --> upscaler.cpp
upscaler.cpp -- ngx::start, ngx::releaseFeature, ngx::getCapabilityParameters --> ngx_api.cpp
upscaler.cpp -- shaders::compile --> shaders.cpp
camera_jitter.cpp -- enableHook, createHook, findPattern, writeLog, hex --> core/
mod.cpp -- findPattern, writeLog, mirrorLog, getBool --> core/
ngx_api.cpp -- writeLog --> core/
post_process.cpp -- writeLog --> core/
render_hooks.cpp -- enableHook, createHook, writeLog, hex --> core/
shaders.cpp -- writeLog --> core/
texture_bias.cpp -- enableHook, createHook, findPattern, ripTarget, writeLog, hex --> core/
upscaler.cpp -- writeLog, modDirectory --> core/
includes: camera_jitter.cpp -> core/hook.h, core/image.h, core/log.h, dlss.h, game.h
includes: game.h -> core/image.h, dlss.h
includes: mod.cpp -> core/image.h, core/log.h, core/mod_main.h, dlss.h, game.h
includes: ngx_api.cpp -> core/log.h, ngx_api.h
includes: ngx_api.h -> nvsdk_ngx.h
includes: post_process.cpp -> core/log.h, dlss.h
includes: render_hooks.cpp -> core/hook.h, core/log.h, dlss.h, game.h
includes: shaders.cpp -> core/log.h, dlss.h
includes: texture_bias.cpp -> core/hook.h, core/image.h, core/log.h, dlss.h, game.h
includes: upscaler.cpp -> core/log.h, core/mod_main.h, dlss.h, ngx_api.h, nvsdk_ngx_helpers_d3d.h
```

## camera_jitter.cpp: jitters the scene camera and fixes the motion of attached objects

```
onUpload: Orig, IsInGbufferPass, IsJitterActive, IsMotionFixOn
  |-- isSceneRenderer: SceneEngineContext, SceneContext, OtherEngineContext
  |-- uploadViewProjection: LatestViewProjection, IsJitterActive, IsUploadJittered, Orig, JitteredUpload, FrameJitter, MotionSize, HasJitteredUpload
  |   `-- addJitter
  |       |-- transpose
  |       |-- multiply
  |       `-- invert
  `-- uploadTransform: Orig, CurrentTransforms, PreviousTransforms, FixedUpload
      |-- hashMatrix
      |-- storeTransform
      |   `-- findBucket
      `-- findBucket
install: Orig -- findPattern (core), writeLog (core), createHook (core), enableHook (core), hex (core)
  (installs or calls onUpload)
setMotionFixEnabled: IsMotionFixOn
beginGbuffer: IsInGbufferPass, HasJitteredUpload, IsJitterActive, FrameJitter, FrameIndex, MotionSize
  |-- markSceneContext: SceneContext, SceneEngineContext, OtherEngineContext
  |-- swapTransformTables: CurrentTransforms, PreviousTransforms
  `-- computeHalton
onFirstGbufferDraw: IsJitterActive, HasJitteredUpload, IsUploadJittered, LatestViewProjection
  `-- uploadViewProjection
endGbuffer: IsInGbufferPass
endScene: IsInGbufferPass, IsJitterActive
```

## mod.cpp: reads the settings and switches DLSS, the texture bias, and the motion fix

```
mod::start: Mod -- mirrorLog (core)
  `-- install -- findPattern (core), writeLog (core), camera::install (camera_jitter.cpp), render::install (render_hooks.cpp), texture_bias::install (texture_bias.cpp)
  (installs or calls mod::applySettings)
mod::applySettings: Mod -- getBool (core)
  `-- applySwitches -- render::setEnabled (render_hooks.cpp), texture_bias::setEnabled (texture_bias.cpp), camera::setMotionFixEnabled (camera_jitter.cpp), writeLog (core)
mod::setSuspended: Mod
  `-- applySwitches
```

## ngx_api.cpp: loads the NGX core library and exposes the NGX entry points that the SDK helpers call

```
writeNgxLog -- writeLog (core)
NVSDK_NGX_Parameter_SetI
  `-- setParameter
      `-- findParameterMethod
NVSDK_NGX_Parameter_SetUI
  `-- setParameter
NVSDK_NGX_Parameter_SetF
  `-- setParameter
NVSDK_NGX_Parameter_SetD
  `-- setParameter
NVSDK_NGX_Parameter_SetULL
  `-- setParameter
NVSDK_NGX_Parameter_SetD3d11Resource
  `-- setParameter
NVSDK_NGX_Parameter_GetUI
  `-- getParameter
      `-- findParameterMethod
NVSDK_NGX_Parameter_GetF
  `-- getParameter
NVSDK_NGX_Parameter_GetD
  `-- getParameter
NVSDK_NGX_Parameter_GetULL
  `-- getParameter
NVSDK_NGX_D3D11_CreateFeature: Exports
NVSDK_NGX_D3D11_EvaluateFeature_C: Exports
start: Exports, CapabilityParameters
  |-- loadCore
  |   `-- resolve
  |-- formatResult
  `-- isDlssAvailable
      |-- NVSDK_NGX_Parameter_GetI
      |   `-- getParameter
      `-- formatResult
  (installs or calls writeNgxLog)
getCapabilityParameters: CapabilityParameters
releaseFeature: Exports
```

## post_process.cpp: redirects the post effects of a frame to output-size textures

```
beginFrame: MergedColor, FrameRenderSize, Replacements, CopyShader, HasCopyFailed, SceneColor, FrameOutputSize
  |-- createMerged -- writeLog (core)
  |   `-- createViews
  `-- createCopyShader -- shaders::compile (shaders.cpp), writeLog (core)
onDraw: FrameRenderSize, FrameOutputSize, HasCopyFailed, CopyShader
  |-- replaceSources
  |   `-- findSource: Replacements, SceneColor, MergedColor
  |       `-- findAssignedReplacement: Assignments
  |-- replaceTarget
  |   `-- findTarget: Replacements, SceneColor, FrameOutputSize, MergedColor
  |       |-- findAssignedReplacement
  |       |-- findTargetSize: FrameOutputSize, FrameRenderSize
  |       `-- assignReplacement: Replacements, Assignments
  |           `-- createReplacement: Replacements
  |               `-- createViews
  `-- copyBlurSource
endFrame: Replacements, Assignments, SceneColor
```

## render_hooks.cpp: hooks Direct3D 11 to find the scene pass, split the frame, and run DLSS

```
onCreatePixelShader: Orig
  |-- computeCrc
  `-- recordShader: ShaderMutex, ShaderCount, Shaders
onSetTargets: Orig
  `-- onTargetsBound: SceneContext, Scene, PresentCount
      |-- beginFrame: Scene, PresentCount, SceneContext -- camera::endScene (camera_jitter.cpp), post_process::endFrame (post_process.cpp)
      `-- startScenePass: Scene
          `-- beginGbuffer: Scene, SceneContext -- writeLog (core), hex (core), camera::beginGbuffer (camera_jitter.cpp), texture_bias::update (texture_bias.cpp)
              `-- canUpscale: Scene, IsEnabledNow -- upscaler::isUnavailable (upscaler.cpp)
onSetTargetsAndUavs: Orig
  `-- onTargetsBound
onSetViewports: Orig, SceneContext, Scene
onSetShader: Orig, SceneContext, Scene
  `-- findRole: ShaderCount, Shaders
onDrawIndexed: Orig
  `-- prepareDraw: SceneContext, Scene, Orig -- camera::onFirstGbufferDraw (camera_jitter.cpp), camera::endGbuffer (camera_jitter.cpp), camera::endScene (camera_jitter.cpp), post_process::onDraw (post_process.cpp)
      `-- splitFrame: Scene, Orig -- post_process::beginFrame (post_process.cpp), writeLog (core)
          `-- findSceneColor
onDraw: Orig
  `-- prepareDraw
onDrawIndexedInstanced: Orig
  `-- prepareDraw
onDrawInstanced: Orig
  `-- prepareDraw
onMap: SceneContext, Scene, Orig
onFinish: Orig, SceneContext, Scene
  `-- pushPending: PendingMutex, PendingCount, Pending -- writeLog (core)
onExecute: PendingCount, Orig -- upscaler::upscale (upscaler.cpp)
  `-- takePending: PendingMutex, PendingCount, Pending
onPresentFrame: PresentCount, Orig
install: Orig -- writeLog (core)
  |-- createProbeDevice
  |-- readVtable
  `-- hookFunction -- createHook (core), enableHook (core)
  (installs or calls onCreatePixelShader, onSetShader, onDrawIndexed, onDraw, onDrawIndexedInstanced, onDrawInstanced, onMap, onSetTargets, onSetTargetsAndUavs, onSetViewports, onFinish, onExecute, onPresentFrame)
setEnabled: IsEnabledNow
```

## shaders.cpp: compiles the HLSL shaders

```
compile -- writeLog (core)
```

## texture_bias.cpp: sets the texture mip bias that matches the render scale

```
onSetSampler: IsActive, Orig, Engine, ActiveBias
  |-- findEffectiveBias
  `-- isAnisotropic
install: Engine, Orig -- findPattern (core), writeLog (core), createHook (core), enableHook (core), hex (core)
  `-- findGlobal -- ripTarget (core)
  (installs or calls onSetSampler)
setEnabled: IsSwitchOn, IsActive
update: IsSwitchOn, IsActive, ActiveBias
```

## upscaler.cpp: runs DLSS on the scene and merges its output with the scene alpha

```
upscale: HasStarted, ComputePipeline, IsDlssUnavailable, ColorView, MotionView, MergedView, ModTextures
  |-- createPipeline -- writeLog (core)
  |   `-- createComputeShader -- shaders::compile (shaders.cpp)
  |-- startNgx -- modDirectory (core), ngx::start (ngx_api.cpp), writeLog (core)
  |   `-- convertToWide
  |-- prepareTargets: ModTextures -- writeLog (core)
  |   `-- describeTexture
  |-- findSrv
  |-- findUav
  |-- writeConstants: ComputePipeline
  |-- hasMatchingSizes
  |-- runCompute: ComputePipeline
  |   `-- countGroups
  |-- prepareFeature: DlssFeature -- ngx::releaseFeature (ngx_api.cpp), ngx::getCapabilityParameters (ngx_api.cpp), writeLog (core)
  |   |-- chooseQuality
  |   `-- logFailure: LastLoggedResult -- writeLog (core)
  `-- evaluate: ModTextures, DlssFeature -- ngx::getCapabilityParameters (ngx_api.cpp)
      `-- logFailure
isUnavailable: IsDlssUnavailable
```
