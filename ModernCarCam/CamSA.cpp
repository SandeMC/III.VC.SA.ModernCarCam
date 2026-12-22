#include "ModernCarCam.h"

// ---------------------------------------------------------------------------
// CamSA.cpp - the San Andreas family vehicle follow camera.
//
// This engine reproduces the SA-style "follow car" camera; the SA, LCS, VCS
// and IV profiles all run through it. Its look and handling are selected by the
// distance/angle/fov table profiles and the feature flags (anchoring,
// stiffness, wobble, slope tilt, dynamic FOV, elastic string, reverse look).
//
// The vanilla III/VC engines are still reachable from here: when anchoring is
// active and the game/profile is vanilla, control is handed to CamVanilla.cpp.
//
// The implementation follows the reversed SA/LCS camera and the re3/reVC
// behaviour for the III/VC fallback (https://github.com/Hezkore/hez-gta-re3;
// see licenses/re3.txt). VCS shake and dynamic FOV are ported from
// ThirteenAG's WidescreenFixesPack (MIT licensed, see
// licenses/WidescreenFixesPack.txt).
// ---------------------------------------------------------------------------

// SA exposes CVehicle::m_bEnableMouseSteering (the inverse of the III/VC
// m_bDisableMouseSteering the shared engine was written against).
inline bool MouseSteeringDisabled() {
	if (isSA())
		return !*(bool*)0xC1CC02; // CVehicle::m_bEnableMouseSteering
	return m_bDisableMouseSteering;
}

// SA's "Fly with mouse" option. When on, the mouse flies the aircraft, so the
// free camera look must not also read it there.
inline bool MouseFlyingEnabled() {
	if (isSA())
		return *(bool*)0xC1CC03; // CVehicle::m_bEnableMouseFlying
	return false;
}

// San Andreas vehicles whose special feature (a moving part) is driven by the
// same right-stick axes the vehicle camera reads. The numpad keys (2/4/6/8,
// Del, End) are bound to VEHICLE_TURRET* and PED_1RST_PERSON_LOOK_*, which map
// onto that stick, so without this the camera pivots while the feature moves.
// The vanilla CCam::Process_FollowCar_SA zeroes the stick look for exactly
// these model ids; the mod reads the stick directly, so it has to do the same.
static bool IsSpecialFeatureVehicle(int modelIndex) {
	switch (modelIndex) {
	case 406: // Dumper
	case 443: // Packer
	case 486: // Dozer
	case 520: // Hydra
	case 524: // Cement
	case 525: // Towtruck
	case 530: // Forklift
	case 531: // Tractor
	case 564: // RC Tiger
	case 592: // Andromada
		return true;
	default:
		return false;
	}
}

// Runs the authentic III/VC anchoring engine. Specialised to a no-op for SA:
// San Andreas has no "camera on a string" vehicle mode, so anchoring is
// ignored there (the SA follow camera always runs). The generic definition is
// only instantiated for III/VC, whose engines CamVanilla.cpp provides.
template<class CamClass, class CameraClass, class VehicleClass, class WorldClass, class ColModelClass>
void
RunVanillaAnchor(CameraClass* TheCamera, CamClass* cam, VehicleClass* car, const CVector& CameraTarget, float TargetOrientation)
{
	if (cam->Mode == MODE_BEHINDBOAT) {
		if (isVC())
			Process_BehindBoat_VC<CamClass, CameraClass, VehicleClass, WorldClass, ColModelClass>(TheCamera, cam, car, CameraTarget, TargetOrientation);
		else
			Process_BehindBoat_Vanilla<CamClass, CameraClass, VehicleClass, WorldClass>(TheCamera, cam, car, CameraTarget, TargetOrientation);
	} else {
		Process_Cam_On_A_String_Vanilla<CamClass, CameraClass, VehicleClass, WorldClass, ColModelClass>(TheCamera, cam, car, CameraTarget, TargetOrientation);
	}
}

template<>
void
RunVanillaAnchor<CCamSA, CCameraSA, CVehicleSA, CWorldSA, CColModelSA>(CCameraSA*, CCamSA*, CVehicleSA*, const CVector&, float)
{
}

// Applies a per-car [Car<model id>] camera override for the duration of the
// camera call, then restores the global settings. The camera tables are rebuilt
// on both apply and restore, so the change reaches the engine and leaves no
// trace once the frame is done.
namespace {
class CarCameraScope {
public:
	explicit CarCameraScope(int modelIndex) : active(false) {
		if (const CarCamSettings* override = FindCarCameraOverride(modelIndex)) {
			CaptureCarCamSettings(saved);
			ApplyCarCamSettings(*override);
			active = true;
		}
	}
	~CarCameraScope() {
		if (active)
			ApplyCarCamSettings(saved);
	}
private:
	bool active;
	CarCamSettings saved;
};
}

template<class CamClass, class CameraClass, class VehicleClass, class WorldClass, class ColModelClass>
void
Process_FollowCar_SA(CameraClass* TheCamera, CamClass* cam, VehicleClass* car, const CVector& CameraTarget, float TargetOrientation)
{
	// Detect a first-person camera mod once, on the first frame (ASIs may load
	// after us), and back off the parts that fight it while it is in first person.
	if (isSA())
		CheckFirstPersonModCompat();
	const bool fpActive = isSA() && firstPersonModCompat &&
		pUltFP_IsFirstPerson != nullptr && pUltFP_IsFirstPerson();

	// If this engine bails out before it republishes the drive-by look flags
	// (e.g. the camera target is no longer a vehicle), clear them first: with the
	// game's own clear NOPed at 0x527DC9, a stale flag would lock the view.
	if (cam) {
		cam->LookingBehind = false;
		cam->LookingLeft = false;
		cam->LookingRight = false;
	}

	// Persistent camera state the vanilla CCam keeps as members; the mod engine
	// has to hold it in static locals instead.
	static CVector m_aTargetHistoryPosOne;
	static CVector m_aTargetHistoryPosTwo;
	static float lastBeta = -9999.0f;
	static float lastAlpha = -9999.0f;
	static float stepsLeftToChangeBetaByMouse;
	static float flt_9BF250;
	static bool alphaCorrected;
	static float heightIncreaseMult;
	static float camPitchTilt = 0.0f;
	static float camPitchTiltSpeed = 0.0f;
	static float slopeAirborneTime = 0.0f;   // seconds spent off the ground (slope tilt continuity)
	static float slopeLastGroundTilt = 0.0f;  // last ground tilt, held through short hops
	// Free-look return state: both axes share one smoothstep over CameraReturnTime.
	static CameraFreeLookReturn freeLookReturn;
	// True after the mouse look ends while the car is stationary. It holds the
	// looked angles (and suppresses the normal follow) until the car moves.
	static bool freeLookHold = false;
	// True when the look that is being returned started while stationary. Only
	// that "pulling away" return is speed-scaled; a look taken while already
	// driving keeps the normal return pace.
	static bool freeLookFromStandstill = false;
	static bool freeLookSpeedScaled = false;

	if (!cam->CamTargetEntity->IsVehicle())
		return;

	// Swap in this car's [Car<model id>] camera override (if any) for the whole
	// camera call; the scope restores the globals on every exit path.
	CarCameraScope carCameraScope(car->m_modelIndex);

	if (!ginputLoaded) {
		if (GInput_Load(&ginputPad)) {
			OnGInputSettingsReload();
			ginputPad->SendEvent(GINPUT_EVENT_REGISTER_SETTINGS_RELOAD_CALLBACK, OnGInputSettingsReload);
			ginputLoaded = 2;
		} else
			ginputLoaded = 1;
	}

	// GTA IV (and other driver-centred cameras): shift the orbit target to the
	// driver's seat instead of the car centre. The offset is rotated by the car's
	// heading only (yaw), not its full matrix: body roll and road pitch were
	// rotating the "up"/"side" parts of the seat into the forward direction, so
	// the target wandered and the camera settled back onto the car centre after
	// a few turns. Yaw-only keeps the seat fixed relative to the car's heading.
	CVector adjustedTarget = CameraTarget;
	if (cameraDriverOffset.x != 0.0f || cameraDriverOffset.y != 0.0f || cameraDriverOffset.z != 0.0f) {
		const float h = car->GetForward().Heading();
		const CVector flatForward(-sinf(h), cosf(h), 0.0f);
		const CVector flatRight(cosf(h), sinf(h), 0.0f);
		adjustedTarget += flatRight * cameraDriverOffset.x
			+ flatForward * cameraDriverOffset.y
			+ CVector(0.0f, 0.0f, cameraDriverOffset.z);
	}

	// San Andreas has no "on a string" vehicle mode, so the engine is always the
	// SA follow camera there. On III/VC the profile family (or the Custom
	// profile's CustomEngine choice) selects the engine; CameraAnchoring only
	// scales stiffness inside that engine. Crossing zero must not swap engines.
	bool useAnchoring = UseVanillaCameraEngine(isSA(), masterProfile, cameraProfile, customCameraEngine);
	if (useAnchoring) {
		RunVanillaAnchor<CamClass, CameraClass, VehicleClass, WorldClass, ColModelClass>(
			TheCamera, cam, car, adjustedTarget, TargetOrientation);
		return;
	}

	CVector TargetCoors = adjustedTarget;
	TargetCoors.z += cameraHeightOffset;

	uint8 camSetArrPos = 0;

	// Vehicle classification differs per game, so it is delegated to the
	// per-game wrapper (handling flags on III/VC, eVehicleType on SA).
	bool isPlane = car->IsPlaneType();
	bool isHeli = car->IsHeliType();
	bool isBike = car->IsBikeType();
	bool isCar = car->IsCar() && !isPlane && !isHeli && !isBike;

	CPad* pad = &pad0;

	// Pad look inputs, read once per frame (also consumed by nextDirectionIsForward).
	// Look behind is the vehicle look-behind only; the on-foot look-behind
	// (GetLookBehindForPed) shares the pad's right-stick click with the
	// sub-mission / hide-landing-gear key, so it must never drive the car camera.
	// While a first-person mod owns the look, read no look input: its own head
	// look drives the view, and the mod's side view / drive-by would fight it.
	// Helicopters, planes and the RC Baron yaw/rudder with these keys too, so the
	// mod reads no look input (side view, free-look or look-behind) on them at all.
	const bool disableSideLook = DisableVehicleSideLook(car->m_modelIndex, isHeli, isPlane);
	// Vehicles whose moving part shares the right-stick axes with the camera.
	const bool specialFeatureVehicle = isSA() && IsSpecialFeatureVehicle(car->m_modelIndex);
	// Lowriders and any other car with hydraulics installed use the same axes
	// for the suspension, so they are treated as a special-feature vehicle too.
	const bool hydraulicsVehicle = VehicleHasHydraulics(car);

	// The special-feature aircraft (Hydra, Andromada) are the cases where vanilla
	// SA's own look handling is still useful: the right stick drives the moving
	// part, so the mod zeroes its free look, but CCam::Process::LookLeft/Right is
	// what produced the vanilla horizontal turret/camera rotation. Let that path
	// run for them (and only them) without re-enabling the mod's side view or the
	// mouse free look used by mouse plane controls.
	const bool specialFeaturePlane = specialFeatureVehicle &&
		(car->m_modelIndex == MI_SA_HYDRA || car->m_modelIndex == MI_SA_ANDROMADA);
	const bool nativeLookAllowed = !GetDisablePlayerControls(pad);
	const bool nativeLookBehind = specialFeaturePlane && nativeLookAllowed &&
		pad->GetLookBehindForCar();
	const bool nativeLookSide = specialFeaturePlane && nativeLookAllowed &&
		(pad->GetLookLeft() || pad->GetLookRight());
	const bool nativeLookActive = nativeLookBehind || nativeLookSide;
	// DisableSideView removes the side view entirely (all games). Aircraft yaw
	// with the look-left/right keys, so those two keys stay disabled there; look
	// behind is a separate key and is still allowed on aircraft.
	const bool lookCamInput = !fpActive && !disableSideView;
	const bool lookBehindCar = lookCamInput && pad->GetLookBehindForCar();
	const bool lookLeftKey = lookCamInput && !disableSideLook && pad->GetLookLeft();
	const bool lookRightKey = lookCamInput && !disableSideLook && pad->GetLookRight();
	const bool anyLookInput = lookBehindCar || lookLeftKey || lookRightKey;

	// True while the follow camera is in control: no look input is held and it
	// was already looking forward.
	uint8 nextDirectionIsForward = !fpActive && !anyLookInput && !nativeLookActive &&
		cam->DirectionWasLooking == LOOKING_FORWARD;

	if (distanceProfile == PROFILE_LCS && car->m_modelIndex == FireTruk) {
		camSetArrPos = 7;
	}
	else if (car->m_modelIndex == RcBandit || (isVC() && !isReLCS && car->m_modelIndex == MI_VC_RCBARON)) {
		camSetArrPos = 5;
	}
	else if (isVC() && (car->m_modelIndex == RcRaider || car->m_modelIndex == RcGoblin)) {
		camSetArrPos = 6;
	}
	else if (car->IsBoat()) {
		camSetArrPos = 4;
	}
	else if (isBike) {
		camSetArrPos = 1;
	}
	else if (isPlane) {
		camSetArrPos = 3;
	}
	else if (isHeli) {
		camSetArrPos = 2;
	}

	const float (*CARCAM_SET)[15] = (distanceProfile == PROFILE_CUSTOM) ? CARCAM_SET_CUSTOM :
		((distanceProfile == PROFILE_VANILLA) ? CARCAM_SET_VANILLA :
		((distanceProfile == PROFILE_LCS) ? CARCAM_SET_LCS : CARCAM_SET_SA));

	const float *CarZoomModes = (distanceProfile == PROFILE_CUSTOM) ? CarZoomModesCustom :
		((distanceProfile == PROFILE_VANILLA) ? ((isVC() || vehicleSpecificZoom > 0.0f) ? CarZoomModesVC : CarZoomModesIII) :
		((distanceProfile == PROFILE_LCS) ? CarZoomModesLCS : CarZoomModesSA));

	const float (*ANGLES_CARCAM_SET)[15] = (anglesProfile == PROFILE_CUSTOM) ? CARCAM_SET_CUSTOM :
		((anglesProfile == PROFILE_VANILLA) ? CARCAM_SET_VANILLA :
		((anglesProfile == PROFILE_LCS) ? CARCAM_SET_LCS : CARCAM_SET_SA));

	// RC helicopters and planes reuse the heli/plane alpha rows; everything else
	// past the boat row falls back to the car row.
	uint8 alphaArrPos = (camSetArrPos > 4 ? (isPlane ? 3 : (isHeli ? 2 : 0)) : camSetArrPos);
	float zoomModeAlphaOffset = 0.0f;

	if (isHeli && car->GetStatus() == STATUS_PLAYER_REMOTE) {
		if (anglesProfile == PROFILE_CUSTOM)
			zoomModeAlphaOffset = ZmTwoAlphaOffsetCustom[alphaArrPos];
		else if (anglesProfile == PROFILE_VANILLA)
			zoomModeAlphaOffset = isVC() ? ZmTwoAlphaOffsetVC[alphaArrPos] : ZmTwoAlphaOffsetIII[alphaArrPos];
		else if (anglesProfile == PROFILE_LCS)
			zoomModeAlphaOffset = ZmTwoAlphaOffsetLCS[alphaArrPos];
		else
			zoomModeAlphaOffset = ZmTwoAlphaOffset[alphaArrPos];
	}
	else {
		switch ((int)TheCamera->CarZoomIndicator) {
			// near
			case 1:
				if (anglesProfile == PROFILE_CUSTOM)
					zoomModeAlphaOffset = ZmOneAlphaOffsetCustom[alphaArrPos];
				else if (anglesProfile == PROFILE_VANILLA)
					zoomModeAlphaOffset = isVC() ? ZmOneAlphaOffsetVC[alphaArrPos] : ZmOneAlphaOffsetIII[alphaArrPos];
				else if (anglesProfile == PROFILE_LCS)
					zoomModeAlphaOffset = ZmOneAlphaOffsetLCS[alphaArrPos];
				else
					zoomModeAlphaOffset = ZmOneAlphaOffset[alphaArrPos];
				break;
			// mid
			case 2:
				if (anglesProfile == PROFILE_CUSTOM)
					zoomModeAlphaOffset = ZmTwoAlphaOffsetCustom[alphaArrPos];
				else if (anglesProfile == PROFILE_VANILLA)
					zoomModeAlphaOffset = isVC() ? ZmTwoAlphaOffsetVC[alphaArrPos] : ZmTwoAlphaOffsetIII[alphaArrPos];
				else if (anglesProfile == PROFILE_LCS)
					zoomModeAlphaOffset = ZmTwoAlphaOffsetLCS[alphaArrPos];
				else
					zoomModeAlphaOffset = ZmTwoAlphaOffset[alphaArrPos];
				break;
			// far
			case 3:
				if (anglesProfile == PROFILE_CUSTOM)
					zoomModeAlphaOffset = ZmThreeAlphaOffsetCustom[alphaArrPos];
				else if (anglesProfile == PROFILE_VANILLA)
					zoomModeAlphaOffset = isVC() ? ZmThreeAlphaOffsetVC[alphaArrPos] : ZmThreeAlphaOffsetIII[alphaArrPos];
				else if (anglesProfile == PROFILE_LCS)
					zoomModeAlphaOffset = ZmThreeAlphaOffsetLCS[alphaArrPos];
				else
					zoomModeAlphaOffset = ZmThreeAlphaOffset[alphaArrPos];
				break;
			default:
				break;
		}
	}

	ColModelClass* carCol = (ColModelClass*)car->GetColModel();
	if (!carCol)
		return; // collision model not loaded yet (e.g. a vehicle added at an unused ID)
	float colMaxZ = carCol->boundingBox.max.z;  // As opposed to LCS and SA, VC does this: carCol->boundingBox.max.z - carCol->boundingBox.min.z;
	float approxCarLength = 2.0f * fabsf(carCol->boundingBox.min.y); // SA taxi min.y = -2.95, max.z = 0.883502f

	// Turned off by default on LCS_CAM
	if(heightIncreaseOnBike) {
		if (!isBike) {
			heightIncreaseMult = 0.0f;
		} else {
			// Increase colMaxZ slowly when there is a passenger on bike
			if (car->pPassengers[0])
			{
				if (heightIncreaseMult < 1.0f) {
					heightIncreaseMult = min(1.0f, ms_fTimeStep * 0.02f + heightIncreaseMult);
				}
			}
			else
			{
				if (heightIncreaseMult > 0.0f) {
					heightIncreaseMult = max(0.0f, heightIncreaseMult - ms_fTimeStep * 0.02f);
				}
			}
			colMaxZ += 0.4f * heightIncreaseMult;
		}
	}

	float hackedZoomValue = TheCamera->CarZoomValueSmooth;

	// GTA III has no per-vehicle zoom table, so emulate its per-vehicle zoom
	// from the CarZoomModes rows. The camera only transitions far-to-near, and
	// vehicleSpecificZoom blends the per-vehicle row with the generic car row
	// (index 0): 1 = full per-vehicle, 0 = generic.
	if (vehicleSpecificZoom > 0.0f && isIII()) {
		auto zoomVal = [&](int row) {
			return CarZoomModes[0 + row * 5] +
				(CarZoomModes[alphaArrPos + row * 5] - CarZoomModes[0 + row * 5]) * vehicleSpecificZoom;
		};
		if ((int)TheCamera->CarZoomIndicator == 3)
			hackedZoomValue = zoomVal(2);
		else if ((int)TheCamera->CarZoomIndicator == 2) {
			hackedZoomValue = zoomVal(1) +
							  (hackedZoomValue - 1.9f) * (zoomVal(2) - zoomVal(1)) / (3.9f - 1.9f);
		} else if ((int)TheCamera->CarZoomIndicator == 1) {
			hackedZoomValue = zoomVal(0) +
				(hackedZoomValue - 0.05f) * (zoomVal(1) - zoomVal(0)) / (1.9f - 0.05f);
		}

		// Keep the zoom from creeping closer in tunnels and other cramped spots.
		if (hackedZoomValue < zoomVal(0))
			hackedZoomValue = zoomVal(0);
	}

	// San Andreas already has a per-vehicle zoom table, so CarZoomValueSmooth is
	// the game's own distance and is used as-is for the SA profile. When the
	// selected distance table is not SA's (the Custom profile, or LCS/VCS forced
	// on SA) that table has to become the distance instead: map the game's SA
	// zoom through it, exactly as the III/VC engines do (see CamVanilla). Without
	// this the [Custom] distances have no effect on SA.
	if (isSA() && (distanceProfile == PROFILE_CUSTOM || distanceProfile == PROFILE_LCS)) {
		auto srcVal = [&](int row) { return CarZoomModesSA[alphaArrPos + row * 5]; };
		auto dstVal = [&](int row) { return CarZoomModes[alphaArrPos + row * 5]; };
		int ind = (int)TheCamera->CarZoomIndicator;
		if (ind == 3)
			hackedZoomValue = dstVal(2);
		else if (ind == 2 && srcVal(2) != srcVal(1))
			hackedZoomValue = dstVal(1) +
				(hackedZoomValue - srcVal(1)) * (dstVal(2) - dstVal(1)) / (srcVal(2) - srcVal(1));
		else if (ind == 1 && srcVal(1) != srcVal(0))
			hackedZoomValue = dstVal(0) +
				(hackedZoomValue - srcVal(0)) * (dstVal(1) - dstVal(0)) / (srcVal(1) - srcVal(0));

		// Keep the zoom from creeping closer in tunnels and other cramped spots.
		if (hackedZoomValue < dstVal(0))
			hackedZoomValue = dstVal(0);
	}

	float newDistance;
	if (distanceProfile == PROFILE_VANILLA) {
		CVector dimensions = carCol->boundingBox.max - carCol->boundingBox.min;
		float baseDist = dimensions.Magnitude();
		if (isBike)
			baseDist *= 1.45f;
		newDistance = baseDist + 0.1f + hackedZoomValue;
		if (isVC()) {
			if (car->m_modelIndex == RcRaider || car->m_modelIndex == RcGoblin)
				newDistance += 6.0f;
			else if (!isReLCS && car->m_modelIndex == MI_VC_RCBARON)
				newDistance += 9.5f;
		}
	} else {
		float perVehOffset = CARCAM_SET[camSetArrPos][1];
		float genericOffset = CARCAM_SET[0][1];
		float zoomDistOffset = genericOffset + (perVehOffset - genericOffset) * max(0.0f, vehicleSpecificZoom);
		newDistance = hackedZoomValue + zoomDistOffset + approxCarLength;
		if (isVC()) {
			if (car->m_modelIndex != RcRaider && car->m_modelIndex != RcGoblin) {
				if (!isReLCS && car->m_modelIndex == MI_VC_RCBARON)
					newDistance += 9.5f;
			} else
				newDistance += 6.0f;
		}
	}

	if (elasticStringPhysics > 0.0f && (isCar || isBike || car->IsBoat())) {
		float forwardSpeed = DotProduct(car->m_vecMoveSpeed, car->GetForward()) * SpeedKphFactor;
		newDistance += clamp(forwardSpeed * (2.0f / MaxForwardSpeed), -1.0f, 2.0f) * elasticStringPhysics;
	}

	newDistance += CameraDistanceOffsetForZoom((int)TheCamera->CarZoomIndicator);
	newDistance *= cameraDistanceScale;

	if (distanceProfile == PROFILE_VANILLA || anglesProfile == PROFILE_VANILLA || distanceProfile == PROFILE_CUSTOM || anglesProfile == PROFILE_CUSTOM) {
		float vehHeight = carCol->boundingBox.max.z - carCol->boundingBox.min.z;
		if (isBike) {
			TargetCoors += 0.6f * vehHeight * car->GetUp();
		}
		else if (isHeli && car->GetStatus() != STATUS_PLAYER_REMOTE) {
			TargetCoors.x += 0.6f * car->GetUp().x * colMaxZ;
			TargetCoors.y += 0.6f * car->GetUp().y * colMaxZ;
			TargetCoors.z += 0.6f * car->GetUp().z * colMaxZ;
		}
		else {
			TargetCoors.z += (isVC() ? 0.8f * vehHeight : (vehHeight - 0.1f));
		}
	}
	else {
		if (!isHeli || car->GetStatus() == STATUS_PLAYER_REMOTE) {
			float radiusToStayOutside = colMaxZ * CARCAM_SET[camSetArrPos][0] - CARCAM_SET[camSetArrPos][2];
			if (radiusToStayOutside > 0.0f) {
				TargetCoors.z += radiusToStayOutside;
				newDistance += radiusToStayOutside;
				zoomModeAlphaOffset += 0.3f / newDistance * radiusToStayOutside;
			}
		}
		else {
			// The 0.6 factor matches the game's fTestShiftHeliCamTarget offset.
			TargetCoors.x += 0.6f * car->GetUp().x * colMaxZ;
			TargetCoors.y += 0.6f * car->GetUp().y * colMaxZ;
			TargetCoors.z += 0.6f * car->GetUp().z * colMaxZ;
		}
	}

	// Slope tilt. pitchTilt is the master strength; the uphill/downhill keys
	// override it per direction (<0 = use the master value). The tilt follows
	// the ground while the wheels are down; in the air it holds the last ground
	// value briefly (so small bumps and hops do not reset it), then eases to the
	// vehicle's nose so the camera lines up with the car while jumping.
	float uphillStrength = (pitchTiltUphill >= 0.0f) ? pitchTiltUphill : pitchTilt;
	float downhillStrength = (pitchTiltDownhill >= 0.0f) ? pitchTiltDownhill : pitchTilt;
	// The master switch is authoritative: PitchTilt = 0 disables both
	// directions even if the per-direction multipliers are still set.
	if (pitchTilt <= 0.0f) {
		uphillStrength = 0.0f;
		downhillStrength = 0.0f;
	}
	bool tiltEnabled = uphillStrength > 0.0f || downhillStrength > 0.0f;

	float targetSlopeTilt = 0.0f;

	if (tiltEnabled && (isCar || isBike)) {
		// The car's nose slope (positive = pointing up), scaled into the tilt
		// angle for the current camera position (carAlpha > 0 is downhill).
		const float rawForwardSlope = atan2f(car->GetForward().z, car->GetForward().Magnitude2D());
		auto slopeTiltFor = [&](float forwardSlope) {
			float carAlpha = -forwardSlope * cosf(cam->Beta - (car->GetForward().Heading() - HALFPI));
			return (carAlpha > 0.0f)
				? clamp(carAlpha, 0.0f, 0.35f) * downhillStrength
				: clamp(carAlpha, -0.35f, 0.0f) * uphillStrength;
		};

		bool wheelsOnGround = isBike ? (GetMysteriousWheelRelatedThingBike(car) > 0) : (GetWheelsOnGround(car) > 0);
		if (wheelsOnGround) {
			slopeAirborneTime = 0.0f;

			// Dead-zone: ignore shallow slopes so flat roads cannot jitter the
			// camera. The threshold is subtracted, so the tilt grows smoothly
			// from zero as the slope passes it instead of stepping on.
			float forwardSlope = rawForwardSlope;
			if (fabsf(forwardSlope) <= pitchTiltMinAngle)
				forwardSlope = 0.0f;
			else
				forwardSlope -= (forwardSlope > 0.0f ? pitchTiltMinAngle : -pitchTiltMinAngle);

			slopeLastGroundTilt = slopeTiltFor(forwardSlope);
			targetSlopeTilt = slopeLastGroundTilt;
		} else {
			slopeAirborneTime += ms_fTimeStep * TimeStepToSeconds;
			if (slopeAirborneTime <= pitchTiltAirHoldTime) {
				// Continuity: keep the last ground tilt through short hops.
				targetSlopeTilt = slopeLastGroundTilt;
			} else {
				// Ease toward the nose over the blend time, so the camera settles
				// onto the vehicle while flying instead of snapping to default.
				const float noseTilt = slopeTiltFor(rawForwardSlope);
				const float blend = clamp(
					(slopeAirborneTime - pitchTiltAirHoldTime) / max(0.01f, pitchTiltAirBlendTime),
					0.0f, 1.0f);
				targetSlopeTilt = slopeLastGroundTilt + (noseTilt - slopeLastGroundTilt) * blend;
			}
		}
	} else {
		slopeAirborneTime = 0.0f;
	}

	if (tiltEnabled) {
		float bufferTopSpeed = isBike ? 0.09f : 0.15f;
		float bufferStep = isBike ? 0.04f : 0.07f;
		WellBufferMe(targetSlopeTilt, &camPitchTilt, &camPitchTiltSpeed, bufferTopSpeed, bufferStep, true);
	}
	else {
		camPitchTilt = 0.0f;
		camPitchTiltSpeed = 0.0f;
	}

	if (isVC()) {
		((CCamVC*)cam)->m_fTilt = camPitchTilt;
		((CCamVC*)cam)->m_fTiltSpeed = camPitchTiltSpeed;
	}

	// Vice City nudges the RC Goblin camera up by the amount SA bakes into its
	// tweak angle for that model.
	if (isVC() && car->m_modelIndex == RcGoblin)
		zoomModeAlphaOffset += 0.178997f;

	float minDistForVehType = CARCAM_SET[camSetArrPos][4];
	if (cameraMinDistance >= 0.0f)
		minDistForVehType = cameraMinDistance;
	if ((int)TheCamera->CarZoomIndicator == 1 && (camSetArrPos < 2 || (distanceProfile == PROFILE_LCS && camSetArrPos == 7))) {
		minDistForVehType = minDistForVehType * 0.65f;
	}

	float nextDistance = max(newDistance, minDistForVehType);

	cam->CA_MAX_DISTANCE = newDistance;
	cam->CA_MIN_DISTANCE = 3.5f;

	float currentBaseFOV = (fovProfile == PROFILE_CUSTOM) ? customBaseFOV : DefaultFOV;
	float maxFOVAdd = 30.0f;
	float fovStartSpeed = 0.4f;
	if (dynamicSpeedFOVMaxFOV >= 0.0f)
		maxFOVAdd = dynamicSpeedFOVMaxFOV;
	if (dynamicSpeedFOVStartSpeed >= 0.0f)
		fovStartSpeed = dynamicSpeedFOVStartSpeed;

	if (cam->ResetStatics) {
		cam->FOV = currentBaseFOV;

		if (isIII()) {
			// GTA III tracks the idle-camera entry time in its vehicle camera.
			if (TheCamera->m_bIdleOn)
				TheCamera->m_uiTimeWeEnteredIdle = m_snTimeInMilliseconds;
		}
	}
	else {
		if (dynamicSpeedFOV > 0.0f && (isCar || isBike)) {
			float forwardSpeed = DotProduct(car->GetForward(), car->m_vecMoveSpeed);
			if (forwardSpeed > fovStartSpeed)
				cam->FOV += (forwardSpeed - fovStartSpeed) * ms_fTimeStep * dynamicSpeedFOV;
		}

		if (cam->FOV > currentBaseFOV) {
			// 0.98 is the game's CAR_FOV_FADE_MULT decay per step; IV and any
			// ini override can wind the FOV down faster.
			float fovDecay = (dynamicSpeedFOVDecay > 0.0f && dynamicSpeedFOVDecay < 1.0f) ? dynamicSpeedFOVDecay : 0.98f;
			cam->FOV = pow(fovDecay, ms_fTimeStep) * (cam->FOV - currentBaseFOV) + currentBaseFOV;
		}

		// DynamicSpeedFOV is the accumulation rate; DynamicSpeedFOVMaxFOV is
		// the absolute number of degrees added at full speed.
		float fovCap = currentBaseFOV + maxFOVAdd;
		if (cam->FOV <= fovCap)
		{
			if (cam->FOV < currentBaseFOV)
				cam->FOV = currentBaseFOV;
		} else
			cam->FOV = fovCap;

		if (!(dynamicSpeedFOV > 0.0f)) {
			cam->FOV = currentBaseFOV;
		}
	}

	// The mod owns look here (Beta) because SA's own look derives its distance
	// from cam+0xD0, which does not match the mod camera, and the mod look path
	// also skips the follow collision while looking. Smooth side view off moves
	// to the angle immediately; on buffers it. State: 0 idle | 1 behind | 2 left
	// | 3 right | 4 behind returning | 5 side returning. lookReturnFrames forces
	// the return to finish (and hands Beta back to the follow) even while the car
	// is turning.
	static int lookState = 0;
	static float lookBetaSpeed = 0.0f;
	static int lookReturnFrames = 0;

	// Reverse look-behind state (driven further below); reset on (re)entry.
	static float reverseTime = 0.0f;
	static int reverseState = 0;
	static float reverseBetaSpeed = 0.0f;
	// Latched when the player takes the mouse during a reverse: it blocks the
	// swing from re-arming so the mouse keeps Beta until the reverse ends.
	static bool reversePlayerOverride = false;

	// Runs once when the player just entered the car.
	if (cam->ResetStatics) {
		cam->ResetStatics = false;
		cam->Rotating = false;
		cam->m_bCollisionChecksOn = true;
		cam->f_Roll = 0.0f;
		cam->f_rollSpeed = 0.0f;

		// GTA III's garage-exit camera does not settle correctly, so the mod
		// re-seeds the angle there; elsewhere it skips while that camera is active.
		if (isIII() || !TheCamera->m_bJustCameOutOfGarage)
		{
			cam->Alpha = 0.0f;
			cam->Beta = car->GetForward().Heading() - HALFPI;
			if (TheCamera->m_bCamDirectlyInFront) {
				cam->Beta += PI;
			}
		}

		cam->BetaSpeed = 0.0;
		cam->AlphaSpeed = 0.0;
		cam->Distance = newDistance;
		cam->DistanceSpeed = 0.0;
		reverseTime = 0.0f;
		reverseState = 0;
		reverseBetaSpeed = 0.0f;
		reversePlayerOverride = false;
		lookState = 0;
		lookBetaSpeed = 0.0f;
		lookReturnFrames = 0;
		freeLookReturn.Reset();
		freeLookHold = false;
		freeLookFromStandstill = false;
		freeLookSpeedScaled = false;
		// Do not jump camPitchTilt to the raw slope target here: this branch also
		// runs when returning from look left/right/behind, and the instant change
		// read as the camera slamming to the top. The buffer above tracks the
		// slope smoothly instead.
		camPitchTiltSpeed = 0.0f;
		slopeAirborneTime = 0.0f;
		slopeLastGroundTilt = 0.0f;

		cam->Front.x = -(cos(cam->Beta) * cos(cam->Alpha));
		cam->Front.y = -(sin(cam->Beta) * cos(cam->Alpha));
		cam->Front.z = sin(cam->Alpha);

		m_aTargetHistoryPosOne = TargetCoors - nextDistance * cam->Front;

		m_aTargetHistoryPosTwo = TargetCoors - newDistance * cam->Front;

		if (isIII() || !TheCamera->m_bJustCameOutOfGarage)
			cam->Alpha = -zoomModeAlphaOffset - camPitchTilt;
	}

	// ---- Reverse look-behind state (drives Beta below) ----
	// This owns cam->Beta while active so the normal follow logic does not also
	// integrate Beta every frame; that double update was the wobble that stopped
	// the camera from settling behind the car. Declared above, reset on (re)entry.
	const float reverseSpeed = DotProduct(car->GetForward(), car->m_vecMoveSpeed);
	// reverseTime is in seconds, so ReverseCameraDelay reads naturally.
	if (reverseSpeed < -0.05f)
		reverseTime += ms_fTimeStep * TimeStepToSeconds;
	else
		reverseTime = 0.0f;

	if (!nextDirectionIsForward) {
		// Player took over (look left/right/behind): abort the auto swing.
		reverseTime = 0.0f;
		reverseState = 0;
		reverseBetaSpeed = 0.0f;
	}

	// Once the reverse ends, a later reverse may arm the swing again.
	if (reverseTime == 0.0f)
		reversePlayerOverride = false;

	// The player-mouse override blocks re-arming, so the swing cannot re-grab
	// Beta after the mouse has taken it (see the free-look cancel below).
	if (reverseState != 0 && !reverseCam)
		reverseState = 0;
	else if (reverseCam && reverseTime > reverseCamDelay && !reversePlayerOverride)
		reverseState = 1;
	else if (reverseState == 1 && reverseSpeed > 0.05f)
		reverseState = 2;

	if (reverseState == 0)
		reverseBetaSpeed = 0.0f;

	// Look state: holding an input selects it, releasing swings back. The same
	// state drives both modes; smooth side view only changes how the angle is
	// applied.
	const int lookNow = lookBehindCar ? 1 : (lookLeftKey ? 2 : (lookRightKey ? 3 : 0));
	if (lookNow != 0) {
		lookState = lookNow;
		lookReturnFrames = 0;
	} else if (lookState == 1) {
		lookState = 4;
		lookReturnFrames = 0;
	} else if (lookState == 2 || lookState == 3) {
		lookState = 5;
		lookReturnFrames = 0;
	}

	cam->Front = TargetCoors - m_aTargetHistoryPosOne;
	cam->Front.Normalise();

	// Rotate the camera around the car towards its direction of travel.
	float camRightHeading = cam->Front.Heading() - HALFPI;
	if (camRightHeading < -PI)
		camRightHeading = camRightHeading + TWOPI;

	float desiredRightHeading;
	if (car->m_vecMoveSpeed.Magnitude2D() <= 0.02f)
		desiredRightHeading = camRightHeading;
	else
		desiredRightHeading = car->m_vecMoveSpeed.Heading() - HALFPI;

	if (desiredRightHeading < camRightHeading - PI)
		desiredRightHeading += TWOPI;
	else if (desiredRightHeading > camRightHeading + PI)
		desiredRightHeading -= TWOPI;

	float profileStiffness = (masterProfile == PROFILE_LCS) ? 0.4f : 0.25f;
	float stiffnessMult = profileStiffness * max(0.0f, cameraStiffness) *
		FollowAnchorStiffnessScale(cameraAnchoring);

	// Heading follow strength. 1.0 is the profile's normal follow; lower values
	// make the camera hold its yaw longer before swinging in behind the car (the
	// IV profile softens it on GTA III, whose follow is naturally more eager).
	// Exposed as [Features] HeadingFollow for custom profiles.
	const float headingFollowScale = max(0.0f, headingFollow);
	float v70 = ms_fTimeStep * CARCAM_SET[camSetArrPos][10] * (stiffnessMult * 4.0f) * headingFollowScale;
	float v153 = ms_fTimeStep * CARCAM_SET[camSetArrPos][11] * (stiffnessMult * 4.0f) * headingFollowScale;

	float a6f = (car->m_vecMoveSpeed - DotProduct(car->m_vecMoveSpeed, cam->Front) * cam->Front).Magnitude();

	float v76 = min(1.0f, v70 * a6f) * (desiredRightHeading - camRightHeading);
	if (v76 <= v153)
	{
		if (v76 < -v153)
			v76 = -v153;
	}
	else
	{
		v76 = v153;
	}
	float targetBeta = camRightHeading + v76;

	while (targetBeta < cam->Beta - PI)
		targetBeta += TWOPI;
	while (targetBeta > cam->Beta + PI)
		targetBeta -= TWOPI;

	// The angle the follow camera will hold when the player is not looking.
	// The free-look return uses it as the destination for both axes. Do not use
	// targetBeta above: while free-looking it is anchored to the live looked
	// direction, so a return would barely move Beta and only undo the pitch.
	// Behind the travel direction while moving, behind the car when stationary
	// (the same rest angle the side-look return uses).
	const float followTargetBeta = (car->m_vecMoveSpeed.Magnitude2D() <= 0.02f)
		? (car->GetForward().Heading() - HALFPI)
		: (car->m_vecMoveSpeed.Heading() - HALFPI);

	float carPosChange = (TargetCoors - m_aTargetHistoryPosTwo).Magnitude();
	// The vanilla follow string used to collapse newDistance to carPosChange
	// when the car moved toward the camera. While the player rotated the view
	// that made the camera slide toward the windscreen (the VC-table update is
	// very visible). The distance now stays at the selected profile distance;
	// the collision code still pulls the camera in when a wall is in the way.
	float maxAlphaAllowed = (maxPitchAngle >= 0.0f) ? maxPitchAngle : ANGLES_CARCAM_SET[camSetArrPos][13];

	// Raise the pitch limit so the camera cannot clip into the car when it is
	// nearly still, or whenever fixTheBug keeps the fix on.
	if (fixTheBug || car->m_vecMoveSpeed.MagnitudeSqr() < 0.04f)
		if (distanceProfile != PROFILE_LCS || car->m_modelIndex != FireTruk)
			if (!isBike || GetMysteriousWheelRelatedThingBike(car) > 3)
				if (!isHeli && !isPlane) {
					CVector out = CrossProduct(car->GetForward(), CVector(0.0f, 0.0f, 1.0f));
					out.Normalise();
					CVector v173 = CrossProduct(out, car->GetForward());
					v173.Normalise();
					float v83 = DotProduct(v173, cam->Front);
					if (v83 > 0.0)
					{
						float v88 = asinf(fabsf(sinf(cam->Beta - (car->GetForward().Heading() - HALFPI))));
						float v200;
						if (v88 <= atan2f(carCol->boundingBox.max.x, -carCol->boundingBox.min.y))
						{
							v200 = (1.5f - carCol->boundingBox.min.y) / cosf(v88);
						}
						else
						{
							float a6g = 1.2f + carCol->boundingBox.max.x;
							v200 = a6g / cos(max(0.0f, HALFPI - v88));
						}
						maxAlphaAllowed = atan2f(TargetCoors.z - car->GetPosition().z + GetHeightAboveRoad(car, ColModelClass), v200 * 1.2f);
						// These are the authentic SA follow-camera geometry terms
						// (the upper pitch bound that keeps the trailing camera
						// clear of the road/body on ramps), not the optional slope
						// tilt. Keep them active even when PitchTilt is off; the
						// cosmetic tilt is the separate camPitchTilt block below.
						maxAlphaAllowed += cos(cam->Beta - (car->GetForward().Heading() - HALFPI)) * atan2f(car->GetForward().z, car->GetForward().Magnitude2D());
						if (isCar && GetWheelsOnGround(car) > 1
							&& fabsf(DotProduct(car->m_vecTurnSpeed, car->GetForward())) < 0.05f)
						{
							maxAlphaAllowed += cosf(cam->Beta - (car->GetForward().Heading() - HALFPI) + HALFPI) * atan2f(car->GetRight().z, car->GetRight().Magnitude2D());
						}
					}
				}

	// The camera's default pitch for every profile. Previously a non-vanilla
	// angles profile fed the camera's own angle back in via asin(Front.z), which
	// made the camera drift pitch endlessly.
	float targetAlpha = -zoomModeAlphaOffset - camPitchTilt;
	if (targetAlpha <= maxAlphaAllowed)
	{
		float minPitch = (minPitchAngle >= 0.0f) ? minPitchAngle : ANGLES_CARCAM_SET[camSetArrPos][14];
		if (targetAlpha < -minPitch)
			targetAlpha = -minPitch;
	}
	else
	{
		targetAlpha = maxAlphaAllowed;
	}

	// Default pitch the free-look return eases back to. It is captured before
	// the free-look input below overwrites targetAlpha for the active frame.
	const float followTargetAlpha = targetAlpha;

	float maxAlphaBlendAmount = ms_fTimeStep * CARCAM_SET[camSetArrPos][6];
	float targetAlphaBlendAmount = (1.0f - pow(CARCAM_SET[camSetArrPos][5], ms_fTimeStep)) * (targetAlpha - cam->Alpha);
	if (targetAlphaBlendAmount <= maxAlphaBlendAmount)
	{
		if (targetAlphaBlendAmount < -maxAlphaBlendAmount)
			targetAlphaBlendAmount = -maxAlphaBlendAmount;
	}
	else
	{
		targetAlphaBlendAmount = maxAlphaBlendAmount;
	}

	// The camera only follows the game's own camera-look bindings (the right
	// stick or whatever the player has bound). No hard-coded numpad keys are added
	// here, so the game's binds drive the camera exactly like the vanilla camera.
	// The one exception is the moving-part vehicles, where the same bindings run
	// the special feature instead; see specialFeatureVehicle below.
	float stickX = (float)-(pad->GetCarGunLeftRight());
	float stickY = (float)(pad->GetCarGunUpDown());

	// KeyboardFreeLook off means the keyboard/turret keys must not move the
	// camera: read the axis only while a pad is in the player's hands (GInput
	// decides; without GInput the keyboard and pad share the axis, so the game's
	// own look keys are used as a keyboard tell-tale instead).
	if (!KeyboardFreeLookAxisEnabled() ||
	    (!keyboardFreeLook && (pad->GetLookLeft() || pad->GetLookRight() || pad->GetLookBehindForCar()))) {
		stickX = 0.0f;
		stickY = 0.0f;
	}

	// On aircraft (helicopters, planes, the RC Baron) the look-left/right keys
	// yaw/rudder the vehicle, so they must not drive the free camera there either.
	// The Skimmer is the exception: its side-look keys are real camera controls.
	// With the side view disabled entirely, the side-look keys are left to the
	// game/manual drive-by mod instead of also driving the free camera.
	if ((disableSideLook || disableSideView) && (pad->GetLookLeft() || pad->GetLookRight()))
		stickX = 0.0f;

	// On the keyboard the game folds "Turret/Lean Up/Down" into RightStickY.
	// On a plane/bike those keys are the vehicle's pitch/lean controls, not a
	// camera axis, so a mouse/keyboard player must not get both. This is the
	// same mouse third-person gate the vanilla SA follow camera uses; a real
	// pad's right stick still looks up and down (GInput tells them apart).
	const bool ginputHasPad = GInputPadInHands();
	const bool usingMouseAxis = (ginputLoaded == 2) ? !ginputHasPad : m_bUseMouse3rdPerson;
	if (usingMouseAxis)
		stickY = 0.0f;
	else {
		// GInput does not hook the VC Y-axis invert option, so apply it here.
		if (ginputHasPad && padSettings.InvertLook)
			stickY = -stickY;

		// VC's hidden Y-axis invert option.
		if (isVC())
			if (*(bool*)VCAddress(0xA10AF7))
				stickY = -stickY;
	}

	// Exponential smoothing so the gamepad camera does not feel rough.
	static float smoothedStickX = 0.0f;
	static float smoothedStickY = 0.0f;
	float stickSmoothing = min(1.0f, ms_fTimeStep * 0.25f);
	smoothedStickX += (stickX - smoothedStickX) * stickSmoothing;
	smoothedStickY += (stickY - smoothedStickY) * stickSmoothing;
	stickX = smoothedStickX;
	stickY = smoothedStickY;

	// The Hydra is an aircraft, so the general aircraft guard would suppress the
	// stick entirely. Its horizontal keys are the vanilla camera look; only the
	// vertical axis belongs to the thrust nozzle.
	const bool hydraTurretCamera = specialFeatureVehicle && car->m_modelIndex == MI_SA_HYDRA;
	if (hydraTurretCamera)
		stickY = 0.0f;

	// Which axis the vehicle feature owns. The vanilla SA follow camera zeroes
	// the camera axis that drives the feature, not both: most moving-part
	// vehicles take the vertical keys, the RC Tiger takes the horizontal ones,
	// and hydraulics take both (horizontal directly, vertical through the alpha
	// correction below). The other axis stays available for keyboard free look.
	const bool specialFeatureHorizontal = specialFeatureVehicle && car->m_modelIndex == 564; // RC Tiger
	const bool specialFeatureVertical = specialFeatureVehicle && !specialFeatureHorizontal;
	const bool zeroStickHorizontal = hydraulicsVehicle || specialFeatureHorizontal;
	const bool zeroStickVertical = hydraulicsVehicle || specialFeatureVertical;

	// Only count the axes that still belong to the camera. Otherwise pressing
	// the axis a special feature owns would latch the free-look path (and stop
	// the follow camera) even though the camera itself must ignore it.
	const bool stickActive =
		(!zeroStickHorizontal && fabsf(stickX) > 0.05f) ||
		(!zeroStickVertical && fabsf(stickY) > 0.05f);

	float v103 = cam->FOV * 0.0125f;

	float xMovement = fabsf(stickX) * (v103 * 0.071428575) * stickX * 0.007f * 0.007f;
	float yMovement = fabsf(stickY) * (v103 * 0.042857144) * stickY * 0.007f * 0.007f;

	if (zeroStickHorizontal)
		xMovement = 0.0f;
	if (zeroStickVertical)
		yMovement = 0.0f;

	// The hydraulics suspension uses both axes. The vanilla camera compensates
	// for the resulting pitch change with the alpha correction below; keep that
	// behaviour so bouncing the car does not drag the view with it.
	const bool correctAlpha = hydraulicsVehicle;

	if (!nextDirectionIsForward) {
		yMovement = 0.0;
		xMovement = 0.0;
	}

	// The III/VC "steering nudges the camera" tweak reads the driver's ped
	// objective, which is a III/VC-only field layout. San Andreas does not need
	// it (its own camera handles it).
	if (!isSA() && (camSetArrPos == 0 || (distanceProfile == PROFILE_LCS && camSetArrPos == 7))) {
		// III/VC only ties the left stick to steering in Classic Configuration, so
		// this rarely fires with GInput or a pad.
		if (fabsf(pad->GetSteeringUpDown()) > 120.0f) {

			// 13 on III / 16 on VC is OBJECTIVE_LEAVE_VEHICLE.
			if (car->pDriver && GetPedObjective(car->pDriver) != (uint32)(isIII() ? 13 : 16)) {
				yMovement += fabsf(pad->GetSteeringUpDown()) * (cam->FOV * 0.0125 * 0.042857144) * pad->GetSteeringUpDown() * 0.007f * 0.007f * 0.5;
			}
		}
	}

	if (yMovement > 0.0)
		yMovement = yMovement * 0.5;

	// Pressing a look key must end any mouse hold immediately, otherwise the camera
	// stays stuck at the mouse angle until the 50-step release finishes.
	if (anyLookInput)
		stepsLeftToChangeBetaByMouse = 0.0f;
	bool mouseChangesBeta = false;
	// True only while the player is actively moving the look input this frame,
	// not during the trailing 50-step release hold. The reverse takeover keys off
	// this so a leftover hold from before the reverse cannot suppress the swing.
	bool lookInputThisFrame = false;

	// Free look is native to SA, so it runs there even when the mod's toggle is
	// off. It is disabled during a drive-by, matching SA, whose original mouse
	// handling there is buggy.
	// The free camera look stays available on aircraft (it is what the ini's
	// MouseFreeLook enables); only the look *keys* are ignored for aircraft, since
	// those are the yaw/rudder. nextDirectionIsForward already drops the free look
	// while a look key is held.
	if ((mouseFreeLook || isSA()) && m_bUseMouse3rdPerson && !GetDisablePlayerControls(pad) && nextDirectionIsForward &&
	    !(disableSideLook && MouseFlyingEnabled()))
	{
		float mouseY = GetMouseControllerY() * 2.0f;
		float mouseX = GetMouseControllerX() * -2.0f;

		// III gates free look on the mouse-steering option; SA keeps its native
		// mouse look regardless. SA's m_bVehicleMouseLook has no III equivalent.
		if ((mouseX != 0.0 || mouseY != 0.0) && (isSA() || MouseSteeringDisabled()))
		{
			float v113 = cam->FOV * 0.0125;
			yMovement = mouseY * v113 * GetMouseAccel(TheCamera); // Same as SA, horizontal sensitivity.
			cam->BetaSpeed = 0.0;
			cam->AlphaSpeed = 0.0;
			xMovement = mouseX * v113 * GetMouseAccel(TheCamera);
			targetAlpha = cam->Alpha;
			stepsLeftToChangeBetaByMouse = 1.0f * 50.0f;
			mouseChangesBeta = true;
			lookInputThisFrame = true;
		}
		else if (stepsLeftToChangeBetaByMouse > 0.0f)
		{
			// Finish the rotation by decaying speed once the mouse stops moving.
			cam->BetaSpeed = 0.0;
			cam->AlphaSpeed = 0.0;
			yMovement = 0.0;
			xMovement = 0.0;
			targetAlpha = cam->Alpha;
			stepsLeftToChangeBetaByMouse = max(0.0f, stepsLeftToChangeBetaByMouse - ms_fTimeStep);
			mouseChangesBeta = true;
		}
	}

	// Gamepad right stick drives the camera directly (the III/VC free-look)
	// instead of through SA's damped speed blending, which fights the player.
	// This runs after the mouse block so a stick push is not cancelled by the
	// mouse hold from the previous frame. Only the axes that belong to the
	// camera are applied; the others stay with the vehicle feature.
	if ((mouseFreeLook || isSA()) && stickActive && !GetDisablePlayerControls(pad) && nextDirectionIsForward &&
	    (!disableSideLook || hydraTurretCamera)) {
		if (!zeroStickHorizontal)
			xMovement = fabsf(stickX) * (v103 * 0.071428575f) * stickX * 0.007f * 0.007f;
		if (!zeroStickVertical)
			yMovement = fabsf(stickY) * (v103 * 0.042857144f) * stickY * 0.007f * 0.007f;
		cam->BetaSpeed = 0.0f;
		cam->AlphaSpeed = 0.0f;
		targetAlpha = cam->Alpha;
		stepsLeftToChangeBetaByMouse = 50.0f;
		mouseChangesBeta = true;
		lookInputThisFrame = true;
	}

	// The vanilla Hydra/Andromada look owns the camera while a look key is held;
	// drop any mod free-look return so the two do not fight on release.
	if (nativeLookActive || fpActive) {
		freeLookReturn.Reset();
		freeLookHold = false;
		freeLookFromStandstill = false;
		freeLookSpeedScaled = false;
	}

	// While a vehicle is moving there is no reason to keep the trailing 50-step
	// input hold: it made the camera wait ~1 s before it even started to return.
	// The moment the mouse/stick stops, the return takes over.
	const bool vehicleStationary = car->m_vecMoveSpeed.Magnitude2D() <= 0.1f;
	if (lookInputThisFrame && !freeLookReturn.wasActive)
		freeLookFromStandstill = vehicleStationary;
	// A look taken at a standstill must not spend the trailing input hold when
	// the car starts moving; a look taken while driving keeps the vanilla
	// 50-step hold so the player can keep the raised angle for a moment.
	if (stepsLeftToChangeBetaByMouse > 0.0f && !vehicleStationary && freeLookFromStandstill)
		stepsLeftToChangeBetaByMouse = 0.0f;

	// Free look holds its angle while the car is stationary (SA/newer-game
	// behaviour); the smooth return starts when the car moves. The stock
	// 50-step input hold still applies before either happens.
	const bool freeLookNow = mouseChangesBeta;
	if (freeLookNow)
		freeLookHold = false;
	if (freeLookReturn.returning && freeLookNow)
		freeLookReturn.Cancel();
	if (freeLookReturn.wasActive && !freeLookNow) {
		if (vehicleStationary && lookState == 0 && reverseState == 0) {
			freeLookHold = true;
			freeLookSpeedScaled = false;
		} else {
			freeLookHold = false;
			// Freeze the destination. followTargetBeta depends on cam->Front, and
			// cam->Front depends on Beta, so chasing the live value during the
			// return fed the changing angle back into the target and made the yaw
			// stutter. The normal follow resumes from this angle next frame.
			freeLookReturn.Begin(cam->Beta, cam->Alpha, followTargetBeta, followTargetAlpha);
			freeLookSpeedScaled = freeLookFromStandstill;
		}
	}
	if (freeLookHold && (!vehicleStationary || lookState != 0 || reverseState != 0)) {
		freeLookHold = false;
		freeLookReturn.Begin(cam->Beta, cam->Alpha, followTargetBeta, followTargetAlpha);
		freeLookSpeedScaled = freeLookFromStandstill;
	}
	freeLookReturn.wasActive = freeLookNow;

	// A side look or the reverse swing owns the angles; cancel a pending
	// free-look return instead of letting the two ease towards different targets.
	if (lookState != 0 || reverseState != 0) {
		freeLookHold = false;
		freeLookSpeedScaled = false;
		freeLookReturn.Cancel();
	}

	freeLookReturn.Advance(freeLookSpeedScaled
		? FreeLookReturnSpeedScale(car->m_vecMoveSpeed.Magnitude2D())
		: 1.0f);
	const bool freeLookOwns = freeLookNow || freeLookHold;

	// While held, keep both angles and the look radius exactly where the player
	// left them; the normal follow must not pull them back.
	if (freeLookHold) {
		xMovement = 0.0f;
		yMovement = 0.0f;
		targetAlpha = cam->Alpha;
		cam->BetaSpeed = 0.0f;
		cam->AlphaSpeed = 0.0f;
	}

	if (correctAlpha && !freeLookHold) {
		if (previousMode != MODE_CAMONASTRING)
			alphaCorrected = false;

		if (!alphaCorrected && fabsf(zoomModeAlphaOffset + cam->Alpha) > 0.05f) {
			yMovement = (-zoomModeAlphaOffset - cam->Alpha) * 0.05f;
		} else
			alphaCorrected = true;
	}
	float alphaSpeedFromStickY = yMovement * CARCAM_SET[camSetArrPos][12];
	float betaSpeedFromStickX = xMovement * CARCAM_SET[camSetArrPos][12];
	float v117 = CARCAM_SET[camSetArrPos][9];
	float angleChangeStep = pow(CARCAM_SET[camSetArrPos][8], ms_fTimeStep);
	float targetBetaWithStickBlendAmount = betaSpeedFromStickX + (targetBeta - cam->Beta) / max(ms_fTimeStep, 1.0f);

	if (targetBetaWithStickBlendAmount < -v117)
		targetBetaWithStickBlendAmount = -v117;
	else if (targetBetaWithStickBlendAmount > v117)
		targetBetaWithStickBlendAmount = v117;
	if (freeLookHold)
		targetBetaWithStickBlendAmount = 0.0f;

	// Free look during a reverse takes Beta over: cancel the swing (both the
	// look-behind swing, state 1, and its revert, state 2) so it cannot fight the
	// player. The override latch is set only on an actual look input this frame,
	// not the trailing release hold: a leftover hold from before the reverse must
	// not suppress the swing for the whole manoeuvre. This runs before the Beta
	// integration so the mouse's angle is applied on this very frame.
	if (mouseChangesBeta) {
		reverseState = 0;
		reverseBetaSpeed = 0.0f;
	}
	if (lookInputThisFrame)
		reversePlayerOverride = true;

	float alphaWithSpeedAccounted;
	const float alphaBeforeLook = cam->Alpha;
	if (freeLookReturn.returning) {
		// Both axes are eased from the looked angles to the follow angles. In the
		// default mode the two eases are identical; in a per-axis mode one stays
		// at 0 while the other moves, then they swap.
		cam->Beta = freeLookReturn.Beta();
		cam->Alpha = freeLookReturn.Alpha();
		cam->BetaSpeed = 0.0f;
		cam->AlphaSpeed = 0.0f;
		alphaWithSpeedAccounted = cam->Alpha;
		if (freeLookReturn.Finished()) {
			cam->Beta = LimitRadianAngle(freeLookReturn.targetBeta);
			cam->Alpha = freeLookReturn.targetAlpha;
			freeLookReturn.Cancel();
		}
	} else {
		float angleChangeStepLeft = 1.0 - angleChangeStep;
		if ((reverseState == 0 && lookState == 0) || freeLookOwns) {
			cam->BetaSpeed = targetBetaWithStickBlendAmount * angleChangeStepLeft + angleChangeStep * cam->BetaSpeed;
			if (fabsf(cam->BetaSpeed) < 0.0001f)
				cam->BetaSpeed = 0.0f;

			float v121;
			if (mouseChangesBeta)
				v121 = betaSpeedFromStickX;
			else if (freeLookHold)
				v121 = 0.0f;
			else
				v121 = ms_fTimeStep * cam->BetaSpeed;
			cam->Beta = v121 + cam->Beta;
		}

		// SA re-derives Beta from the camera direction while leaving the garage.
		if (TheCamera->m_bJustCameOutOfGarage)
			cam->Beta = GetATanOfXY(cam->Front.x, cam->Front.y) + PI;

		if (cam->Beta < -PI)
			cam->Beta += TWOPI;
		else if (cam->Beta > PI)
			cam->Beta -= TWOPI;

		if ((camSetArrPos <= 1 || (distanceProfile == PROFILE_LCS && camSetArrPos == 7)) && targetAlpha < cam->Alpha && carPosChange >= newDistance && !freeLookHold) {
			if (isCar && GetWheelsOnGround(car) > 1 ||
				isBike && GetMysteriousWheelRelatedThingBike(car) > 1)
				alphaSpeedFromStickY += (targetAlpha - cam->Alpha) * 0.075f;
		}

		cam->AlphaSpeed = angleChangeStepLeft * alphaSpeedFromStickY + angleChangeStep * cam->AlphaSpeed;
		float maxAlphaSpeed = v117;
		if (alphaSpeedFromStickY > 0.0f)
			maxAlphaSpeed = maxAlphaSpeed * 0.5;

		if (cam->AlphaSpeed <= maxAlphaSpeed)
		{
			float minAlphaSpeed = -maxAlphaSpeed;
			if (cam->AlphaSpeed < minAlphaSpeed)
				cam->AlphaSpeed = minAlphaSpeed;
		}
		else
		{
			cam->AlphaSpeed = maxAlphaSpeed;
		}

		if (fabsf(cam->AlphaSpeed) < 0.0001f)
			cam->AlphaSpeed = 0.0f;

		if (mouseChangesBeta || freeLookHold)
		{
			alphaWithSpeedAccounted = alphaSpeedFromStickY + targetAlpha;
			cam->Alpha += alphaSpeedFromStickY;
		}
		else
		{
			alphaWithSpeedAccounted = ms_fTimeStep * cam->AlphaSpeed + targetAlpha;
			cam->Alpha += targetAlphaBlendAmount;
		}
	}

	// A look only swings Beta; keep the follow camera's pitch (Alpha) so the view
	// does not climb into ceiling geometry while looking to the side. The vanilla
	// side look keeps the pitch; maxAlphaAllowed depends on Beta, which is what
	// dragged the pitch around here.
	if (lookState != 0) {
		cam->Alpha = alphaBeforeLook;
		cam->AlphaSpeed = 0.0f;
	}

	// The clamp is skipped during a look for the same reason as the integration:
	// maxAlphaAllowed depends on Beta, so clamping would drag the pitch around as
	// the camera swings to the side.
	// In a per-axis reset the waiting axis must not be clamped by the other
	// axis's changing limit. The default both-axis return keeps the old clamp.
	if (lookState == 0 && (!freeLookReturn.returning || cameraResetOrder == 0))
	{
		// During free look, use the SA free-look pitch limit rather than the
		// selected profile's follow-camera limit. The LCS boat row ends at -0.2,
		// which is correct for the LCS follow camera but reads as an invisible
		// barrier when the player lowers the mod's free camera; SA's boat row
		// (0.349) lets the view continue down to the water. MaxPitch still wins
		// when the user sets it explicitly.
		const bool lookOwns = freeLookOwns || freeLookReturn.returning;
		const float alphaMax = (maxPitchAngle >= 0.0f) ? maxPitchAngle :
			(lookOwns ? CARCAM_SET_SA[camSetArrPos][13] : maxAlphaAllowed);
		const float alphaMin = -((minPitchAngle >= 0.0f) ? minPitchAngle :
			(lookOwns ? CARCAM_SET_SA[camSetArrPos][14] : CARCAM_SET[camSetArrPos][14]));
		if (cam->Alpha <= alphaMax)
		{
			if (alphaMin > cam->Alpha)
			{
				cam->Alpha = alphaMin;
				cam->AlphaSpeed = 0.0;
			}
		}
		else
		{
			cam->Alpha = alphaMax;
			cam->AlphaSpeed = 0.0;
		}
	}

	// Ignore angle changes too small to matter, except during the free-look
	// return. There the smoothstep starts and ends very slowly, so this
	// dead-band would hold a frame and then jump, which read as horizontal
	// stutter near the beginning and end of the reset.
	if (!freeLookReturn.returning && fabsf(lastAlpha - cam->Alpha) < 0.0001f)
		cam->Alpha = lastAlpha;
	lastAlpha = cam->Alpha;

	if (!freeLookReturn.returning && fabsf(lastBeta - cam->Beta) < 0.0001f)
		cam->Beta = lastBeta;
	lastBeta = cam->Beta;

	// ---- Reverse look-behind: drive Beta with its own state and speed so it
	// settles smoothly behind the car instead of fighting the follow logic ----
	// (The free-look cancel above has already cleared the swing for this frame;
	// this guard is kept as a safety net so the drive below can never run while
	// the mouse owns Beta.)
	if (mouseChangesBeta) {
		reverseState = 0;
		reverseBetaSpeed = 0.0f;
	}
	if (reverseState != 0) {
		float target = (reverseState == 1)
			? car->GetForward().Heading() - HALFPI + PI // look behind the car
			: car->GetForward().Heading() - HALFPI;     // back to behind the car
		while (target < cam->Beta - PI) target += TWOPI;
		while (target > cam->Beta + PI) target -= TWOPI;
		cam->BetaSpeed = 0.0f;
		WellBufferMe(target, &cam->Beta, &reverseBetaSpeed, 0.10f, 0.02f, true);
		lastBeta = cam->Beta;
		if (reverseState == 2 && fabsf(LimitRadianAngle(cam->Beta - target)) < 0.02f) {
			reverseState = 0;
			reverseBetaSpeed = 0.0f;
		}
	}

	// ---- Look (owned Beta) ----
	// Owns Beta while active so the follow logic above does not integrate it too.
	// The return is a fixed-duration smoothstep back to the angle the follow will
	// hold (velocity heading while moving), so the hand-off is seamless, quick and
	// cannot overshoot or stay anchored.
	// If the player free-looks during the look return, abandon it immediately so
	// the mouse owns Beta (otherwise they fight until the return reaches default).
	if (mouseChangesBeta && (lookState == 4 || lookState == 5)) {
		lookState = 0;
		lookBetaSpeed = 0.0f;
		lookReturnFrames = 0;
	}
	if (lookState != 0) {
		// Swing-in uses a stable target (the car heading) so the ease does not chase
		// the jittery velocity vector; the return uses the angle the follow camera
		// actually settles at (velocity heading while moving) for a seamless hand-off.
		float lookBase;
		if (lookState == 1 || lookState == 2 || lookState == 3)
			lookBase = car->GetForward().Heading() - HALFPI;
		else
			lookBase = (car->m_vecMoveSpeed.Magnitude2D() <= 0.02f)
				? (car->GetForward().Heading() - HALFPI)
				: (car->m_vecMoveSpeed.Heading() - HALFPI);
		float target;
		if (lookState == 1)
			target = lookBase + PI;        // behind: look from the front of the car
		else if (lookState == 2)
			target = lookBase + HALFPI;    // left
		else if (lookState == 3)
			target = lookBase - HALFPI;    // right
		else
			target = lookBase;             // 4 / 5: return to behind the car
		while (target < cam->Beta - PI) target += TWOPI;
		while (target > cam->Beta + PI) target -= TWOPI;
		cam->BetaSpeed = 0.0f;
		if (!smoothSideView) {
			// Move to the angle immediately.
			cam->Beta = LimitRadianAngle(target);
			lookBetaSpeed = 0.0f;
			if (lookState == 4 || lookState == 5) {
				lookState = 0;
				lookReturnFrames = 0;
			}
		} else {
			// The same buffered ease swings in and returns, giving a natural
			// accelerate/decelerate feel. The rate is the SA SmoothSideView speed
			// the user tuned (0.25 / 0.10); the VC engine's 0.24 / 0.10 below is
			// the equivalent feel and is deliberately left alone. Once the return
			// is close, hand Beta back to the follow.
			WellBufferMe(target, &cam->Beta, &lookBetaSpeed, 0.25f, 0.10f, true);
			if (lookState == 4 || lookState == 5) {
				lookReturnFrames++;
				if (fabsf(LimitRadianAngle(cam->Beta - target)) < 0.02f || lookReturnFrames > 240) {
					lookState = 0;
					lookBetaSpeed = 0.0f;
					lookReturnFrames = 0;
				}
			}
		}
		lastBeta = cam->Beta;
	}

	// Publish the look direction into the cam flags the game's drive-by reads
	// (CAutomobile::DoDriveByShootings / CPed::IsPedDoingDriveByShooting use
	// Cams[ActiveCam].LookingLeft/Right). The native look that normally sets these
	// is suppressed on SA, so they are set here instead; CCam::Process clears them
	// right after, so 0x527DC9 is NOPed in the hooks.
	bool wantBehind = (lookState == 1);
	bool wantLeft = (lookState == 2);
	bool wantRight = (lookState == 3);
	// Modern drive-by: aim to the side whenever the camera is angled relative to
	// the car (not only while a look key is held), like the III/VC lookingRelatively*.
	// Only do that while the drive-by fire button is held: otherwise the ped leans
	// out of the window (and turns its upper body) as soon as the free camera is
	// angled past 30 degrees, even while the player is only looking around.
	// The fire truck is excluded: its fire button sprays water and the sideways
	// weapon aim would make it shoot the gun instead.
	// Aircraft have no drive-by, and publishing the look flag there makes the
	// game's own camera swing to the side as the aircraft yaws (the flag latches
	// because 0x527DC9 is NOPed), so skip it for them.
	const bool driveByFiring = CarGunFiredHeld();
	if (modernDriveBy && driveByFiring && !IsFireTruk(car) && !disableSideLook) {
		const CVector relFwd = Multiply3x3(cam->Front, car->GetMatrix());
		const float relH = relFwd.Heading();
		if (relH >= 0.5235987756f && relH <= 2.617993878f)        // > 30 and < 150 deg
			wantLeft = true;
		else if (relH <= -0.5235987756f && relH >= -2.617993878f) // < -30 and > -150 deg
			wantRight = true;
	}

	// Lock-shoot-direction: while the drive-by fire is held, keep the direction the
	// shot started in (so looking elsewhere mid-burst does not move the aim).
	// Separately configurable for keyboard/mouse and gamepad aiming.
	static bool lockBehind = false, lockLeft = false, lockRight = false;
	{
		const bool firing = driveByFiring;
		const bool aimingWithPad = pad->GetCarGunLeftRight() != 0 || pad->GetCarGunUpDown() != 0;
		const bool lock = aimingWithPad ? lockShootDirJOY : lockShootDirKBM;
		if (!(firing && lock)) {
			lockBehind = wantBehind;
			lockLeft = wantLeft;
			lockRight = wantRight;
		}
	}
	// Publish the aim only when this vehicle camera is the active one; while a
	// manual drive-by has taken the camera to a ped/aim mode, leave the aim alone.
	// Skipped entirely while a first-person mod owns the look, or on aircraft
	// (which have no drive-by), so nothing fights over the drive-by flags.
	if (!fpActive && !disableSideLook) {
		const bool pedAimCamera = IsPedAimCameraMode(cam->Mode);
		cam->LookingBehind = pedAimCamera ? false : lockBehind;
		cam->LookingLeft = pedAimCamera ? false : lockLeft;
		cam->LookingRight = pedAimCamera ? false : lockRight;
	}

	cam->Front.x = -(cos(cam->Beta) * cos(cam->Alpha));
	cam->Front.y = -(sin(cam->Beta) * cos(cam->Alpha));
	cam->Front.z = sin(cam->Alpha);

	// Slight camera nudge when passing traffic very closely. A single out-and-back
	// impulse per vehicle actually passed, not a continuous lean: sitting next to
	// a parked car does nothing, and the nudge only fires while the car is moving
	// forward faster than TrafficCamWobbleMinSpeed.
	// trafficCamWobble is a multiplier: 1.0 is the shipped gentle strength (70% of
	// the raw amplitude), 0 = off.
	float trafficWobbleTarget = 0.0f;
	if (trafficCamWobble > 0.0f && !IsBicycleVehicle(car) && (isCar || IsMotorcycleVehicle(car))) {
		const float kImpulseDuration = 0.3f;          // seconds, out and back
		const float kImpulseAmplitude = 0.7f * 0.05f; // 70% of the raw 0.05 cap
		static CEntity* trafficNearEntity = nil;      // vehicle whose pass-by already fired
		static float trafficImpulseTime = 0.0f;       // seconds left in the current nudge
		static float trafficImpulseSign = 0.0f;       // side the passed vehicle was on
		static float trafficImpulseScale = 1.0f;      // speed multiplier captured when the nudge fired
		// The sphere test is a world broadphase query; running it every frame
		// while driving was a measurable cause of microstutter. A passed vehicle
		// stays in the 2.2 m sphere for many frames, so a short cooldown loses
		// nothing.
		static int trafficQueryCooldown = 0;

		const float forwardSpeed = DotProduct(car->m_vecMoveSpeed, car->GetForward());

		// Scale the nudge with speed: 1x at MinSpeed, up to MaxMultiplier at
		// FullSpeed, so a slow crawl barely nudges and a fast pass is stronger.
		float trafficScale = 1.0f;
		if (trafficCamWobbleFullSpeed > trafficCamWobbleMinSpeed) {
			float t = clamp((forwardSpeed - trafficCamWobbleMinSpeed) / (trafficCamWobbleFullSpeed - trafficCamWobbleMinSpeed), 0.0f, 1.0f);
			trafficScale = 1.0f + t * (max(1.0f, trafficCamWobbleMaxMultiplier) - 1.0f);
		}

		if (trafficQueryCooldown > 0)
			trafficQueryCooldown--;
		CEntity* nearEnt = nil;
		bool didQuery = false;
		if (forwardSpeed > trafficCamWobbleMinSpeed && trafficQueryCooldown <= 0) {
			nearEnt = WorldClass::TestSphereAgainstWorld(car->GetPosition(), 2.2f, (CEntity*)car, false, true, false, false, false, false);
			trafficQueryCooldown = 6; // ~0.1 s at 50 FPS
			didQuery = true;
		}

		if (didQuery) {
			if (!nearEnt) {
				// Nothing in range: forget the last vehicle so a later pass can fire.
				trafficNearEntity = nil;
			} else if (nearEnt != trafficNearEntity && trafficImpulseTime <= 0.0f) {
				// A new vehicle entered the sphere while moving: one nudge, signed
				// by the side it is on. A vehicle that stays nearby cannot re-fire
				// (it is remembered until it leaves, which clears it above).
				CVector side = CrossProduct(car->GetForward(), CVector(0.0f, 0.0f, 1.0f));
				side.Normalise();
				float lateral = DotProduct(nearEnt->GetPosition() - car->GetPosition(), side);
				trafficImpulseSign = (lateral >= 0.0f) ? 1.0f : -1.0f;
				trafficImpulseScale = trafficScale;
				trafficImpulseTime = kImpulseDuration;
				trafficNearEntity = nearEnt;
			}
		}

		if (trafficImpulseTime > 0.0f) {
			// sin(pi * t) runs 0 -> peak -> 0 across the impulse; the roll buffer
			// below turns that into a smooth lean out and back.
			float progress = 1.0f - trafficImpulseTime / kImpulseDuration;
			trafficWobbleTarget = trafficImpulseSign * kImpulseAmplitude * trafficImpulseScale * sinf(progress * PI) * trafficCamWobble;
			trafficImpulseTime -= ms_fTimeStep * TimeStepToSeconds;
		}
	}

	// Steering camera wobble: authentic GTA III / Vice City roll and inertia.
	float targetRoll = 0.0f;
	bool manualCameraMovement = mouseChangesBeta || fabsf(stickX) > 0.05f || fabsf(stickY) > 0.05f || !nextDirectionIsForward;
	if (cameraWobble > 0.0f && (isCar || isBike || car->IsBoat() || isPlane) && !manualCameraMovement) {
		float forwardSpeed = DotProduct(car->m_vecMoveSpeed, car->GetForward()) * SpeedKphFactor;
		if (forwardSpeed > MaxForwardSpeed)
			forwardSpeed = MaxForwardSpeed;
		else if (forwardSpeed < -MaxForwardSpeed)
			forwardSpeed = -MaxForwardSpeed;

		float steer = (float)pad->GetSteeringLeftRight();
		float steerFactor = -(steer / 128.0f) * (forwardSpeed / MaxForwardSpeed);

		CVector fwdTarget = car->GetForward();
		fwdTarget.Normalise();
		float angleDiff = acosf(clamp(fabsf(DotProduct(fwdTarget, cam->Front)), 0.0f, 1.0f));

		float tiltOvershoot = (isCar || isBike) ? 1.05f : (isPlane ? 1.0f : 0.0f);
		float maxRoll = cam->f_max_role_angle;
		if (maxRoll == 0.0f)
			maxRoll = DEGTORAD(5.0f);

		// Vanilla attenuation by sin(angleDiff).
		targetRoll = steerFactor * (DEGTORAD(10.0f) * tiltOvershoot + maxRoll) * sinf(angleDiff) * cameraWobble;
	}
	targetRoll += trafficWobbleTarget;
	WellBufferMe(targetRoll, &cam->f_Roll, &cam->f_rollSpeed, 0.15f, 0.07f, false);

	cam->Distance = newDistance;
	cam->DistanceSpeed = 0.0f;

	cam->GetVectorsReadyForRW();
	if (cameraWobble > 0.0f && cam->f_Roll != 0.0f) {
		CVector unrolledUp(0.0f, 0.0f, 1.0f);
		if (fabsf(cam->Front.x) < 0.0001f && fabsf(cam->Front.y) < 0.0001f)
			cam->Front.x = 0.0001f;
		CVector right = CrossProduct(cam->Front, unrolledUp);
		right.Normalise();
		CVector up0 = CrossProduct(right, cam->Front);
		up0.Normalise();
		cam->Up = up0 * cosf(cam->f_Roll) - right * sinf(cam->f_Roll);
		cam->Up.Normalise();
	}
	TheCamera->m_bCamDirectlyBehind = false;
	TheCamera->m_bCamDirectlyInFront = false;

	cam->Source = TargetCoors - newDistance * cam->Front;

	// The general follow collision below clamps this position out of geometry. It
	// now runs during a look too: the look owns Beta (in lookState), so the clamp
	// can no longer warp the look angle the way it did before.

	// GTA IV-style over-the-shoulder side offset.
	if (cameraLateralOffset != 0.0f) {
		CVector side = CrossProduct(car->GetForward(), CVector(0.0f, 0.0f, 1.0f));
		side.Normalise();
		cam->Source += side * cameraLateralOffset;
	}

	// (VCS camera shake moved below, before the final water clamp.)

	cam->m_cvecTargetCoorsForFudgeInter = TargetCoors;
	float v140 = alphaWithSpeedAccounted + zoomModeAlphaOffset;
	float v144 = -(cos(cam->Beta) * cos(v140));
	float v145 = -(sin(cam->Beta) * cos(v140));
	float v146 = sin(v140);

	m_aTargetHistoryPosOne.x = TargetCoors.x - v144 * nextDistance;
	m_aTargetHistoryPosOne.y = TargetCoors.y - v145 * nextDistance;
	m_aTargetHistoryPosOne.z = TargetCoors.z - v146 * nextDistance;

	m_aTargetHistoryPosTwo.x = TargetCoors.x - v144 * newDistance;
	m_aTargetHistoryPosTwo.y = TargetCoors.y - v145 * newDistance;
	m_aTargetHistoryPosTwo.z = TargetCoors.z - v146 * newDistance;

	// SA runs SetColVarsVehicle here, which cannot be called safely from the mod,
	// so the LCS FollowCar / SA FollowPedWithMouse collision detection is used
	// instead. It now runs for every frame, not only the forward follow: a mouse
	// look or a held angle must not be able to put the camera through the world.
	{
		// Move the camera out of any collision.
		float v206 = powf(0.99, ms_fTimeStep);
		flt_9BF250 = (v206 * flt_9BF250) + ((1.0f - v206) * car->m_vecMoveSpeed.Magnitude());

		CColPoint foundCol;
		CEntity* foundEnt;
		pIgnoreEntity = (CEntity*)cam->CamTargetEntity;
		// The free camera and every look/side view have always ignored props;
		// CameraCollisionProps only changes the normal rear view.
		const bool skipProps = !cameraPropCollision || freeLookOwns ||
			lookState != 0 || freeLookReturn.returning || reverseState != 0;
		const bool checkProps = !skipProps;
		if (CameraProcessLineOfSight<WorldClass>(TargetCoors, cam->Source, foundCol, foundEnt,
			checkProps && flt_9BF250 < 0.1f, skipProps, true, !skipProps))
		{
			const float losLength = (cam->Source - TargetCoors).Magnitude();
			float obstacleTargetDist = (TargetCoors - foundCol.point).Magnitude();
			float obstacleCamDist = newDistance - obstacleTargetDist;
			if (!EntityIsPed(foundEnt) || obstacleCamDist <= 1.0f)
			{
				cam->Source = CameraPointClearOfHit(TargetCoors, foundCol.point, losLength);
				obstacleTargetDist = (TargetCoors - cam->Source).Magnitude();
				cam->Distance = obstacleTargetDist;
				cam->DistanceSpeed = 0.0f;
				if (obstacleTargetDist < 1.2f)
				{
					RwCameraSetNearClipPlane(RwCamera, max(0.05f, obstacleTargetDist - 0.3f));
				}
			}
			else
			{
				if (!CameraProcessLineOfSight<WorldClass>(foundCol.point, cam->Source, foundCol, foundEnt,
					checkProps && flt_9BF250 < 0.1f, skipProps, true, !skipProps))
				{
					float lessClip = obstacleCamDist - 0.35f;
					if (lessClip <= 0.9f)
						RwCameraSetNearClipPlane(RwCamera, lessClip);
					else
						RwCameraSetNearClipPlane(RwCamera, 0.9f);
				} else {
					cam->Source = CameraPointClearOfHit(TargetCoors, foundCol.point, losLength);
					obstacleTargetDist = (TargetCoors - cam->Source).Magnitude();
					cam->Distance = obstacleTargetDist;
					cam->DistanceSpeed = 0.0f;
					if (obstacleTargetDist < 1.2f)
					{
						float lessClip = obstacleTargetDist - 0.3f;
						if (lessClip >= 0.05f)
							RwCameraSetNearClipPlane(RwCamera, lessClip);
						else
							RwCameraSetNearClipPlane(RwCamera, 0.05f);
					}
				}
			}
		}
		pIgnoreEntity = nil;

		// Resolve the body unconditionally: free look can put the camera under
		// or inside the car on the SA-style profiles too; the box test is a no-op
		// for a normal follow position outside the body.
		if (KeepCameraOutOfOwnVehicle<VehicleClass, ColModelClass>(car, cam->Source)) {
			cam->Distance = (TargetCoors - cam->Source).Magnitude();
			cam->DistanceSpeed = 0.0f;
			cam->Front = TargetCoors - cam->Source;
			cam->Front.Normalise();
		}

		float nearClip = GetNearPlane();
		float radius = tanf(cam->FOV * 0.017453292f * 0.5f) * GetAspectRatio() * 1.1f;

		// If the near-plane sphere intersects a surface the view can see through
		// the world; shrink the near plane. The player's own vehicle must be in
		// this test (as in the vanilla follow camera): free look can put the
		// near plane inside the cabin even when the eye point is just outside the
		// collision box. Do not use the 0.1 near-plane step toward the target for
		// the target vehicle, since that steps the eye into the car.
		for (int i = 0; i <= 5; ) {
			CEntity* nearHit = WorldClass::TestSphereAgainstWorld((nearClip * cam->Front) + cam->Source,
				radius * nearClip, nil, true, true, false, checkProps, false, false);
			if (!nearHit)
				break;

			CVector surfaceCamDist = ms_testSpherePoint.point - cam->Source;
			CVector v52 = DotProduct(surfaceCamDist, cam->Front) * cam->Front;
			float v86 = (surfaceCamDist - v52).Magnitude() / radius;

			if (v86 > nearClip)
				v86 = nearClip;
			if (v86 < 0.1)
				v86 = 0.1;
			if (nearClip > v86)
				RwCameraSetNearClipPlane(RwCamera, v86);

			// The step toward the target is discontinuous when the first hit
			// switches between the ground and the target car as the pitch
			// changes. Do not use it while a mod-owned look owns the camera.
			const bool lookOwns = freeLookOwns || freeLookReturn.returning;
			if (v86 == 0.1f && !lookOwns && nearHit != (CEntity*)car)
				cam->Source += (TargetCoors - cam->Source) * 0.3f;

			nearClip = GetNearPlane();
			radius = tanf(cam->FOV * 0.017453292f * 0.5f) * GetAspectRatio() * 1.1f;
			++i;
		}

		// Last-resort ground clamp for the mod-owned look. Only rescue a camera
		// that is actually below the ground, and only when the found ground is
		// below the car: in a multi-level garage FindGroundZFor3DCoord can return
		// the floor above (the ceiling) and lifting the camera to it was the
		// "stuck" camera inside the structure.
		if (freeLookOwns || freeLookReturn.returning || lookState != 0) {
			bool foundGround = false;
			const float groundZ = WorldClass::FindGroundZFor3DCoord(cam->Source.x, cam->Source.y, TargetCoors.z + 2.0f, &foundGround);
			if (foundGround && groundZ < TargetCoors.z - 0.1f && cam->Source.z < groundZ) {
				cam->Source.z = groundZ + 0.05f;
				const float clearance = cam->Source.z - groundZ;
				if (clearance < DefaultNearClip)
					RwCameraSetNearClipPlane(RwCamera, max(0.05f, clearance - 0.05f));
			}
		}

		// The near-plane loop can move the camera back into the target body (it
		// steps toward the target). Re-apply the body push after it.
		if ((freeLookOwns || freeLookReturn.returning || lookState != 0 || car->IsBoat())
			&& KeepCameraOutOfOwnVehicle<VehicleClass, ColModelClass>(car, cam->Source))
			cam->Distance = (TargetCoors - cam->Source).Magnitude();
	}

	// ---- LCS-specific clamps ----

	if (camSetArrPos == 5 && cam->Source.z < 1.0f) // RC Bandit and Baron
		cam->Source.z = 1.0f;

	// Clamp the camera out of the ground at a specific Liberty City location.
	if (isReLCS || isIII())
		if (cam->Source.x > 11.0f && cam->Source.x < 91.0f) {
			if (cam->Source.y > -680.0f && cam->Source.y < -600.0f && cam->Source.z < 24.4f)
				cam->Source.z = 24.4f;
		}

	cam->Front = TargetCoors - cam->Source;

	cam->GetVectorsReadyForRW();

	// VCS camera shake. Ported from ThirteenAG's WidescreenFixesPack
	// (MIT licensed, see licenses/WidescreenFixesPack.txt). Applied to the final
	// camera position, after Front/Up are settled, so it is the positional jolt
	// the reference gives rather than a rotation of the look-at direction. Only
	// cars (not bikes/boats/air) get it, exactly like the reference. The 1.5x
	// boost is Enhanced-only on III/VC (see VCSCamShakeScale).
	if (vcsCamShake > 0.0f && isCar) {
		float vehSpeed = car->m_vecMoveSpeed.Magnitude();
		float shakeStart = (vcsCamShakeStartSpeed >= 0.0f) ? vcsCamShakeStartSpeed : VCSCamShakeStartSpeed;
		if (vehSpeed > shakeStart) {
			float shakeFactor = (min(vehSpeed, VCSCamShakeFullSpeed) - shakeStart) / VCSCamShakeRange / VCSCamShakeDivisor * vcsCamShake * VCSCamShakeScale();
			int r = rand();
			cam->Source.x += ((r & 0xF) - 7) * shakeFactor;
			cam->Source.y += (((r >> 4) & 0xF) - 7) * shakeFactor;
			cam->Source.z += (((r >> 8) & 0xF) - 7) * shakeFactor;
		}
	}

	// KeepCameraOverWater. This runs last, after the shake, so the positional
	// jolt cannot push the final camera briefly under the surface. The shared
	// helper also leaves the camera alone under solid cover below the water
	// surface (raised pools, tunnels), so it cannot yank the view through them.
	if (KeepCameraAboveWater<WorldClass>(nil, cam->Source)) {
		cam->Front = TargetCoors - cam->Source;
		cam->GetVectorsReadyForRW();
	}

	// Shake, LCS position clamps and the water clamp can move Source after the
	// collision block. Resolve the own vehicle and near plane once more on the
	// final eye position.
	if (KeepCameraOutOfOwnVehicle<VehicleClass, ColModelClass>(car, cam->Source)) {
		cam->Distance = (TargetCoors - cam->Source).Magnitude();
		cam->Front = TargetCoors - cam->Source;
		cam->GetVectorsReadyForRW();
	}
	ClampNearPlaneToOwnVehicle<VehicleClass, ColModelClass>(car, cam->Source, cam->FOV);

	lookingRelativelyLeft = false;
	lookingRelativelyRight = false;
	// SA code from CAutomobile::TankControl/FireTruckControl. The turret angles,
	// vehicle component frames and audio entity live at III/VC offsets, so this
	// path is left out on SA (a documented limitation).
	if (!isSA() && modernTurretControl && (car->m_modelIndex == Tank || car->m_modelIndex == FireTruk)) {
		CVector hi = Multiply3x3(cam->Front, car->GetMatrix());

		// The III/VC fire truck turret angle is reversed.
		float angleToFace = (car->m_modelIndex == FireTruk ? -hi.Heading() : hi.Heading());

		if (angleToFace <= *GetDoomAnglePtrLR(car) + PI) {
			if (angleToFace < *GetDoomAnglePtrLR(car) - PI)
				angleToFace = angleToFace + TWOPI;
		} else {
			angleToFace = angleToFace - TWOPI;
		}

		float neededTurn = angleToFace - *GetDoomAnglePtrLR(car);
		float turnPerFrame = ms_fTimeStep * (car->m_modelIndex == FireTruk ? 0.05f : 0.015f);
		if (neededTurn <= turnPerFrame) {
			if (neededTurn < -turnPerFrame)
				angleToFace = *GetDoomAnglePtrLR(car) - turnPerFrame;
		} else {
			angleToFace = turnPerFrame + *GetDoomAnglePtrLR(car);
		}

		if (car->m_modelIndex == Tank && *GetDoomAnglePtrLR(car) != angleToFace) {
			DMAudio.PlayOneShot(car->m_audioEntityId, (isIII() ? 26 : 28), fabsf(angleToFace - *GetDoomAnglePtrLR(car)));
		}
		*GetDoomAnglePtrLR(car) = angleToFace;

		if (*GetDoomAnglePtrLR(car) < -PI) {
			*GetDoomAnglePtrLR(car) += TWOPI;
		} else if (*GetDoomAnglePtrLR(car) > PI) {
			*GetDoomAnglePtrLR(car) -= TWOPI;
		}

		// The fire truck turret also moves vertically.
		if (car->m_modelIndex == FireTruk) {
			float alphaToFace = atan2f(hi.z, hi.Magnitude2D()) + 0.2617994f;
			float neededAlphaTurn = alphaToFace - *GetDoomAnglePtrUD(car);
			float alphaTurnPerFrame = ms_fTimeStep * 0.02f;

			if (neededAlphaTurn > alphaTurnPerFrame) {
				neededTurn = alphaTurnPerFrame;
				*GetDoomAnglePtrUD(car) = neededTurn + *GetDoomAnglePtrUD(car);
			} else {
				if (neededAlphaTurn >= -alphaTurnPerFrame) {
					*GetDoomAnglePtrUD(car) = alphaToFace;
				} else {
					*GetDoomAnglePtrUD(car) = *GetDoomAnglePtrUD(car) - alphaTurnPerFrame;
				}
			}

			float turretMinY = -0.34906587f;
			float turretMaxY = 0.34906587f;
			if (turretMinY <= *GetDoomAnglePtrUD(car)) {
				if (*GetDoomAnglePtrUD(car) > turretMaxY)
					*GetDoomAnglePtrUD(car) = turretMaxY;
			} else {
				*GetDoomAnglePtrUD(car) = turretMinY;
			}

			if (isReLCS) {
				// Rotate the actual turret frame on Re:LCS. Component 8 is
				// CAR_BUMP_REAR, which the mod reuses for the fire truck turret.
				if (GetVehicleComponent(car, 8)) {
					CMatrix mat;
					CVector pos;

					mat.Attach(RwFrameGetMatrix(GetVehicleComponent(car, 8)));
					pos = mat.GetPosition();
					mat.SetRotateZ(-(*GetDoomAnglePtrLR(car)));
					mat.GetPosition() = pos;
					mat.UpdateRW();
				}
			}
		}
	}
	// The III/VC fallback uses the same lookingRelatively* flags as the vanilla
	// engine: publish them only while firing, so the drive-by hook does not make
	// the ped lean out of the window while the player is just looking around.
	else if (!isSA() && modernDriveBy && driveByFiring && !IsFireTruk(car) && (cam->Mode == MODE_BEHINDBOAT || cam->Mode == MODE_CAMONASTRING) && !isHeli)
	{
		CVector hi = Multiply3x3(cam->Front, car->GetMatrix());

		if (hi.Heading() >= 0.5235987756 && hi.Heading() <= 2.617993878) // > 30 deg and < 150 deg
			lookingRelativelyLeft = true;
		else if (hi.Heading() <= -0.5235987756 && hi.Heading() >= -2.617993878) // < -30 and > -150 deg
			lookingRelativelyRight = true;
	}

	// SA handles vehicle look left/right/behind in CCam::Process (0x526FC0), which
	// runs after this function (the mod only replaces Process_FollowCar_SA).
	// Look-behind builds Source from the global at 0xB6F018 plus
	// CA_MAX_DISTANCE * carForward; that global was written at the tail of the
	// original Process_FollowCar_SA (0x525E31), so replacing the function left it
	// stale and the game's look-behind threw the camera out of the world. Look
	// left/right use a different path, which is why only look-behind broke. Keep
	// the global in sync.
	if (isSA())
		*(CVector*)0xB6F018 = TargetCoors;

	// 0x527DC9 is NOPed globally so the mod's own Looking flags survive. For the
	// special-feature aircraft the native look sets those flags itself, so clear
	// them here first; the native block runs after this and sets the active one.
	if (specialFeaturePlane) {
		cam->LookingBehind = false;
		cam->LookingLeft = false;
		cam->LookingRight = false;
	}

	// SA also runs its own look in CCam::Process right after this function
	// (LookBehind / LookLeft / LookRight) and derives the distance from
	// cam+0xD0. The mod normally force-skips it because the mod handles look
	// itself. For the special-feature aircraft, however, the mod deliberately
	// ignores the stick, and vanilla's horizontal turret/camera rotation lives
	// in that native path; keep it enabled there and publish the direction the
	// native dispatcher expects (0 behind, 1 left, 2 right, 3 forward).
	if (isSA()) {
		// Only look-behind is allowed on the special-feature aircraft. Individual
		// look left/right is blocked and stays forward; the numpad 4/6 turret axis
		// is handled separately by the mod's free-look code.
		*(uint32*)0x8CC384 = (specialFeaturePlane && nativeLookBehind) ? 0 : 3;
	}

	previousMode = cam->Mode;
}

// ---------------------------------------------------------------------------
// Hook entry points. The game calls these CCam methods; they forward to the
// templated engine with this game's types and the entity the camera targets.
// ---------------------------------------------------------------------------
void
CCamIII::Process_FollowCar_SA_III(const CVector &CameraTarget, float TargetOrientation, float, float)
{
	Process_FollowCar_SA<CCamIII, CCameraIII, CVehicleIII, CWorldIII, CColModelIII>(
		TheCameraIII, this, (CVehicleIII*)this->CamTargetEntity, CameraTarget, TargetOrientation);
}

void
CCamVC::Process_FollowCar_SA_VC(const CVector &CameraTarget, float TargetOrientation, float, float)
{
	Process_FollowCar_SA<CCamVC, CCameraVC, CVehicleVC, CWorldVC, CColModelVC>(
		TheCameraVC, this, (CVehicleVC*)this->CamTargetEntity, CameraTarget, TargetOrientation);
}

// SA's CCam::Process_FollowCar_SA takes an extra trailing bool (sthForScript),
// which the hook ignores.
void
CCamSA::Process_FollowCar_SA_SA(const CVector &CameraTarget, float TargetOrientation, float, float, bool)
{
	Process_FollowCar_SA<CCamSA, CCameraSA, CVehicleSA, CWorldSA, CColModelSA>(
		TheCameraSA, this, (CVehicleSA*)this->CamTargetEntity, CameraTarget, TargetOrientation);
}
