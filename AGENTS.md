# III.VC.SA.ModernCarCam

Universal vehicle camera ASI for GTA III, Vice City and San Andreas. The camera
engine is selected by `Profile` in `III.VC.SA.ModernCarCam.ini`; every extra
behaviour is an ini option layered on top of the authentic III / VC / SA camera.

## Build and verify

- Open `ModernCarCam.sln`, build `Release` / `Win32`. Output:
  `ModernCarCam/Release/III.VC.SA.ModernCarCam.asi` (the shipped copy is in
  `Release/` next to `III.VC.SA.ModernCarCam.ini`).
- There is no automated test suite. Verification is in-game on GTA III 1.0,
  Vice City 1.0 and San Andreas 1.0 US (the versions the addresses target), with
  the relevant profile and features enabled.
- The game executables are not in the repository. `gta-sa.exe` at the repo root
  and the old worktrees under `.kilo/worktrees/` are reverse-engineering inputs
  only; IDA working files are ignored by git.
- State exactly which profile, game and ini switches were used for a test. A
  camera change that works on one profile can break another engine.

## Source map

- `ModernCarCam/ModernCarCam.cpp` - `DllMain`, game detection, all hooks, shared
  engine helpers and RW wrappers.
- `ModernCarCam/CamVanilla.cpp` - authentic III/VC "on a string" and behind-boat
  cameras, plus the III/VC native-look hook chain.
- `ModernCarCam/CamSA.cpp` - SA-style follow camera used by SA, LCS, VCS and IV
  profiles (and by Profile = Custom with `CustomEngine = Follow` on III/VC).
- `ModernCarCam/Profiles.cpp` - profile defaults and the camera distance/angle
  tables. `Settings.cpp` - ini parsing, per-car overrides. `Profiles.cpp` values
  are the baseline; `[Features]`/`[Multipliers]` override them.
- `ModernCarCam/ModernCarCam.h` - shared types, settings, collision/water helpers,
  `CameraFreeLookReturn`.

## Constraints and gotchas

- Compatibility matters: Widescreen Fix (this mod takes over its FOV and VCS
  shake), Manual Driveby mods, and fastman92 Limit Adjuster. Do not hard-code
  game array addresses that FLA can relocate (notably
  `CModelInfo::ms_modelInfoPtrs`; FLA's Apply ID Limit patch moves it).
  Read the live pointer from the game code instead.
- Vice City Steam support: `AddressByVersion` translates a VC 1.0 address
  automatically when the VC Steam slot is 0, using `VCSteamAddress` (defined in
  ModernCarCam.cpp). Raw VC addresses use `VCAddress`. Keep the translation
  table updated for any new VC address; 1.0 paths keep their original values.
  VC Steam has no runtime address verifier or log.
- `Profile = Game` on SA uses the SA follow camera; on III/VC it uses the
  authentic vanilla engine. LCS/VCS/IV use `CamSA.cpp` even on III/VC because
  their profiles select the follow engine, independent of `CameraAnchoring`.
- The LCS/VCS camera tables intentionally carry LCS limits. Limits that are
  correct for the follow camera (e.g. the LCS boat max pitch) are not
  automatically the right limits for the mod's free-look; check both paths.
- `MouseFreeLook`, `SmoothSideView`, `DisableSideView`, `CameraCollisionProps`,
  `KeepCameraOverWater`, `ReverseCamera`, `CameraResetOrder`,
  `CameraResetFromStop`, `CameraReset*Time` and `[Custom] CustomEngine` are the
  existing knobs. Document any new knob in both `III.VC.SA.ModernCarCam.ini` and
  `README.md`.
- Do not push, publish, tag or open a pull request. Commit local checkpoints
  only.

## Current focus

Feedback fixes landed in 11/2026 and built successfully; in-game verification is
still pending (no game install is used by the agent):

- model-info array is resolved live (SA signature scan; III/VC read the
  FLA-patched `AddSimpleModel` immediates), with safe fallbacks;
- free look latches its radius instead of snapping to `CA_MAX_DISTANCE`;
- free look holds while stationary; a look taken at a standstill returns at a
  speed-scaled pace when pulling away, while a look taken during driving keeps
  the vanilla trailing hold and the normal return pace (all engines);
- look-behind is allowed on aircraft with CameraAnchoring 0; side look is
  disabled on helicopters and RC Baron (the keys yaw/turn them) but allowed on
  planes, including the Skimmer (VC 190 / SA 460); keyboard Turret/Lean
  Up-Down no longer drives camera vertical on mouse/keyboard controls, planes
  no longer use their flight attitude as terrain slope tilt, and the SA
  near-car pitch-limit block skips planes so aircraft pitch does not clamp/jump;
- the boat free-look orbit keeps a constant radius; CameraAnchoring on
  non-vanilla distance profiles uses the selected distance table;
- LCS/VCS boat free-look uses the SA pitch limit, not the LCS follow limit;
- free-look collision checks buildings and objects (not dummies, matching the
  authentic LOS) with a small-prop filter (III/VC by model name plus size
  fallback, SA by generated name-hash list plus size fallback; vehicles/peds
  excluded and flat slabs kept blocking); on the filtered III/VC path
  `ignoreSomeObjects=true` makes the game skip ordinary objects while
  camera-important ones still block; the own-vehicle push runs unconditionally
  and pushes radially from the box centre under the car so corners do not snap
  between side/rear, with a top face for cars; there is no vertical roof clamp
  (it misinterpreted bridge decks and overhangs); the near-plane sphere includes
  the player's own vehicle (no step toward it on a target-car hit); a final
  AABB-distance near-plane clamp runs after water and shake so a building/ground
  hit cannot mask the car; a line-of-sight hit is pulled slightly back along the
  clear segment (CameraPointClearOfHit) so rotating close to flat walls does not
  clip through them;
- the vanilla follow string no longer collapses toward the car when it moves
  toward the camera (that was the VC-table windscreen approach);
- engine family is fixed by profile (not by CameraAnchoring): Game/III/VC/
  Enhanced use the vanilla string engine on III/VC, SA/LCS/VCS/IV use the SA
  follow engine, and Profile = Custom selects with `[Custom] CustomEngine =
  Auto|Vanilla|Follow` (Auto keeps the vanilla string default; SA always
  Follow). `CameraAnchoring` scales stiffness inside the active engine: directly
  in the vanilla string engine (0 = free float, 1 = rigid), and as
  `1 + anchoring` follow-stiffness scale in the SA engine (0 = normal follow);
  crossing zero no longer swaps engines;
- `PitchTilt = 0` disables the optional cosmetic slope tilt in both directions
  even when `PitchTiltUphill`/`Downhill` are set; the authentic SA max-alpha
  road geometry and a capped downhill road-clearance lift for ordinary
  cars/bikes remain so bridge exits do not keep the camera level and low;
  profile defaults are untouched;
- traffic pass-by wobble is for cars/motorcycles only; `IsBicycleVehicle`
  explicitly excludes the BMX/MTB ids and names even if a mod types one as a
  motorcycle;
- free-look returns use the real behind-the-car/travel rest yaw as Beta's
  destination, so `CameraResetOrder = 0` really returns pitch and yaw together
  whenever CameraAnchoring is 0; the native III/VC look left/right/behind
  release latches the behind restart again so the camera is not left side/back;
- debug profile switching previews the built-in defaults of any profile other
  than the ini-selected one; Custom always reloads the ini layers, and returning
  to the ini-selected profile (including Custom) replays every ini layer
  (features, multipliers, offsets, [Custom], per-car) without overriding the
  selected profile, and re-evaluates the VC native zoom-table patch (restoring
  the game table for Vanilla);
  `KeyboardFreeLook = 0` suppresses the shared keyboard/pad axis when GInput is
  unavailable instead of always leaving keyboard free-look on; the SA prop hash
  list and III/VC name filter include `bustopm` (model id 389, CRC
  0x1F885AFF) so bus stops are treated like other props;
- `CameraResetOrder` remains the only reset-order knob; `CameraResetFromStop`
  tunes only the pull-away rate, while normal driving returns are unaffected.

## Log

Progress and findings: `.agents/progress.md`.
