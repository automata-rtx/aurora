# DX9 surface families

The [GX command processor](../lib/gx/command_processor.cpp) carries the game's surface hint in FIFO order. The [decoder](../lib/gx/d3d9_decode.cpp) checks the active opaque base or recognized three-stage cloud or canopy recipe. Leave blended layers, cutouts and special materials on their existing paths.

The [DX9 backend](../lib/d3d9/device.cpp) saves the device material, applies the optional `DusklightSurfaceFamilyV1` tag for the draw and restores the material. No texture pixels or mesh identifiers change. Set `DUSKLIGHT_DISABLE_SURFACE_FAMILIES=1` before launch to skip export binding while retaining the same FIFO traffic. Unset and restart to restore it.

See the [surface survey](https://github.com/automata-rtx/Dusklight-RTX/blob/main/docs/rendering/SurfaceSurvey.md) for coverage, exclusions and comparisons.

## Orthographic J2D materials

The [GX decoder](../lib/gx/d3d9_decode.cpp) matches the active TEV inputs. `ui_opacity` separates intensity RGB from raster opacity and preserves the register multiplier for fading panes. `ui_layers` handles the cursor shadow, the four corners and the animated selection glow. The [DX9 replay](../lib/d3d9/device.cpp) skips an incomplete masked draw rather than displaying its unmasked rectangle. Keep the fourth stage scoped to the glow. Its final mask uses direct coordinates without indirect distortion.

Run the `D3D9Decode.Ui*` tests in `gx_fifo_tests`. Compare the [three-slot Quest Log](https://github.com/automata-rtx/Dusklight-RTX/blob/main/docs/rendering/DrawHandling.md#hud-and-ordering) with DX12. No save needs to be opened.

## Cuttable grass

[Grass](../lib/d3d9/grass.hpp) accepts complete batches through [the DX9 API](../include/aurora/d3d9.h). On a zero return the caller draws the packet with GX. Each accepted batch copies interpolated world matrices into groups by cut state, quality, scattering and stable root variant. [Device replay](../lib/d3d9/device.cpp) submits the groups once after the first world draw. Draw failure selects DX9 on the next frame. A failed setup or submission stays disabled until device shutdown.

SDK meshes bind a material at creation. The two material hashes distinguish thin foliage from ordinary opaque grass. Meshes are built lazily and released before the materials and shared texture. The file-only SDK streams `kusa-blades-v1.dds` from the game cache. The lower half repeats the bottom texel row to preserve clamped roots. Keep the game-specific point-instancer distance cutoff disabled. GPU-resident scenes cannot consume these transform arrays.

Run [remix_grass_tests](../tests/remix_grass_test.cpp) for packet ownership, switching, resource lifetime and failure cases. The SDK reports current transforms only. Wind motion can therefore lack a corresponding motion vector.

## Fog on SDK geometry

Queue a frame-local ticket with the transforms. Use `aurora_d3d9_capture_sdk_fog()` at the original GX draw position. Only source-less world geometry should opt into `aurora_d3d9_capture_environment_fog(&profile)`. The [FIFO consumer](../lib/gx/d3d9_fog.cpp) resolves the ticket against the live projection and viewport. Ticket zero, disabled GX fog, an invalid profile or a stale ticket gives no fog.

Append cumulative transform counts per variant to [SdkFogBatch](../lib/d3d9/sdk_fog.hpp). Resolve after the FIFO drain. Adjacent matching states share a range. The private `DusklightDrawInstanceFogV1` export copies the ranges during submission. If the export is missing or all ranges are off, use the public SDK draw. Verify with the FIFO fog tests and mixed-room grass tests.
