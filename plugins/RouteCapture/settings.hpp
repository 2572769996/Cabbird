#pragma once
#include "azur/kibo_points.hpp"
#include <nlohmann/json.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace route_capture {
using Json = nlohmann::json;
struct Spot {
    std::int32_t scene{};
    double x{}, y{}, z{};
    bool operator==(const Spot&) const = default;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Spot, scene, x, y, z)

struct Settings {
    int mode{0};
    int purpose{0};  // 0 capture only, 1 kill (specials are still captured unless recorded only)
    float radius{35.f};
    int waitSeconds{12};
    float mapRadius{35.f}, dexRadius{35.f}, spotKillRadius{25.f};
    int mapWait{12}, dexWait{12}, spotKillHits{3};
    std::string ballList;
    std::uint32_t catalogPetId{};
    int weakenBoss{1};
    float hpPercent{15.f};
    int allowUnknown{1};
    std::uint32_t ball{0};          // 0 = automatic
    std::uint32_t allowedBalls{0};  // bit i = kCardIds[i]; 0 = every card
    float tpDelay{1.5f};
    float capDelay{3.f};
    int skipAir{0};
    int skipBoss{1};
    int pointOnce{1};
    int livePoints{1};
    int killNonSpecial{0};
    int killDexFull{0};
    int mapUnfilled{0};
    int requireCatchable{0};
    int muteToasts{1};
    int killOthers{0};
    int killSkipUnfilled{1};
    int skipSpecial{0};
    int skipSpecialTypes{};
    std::uint32_t specialMask{31};
    int killHits{3};
    float killRadius{20.f};
    int killOnFull{0};
    int respawnSeconds{600};
    int spotSettleSeconds{10};
    int spotRadius{30};
    int resumeTimer{1};
    int autoEnter{}, autoRelease{}, autoCraft{}, idleMine{}, idleMineReturn{10};
    // Native upkeep: release weak kibo caught this run, and craft star knot cards.
    int releaseWeak{};
    int upkeepPreview{};  // decide and report only; nothing is sent to the game
    int craftCard{-1};    // index into the star knot card list; -1 = the card the plugin uses
    int releaseThreshold{550}, craftThreshold{200};
    std::string releaseCommand, craftCommand, releaseTalents{"t1,t2"};
    int dexLimit{5}, verifyCapture{1}, spotAttempts{10}, spotBatch{1}, groupKill{};
    // Successful captures per run before the run stops on its own; 0 is no limit.
    int captureLimit{0};
    float spotStagger{0.5f};
    std::vector<std::string> targets;      // capture list
    std::vector<std::string> killTargets;  // kill list (specials are never killed)
    std::vector<Spot> spots;
    std::vector<Spot> waitPoints;
    std::string targetFilter, routeFilter;
    int addToKill{};
    // Route planner (sakuya.route-capture).
    int routeMode{0};  // 0 by family, 1 by element, 2 every point on the map
    int routeFamily{-1};                // legacy single choice, moved into routeFamilies
    std::vector<int> routeFamilies;     // by family: every ticked family / evolution line
    int routeElement{1};
    int routeKinds{azur::kKiboWild | azur::kKiboFixed | azur::kKiboRandom};
    int routeLine{1};
    int routeTargets{1};  // planning also sets the name list to the planned kibo
    int routeAction{0};   // 0: planned kibo go to the capture list, 1: to the kill list
    bool operator==(const Settings&) const = default;
};
template <class Self, class Visitor>
void VisitSettings(Self& settings, Visitor&& field) {
    field("mode", settings.mode);
    field("purpose", settings.purpose);
    field("radius", settings.radius);
    field("waitSeconds", settings.waitSeconds);
    field("weakenBoss", settings.weakenBoss);
    field("hpPercent", settings.hpPercent);
    field("allowUnknown", settings.allowUnknown);
    field("ball", settings.ball);
    field("allowedBalls", settings.allowedBalls);
    field("tpDelay", settings.tpDelay);
    field("capDelay", settings.capDelay);
    field("skipAir", settings.skipAir);
    field("skipBoss", settings.skipBoss);
    field("pointOnce", settings.pointOnce);
    field("livePoints", settings.livePoints);
    field("killNonSpecial", settings.killNonSpecial);
    field("killDexFull", settings.killDexFull);
    field("mapUnfilled", settings.mapUnfilled);
    field("requireCatchable", settings.requireCatchable);
    field("muteToasts", settings.muteToasts);
    field("killOthers", settings.killOthers);
    field("killSkipUnfilled", settings.killSkipUnfilled);
    field("skipSpecial", settings.skipSpecial);
    field("killHits", settings.killHits);
    field("killRadius", settings.killRadius);
    field("killOnFull", settings.killOnFull);
    field("respawnSeconds", settings.respawnSeconds);
    field("spotSettleSeconds", settings.spotSettleSeconds);
    field("spotRadius", settings.spotRadius);
    field("resumeTimer", settings.resumeTimer);
    field("targets", settings.targets);
    field("killTargets", settings.killTargets);
    field("spots", settings.spots);
    field("routeMode", settings.routeMode);
    field("routeFamily", settings.routeFamily);
    field("routeFamilies", settings.routeFamilies);
    field("routeElement", settings.routeElement);
    field("routeKinds", settings.routeKinds);
    field("routeLine", settings.routeLine);
    field("routeTargets", settings.routeTargets);
    field("routeAction", settings.routeAction);
    field("autoEnter", settings.autoEnter);
    field("autoRelease", settings.autoRelease);
    field("autoCraft", settings.autoCraft);
    field("idleMine", settings.idleMine);
    field("idleMineReturn", settings.idleMineReturn);
    field("releaseThreshold", settings.releaseThreshold);
    field("craftThreshold", settings.craftThreshold);
    field("releaseCommand", settings.releaseCommand);
    field("craftCommand", settings.craftCommand);
    field("releaseTalents", settings.releaseTalents);
    field("dexLimit", settings.dexLimit);
    field("verifyCapture", settings.verifyCapture);
    field("spotAttempts", settings.spotAttempts);
    field("spotBatch", settings.spotBatch);
    field("groupKill", settings.groupKill);
    field("captureLimit", settings.captureLimit);
    field("releaseWeak", settings.releaseWeak);
    field("upkeepPreview", settings.upkeepPreview);
    field("craftCard", settings.craftCard);
    field("spotStagger", settings.spotStagger);
    field("waitPoints", settings.waitPoints);
    field("targetFilter", settings.targetFilter);
    field("routeFilter", settings.routeFilter);
    field("addToKill", settings.addToKill);
    field("skipSpecialTypes", settings.skipSpecialTypes);
    field("specialMask", settings.specialMask);
    field("mapRadius", settings.mapRadius);
    field("dexRadius", settings.dexRadius);
    field("mapWait", settings.mapWait);
    field("dexWait", settings.dexWait);
    field("spotKillRadius", settings.spotKillRadius);
    field("spotKillHits", settings.spotKillHits);
    field("ballList", settings.ballList);
    field("catalogPetId", settings.catalogPetId);
}

void to_json(Json& document, const Settings& settings) {
    document = Json::object();
    VisitSettings(settings, [&](std::string_view key, const auto& value) { document[key] = value; });
}

void from_json(const Json& document, Settings& settings) {
    settings = Settings{};
    VisitSettings(settings, [&](std::string_view key, auto& value) {
        if (const auto found = document.find(key); found != document.end()) found->get_to(value);
    });
}

}
