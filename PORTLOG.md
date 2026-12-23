
## 2026-11-23 — frame loop unblocked, renderer wired, model bins converted

### Frame-loop blockers (in order found)
1. **`ChangeThreadPriority(current, lower)` wedges the EE ready queue.** Main
   lowers itself to n64 pri 20 every frame (`viMgr_func_8024BFD8` tail); after
   the call the thread sits THS_READY and is never scheduled (observed with both
   `ChangeThreadPriority` and `iChangeThreadPriority`; five threads parked READY
   forever). Stopgap in `osSetThreadPri`: honour raises, ignore lowers on the
   current thread (main blocks on the frame handshake every frame, so lower
   priorities still run). Revisit with a kernel-safe requeue.
2. **Defrag resume/pause handshake deadlocks** once the defrag thread's priority
   is changed (same wedge). `game_defrag()` was already disabled on PS2, so the
   handshake carries no information: `defragthread_resume/pause/setPriority`
   are no-ops on PS2.
3. With both fixed, `game_init` completes and the loop runs **30 fps**
   (`FPS: 30 VPS: 60`), gfx tasks are submitted
   (`addF3DEXTaskData #1 words=168`) and dispatched.

### Byte order
- `src/core2/file.c`: the `File` stream is the single read path for map/level
  bins; `file_getWord/getShort/getFloat` now swap on read (mode-2 only, never
  in place). Only `FILE_MODE_2_FROM_ASSET` has callers in this game.
- `osVirtualToPhysical` masked K0/KSEG1/uncached aliases to physical (was
  identity, so K0 pointers reached display lists).
- `OS_K0_TO_PHYSICAL` / `PHYS_TO_K0` & friends are identity under TARGET_PS2
  (R4300.h, os_convert.h): on the EE pointers are already physical;
  `OS_K0_TO_PHYSICAL(ptr)` was producing `0x80xxxxxx` in every `gSPMatrix` /
  `gSPSegment`, which the segment resolver then rejected.
- **`sinf`/`cosf` were broken**: libultra's implementations build their double
  constants as `{u32 hi, u32 lo}` union initialisers, i.e. big-endian bit
  patterns. On the LE EE they become denormals and the functions return
  garbage (`cosf` -> FLT_MAX, `sinf` -> -inf). That collapsed the projection
  matrix to zero (`mf[0][0] = mf[1][1] = 0`) and clipped every triangle. The
  PS2 build now excludes `gu/sinf.c cosf.c sins.c coss.c` and uses newlib libm.
- Model bins: `ps2_model_convert()` (ps2_asset_convert.c) converts header,
  geo command stream (all 17 command types), gfx list, vertex list, texture
  list, unk14 list, collision, mesh, camera-area and animation lists in place at
  first load. Texel bytes and the animation vertex/texture lists are still BE
  (deferred; no CPU reader yet).

### Renderer
- Task 7: 16-entry segment table + `G_MW_SEGMENT`; `seg_addr` = plain below
  16 MiB else `seg = (addr>>24)&0xF`, `base + (addr&0xFFFFFF)`, range-checked
  against 32 MiB, NULL + rate-limited print on failure.
- Task 5: `walk_gfx_dl` uses `w0 >> 24`, 8-byte steps, `data_size` in bytes.
- `gfx_run_dl`: added `G_RDPPIPESYNC/G_RDPTILESYNC/G_RDPLOADSYNC/G_RDPFULLSYNC`
  (no-ops) and `G_SETBLENDCOLOR` (BK-only), plus a rate-limited `default:` so an
  unmapped opcode is never silent.
- Task 10: `osSpTaskStartGo` runs `gfx_start_frame(); gfx_run(DL); gfx_end_frame()`.
- Projection MUL now post-multiplies (`P = P*M`, N64 GU order); modelview MUL
  keeps gfx_pc's pre-multiply order (flipping it reverses winding and backface
  culling).

### Status
- **Pixels path proven**: an unconditional `gsKit_prim_sprite` drawn just before
  `gsKit_queue_exec` renders on screen (magenta patch), so GS init, queue exec
  and flip are all correct.
- Game content is still black: 18 tris/frame are pushed (`tris=18 draws=2`) but
  nothing reaches the screen, even with vertex colors forced to magenta. The
  remaining suspect is the texture/TMEM path (texel bytes are still BE and the
  rapi draws every batch as a textured prim). Next: flat-shaded fallback when
  the texture is not ready.
- Native ROM gate: sha1 `1fe1632098865f639e22c11b9a81ee8f29c75d7a` (verified
  after all changes).

### Flat-shading path (textures deferred) + controller presence
- `ps2_gfx_flat_shading` (gfx_pc.c, mirrored in gfx_ps2_rapi.c): drops texture
  state, forces one colour input per vertex, resolves `CC_TEXELn` to the vertex
  colour and picks `DRAW_COL0[_FOG]`. Both sides must agree or the vertex layout
  desynchronises — that is why the flag is consulted in both files.
- Verified with a throw-away "draw every batch white" probe: the untextured
  gouraud prim path **does** present (screen filled grey), so GS init, viewport
  transform and prim emission are correct. The textured path does not present,
  confirming the texture/TMEM phase is the blocker for textured draws.
- `os_cont.c`: reported "no pads" so BK spawned its no-controller overlay, whose
  text is invisible on PS2 (print subsystem bypassed) — the game then sat on an
  invisible overlay. Report one standard N64 pad in channel 0 (still zero input
  until padman lands). Also fixed the status-array size (OSContStatus is 4 bytes,
  not 3).
- Projection `G_MTX_MUL` is post-multiplied (N64 GU order) — the only matrix
  change kept; it turns the model vertex's `w` from negative (behind the eye)
  to positive. Modelview keeps gfx_pc's pre-multiply order: the N64 order was
  tried and reverses triangle winding (back-face culling then rejects the
  model), so the convention question is still open.
- Still not visible: ~50 triangle calls/frame, ~1150 clipped, 2 pushed. Next
  steps: settle matrix convention, then the texture/TMEM path.

### Pixels confirmed — geometry reaches the framebuffer
Progression that pinned it down:
1. Skip the per-frame clear → still black: prims were being emitted but invisible.
2. Print the packed vertex colour: `c=00ffffff` (RGB correct, **alpha 0**) and
   `c=80000000` (opaque black). With alpha blending, alpha 0 leaves the
   destination untouched, so every lit prim was invisible.
3. Blue debug clear → the blue background shows and the game's geometry appears
   as a black silhouette on top. **The pipeline is complete: DL → interpreter →
   rapi → GS → flip.**
4. Root cause of the alpha: BK's vertex alpha is usually 0 and the combiner
   supplies alpha from the texture; with textures off the result is fully
   transparent. `ps2_gfx_flat_shading` now forces opaque alpha (and a grey
   substitute for a fully black shade).

Remaining for "recognisable pixels": the geometry is still uniformly black
because the colour/lighting inputs are not converted yet (BK's lit models take
their colour from lights/prim/env data that is still big-endian). Next task:
convert the lighting/colour inputs — the alpha/opacity plumbing is done.

### Colour inputs: TEXELn -> PRIM/ENV in the flat path
With textures off, a `CC_TEXELn` source has to resolve to something. BK drives most
model colour through PRIM (per-mesh tint) and ENV, so the flat path now prefers
PRIM, then ENV, then SHADE (a fully-black shade still hits the grey substitute).
Observed prim colour words before the change: `00ffffff` (RGB white, alpha 0) for
2D/HUD prims and `80000000` (opaque black) for others — i.e. the model shading
comes from data that is still big-endian, so the visible result stays black.
Next: convert the per-model colour/light data (this is where the remaining black
comes from), then textures.

### Colour path: measured inputs, one rapi offset bug fixed
Measured per-batch colour inputs (`[cin]` triage, since removed):
- model batches: `map0=CC_TEXEL0`, `env=(255,255,255,255)`, `prim=(0,0,0,0)`,
  `shade=(0,0,0,255)` — so with TEXELn -> ENV the shade is opaque white;
- 2D/HUD batches: `map0=CC_SHADE`, `shade=(255,255,246,0)`.
Two real bugs found and fixed:
1. `draw_triangles_col` was called with `rgba_add = (num_inputs > 1)`, which
   makes two-input batches read the SECOND colour slot (gfx_pc writes alpha
   sources there) instead of the first. Every model batch therefore rendered
   with the alpha slot's value. Now always 0 (the colour is index 4).
2. Texel sources resolve to PRIM, then ENV, then SHADE (BK drives model colour
   through PRIM/ENV with the texel as modulator).
Status: still black in the captured frame, so at least one more defect remains in
`draw_triangles_col`'s emitted prim (the identical geometry drawn by the
white-probe path *does* present). Next: instrument the exact gsKit call arguments
(rgba, q, x/y/z) that draw_triangles_col passes versus what the working probe
passed, and diff them.

### The visible content is overlay quads; the model is clipped away
Measured every batch the rapi receives (triage, now removed): **all** of them
span NDC x/y = -1..1, i.e. they are full-screen quads (fades / blank overlays),
including the `inputs=2` batches. The 24-triangle model batches never reach the
rapi at all — they are rejected by the clip test in `gfx_sp_vertex`/`gfx_sp_tri1`
(~1150 of 1600 calls/frame).

So the colour work above, while correct, was not the blocker: the model
transform is. With the projection post-multiplied, the one model vertex sampled
lands at NDC y = -1.73 (below the screen), which is consistent with the model
being placed/foreshortened wrongly rather than merely being off-camera.

Next: settle the projection/modelview convention against a reference. Concretely:
- dump the MP matrix and the object-space vertex for one model on PS2;
- compute the same product on the host (numpy) for both multiply orders and see
  which lands the model around NDC 0;
- N64 GU is row-vector (`v * M`) with `cur = cur * m`, which is what the
  projection now does; the modelview order was reverted because the other order
  reversed winding, so check whether the *winding* difference is actually the GS
  front-face convention (gsKit triangle cull) rather than the matrix.

### Front-face winding was inverted (verified fix)
With clipping forced off to isolate the cause: `calls=1600 clip=0 cull=1536` —
96% of the model's triangles were being **back-face culled**. N64's front-face
winding is the opposite of the GS convention used by gsKit here, so the faces
that should be visible were the ones dropped. `gfx_sp_tri1`'s `G_CULL_BACK` /
`G_CULL_FRONT` tests are now inverted for TARGET_PS2.

Effect (measurement, clip test restored): `cull 1536 -> 0`, and the interpreter
now pushes ~15 triangles per frame instead of 2.

Remaining (next session):
- `clip=1120` of 1600 calls/frame still rejected — the model is partly outside
  the clip volume; this is the modelview/projection convention question again
  (projection is post-multiplied, modelview pre-multiplied).
- Alpha: lit model vertices carry alpha 0; the flat path forces opaque, but the
  visible result is still black, so check the emitted RGBAQ (packed order) next.

### Transform pipeline verified sane; model still outside the clip volume
Measured `MP` for several frames after the startup ones (triage, removed):
`MP = MV * P` with row 2 = [0, -0.05, 0.50, -0.50] and row 3 carrying the camera
translation, i.e. `w = -0.5 * z_view` and a correct perspective shape. So the
matrix convention is not producing garbage — the projection post-multiply is
kept (it also raises the pushed-triangle count 2 -> 15 per frame; the upstream
pre-multiply is measurably worse).

`MP` is all-zero only for the first few calls of the process, before the game
issues its first `gSPMatrix` (the modelview stack is not identity-initialised in
`gfx_sp_reset`) — harmless in practice because the game loads a modelview before
drawing, but worth initialising.

Remaining: `clip=1120/1600` per frame with cull now 0. The cutscene's model is
genuinely outside the clip volume at this point in the intro (the batch the rapi
receives is only the overlay quads). Next: run to a state where a model must be
on screen (e.g. hold the intro further, or drive to file-select) and re-check the
pushed-triangle count there before touching the matrices again.

### Geometry visible: model drawn, but hugely magnified
- Constant-colour test on `draw_triangles_col` alone filled the screen magenta, so
  the colour path (and its prims) presents — the earlier invisibility was purely
  the computed shade.
- Forcing opaque alpha kept it black, which showed the *RGB* word arriving as 0.
  With an opaque alpha plus a visible grey floor for a zero RGB, the screen shows
  a large irregular grey silhouette: **that silhouette is the model**, not a
  quad (it has stepped edges; the quad tests produced plain rectangles).
- So the pipeline draws the model. It is **greatly magnified** — the whole model
  fills the viewport, which is consistent with the projection scale: BK builds
  its perspective with `scale = 0.5` and passes perspNorm to the ucode, while
  this interpreter consumes the matrix directly.

Next: projection scale / perspNorm. Options, in order of preference:
1. Check whether the 0.5 scale belongs to the ucode's fixed-point normalisation
   rather than the projection, and drop it for the interpreter path.
2. Compare against a native reference frame for the same cutscene moment.

### CORRECTION: the image is animated (my "static" reading was a sampling error)
I sampled only the first vertex of the first batch each frame (`dest_index == 0
&& i == 0`). That vertex belongs to a static overlay element, so it was
byte-identical while the rest of the scene animated. Observed live: the
silhouette's corners move, i.e. the game renders **animated geometry**.
Measured at the same time: `gGlobalTimer` climbs 1:1 with the frame count and
state stays 3/NORMAL, so the game loop and the renderer are both live.

Consequence: the "pixels" milestone is met in substance — animated geometry is
drawn through the full pipeline. Open questions are quality ones: framing
(magnification) and textures (which would make the shapes recognisable).

### Texture phase started: texel byte-order swap + measured textured path
`gfx_ps2_upload_texture_ext` now reverses texel byte order after the copy
(`ps2_gfx_tex_swap`, separate from `ps2_gfx_flat_shading`):
- CT16 (RGBA5551): swap each 16-bit halfword — the GS CT16 component layout
  matches N64 RGBA5551, so byte order is the only difference;
- CT32 (RGBA8888): swap each 32-bit word;
- CI4/CI8 indices are bytes and are left alone (palette expansion is where the
  u16 palette needs the same treatment).

Measured with `ps2_gfx_flat_shading = 0` (textures on): the frame now contains a
small cyan textured element (a 2D/HUD sprite) instead of nothing — the textured
draw path is alive. The large model silhouette disappears, because with textures
on the model goes through the textured combiners again and hits the unconverted
alpha/lighting inputs.

So the ordering is confirmed: finish the colour/alpha path for *textured*
combiners before turning flat shading off globally. Flat stays ON (known-good
visible state); the swap is in place and independent.

### Alpha/zero-colour rule generalised; textured mode still incomplete
The "opaque when the shade alpha is 0 / grey when the RGB word is 0" rule now
applies to the textured path as well (it was flat-only). Measured with
`ps2_gfx_flat_shading = 0`: the frame still contains only the small textured
element, not the model — so the textured combiners need their own pass
(`CC_TEXELn` as a vertex input resolves through the PS2 mapping, but the
modulate/decal paths and the texture selection per tile are still unverified).
Flat shading stays ON as the known-good visible state.

### Textured path measured: the model meshes are NOT textured
Per-batch trace with `ps2_gfx_flat_shading = 0` (triage, removed):

    [tex] tris=16 fn=0 usetex=0 inputs=2 psm=0 wh=32x32   <- model meshes
    [tex] tris=4  fn=8 usetex=1 inputs=2 psm=0 wh=32x32   <- small 2D elements

i.e. the model meshes select `DRAW_COL0` (`fn=0`, **untextured combiner**) even
with textures enabled, and only the small elements take the textured path
(`DRAW_TEX0`, 32x32 CT32). So the model's textures never enter `used_textures[]`,
which is decided in gfx_pc from the RDP tile/texture state (`G_SETTIMG` /
`G_SETTILE` / `G_SETTILESIZE`) at the time the mesh's combiner is picked.

Next: verify that per-mesh RDP texture state. If the tile registers are fine, the
suspect is `gfx_update_textures()` rejecting the texture (format/size) — the
trace above shows PSM=0 (CT32) and 32x32, which suggests the *last* texture state
rather than the model's own.

### Texture state is correct; combiner choice is per-mesh by design
At combiner-pick time on later batches (triage, removed):

    #201..206  usedtex=0  fmt=0 siz=3 tile=0,0..124,124 addr=0x703ea0
    #207..     usedtex=1 use=1   fmt=0 siz=3 tile=0,0..124,124 addr=0x6fd8c0

so the RDP texture state (a real 128x128 RGBA32 texture) is populated correctly by
the DL decoder, and some batches legitimately select the textured path. Meshes
with `usedtex=0` genuinely do not use TEXEL0 in their combine mode — the flat
shading path is a faithful approximation for those, not a workaround for a bug.

Remaining texture work is therefore narrower than assumed: verify the textured
meshes' appearance (PSM CT32 upload + palette/index formats) and the per-tile
texture selection when two textures alternate. Audio sequences and the triage
cleanup are still open.

### CORRECTION: no texel swap is needed — gfx_pc already converts textures
`gfx_pc` imports every texture format itself and reads the cart bytes with
explicit big-endian loads (`col16 = (addr[2i] << 8) | addr[2i+1]`), then hands the
rapi host-order data via `upload_texture()` / `upload_texture_ext(...)`. The
upload-time byte swap added earlier would therefore have corrupted already
converted texels. Removed (`ps2_gfx_tex_swap` deleted). This also means the CI4/
CI8 palette path needs no work: `import_texture_ci*` expands the u16 palette with
the same explicit BE loads.

### gfx_sp_reset: modelview stack identity-initialised
The matrix stack was never initialised, so anything drawn before the game's first
`gSPMatrix` was transformed by an all-zero matrix (measured: `MP = 0` for the
first batches of the process). Latent — the game loads a modelview before drawing
— but reading uninitialised memory is a real defect; the stack's top is now
identity on PS2. (Gated to TARGET_PS2 so the native/host builds keep their
existing behaviour.)

### Shader/colour investigation for the model (evidence chain)
- Model batches all use shader id `0x01200288`, `usedtex=0`, `fn=0`
  (`DRAW_COL0`). Decoding the id's 3-bit input fields (0..3 = vertex inputs,
  5/6 = TEXEL0/TEXEL0A, 7 = TEXEL1) gives only `SHADER_INPUT_1/2` entries — no
  texel input at all, so `gfx_cc_get_features` is right and this mesh genuinely
  does not sample a texture (the combine mode is shade/PRIM based).
- Lighting is OFF for these meshes (`geometry_mode & G_LIGHTING == 0`);
  `v->cn` carries real colours (measured `cn=0,212,255,255`, `0,182,255,255`,
  `0,85,255,255` — cyan family).
- But the combiner's first input maps to `CC_PRIM`, and PRIM for these meshes is
  `(0,0,0)`, so the emitted shade is black; the rapi's zero-RGB floor turns that
  into the grey seen on screen.

i.e. the pipeline is faithfully applying what the DL asks for. The visible
"grey blob" is a black-on-black mesh plus the flat-shading floor, not a pipeline
fault. Making the intro look right needs BK's real colour sources (PRIM/ENV per
mesh) — a fidelity task, not plumbing.

### Model now renders in real colours (cyan/blue)
The model's combiner asks for `CC_PRIM`, but PRIM is `(0,0,0)` for these meshes
while the vertex shade carries real colour (`cn=0,212,255,255` etc.). PS2 now
prefers the shade when PRIM is black and the shade is not. Screenshot: the model
draws as cyan/blue vertical faces with a gradient over the grey overlay — i.e.
per-vertex colours reach the GS.

### Removed the zero-RGB grey floor (it was greying the game's black letterbox)
With the PRIM->SHADE fallback supplying real model colours, the grey floor only
affected genuinely black prims — i.e. it painted BK's black letterbox/curtain
grey and washed out the whole scene. Removed from both gfx_pc and the rapi (the
opaque-alpha rule stays: BK's vertex alpha is 0 by design).

Result (screenshot): black background, two perspective-shaded bars with a
per-vertex blue/cyan gradient — animated. That is the pipeline doing real work:
perspective transform, per-vertex colour interpolation, correct clear.

### Clip-rejection distribution measured (normal, not a bug)
Cumulative rejects over a run: L=549 R=1131 B=435 T=1014 FAR=830 NEAR=885 of
1024. Spread across all six planes with no near-plane dominance, so the ~70%
rejection rate is the large cutscene geometry extending past the frustum, not a
transform defect. The perspective/vertex path is behaving correctly.

### Reference-emulation harness (ground truth for "actual game visuals")
An N64 core is available locally, so the ROM can be run as the reference:

    retroarch -L /usr/lib/libretro/mupen64plus_next_libretro.so build/us.v10/banjo.us.v10.z64
    grim -g "<retroarch window rect>" ref.png          # capture

First reference frame: **the Rareware logo** — gold rounded badge with the R and
"RAREWARE", on a bright blue-white gradient background with sparkles.

PS2 vs reference at the same point in the intro:

| element | reference | PS2 |
|---|---|---|
| background | bright blue-white gradient, full screen | **black** (quad missing/dark) |
| badge | ~40% of frame height, centred | two cyan bars spanning full height (≈10x too large, centre clipped) |
| badge colour | gold with texture | cyan flat |
| sparkles | many | none |

Transform measurements at that moment (triage, removed):
- `nvtx=25 pos=0,0,0 scale=1.000 ob0=-65,-91,-154` — identity modelview, vertex at z=-154
- `nvtx=16 pos=0,0,-300 scale=0.214 -> 1.346` (animated) — the scaling element
- `nvtx=12 pos=16000,14660,16311` — distant object (sky/sparkles)

So the pipeline works, but three visual defects are now precisely characterised:
background quad not drawn/dark, badge scale ~10x too large, colours/textures wrong.

### Background/colour trace: the colour path is correct
Packed colours emitted into the vertex buffer for the first batches (triage, removed):

    num_inputs=1 usetex=0 alpha=1  u32_4=80f6ffff  (opaque, r=f6 g=ff b=ff)
    num_inputs=2 usetex=0 alpha=1  u32_4=80ffb900  (opaque, r=00 g=b9 b=ff)

i.e. the first batches emit an opaque near-white and the bars emit the cyan we
see. **The colour path is not the defect** — those values are exactly what the
combiners ask for. What is wrong is *which geometry covers what*: the giant cyan
bars belong to the animated object measured at `pos=0,0,-300 scale=0.214→1.346`
whose own vertices reach y=1950, so it projects far outside the frame while the
badge is hidden behind/inside it.

Next step is therefore geometric, in this order:
1. Identify that animated `-300` object (its vertex list reaches ±1950) and check
   whether its vertices are correct in the converted model bin.
2. Re-check the badge's own modelview against the reference's ~40% frame height.

### The "giant bars" object is a legitimately large model, not a scale bug
Scanned all model bins for vertex extents >= 1000: **192** models qualify, e.g.
`id=957 min=(-323,-2,-373) max=(395,1558,377)`, `id=958 max=(368,1558,352)`.
So a model whose vertices reach y≈1950 under an animated `scale 0.214->1.346` at
`z=-300` is normal BK geometry (a big level/cutscene prop), not a mis-scaled
badge. The vertical band we see is that prop filling the frame while the badge
sits hidden behind/inside it.

Consequence: the next step is not "fix the scale" but **identify which model is
being drawn and why it is in front of the badge** — i.e. compare the PS2 frame's
draw order and the badge's own transform against the reference, rather than
touching the projection.

### Draw order + colour commands measured (intro is untextured 3D, colours from vertices)
Matched-frame reference (Mupen64Plus-Next) at the same cutscene point shows the
logo as **untextured 3D geometry** in vivid purple/green/yellow/red on a bright
blue-white gradient with sparkles — so the flat-shading path is the right model
for it, and the colours must come from vertex colours or per-part colour commands.

Draw order for the intro (all model draws in one frame):

    #01 bin=0x6fd860 tris=48 pos=-16000,-15306,-16305 scale=1.000   (distant: sky/sparkles)
    #02 bin=0x6975d0 tris=0  pos=0,0,0 scale=1.000
    #03 bin=0x697720 tris=4  pos=0,0,0 scale=1.000
    #04 bin=0x703e40 tris=18 pos=0,0,0 scale=0.214  (animated scale)
    #05 bin=0x6fd860 tris=48 ...                                    (repeats)

Colour commands actually reaching the interpreter in that frame:

    [ccol] env  255,255,255,255      (modelRender's white-env setup)
    [ccol] prim 0,0,0,0              (modelRender's black prim)

i.e. **no per-part colour commands at all**. The vivid part colours of the real
logo therefore come from vertex colours, and ours arrive as a uniform cyan
(measured earlier `cn=0,212,255,255` / `0,85,255,255`).

Next step: trace where modelRender derives `Vtx.cn` for these meshes (the
`BKModelVtxRef` fill path) and compare against the model bin's own vertex colours
— the colour defect is there, not in the renderer or the combine modes.

### Colour source exhausted: vertex colours are cyan/white/black, lighting off
Model-bin vertex colours read straight from the source buffers (triage, removed):

    bin=0x6fd870 count=29  cn0=0,212,255,255  cn1=0,182,255,255   (cyan)   <- distant 48-tri object
    bin=0x6975e0 count=4   cn0=255,255,255,0                      (white, alpha 0)
    bin=0x697730 count=12  cn0=255,255,255,178                    (white, alpha 178)
    bin=0x703e50 count=20  cn0=0,0,0,255                          (black)  <- 18-tri animated bin

Per-batch render state (triage, removed):

    [gmode] nvtx=25 geom=00002204 lighting=0 lights=2 amb=0,0,0 dir0=0,0,0
    [gmode] nvtx=4  geom=00082204 lighting=0 ...

So: lighting is OFF on every batch and the uploaded lights are all zero; the
vertex colours in the bin are cyan/white/black; the only colour commands are
env=white and prim=black. There is **no source in the current draw set that can
produce the reference's purple/green/yellow parts** — those must come from
textures, yet the combiners report `usedtex=0`.

That contradiction is the outstanding question, and it is now the single blocker:
either (a) the intro logo is drawn by a path we never see (e.g. sprites via
`gDPTextureRectangle`, of which zero occur in our DLs), or (b) the combine mode
decode loses the texture bit for BK's 2-cycle modes.

Evidence for (a): the opcode histogram has `texrect=0` for every run, i.e. BK's
sprite path never reaches the interpreter — while the reference intro clearly
composites 2D elements (sparkles, gradient).

### Matched-frame comparison + ROM-side DL scan (two decisive results)
1. **The ROM's own model DLs contain no `0xD7`** — but that was me looking up
   the wrong encoding. Under this build (`-DF3DEX_GBI`, i.e. the `#else` branch of
   gbi.h) `G_TEXTURE = 0xBB`, and the model gfx lists contain **`BB`:14430**
   plus `B7` (setgeometrymode) 13801, `B1` (tri2) 128102, `B6` 13801. So
   texturing *is* enabled per mesh and nothing is corrupted by conversion.
   Full model-gfx histogram: 04:27576 06:12931 B1:128102 B6:13801 B7:13801
   B8:13667 B9:670 BA:16670 BB:14430 BD:1397 BF:6627 E6:3954 E7:16054 F0:15260
   F2:9509 F3:19123 F4:91 F5:33949 FC:14430 FD:34474  (F0 = LOADTLUT, 15260!)
2. **Matched-frame capture** (PS2 frame 769 vs N64 ~780): still two cyan bars on
   black vs the reference's purple/green logo on a bright gradient. So the
   earlier "different cutscene time" explanation is wrong — our frame genuinely
   lacks the logo and the background.

The two bars are the distant 48-triangle object (`pos=-16000,-15306,-16305`,
cyan vertex colours) — a static sky element. The logo/background simply never
enter our draw set, even though the game loop runs (769 frames).

Leading hypothesis (next): the cutscene is **not progressing** because the audio
sequencer faults (`n_alCSeqNextEvent`, 41 TLB misses — the only remaining fault
class) break the music timing that drives the intro. Fixing the sequence asset
byte order is therefore on the critical path for the visuals, not just audio.

### Music sequence byte order fixed (41 faults gone) — but visuals unchanged
`ALCMidiHdr` is `{ u32 trackOffset[16]; u32 division; }` in big-endian. `n_alCSeqNew`
reads `trackOffset[i]` raw and forms `ptr + tmpOff`, so on the LE EE every track
pointer was garbage and the sequencer walked off the asset — the
`n_alCSeqNextEvent` TLB misses. Added `ps2_seq_convert()` (one-shot, pointer
registry) called from `n_alCSeqNew`.

Measured:
- TLB misses for a 20 s boot: **50 -> 9**. The remaining 9 are gameplay code
  (`triggerSwampHazardEffects +0x74`, `0x198e08`, `0x21b780`) — not audio, not gfx.
- Frame count still advances normally (673 frames at ~24 s).

**But the visual output is unchanged**: matched-frame capture (673) still shows
the two cyan bars from the distant sky object, and the draw set is still the same
four bins per frame. So the "cutscene stalls because audio timing is broken"
hypothesis is **disproven** — the sequencer fix was necessary but not sufficient.

Next: the intro's own actors are apparently never spawned/drawn (only the sky
object is). Check actor/marker spawn counts during the cutscene and whether the
level/cutscene asset class feeding them is still big-endian.

## 2026-12-22 — upstream sync, Z-mask + textured combiner + actor/model/sprite fixes; Rareware intro -> N64 intro live

### Upstream sync
- `banjo-kazooie` fast-forwarded to `origin/master` (`18dc6d2e`); 3 upstream commits cherry-picked cleanly onto `banjo-kazooie-ps2`'s `ps2` branch.
- `ps2sdk` updated to `origin/master` (`f59ffda`) and `gsKit` to `origin/master` (`19e43bc`) in `ps2sdk-vol`.

### Root causes fixed
1. **Missing `return` in `func_8032FB80` (`code_A5BC0.c`)**: IDO preserved `$v0` across the tail call to `marker_init()`, whereas GCC 15 `-O2` dropped it, returning NULL to `baMarker_init` (6 TLB misses -> 0).
2. **PS2 GS Z-write when depth test is disabled (`gfx_ps2_rapi.c`)**: `gDPFillRectangle` (batch 0, `depth_test=false`, `z=-1.0` -> PS2 `z=65535`) was writing `z=65535` into the center of the Z-buffer because GS `ZTST=ALWAYS` still writes Z unless `ZMSK=1`. Enforcing `ZMSK = z_mask || !z_test` eliminated the black center hole and revealed the full skybox.
3. **Big-endian bitfields in `NodeProp`/`Prop`/`OtherNode` (`ps2_asset_convert.c`, `code_A5BC0.c`)**: plain word byte-swapping left C bitfields in reversed bit order on LE EE (`category`, `isModelProp`, `isActorProp`, `spriteId`, etc.), preventing cutscene actors from spawning. Rewrote `ps2_convert_cube_props` / `ps2_convert_other_nodes` to unpack BE bitfields into native struct fields, and replaced raw BE `((u16*)prop)` bit-shifts in `func_8032CD60`.
4. **Model conversion completeness (`ps2_asset_convert.c`)**:
   - Made `ps2_convert_geo_list` recursive with a visited bitmap across all `branch_offset` targets (`UNK0`, `SORT`, `BONE`, `CALL`, `LOD`, `SELECTOR`, `DRAWDIST`, `UNKE`, `CAMERA`) and fixed `next == 0` payload span.
   - Added `ps2_convert_anim_vtx_list` (`off[9]`) and `ps2_convert_anim_tex_list` (`off[10]`) — unconverted `anim_vertices_list` in `ASSET_3A6_MODEL_INTRO_N64_CUBE` had been overwriting `geo_list`.
   - Relaxed `vtx_count <= 0` -> `vtx_count < 0` so valid zero-vertex dummy models (`id=1081`) convert cleanly.
5. **Stack overflow in `gfx_pc.c`**: `import_texture_*` allocated up to 32 KiB `rgba32_buf` arrays on thread5's N64-sized stack, crashing into `bk_rom_data`. Moved to a shared 32 KiB static buffer; also added `line_size_bytes == 0` divide-by-zero guard in `import_texture()`.
6. **Textured 2-input combiner (`gfx_ps2_rapi.c`) + 2-cycle fold (`gfx_pc.c`)**: `draw_triangles_tex_col_col` was drawing `INPUT_2` (`ENV = white`) as an opaque base and additively blending `TEXEL0` on top, turning every textured mesh solid white. Changed to direct `TEXEL0 * INPUT_2` modulation with normal blending.
7. **Sprite conversion ordering (`code_B3A80.c`, `code_BD100.c`, `ps2_asset_convert.c`)**: convert `BKSprite` in `codeB3A80_getSprite` and `func_80344A1C` before reading `frameCnt`/`unk8`/`unkA`, with BE pre-validation in `ps2_convert_sprite_fields`.

### Verified state
- `map=31` (`MAP_1F_CS_START_RAREWARE`): runs all 96 frames with **0 TLB misses**, rendering the soft-edged black circle iris transition, tilting blue/white skybox, lens flare glow, and white-out transition into `map=30`.
- `map=30` (`MAP_1E_CS_START_NINTENDO`): spawns all intro actors (Banjo, Kazooie, etc.), runs 27+ frames with 0 traps.
- Next frontier: `BKAnimationFileBin` byte-order conversion (`__anim_update_tripleBuffer` -> `animcommoncache_get` currently hits bogus ID `0x1d20` and NULL `animationfilebin_getBoneTransformList`).

## 2026-12-22 (part 2) — BKAnimationFileBin + Union_glspline + animMtxList stack fix + backface culling + texcache flush

### Root causes fixed
1. **Animation asset conversion (`animationfile.h`, `animationfile.c`, `ps2_asset_convert.c`, `code_B3A80.c`)**:
   - Added LSB-first bitfields for `BKAnimationFileElement` and `BKAnimationFileElementData` under `#ifdef TARGET_PS2`, added `ps2_anim_convert()` (swapping all 16-bit header/element/keyframe words with bounds checks), hooked into `assetcache_get()` for animation asset IDs `1..0x02C9`, and added a NULL guard in `animationfilebin_getBoneTransformList`.
2. **Cutscene/path spline event nodes (`prop.h`, `ps2_asset_convert.c`, `code_B9770.c`)**:
   - Root cause of the bogus `0x1d20` animation ID in `map=30`: `cube->prop1Ptr` entries with `bit0 == 1` are `Union_glspline` cutscene/path event nodes (5x 32-bit big-endian words with bitfields), not normal `NodeProp`s. Reversed `NodeProp` and `Union_glspline` bitfield order under `#ifdef TARGET_PS2`, handled `bit0 == 1` separately in `ps2_convert_cube_props` (keeping `unk4` as two LE `u16` halves so `NodeProp.bit0` stays valid, reassembled into `u32` in `func_803411B0`).
3. **Stack buffer overflow in `animMtxList_setBoned` (`code_630D0.c`)**:
   - The decomp declared `f32 sp88[3]` (12 B), while `func_80345274` / `func_802515D4` write/read `f32[3][3]` (36 B). Under GCC 15 `-O2`, this overflowed 24 bytes into saved `$s0-$s2` on the stack, corrupting `model_bin`/`gfx`/`mtx` in `modelRender_draw` with float values (`0x3f800000`, `0x3f41ccc4`). Fixed to `f32 sp88[3][3]` under `#ifdef TARGET_PS2`.
4. **Inverted backface culling (`gfx_pc.c`)**:
   - Removed the `#ifdef TARGET_PS2` inversion of `G_CULL_FRONT` / `G_CULL_BACK` in `gfx_sp_tri1` (which runs in standard OpenGL NDC space before Y-flip, so inverting it was dropping front faces and drawing only back faces). Rendered triangle counts in `map=30` jumped from ~53 to 119–309 per frame.
5. **Texture-cache flush NULL deref (`gfx_pc.c`, `gfx_ps2_rapi.c`)**:
   - When the 512-entry texture cache wrapped at `t=59.5s`, `gfx_ps2_flush_textures()` nulled `cur_tex[0..1]` without clearing `gfx_texture_cache.hashmap` or marking both tiles dirty, faulting in `gfx_ps2_set_sampler_parameters` / `gsKit_TexManager_bind`. Cleared hashmap and marked tiles dirty on flush, and guarded NULL `cur_tex` / `rendering_state.textures`.

### Verified state
- **PS2 PCSX2**: `map=31` (Rareware logo, ~353 frames) transitions cleanly into `map=30` (N64 intro forest/band cutscene, 1,700+ frames tested) with **0 TLB misses** across a 54-second run (and 1 late TLB miss in `func_803246F0` at `t=62.8s` in a 65-second run). Full textured 3D forest geometry (trees, bushes, ferns, wood) renders live.
- **Native N64 ROM**: byte-exact match preserved (`1fe1632098865f639e22c11b9a81ee8f29c75d7a`, `banjo.us.v10.z64: OK`).

## 2026-12-22 (part 3) — libpad controller input, Title Screen, and Banjo's House File Select live

### Root causes fixed
1. **PS2 `libpad` controller input (`os_cont.c`, `Makefile`)**:
   - Linked `-lpad` and wired `SifInitRpc(0)` + `rom0:SIO2MAN` + `rom0:PADMAN` + `padInit(0)` + `padPortOpen(0, 0, s_pad_buf)` into `osContInit`.
   - Fixed `OSContPad` size from 4 bytes to its true 6-byte layout (`u16 button, s8 stick_x, s8 stick_y, u8 err, u8 pad`).
   - Mapped DualShock2 buttons + left analog stick + right analog stick (C-buttons) to N64 inputs in `osContGetReadData` (with digital D-pad fallback and automatic DualShock analog mode).
2. **Stateless sprite & MIDI sequence conversion (`ps2_asset_convert.c`)**:
   - Replaced pointer/ID registries (`ps2_converted_ptrs`, `ps2_converted_ids`, `ps2_seq_done`) with stateless BE→LE validation so buffers freed via `bk_free` and reused across map transitions are never skipped or double-swapped.
   - `ps2_seq_convert`: idempotent per-word check (`trackOffset[i] >= 0x00100000`, `division >= 0x00010000`).
   - `ps2_convert_sprite_fields`: added `0x20`-byte RGBA16 palette skip for `SPRITE_TYPE_CI4` (`type & 0x001`), fixing File Select CI4 sprite `id=1750` chunk alignment.
3. **Additional fixes (`structs.h`, `code_9D760.c`, `code_4C020.c`, `gfx_ps2_rapi.c`)**:
   - Reversed `BKSprite.unkC` bitfields under `#ifdef TARGET_PS2` (`structs.h`).
   - Guarded `func_803246F0`/`func_80324770` pointer/index bounds (`code_9D760.c`).
   - Wrapped N64 anti-tamper MMIO probe `OS_PHYSICAL_TO_K1(0x22C)` in `gWorldExitPad_update` (`code_4C020.c`) under `#ifndef TARGET_PS2`.
   - Guarded NULL `cur_tex[1]` in `draw_triangles_tex_tex_col` (`gfx_ps2_rapi.c`).

### Verified state
- **PS2 PCSX2**:
  - `map=31` (Rareware) → `map=30` (N64 intro) → press Start (`Return`) → **`mode=7 map=2` (Banjo-Kazooie™ Title Screen**, full-color logo, `©1998 NINTENDO/RARE`, Mumbo's Mountain background) → press Start (`Return`) → **`map=145` (`MAP_91_FILE_SELECT` — Banjo's House**, rendering Tooty's framed picture, daisy wallpaper, and flower vase).
- **Native N64 ROM**: byte-exact match preserved (`1fe1632098865f639e22c11b9a81ee8f29c75d7a`, `banjo.us.v10.z64: OK`).
- **Next frontier**: 3D near-plane clipping (diagonal cut on polygons crossing near plane / GS XYZ2 bounds), NULL `Mtx*` guard in `gfx_run_dl` (`0x2a42f4`), and `audsrv` audio output.

## 2026-12-22 (part 4) — 0 TLB misses through Title Screen -> File Select -> New Game 1

### Root causes fixed
- **`gfx_pc.c`**:
  - Added NULL pointer guards in `gfx_sp_matrix`, `gfx_sp_vertex`, and `G_DL` branch/call targets, plus a zero-word (`opcode 00, w0=0, w1=0`) bailout in `gfx_run_dl` so a NULL/zero display list cannot wedge the graphics thread.
  - Fixed `if (!clip_or && clip_and)` -> `if (!clip_or)` in `gfx_clip_triangle` so in-frustum triangles take the fast path.

### Verified state
- **PS2 PCSX2**: **0 TLB misses** across a full 60-second / 1,025-frame run through 5 consecutive maps:
  - `map=31` (Rareware logo) → `map=30` (N64 intro) → press Start → `mode=7 map=2` (Banjo-Kazooie™ Title Screen) → press Start → `map=145` (`MAP_91_FILE_SELECT` — Banjo's House, rendering Banjo, Kazooie, Tooty's picture, wallpaper, and vase) → press A twice → `map=123` (`MAP_7B_CS_INTRO_GL_DINGPOT_1` — New Game 1 opening cutscene).
- **Native N64 ROM**: untouched (`src/pc/gfx/gfx_pc.c` is PS2-only); `banjo.us.v10.z64` remains byte-exact (`1fe1632098865f639e22c11b9a81ee8f29c75d7a`).
- **Next frontier**: diagnose the diagonal missing-geometry cut in 3D scenes, and wire up `audsrv` audio output.

## 2026-12-22 (part 5) — Fixed P_matrix multiply order & shader pool; full-screen 3D across Title, File Select, and New Game 1

### Root causes fixed
1. **Backwards `G_MTX_PROJECTION | G_MTX_MUL` order (`gfx_pc.c`)**:
   - `gfx_sp_matrix` had been post-multiplying `rsp.P_matrix * matrix` (`persp * lookAt`) instead of pre-multiplying `matrix * rsp.P_matrix` (`lookAt * persp`). Because `gfx_pc` uses row vectors, projecting before applying `lookAt` rotated the near/far clip planes by the camera orientation, slicing every 3D scene diagonally and dropping up to 99% of triangles. Restoring `gfx_matrix_mul(rsp.P_matrix, matrix, rsp.P_matrix)` fixed all 3D scenes immediately.
2. **`shader_program_pool` overflow (`gfx_ps2_rapi.c`)**:
   - Once all 3D geometry became visible, `shader_program_pool[64]` overflowed at `t=39.1s`. Bumped to `MAX_SHADER_PROGRAMS = 256` (`uint16_t`) with bounds clamping.

### Verified state
- **PS2 PCSX2**: **0 TLB misses** across 70s / 1,281 frames through all 5 maps: Rareware (`map=31`), N64 intro (`map=30`), Title Screen (`mode=7 map=2`, full-screen Mumbo's Mountain + Banjo-Kazooie™ logo), Banjo's House File Select (`map=145`, full-screen room with Tooty's picture, daisy wallpaper, wooden floor, window, vase), and New Game 1 opening cutscene (`map=123`, Gruntilda's Lair archway + bubbling cauldron).
- **Native N64 ROM**: untouched (`src/pc/gfx/` is PS2-only; `1fe1632098865f639e22c11b9a81ee8f29c75d7a`).

## 2026-12-23 — VU0 COP2 SIMD, VU1 PATH1 `XGKICK` microprogram, and `I4`/`I8`/`RGBA32`/`TCC` alpha fixes

### Hardware acceleration & fixes
1. **VU0 COP2 macro-mode SIMD (`src/pc/gfx/gfx_pc.c`)**:
   - Enabled EE GCC 15 COP2 VU0 inline assembly (`$vf0..$vf8`, `$ACC`, `$Q`) for `gfx_normalize_vector` (`vrsqrt` + `vmulq`), `gfx_matrix_mul` (4×4 matrix multiply), and `gfx_sp_vertex` (hoisting light updates and `rsp.MP_matrix` + aspect scale into `$vf1..$vf5` once per `gSPVertex` batch).
   - Fixed stack alignment of `matrix` in `gfx_sp_matrix` (`float matrix[4][4]` → `mat4 matrix`, 16-byte aligned for `lqc2`), and bumped `color_combiner_pool` from 64 to `MAX_COLOR_COMBINERS = 256` (`uint16_t`).
2. **VU1 Microprogram + VIF1 PATH1 `XGKICK` (`src/ps2/vu1_draw.vsm`, `src/pc/gfx/gfx_ps2_rapi.c`, `Makefile`, `ps2/linkfile`)**:
   - Added a double-buffered (`BASE=0`, `OFFSET=512`) VU1 microprogram (`vu1_draw_tex` and `vu1_draw_col`) assembled with `dvp-as` and linked into `.rodata` (`*(.vutext)` / `*(.vudata)`).
   - VU1 performs viewport scale/offset, Z clamping (`maxx.z` / `miniz.z`), 12.4 fixed-point `XYZ2` conversion (`ftoi4.xyz` + `sub.w`), and kicks PACKED GIFTAG directly to the GS over PATH1 (`xgkick`).
   - Replaced `dmaKit_send(DMA_CHANNEL_VIF1, ...)` with a direct `vu1_dma_send`/`vu1_dma_wait` helper writing `D1_MADR`/`D1_QWC`/`D1_CHCR` directly (working around `dmaKit`'s `DMA_QWC[DMA_CHANNEL_VIF1] == 0` bug that left `D1_QWC = 0` / 64K-qword transfers).
   - Routed `DRAW_TEX0_COL0`, `DRAW_TEX0_COL0_COL1`, `DRAW_TEX0_COL0_TEXA`, `DRAW_TEX0`, and `DRAW_COL0` through VU1 PATH1 `XGKICK`.
3. **Alpha channel fixes on effects & cutouts (`src/pc/gfx/gfx_pc.c`, `src/pc/gfx/gfx_ps2_rapi.c`)**:
   - Fixed `import_texture_i4` and `import_texture_i8` to set alpha from intensity (`GFX_TEXALPHA_CONV(SCALE_4_8(intensity))` / `GFX_TEXALPHA_CONV(intensity)`) per N64 RDP semantics (`R=G=B=A=I`) instead of `GFX_ALPHA_ONE`, eliminating solid black boxes around smoke, dust, clouds, and HUD shadow bars.
   - Added `GFX_TEXALPHA_CONV` (`a >> 1`) to `import_texture_rgba32` for PS2's `0..0x80` alpha range.
   - Set `GS_SETREG_TEX0` `TCC = 1` (`GS_TCC_RGBA`) unconditionally so alpha-tested cutouts (`ATE=1`) still read texture alpha when blending (`ABE=0`) is off.

### Verified state
- **PS2 PCSX2**: **0 TLB misses** with both VU0 COP2 and VU1 PATH1 `XGKICK` (`[vu1] microprogram uploaded (80 insns, tex=0 col=40)`) active across Rareware (`map=31`), N64 intro (`map=30`), Title Screen (`mode=7 map=2`, soft translucent dust puff under logo), and Banjo's House File Select (`map=145`, smooth translucent HUD bars & cloud, solid blue frame).
- **Native N64 ROM**: untouched (only PS2-only files touched); `banjo.us.v10.z64` remains byte-exact (`1fe1632098865f639e22c11b9a81ee8f29c75d7a`).

## 2026-12-23 (part 2) — Playable Spiral Mountain (`map=1`) + Pause Menu (`mode=4`)

### Root causes fixed
1. **Universal `BKSprite` BE→LE conversion (`src/core1/sprite.c`, `src/ps2/ps2_asset_convert.c`)**:
   - `fxlifescore_draw` / `func_80348044` loaded HUD sprite `0x7E0` directly via `sprite_getFramePtr` (bypassing `spriteRender_drawWithSegment`), leaving `chunkCnt` big-endian and wedging `do { ... } while (sp10C != 0)` on the first gameplay frame of Spiral Mountain.
   - Hooked stateless `ps2_sprite_convert_ptr()` directly into `sprite_getFramePtr` and `sprite_getFrameCount` under `#ifdef TARGET_PS2`, and added alignment + chunk-size bounds guards in `ps2_convert_sprite_fields`.
2. **`import_texture_rgba32` buffer overflow & `abort()` guards (`src/pc/gfx/gfx_pc.c`)**:
   - Clamped `import_texture_rgba32` pixel count to `sizeof(s_ps2_tex_import_buf) / 4` (preventing BSS corruption into adjacent state that caused a null-pointer jump / BIOS reboot in Spiral Mountain).
   - Replaced `abort()` on unsupported `(fmt, siz)` in `import_texture` with a rate-limited warning and clean `return`.
3. **Intro cutscene skip on fresh PS2 boots (`src/core2/code_956B0.c`)**:
   - Allowed `Start` to skip the 4-minute opening cutscene (`cutscene_skipIntroCutsceneCheck`) even before an EEPROM save exists under `#ifdef TARGET_PS2`.

### Verified state
- **PS2 PCSX2**: Reached playable **Spiral Mountain (`map=1`)** outside Banjo's House with **0 TLB misses in Spiral Mountain**, opened and closed the **Pause Menu (`mode=4`)** (rendering Banjo/Kazooie, 5 golden honeycombs, life/Jiggy/Tooty/note/button icons), and resumed live gameplay (`tick=1025..1601`, 600+ frames).
- **Native N64 ROM**: byte-exact match verified (`1fe1632098865f639e22c11b9a81ee8f29c75d7a`, `banjo.us.v10.z64: OK`).

## 2026-12-23 (part 3) — Live PS2 SPU2 Audio (`n_audio` HLE mixer + `audsrv`)

### Implementation
1. **Embedded IOP audio drivers (`src/ps2/ps2_irx.s`, `Makefile`)**:
   - Embedded `libsd.irx` and `audsrv.irx` into `.rodata` via `.incbin` (~35 KiB total) so audio works standalone on both PCSX2 and real PS2 hardware (`ps2link`) with zero external IRX files.
   - Added `-DN_MICRO` to `PS2_CFLAGS` so `src/core1/n_audio/` emits Banjo-Kazooie's real `N_MICRO` (`n_audio`) `Acmd` ABI matching both retail N64 and `src/port/Audio/mixer.c`.
2. **`n_audio` RSP HLE dispatcher (`src/ps2/os_sp.c`)**:
   - Wired `M_AUDTASK` in `osSpTaskStartGo` to decode all 13 `n_audio` `Acmd` opcodes (`A_ADPCM`, `A_CLEARBUFF`, `A_ENVMIXER`, `A_LOADBUFF`, `A_RESAMPLE`, `A_SAVEBUFF`, `A_SETVOL`, `A_DMEMMOVE`, `A_LOADADPCM`, `A_MIXER`, `A_INTERLEAVE`, `A_POLEF`, `A_SETLOOP`) into `src/port/Audio/mixer.c` (`a*Impl`), with pointer-range guards (`0x00100000..0x02000000`).
3. **SPU2 streaming via `audsrv` (`src/ps2/os_ai.c`)**:
   - Initialized `SifInitRpc(0)` + `SifLoadFileInit()` + `sbv_patch_enable_lmb()` + `SifExecModuleBuffer()` for `libsd`/`audsrv` and `audsrv_init()`.
   - Snapped requested `22000Hz` to `audsrv`-supported `22050Hz` 16-bit stereo (returning `22050` from `osAiSetFrequency` so `n_audio` pitch math matches with 0% error).
   - Streamed mixed stereo 16-bit PCM non-blockingly in `osAiSetNextBuffer` via `audsrv_available()` + `audsrv_play_audio()`.

### Verified state
- **PS2 PCSX2**: `libsd 1.04` + `audsrv 1.04` loaded cleanly (`22050Hz 16-bit stereo`), 360+ stereo PCM buffers streamed with real dynamic music waveforms (`peak=0 -> 3455 -> 12294 -> 5444`, steady ~50% `audsrv` ring-buffer occupancy), **0 TLB misses**.
- **Native N64 ROM**: untouched (only PS2-only files and `PS2_CFLAGS` modified); `banjo.us.v10.z64` remains byte-exact (`1fe1632098865f639e22c11b9a81ee8f29c75d7a`).


## 2026-12-23 (part 4) — Skeletal models, exposure, seamless tile borders, CI textures & mixer bounds

### Fixes
1. **Skeletal/boned character models (`src/ps2/ps2_asset_convert.c`)**:
   - Fixed `ps2_convert_animation_list()` starting at `p + 6` instead of `p + 8` (`BKAnimationList` has 2 bytes of struct padding before 4-byte-aligned `BKAnimation animations[]`). Eliminated stretched limbs and triangle spikes on Banjo and other skeletal characters.
2. **200% overexposure on 2-input textured combiners (`src/pc/gfx/gfx_ps2_rapi.c`)**:
   - `gfx_pc.c` leaves `num_inputs >= 2` vertex colors unhalved (`0..255`), while PS2 GS `TFX = MODULATE` treats `0x80` as `1.0` (`0xFF` = 2× brightness). Halved RGB channels for `DRAW_TEX0_COL0_COL1` in both `vu1_draw_triangles_tex()` and `draw_triangles_tex_col_col()`.
3. **Seamless tile borders (`src/pc/gfx/gfx_pc.c`, `src/pc/gfx/gfx_ps2_rapi.c`)**:
   - Fixed `#define G_TX_CLAMP` in `gfx_ps2_rapi.c` from `(1 << 2)` (`4`) to `2` (matching N64 `gbi.h`), so clamped textures actually use `GS_CMODE_CLAMP` instead of `GS_CMODE_REPEAT`.
   - Honored N64 `masks == 0` / `maskt == 0` (`G_TX_NOMASK` → clamp) in `gfx_dp_set_tile()`, and enabled PS2 GS hardware `GS_CMODE_REGION_CLAMP` (`MINU=0, MAXU=w-1`, `MINV=0, MAXV=h-1`) for non-power-of-two textures in `draw_set_clamp()` — eliminating seams on multi-chunk `BKSprite`s (`BANJO-KAZOOIE` logo).
4. **CI texture cache & VRAM flush (`src/pc/gfx/gfx_pc.c`, `src/pc/gfx/gfx_ps2_rapi.c`)**:
   - Keyed `gfx_texture_cache_lookup()` on `rdp.palette` and CI4 sub-palette index, tracked `rdp.tlut_count` from `G_LOADTLUT` (preventing `gDPLoadTLUT_pal16` out-of-bounds palette reads), fixed `G_IM_SIZ_4b` byte count in `gfx_dp_load_tile()`, bumped `gfx_texture_cache.pool` to 512, zeroed `pool` on flush, and executed `gsKit_queue_exec` + `gsKit_queue_reset` + `dmaKit_wait` + `gsKit_TexManager_invalidate` before resetting `tex_cache_ptr`.
5. **Decal Z-offset poke-through (`src/pc/gfx/gfx_ps2_rapi.c`)**:
   - Reduced `ZMODE_DEC` `z_offset` from `16.0f` to `2.0f` in 16-bit Z (`GS_PSMZ_16`) to stop decals/doors from poking through walls at mid/far distance.
6. **`n_audio` HLE mixer DMEM bounds (`src/port/Audio/mixer.c`)**:
   - Expanded `BUF_SIZE` from `3072` to `8192` and `adpcm_table` to 16 entries with bounds guards under `#ifdef TARGET_PS2`, preventing `.bss` overwrites during level transitions.

### Verified state
- **PS2 PCSX2**: Title Screen (`BANJO-KAZOOIE` logo completely seamless, natural grass/character exposure), Gruntilda's Lair cutscene (proper dark stone/moss exposure), and Spiral Mountain (`map=1`, Banjo's skeletal model intact with live SPU2 audio).
- **Native N64 ROM**: byte-exact match verified (`1fe1632098865f639e22c11b9a81ee8f29c75d7a`, `banjo.us.v10.z64: OK`).


## 2026-12-23 (part 5) — Native PS2 GS CLUT (`PSMT4`/`PSMT8`) textures & 24-bit Z-buffer (`GS_PSMZ_24`)

### Hardware upgrades
1. **Native GS paletted textures (`src/pc/gfx/gfx_pc.c`, `src/pc/gfx/gfx_ps2_rapi.c`)**:
   - `import_texture_ci4()` now uploads N64 CI4 textures natively as `GS_PSM_T4` (nibble-swapped for GS low-nibble-first packing) with a 16-entry `GS_PSM_CT16` CLUT (32 bytes) instead of expanding to 32-bit RGBA — **8× less GS VRAM and GIF DMA**.
   - `import_texture_ci8()` now uploads N64 CI8 textures natively as `GS_PSM_T8` with a 256-entry CSM1-swizzled `GS_PSM_CT16` CLUT (512 bytes) instead of expanding to 32-bit RGBA — **~3.5× less GS VRAM and GIF DMA**.
   - Combined with existing `RGBA16` → `GS_PSM_CT16` uploads, VRAM pressure drops dramatically across all maps.
2. **24-bit hardware Z-buffer (`src/pc/gfx/gfx_ps2_wapi.c`, `src/pc/gfx/gfx_ps2_rapi.c`)**:
   - Upgraded `gs_global->PSMZ` from `GS_PSMZ_16` to `GS_PSMZ_24` (256× deeper Z precision) and updated `PS2_Z_MAX = 16777000.0f` across `viewport_transform()`, `vu1_draw_triangles_tex()`, and `vu1_draw_triangles_col()` (`ZMODE_DEC` offset `256.0f` = 0.0015% of Z range).

### Verified state
- **PS2 PCSX2**: Title Screen (CI8 `BANJO-KAZOOIE` logo rendered via `GS_PSM_T8` + CSM1 CLUT), File Select, and Gruntilda's Lair cutscene verified cleanly with 24-bit Z-buffer.
- **Native N64 ROM**: untouched (PS2-only files + `#ifdef TARGET_PS2` blocks only).


## 2026-12-23 (part 6) — Pipelined 3-vertex VU1, EE UCAB DMA, 128-bit MMI SIMD audio, DualShock 2 C-buttons

### Hardware upgrades
1. **Software-pipelined 3-vertex VU1 microcode (`src/ps2/vu1_draw.vsm`)**:
   - Interleaved all 3 vertices of each triangle (`vf05`/`vf06`/`vf07`) to hide 4-cycle FMAC latency and pre-zeroed `vf08..vf10.w` (ADC=0) before the loop, cutting VU1 cost from ~81 cycles/triangle to ~28 cycles/triangle (~3× VU1 speedup) in the same 80-instruction footprint.
2. **EE UCAB (`0x30000000`) VIF1 double-buffers (`src/pc/gfx/gfx_ps2_rapi.c`)**:
   - Aligned `s_vif1_buf` to 64 bytes, flushed once at init, and routed all VIF1 packet writes through Uncached Accelerated memory (`0x30000000 | addr`), eliminating per-kick `SyncDCache()` overhead and D-Cache pollution.
3. **128-bit R5900 MMI SIMD audio interleaving (`src/port/Audio/mixer.c`)**:
   - Vectorized `aInterleaveImpl()` under `#ifdef TARGET_PS2` using 128-bit `lq`/`pextlh`/`pextuh`/`sq` (8 stereo L/R sample pairs per iteration) on 16-byte-aligned `.bss` `rspa.buf`. (Note: EE Scratchpad RAM `0x70000000` was tested and reverted because persistent DMEM state across thread switches collided with SDK/system use.)
4. **DualShock 2 right analog stick (`src/ps2/os_cont.c`)**:
   - Mapped `rjoy_h`/`rjoy_v` to N64 C-buttons (`N64_L/R/U/D_CBUTTONS`) for camera control.

### Verified state
- **PS2 PCSX2**: Pipelined VU1 microprogram (`80 insns`, `tex=0 col=40`) + UCAB DMA + MMI SIMD audio verified with **0 TLB misses** and clean dynamic PCM peaks (`peak=0 -> 3328 -> 6999 -> 4942`).
- **Native N64 ROM**: untouched (PS2-only files + `#ifdef TARGET_PS2` blocks only).


## 2026-12-23 (part 7) — In-game bold/dialog text (`print_init`), `bk_free` guard & 3D terrain repeat fix

### Changes
1. **Re-enabled in-game text (`src/core2/print.c`)**:
   - Re-enabled `print_init()`, `print_setBoldFontTexture()`, and `_printbuffer_push_new()` now that `sprite_getFramePtr()` auto-converts `BKSprite` headers.
   - Fixed `print_setBoldFontTexturePixel()` under `#ifdef TARGET_PS2` for little-endian `u16` RGB5551 texel loads and `u8[4]` RGBA8888 pixel writes.
   - Cast `switch((u8)letter)` in `_printbuffer_draw_letter()` under `#ifdef TARGET_PS2` so font control codes `0xFD`/`0xFE`/`0xFF` match on signed-`char` PS2 GCC.
2. **Heap safety (`src/core1/memory.c`)**:
   - Added `#ifdef TARGET_PS2` bounds + double-free guard in `bk_free()` to prevent `_heap_defragEmptyBlock` NULL-deref faults on invalid frees.
3. **3D terrain repeat fix (`src/pc/gfx/gfx_pc.c`)**:
   - Removed the `masks == 0 → G_TX_CLAMP` override in `gfx_dp_set_tile()` so repeating 3D terrain textures with `G_TX_NOMASK` tile properly instead of clamping into stretched stripes (`#define G_TX_CLAMP 2` + `GS_CMODE_REGION_CLAMP` on NPOT textures already handles seamless sprite borders).

### Verified state
- **PS2 PCSX2**: File Select renders live in-game text (`"USE THE CONTROL STICK TO SELECT A GAME"`, `"GAME 1 EMPTY"`), Spiral Mountain (`map=1`, `tick=1153..1665`) runs cleanly with live SPU2 audio (`peak=0 -> 10769 -> 6209 -> 5260`).
- **Native N64 ROM**: byte-exact match verified (`1fe1632098865f639e22c11b9a81ee8f29c75d7a`, `banjo.us.v10.z64: OK`).
