# D3D9 character replay

The [decoder](../lib/gx/d3d9_decode.cpp) handles local matrix palettes separately from replacement poses. The [device](../lib/d3d9/device.cpp) checks Remix, indexed blending and UBYTE4 support before choosing a palette from the maximum matrix index. Eight and ten slots can split draws differently. Keep the palette fixed when measuring the runtime's compute skinning option.

## Bulblin pose scope

- [GX writer](../lib/dolphin/gx/GXAurora.cpp) and [reader](../lib/gx/command_processor.cpp) agree on a one-byte tag. Zero closes the scope. Tags 1 through 4 carry a 32-bit actor ID and 1,248 bytes of pose data, 26 row-major 3×4 float matrices. The runtime slot is the tag minus one.
- Copy the payload into replay-owned storage. Keep each draw associated with its pose across splitting and deferred submission. Close the scope at the draw boundary so an unrelated draw cannot inherit the previous actor.
- Resolve the private exports on the registered Remix device. Original draws still reach the runtime, which checks replacement readiness. Without the extension the regular D3D9 path remains available.

Regression checks live in [GX FIFO](../tests/gx_fifo_test.cpp) and [D3D9 decode](../tests/gx_d3d9_decode_test.cpp). Exercise adjacent tagged and ordinary draws as well as both palette widths.

[Character replacement guide](https://github.com/automata-rtx/Dusklight-RTX/blob/main/docs/rendering/CharacterReplacement.md)
