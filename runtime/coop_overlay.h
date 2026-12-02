// Co-op RomFS overlay builder (C11, libc + botw_formats). Makes, on the phone and from the player's own game files, the
// pieces that show the other player as an actor: Dm_CoopLinkE, a cutscene puppet (profile NPC, AI DemoDummy) with Link's
// model and the player's animation (AS) list. A C port of the Dm_CoopLinkE part of SavageWind-Coop's build_overlay.py (MIT).
//
// Output (all game data: never commit it):
//   out_dir/romfs/Actor/Pack/Dm_CoopLinkE.sbactorpack                    Yaz0 (stored) SARC
//   out_dir/romfs/Actor/ActorInfo.product.byml                          uncompressed (the runtime serves it as .sbyml)
//   out_dir/romfs/System/Resource/ResourceSizeTable.product.rsizetable  uncompressed RSTB
//   out_dir/coop_astree.txt                  the AS index table both phones use on the wire
//   out_dir/romfs/Actor/Pack/Dm_CoopH_<horse actor>.sbactorpack  the horse puppets (runtime/coop_horse.inc), and Dm_CoopW_*
//                                            for the carried props / arrows / enemy shots (listed in coop_gear.txt)
//   out_dir/coop_horse.txt                   the horse puppets built (SWHORSE-ANDROID 1, then sorted names)
//   out_dir/coop_weapon_power.txt, coop_enemy_power.txt   "<actor> <Attack.Power>" lines (no header)
//   out_dir/coop_weapon_as.txt               "<real weapon actor> <AS name>..." (list order), one line per Dm_CoopW_* weapon puppet that
//                                            keeps its real weapon's AS list (no header; may be empty)
//   out_dir/coop_overlay_version.txt         COOP_OVERLAY_VERSION, written last
#ifndef COOP_OVERLAY_H
#define COOP_OVERLAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COOP_OVERLAY_VERSION "android-p7-2"  // (p7-2: the emitter Dm_CoopFxSign (the sparks before lightning); p7-1: the effect emitters Dm_CoopFxBomb / Dm_CoopFxBeam, the arrows' and bombs' effect sets, the weapons' own AS lists (coop_weapon_as.txt), the weapons without a mainModel; p6-1: the collision bodies Dm_CoopBody and Dm_CoopHorseBody; p4-1: horse puppets Dm_CoopH_*, projectile / prop puppets, weapon and enemy power tables; p5-1: held items; p5-2: the other mounts, the ears table, effect and sound sets on the avatar and the weapons)

// Reads one RomFS file by path ("Pack/TitleBG.pack"); returns malloc'd bytes (*n) or NULL.
typedef uint8_t *(*CoopRomRead)(void *ud, const char *path, size_t *n);

// Builds the overlay into out_dir (created if needed). Returns false and a reason in why on failure; the version file is
// removed first and written last, so a failed build is never "ready".
bool coop_overlay_build(CoopRomRead read, void *ud, const char *out_dir, char *why, size_t why_size);

// True when out_dir has a complete overlay of this builder's version.
bool coop_overlay_ready(const char *out_dir);

#ifdef __cplusplus
}
#endif
#endif
