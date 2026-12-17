# Twilight replay

The [game and runtime guide](https://github.com/automata-rtx/Dusklight-RTX/blob/main/docs/rendering/Twilight.md) owns the visual targets. Aurora owns the draw state and SDK lifetimes.

* The sky FIFO bracket carries active Twilight independently of sky geometry. `SkyFrame` retains the mode past the end marker. Only marked colour draws eligible for far-depth signalling count. Submit the optional `DusklightTwilightSkyV1` state before replay, including empty Twilight frames, and clear it at frame start. The one-byte FIFO values (end, normal, Twilight) differ from the runtime modes (normal, Twilight with sky, Twilight empty).

* [TwilightLights](../lib/d3d9/twilight_lights.hpp) clears six independent submission slots at frame start, adds or updates retained handles at replay, removes omitted slots and retires handles before SDK shutdown. A same-device reset preserves ownership. Camera fill travels with the actor sphere list.
* Use standard SDK sphere shaping for positive spot radii. The cone angle is a cutoff from the axis. Distant lights use full angular diameter, with optional positional falloff and limited surface visibility. The private extension only follows a distant light. Support shape changes on an existing slot and remove omitted slots even on empty frames.
* Keep the trailing `TwilightLightExt` layout in sync with the receiver. Require a registered SDK and the paired `DusklightSetVertexColorV1` export before sending extended lights. System D3D9 and older DLLs need no special configuration.
* Scope `GX_AURORA_TWILIGHT_ROOM` to one shape. [Decode](../lib/gx/d3d9_decode.cpp) checks the GX channel, TEV sequence, texture and opaque geometry constraints. [Replay](../lib/d3d9/device.cpp) only scales RGB once the runtime accepts the material mark. Preserve alpha, geometry and texture bytes. Restore the material before the next draw.

### Solid emitters

Bracket one shape with `GX_AURORA_EMISSION` independently of the realm. [Decode](../lib/gx/d3d9_decode.cpp) verifies the precise colour inputs, scale, depth and alpha state when the FIFO plays back. Shadow markings alone allow the original alpha ≥ 128 cutout. Lava samples the base intensity without reproducing indirect distortion. For two-colour ramps use the bright endpoint. Windows must have unlit vertex RGB. Reject water, overlays and multi-stage draws.

[Replay](../lib/d3d9/device.cpp) calls the optional `DusklightSetEmissionV1` on a copy of the current material and restores it after the draw. Keep the original texture, mesh and alpha operation. Use DIFFUSE for both WINDOW and SKYLIGHT to preserve authored vertex colours. They share the same GX checks but have separate gains in `mark_emission` so an architectural light source can illuminate a room independently of smaller windows. Use TFACTOR for register colours. A valid zero multiplier must remain black with no emission tag during animation. Without runtime support retain the native path.

### Checks

Run `gx_fifo_tests` for bracket ordering, positive and negative material cases and channel saturation. Run `d3d9_local_lights_tests` for SDK shape changes, the sixth slot, removal and failure recovery. Check a lit indoor room whose wood receives no vertex correction as well as outdoor cliffs.
