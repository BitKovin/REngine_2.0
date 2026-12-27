#include "WeaponFirearm.h"

class weapon_tommy : public WeaponFirearm {
public:
    weapon_tommy() : WeaponFirearm() 
    {
		params.ammoType = WeaponAmmoType::PistolBullets;
        params.modelPath = "GameData/models/player/weapons/tommy/tommy.glb";
        params.texturesLocation = "GameData/models/player/weapons/tommy/tommy.glb/";
        params.fireSoundEvent = "event:/Weapons/pistol/pistol_fire";
        params.useOneshotSound = true;
        params.pitchModifier = 1.2f;
        params.fireVolume = 0.4f;
        params.baseSpread = 0.25f;
        params.attackDelayTime = 0.15f;
        params.switchDelayTime = 0.35f;
        params.switchDelayOnAttack = 0.09f;
        params.weaponOffset = vec3(0.0, 0.00, -0.0);
        params.bulletSpeed = 200.0f;
        params.bulletDamage = 8.0f;
        params.range = 80.0f;
        params.fireAnimation = "fire";
        params.fireAnimInterpInTime = 0.08f;
        params.activateViolenceCrime = false;
        params.hasRecoilModelOffset = false;
        params.recoilKick = vec2(0.35f, 0.40f);
        params.maxRecoil = vec2(2.5f, 1.5f);
        params.recoilRecoverySpeed = 3.0f;
        params.spreadFromRecoil = 0.40f;
        params.recoilShake = CameraShake(
            0.05f,                            // interpIn
            0.5f,                             // duration
            vec3(0.0f, 0.0f, -0.1f),         // positionAmplitude
            vec3(0.0f, 0.0f, 3.4f),          // positionFrequency
            vec3(-0.30f, 0.25f, 0.0f),           // rotationAmplitude
            vec3(20.0f, 12.8f, 0.0f),        // rotationFrequency
            0.5f,                            // falloff
            CameraShake::ShakeType::SingleWave // shakeType
        );
    }

    WeaponSlotData GetDefaultData() override {
        WeaponSlotData data = WeaponFirearm::GetDefaultData();
        data.className = "weapon_tommy";
        data.slot = 2;
        return data;
    }
};

REGISTER_ENTITY(weapon_tommy, "weapon_tommy")