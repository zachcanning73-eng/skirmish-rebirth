#include "3dc.h"
#include "inline.h"
#include "module.h"
#include "strategy_def.h"
#include "gamedef.h"
#include "dynblock.h"
#include "bh_types.h"
#include "bh_generator.h"
#include "bh_marine.h"
#include "bh_predator.h"
#include "player.h"
#include "pldnet.h"
#include <stdio.h>

#define UseLocalAssert TRUE
#include "ourasert.h"

extern void NewOnScreenMessage(char *messagePtr);
extern void CreateAlienBot(VECTORCH *Position, int type);
extern void CreateMarineBot(VECTORCH *Position, int weapon);
extern void CreatePredoBot(VECTORCH *position, int weapon);
extern void CreateXenoborg(VECTORCH *Position, int type);
extern void CreateQueen(VECTORCH *Position, int type);
extern void CreateFaceHugger(VECTORCH *Position, int type);
extern int NumActiveBlocks;
extern int NormalFrameTime;
extern DISPLAYBLOCK *Player;
extern MODULE *ModuleFromPosition(VECTORCH *position, MODULE *startingModule);

enum
{
	WAVE_OFF,
	WAVE_WAIT,
	WAVE_SPAWN,
	WAVE_FIGHT
};

enum
{
	WUNIT_ALIEN,
	WUNIT_PREDALIEN,
	WUNIT_PRAETORIAN,
	WUNIT_FACEHUGGER,
	WUNIT_QUEEN,
	WUNIT_XENOBORG,
	WUNIT_MARINE,
	WUNIT_SMARTGUN,
	WUNIT_FLAMER,
	WUNIT_SADAR,
	WUNIT_MINIGUN,
	WUNIT_CIVSHOTGUN,
	WUNIT_PREDATOR
};

#define WAVE_START_DELAY		(3 * ONE_FIXED)
#define WAVE_CLEAR_DELAY		(5 * ONE_FIXED)
#define WAVE_SPAWN_GAP			(ONE_FIXED / 5)
#define WAVE_MIN_DIST			20000
#define WAVE_HARD_MIN_DIST		6000
#define WAVE_CAST_RANGE			2000
#define WAVE_PRED_MIN			10000
#define WAVE_PRED_MAX			15000
#define WAVE_MAX_ABOVE			2000
#define WAVE_ENGINE_HEADROOM	80
#define WAVE_MAX_STBLOCKS		2500
#define WAVE_MAX_OBJECTS		2000
#define WAVE_MAX_PADS			512
#define WAVE_PAD_ALIEN			1
#define WAVE_PAD_WALK			2
#define WAVE_PAD_ANY			(WAVE_PAD_ALIEN | WAVE_PAD_WALK)

static int WaveState = WAVE_OFF;
static int WaveNumber = 0;
static int WaveLeftToSpawn = 0;
static int WaveSpawnTimer = 0;
static int WaveWaitTimer = 0;
static int WaveBossUsed = 0;

static VECTORCH WavePadPos[WAVE_MAX_PADS];
static unsigned char WavePadKind[WAVE_MAX_PADS];
static int WavePadCount = 0;

static void WaveAddPad(VECTORCH *pos, unsigned char kind)
{
	int i;
	if (!pos || WavePadCount >= WAVE_MAX_PADS)
		return;
	for (i = 0; i < WavePadCount; i++)
	{
		if (VectorDistance(&WavePadPos[i], pos) < 500)
		{
			WavePadKind[i] |= kind;
			return;
		}
	}
	WavePadPos[WavePadCount] = *pos;
	WavePadKind[WavePadCount] = kind;
	WavePadCount++;
}

static void WaveAddStartList(MULTIPLAYER_START *list, int count, unsigned char kind)
{
	int i;
	if (!list)
		return;
	for (i = 0; i < count; i++)
		WaveAddPad(&list[i].location, kind);
}

static void WaveCollectPads(void)
{
	WavePadCount = 0;
	/* Only multiplayer starts. Those are walkable; generator rooms, module
	   origins and far-AI aux spots are not safe for Create*Bot. */
	if (alienStartPositions && numAlienStartPos > 0 && numAlienStartPos < WAVE_MAX_PADS)
		WaveAddStartList(alienStartPositions, numAlienStartPos, WAVE_PAD_ALIEN);
	if (marineStartPositions && numMarineStartPos > 0 && numMarineStartPos < WAVE_MAX_PADS)
		WaveAddStartList(marineStartPositions, numMarineStartPos, WAVE_PAD_WALK);
	if (predatorStartPositions && numPredatorStartPos > 0 && numPredatorStartPos < WAVE_MAX_PADS)
		WaveAddStartList(predatorStartPositions, numPredatorStartPos, WAVE_PAD_WALK);
}

static int WaveRand(int n)
{
	if (n <= 1)
		return 0;
	return (int)((unsigned int)FastRandom() % (unsigned int)n);
}

static int WaveCountLiving(void)
{
	int i;
	int n = 0;

	for (i = 0; i < NumActiveStBlocks; i++)
	{
		STRATEGYBLOCK *sb = ActiveStBlockList[i];
		if (!sb || !sb->SBname[SB_NAME_LENGTH - 1])
			continue;
		switch (sb->I_SBtype)
		{
			case I_BehaviourAlien:
			case I_BehaviourMarine:
			case I_BehaviourPredator:
			case I_BehaviourXenoborg:
			case I_BehaviourQueenAlien:
			case I_BehaviourFaceHugger:
				n++;
				break;
			default:
				break;
		}
	}
	return n;
}

static int WaveEngineFull(void)
{
	return EngineIsCrowded()
		|| NumActiveStBlocks > WAVE_MAX_STBLOCKS - WAVE_ENGINE_HEADROOM
		|| NumActiveBlocks > WAVE_MAX_OBJECTS - WAVE_ENGINE_HEADROOM;
}

static void WaveCastInFront(VECTORCH *out)
{
	DYNAMICSBLOCK *dyn = Player->ObStrategyBlock->DynPtr;
	*out = dyn->Position;
	out->vx += MUL_FIXED(dyn->OrientMat.mat31, WAVE_CAST_RANGE);
	out->vy += MUL_FIXED(dyn->OrientMat.mat32, WAVE_CAST_RANGE);
	out->vz += MUL_FIXED(dyn->OrientMat.mat33, WAVE_CAST_RANGE);
}

static void WaveCastNearPlayer(VECTORCH *out, int minDist, int maxDist)
{
	DYNAMICSBLOCK *dyn = Player->ObStrategyBlock->DynPtr;
	MODULE *hint = Player->ObStrategyBlock->containingModule;
	int tries;

	for (tries = 0; tries < 12; tries++)
	{
		EULER e = { 0, FastRandom() & 4095, 0 };
		MATRIXCH mat;
		int dist = minDist;
		if (maxDist > minDist)
			dist += WaveRand(maxDist - minDist + 1);
		CreateEulerMatrix(&e, &mat);
		TransposeMatrixCH(&mat);
		out->vx = dyn->Position.vx + MUL_FIXED(mat.mat31, dist);
		out->vy = dyn->Position.vy;
		out->vz = dyn->Position.vz + MUL_FIXED(mat.mat33, dist);
		if (ModuleFromPosition(out, hint))
			return;
	}
	WaveCastInFront(out);
}

static int WavePickStart(VECTORCH *out, int wantAlien)
{
	VECTORCH *playerPos;
	int farList[WAVE_MAX_PADS];
	int nearList[WAVE_MAX_PADS];
	int anyList[WAVE_MAX_PADS];
	int farCount = 0;
	int nearCount = 0;
	int anyCount = 0;
	int i;
	int need = wantAlien ? WAVE_PAD_ALIEN : WAVE_PAD_WALK;

	if (!WavePadCount)
		WaveCollectPads();

	playerPos = Player && Player->ObStrategyBlock && Player->ObStrategyBlock->DynPtr
		? &Player->ObStrategyBlock->DynPtr->Position : 0;

	for (i = 0; i < WavePadCount; i++)
	{
		int dist;
		if (!(WavePadKind[i] & need))
			continue;
		/* Xenoborgs and predators cannot drop from the high player starts. */
		if (!wantAlien && playerPos && WavePadPos[i].vy < playerPos->vy - WAVE_MAX_ABOVE)
			continue;
		anyList[anyCount++] = i;
		if (!playerPos)
		{
			farList[farCount++] = i;
			continue;
		}
		dist = VectorDistance(&WavePadPos[i], playerPos);
		if (dist >= WAVE_MIN_DIST)
			farList[farCount++] = i;
		else if (dist >= WAVE_HARD_MIN_DIST)
			nearList[nearCount++] = i;
	}

	if (farCount)
	{
		*out = WavePadPos[farList[WaveRand(farCount)]];
		return 1;
	}
	if (nearCount)
	{
		*out = WavePadPos[nearList[WaveRand(nearCount)]];
		return 1;
	}
	if (anyCount)
	{
		*out = WavePadPos[anyList[WaveRand(anyCount)]];
		return 1;
	}

	if (!playerPos || !Player->ObStrategyBlock->DynPtr)
		return 0;
	WaveCastInFront(out);
	return 1;
}

static int WavePickKind(int wave)
{
	int roll = WaveRand(100);

	/* Alien, predalien, praetorian, hugger, queen: marines, preds, xenoborgs. No other aliens. */
	if (AvP.PlayerType == I_Alien)
	{
		if (!WaveBossUsed && (wave % 5) == 0 && wave >= 5)
		{
			WaveBossUsed = 1;
			return WUNIT_XENOBORG;
		}
		if (wave >= 3 && roll < 12)
			return WUNIT_PREDATOR;
		if (wave >= 6 && roll < 22)
			return WUNIT_MINIGUN;
		if (wave >= 5 && roll < 32)
			return WUNIT_SADAR;
		if (wave >= 4 && roll < 44)
			return WUNIT_FLAMER;
		if (wave >= 3 && roll < 56)
			return WUNIT_SMARTGUN;
		if (roll < 80)
			return WUNIT_MARINE;
		return WUNIT_CIVSHOTGUN;
	}

	if (!WaveBossUsed && (wave % 5) == 0 && wave >= 5)
	{
		WaveBossUsed = 1;
		return WUNIT_XENOBORG;
	}
	if (AvP.PlayerType == I_Marine && wave >= 3 && roll < 12)
		return WUNIT_PREDATOR;
	if (wave >= 2 && roll < 24)
		return WUNIT_FACEHUGGER;
	if (wave >= 6 && roll < 36)
		return WUNIT_PRAETORIAN;
	if (wave >= 3 && roll < 54)
		return WUNIT_PREDALIEN;
	return WUNIT_ALIEN;
}

static int WaveSpawnOne(void)
{
	VECTORCH pos;
	int kind;
	int alienPad;

	if (WaveEngineFull())
		return 0;
	if (!Player || !Player->ObStrategyBlock || !Player->ObStrategyBlock->DynPtr)
		return 0;

	kind = WavePickKind(WaveNumber);
	alienPad = (kind == WUNIT_ALIEN || kind == WUNIT_PREDALIEN || kind == WUNIT_PRAETORIAN
		|| kind == WUNIT_FACEHUGGER);

	if (kind == WUNIT_XENOBORG)
	{
		WaveCastInFront(&pos);
		CreateXenoborg(&pos, 0);
		return 1;
	}
	if (kind == WUNIT_PREDATOR)
	{
		WaveCastNearPlayer(&pos, WAVE_PRED_MIN, WAVE_PRED_MAX);
		CreatePredoBot(&pos, 1);
		return 1;
	}

	if (!WavePickStart(&pos, alienPad))
		return 0;

	switch (kind)
	{
		case WUNIT_PREDALIEN: CreateAlienBot(&pos, 1); break;
		case WUNIT_PRAETORIAN: CreateAlienBot(&pos, 2); break;
		case WUNIT_FACEHUGGER: CreateFaceHugger(&pos, 0); break;
		case WUNIT_XENOBORG: CreateXenoborg(&pos, 0); break;
		case WUNIT_MARINE: CreateMarineBot(&pos, MNPCW_PulseRifle); break;
		case WUNIT_SMARTGUN: CreateMarineBot(&pos, MNPCW_Smartgun); break;
		case WUNIT_FLAMER: CreateMarineBot(&pos, MNPCW_Flamethrower); break;
		case WUNIT_SADAR: CreateMarineBot(&pos, MNPCW_SADAR); break;
		case WUNIT_MINIGUN: CreateMarineBot(&pos, MNPCW_Minigun); break;
		case WUNIT_CIVSHOTGUN: CreateMarineBot(&pos, MNPCW_MShotgun); break;
		case WUNIT_PREDATOR: CreatePredoBot(&pos, 1); break;
		default: CreateAlienBot(&pos, 0); break;
	}
	return 1;
}

static int WaveSize(int wave)
{
	int n = 4 + (wave - 1) * 3;
	if (n < 4)
		n = 4;
	return n;
}

void InitSkirmishWaves(void)
{
	WaveState = WAVE_OFF;
	WaveNumber = 0;
	WaveLeftToSpawn = 0;
	WaveSpawnTimer = 0;
	WaveWaitTimer = 0;
	WaveBossUsed = 0;

	if (!netGameData.skirmishMode)
		return;

	/* Map generators would drip NPCs on top of waves. Waves own skirmish spawning.
	   Their positions, ceiling vents and placed aliens are still used as pads. */
	NPCHive.generatorNPCsPerMinute = 0;
	NPCHive.deltaGeneratorNPCsPerMinute = 0;
	WavePadCount = 0;
	WaveState = WAVE_WAIT;
	WaveWaitTimer = WAVE_START_DELAY;
}

void DoSkirmishWaves(void)
{
	char message[64];

	if (WaveState == WAVE_OFF || !netGameData.skirmishMode)
		return;
	if (!Player || !Player->ObStrategyBlock)
		return;

	if (WaveState == WAVE_WAIT)
	{
		WaveWaitTimer -= NormalFrameTime;
		if (WaveWaitTimer > 0)
			return;
		WaveNumber++;
		WaveBossUsed = 0;
		WaveLeftToSpawn = WaveSize(WaveNumber);
		WaveSpawnTimer = 0;
		WaveState = WAVE_SPAWN;
		sprintf(message, "WAVE %d - %d HOSTILES", WaveNumber, WaveLeftToSpawn);
		NewOnScreenMessage(message);
		return;
	}

	if (WaveState == WAVE_SPAWN)
	{
		WaveSpawnTimer -= NormalFrameTime;
		if (WaveLeftToSpawn > 0 && WaveSpawnTimer <= 0 && !WaveEngineFull())
		{
			if (WaveSpawnOne())
				WaveLeftToSpawn--;
			WaveSpawnTimer = WAVE_SPAWN_GAP;
		}
		if (WaveLeftToSpawn <= 0 || WaveEngineFull())
			WaveState = WAVE_FIGHT;
		return;
	}

	if (WaveCountLiving() > 0)
		return;

	WaveState = WAVE_WAIT;
	WaveWaitTimer = WAVE_CLEAR_DELAY;
	sprintf(message, "WAVE %d CLEARED", WaveNumber);
	NewOnScreenMessage(message);
}
