// GTA Vice City Steam executable support: startup verification and log.
//
// Before any hook is installed on the Steam build, every translated address is
// checked against the running game:
//   - functions must be the target of at least one call/jmp in the game code,
//   - globals must be referenced by at least one instruction,
//   - hooked call sites must hold a call (E8), and call sites that call the same
//     function on 1.0 must call the same function here,
//   - patched code must hold the expected instruction bytes.
// A failed required check disables the plugin (nothing is patched); a failed
// optional check only switches the feature that needs it off. The results are
// written to III.VC.SA.ModernCarCam.log next to the plugin.
#include "common.h"
#include "MemoryMgr.h"
#include "SteamVC.h"
#include "ModernCarCam.h"
#include <stdio.h>
#include <stdarg.h>

extern HMODULE dllModule;

static FILE* OpenLog(void)
{
	static bool truncated = false;
	char path[MAX_PATH];
	if (!GetModuleFileNameA(dllModule, path, MAX_PATH))
		return nullptr;
	char* dot = strrchr(path, '.');
	if (!dot)
		return nullptr;
	strcpy(dot, ".log");
	FILE* f = fopen(path, truncated ? "a" : "w");
	truncated = true;
	return f;
}

void SteamVC_Log(const char* fmt, ...)
{
	FILE* f = OpenLog();
	if (!f)
		return;
	va_list va;
	va_start(va, fmt);
	vfprintf(f, fmt, va);
	va_end(va);
	fputc('\n', f);
	fclose(f);
}

namespace {

struct CodeRange { const uint8* start; uint32 size; };

CodeRange GetText(void)
{
	CodeRange r = { nullptr, 0 };
	HMODULE module = GetModuleHandle(nullptr);
	const auto dos = (IMAGE_DOS_HEADER*)module;
	const auto nt = (IMAGE_NT_HEADERS*)((addr)module + dos->e_lfanew);
	const auto s = IMAGE_FIRST_SECTION(nt);
	for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
		if (memcmp(s[i].Name, ".text", 5) == 0) {
			r.start = (const uint8*)module + s[i].VirtualAddress;
			r.size = s[i].Misc.VirtualSize;
		}
	return r;
}

struct Check {
	const char* name;
	addr address;
	bool function;   // true: count call/jmp refs, false: count imm32 refs
	bool required;
	bool* feature;   // optional checks switch this off when they fail
	int refs;
};

bool IsCall(addr a) { return *(const uint8*)a == 0xE8; }
addr CallTarget(addr a) { return a + 5 + *(const int32*)(a + 1); }

bool g_failedRequired = false;

void Result(const char* what, addr a, bool ok, bool required, bool* feature)
{
	SteamVC_Log("  %-34s %06X  %s%s", what, a, ok ? "ok" : "FAILED",
		ok ? "" : (required ? "  (required: plugin disabled)" : "  (optional: feature switched off)"));
	if (!ok) {
		if (required)
			g_failedRequired = true;
		else if (feature)
			*feature = false;
	}
}

} // namespace

// Addresses of the drive-by blocks, filled by the DllMain for 1.0 or Steam.
extern addr driveByCar, driveByBike, driveByBoat;

bool SteamVC_Verify(void)
{
	SteamVC_Log("III.VC.SA.ModernCarCam - GTA Vice City Steam build detected");

	const CodeRange text = GetText();
	if (!text.start) {
		SteamVC_Log("  no .text section found: plugin disabled");
		return false;
	}

	// An address of 0 is "not resolved for Steam".
	Check checks[] = {
		{ "TheCamera",                  VCS_TheCamera,               false, true,  nullptr },
		{ "RwCamera",                   VCS_RwCamera,                false, true,  nullptr },
		{ "CCamera::m_bUseMouse3rdPerson", VCS_m_bUseMouse3rdPerson, false, true,  nullptr },
		{ "DMAudio",                    VCS_DMAudio,                 false, true,  nullptr },
		{ "CWorld::ms_testSpherePoint", VCS_ms_testSpherePoint,      false, true,  nullptr },
		{ "CWorld::pIgnoreEntity",      VCS_pIgnoreEntity,           false, true,  nullptr },
		{ "CModelInfo::ms_modelInfoPtrs", VCS_ms_modelInfoPtrs,      false, true,  nullptr },
		{ "CVehicle::m_bDisableMouseSteering", VCS_m_bDisableMouseSteering, false, true, nullptr },
		{ "CTimer::m_snTimeInMilliseconds", VCS_m_snTimeInMilliseconds, false, true, nullptr },
		{ "CTimer::ms_fTimeStep",       VCS_ms_fTimeStep,            false, true,  nullptr },
		{ "CPad::Pads",                 VCS_Pads,                    false, true,  nullptr },
		{ "CPad::NewMouseControllerState", VCS_NewMouseControllerState, false, true, nullptr },
		{ "CDraw::ms_fAspectRatio",     VCS_ms_fAspectRatio,         false, true,  nullptr },
		{ "CCamera::m_fMouseAccelHorzntl", VCS_m_fMouseAccelHorzntl, false, true,  nullptr },
		{ "bool A10AF7",                VCS_bool_A10AF7,             false, true,  nullptr },
		{ "CWorld::ProcessLineOfSight", VCS_ProcessLineOfSight,      true,  true,  nullptr },
		{ "CWorld::TestSphereAgainstWorld", VCS_TestSphereAgainstWorld, true, true, nullptr },
		{ "CWorld::FindGroundZFor3DCoord", VCS_FindGroundZFor3DCoord, true, true,  nullptr },
		{ "CWorld::FindRoofZFor3DCoord", VCS_FindRoofZFor3DCoord,    true,  true,  nullptr },
		{ "CWorld::ProcessVerticalLine", VCS_ProcessVerticalLine,    true,  true,  nullptr },
		{ "CWorld::GetIsLineOfSightClear", VCS_GetIsLineOfSightClear, true, true,  nullptr },
		{ "CWaterLevel::GetWaterLevelNoWaves", VCS_GetWaterLevelNoWaves, true, true, nullptr },
		{ "RwCameraSetNearClipPlane",   VCS_RwCameraSetNearClipPlane, true, true,  nullptr },
		{ "cDMAudio::PlayOneShot",      VCS_PlayOneShot,             true,  true,  nullptr },
		{ "CMatrix::Attach",            VCS_CMatrix_Attach,          true,  true,  nullptr },
		{ "CMatrix::UpdateRW",          VCS_CMatrix_UpdateRW,        true,  true,  nullptr },
		{ "CPad::GetLookBehindForCar",  VCS_GetLookBehindForCar,     true,  true,  nullptr },
		{ "CPad::GetLookBehindForPed",  VCS_GetLookBehindForPed,     true,  true,  nullptr },
		{ "CPad::GetLookRight",         VCS_GetLookRight,            true,  true,  nullptr },
		{ "CPad::GetLookLeft",          VCS_GetLookLeft,             true,  true,  nullptr },
		{ "CPad::GetCarGunLeftRight",   VCS_GetCarGunLeftRight,      true,  true,  nullptr },
		{ "CPad::GetCarGunUpDown",      VCS_GetCarGunUpDown,         true,  true,  nullptr },
		{ "CPad::GetCarGunFired",       VCS_GetCarGunFired,          true,  true,  nullptr },
		{ "CPad::GetSteeringUpDown",    VCS_GetSteeringUpDown,       true,  true,  nullptr },
		{ "CPad::GetSteeringLeftRight", VCS_GetSteeringLeftRight,    true,  true,  nullptr },
		{ "CCam::WellBufferMe",         VCS_WellBufferMe,            true,  true,  nullptr },
	};
	const int numChecks = sizeof(checks) / sizeof(checks[0]);

	// One pass over the code: count call/jmp targets and 32-bit immediates.
	for (uint32 i = 0; i + 5 <= text.size; i++) {
		const uint8* p = text.start + i;
		const uint32 imm = *(const uint32*)p;
		addr branch = 0;
		if (*p == 0xE8 || *p == 0xE9)
			branch = (addr)p + 5 + *(const int32*)(p + 1);
		for (int c = 0; c < numChecks; c++) {
			if (!checks[c].address)
				continue;
			if (checks[c].function ? (branch == checks[c].address) : (imm == checks[c].address))
				checks[c].refs++;
		}
	}

	SteamVC_Log("Addresses (references found in the game code):");
	for (int c = 0; c < numChecks; c++) {
		const bool ok = checks[c].address != 0 && checks[c].refs > 0;
		SteamVC_Log("  %-34s %06X  refs=%-4d %s%s", checks[c].name, checks[c].address, checks[c].refs,
			ok ? "ok" : "FAILED", ok ? "" : (checks[c].required ? "  (required: plugin disabled)" : ""));
		if (!ok && checks[c].required)
			g_failedRequired = true;
	}

	SteamVC_Log("Hook sites:");
	// The three driving modes of the CCam::Process switch (behind car, cam on a
	// string, behind boat): each case is "push eax / call mode / jmp end", and
	// all three jumps go to the same end of the switch.
	auto modeCall = [](addr a) {
		return *(const uint8*)(a - 1) == 0x50 && IsCall(a) && *(const uint8*)(a + 5) == 0xE9;
	};
	auto caseEnd = [](addr a) { return a + 10 + *(const int32*)(a + 6); };
	const bool fcOk = modeCall(VCS_FollowCarCall1) && modeCall(VCS_FollowCarCall2) && modeCall(VCS_FollowCarCall3) &&
		caseEnd(VCS_FollowCarCall1) == caseEnd(VCS_FollowCarCall2) &&
		caseEnd(VCS_FollowCarCall2) == caseEnd(VCS_FollowCarCall3);
	Result("behind-car mode call", VCS_FollowCarCall1, fcOk, true, nullptr);
	Result("cam-on-a-string mode call", VCS_FollowCarCall2, fcOk, true, nullptr);
	Result("behind-boat mode call", VCS_FollowCarCall3, fcOk, true, nullptr);

	// The three look calls in CCam::Process go to three different functions.
	const bool lb = IsCall(VCS_LookBehindCall), ll = IsCall(VCS_LookLeftCall), lr = IsCall(VCS_LookRightCall);
	const bool looksOk = lb && ll && lr &&
		CallTarget(VCS_LookBehindCall) != CallTarget(VCS_LookLeftCall) &&
		CallTarget(VCS_LookLeftCall) != CallTarget(VCS_LookRightCall) &&
		CallTarget(VCS_LookBehindCall) != CallTarget(VCS_LookRightCall);
	Result("CCam::LookBehind call", VCS_LookBehindCall, looksOk, true, nullptr);
	Result("CCam::LookLeft call", VCS_LookLeftCall, looksOk, true, nullptr);
	Result("CCam::LookRight call", VCS_LookRightCall, looksOk, true, nullptr);

	// The 1.0 "cam->FOV = 70.0f" NOP has no Steam counterpart (see SteamVC.h).
	if (VCS_FovStore) {
		bool fovOk = false;
		for (int i = 0; i + 4 <= 10; i++)
			if (*(const uint32*)(VCS_FovStore + i) == 0x428C0000)
				fovOk = true;
		Result("cam->FOV = 70.0f store", VCS_FovStore, fovOk, true, nullptr);
	} else
		SteamVC_Log("  %-34s %6s  not used on Steam", "cam->FOV = 70.0f store", "-");

	// Turret: the hooked calls must go to CPad::GetCarGunUpDown / LeftRight.
	if (modernTurretControl) {
		Result("turret GetCarGunUpDown call", VCS_TurretUpDownCall,
			VCS_TurretUpDownCall && IsCall(VCS_TurretUpDownCall) && CallTarget(VCS_TurretUpDownCall) == VCS_GetCarGunUpDown,
			false, &modernTurretControl);
		Result("turret GetCarGunLeftRight call", VCS_TurretLeftRightCall,
			VCS_TurretLeftRightCall && IsCall(VCS_TurretLeftRightCall) && CallTarget(VCS_TurretLeftRightCall) == VCS_GetCarGunLeftRight,
			false, &modernTurretControl);
		Result("turret GetCarGunLeftRight call 2", VCS_TurretLeftRightCall2,
			IsCall(VCS_TurretLeftRightCall2) && CallTarget(VCS_TurretLeftRightCall2) == VCS_GetCarGunLeftRight,
			false, &modernTurretControl);
	}

	// Drive-by: only patched when its block was resolved for Steam.
	if (modernDriveBy) {
		// Each block is "cmp byte [eax+Cams.LookingLeft], 0 ... cmp byte
		// [eax+Cams.LookingRight], 0" (80 B8 imm32 00) at +0x00 and +0x0E.
		const addr lookingLeft = VCS_TheCamera + 0x188 + 8, lookingRight = lookingLeft + 1;
		auto block = [&](addr b) {
			return *(const uint16*)b == 0xB880 && *(const uint32*)(b + 2) == lookingLeft &&
				*(const uint16*)(b + 0x0E) == 0xB880 && *(const uint32*)(b + 0x10) == lookingRight;
		};
		Result("drive-by car block", driveByCar, block(driveByCar), false, &modernDriveBy);
		Result("drive-by bike block", driveByBike, block(driveByBike), false, &modernDriveBy);
		Result("drive-by boat block", driveByBoat, block(driveByBoat), false, &modernDriveBy);
	}

	SteamVC_Log(g_failedRequired ? "Result: a required check failed, nothing was patched."
	                             : "Result: all required checks passed, hooks installed.");
	return !g_failedRequired;
}
