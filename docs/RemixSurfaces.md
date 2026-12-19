# DX9 surface families

The [GX command processor](../lib/gx/command_processor.cpp) carries the game's surface hint in FIFO order. The [decoder](../lib/gx/d3d9_decode.cpp) checks the active opaque base or recognized three-stage cloud or canopy recipe. Leave blended layers, cutouts and special materials on their existing paths.

The [DX9 backend](../lib/d3d9/device.cpp) saves the device material, applies the optional `DusklightSurfaceFamilyV1` tag for the draw and restores the material. No texture pixels or mesh identifiers change. Set `DUSKLIGHT_DISABLE_SURFACE_FAMILIES=1` before launch to skip export binding while retaining the same FIFO traffic. Unset and restart to restore it.

See the [surface survey](https://github.com/automata-rtx/Dusklight-RTX/blob/main/docs/rendering/SurfaceSurvey.md) for coverage, exclusions and comparisons.
