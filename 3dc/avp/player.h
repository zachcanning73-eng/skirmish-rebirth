#ifndef _player_h_
#define _player_h_

extern int Observer;

enum
{
	PNPC_None = 0,
	PNPC_Android,
	PNPC_Predalien,
	PNPC_Praetorian,
	PNPC_Facehugger,
	PNPC_Queen,
	PNPC_Xenoborg,
	PNPC_Civilian,
	PNPC_CivilianPistol,
	PNPC_CivilianMolotov,
	PNPC_CivilianFlamer,
	PNPC_CivilianScavenger
};

extern int PlayerNpcClass;
void ApplySelectedSpecies(int species);
int NpcStatForPlayerClass(void);
int PlayerAlienVoiceType(void);

#endif

//save player stats at end of level to use on the next level
typedef struct player_campaign_save_block
{
	PLAYER_WEAPON_DATA	WeaponSlot[MAX_NO_OF_WEAPON_SLOTS];

	int	Health;	 /* in 16.16 */
	int	Energy;	 /* in 16.16 */
	int	Armour;	 /* in 16.16 */
	int	FieldCharge;	 /* in 16.16 */

	GRENADE_LAUNCHER_DATA GrenadeLauncherData;

	int	IsActive;

}PLAYER_CAMPAIGN_SAVE_BLOCK;