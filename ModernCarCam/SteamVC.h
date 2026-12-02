#pragma once
// GTA Vice City Steam executable support.
//
// Addresses are the VC 1.0 address translated to the Steam build. The code
// section of the Steam exe is shifted by a piecewise-constant amount relative to
// 1.0 (-0x120 around CCam, -0x130 around CPad, ...) and the data section by
// -0xFF8 for most globals. Translations come from the 1.0/1.1/Steam tables in
// plugin-sdk, SilentPatch and skygfx_vc, and the entries that fall where the
// shift changes were resolved on the running Steam game with a read-only probe
// (call-reference counts for functions, code-reference counts for globals).
//
// A value of 0 means "not resolved for Steam": the feature that needs it is
// switched off on the Steam build instead of patching an unknown address.

#include "MemoryMgr.h"

// ---- signature of the Steam exe (same check as AddressByVersion)
#define VCSTEAM_SIGNATURE_ADDR 0x666BA5
#define VCSTEAM_SIGNATURE      0xB85548EC

// ---- entries where the shift changes, resolved against the Steam code:
// functions by the one candidate that has callers (all others have none),
// globals by their code references and initial values, hook sites by the
// instructions found there (see SteamVC.cpp for the checks run at startup).
#define VCS_TBD_m_bUseMouse3rdPerson     0xA0FB55
#define VCS_TBD_m_bDisableMouseSteering  0x69B610
#define VCS_TBD_CarZoomTable             0x689B70
#define VCS_TBD_ProcessLineOfSight       0x4D9190
#define VCS_TBD_TestSphereAgainstWorld   0x4D3E00
#define VCS_TBD_FindGroundZFor3DCoord    0x4D5260
#define VCS_TBD_FindRoofZFor3DCoord      0x4D5090
#define VCS_TBD_ProcessVerticalLine      0x4D89C0
#define VCS_TBD_GetIsLineOfSightClear    0x4DA420
#define VCS_TBD_GetWaterLevelNoWaves     0x5C2A10
#define VCS_TBD_PlayOneShot              0x5F9A00
#define VCS_TBD_CMatrix_Attach           0x4DF900
#define VCS_TBD_CMatrix_UpdateRW         0x4DF7B0
#define VCS_TBD_TurretUpDownCall         0x57AA9E
#define VCS_TBD_TurretLeftRightCall      0x57AA62
#define VCS_TBD_DriveByDelta             (-0x1D0)

// ---- data
#define VCS_TheCamera               0x7E3690
#define VCS_RwCamera                 0x80F0C4
#define VCS_m_bUseMouse3rdPerson     VCS_TBD_m_bUseMouse3rdPerson
#define VCS_DMAudio                  0xA0FB94
#define VCS_ms_testSpherePoint       0x7D08C8
#define VCS_pIgnoreEntity            0x9B5E60
#define VCS_ms_modelInfoPtrs         0x92C4D0
#define VCS_m_bDisableMouseSteering  VCS_TBD_m_bDisableMouseSteering
#define VCS_m_snTimeInMilliseconds   0x973B34
#define VCS_ms_fTimeStep             0x97442C
#define VCS_Pads                     0x7DACB8
#define VCS_NewMouseControllerState  0x94C790
#define VCS_ms_fAspectRatio          0x94CD40
#define VCS_m_fMouseAccelHorzntl     0x94CBD8
#define VCS_bool_A10AF7              0xA0FAFF
#define VCS_CarZoomTable             VCS_TBD_CarZoomTable

// ---- functions
#define VCS_ProcessLineOfSight       VCS_TBD_ProcessLineOfSight
#define VCS_TestSphereAgainstWorld   VCS_TBD_TestSphereAgainstWorld
#define VCS_FindGroundZFor3DCoord    VCS_TBD_FindGroundZFor3DCoord
#define VCS_FindRoofZFor3DCoord      VCS_TBD_FindRoofZFor3DCoord
#define VCS_ProcessVerticalLine      VCS_TBD_ProcessVerticalLine
#define VCS_GetIsLineOfSightClear    VCS_TBD_GetIsLineOfSightClear
#define VCS_GetWaterLevelNoWaves     VCS_TBD_GetWaterLevelNoWaves
#define VCS_RwCameraSetNearClipPlane 0x649810
#define VCS_PlayOneShot              VCS_TBD_PlayOneShot
#define VCS_CMatrix_Attach           VCS_TBD_CMatrix_Attach
#define VCS_CMatrix_UpdateRW         VCS_TBD_CMatrix_UpdateRW
#define VCS_GetLookBehindForCar      0x4AAB00
#define VCS_GetLookBehindForPed      0x4AAAD0
#define VCS_GetLookRight             0x4AAB30
#define VCS_GetLookLeft              0x4AAB60
#define VCS_GetCarGunLeftRight       0x4AAD80
#define VCS_GetCarGunUpDown          0x4AADD0
#define VCS_GetCarGunFired           0x4AA930
#define VCS_GetSteeringUpDown        0x4AAE20
#define VCS_GetSteeringLeftRight     0x4AAEA0

// ---- hook sites
#define VCS_WellBufferMe             0x4863C3
#define VCS_FollowCarCall1           0x483A1B
#define VCS_FollowCarCall2           0x483A59
#define VCS_FollowCarCall3           0x483B1C
#define VCS_LookBehindCall           0x483E72
#define VCS_LookLeftCall             0x483EBA
#define VCS_LookRightCall            0x483EEE
// The 1.0 "cam->FOV = 70.0f" NOP (0x47FB22) has no counterpart in the Steam
// driving cameras: translated it lands inside an instruction of an unrelated
// camera mode, so it is not applied on Steam.
#define VCS_FovStore                 0
#define VCS_TurretUpDownCall         VCS_TBD_TurretUpDownCall
#define VCS_TurretLeftRightCall      VCS_TBD_TurretLeftRightCall
#define VCS_TurretLeftRightCall2     0x5863E8
// drive-by: base = 1.0 site 0x5C9877 / 0x5C92B0 / 0x5C9607 translated; the
// other addresses of each block keep their 1.0 distance from the base.
#define VCS_DriveByCarDelta          VCS_TBD_DriveByDelta
#define VCS_DriveByBikeDelta         VCS_TBD_DriveByDelta
#define VCS_DriveByBoatDelta         VCS_TBD_DriveByDelta

inline bool IsVCSteam(void) { return gtaversion == VC_STEAM; }

// Pick the 1.0 or the Steam address for Vice City.
inline addr VCA(addr vc10, addr vcSteam) { return IsVCSteam() ? vcSteam : vc10; }

// Startup checks and the log written next to the plugin on the Steam build.
bool SteamVC_Verify(void);
void SteamVC_Log(const char* fmt, ...);
