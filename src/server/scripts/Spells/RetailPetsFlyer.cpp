/*
 * Adaptive flying mount script (MIT License, adapted from buildthehomelab/wow-mod-retail-pets).
 *
 * A flyer's summon spell is a ground mount (+100% mounted speed, usable anywhere ground mounts are).
 * While mounted on a spell bound to `spell_retail_pets_flyer`, the rider receives one of two
 * server-only passive flight-speed auras depending on riding skill and location:
 *   90230  +150% flight speed   riding skill 225 (Expert)
 *   90231  +280% flight speed   riding skill 300 (Artisan)
 *
 * Where flying is allowed is controlled by the core itself (Outland, and Northrend with Cold Weather Flying).
 * Old-world Azeroth (Stormwind, Orgrimmar, etc.) stays ground-only without blocking summoning.
 */

#include "Battlefield.h"
#include "BattlefieldMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SpellAuraEffects.h"
#include "SpellAuras.h"
#include "SpellInfo.h"
#include "SpellMgr.h"
#include "SpellScript.h"
#include "SpellScriptLoader.h"

#include <array>

namespace
{
    constexpr char const* FLYER_SCRIPT = "spell_retail_pets_flyer";

    constexpr uint32 SPELL_FLYER_FLIGHT = 90230;       // +150% mounted flight speed
    constexpr uint32 SPELL_FLYER_FLIGHT_FAST = 90231;  // +280% mounted flight speed

    constexpr uint16 RIDING_SKILL_EXPERT = 225;
    constexpr uint16 RIDING_SKILL_ARTISAN = 300;

    constexpr std::array<uint32, 2> flightSpells = { SPELL_FLYER_FLIGHT, SPELL_FLYER_FLIGHT_FAST };

    bool IsOnFlyer(Player* player)
    {
        for (AuraEffect* effect : player->GetAuraEffectsByType(SPELL_AURA_MOUNTED))
            if (effect->GetBase()->GetScriptByName(FLYER_SCRIPT))
                return true;
        return false;
    }

    uint32 WantedFlightSpell(Player* player, uint32 areaId)
    {
        if (!player->IsInWorld() || !player->IsAlive() || !IsOnFlyer(player))
            return 0;

        uint16 riding = player->GetPureSkillValue(SKILL_RIDING);
        if (riding < RIDING_SKILL_EXPERT)
            return 0;

        uint32 spellId = riding >= RIDING_SKILL_ARTISAN ? SPELL_FLYER_FLIGHT_FAST : SPELL_FLYER_FLIGHT;
        SpellInfo const* spellInfo = sSpellMgr->GetSpellInfo(spellId);
        if (!spellInfo)
            return 0;

        if (player->HasAura(SPELL_FLYER_FLIGHT) || player->HasAura(SPELL_FLYER_FLIGHT_FAST))
            return spellInfo->CheckLocation(player->GetMapId(), player->GetZoneId(), areaId, player, false) == SPELL_CAST_OK
                ? spellId : 0;

        if (spellInfo->CheckLocation(player->GetMapId(), player->GetZoneId(), areaId, player) != SPELL_CAST_OK)
            return 0;

        Battlefield* battlefield = sBattlefieldMgr->GetBattlefieldToZoneId(player->GetZoneId());
        if (battlefield && !battlefield->CanFlyIn())
            return 0;

        return spellId;
    }

    void UpdateFlight(Player* player, uint32 areaId)
    {
        uint32 wanted = WantedFlightSpell(player, areaId);

        if (wanted && !player->HasAura(wanted))
            player->AddAura(wanted, player);

        for (uint32 spellId : flightSpells)
            if (spellId != wanted)
                player->RemoveAurasDueToSpell(spellId);
    }
}

class spell_retail_pets_flyer : public AuraScript
{
    PrepareAuraScript(spell_retail_pets_flyer);

    bool Validate(SpellInfo const* /*spellInfo*/) override
    {
        return ValidateSpellInfo({ SPELL_FLYER_FLIGHT, SPELL_FLYER_FLIGHT_FAST });
    }

    void HandleApply(AuraEffect const* /*aurEff*/, AuraEffectHandleModes /*mode*/)
    {
        if (Player* player = GetTarget()->ToPlayer())
            UpdateFlight(player, player->GetAreaId());
    }

    void HandleRemove(AuraEffect const* /*aurEff*/, AuraEffectHandleModes /*mode*/)
    {
        for (uint32 spellId : flightSpells)
            GetTarget()->RemoveAurasDueToSpell(spellId);
    }

    void Register() override
    {
        AfterEffectApply += AuraEffectApplyFn(spell_retail_pets_flyer::HandleApply, EFFECT_0, SPELL_AURA_MOUNTED, AURA_EFFECT_HANDLE_REAL);
        AfterEffectRemove += AuraEffectRemoveFn(spell_retail_pets_flyer::HandleRemove, EFFECT_0, SPELL_AURA_MOUNTED, AURA_EFFECT_HANDLE_REAL);
    }
};

class RetailPetsFlyerPlayerScript : public PlayerScript
{
public:
    RetailPetsFlyerPlayerScript() : PlayerScript("RetailPetsFlyerPlayerScript", { PLAYERHOOK_ON_UPDATE_AREA, PLAYERHOOK_ON_LEARN_SPELL }) { }

    void OnPlayerUpdateArea(Player* player, uint32 /*oldArea*/, uint32 newArea) override
    {
        if (player->IsMounted())
            UpdateFlight(player, newArea);
    }

    void OnPlayerLearnSpell(Player* player, uint32 /*spellId*/) override
    {
        if (player->IsMounted())
            UpdateFlight(player, player->GetAreaId());
    }
};

void AddRetailPetsFlyerScripts()
{
    RegisterSpellScript(spell_retail_pets_flyer);
    new RetailPetsFlyerPlayerScript();
}
