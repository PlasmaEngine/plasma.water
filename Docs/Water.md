# Water: setting it up, how it looks, and how bodies join

For people who place water in a scene. What the code does is in the source and in the Readme.

## Trying matched waves

Open a Water Profile and choose **Match Gameplay Waves**, or compare a **(matched)** preset with the current
profile in the Presets panel. Ocean, North Sea, Tropical Lagoon, Mountain Lake and Muddy River each have a
matched variant. Apply the changes as one undoable edit. Existing assets retain their settings. Binary profile
version 7 adds Match Gameplay Waves and Shared Scattering. Both load off for versions 1 through 6.

The renderer evaluates the same seeded components as the gameplay query at the undisplaced world XY and
fixed simulation tick. The base has no lateral displacement. The spectrum adds visual wind waves and chop,
and interactions still add ripples. Fresh contacts locally suppress the cosmetic displacement. Rivers use the
flow heading for the world-space base and ribbon coordinates for surface detail. For a matched junction,
enable the option on both bodies. A mixed pair retains the legacy wave blend.

Matched wind waves are the same on every tier that draws them. Balanced, High and Ultra share the large tiles, with
the same waves at the same height in the same place, and a lower tier only leaves out the shortest ones. So a player
on Balanced and one on Ultra see the same crests, and changing the quality keeps the sea. Their phases advance in whole
steps per simulation tick and stay exact however long a world runs. The pattern repeats after 4.85 hours. Small surface
detail (micro normals, foam drift) and profiles without Match Gameplay Waves still use the running time as a float.

The shared tiles come at a price on Ultra: its second tile carries more of the waves than it does without the option, so
the sea repeats sooner at that scale (70 m with the Ocean preset, 235 m with North Sea), as it does on High. Matched
waves also sit half a texel away from where the same seed puts them without the option, because that is where the
gameplay query expects them.

The Spectrum tab shows the effective bands at the selected preview quality. Low keeps the base alone.
Balanced allows two 128² cascades, High three 128² and Ultra four 256². Hardware support can lower these
limits. Four distinct spectra can be visible together. Bodies with the same simulation inputs share a field.
Visible fields keep their slots, extra bodies keep the base, and newly admitted detail fades in over 0.25 s
after overflow. History resets on a changed spectrum, world change or time reset.

Use **Fit clarity** to convert a legacy shallow tint to shared extinction at **Refraction Depth**. The fit
subtracts the fog density from each extinction channel. If the absorption would be outside the allowed range,
the conversion leaves the profile untouched and Validation explains the issue. Inspect RGB transmission in
Validation, then enable **Shared Scattering** to use the same direct sunlight integral above and below water.
Shared Scattering requires Shared Extinction. The fit preserves direct transmission at the reference depth.
Scattering, reflections and haze still affect the final colour.

## Matching surface and underwater light

Underwater transmission follows the distance along each camera ray, up to the nearest wall, water exit or distance limit.
This correction applies to **every profile**, including existing assets with Shared Extinction off.
Wide-angle underwater views can darken towards the edges because those rays travel farther through the water.

Turn on **Shared Extinction** in the profile's Underwater group to use Absorption plus Underwater Fog Density
for surface transmission as well. With this option, sunlight entering the water also fades on its way to each
scattering point. A low sun travels farther through water than an overhead sun. The approximation assumes a locally
horizontal surface and a directional light. Without that light, the direct scattering contribution is zero.
The dominant sun colours the shared scattering term and scales it by its intensity divided by 10, clamped to
the range 0–4. An intensity of 5 gives half the direct scattering of 10 at the same angle. The existing
underwater light scale keeps very bright suns bounded. Transmission is independent of sun intensity.
At a junction with a legacy profile, the blend weight fades between the legacy scattering term and this
sunlit term, so switching profiles can change brightness as well as colour.

Haze and shafts remain separate controls. Leave the option off to keep the shallow-colour and refraction-depth
fit at the surface and the original underwater scattering response. Profiles saved before version 6 load with it off.

For inspection, set `Water.Debug.JunctionPatches` to 19 for screen-space reflection validity, 20 for perceptual
roughness or 21 for the resolved environment reflection. Set it back to 0 for the normal view.

| Water.Debug.JunctionPatches | Diagnostic |
| --- | --- |
| 22 | Base geometry alone, with signed base height shown in grey |
| 23 | Signed visual wave displacement above the base, before interaction ripples |
| 24 | Current compression in red, persistent foam in green and shore wash in blue |
| 25 | Spectrum slot in red, cascade count in green and matched mode in blue |
| 26 | Direct RGB transmission through the sampled water path |

The optional **Water.FoamDrift** experiment applies to matched spectra on High. Set it before creating
the view. It backtraces foam downwind at 3% of dominant phase speed and adds a second R32F history bank
(0.75 MiB on High). Stationary foam is the default. Both modes use a 4.5 s exponential decay time.

## Getting water on screen

1. Install the package. Nothing else is needed for the render pipeline: the engine adds the water passes to every
   pipeline that has a transparent pass.
2. Add a **Water Body** component to an object. Pick the type:
   - **Ocean**: endless, level, at the object's height. No spline.
   - **Lake**: a closed, flat spline on the same object is the shore.
   - **River**: an open spline is the middle of the river, from where it starts to where it ends. Width, depth and
     flow can change along it with **Water Spline Point** components on the spline's points.
3. Give it a **Profile** (below). Without one it uses the defaults.

If water does not show, the log says why once: the view's pipeline has no place for it (the mobile pipeline has no
transparent pass), or injections are off (`Rendering.Pipeline.Injections`).

`Water.Quality` sets how much is spent: 0 Low (analytic waves, no caustics), 1 Balanced, 2 High, 3 Ultra. Probes and
render targets always get Low. On the test machine caustics were three quarters of what High costs over Low; the wave
spectrum was not measurable.

## Profiles: what the settings do to the picture

A profile is the look and the motion of one kind of water. Bodies share profiles.

**Waves**

| Setting | What it does |
| --- | --- |
| Wave Amplitude | Base amplitude in metres. Matched waves keep their full gameplay amplitude at every tier. The FFT receives the remaining variance relative to the legacy sea. A single CPU wave consumes that budget. |
| CPU Wave Count | Number of seeded components used by queries, from 1 to 16. Matched rendering uses the same count. |
| Smallest GPU Wavelength | Matched wind waves stop at this wavelength or four cascade texels, whichever is longer. Empty bands contribute no energy. |
| Base Wavelength | The dominant wave, in metres. Everything scales from it: the spectrum's largest tile is about 25 of these across. |
| Wave Steepness | How far water is pushed towards the crests. Near 0.25 the sea is rounded, near 0.6 crests are sharp and start to break. |
| Spectrum Mode | The shape of the sea: JONSWAP (wind sea with a clear dominant wave), Phillips (broader), Analytic (a plain hump around the base wavelength). |
| GPU Cascade Count | How many scales of waves the spectrum has, 1 to 4. Three is an ocean; a lake needs two and **Enable Lake Spectrum**. Rivers have none. |
| Wind Direction | Where the waves run to. |
| Wind Speed | Phase multiplier for the four legacy swells. Matched waves follow the query clock, gravity and wavelength. The value still affects mouth mixing. |
| Foam Crest Threshold | Foam starts where the surface is squeezed below this (1 is still water). Higher means foam sooner. Foam stays behind the wave that made it and fades over about five seconds. |

**Colour**

There is one model. What you see through the surface is the bed, dimmed by the water above it, plus the water's own
colour for as much of the way as is water.

| Setting | What it does |
| --- | --- |
| Shallow Color | The tint of the water at Refraction Depth: white sand under that much water looks like this colour. Red falls off first in clear water, which is what makes shallows turquoise. |
| Refraction Depth | The depth, in metres, at which Shallow Color is reached. Smaller means murkier. |
| Deep Color | The colour of water with no bed in sight, under white light. |
| Shore Fade Depth | Only softens the last centimetres at the waterline (one twentieth of the value). Shallow water is no longer faded out: it is clear, and it still reflects. |
| Foam Shore Depth | How deep the shore foam reaches. It comes in lines that follow the depth and travel up the beach. |
| Roughness | The surface's own roughness. Waves smaller than a pixel add to it by themselves, so far water is rougher than near water without any setting. |
| Sun Glitter Strength | A dimmer for the sun's reflection. 0.5 and above is the sun as it is. |

Depth is measured straight down, so a shore band keeps its width whatever the camera's pitch. The sun on water, its
glint and the light on foam are shadowed by whatever shades the surface, clouds included.

Alpha of the two colours is not used any more. Absorption and Scattering are what the underwater view uses.

## Joining bodies

Bodies do not blend because they overlap. A **Water Junction** component names two bodies and joins them. Place its
object where they meet.

**River and lake.** The lake's shore keeps the river's two bank points, and the river's mesh ends on exactly the
vertices the lake has between them, at every level of detail. Nothing overlaps. The shore is open across the mouth:
waves are not pinned there. The river's look fades into the lake's on the river's side, and reaches into the lake as
a plume. A lake with three rivers has three plumes.

**River and ocean.** The river's mesh continues as an apron, a fan about two and a half river widths long that carries
the river's look out to sea. Its outer band is pure ocean, so its edge does not show, and rivers always draw after
the ocean, so the mouth looks the same from every side.

A river can have a junction at each end.

| Setting | What it does |
| --- | --- |
| Blend Distance | The mix length in metres: how far the two waters mix across the mouth. The receiving body gets all of it, the river's side 40%. Where a lake drains into a river it is the other way round. With Auto Blend Distance it follows the river's width. |
| Front Breakup | How ragged the front between the two waters is drawn. 0 is a smooth ramp, 1 is torn. |
| Snap Radius | How far the river's end may be from the shore and still join. |
| Elevation Tolerance | How far apart in height the two surfaces may be. A river has to arrive at the lake's level. |

Where a strong current meets waves, the mouth churns: the foam there follows from the river's Flow Speed and the
receiver's waves, not from a setting.

**What is not joined.** Lake to lake and lake to ocean junctions have no mesh yet; gameplay queries blend across
them, the picture does not. Two rivers cannot meet.

**When a junction is left out**, the log says why (the river's end is too far from the shore, not at the lake's
level, wider than the shore, or the end already has a junction), and both bodies are drawn as if it was not there.

## Looking at what the mesh is doing

- `Water.Debug.Stitch`: mouth lines in green where the two meshes share every vertex (with the vertex counts of the
  three levels of detail), red where a junction was left out, and the profile weights on the water itself: a body's
  own water dark blue, and across a mix from magenta (the first profile) to green (the second).
- `Water.Debug.ShowJunctions`, `ShowBodies`, `ShowFlow`, `ShowLod`: anchors, outlines, flow vectors, mesh sizes.
- `Water.Debug.JunctionPatches` 3 and up show one term of the shading instead of the picture. 16 is the sun's shadow
  at the surface, 17 whether the shadow map covers it.

## Gameplay surface hits

`plWaterWorldModule::RaycastSurface` finds the nearest CPU surface crossing along a normalized ray, including
shots from below. Pass the nearest solid physics hit as the distance limit to prevent splashes through walls.
The query clips to each body's bounds, samples at up to 10 cm intervals and refines a crossing to 1 mm at one
simulation tick. Exclusions and junctions participate. Sub-10-cm features and GPU-only ripple/FFT detail are
outside this query's precision contract. Submit a `plWaterInteraction` with the returned body and position to
produce the surface ripple; a game can spawn its own splash particles at the same position.

`plWaterInteractorComponent` on a character provides entry splashes and movement wakes. Swimming remains the
character controller's responsibility; the interactor only reports immersion and emits disturbances.

### Floating on the visible sea

Queries return the swell, which every tier draws, including Low and Android. The wind sea on top is visual: on a rough
sea a boat can sit up to a metre off the surface that High shows. With wind wave queries, water height, normal and
velocity also follow the longer wind waves, and the sideways push of the crests is taken into account:

- For one query, add `plWaterQueryFlags::IncludeWindWaves`.
- For a whole session, call `plWaterWorldModule::SetWindWaveQueries(true)` or start the world with the cvar
  `Water.Query.WindWaves` on. Buoyancy, swimming, ray casts and the camera's underwater test then all follow it.

Turn it on only when every client draws the wind sea, which means Balanced or higher and no Android client, and set the
same value on the server and on all clients. It needs no GPU, so a dedicated server can run it, and the result depends
on the profile and the tick alone. It applies to oceans, and to lakes with Enable Lake Spectrum, whose profile has Match
Gameplay Waves on. It is off by default.

What remains is the shortest waves, which the query leaves out: `GetWindWaveResidual` gives their standard deviation.
Interaction ripples and wakes are never part of a query. Each sea costs about 2 MB and one transform per tick that is asked for.

### Boat wakes

Set a **Water Interactor**'s Interaction Type to **Bow Wake** for a hull. It leaves the V of waves that a boat of that
Radius and speed makes: wider when slow, narrow and long when fast, and it lasts for up to ten seconds. Use the hull's half
width as the radius. Strength scales the height, and so does `Water.Interaction.BowWakeGain` for all of them. Entering
the water still makes a splash ring.

From about 2 m/s the hull also leaves churned water behind it, which reaches full strength at 7 m/s and fades with the
wake. It uses the body's own foam look.

Balanced keeps 128 live wake events, High 256 and Ultra 512. A hull of 1.5 m radius at 8 m/s uses about 60. Near the limit
the oldest parts fade out first. Low and Android draw the simple rings of the Wake type instead. A wake is drawn within 50 m
of the view's focus and fades out before that edge. The other interaction types are unchanged.

## Things that go wrong

- **A river is missing a piece in a tight bend.** It bends more tightly than it is wide. The log names the body and
  counts the triangles left out. Widen the bend or narrow the river there. (Before 2.0 such a river was not drawn at
  all, and nothing said so.)
- **Reflections near the horizon look like bare ground.** A sky-light probe that captures the scene shows the sea bed
  where the sea is, because water is not in it. The surface asks the probe above the horizon to stay clear of it; a
  probe that only captures the sky has no such problem.
- **A floating object sits wrong on a stormy sea.** Compare mode 22 to the gameplay query. The visible mesh
  interpolates between vertices and the FFT adds cosmetic height. Use mode 23 to isolate that difference.
  Wind wave queries (above) close most of it.
  `plWaterSpectrum::GetCosmeticHeightBound` estimates four standard deviations of clearance. It is a statistical estimate.

## Reproducing the gallery

Build WaterTest against the same SDK as the plugin. Run with `-noGui -offscreen 960x540 -renderer Vulkan -filter "^Water Gallery$"`
or select a single shot group such as `-filter "^Open Ocean Breeze$"`. Each ocean checks the GPU swell
against 1,024 world positions over 120 ticks. Keep `-offscreen` for unattended GPU tests so the main view
renders directly to a texture. The `-noGui` option alone hides only the test runner, and `-headless`
disables rendering. Set the following environment variables to 1 as needed.

| Variable | Effect |
| --- | --- |
| PL_WATER_CAPTURE | Write per-sample CPU and GPU height and velocity CSVs, and on/off images in the caustics tests. |
| PL_WATER_LEGACY_WAVES | Compare the original surface and spectrum at the same camera settings. |
| PL_WATER_SHARED_EXTINCTION | Fit the beach profile and enable shared scattering. |
| PL_WATER_MARKER | Place a floating marker at the queried height in the ocean shots. |
| PL_WATER_CLIP | Save 600 frames at a fixed 60 Hz for each ocean's first view and for the Low and Across views of Rolling Storm. |
| PL_WATER_DRIFT | Request the experimental High foam history before the gallery view renders. |
| PL_WATER_LONG_TIMING | Warm up 120 frames and sample 600 per timing row. The CSV reports whole-frame GPU median, P90 and P95 plus wall-clock median. |

Use `-filter "^Rolling Storm$"` to exercise a 5 m amplitude setting and 80 m base wavelength under hazy light.
The low camera faces the approaching swell and the elevated camera looks across it. The level Horizon view
checks that a crest hides sky above the image centre at a fixed time. The standard Open Ocean Storm scene
keeps its original settings. Check the mesh rings for gaps as crests pass.

Use `-filter "^Bay$"` for a small scene with an island, a motor boat that leaves a wake and two rows of buoys. White
buoys follow a query of the swell, orange buoys follow the wind waves as well. It also shows the same moment on every
tier. PL_WATER_CLIP saves 240 frames of its wake and buoy views, and PL_WATER_WAKE_GAIN sets the height of the wake as a
whole number, where 0 turns it off.

On oceans with **Match Gameplay Waves** and a GPU spectrum, compressed peaks carry fresh whitecaps.
Older foam breaks into streaks along the wind. Micro Normal Scale and Strength control additional fine
ripples when a long wavelength leaves the finest simulation grid too coarse. These details are visual only.
Atmospheric fog affects the above-water surface. Water uses private depth attachments for overlapping
waves and volume exits, preserving opaque depth for refraction and later passes.
