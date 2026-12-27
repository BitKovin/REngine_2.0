#include "WeaponFirearm.h"
#include "Animators/Animator_Akimbo.h"
#include "Animators/Animator_OneHand.h"

class weapon_pistol : public WeaponFirearm {
public:
    bool Silencer = false;



    weapon_pistol() : WeaponFirearm() 
    {
		params.ammoType = WeaponAmmoType::PistolBullets;
        params.magazineSize = 16; // matches GetDefaultData().startAmmo below
        params.modelPath = "GameData/models/player/weapons/pistol/pistol1911.glb";
        params.texturesLocation = "GameData/models/player/weapons/pistol/pistol1911.glb/";
        params.modelPathTp = "GameData/models/player/weapons/pistol/pistol_tp.glb";
        params.texturesLocationTp = "GameData/models/player/weapons/pistol/pistol_tp.glb/";
        params.fireSoundEvent = "event:/Weapons/pistol/pistol_fire";
        params.useOneshotSound = false;
        params.pitchModifier = 1.0f; // Modified in Update based on Silencer
        params.baseSpread = 0.1f;
        params.attackDelayTime = 0.35f;
        params.switchDelayTime = 0.3f;
		params.weaponOffset = vec3(0.0, -0.004, -0.01);

        params.switchDelayOnAttack = 0.2f;
        //params.weaponOffset = vec3(0.0, -0.01, -0.0);
        params.bulletSpeed = 200.0f;
        //params.bulletDamage = 19.0f;
        params.bulletDamage = 25.0f;
        params.range = 80.0f;
        params.fireAnimation = "fire_light";
        params.fireAnimInterpInTime = 0.04f;
        params.activateViolenceCrime = false;
        params.hasRecoilModelOffset = false;
        params.recoilKick = vec2(0.70f, 0.25f);
        params.maxRecoil = vec2(2.0f, 0.8f);
        params.recoilRecoverySpeed = 4.0f;
        params.spreadFromRecoil = 0.30f;
        params.recoilShake = CameraShake(
            0.05f,                             // interpIn
            0.35f,                              // duration
            vec3(0.0f, 0.0f, -0.1f),           // positionAmplitude
            vec3(0.0f, 0.0f, 3.4f),            // positionFrequency
            vec3(-0.30f, 0.15f, 0.0f),             // rotationAmplitude
            vec3(20.0f, 18.8f, 0.0f),          // rotationFrequency
            0.5f,                              // falloff
            CameraShake::ShakeType::SingleWave // shakeType
        );

        weaponHandlingType = 1;
        
        thirdPersonModelPath = "GameData/models/player/weapons/pistol/pistol_tp.glb";

		//params.debuffOnHit = "QuicksilverDebuff";
		//params.debuffStacksOnHit = 55.0f;

        thirdPersonAnimator = make_unique<Animator_OneHand>(this);
    }

    void Update() override 
    {
        params.pitchModifier = Silencer ? 2.8f : 1.0f;
        WeaponFirearm::Update();

    }

    void AsyncUpdate() override 
    {
        WeaponFirearm::AsyncUpdate();

	}

    void LateUpdate() override 
    {
        WeaponFirearm::LateUpdate();
        viewmodel->MeshHideList.clear();
        if (Silencer) {
            viewmodel->MeshHideList.insert("muzzle");
        }
        else {
            viewmodel->MeshHideList.insert("silencer");
        }

    }


    WeaponSlotData GetDefaultData() override 
    {
        WeaponSlotData data = WeaponFirearm::GetDefaultData();
        data.className = "weapon_pistol";
        data.AmmoType = WeaponAmmoType::PistolBullets;
        data.slot = 1;
        data.startAmmo = 16;
        return data;
    }

   

};

REGISTER_ENTITY(weapon_pistol, "weapon_pistol")