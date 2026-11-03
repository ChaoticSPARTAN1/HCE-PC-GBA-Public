# Build 028 performance and content report

November 3, 2026. Build 028 is a functionally qualified test preview. It improves the measured fourteen-vehicle scene but does not meet the port's FPS targets. Physical-device feedback remains required.

## Measurements

Tests use the native game profiler at stock GBA timing, not the emulator window-title FPS. The main case is an open Blood Gulch canyon view with one of all seven vehicle types on each team (14 total), one active bot, and three uninterrupted three-second windows. The initial camera is the same authored NAV 364 point. Fleet and bot states evolve naturally. The new parking layout changes where visible vehicles stand, so its result is not a strict code-only comparison. Wall-facing spawn diagnostics are excluded.

| Stage | Open-view FPS samples | Change |
|---|---|---|
|027 baseline |1.0,1.1,1.1 |Legacy CINEMATIC 108x72, ground and full cosmetic FX |
|028c |1.6,1.6,1.7 |MEDIUM 96x64, source-only vehicle sprites, ground on, near cosmetic FX |
|028g |1.9,2.1,2.2 |Lazy collision preparation and exact memo keys |
|028h |2.2,2.5,2.6 |ARM narrow-phase collision |
|028i |3.1,3.4,3.4 |Exact sphere-row bounds; older 24 px chase fallback still present |
|028k |2.4,2.7,2.7 |Real 96 px elevated vehicle views and lossless storage |
|028m |2.5,2.8,2.8 |Eager exact opacity masks; source weapon colors |
|028n3 |3.3,3.6,3.9 |Full source-envelope spacing, stable support and defensive turret sites |

Latest median 3.6 FPS versus baseline 1.1 FPS is about 3.27x. The total includes the disclosed preset and layout changes. ARM narrow-phase reduced whole-frame cycles about 15-16% versus 028g; sphere-row rejection another 24-28% versus 028h. Detailed 96 px chase views cost time; eager opacity masks recover about 3.4-4.9% versus 028k while preserving pixels. New parking reduces contact work and lets vehicles settle; it also changes visible workload. A private exact floor-query memo was rejected: roughly 1-2% stationary savings produced no driving gain.

The targets remain 20 FPS ordinary, 30 FPS stretch and 15 FPS stress. Median 3.6 FPS is 24% of the stress target, leaving 11.4 FPS to recover. Final 028n3 Ghost driving measured 2.8 FPS with actual 96 px source detail, seven accepted shots and matching source audio; the vehicle drove 13.5 world units without correction. The route uses a new clear authored starting point, so it is not a strict matched-route comparison. The older detailed 028m route measured 1.7 FPS; actual source 96 px Ghost views and source projectile/audio cadence passed. Different route endpoints prevent a strict causal comparison.

A separate source-default MEDIUM case used eight original vehicles and three active bots. Two valid open-view windows measured 1.6 and 1.8 FPS; a bot then killed the stationary player, so the third window and overall survival fixture failed. This is not an emulator crash or a completed three-window performance pass. These partial timings expose a substantial actor-movement/AI bottleneck. The 14-vehicle/one-bot gain does not establish acceptable three-bot performance. MEDIUM is a provisional visual default, not a universal playable-FPS claim.

## Included changes

Six presets plus derived CUSTOM, scrolling and preserved legacy preferences; true SUPER LOW sprites; optional cosmetic FX distance/off settings; source-backed magazine reload poses and timers; exact collision scratch reuse and conservative bounds; projection/decal/opacity caches; lossless player/vehicle storage; detailed source 30/45-degree vehicle captures; source-pink first-person/third-person Needler, projectile and burst fixes; blue/cyan plasma-pistol fixes; clearer vehicle-option labels and effective per-map limits.

CUSTOM parking keeps the first vehicle of every type for both teams on all eight supported outdoor maps. Full original geometry and every rendered mesh tier receive 1.5 world-unit horizontal clearance when their placement floors differ by less than 2 world units. Multi-level parking may overlap in plan view; it must remain physically separate, including roof turrets above ground vehicles. Source collision checks cover all pairs. Stable support, continuous boarding routes and actual runtime barrel-ray checks are required. Extra turret limits vary by map/team. Small indoor maps stay disabled. Original scenario placements remain unchanged. All seven new Blender scenes are packed and versioned separately.

## Verification and limits

Independent linked checks cover all 3515 vehicle cells,4864 player frames,112 reload entries,217 audio bindings,19 map tables and 427 CUSTOM pads. Eight unchanged first-person weapons retain their previous palettes/pixels. The third-person correction changes only 671 source-owned visible Needler pixels; other nine player weapons, seated sprites, alpha, armor and body pixels outside that shader stay exact. The palette-only patch leaves gameplay source and other runtime data unchanged; timings above come from the otherwise equivalent N3 build. The Needler material uses an explicit source-hue proxy rather than full seven-stage shader parity.

Native checks pass real 96 px Ghost driving/fire,180-tick parking with zero drift for all 14 vehicles, actual approach/boarding/fire/exit for both defensive turrets, populated-cache/reload coexistence, three SUPERLOW viewports plus HIGH mixed rendering, source weapon colors and wall visibility/shooting controls, and 300-tick solo/lossy determinism. Fresh third-person color tests verify three visible facings, unchanged needle RGB across real armor-profile changes and hidden/visible wall controls. Current ROM free space 33820 bytes; static IWRAM stack region 3096 bytes; incremental EWRAM free 2068 bytes. A separate maximum-navigation-capacity link passes with 188 bytes EWRAM free. This is not a full cold install.

Physical listening, all-map driving routes and physical cable testing remain open. Full strict fresh installer output is not accepted: reused world packages lack the current canonical palette-basis certificate. Targeted source/linked checks do not imply that result. Source-only publication retains the recorded permission finding and owner acknowledgement; no legal clearance or media-distribution permission is inferred.

The original world/pickup transparent-shader two-sided flag remains a separate facing-fidelity follow-up; existing pickup pink highlights and current visible held-needle colors are verified. No all-context shader parity is claimed.
