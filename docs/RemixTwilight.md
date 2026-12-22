# Twilight replay

The [game and runtime guide](https://github.com/automata-rtx/Dusklight-RTX/blob/main/docs/rendering/Twilight.md) owns the visual targets. Aurora owns the draw state and SDK lifetimes.

* The sky FIFO bracket carries active Twilight independently of sky geometry. `SkyFrame` retains the mode past the end marker. The one-byte FIFO values (end, normal, Twilight) differ from the runtime modes (normal, Twilight with sky, Twilight empty). Before replay, `SkyFrame::resolve` counts either a marked colour draw eligible for far-depth signalling or an accepted physical sky as present. Report even empty Twilight frames through `DusklightTwilightSkyV1`.
* On the window thread, submit [physical sky](../include/aurora/d3d9.h) before replay. The [device](../lib/d3d9/device.cpp) resolves the exports after SDK registration and resets acceptance at frame start. Skip the original sky draws only on a true return. Keep the FIFO bracket even when skipping the lists.
* Check `aurora_d3d9_has_sky_clouds()` before preparing placement. V2 pairs the unchanged 160-byte V1 sky with the current eye height offset, masks and active quads in one call. A count of zero keeps the height offset and clears weather cards. V2 weather.xyz carries an independent horizon model flag and two UV scroll offsets. Forward V2 bottom.a as normalized haze falloff even on clear frames. Preserve ray lengths for mirrored quads. The caller can reuse storage immediately after return. V1 remains available for runtimes that only support the previous procedural clouds.

* [TwilightLights](../lib/d3d9/twilight_lights.hpp) clears six independent submission slots at frame start, adds or updates retained handles at replay, removes omitted slots and retires handles before SDK shutdown. A same-device reset preserves ownership. Camera fill travels with the actor sphere list.
* Use standard SDK sphere shaping for positive spot radii. The cone angle is a cutoff from the axis. Distant lights use full angular diameter, with optional positional falloff and limited surface visibility. The private extension only follows a distant light. Support shape changes on an existing slot and remove omitted slots even on empty frames.
* Keep the trailing `TwilightLightExt` layout in sync with the receiver. Require a registered SDK and the paired `DusklightSetVertexColorV1` export before sending extended lights. System D3D9 and older DLLs need no special configuration.
* Scope `GX_AURORA_TWILIGHT_ROOM` to one shape. [Decode](../lib/gx/d3d9_decode.cpp) checks the GX channel, TEV sequence, texture and opaque geometry constraints. [Replay](../lib/d3d9/device.cpp) only scales RGB once the runtime accepts the material mark. Preserve alpha, geometry and texture bytes. Restore the material before the next draw.

### Normal-world daylight and weather

* [Weather and daylight](../include/aurora/d3d9.h) have separate lifetimes. Forward normalized rain and cloud shadow strength through the optional `DusklightWeatherV1` export during the scene. Rain can apply with either sky. A missing export leaves the ordinary draw path intact.
* [Replay](../lib/d3d9/device.cpp) clears daylight parameters at frame start. Apply them only after the physical sky is accepted and the first light is directional. Multiply sunlight by `1 + sunBoost`. Delay eligible broad linear fog once per state, preserving full coverage and short material ranges. Only reduce the portion of the Dusk threshold above 110.
* `AURORA_TERRAIN_ROOM_SHADE` is a candidate for the three-stage room recipe. Check the decoded draw and wait for the runtime to accept the vertex colour marker before applying the per-frame RGB table. Preserve alpha and exclude Twilight, surface families, emissives and overlays. The [daylight guide](https://github.com/automata-rtx/Dusklight-RTX/blob/main/docs/rendering/SkyLighting.md#daylight-contrast) tracks the game-side weights and comparison scenes.

### Opaque ground

[The decoder](../lib/gx/d3d9_decode.cpp) matches the five-stage soil and grass recipe independently of realm or room. [DX9](../lib/d3d9/device.cpp) submits GX maps 0 and 2 with both resolved UVs. Vertex alpha selects the primary layer at 255. When the shape requests terrain colours and GX supplies vertex RGB, `apply_ground_color` preserves painted soil, softens rock shading or retains mainly the gravel tint. Stage 0 modulates only the primary texture. Keep alpha and both UV sets intact. The disabled path still blends both layers. See the [terrain roles and brightness curves](https://github.com/automata-rtx/Dusklight-RTX/blob/main/docs/rendering/TerrainSurvey.md#opaque-ground-blends). Keep the stage 1 constant `0x44554701` scoped to this draw and restore it afterwards. The [Ordon controls](https://github.com/automata-rtx/Dusklight-RTX/blob/main/docs/rendering/TerrainSurvey.md#ordon-controls) separate this from translucent bank and road decals.

### Particle colour

* `AURORA_EMISSION_TORCH` marks a supported fire emitter's parent draws. Accept only additive particle ramps. Send gain 10 with `DusklightSetEmissionV1`, preserving LERP, TFACTOR displacement and the original material after the draw.

* For JPA mode 3, `particle_ramp` checks the unlit register or dual-channel TEV sequence, UV sources, blending and depth state. Only matching draws use the 40-byte XYZ, normal, diffuse, specular and UV layout. Specular addition is off. The texture interpolates the two RGB endpoints. Alpha uses primary alpha alone or multiplied by texture alpha.
* [Replay](../lib/d3d9/device.cpp) uses disabled stage 1 for optional data. Constant `0x44555000 | mode` selects an RGBA mask (1), batched displacement (2) or register displacement (3). Modes 2 and 3 pass the normalized common displacement scale as float bits in TFACTOR. [ParticleMaskCache](../lib/d3d9/particle_mask.hpp) packs direct intensity, outer mask, indirect alpha and indirect intensity into RGBA. Its 32 slots hold at most 8 MiB of CPU pixels. Live colour and UV changes do not create new textures. Incompatible inputs or a missing helper leave the plain LERP usable.

* The black square batch uses an equal-black C1 ramp. Preserve the zero texture factor and per-vertex alpha. White mask textures can have other users.
* For JPA coverage-only draws, [decode](../lib/gx/d3d9_decode.cpp) separates primary RGB from texture alpha. [Replay](../lib/d3d9/device.cpp) selects diffuse for `rasterColorOnly` and requests the vertex-colour override without the Twilight room gain. Register colour uses a constant factor instead. Keep the one-stage, blend and channel guards. See [coverage checks](https://github.com/automata-rtx/Dusklight-RTX/blob/main/docs/rendering/Effects.md#particle-coverage-masks).

### Solid emitters

Bracket one shape with `GX_AURORA_EMISSION` independently of the realm. [Decode](../lib/gx/d3d9_decode.cpp) verifies the precise colour inputs, scale, depth and alpha state when the FIFO plays back. Shadow markings alone allow the original alpha ≥ 128 cutout. Lava samples the base intensity without reproducing indirect distortion. For two-colour ramps use the bright endpoint. Windows must have unlit vertex RGB. Reject water and overlays. The two-stage woodpile is the sole multi-stage exception.

For `AURORA_EMISSION_EMBERS`, confirm stage 1 adds C1 × (1 − texture alpha) at the same UV. Cache a red inverse-alpha helper on the decoded texture revision. Bind it to disabled stage 1 only with `DusklightSetMaskedEmissionV1`. White TFACTOR keeps the wood albedo unchanged. Animate the scalar gain with the original BRK red channel, using 1.6 × red². A missing export, zero gain or the extinguished single-stage draw leaves ordinary wood.

[Replay](../lib/d3d9/device.cpp) calls the optional `DusklightSetEmissionV1` on a copy of the current material and restores it after the draw. Keep the original texture, mesh and alpha operation. Use DIFFUSE for both WINDOW and SKYLIGHT to preserve authored vertex colours. They share the same GX checks but have separate gains in `mark_emission` so an architectural light source can illuminate a room independently of smaller windows. Use TFACTOR for register colours. A valid zero multiplier must remain black with no emission tag during animation. Without runtime support retain the native path.

### Checks

Run `gx_fifo_tests` for bracket ordering, positive and negative material cases and channel saturation. Run `d3d9_local_lights_tests` for SDK shape changes, the sixth slot, removal and failure recovery. Check a lit indoor room whose wood receives no vertex correction as well as outdoor cliffs.
