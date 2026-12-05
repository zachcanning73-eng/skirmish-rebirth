#include "3dc.h"
#include "inline.h"
#include "module.h"
#include "gamedef.h"
#include "strategy_def.h"
#include "dynblock.h"
#include "bh_types.h"
#include "view.h"
#include "io.h"
#include "kshape.h"
#include "kzsort.h"
#include "frustum.h"
#include "vision.h"
#include "lighting.h"
#include "weapons.h"
#include "sfx.h"
/* character extents data so you know where the player's eyes are */
#include "extents.h"
#include "user_profile.h"
#include "tables.h"
#define UseLocalAssert TRUE
#include "ourasert.h"
#include "pheromone.h"
#include "vdb.h"
#include "hmodel.h"
#include "sequences.h"
#include "pldghost.h"
#include "player.h"
#include "los.h"
#include "particle.h"
#include <assert.h>
#include <string.h>

/* KJL 13:59:05 04/19/97 - avpview.c
 *
 *	This is intended to be an AvP-specific streamlined version of view.c.
 */

extern void AllNewModuleHandler(void);
extern SCREENDESCRIPTORBLOCK ScreenDescriptorBlock;

DISPLAYBLOCK *OnScreenBlockList[maxobjects];
int NumOnScreenBlocks;

extern DISPLAYBLOCK *ActiveBlockList[];
extern int NumActiveBlocks;

extern NetID MultiplayerObservedPlayer;

/* Third person uses the NPC body for whichever class is playing, including
   the weapon that body was built with, and that class's stand, run and attack. */
int ThirdPersonView = 0;
int PlayerMolotovQueued = 0;
static SECTION_DATA *ThrownBottle = 0;
/* 1 queues the NPC power-up for the next live frame, 2 while it plays. */
static int XenoborgPowerUp = 0;
extern int PlayAsAndroidPlayer;
extern int AndroidBodyPick;
extern NetID AvPNetID;
extern unsigned char DebouncedKeyboardInput[];
extern unsigned char KeyboardInput[];

DISPLAYBLOCK *ThirdPersonBody = 0;
static NETGHOSTDATABLOCK ThirdPersonGhost;
static int ThirdPersonSpecies = -1;
static int ThirdPersonWeapon = -1;
static int ThirdPersonBodyPick = -1;
static int ThirdPersonHands = -1;
static int ThirdPersonFire = 0;
static int ThirdPersonLatched = 0;
static int ThirdPersonReload = 0;
static int ThirdPersonReloadLatch = 0;
static int ThirdPersonPanic = 0;
static int ThirdPersonGesture = 0;
extern int CivPanic;
extern int PlayerPanicking;
extern int CivBodyPick;
extern int MarineBodyPick;
static int ThirdPersonIdleTime = 0;
static int ThirdPersonDeathPlayed = 0;
static int ThirdPersonNpc = -1;
/* What the built hierarchy can do, decided once when it is built. */
enum
{
	TPB_None = 0,
	TPB_Marine,		/* hnpcmarine weapon bodies: every marine clip, template burns included */
	TPB_NpcWeapon,	/* civilian and android weapon bodies: marine clips minus the template-only ones */
	TPB_Creature	/* aliens, predator, queen, facehugger, xenoborg */
};
static int ThirdPersonBodyKind = TPB_None;
static int ThirdPersonElevates = 0;
extern int AndroidHandsLost;
extern SECTION *GetNamedHierarchyFromLibrary(const char *rif_name, const char *hier_name);
extern SECTION *GetHierarchyFromLibrary(const char *rif_name);

SECTION_DATA *ThirdPersonSection(char *name)
{
	if (!ThirdPersonGhost.HModelController.section_data || !name)
		return 0;
	return GetThisSectionData(ThirdPersonGhost.HModelController.section_data, name);
}

/* Same keyframe flags the marine NPCs use: 4 hides the mag, 1 breaks it
   off onto the floor, 2 puts a fresh one back in the gun. */
static void DropThirdPersonMagazine(HMODELCONTROLLER *controller, int weaponId)
{
	static int dropped = 0;
	const char *clipName = 0;
	SECTION_DATA *clip;
	extern DISPLAYBLOCK *MakeHierarchicalDebris(STRATEGYBLOCK *parent_sbPtr, SECTION_DATA *root, VECTORCH *positionPtr, MATRIXCH *orientation, int *wounds, int speed);

	if (!controller || !controller->section_data)
		return;
	if (!ThirdPersonReload)
	{
		dropped = 0;
		return;
	}

	if (PlayerNpcClass == PNPC_CivilianFlamer
		|| (PlayerNpcClass == PNPC_CivilianScavenger && weaponId == WEAPON_FLAMETHROWER))
		clipName = "flame canaster";
	else if (weaponId == WEAPON_PULSERIFLE)
		clipName = "pulse mag";
	else if (weaponId == WEAPON_FLAMETHROWER)
		clipName = "flamer mag";
	else if (weaponId == WEAPON_SMARTGUN)
		clipName = "smart mag";
	else if (weaponId == WEAPON_SADAR)
		clipName = "SADAR";
	else if (weaponId == WEAPON_GRENADELAUNCHER)
		clipName = "gren mag";
	else if (weaponId == WEAPON_MINIGUN)
		clipName = "mini mag";
	else if (weaponId == WEAPON_FRISBEE_LAUNCHER)
		clipName = "Skeeter";
	if (!clipName)
		return;

	ProveHModel(controller, ThirdPersonBody);
	clip = GetThisSectionData(controller->section_data, (char *)clipName);
	if (!clip)
		return;

	if (controller->keyframe_flags & 4)
		clip->flags |= (section_data_terminate_here | section_data_notreal);
	if ((controller->keyframe_flags & 1) && !dropped)
	{
		MakeHierarchicalDebris(NULL, clip, &clip->World_Offset, &clip->SecMat, NULL, 0);
		dropped = 1;
	}
	if (controller->keyframe_flags & 2)
		clip->flags &= ~(section_data_terminate_here | section_data_notreal);
}

LASER_BEAM_DESC PlayerXenoborgBeam[2];
int PlayerXenoborgBeamsOn = 0;
extern VECTORCH GunMuzzleDirectionInWS;

/* Both arm guns. NPC beams come out of "flash dummy A" and "flash dummy B". */
void FirePlayerXenoborgGuns(void)
{
	static const char *names[2] = { "flash dummy A", "flash dummy B" };
	VECTORCH forward;
	int i;

	PlayerXenoborgBeamsOn = 0;
	memset(PlayerXenoborgBeam, 0, sizeof(PlayerXenoborgBeam));
	if (!ThirdPersonBody || !ThirdPersonGhost.HModelController.section_data)
		return;

	ProveHModel(&ThirdPersonGhost.HModelController, ThirdPersonBody);
	forward = GunMuzzleDirectionInWS;
	if (forward.vx == 0 && forward.vy == 0 && forward.vz == 0 && Global_VDB_Ptr)
	{
		forward.vx = Global_VDB_Ptr->VDB_Mat.mat13;
		forward.vy = Global_VDB_Ptr->VDB_Mat.mat23;
		forward.vz = Global_VDB_Ptr->VDB_Mat.mat33;
	}

	for (i = 0; i < 2; i++)
	{
		SECTION_DATA *dum = ThirdPersonSection((char *)names[i]);
		LASER_BEAM_DESC *beam = &PlayerXenoborgBeam[i];
		VECTORCH origin;

		if (dum)
			origin = dum->World_Offset;
		else if (Player && Player->ObStrategyBlock && Player->ObStrategyBlock->DynPtr)
			origin = Player->ObStrategyBlock->DynPtr->Position;
		else
			continue;

		origin.vx += MUL_FIXED(forward.vx, 800);
		origin.vy += MUL_FIXED(forward.vy, 800);
		origin.vz += MUL_FIXED(forward.vz, 800);
		/* Aim the gun at the crosshair, not parallel to the camera. The camera sits above and behind the body. */
		{
			VECTORCH toAim;
			toAim.vx = PlayersTarget.Position.vx - origin.vx;
			toAim.vy = PlayersTarget.Position.vy - origin.vy;
			toAim.vz = PlayersTarget.Position.vz - origin.vz;
			if (toAim.vx || toAim.vy || toAim.vz)
			{
				Normalise(&toAim);
				forward = toAim;
			}
		}
		FindPolygonInLineOfSight(&forward, &origin, 0, ThirdPersonBody);
		if (LOS_ObjectHitPtr && LOS_ObjectHitPtr != Player && LOS_ObjectHitPtr != ThirdPersonBody)
			HandleWeaponImpact(&LOS_Point, LOS_ObjectHitPtr->ObStrategyBlock, AMMO_XENOBORG, &forward, 25 * NormalFrameTime, LOS_HModel_Section);

		beam->BeamIsOn = 1;
		beam->BeamHasHitPlayer = 0;
		beam->SourcePosition = dum ? dum->World_Offset : origin;
		if (LOS_ObjectHitPtr && LOS_ObjectHitPtr != Player && LOS_ObjectHitPtr != ThirdPersonBody)
			beam->TargetPosition = LOS_Point;
		else
		{
			beam->TargetPosition = origin;
			beam->TargetPosition.vx += forward.vx >> 1;
			beam->TargetPosition.vy += forward.vy >> 1;
			beam->TargetPosition.vz += forward.vz >> 1;
		}
	}
	PlayerXenoborgBeamsOn = 1;
}

static void PlayThirdPersonSequence(int sequence, int subSequence, int seconds, int looped, int reversed)
{
	InitHModelSequence(&ThirdPersonGhost.HModelController, sequence, subSequence, seconds);
	ThirdPersonGhost.HModelController.Looped = looped;
	ThirdPersonGhost.HModelController.Playing = 1;
	ThirdPersonGhost.HModelController.Reversed = reversed;
}

static void AndroidConsiderSection(SECTION_DATA *section, VECTORCH *entry, int *bestDist, int *bestWound)
{
	int flags;
	int wound;
	VECTORCH delta;
	int dist;

	if (!section)
		return;

	flags = section->sempai ? section->sempai->flags : 0;
	wound = 0;
	if (flags & (section_flag_left_hand | section_flag_left_arm))
		wound = section_flag_left_hand;
	else if (flags & (section_flag_right_hand | section_flag_right_arm))
		wound = section_flag_right_hand;

	if (section->Shape)
	{
		delta.vx = section->World_Offset.vx - entry->vx;
		delta.vy = section->World_Offset.vy - entry->vy;
		delta.vz = section->World_Offset.vz - entry->vz;
		if (delta.vx < 0)
			delta.vx = -delta.vx;
		if (delta.vy < 0)
			delta.vy = -delta.vy;
		if (delta.vz < 0)
			delta.vz = -delta.vz;
		dist = delta.vx + delta.vy + delta.vz;
		if (dist < *bestDist)
		{
			*bestDist = dist;
			*bestWound = wound;
		}
	}

	AndroidConsiderSection(section->First_Child, entry, bestDist, bestWound);
	AndroidConsiderSection(section->Next_Sibling, entry, bestDist, bestWound);
}

/* Which hand the shot actually landed on, using the third-person body.
   0 means the nearest part was not a hand. */
int AndroidWoundFromHit(VECTORCH *incomingLocal)
{
	DYNAMICSBLOCK *dynPtr;
	VECTORCH entry;
	VECTORCH worldEntry;
	int bestDist;
	int bestWound;
	int scale;

	if (!incomingLocal || !Player || !Player->ObStrategyBlock || !Player->ObStrategyBlock->DynPtr)
		return 0;
	if (!ThirdPersonGhost.HModelController.section_data)
		return 0;

	scale = incomingLocal->vx;
	if (scale < 0)
		scale = -scale;
	if (incomingLocal->vy < 0)
		scale -= incomingLocal->vy;
	else
		scale += incomingLocal->vy;
	if (incomingLocal->vz < 0)
		scale -= incomingLocal->vz;
	else
		scale += incomingLocal->vz;
	if (scale < 1000)
		return 0;

	/* The bullet enters on the face opposite its travel. */
	dynPtr = Player->ObStrategyBlock->DynPtr;
	entry.vx = -(incomingLocal->vx * 700) / 65536;
	entry.vy = -(incomingLocal->vy * 700) / 65536;
	entry.vz = -(incomingLocal->vz * 700) / 65536;
	worldEntry = entry;
	RotateVector(&worldEntry, &dynPtr->OrientMat);
	worldEntry.vx += dynPtr->Position.vx;
	worldEntry.vy += dynPtr->Position.vy;
	worldEntry.vz += dynPtr->Position.vz;

	bestDist = 6000;
	bestWound = 0;
	AndroidConsiderSection(ThirdPersonGhost.HModelController.section_data, &worldEntry, &bestDist, &bestWound);
	return bestWound;
}

static int GoreSectionGone(SECTION_DATA *section)
{
	if (!section)
		return 1;
	if (section->flags & (section_data_notreal | section_data_terminate_here))
		return 1;
	return 0;
}

static void CollectGoreSection(SECTION_DATA *section, int want, SECTION_DATA **best, int *count)
{
	int flags;

	if (!section)
		return;
	flags = section->sempai ? section->sempai->flags : 0;
	if (section->Shape && !GoreSectionGone(section)
		&& !(flags & section_is_master_root)
		&& (flags & want))
	{
		(*count)++;
		if ((FastRandom() % *count) == 0)
			*best = section;
	}
	CollectGoreSection(section->First_Child, want, best, count);
	CollectGoreSection(section->Next_Sibling, want, best, count);
}

int AndroidArmRip = 0;
static int AndroidArmAnim = 0;

static int LowerHas(const char *name, const char *word)
{
	int i;
	int j;

	if (!name || !word || !word[0])
		return 0;
	for (i = 0; name[i]; i++)
	{
		for (j = 0; word[j]; j++)
		{
			char c = name[i + j];
			if (!c)
				return 0;
			if (c >= 'A' && c <= 'Z')
				c = (char)(c - 'A' + 'a');
			if (c != word[j])
				break;
		}
		if (!word[j])
			return 1;
	}
	return 0;
}

static int AndroidSectionMatches(SECTION_DATA *section, int wound)
{
	int flags;
	const char *name;
	int left;
	int right;

	if (!section || !section->sempai)
		return 0;
	name = section->sempai->Section_Name;
	if (LowerHas(name, "gun") || LowerHas(name, "flash") || LowerHas(name, "clip"))
		return 0;
	if (LowerHas(name, "thigh") || LowerHas(name, "shin") || LowerHas(name, "foot") || LowerHas(name, "leg"))
		return 0;
	flags = section->sempai->flags;
	left = (flags & (section_flag_left_arm | section_flag_left_hand))
		|| (LowerHas(name, "left") && (LowerHas(name, "bicep") || LowerHas(name, "forearm")
			|| LowerHas(name, "palm") || LowerHas(name, "fing") || LowerHas(name, "thumb") || LowerHas(name, "hand")));
	right = (flags & (section_flag_right_arm | section_flag_right_hand))
		|| (LowerHas(name, "right") && (LowerHas(name, "bicep") || LowerHas(name, "forearm")
			|| LowerHas(name, "palm") || LowerHas(name, "fing") || LowerHas(name, "thumb") || LowerHas(name, "hand")));
	if ((wound & section_flag_left_hand) && left && !LowerHas(name, "right"))
		return 1;
	if ((wound & section_flag_right_hand) && right && !LowerHas(name, "left"))
		return 1;
	return 0;
}

static void HideAndroidArmSections(SECTION_DATA *section, int wound)
{
	if (!section)
		return;
	if (AndroidSectionMatches(section, wound))
	{
		if (section->sempai)
			section->sempai->flags |= section_sprays_blood;
		section->flags |= (section_data_notreal | section_data_terminate_here);
		section->Shape = NULL;
	}
	HideAndroidArmSections(section->First_Child, wound);
	HideAndroidArmSections(section->Next_Sibling, wound);
}

/* The pistol special can still carry a shotgun prop. Hide whichever gun is not in the hand. */
static void HideAndroidWeaponProp(SECTION_DATA *section, int pistol)
{
	const char *name;

	if (!section)
		return;
	name = (section->sempai) ? section->sempai->Section_Name : 0;
	if (name && ((pistol && LowerHas(name, "shot")) || (!pistol && LowerHas(name, "pistol"))))
	{
		section->flags |= section_data_notreal;
		section->Shape = NULL;
	}
	HideAndroidWeaponProp(section->First_Child, pistol);
	HideAndroidWeaponProp(section->Next_Sibling, pistol);
}

static void FindAndroidArm(SECTION_DATA *section, int wound, SECTION_DATA **best, int *bestRank)
{
	int rank;
	const char *name;

	if (!section)
		return;
	if (AndroidSectionMatches(section, wound) && section->Shape && !GoreSectionGone(section))
	{
		name = section->sempai->Section_Name;
		rank = 1;
		if (LowerHas(name, "bicep"))
			rank = 3;
		else if (LowerHas(name, "forearm"))
			rank = 2;
		if (rank > *bestRank)
		{
			*bestRank = rank;
			*best = section;
		}
	}
	FindAndroidArm(section->First_Child, wound, best, bestRank);
	FindAndroidArm(section->Next_Sibling, wound, best, bestRank);
}

static void ThrowDeadLimb(HMODELCONTROLLER *controller, DISPLAYBLOCK *body, STRATEGYBLOCK *owner, SECTION_DATA *section)
{
	extern DISPLAYBLOCK *MakeHierarchicalDebris(STRATEGYBLOCK *parent_sbPtr, SECTION_DATA *root, VECTORCH *positionPtr, MATRIXCH *orientation, int *wounds, int speed);

	if (!controller || !body || !section || GoreSectionGone(section))
		return;
	ProveHModel(controller, body);
	MakeHierarchicalDebris(owner, section, &section->World_Offset, &section->SecMat, NULL, 3);
	section->flags |= (section_data_notreal | section_data_terminate_here);
}

void RipAndroidArm(int wound)
{
	SECTION_DATA *arm = 0;
	int rank = 0;

	if (!wound)
		return;
	if (ThirdPersonBody && ThirdPersonGhost.HModelController.section_data)
	{
		STRATEGYBLOCK *owner = (Player && Player->ObStrategyBlock) ? Player->ObStrategyBlock : 0;
		if (owner && owner->DynPtr)
		{
			ThirdPersonBody->ObWorld = owner->DynPtr->Position;
			ThirdPersonBody->ObMat = owner->DynPtr->OrientMat;
			ThirdPersonBody->ObEuler = owner->DynPtr->OrientEuler;
			ThirdPersonGhost.HModelController.FrameStamp = -1;
		}
		ProveHModel(&ThirdPersonGhost.HModelController, ThirdPersonBody);
		FindAndroidArm(ThirdPersonGhost.HModelController.section_data, wound, &arm, &rank);
		if (arm && owner)
		{
			int radius = 200;
			if (arm->sempai && arm->sempai->Shape && arm->sempai->Shape->shaperadius > 0)
				radius = arm->sempai->Shape->shaperadius;
			if (arm->sempai)
				arm->sempai->flags |= section_sprays_blood;
			/* Burst on the cut bone, then the whole arm drops. The one-arm mesh replaces the body afterwards. */
			MakeBloodExplosion(&arm->World_Offset, radius, &arm->World_Offset, SUPERGORE_MODE ? 500 : 100, PARTICLE_ANDROID_BLOOD);
			ThrowDeadLimb(&ThirdPersonGhost.HModelController, ThirdPersonBody, owner, arm);
			ThirdPersonBody->ObStrategyBlock = owner;
		}
	}
	AndroidArmRip = wound;
	AndroidArmAnim = 1;
}

/* Limbs come off the corpse only. Hits while you are alive leave the body where it is. */
void RipPlayerLimbsOnDeath(STRATEGYBLOCK *corpse, int bite)
{
	HMODELCONTROLLER *controller;
	DISPLAYBLOCK *body;
	STRATEGYBLOCK *owner;
	SECTION_DATA *first = 0;
	SECTION_DATA *second = 0;
	int count = 0;
	int want = section_flag_left_arm | section_flag_right_arm
		| section_flag_left_hand | section_flag_right_hand
		| section_flag_left_leg | section_flag_right_leg;

	if (corpse && corpse->SBdptr && corpse->SBdptr->HModelControlBlock)
	{
		controller = corpse->SBdptr->HModelControlBlock;
		body = corpse->SBdptr;
		owner = corpse;
	}
	else if (ThirdPersonBody && ThirdPersonGhost.HModelController.section_data && Player)
	{
		controller = &ThirdPersonGhost.HModelController;
		body = ThirdPersonBody;
		owner = Player->ObStrategyBlock;
	}
	else
		return;

	CollectGoreSection(controller->section_data, want, &first, &count);
	ThrowDeadLimb(controller, body, owner, first);
	count = 0;
	CollectGoreSection(controller->section_data, want, &second, &count);
	ThrowDeadLimb(controller, body, owner, second);
	if (bite)
	{
		SECTION_DATA *head = GetThisSectionData(controller->section_data, "head");
		ThrowDeadLimb(controller, body, owner, head);
	}
}

/* The level teardown hands every display block back to the pool, so the
   body has to be forgotten first or the next level draws into a dead block. */
void ResetThirdPersonBody(void)
{
	if (ThirdPersonGhost.HModelController.section_data)
		Dispel_HModel(&ThirdPersonGhost.HModelController);
	memset(&ThirdPersonGhost, 0, sizeof(ThirdPersonGhost));
	ThirdPersonBody = 0;
	ThirdPersonSpecies = -1;
	ThirdPersonWeapon = -1;
	ThirdPersonBodyPick = -1;
	ThirdPersonHands = -1;
	ThirdPersonNpc = -1;
	ThirdPersonBodyKind = TPB_None;
	ThirdPersonElevates = 0;
	ThirdPersonFire = 0;
	ThirdPersonLatched = 0;
	ThirdPersonReload = 0;
	ThirdPersonReloadLatch = 0;
	ThirdPersonPanic = 0;
	ThirdPersonGesture = 0;
	ThirdPersonIdleTime = 0;
	ThirdPersonDeathPlayed = 0;
	AndroidArmRip = 0;
	AndroidArmAnim = 0;
	PlayerXenoborgBeamsOn = 0;
	ThrownBottle = 0;
}

static int ThirdPersonBodyIsLive(void)
{
	int i;

	if (!ThirdPersonBody)
		return 0;
	if (ThirdPersonBody->HModelControlBlock
		&& ThirdPersonBody->HModelControlBlock != &ThirdPersonGhost.HModelController)
		return 0;
	for (i = 0; i < NumActiveBlocks; i++)
	{
		if (ActiveBlockList[i] == ThirdPersonBody)
			return 1;
	}
	return 0;
}

static int PlayThirdPersonIfExists(int sequence, int subSequence, int seconds, int looped, int reversed);

static int MarineBody(void)
{
	return AvP.PlayerType == I_Marine && PlayerNpcClass != PNPC_Xenoborg;
}

/* Weapon civilians keep the hnpc_civvie clips. Marine template deaths and
   burns are a different skeleton and pull this mesh apart. */
static int CivilianBody(void)
{
	return PlayerNpcClass == PNPC_Civilian
		|| PlayerNpcClass == PNPC_CivilianPistol
		|| PlayerNpcClass == PNPC_CivilianMolotov
		|| PlayerNpcClass == PNPC_CivilianFlamer
		|| PlayerNpcClass == PNPC_CivilianScavenger;
}

/* The scavenger carries whatever it picked up. Civilians only have
   shotgun, pistol and flamer bodies, so long guns use the shotgun one. */
static const char *ScavengerBodyName(int weapon)
{
	if (weapon == WEAPON_FLAMETHROWER)
		return "male_flamer";
	if (weapon == WEAPON_MARINE_PISTOL || weapon == WEAPON_TWO_PISTOLS || weapon == WEAPON_CUDGEL)
		return "male_pistol";
	return "male_shotgun";
}

/* NPC marines, civilians and androids all pitch the gun with an Elevation delta.
   Timer 0 is up, 32768 is level. */
static void UpdateMarineAimPose(int crouched)
{
	HMODELCONTROLLER *controller = &ThirdPersonGhost.HModelController;
	DELTA_CONTROLLER *elevation;
	int sequence = crouched ? (int)HMSQT_MarineCrouch : (int)HMSQT_MarineStand;
	int sub = crouched ? (int)MCrSS_Elevation : (int)MSSS_Elevation;
	int pitch;
	int timer;

	if (!ThirdPersonElevates)
		return;
	if (crouched && !HModelSequence_Exists(controller, sequence, sub))
	{
		sequence = (int)HMSQT_MarineStand;
		sub = (int)MSSS_Elevation;
	}
	if (!HModelSequence_Exists(controller, sequence, sub))
		return;
	elevation = Get_Delta_Sequence(controller, "Elevation");
	if (!elevation)
		elevation = Add_Delta_Sequence(controller, "Elevation", sequence, sub, 0);
	if (!elevation)
		return;
	elevation->sequence_type = sequence;
	elevation->sub_sequence = sub;
	elevation->Active = 1;
	elevation->Playing = 0;
	pitch = Global_VDB_Ptr ? Global_VDB_Ptr->VDB_Mat.mat23 : 0;
	timer = (pitch + 65536) >> 1;
	if (timer < 0)
		timer = 0;
	if (timer > 65535)
		timer = 65535;
	elevation->timer = timer;
}

static int PlayMarineHit(int crouched)
{
	int standHits[6] = {
		(int)MSSS_HitChestFront, (int)MSSS_HitChestBack, (int)MSSS_HitHeadFront,
		(int)MSSS_HitHeadBack, (int)MSSS_HitLeftArm, (int)MSSS_HitRightArm
	};
	int crouchHits[6] = {
		(int)MCrSS_HitChestFront, (int)MCrSS_HitChestBack, (int)MCrSS_HitHeadFront,
		(int)MCrSS_HitHeadBack, (int)MCrSS_HitLeftArm, (int)MCrSS_HitRightArm
	};
	int *hits = crouched ? crouchHits : standHits;
	int sequence = crouched ? (int)HMSQT_MarineCrouch : (int)HMSQT_MarineStand;
	int start = FastRandom() % 6;
	int i;
	HMODELCONTROLLER *controller = &ThirdPersonGhost.HModelController;
	DELTA_CONTROLLER *delta;

	/* Hit clips are deltas. Played as the main sequence they drop the root into the floor. */
	for (i = 0; i < 6; i++)
	{
		int sub = hits[(start + i) % 6];
		if (!HModelSequence_Exists(controller, sequence, sub))
			continue;
		delta = Get_Delta_Sequence(controller, "HitDelta");
		if (!delta)
			delta = Add_Delta_Sequence(controller, "HitDelta", sequence, sub, -1);
		if (!delta)
			return 0;
		Start_Delta_Sequence(delta, sequence, sub, -1);
		delta->Playing = 1;
		return 1;
	}
	return 0;
}

static int PlayThirdPersonIfExists(int sequence, int subSequence, int seconds, int looped, int reversed)
{
	HMODELCONTROLLER *controller = &ThirdPersonGhost.HModelController;
	if (!HModelSequence_Exists(controller, sequence, subSequence))
		return 0;
	if (controller->Sequence_Type == sequence && controller->Sub_Sequence == subSequence
		&& controller->Looped == looped && controller->Reversed == reversed)
		return 1;
	PlayThirdPersonSequence(sequence, subSequence, seconds, looped, reversed);
	return 1;
}

/* Not every NPC hierarchy has every marine clip (the civilian bodies have no
   sprint or crouch-fire, for one). Land on the nearest loop the body does have. */
static int PlayMarineFallback(int crouched, int moving, int reversed)
{
	if (crouched && PlayThirdPersonIfExists((int)HMSQT_MarineCrouch, (int)MCrSS_Standard, ONE_FIXED, 1, 0))
		return 1;
	if (moving)
	{
		if (PlayThirdPersonIfExists((int)HMSQT_MarineRun, (int)MRSS_Walk, ONE_FIXED, 1, reversed)
			|| PlayThirdPersonIfExists((int)HMSQT_MarineRun, (int)MRSS_Standard, ONE_FIXED, 1, reversed))
			return 1;
	}
	if (PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Standard, ONE_FIXED, 1, 0)
		|| PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Wait_Alert, ONE_FIXED, 1, 0)
		|| PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Fidget_A, ONE_FIXED, 1, 0)
		|| PlayThirdPersonIfExists((int)HMSQT_MarineRun, (int)MRSS_Standard, ONE_FIXED, 1, 0)
		|| PlayThirdPersonIfExists((int)HMSQT_MarineRun, (int)MRSS_Walk, ONE_FIXED, 1, 0)
		|| PlayThirdPersonIfExists((int)HMSQT_MarineCrouch, (int)MCrSS_Standard, ONE_FIXED, 1, 0))
		return 1;
	return 0;
}

static int PlayMarineClip(int sequence, int subSequence, int crouched, int moving, int reversed)
{
	if (PlayThirdPersonIfExists(sequence, subSequence, ONE_FIXED, 1, reversed))
		return 1;
	return PlayMarineFallback(crouched, moving, reversed);
}

/* The NPC panic fire: the WildFire clip nearest the aim pitch, with the NPC's
   hysteresis so it does not flicker between two angles. The clip carries the
   pitch itself, so the Elevation delta is switched off while it plays. */
static int PlayPanicWildFire(void)
{
	HMODELCONTROLLER *controller = &ThirdPersonGhost.HModelController;
	const int subs[5] = {
		(int)MSSS_WildFire_0, (int)MSSS_WildFire_22, (int)MSSS_WildFire_45,
		(int)MSSS_WildFire_67, (int)MSSS_WildFire_90
	};
	int up, flat, angle, current, ideal, i;
	int t22 = 90, t45 = 256, t67 = 512, t90 = 768;
	DELTA_CONTROLLER *elevation;

	if (!HModelSequence_Exists(controller, (int)HMSQT_MarineStand, (int)MSSS_WildFire_0))
		return 0;

	up = Global_VDB_Ptr ? -(Global_VDB_Ptr->VDB_Mat.mat23 >> 4) : 0;
	if (up > 4096)
		up = 4096;
	if (up < -4096)
		up = -4096;
	flat = SqRoot32(4096 * 4096 - up * up);
	angle = ArcTan(up, flat);
	if (angle >= 3072) angle -= 4096;
	if (angle >= 2048) angle = angle - 3072;
	if (angle > 1024) angle = 2048 - angle;

	current = -1;
	if (controller->Sequence_Type == (int)HMSQT_MarineStand)
	{
		for (i = 0; i < 5; i++)
		{
			if (controller->Sub_Sequence == subs[i])
				current = i;
		}
	}
	if (current == 4)
	{
		t22 = 70; t45 = 220; t67 = 490; t90 = 730;
	}
	else if (current == 3)
	{
		t22 = 70; t45 = 220; t67 = 490;
	}
	else if (current == 2)
	{
		t22 = 70; t45 = 220;
	}
	else if (current == 1)
		t22 = 70;

	if (angle > t90) ideal = 4;
	else if (angle > t67) ideal = 3;
	else if (angle > t45) ideal = 2;
	else if (angle > t22) ideal = 1;
	else ideal = 0;
	while (ideal > 0 && !HModelSequence_Exists(controller, (int)HMSQT_MarineStand, subs[ideal]))
		ideal--;

	elevation = Get_Delta_Sequence(controller, "Elevation");
	if (elevation)
		elevation->Active = 0;

	if (current == ideal && controller->Looped)
		return 1;
	if (current >= 0)
		InitHModelTweening(controller, ONE_FIXED >> 3, (int)HMSQT_MarineStand, subs[ideal], -1, 1);
	else
		PlayThirdPersonSequence((int)HMSQT_MarineStand, subs[ideal], -1, 1, 0);
	controller->Playing = 1;
	return 1;
}

/* Marines, civilians and androids share one setup: a valid starting loop and,
   if the weapon pitches on the NPC, an Elevation delta. */
static void FinishMarineFamilyBody(int elevates)
{
	HMODELCONTROLLER *controller = &ThirdPersonGhost.HModelController;
	DELTA_CONTROLLER *elevation;

	if (!HModelSequence_Exists(controller, controller->Sequence_Type, controller->Sub_Sequence))
	{
		if (!PlayThirdPersonIfExists((int)HMSQT_MarineRun, (int)MRSS_Standard, ONE_FIXED, 1, 0))
			PlayMarineFallback(0, 0, 0);
	}
	elevation = Get_Delta_Sequence(controller, "Elevation");
	ThirdPersonElevates = elevates
		&& HModelSequence_Exists(controller, (int)HMSQT_MarineStand, (int)MSSS_Elevation);
	if (ThirdPersonElevates && !elevation)
	{
		elevation = Add_Delta_Sequence(controller, "Elevation", (int)HMSQT_MarineStand, (int)MSSS_Elevation, 0);
		if (elevation)
			elevation->timer = 32767;
	}
	else if (!ThirdPersonElevates && elevation)
		Remove_Delta_Sequence(controller, "Elevation");
}

/* NPC reload clips. Aliens, the queen, facehugger and xenoborg have none. */
static int StartThirdPersonReload(int crouched)
{
	if (PlayerNpcClass == PNPC_Facehugger || PlayerNpcClass == PNPC_Queen
		|| PlayerNpcClass == PNPC_Predalien || PlayerNpcClass == PNPC_Praetorian
		|| PlayerNpcClass == PNPC_Xenoborg || PlayerNpcClass == PNPC_CivilianMolotov
		|| AvP.PlayerType == I_Alien)
		return 0;
	if (AvP.PlayerType == I_Predator)
	{
		if (crouched && PlayThirdPersonIfExists((int)HMSQT_PredatorCrouch, (int)PCrSS_Get_Weapon, -1, 0, 0))
			return 1;
		return PlayThirdPersonIfExists((int)HMSQT_PredatorStand, (int)PSSS_Get_Weapon, -1, 0, 0);
	}
	if (PlayerPanicking && PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Panic_Reload, -1, 0, 0))
		return 1;
	if (PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Reload, -1, 0, 0))
		return 1;
	return PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Get_Weapon, -1, 0, 0);
}

static int BuildThirdPersonHierarchy(SECTION *root, int sequence, int subSequence)
{
	if (!root)
		return 0;
	Create_HModel(&ThirdPersonGhost.HModelController, root);
	if (!ThirdPersonGhost.HModelController.section_data)
		return 0;
	if (HModelSequence_Exists(&ThirdPersonGhost.HModelController, sequence, subSequence))
		PlayThirdPersonSequence(sequence, subSequence, ONE_FIXED, 1, 0);
	else if (!PlayMarineFallback(0, 0, 0))
	{
		Dispel_HModel(&ThirdPersonGhost.HModelController);
		return 0;
	}
	return 1;
}

/* The xenoborg NPC aims its head, arms and torso with these deltas. Timer 32767 is centred. */
static void AddXenoborgDeltas(void)
{
	static const struct { const char *id; int sub; int active; } deltas[] = {
		{ "HeadTilt", (int)XBSS_Head_Vertical_Delta, 1 },
		{ "HeadPan", (int)XBSS_Head_Horizontal_Delta, 0 },
		{ "LeftArmTilt", (int)XBSS_LeftArm_Vertical_Delta, 1 },
		{ "LeftArmPan", (int)XBSS_LeftArm_Horizontal_Delta, 0 },
		{ "RightArmTilt", (int)XBSS_RightArm_Vertical_Delta, 1 },
		{ "RightArmPan", (int)XBSS_RightArm_Horizontal_Delta, 0 },
		{ "TorsoTwist", (int)XBSS_Torso_Delta, 0 },
	};
	HMODELCONTROLLER *controller = &ThirdPersonGhost.HModelController;
	int i;

	for (i = 0; i < (int)(sizeof(deltas) / sizeof(deltas[0])); i++)
	{
		DELTA_CONTROLLER *delta;
		if (!HModelSequence_Exists(controller, (int)HMSQT_Xenoborg, deltas[i].sub))
			continue;
		delta = Add_Delta_Sequence(controller, (char *)deltas[i].id, (int)HMSQT_Xenoborg, deltas[i].sub, 0);
		if (!delta)
			continue;
		delta->timer = 32767;
		delta->Active = deltas[i].active;
		delta->Playing = 0;
	}
}

/* Head and both guns follow the camera pitch, the way the NPC tracks a target. */
static void UpdateXenoborgAimPose(void)
{
	static const char *tilts[3] = { "HeadTilt", "LeftArmTilt", "RightArmTilt" };
	HMODELCONTROLLER *controller = &ThirdPersonGhost.HModelController;
	int pitch = Global_VDB_Ptr ? Global_VDB_Ptr->VDB_Mat.mat23 : 0;
	int timer = (pitch + 65536) >> 1;
	int i;

	if (timer < 0)
		timer = 0;
	if (timer > 65535)
		timer = 65535;
	for (i = 0; i < 3; i++)
	{
		DELTA_CONTROLLER *delta = Get_Delta_Sequence(controller, (char *)tilts[i]);
		if (!delta)
			continue;
		delta->Active = 1;
		delta->Playing = 0;
		delta->timer = timer;
	}
}

static void EnsureThirdPersonBody(PLAYER_STATUS *playerStatusPtr)
{
	int weapon;
	int pick;
	int built;

	if (!Player || !playerStatusPtr)
		return;
	if (ThirdPersonBody && !ThirdPersonBodyIsLive())
		ResetThirdPersonBody();

	if (CivilianBody() && CivBodyPick <= 0)
	{
		extern void ChooseCivAppearance(void);
		ChooseCivAppearance();
	}
	if (AvP.PlayerType == I_Marine
		&& !PlayAsAndroidPlayer
		&& PlayerNpcClass != PNPC_Xenoborg
		&& !CivilianBody()
		&& MarineBodyPick <= 0)
	{
		extern void ChooseMarineAppearance(void);
		ChooseMarineAppearance();
	}

	weapon = playerStatusPtr->WeaponSlot[playerStatusPtr->SelectedWeaponSlot].WeaponIDNumber;
	if (AvP.PlayerType == I_Alien
		|| (PlayerNpcClass >= PNPC_Predalien && PlayerNpcClass != PNPC_CivilianScavenger))
		weapon = 0;
	else if (PlayAsAndroidPlayer
		&& weapon != WEAPON_MARINE_PISTOL
		&& weapon != WEAPON_TWO_PISTOLS)
		weapon = WEAPON_AUTOSHOTGUN;
	if (PlayAsAndroidPlayer)
		pick = AndroidBodyPick;
	else if (CivilianBody())
		pick = CivBodyPick;
	else if (AvP.PlayerType == I_Marine && !PlayAsAndroidPlayer && PlayerNpcClass != PNPC_Xenoborg)
		pick = MarineBodyPick;
	else
		pick = 0;

	if (ThirdPersonBody && ThirdPersonGhost.HModelController.section_data
		&& ThirdPersonSpecies == (int)AvP.PlayerType
		&& ThirdPersonWeapon == weapon
		&& ThirdPersonBodyPick == pick
		&& ThirdPersonHands == AndroidHandsLost
		&& ThirdPersonNpc == PlayerNpcClass)
		return;

	if (ThirdPersonGhost.HModelController.section_data)
		Dispel_HModel(&ThirdPersonGhost.HModelController);
	ThrownBottle = 0;

	memset(&ThirdPersonGhost, 0, sizeof(ThirdPersonGhost));
	ThirdPersonGhost.playerId = AvPNetID;
	built = 1;
	if (PlayerNpcClass == PNPC_Predalien)
		CreateAlienHModel(&ThirdPersonGhost, 1);
	else if (PlayerNpcClass == PNPC_Praetorian)
		CreateAlienHModel(&ThirdPersonGhost, 2);
	else if (PlayerNpcClass == PNPC_Facehugger)
		built = BuildThirdPersonHierarchy(GetHierarchyFromLibrary("hnpchugger"), (int)HMSQT_Hugger, (int)HSS_Stand);
	else if (PlayerNpcClass == PNPC_Queen)
		built = BuildThirdPersonHierarchy(GetNamedHierarchyFromLibrary("queen", "Template"), (int)HMSQT_QueenRightStanceFull, (int)QRSFSS_Standard_Hiss);
	else if (PlayerNpcClass == PNPC_Xenoborg)
		built = BuildThirdPersonHierarchy(GetNamedHierarchyFromLibrary("hnpc_xenoborg", "xenobasic"), (int)HMSQT_Xenoborg, (int)XBSS_Powered_Down_Standard);
	else if (PlayerNpcClass == PNPC_Civilian)
		built = BuildThirdPersonHierarchy(GetNamedHierarchyFromLibrary("hnpc_civvie", "male_shotgun"), (int)HMSQT_MarineStand, (int)MSSS_Standard);
	else if (PlayerNpcClass == PNPC_CivilianPistol)
		built = BuildThirdPersonHierarchy(GetNamedHierarchyFromLibrary("hnpc_civvie", "male_pistol"), (int)HMSQT_MarineStand, (int)MSSS_Standard);
	else if (PlayerNpcClass == PNPC_CivilianMolotov)
		built = BuildThirdPersonHierarchy(GetNamedHierarchyFromLibrary("hnpc_civvie", "male_bottle"), (int)HMSQT_MarineStand, (int)MSSS_Standard);
	else if (PlayerNpcClass == PNPC_CivilianFlamer)
		built = BuildThirdPersonHierarchy(GetNamedHierarchyFromLibrary("hnpc_civvie", "male_flamer"), (int)HMSQT_MarineStand, (int)MSSS_Standard);
	else if (PlayerNpcClass == PNPC_CivilianScavenger)
		built = BuildThirdPersonHierarchy(GetNamedHierarchyFromLibrary("hnpc_civvie", ScavengerBodyName(weapon)), (int)HMSQT_MarineStand, (int)MSSS_Standard);
	else if (AvP.PlayerType == I_Predator)
		CreatePredatorHModel(&ThirdPersonGhost, weapon);
	else if (AvP.PlayerType == I_Alien)
		CreateAlienHModel(&ThirdPersonGhost, 0);
	else
		CreateMarineHModel(&ThirdPersonGhost, weapon);
	if (!built || !ThirdPersonGhost.HModelController.section_data)
	{
		ThirdPersonBodyKind = TPB_None;
		ThirdPersonElevates = 0;
		if (ThirdPersonBody)
		{
			ThirdPersonBody->HModelControlBlock = NULL;
			ThirdPersonBody->ObFlags |= ObFlag_NotVis;
		}
		return;
	}

	if (MarineBody())
	{
		ThirdPersonBodyKind = (CivilianBody() || PlayAsAndroidPlayer) ? TPB_NpcWeapon : TPB_Marine;
		/* Same as the NPC weapon table: the bottle is the only one of these that does not pitch. */
		FinishMarineFamilyBody(PlayerNpcClass != PNPC_CivilianMolotov);
	}
	else
	{
		ThirdPersonBodyKind = TPB_Creature;
		ThirdPersonElevates = 0;
	}
	if (PlayerNpcClass == PNPC_Xenoborg)
		AddXenoborgDeltas();

	if (CivilianBody() && CivBodyPick > 0)
	{
		extern void ApplyCivilianAppearance(HMODELCONTROLLER *controller, int pick);
		ApplyCivilianAppearance(&ThirdPersonGhost.HModelController, CivBodyPick);
	}
	if (!CivilianBody() && AvP.PlayerType == I_Marine && !PlayAsAndroidPlayer && PlayerNpcClass != PNPC_Xenoborg && MarineBodyPick > 0)
	{
		extern void ApplyMarineAppearance(HMODELCONTROLLER *controller, int pick);
		ApplyMarineAppearance(&ThirdPersonGhost.HModelController, MarineBodyPick);
	}

	if (!ThirdPersonBody)
	{
		ThirdPersonBody = CreateActiveObject();
		if (!ThirdPersonBody)
			return;
	}

	ThirdPersonBody->HModelControlBlock = &ThirdPersonGhost.HModelController;
	ThirdPersonBody->ObMyModule = NULL;
	ThirdPersonBody->ObStrategyBlock = NULL;
	ThirdPersonBody->ObRadius = 2000;
	ThirdPersonBody->ObShape = Player->ObShape;
	ThirdPersonSpecies = (int)AvP.PlayerType;
	ThirdPersonWeapon = weapon;
	ThirdPersonBodyPick = pick;
	ThirdPersonHands = AndroidHandsLost;
	ThirdPersonNpc = PlayerNpcClass;
	if (PlayerNpcClass == PNPC_Queen)
		ThirdPersonBody->ObRadius = 14000;
	else if (PlayerNpcClass == PNPC_Xenoborg)
		ThirdPersonBody->ObRadius = 5000;
	else if (PlayerNpcClass == PNPC_Facehugger)
		ThirdPersonBody->ObRadius = 600;
	ThirdPersonFire = 0;
	ThirdPersonPanic = 0;
	ThirdPersonGesture = 0;
	ThirdPersonIdleTime = 0;
	XenoborgPowerUp = 1;
	ThirdPersonBody->ObWorld = Player->ObStrategyBlock->DynPtr->Position;
	ThirdPersonBody->ObMat = Player->ObMat;
	ThirdPersonBody->ObEuler = Player->ObEuler;
	ProveHModel(&ThirdPersonGhost.HModelController, ThirdPersonBody);
}

/* Same release the NPC bottle civilian uses: the bottle section is copied
   into a molotov, and the body's facing supplies the throw. */
static void ThrowPlayerMolotov(void)
{
	SECTION_DATA *bottle;
	MATRIXCH *orient;
	extern DISPLAYBLOCK *SpawnMolotovCocktail(SECTION_DATA *root, MATRIXCH *master_orient);

	if (!ThirdPersonBody || !ThirdPersonGhost.HModelController.section_data)
		return;
	ProveHModel(&ThirdPersonGhost.HModelController, ThirdPersonBody);
	bottle = GetThisSectionData(ThirdPersonGhost.HModelController.section_data, "bottle");
	if (!bottle || !Player || !Player->ObStrategyBlock || !Player->ObStrategyBlock->DynPtr)
		return;
	orient = &Player->ObStrategyBlock->DynPtr->OrientMat;
	SpawnMolotovCocktail(bottle, orient);
	ThrownBottle = bottle;
	PlayerMolotovQueued = 0;
}

/* Splicing the bottle into the molotov cuts it off the body for good.
   NPCs turn unarmed after one throw; the player gets the bottle back. */
static void RestoreThrownBottle(void)
{
	if (!ThrownBottle)
		return;
	ThrownBottle->flags &= ~(section_data_terminate_here | section_data_notreal);
	ThrownBottle = 0;
}

static void UpdateThirdPersonBody(PLAYER_STATUS *playerStatusPtr)
{
	DYNAMICSBLOCK *dynPtr;
	PLAYER_WEAPON_DATA *weaponPtr;
	HMODELCONTROLLER *controller;
	int firing;
	int secondary;
	int shotgun;
	int speed;
	int backwards;
	int moving;
	int crouched;
	int airborne;
	int npcBody;

	EnsureThirdPersonBody(playerStatusPtr);
	if (!ThirdPersonBody || !ThirdPersonGhost.HModelController.section_data)
		return;
	npcBody = (ThirdPersonBodyKind == TPB_NpcWeapon);
	if (ThrownBottle && !(ThirdPersonView && ThirdPersonFire))
		RestoreThrownBottle();
	if (PlayAsAndroidPlayer && AndroidHandsLost)
		HideAndroidArmSections(ThirdPersonGhost.HModelController.section_data, AndroidHandsLost);
	if (PlayAsAndroidPlayer && playerStatusPtr->SelectedWeaponSlot < MAX_NO_OF_WEAPON_SLOTS)
	{
		int id = playerStatusPtr->WeaponSlot[playerStatusPtr->SelectedWeaponSlot].WeaponIDNumber;
		int pistol = (id == WEAPON_MARINE_PISTOL || id == WEAPON_TWO_PISTOLS);
		HideAndroidWeaponProp(ThirdPersonGhost.HModelController.section_data, pistol);
	}
	if (PlayAsAndroidPlayer && Player && Player->ObStrategyBlock)
		ThirdPersonBody->ObStrategyBlock = Player->ObStrategyBlock;

	dynPtr = Player->ObStrategyBlock->DynPtr;
	ThirdPersonBody->ObWorld = dynPtr->Position;
	ThirdPersonBody->ObMat = dynPtr->OrientMat;
	ThirdPersonBody->ObEuler = dynPtr->OrientEuler;
	if (Player->ObShape)
		ThirdPersonBody->ObShape = Player->ObShape;

	if (!playerStatusPtr->IsAlive)
	{
		/* The local corpse is created invisible so a first-person camera
		   is not stuck inside it. In third person that just makes the body vanish.
		   The xenoborg's corpse is built on a marine skeleton, so it stays hidden
		   and the xenoborg body plays its own death. */
		XenoborgPowerUp = 1;
		if (PlayerNpcClass == PNPC_Xenoborg && playerStatusPtr->MyCorpse && playerStatusPtr->MyCorpse->SBdptr)
			playerStatusPtr->MyCorpse->SBdptr->ObFlags |= ObFlag_NotVis;
		else if (playerStatusPtr->MyCorpse && playerStatusPtr->MyCorpse->SBdptr)
		{
			ThirdPersonBody->ObFlags |= ObFlag_NotVis;
			playerStatusPtr->MyCorpse->SBdptr->ObFlags &= ~ObFlag_NotVis;
			return;
		}
		if (ThirdPersonView)
		{
			ThirdPersonBody->ObFlags &= ~ObFlag_NotVis;
			if (!ThirdPersonDeathPlayed)
			{
				int crouched = (playerStatusPtr->ShapeState != PMph_Standing);
				int npcBody = (ThirdPersonBodyKind == TPB_NpcWeapon);
				ThirdPersonDeathPlayed = 1;
				Remove_Delta_Sequence(&ThirdPersonGhost.HModelController, "HitDelta");
				if (PlayerNpcClass == PNPC_Xenoborg)
				{
					if (!PlayThirdPersonIfExists((int)HMSQT_Xenoborg, (int)XBSS_Standing_Death, -1, 0, 0))
						PlayThirdPersonIfExists((int)HMSQT_Xenoborg, (int)XBSS_Die_Forwards, -1, 0, 0);
				}
				else if (AvP.PlayerType == I_Predator)
				{
					if (crouched)
						PlayThirdPersonIfExists((int)HMSQT_PredatorCrouch, (int)PCrSS_Dies_Standard, -1, 0, 0);
					else
						PlayThirdPersonIfExists((int)HMSQT_PredatorStand, (int)PSSS_Dies_Standard, -1, 0, 0);
				}
				else if (AvP.PlayerType == I_Alien)
					PlayThirdPersonIfExists((int)HMSQT_AlienStand, (int)ASSS_Dies, -1, 0, 0);
				else if (ThirdPersonBodyKind == TPB_Marine || npcBody)
				{
					if (!(crouched && !npcBody && PlayThirdPersonIfExists((int)HMSQT_MarineCrouch, (int)MCrSS_Dies_Standard, -1, 0, 0))
						&& !PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Dies_Standard, -1, 0, 0))
						PlayMarineFallback(crouched, 0, 0);
				}
			}
			return;
		}
		ThirdPersonBody->ObFlags |= ObFlag_NotVis;
		return;
	}
	ThirdPersonDeathPlayed = 0;
	if (PlayerNpcClass != PNPC_Xenoborg)
		XenoborgPowerUp = 0;
	else if (XenoborgPowerUp == 1)
	{
		XenoborgPowerUp = 0;
		if (PlayThirdPersonIfExists((int)HMSQT_Xenoborg, (int)XBSS_Power_Up, ONE_FIXED * 2, 0, 0))
		{
			XenoborgPowerUp = 2;
			ThirdPersonGesture = 0;
			Sound_Play(SID_POWERUP, "d", &dynPtr->Position);
		}
	}
	if (!ThirdPersonView)
	{
		ThirdPersonBody->ObFlags |= ObFlag_NotVis;
		if (PlayerNpcClass == PNPC_CivilianMolotov && PlayerMolotovQueued)
			ThrowPlayerMolotov();
		return;
	}
	ThirdPersonBody->ObFlags &= ~ObFlag_NotVis;
	/* Walking does not cut the power-up short, the same as the NPC standing up. */
	if (XenoborgPowerUp == 2)
	{
		if (!HModelAnimation_IsFinished(&ThirdPersonGhost.HModelController))
			return;
		XenoborgPowerUp = 0;
	}

	weaponPtr = &playerStatusPtr->WeaponSlot[playerStatusPtr->SelectedWeaponSlot];
	secondary = (weaponPtr->CurrentState == WEAPONSTATE_FIRING_SECONDARY
		|| weaponPtr->CurrentState == WEAPONSTATE_RECOIL_SECONDARY);
	firing = secondary
		|| weaponPtr->CurrentState == WEAPONSTATE_FIRING_PRIMARY
		|| weaponPtr->CurrentState == WEAPONSTATE_RECOIL_PRIMARY;
	shotgun = weaponPtr->WeaponIDNumber == WEAPON_AUTOSHOTGUN
		|| (PlayAsAndroidPlayer
			&& weaponPtr->WeaponIDNumber != WEAPON_MARINE_PISTOL
			&& weaponPtr->WeaponIDNumber != WEAPON_TWO_PISTOLS);
	controller = &ThirdPersonGhost.HModelController;
	crouched = (playerStatusPtr->ShapeState != PMph_Standing);
	UpdateMarineAimPose(crouched);
	if (PlayerNpcClass == PNPC_Xenoborg)
		UpdateXenoborgAimPose();

	{
		int reloading = (weaponPtr->CurrentState == WEAPONSTATE_RELOAD_PRIMARY
			|| weaponPtr->CurrentState == WEAPONSTATE_RELOAD_SECONDARY);
		if (firing)
		{
			ThirdPersonReload = 0;
			ThirdPersonReloadLatch = 0;
		}
		else if (reloading && !ThirdPersonReloadLatch)
		{
			ThirdPersonReloadLatch = 1;
			ThirdPersonFire = 0;
			if (StartThirdPersonReload(crouched))
				ThirdPersonReload = 1;
		}
		if (!reloading)
			ThirdPersonReloadLatch = 0;
		if (ThirdPersonReload)
		{
			DropThirdPersonMagazine(controller, weaponPtr->WeaponIDNumber);
			if (HModelAnimation_IsFinished(controller))
				ThirdPersonReload = 0;
			else
			{
				ThirdPersonLatched = firing;
				ThirdPersonGesture = 0;
				ThirdPersonIdleTime = 0;
				return;
			}
		}
	}

	/* Panicked and firing: the gun sweeps on the NPC WildFire clips for as long as the trigger is held. */
	if (PlayerPanicking && firing && !ThirdPersonReload
		&& (ThirdPersonBodyKind == TPB_Marine || npcBody)
		&& weaponPtr->WeaponIDNumber != WEAPON_CUDGEL
		&& PlayerNpcClass != PNPC_CivilianMolotov
		&& weaponPtr->PrimaryRoundsRemaining > 0
		&& PlayPanicWildFire())
	{
		CivPanic = 0;
		ThirdPersonPanic = 2;
		ThirdPersonFire = 0;
		ThirdPersonGesture = 0;
		ThirdPersonIdleTime = 0;
		ThirdPersonLatched = firing;
		return;
	}
	if (ThirdPersonPanic == 2)
		ThirdPersonPanic = 0;

	if (firing)
	{
		ThirdPersonPanic = 0;
		CivPanic = 0;
	}
	else if (CivPanic && !ThirdPersonReload && !ThirdPersonPanic
		&& (ThirdPersonBodyKind == TPB_Marine || ThirdPersonBodyKind == TPB_NpcWeapon))
	{
		/* Panicking without shooting: the NPC panic clips. WildFire waits for the trigger. */
		int sub = (FastRandom() & 1) ? (int)MSSS_Panic_Two : (int)MSSS_Panic_One;
		int started = PlayThirdPersonIfExists((int)HMSQT_MarineStand, sub, -1, 0, 0);
		if (!started)
			started = PlayThirdPersonIfExists((int)HMSQT_MarineStand,
				sub == (int)MSSS_Panic_One ? (int)MSSS_Panic_Two : (int)MSSS_Panic_One, -1, 0, 0);
		CivPanic = 0;
		if (started)
		{
			ThirdPersonPanic = 1;
			ThirdPersonFire = 0;
			ThirdPersonGesture = 0;
		}
	}
	if (ThirdPersonPanic && !firing)
	{
		if (HModelAnimation_IsFinished(controller))
			ThirdPersonPanic = 0;
		else
		{
			ThirdPersonGesture = 0;
			ThirdPersonIdleTime = 0;
			return;
		}
	}

	{
		static int pistolDrawn = 0;
		int holdingPistol = AndroidHandsLost && PlayAsAndroidPlayer
			&& weaponPtr->WeaponIDNumber == WEAPON_MARINE_PISTOL;
		if (!holdingPistol)
			pistolDrawn = 0;
		else if (!pistolDrawn)
		{
			/* The one-arm pistol stays holstered until this draw, same as the NPC. */
			pistolDrawn = 1;
			if (PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Get_Weapon, -1, 0, 0))
			{
				ThirdPersonFire = 0;
				ThirdPersonGesture = 1;
				AndroidArmAnim = 0;
				AndroidArmRip = 0;
				return;
			}
		}
	}

	if (AndroidArmAnim && PlayAsAndroidPlayer)
	{
		int sub = (AndroidHandsLost & section_flag_right_hand) ? (int)MSSS_HitRightArm : (int)MSSS_HitLeftArm;
		int started = 1;
		ThirdPersonFire = 0;
		ThirdPersonReload = 0;
		if (AndroidArmRip)
		{
			AndroidArmRip = 0;
			started = PlayThirdPersonIfExists((int)HMSQT_MarineStand, sub, -1, 0, 0);
			if (!started)
				started = PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Get_Weapon, -1, 0, 0);
			if (!started)
				AndroidArmAnim = 0;
		}
		if (AndroidArmAnim && !HModelAnimation_IsFinished(&ThirdPersonGhost.HModelController))
		{
			ThirdPersonGesture = 1;
			ThirdPersonIdleTime = 0;
			return;
		}
		AndroidArmAnim = 0;
		ThirdPersonGesture = 0;
	}

	if (firing && !ThirdPersonLatched && !AndroidArmAnim)
	{
		if (PlayerNpcClass == PNPC_Facehugger)
		{
			if (HModelSequence_Exists(controller, (int)HMSQT_Hugger, (int)HSS_Attack))
			{
				PlayThirdPersonSequence((int)HMSQT_Hugger, (int)HSS_Attack, -1, 0, 0);
				ThirdPersonFire = 1;
			}
		}
		else if (PlayerNpcClass == PNPC_Queen)
		{
			if (HModelSequence_Exists(controller, (int)HMSQT_QueenRightStanceTemplate, (int)QRSTSS_LeftSwipe))
			{
				PlayThirdPersonSequence((int)HMSQT_QueenRightStanceTemplate, (int)QRSTSS_LeftSwipe, -1, 0, 0);
				ThirdPersonFire = 1;
			}
		}
		else if (PlayerNpcClass == PNPC_Xenoborg)
		{
			/* The NPC fires its beams while it walks or stands. The arm deltas do the aiming. */
		}
		else if (AvP.PlayerType == I_Alien)
		{
			int sub = secondary ? (int)ASSS_Attack_Tail : (int)ASSS_Attack_Right_Swipe_In;
			if (HModelSequence_Exists(controller, (int)HMSQT_AlienStand, sub))
			{
				PlayThirdPersonSequence((int)HMSQT_AlienStand, sub, -1, 0, 0);
				ThirdPersonFire = 1;
			}
		}
		else if (AvP.PlayerType == I_Predator)
		{
			if (HModelSequence_Exists(controller, (int)HMSQT_PredatorStand, (int)PSSS_Attack_Primary))
			{
				PlayThirdPersonSequence((int)HMSQT_PredatorStand, (int)PSSS_Attack_Primary, -1, 0, 0);
				ThirdPersonFire = 1;
			}
		}
		else if (PlayerNpcClass == PNPC_CivilianMolotov)
		{
			if (PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Attack_Primary, -1, 0, 0))
				ThirdPersonFire = 1;
		}
		else if (npcBody && shotgun
			&& PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_PumpAction, -1, 0, 0))
		{
			ThirdPersonFire = 2;
		}
		else if (npcBody)
		{
			/* Other fire clips on these weapon bodies pull the prop into the camera. */
		}
		else if (MarineBody() && secondary && PlayThirdPersonIfExists(
			crouched ? (int)HMSQT_MarineCrouch : (int)HMSQT_MarineStand,
			crouched ? (int)MCrSS_Attack_Secondary : (int)MSSS_Attack_Secondary, -1, 0, 0))
		{
			ThirdPersonFire = 1;
		}
		else if (MarineBody() && crouched && PlayThirdPersonIfExists((int)HMSQT_MarineCrouch, (int)MCrSS_Attack_Primary, -1, 0, 0))
		{
			ThirdPersonFire = 1;
		}
		else if (MarineBody() && !shotgun
			&& (dynPtr->LinVelocity.vx > 1500 || dynPtr->LinVelocity.vx < -1500
				|| dynPtr->LinVelocity.vz > 1500 || dynPtr->LinVelocity.vz < -1500))
		{
			/* Moving fire uses the hip-fire clip below, so the walk is not replaced by a standing shot. */
		}
		else if (HModelSequence_Exists(controller, (int)HMSQT_MarineStand, (int)MSSS_Attack_Primary))
		{
			PlayThirdPersonSequence((int)HMSQT_MarineStand, (int)MSSS_Attack_Primary, -1, 0, 0);
			ThirdPersonFire = 1;
		}
		else if (shotgun && HModelSequence_Exists(controller, (int)HMSQT_MarineStand, (int)MSSS_PumpAction))
		{
			PlayThirdPersonSequence((int)HMSQT_MarineStand, (int)MSSS_PumpAction, -1, 0, 0);
			ThirdPersonFire = 2;
		}
	}
	ThirdPersonLatched = firing;

	/* NPCs release the bottle on the throw keyframe. If that clip is not
	   playing, still throw so the shot is not lost. */
	if (PlayerNpcClass == PNPC_CivilianMolotov && PlayerMolotovQueued)
	{
		int throwing = ThirdPersonFire
			&& controller->Sequence_Type == (int)HMSQT_MarineStand
			&& controller->Sub_Sequence == (int)MSSS_Attack_Primary;
		if (!throwing || controller->keyframe_flags || HModelAnimation_IsFinished(controller))
			ThrowPlayerMolotov();
	}

	if (ThirdPersonFire == 1 && HModelAnimation_IsFinished(controller))
	{
		if (shotgun && HModelSequence_Exists(controller, (int)HMSQT_MarineStand, (int)MSSS_PumpAction))
		{
			PlayThirdPersonSequence((int)HMSQT_MarineStand, (int)MSSS_PumpAction, -1, 0, 0);
			ThirdPersonFire = 2;
		}
		else
			ThirdPersonFire = 0;
	}
	else if (ThirdPersonFire == 2 && HModelAnimation_IsFinished(controller))
		ThirdPersonFire = 0;

	if (ThirdPersonFire)
	{
		ThirdPersonGesture = 0;
		ThirdPersonIdleTime = 0;
		return;
	}

	if ((ThirdPersonBodyKind == TPB_Marine || npcBody) && !ThirdPersonGesture && !firing)
	{
		static int lastHealth = -1;
		if (lastHealth >= 0 && playerStatusPtr->Health < lastHealth)
			PlayMarineHit(crouched);
		lastHealth = playerStatusPtr->Health;
	}

	speed = dynPtr->LinVelocity.vx;
	if (speed < 0)
		speed = -speed;
	if (dynPtr->LinVelocity.vz < 0)
		speed -= dynPtr->LinVelocity.vz;
	else
		speed += dynPtr->LinVelocity.vz;
	backwards = (MUL_FIXED(dynPtr->LinVelocity.vx, dynPtr->OrientMat.mat13)
		+ MUL_FIXED(dynPtr->LinVelocity.vz, dynPtr->OrientMat.mat33)) < 0;
	moving = (speed > 1500);
	crouched = (playerStatusPtr->ShapeState != PMph_Standing);
	airborne = (dynPtr->LinVelocity.vy < -4000);

	if (moving || crouched || airborne)
	{
		ThirdPersonIdleTime = 0;
		if (!(airborne && ThirdPersonGesture)
			&& !(PlayAsAndroidPlayer && controller->Sub_Sequence == (int)MSSS_Get_Weapon
				&& !HModelAnimation_IsFinished(controller)))
			ThirdPersonGesture = 0;
	}

	if (ThirdPersonGesture)
	{
		if (!HModelAnimation_IsFinished(controller))
			return;
		ThirdPersonGesture = 0;
		ThirdPersonIdleTime = 0;
	}

	if (airborne && PlayerNpcClass != PNPC_Facehugger
		&& PlayerNpcClass != PNPC_Queen && PlayerNpcClass != PNPC_Xenoborg)
	{
		if (AvP.PlayerType == I_Alien)
		{
			if (PlayThirdPersonIfExists((int)HMSQT_AlienRun, (int)ARSS_Jump, -1, 0, 0))
				ThirdPersonGesture = 1;
		}
		else if (AvP.PlayerType == I_Predator)
		{
			if (PlayThirdPersonIfExists((int)HMSQT_PredatorRun, (int)PRSS_Jump, -1, 0, 0)
				|| PlayThirdPersonIfExists((int)HMSQT_PredatorStand, (int)PSSS_Jump, -1, 0, 0))
				ThirdPersonGesture = 1;
		}
		else if (PlayThirdPersonIfExists((int)HMSQT_MarineRun, (int)MRSS_Jump, -1, 0, 0)
			|| PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Jump, -1, 0, 0))
			ThirdPersonGesture = 1;
		if (ThirdPersonGesture)
			return;
	}

	if (PlayerNpcClass == PNPC_Facehugger)
	{
		if (airborne)
		{
			if (PlayThirdPersonIfExists((int)HMSQT_Hugger, (int)HSS_Jump, -1, 0, 0))
				ThirdPersonGesture = 1;
		}
		else if (moving)
			PlayThirdPersonIfExists((int)HMSQT_Hugger, (int)HSS_Run, ONE_FIXED, 1, backwards);
		else
			PlayThirdPersonIfExists((int)HMSQT_Hugger, (int)HSS_Stand, ONE_FIXED, 1, 0);
	}
	else if (PlayerNpcClass == PNPC_Queen)
	{
		if (speed > 14000)
			PlayThirdPersonIfExists((int)HMSQT_QueenGeneral, (int)QGSS_Sprint, ONE_FIXED, 1, backwards);
		else if (moving)
			PlayThirdPersonIfExists((int)HMSQT_QueenGeneral, (int)QGSS_Walk, ONE_FIXED, 1, backwards);
		else
			PlayThirdPersonIfExists((int)HMSQT_QueenRightStanceFull, (int)QRSFSS_Standard_Hiss, ONE_FIXED, 1, 0);
	}
	else if (PlayerNpcClass == PNPC_Xenoborg)
	{
		/* Same clips and speeds as the NPC: walk, turn on the spot, stand powered up. */
		static int lastYaw = -1;
		int yaw = dynPtr->OrientEuler.EulerY & 4095;
		int turn = (lastYaw < 0) ? 0 : yaw - lastYaw;
		lastYaw = yaw;
		if (turn > 2048)
			turn -= 4096;
		if (turn < -2048)
			turn += 4096;

		if (moving)
			PlayThirdPersonIfExists((int)HMSQT_Xenoborg, (int)XBSS_Walking, ONE_FIXED << 1, 1, backwards);
		else if (turn > 4 && PlayThirdPersonIfExists((int)HMSQT_Xenoborg, (int)XBSS_Turn_Right, ONE_FIXED << 1, 1, 0))
		{
		}
		else if (turn < -4 && PlayThirdPersonIfExists((int)HMSQT_Xenoborg, (int)XBSS_Turn_Left, ONE_FIXED << 1, 1, 0))
		{
		}
		else if (!PlayThirdPersonIfExists((int)HMSQT_Xenoborg, (int)XBSS_Powered_Up_Standard, ONE_FIXED, 1, 0))
			PlayThirdPersonIfExists((int)HMSQT_Xenoborg, (int)XBSS_Powered_Down_Standard, ONE_FIXED, 1, 0);
	}
	else if (AvP.PlayerType == I_Alien)
	{
		if (crouched)
			PlayThirdPersonIfExists((int)HMSQT_AlienCrawl, (int)ACSS_Standard, ONE_FIXED, 1, backwards);
		else if (moving)
			PlayThirdPersonIfExists((int)HMSQT_AlienRun, (int)ARSS_Standard, ONE_FIXED, 1, backwards);
		else
			PlayThirdPersonIfExists((int)HMSQT_AlienStand, (int)ASSS_Standard, ONE_FIXED, 1, 0);
	}
	else if (AvP.PlayerType == I_Predator)
	{
		if (crouched)
			PlayThirdPersonIfExists((int)HMSQT_PredatorCrouch, (int)PCrSS_Standard, ONE_FIXED, 1, 0);
		else if (speed > 14000)
		{
			if (!PlayThirdPersonIfExists((int)HMSQT_PredatorRun, (int)PRSS_Standard, ONE_FIXED, 1, backwards))
				PlayThirdPersonIfExists((int)HMSQT_PredatorStand, (int)PSSS_Standard, ONE_FIXED, 1, 0);
		}
		else if (moving)
		{
			if (!PlayThirdPersonIfExists((int)HMSQT_PredatorRun, (int)PRSS_Walk, ONE_FIXED, 1, backwards))
				PlayThirdPersonIfExists((int)HMSQT_PredatorRun, (int)PRSS_Standard, ONE_FIXED, 1, backwards);
		}
		else
			PlayThirdPersonIfExists((int)HMSQT_PredatorStand, (int)PSSS_Standard, ONE_FIXED, 1, 0);
	}
	else
	{
		/* Marines, civilians and androids. Hip fire and the template burns
		   are marine-skeleton clips and pull the civilian and android meshes apart. */
		int onFire = Player->ObStrategyBlock->SBDamageBlock.IsOnFire && !npcBody;

		if (crouched)
		{
			if (!(firing && !npcBody && PlayThirdPersonIfExists((int)HMSQT_MarineCrouch, (int)MCrSS_FireFromHips, ONE_FIXED, 1, 0)))
				PlayMarineClip((int)HMSQT_MarineCrouch, (int)MCrSS_Standard, 1, 0, 0);
		}
		else if (firing && !shotgun && !npcBody
			&& PlayThirdPersonIfExists((int)HMSQT_MarineRun, (int)MRSS_Fire_From_Hips, ONE_FIXED, 1, backwards))
		{
		}
		else if (moving && onFire
			&& PlayThirdPersonIfExists((int)HMSQT_MarineRun, (int)MRSS_Tem_Run_On_Fire, ONE_FIXED, 1, backwards))
		{
		}
		else if (speed > 14000)
		{
			if (!PlayThirdPersonIfExists((int)HMSQT_MarineRun, (int)MRSS_Sprint, ONE_FIXED, 1, backwards))
				PlayMarineClip((int)HMSQT_MarineRun, (int)MRSS_Standard, 0, 1, backwards);
		}
		else if (moving)
		{
			if (!(speed < 6000 && PlayThirdPersonIfExists((int)HMSQT_MarineRun, (int)MRSS_Mooch_Alert, ONE_FIXED, 1, backwards)))
				PlayMarineFallback(0, 1, backwards);
		}
		else if (!(onFire && PlayThirdPersonIfExists((int)HMSQT_MarineStand, (int)MSSS_Tem_Burning, ONE_FIXED, 1, 0)))
			PlayMarineClip((int)HMSQT_MarineStand, (int)MSSS_Standard, 0, 0, 0);
	}

	if (moving || crouched || airborne)
		return;
	if (PlayerNpcClass == PNPC_Facehugger || PlayerNpcClass == PNPC_Queen || PlayerNpcClass == PNPC_Xenoborg)
		return;

	ThirdPersonIdleTime += NormalFrameTime;
	if (ThirdPersonIdleTime < (ONE_FIXED * 3))
		return;
	ThirdPersonIdleTime = 0;

	{
		int roll = FastRandom() % 5;
		int started = 0;
		if (AvP.PlayerType == I_Alien)
		{
			int subs[5] = { (int)ASSS_FidgetA, (int)ASSS_FidgetB, (int)ASSS_Taunt, (int)ASSS_Taunt2, (int)ASSS_Taunt3 };
			started = PlayThirdPersonIfExists((int)HMSQT_AlienStand, subs[roll], -1, 0, 0);
		}
		else if (AvP.PlayerType == I_Predator)
		{
			int subs[2] = { (int)PSSS_Taunt_One, (int)PSSS_Get_Weapon };
			started = PlayThirdPersonIfExists((int)HMSQT_PredatorStand, subs[roll & 1], -1, 0, 0);
		}
		else
		{
			/* Each civilian weapon body carries a different set, so try them all from a random start. */
			int subs[6] = {
				(int)MSSS_Fidget_A, (int)MSSS_Fidget_B, (int)MSSS_Fidget_C,
				(int)MSSS_Taunt_One, (int)MSSS_Wait_Alert, (int)MSSS_Stand_To_Fidget
			};
			int start = FastRandom() % 6;
			int i;
			for (i = 0; i < 6 && !started; i++)
				started = PlayThirdPersonIfExists((int)HMSQT_MarineStand, subs[(start + i) % 6], -1, 0, 0);
		}
		if (started)
			ThirdPersonGesture = 1;
	}
}

#if SupportMorphing
MORPHDISPLAY MorphDisplay;
#endif

#if SupportModules
SCENEMODULE **Global_ModulePtr = 0;
MODULE *Global_MotherModule;
char *ModuleCurrVisArray = 0;
char *ModulePrevVisArray = 0;
char *ModuleTempArray = 0;
char *ModuleLocalVisArray = 0;
int ModuleArraySize = 0;
#endif

/* KJL 11:12:10 06/06/97 - orientation */
MATRIXCH LToVMat;
EULER LToVMat_Euler;
MATRIXCH WToLMat = {1,};
VECTORCH LocalView;

/* KJL 11:16:37 06/06/97 - lights */
int NumLightSourcesForObject;
LIGHTBLOCK *LightSourcesForObject[MaxLightsPerObject];
int GlobalAmbience;
int LightScale = ONE_FIXED;
int DrawingAReflection;

int *Global_ShapePoints = 0;
int **Global_ShapeItems = 0;
int *Global_ShapeNormals = 0;
int *Global_ShapeVNormals = 0;
int **Global_ShapeTextures = 0;
VIEWDESCRIPTORBLOCK *Global_VDB_Ptr = 0;
DISPLAYBLOCK *Global_ODB_Ptr = 0;
SHAPEHEADER *Global_ShapeHeaderPtr = 0;
EXTRAITEMDATA *Global_EID_Ptr = 0;
int *Global_EID_IPtr = 0;

extern float CameraZoomScale;
extern int CameraZoomLevel;
bool AlienBiteAttackInProgress = false;
extern int AlienTongueOffset;
extern int AlienTeethOffset;
extern int deathFadeLevel;
extern LIGHTELEMENT LightElementStorage[];
extern int NumActiveLightElements;
extern int NumberOfLandscapePolygons;
extern char LevelName[];
int LeanScale;
EULER deathTargetOrientation = {0,0,0};

void CheckIfMirroringIsRequired(void);
static void ModifyHeadOrientation(void);
void UpdateAllFMVTextures();
void D3D_DrawBackdrop(void);
int AVPViewVolumePlaneTest(CLIPPLANEBLOCK *cpb, DISPLAYBLOCK *dblockptr, int or);

#define TILT_THRESHOLD 128

#if defined(_MSC_VER)
#define stricmp		_stricmp
#endif

void UpdateRunTimeLights(void)
{
	int numberOfObjects = NumActiveBlocks;

	while (numberOfObjects--)
	{
		DISPLAYBLOCK *dispPtr = ActiveBlockList[numberOfObjects];

		if ((dispPtr->SpecialFXFlags & SFXFLAG_ONFIRE)
		  ||((dispPtr->ObStrategyBlock) && (dispPtr->ObStrategyBlock->SBDamageBlock.IsOnFire)))
			AddLightingEffectToObject(dispPtr,LFX_OBJECTONFIRE);

		UpdateObjectLights(dispPtr);
	}

	HandleLightElementSystem();
}

void LightSourcesInRangeOfObject(DISPLAYBLOCK *dptr)
{
	DISPLAYBLOCK **aptr;
	DISPLAYBLOCK *dptr2;
	LIGHTBLOCK *lptr;
	VECTORCH llocal;
	int i, j;

	aptr = ActiveBlockList;

	NumLightSourcesForObject = 0;

	/*

	Light Sources attached to other objects

	*/

	for(i = NumActiveBlocks; i!=0 && NumLightSourcesForObject < MaxLightsPerObject; i--)
	{
		dptr2 = *aptr++;

		if (dptr2->ObNumLights)
		{
			for(j = 0; j < dptr2->ObNumLights && NumLightSourcesForObject < MaxLightsPerObject; j++)
			{
				lptr = dptr2->ObLights[j];

				if (!lptr->LightBright || !(lptr->RedScale||lptr->GreenScale||lptr->BlueScale))
				{
					 continue;
				}

				if ((CurrentVisionMode == VISION_MODE_IMAGEINTENSIFIER) && (lptr->LightFlags & LFlag_PreLitSource))
					 continue;
//				lptr->LightFlags |= LFlag_NoSpecular;

		   		if(!(dptr->ObFlags3 & ObFlag3_PreLit &&
					lptr->LightFlags & LFlag_PreLitSource))
				{
					{
						VECTORCH vertexToLight;
						int distanceToLight;

						if (DrawingAReflection)
						{
							vertexToLight.vx = (MirroringAxis - lptr->LightWorld.vx) - dptr->ObWorld.vx;
						}
						else
						{
							vertexToLight.vx = lptr->LightWorld.vx - dptr->ObWorld.vx;
						}
						vertexToLight.vy = lptr->LightWorld.vy - dptr->ObWorld.vy;
						vertexToLight.vz = lptr->LightWorld.vz - dptr->ObWorld.vz;

						distanceToLight = Approximate3dMagnitude(&vertexToLight);

						if (distanceToLight < (lptr->LightRange + dptr->ObRadius))
						{

							LightSourcesForObject[NumLightSourcesForObject] = lptr;
							NumLightSourcesForObject++;

							/* Transform the light position to local space */
							llocal = vertexToLight;

							RotateAndCopyVector(&llocal, &lptr->LocalLP, &WToLMat);
						}
					}
				}
			}
		}
	}

	{
		int i = NumActiveLightElements;
		LIGHTELEMENT *lightElementPtr = LightElementStorage;
		while (i--)
		{
			LIGHTBLOCK *lptr = &(lightElementPtr->LightBlock);
			VECTORCH vertexToLight;
			int distanceToLight;

			vertexToLight.vx = lptr->LightWorld.vx - dptr->ObWorld.vx;
			vertexToLight.vy = lptr->LightWorld.vy - dptr->ObWorld.vy;
			vertexToLight.vz = lptr->LightWorld.vz - dptr->ObWorld.vz;

			distanceToLight = Approximate3dMagnitude(&vertexToLight);

			if (distanceToLight < (lptr->LightRange + dptr->ObRadius) )
			{

				LightSourcesForObject[NumLightSourcesForObject] = lptr;
				NumLightSourcesForObject++;

				/* Transform the light position to local space */
				llocal = vertexToLight;
				RotateAndCopyVector(&llocal, &lptr->LocalLP, &WToLMat);
			}

			lightElementPtr++;
		}
	}
}

EULER HeadOrientation = {0,0,0};

static void ModifyHeadOrientation(void)
{
	PLAYER_STATUS *playerStatusPtr;

	/* get the player status block ... */
	playerStatusPtr = (PLAYER_STATUS *) (Player->ObStrategyBlock->SBdataptr);
    GLOBALASSERT(playerStatusPtr);

    if (!playerStatusPtr->IsAlive && !MultiplayerObservedPlayer)
	{
		int decay = NormalFrameTime>>6;

		HeadOrientation.EulerX &= 4095;
	   	HeadOrientation.EulerX -= decay;
		if (HeadOrientation.EulerX < 3072)
			HeadOrientation.EulerX = 3072;
	}
	else
	{
		int decay = NormalFrameTime>>8;
		if (HeadOrientation.EulerX > 2048)
		{
			if (HeadOrientation.EulerX < 4096 - TILT_THRESHOLD)
				HeadOrientation.EulerX = 4096 - TILT_THRESHOLD;

		   	HeadOrientation.EulerX += decay;
			if (HeadOrientation.EulerX > 4095)
				HeadOrientation.EulerX =0;
		}
		else
		{
			if (HeadOrientation.EulerX > TILT_THRESHOLD)
				HeadOrientation.EulerX = TILT_THRESHOLD;

		   	HeadOrientation.EulerX -= decay;
			if (HeadOrientation.EulerX < 0)
				HeadOrientation.EulerX =0;
		}

		if (HeadOrientation.EulerY > 2048)
		{
			if (HeadOrientation.EulerY < 4096 - TILT_THRESHOLD)
				HeadOrientation.EulerY = 4096 - TILT_THRESHOLD;

		   	HeadOrientation.EulerY += decay;
			if (HeadOrientation.EulerY > 4095)
				HeadOrientation.EulerY =0;
		}
		else
		{
			if (HeadOrientation.EulerY > TILT_THRESHOLD)
				HeadOrientation.EulerY = TILT_THRESHOLD;

		   	HeadOrientation.EulerY -= decay;
			if (HeadOrientation.EulerY < 0)
				HeadOrientation.EulerY =0;
		}

		if (HeadOrientation.EulerZ > 2048)
		{
			if (HeadOrientation.EulerZ < 4096 - TILT_THRESHOLD)
				HeadOrientation.EulerZ = 4096 - TILT_THRESHOLD;

		   	HeadOrientation.EulerZ += decay;
			if (HeadOrientation.EulerZ > 4095)
				HeadOrientation.EulerZ =0;
		}
		else
		{
			if (HeadOrientation.EulerZ > TILT_THRESHOLD)
				HeadOrientation.EulerZ = TILT_THRESHOLD;

		   	HeadOrientation.EulerZ -= decay;
			if (HeadOrientation.EulerZ < 0)
				HeadOrientation.EulerZ =0;
		}
	}
}

void InteriorType_Body()
{
	DISPLAYBLOCK *subjectPtr = Player;

	static int verticalSpeed = 0;
	static int zAxisTilt = 0;
	STRATEGYBLOCK *sbPtr;
	DYNAMICSBLOCK *dynPtr;

	sbPtr = subjectPtr->ObStrategyBlock;
	LOCALASSERT(sbPtr);
	dynPtr = sbPtr->DynPtr;
	LOCALASSERT(dynPtr);

	ModifyHeadOrientation();
	{
		/* eye offset */
		VECTORCH eyeOffset;
		COLLISION_EXTENTS *extentsPtr = 0;
		PLAYER_STATUS *playerStatusPtr = (PLAYER_STATUS *)(sbPtr->SBdataptr);

		switch (AvP.PlayerType)
		{
			case I_Marine:
				extentsPtr = &CollisionExtents[CE_MARINE];
				break;

			case I_Alien:
				extentsPtr = &CollisionExtents[CE_ALIEN];
				break;

			case I_Predator:
				extentsPtr = &CollisionExtents[CE_PREDATOR];
				break;
		}

		/* set player state */
		if (playerStatusPtr->ShapeState == PMph_Standing)
		{
			eyeOffset.vy = extentsPtr->StandingTop;
		}
		else
		{
			eyeOffset.vy = extentsPtr->CrouchingTop;
		}

		if (LANDOFTHEGIANTS_CHEATMODE)
		{
			eyeOffset.vy/=4; //sets player eye level to the floor level
		}
		if (!playerStatusPtr->IsAlive && !MultiplayerObservedPlayer)
		{
			eyeOffset.vy = MUL_FIXED(deathFadeLevel*4-3*ONE_FIXED, eyeOffset.vy);

			if (eyeOffset.vy > -100)
			{
				eyeOffset.vy = -100;
			}
		}

		eyeOffset.vx = 0;
		eyeOffset.vz = 0;//-extentsPtr->CollisionRadius*2;
		eyeOffset.vy += verticalSpeed/16+200;

		{
			static int thirdPersonArmed = 0;
			if (!thirdPersonArmed)
			{
				ThirdPersonView = 1;
				thirdPersonArmed = 1;
			}
			if (DebouncedKeyboardInput[KEY_F6])
				ThirdPersonView = !ThirdPersonView;
			UpdateThirdPersonBody(playerStatusPtr);
			if (ThirdPersonView && playerStatusPtr->IsAlive)
			{
				/* Home/End pull the camera in and out, Insert/Delete raise and lower it.
				   Both scale with the class's own distance so the queen and facehugger work too. */
				static int camZoom = ONE_FIXED;
				static int camLift = 0;
				int back, up;

				/* Behind and a little above the eyes, so the body and its weapon are in frame. */
				if (PlayerNpcClass == PNPC_Queen)
				{
					back = 16000;
					up = 3500;
				}
				else if (PlayerNpcClass == PNPC_Xenoborg)
				{
					back = 6500;
					up = 900;
				}
				else if (PlayerNpcClass == PNPC_Facehugger)
				{
					back = 900;
					up = 80;
				}
				else
				{
					back = 2800;
					up = 350;
				}

				if (KeyboardInput[KEY_HOME])
					camZoom -= NormalFrameTime;
				if (KeyboardInput[KEY_END])
					camZoom += NormalFrameTime;
				if (KeyboardInput[KEY_INS])
					camLift += NormalFrameTime >> 1;
				if (KeyboardInput[KEY_DEL])
					camLift -= NormalFrameTime >> 1;
				if (camZoom < ONE_FIXED / 4)
					camZoom = ONE_FIXED / 4;
				if (camZoom > ONE_FIXED * 3)
					camZoom = ONE_FIXED * 3;
				if (camLift < -(ONE_FIXED / 2))
					camLift = -(ONE_FIXED / 2);
				if (camLift > ONE_FIXED)
					camLift = ONE_FIXED;

				eyeOffset.vz -= MUL_FIXED(back, camZoom);
				eyeOffset.vy -= MUL_FIXED(up, camZoom) + MUL_FIXED(back, camLift);
			}
		}

		RotateVector(&eyeOffset, &subjectPtr->ObMat);
		AddVector(&eyeOffset, &Global_VDB_Ptr->VDB_World);
	}
	{
		EULER orientation;
		MATRIXCH matrix;

		orientation = HeadOrientation;

		orientation.EulerZ += (zAxisTilt>>8);
		orientation.EulerZ &= 4095;

		if (NAUSEA_CHEATMODE)
		{
			orientation.EulerZ = (orientation.EulerZ+GetSin((CloakingPhase/2)&4095)/256)&4095;
			orientation.EulerX = (orientation.EulerX+GetSin((CloakingPhase/2+500)&4095)/512)&4095;
			orientation.EulerY = (orientation.EulerY+GetSin((CloakingPhase/3+800)&4095)/512)&4095;
		}
		// The next test drops the matrix multiply if the orientation is close to zero
		// There is an inaccuracy problem with the Z angle at this point
		if (orientation.EulerX != 0 || orientation.EulerY != 0 ||
					(orientation.EulerZ > 1 && orientation.EulerZ <	4095))
		{
			CreateEulerMatrix(&orientation, &matrix);
			MatrixMultiply(&Global_VDB_Ptr->VDB_Mat, &matrix, &Global_VDB_Ptr->VDB_Mat);
	 	}
	}

	{
		VECTORCH relativeVelocity;

		/* get subject's total velocity */
		{
			MATRIXCH worldToLocalMatrix;

			/* make world to local matrix */
			worldToLocalMatrix = subjectPtr->ObMat;
			TransposeMatrixCH(&worldToLocalMatrix);

			relativeVelocity.vx = dynPtr->Position.vx - dynPtr->PrevPosition.vx;
			relativeVelocity.vy = dynPtr->Position.vy - dynPtr->PrevPosition.vy;
			relativeVelocity.vz = dynPtr->Position.vz - dynPtr->PrevPosition.vz;

			/* rotate into object space */
			RotateVector(&relativeVelocity, &worldToLocalMatrix);
		}
		{
			int targetingSpeed = 10*NormalFrameTime;

			/* KJL 14:08:50 09/20/96 - the targeting is FRI, but care has to be taken
			   at very low frame rates to ensure that you can't overshoot */
			if (targetingSpeed > 65536)
				targetingSpeed = 65536;

			zAxisTilt += MUL_FIXED
				(
					DIV_FIXED
					(
						MUL_FIXED(relativeVelocity.vx,LeanScale),
						NormalFrameTime
					)-zAxisTilt,
					targetingSpeed
				);

			{
				static int previousVerticalSpeed = 0;
				int difference;

				if (relativeVelocity.vy >= 0)
				{
					difference = DIV_FIXED
					(
						previousVerticalSpeed - relativeVelocity.vy,
						NormalFrameTime
					);
				}
				else difference = 0;

				if (verticalSpeed < difference)
					verticalSpeed = difference;

			 	if (verticalSpeed > 150*16)
					verticalSpeed = 150*16;

				verticalSpeed -= NormalFrameTime>>2;

				if (verticalSpeed < 0)
					verticalSpeed = 0;

				previousVerticalSpeed = relativeVelocity.vy;
			}
	 	}
	}
}

void UpdateCamera(void)
{
	PLAYER_STATUS *playerStatusPtr = (PLAYER_STATUS *) (Player->ObStrategyBlock->SBdataptr);
	int cos = GetCos(playerStatusPtr->ViewPanX); // the looking up/down value that used to be in displayblock
	int sin = GetSin(playerStatusPtr->ViewPanX);

	DISPLAYBLOCK *dptr_s = Player;

	// update the two globals
	Global_VDB_Ptr->VDB_World = dptr_s->ObWorld; // world space location
	Global_VDB_Ptr->VDB_Mat = dptr_s->ObMat;	 // local -> world orientation matrix

	// world position
/*
	sprintf(buf, "player world location - x: %d y: %d z: %d\n", Global_VDB_Ptr->VDB_World.vx, Global_VDB_Ptr->VDB_World.vy, Global_VDB_Ptr->VDB_World.vz);
	OutputDebugString(buf);

	sprintf(buf,
	"\t %d \t %d \t %d\n"
	"\t %d \t %d \t %d\n"
	"\t %d \t %d \t %d\n",
	Global_VDB_Ptr->VDB_Mat.mat11, Global_VDB_Ptr->VDB_Mat.mat12, Global_VDB_Ptr->VDB_Mat.mat13,
	Global_VDB_Ptr->VDB_Mat.mat21, Global_VDB_Ptr->VDB_Mat.mat22, Global_VDB_Ptr->VDB_Mat.mat23,
	Global_VDB_Ptr->VDB_Mat.mat31, Global_VDB_Ptr->VDB_Mat.mat32, Global_VDB_Ptr->VDB_Mat.mat33);
//	OutputDebugString(buf);
*/
	MATRIXCH mat;
	mat.mat11 = ONE_FIXED;
	mat.mat12 = 0;
	mat.mat13 = 0;
	mat.mat21 = 0;
	mat.mat22 = cos;
	mat.mat23 = -sin;
	mat.mat31 = 0;
	mat.mat32 = sin;
	mat.mat33 = cos;
	MatrixMultiply(&Global_VDB_Ptr->VDB_Mat, &mat, &Global_VDB_Ptr->VDB_Mat);

	InteriorType_Body();
}

void AVPGetInViewVolumeList(VIEWDESCRIPTORBLOCK *VDB_Ptr)
{
	DISPLAYBLOCK **activeblocksptr;
	int t;
	#if (SupportModules && SupportMultiCamModules)
	bool MVis = false;
	#endif

	/* Initialisation */
	NumOnScreenBlocks = 0;

	/* Scan the Active Blocks List */
	activeblocksptr = &ActiveBlockList[0];

	for (t = NumActiveBlocks; t!=0; t--)
	{
		DISPLAYBLOCK *dptr = *activeblocksptr++;

		if (dptr==Player)
			continue;

		MVis = TRUE;
		if (dptr->ObMyModule)
		{
			MODULE *mptr = dptr->ObMyModule;
			if (ModuleCurrVisArray[mptr->m_index] != 2)
			{
				MVis = false;
			}
			else
			{
				SHAPEHEADER *shapePtr = GetShapeData(dptr->ObShape);
				NumberOfLandscapePolygons += shapePtr->numitems;
			}
		}
		if (!(dptr->ObFlags&ObFlag_NotVis) && MVis)
		{
			MakeVector(&dptr->ObWorld, &VDB_Ptr->VDB_World, &dptr->ObView);
			RotateVector(&dptr->ObView, &VDB_Ptr->VDB_Mat);

			/* Screen Test */
			#if MIRRORING_ON
			if (MirroringActive || dptr->HModelControlBlock || dptr->SfxPtr)
			{
				OnScreenBlockList[NumOnScreenBlocks++] = dptr;
			}
			else if (ObjectWithinFrustum(dptr))
			{
				OnScreenBlockList[NumOnScreenBlocks++] = dptr;
			}
			#else
			if(dptr->SfxPtr || dptr->HModelControlBlock || ObjectWithinFrustum(dptr))
			{
				OnScreenBlockList[NumOnScreenBlocks++] = dptr;
			}
			else
			{
				if(dptr->HModelControlBlock)
				{
					DoHModelTimer(dptr->HModelControlBlock);
				}
			}
			#endif
		}
	}
}

void ReflectObject(DISPLAYBLOCK *dPtr)
{
	dPtr->ObWorld.vx = MirroringAxis - dPtr->ObWorld.vx;
	dPtr->ObMat.mat11 = -dPtr->ObMat.mat11;
	dPtr->ObMat.mat21 = -dPtr->ObMat.mat21;
	dPtr->ObMat.mat31 = -dPtr->ObMat.mat31;
}

void AvpShowViews(void)
{
	UpdateAllFMVTextures();

	/* Update attached object positions and orientations etc. */
	UpdateCamera();

	/* Prepare the View Descriptor Block for use in ShowView() */
	PrepareVDBForShowView(Global_VDB_Ptr);
	PlatformSpecificShowViewEntry(Global_VDB_Ptr, &ScreenDescriptorBlock);
	TranslationSetup();

	D3D_DrawBackdrop();

	/* Now we know where the camera is, update the modules */
	#if SupportModules
	AllNewModuleHandler();
	#endif

	#if MIRRORING_ON
	CheckIfMirroringIsRequired();
	#endif

	/* Do lights */
	UpdateRunTimeLights();

	if (AvP.PlayerType==I_Alien)
	{
		MakeLightElement(&Player->ObWorld, LIGHTELEMENT_ALIEN_TEETH);
		MakeLightElement(&Player->ObWorld, LIGHTELEMENT_ALIEN_TEETH2);
	}

	/* Find out which objects are in the View Volume */
	AVPGetInViewVolumeList(Global_VDB_Ptr);

	if (AlienBiteAttackInProgress)
	{
		CameraZoomScale += (float)NormalFrameTime / 65536.0f;
		if (CameraZoomScale > 1.0f)
		{
			AlienBiteAttackInProgress = false;
			CameraZoomScale = 1.0f;
		}
	}

	/* update players weapon */
	UpdateWeaponStateMachine();

	/* lights associated with the player may have changed */
	UpdateObjectLights(Player);

	if (NumOnScreenBlocks)
	{
	 	/* KJL 12:13:26 02/05/97 - divert rendering for AvP */
		KRenderItems(Global_VDB_Ptr);
	}

	PlatformSpecificShowViewExit(Global_VDB_Ptr, &ScreenDescriptorBlock);
}


void InitCameraValues(void)
{
	Global_VDB_Ptr = ActiveVDBList[0];

	HeadOrientation.EulerX = 0;
	HeadOrientation.EulerY = 0;
	HeadOrientation.EulerZ = 0;

	CameraZoomScale = 1.0f;
	CameraZoomLevel = 0;
}

/*

 Prepare the View Descriptor Block for use in ShowView() and others.

 If there is a display block attached to the view, update the view location
 and orientation.

*/

void PrepareVDBForShowView(VIEWDESCRIPTORBLOCK *VDB_Ptr)
{
	/* Get the View Object Matrix, transposed */
 	TransposeMatrixCH(&VDB_Ptr->VDB_Mat);

	/* Get the Matrix Euler Angles */
	MatrixToEuler(&VDB_Ptr->VDB_Mat, &VDB_Ptr->VDB_MatrixEuler);

	EULER e = VDB_Ptr->VDB_MatrixEuler;

	assert(e.EulerX == VDB_Ptr->VDB_MatrixEuler.EulerX);
	assert(e.EulerY == VDB_Ptr->VDB_MatrixEuler.EulerY);
	assert(e.EulerZ == VDB_Ptr->VDB_MatrixEuler.EulerZ);
}


/*

 This function updates the position and orientation of the lights attached
 to an object.

 It must be called after the object has completed its movements in a frame,
 prior to the call to the renderer.

*/

void UpdateObjectLights(DISPLAYBLOCK *dptr)
{
	LIGHTBLOCK *lptr;
	LIGHTBLOCK **larrayptr = &dptr->ObLights[0];

	for (int i = dptr->ObNumLights; i!=0; i--)
	{
		/* Get a light */
		lptr = *larrayptr++;

		/* Calculate the light's location */
		if (!(lptr->LightFlags & LFlag_AbsPos))
		{
			CopyVector(&dptr->ObWorld, &lptr->LightWorld);
     	}
		LOCALASSERT(lptr->LightRange!=0);
		lptr->BrightnessOverRange = DIV_FIXED(MUL_FIXED(lptr->LightBright,LightScale),lptr->LightRange);
	}
}

/*
	Initialise the Renderer
*/

void InitialiseRenderer(void)
{
	ResetThirdPersonBody();
	InitialiseObjectBlocks();
	InitialiseStrategyBlocks();

	InitialiseTxAnimBlocks();

	InitialiseLightBlocks();
	InitialiseVDBs();

	/* KJL 14:46:42 09/09/98 */
	InitialiseLightIntensityStamps();
}

#if MIRRORING_ON
void CheckIfMirroringIsRequired(void)
{
	MirroringActive = false;

	if (!stricmp(LevelName, "derelict")||!stricmp(LevelName, "Custom/Derelict"))
	{
		if (playerPherModule && playerPherModule->name)
		{
			if ((!stricmp(playerPherModule->name, "start"))
			  ||(!stricmp(playerPherModule->name, "start-en01")) )
			{
				MirroringActive = true;
				MirroringAxis = -5596*2;
			}
		}
	}

	if (!stricmp(LevelName, "E3demo") || !stricmp(LevelName, "E3demoSP")
		|| !stricmp(LevelName, "Custom/E3demo") || !stricmp(LevelName, "Custom/E3demoSP"))
	{
		if (playerPherModule && playerPherModule->name)
		{
			if ((!stricmp(playerPherModule->name, "Marine01A"))
				|| (!stricmp(playerPherModule->name, "Marine01B")) 
				|| (!stricmp(playerPherModule->name, "Marine03"))
				|| (!stricmp(playerPherModule->name, "Marine05")))
			{
				MirroringActive = true;
				MirroringAxis = -149 * 2;
			}
		}
	}
}
#endif

extern void AlienBiteAttackHasHappened(void)
{
	AlienBiteAttackInProgress = true;

	CameraZoomScale = 0.25f;
	AlienTongueOffset = ONE_FIXED;
	AlienTeethOffset = 0;
}
