#ifndef WEAPON_COOLDOWN_PANEL_H
#define WEAPON_COOLDOWN_PANEL_H

#include "Sim/Misc/GlobalConstants.h"
#include "Sim/Misc/SkillCooldownPanel.h"
#include "Sim/Units/Unit.h"
#include "Sim/Weapons/Weapon.h"

#include <algorithm>
#include <cstdint>

namespace SkillCooldown {

inline CooldownState MakeWeaponCooldownState(const CWeapon& weapon, int currentFrame) {
	const int reloadPeriod = std::max(
		1,
		static_cast<int>(weapon.reloadTime / weapon.owner->reloadSpeed)
	);

	int startFrame = weapon.reloadStartFrame;
	if (startFrame <= 0 || startFrame > weapon.reloadStatus) {
		startFrame = weapon.reloadStatus - reloadPeriod;
	}

	return CooldownState{
		static_cast<std::uint32_t>(weapon.owner->id),
		static_cast<std::uint32_t>(std::max(0, weapon.weaponNum)),
		startFrame,
		currentFrame,
		weapon.reloadStatus
	};
}

inline CooldownSnapshot ProjectWeaponCooldown(
	const CWeapon& weapon,
	int currentFrame,
	int framesPerSecond = GAME_SPEED
) {
	return ProjectCooldown(MakeWeaponCooldownState(weapon, currentFrame), framesPerSecond);
}

} // namespace SkillCooldown

#endif
