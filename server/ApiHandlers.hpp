#pragma once
#include <nlohmann/json.hpp>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include "ApiResponse.hpp"

class GameConfigCache;

// Request metadata for logging/auth context. These are OWNED strings: uWS only
// guarantees req->getHeader() views during the synchronous handler call, and we
// capture this struct into res->onData (which fires later, when the body arrives
// and the request buffer may be reused). Never store uWS views in here.
struct ClientInfo {
    std::string real_ip;
    std::string forwarded_for;
    std::string forwarded_proto;
    std::string forwarded_host;
    std::string forwarded_port;
    std::string user_agent;
    std::string host;
    std::string request_id;
};

inline ClientInfo parseClientHeaders(auto* req) {
    ClientInfo info;
    info.real_ip = std::string(req->getHeader("x-real-ip"));
    info.forwarded_for = std::string(req->getHeader("x-forwarded-for"));
    info.forwarded_proto = std::string(req->getHeader("x-forwarded-proto"));
    info.forwarded_host = std::string(req->getHeader("x-forwarded-host"));
    info.forwarded_port = std::string(req->getHeader("x-forwarded-port"));
    info.user_agent = std::string(req->getHeader("user-agent"));
    info.host = std::string(req->getHeader("host"));
    info.request_id = std::string(req->getHeader("x-request-id"));
    return info;
}

using ApiHandler = std::function<ApiResponse(
    GameConfigCache&,
    const nlohmann::json&,
    const std::optional<std::string>&,
    const ClientInfo&
)>;

ApiResponse handleLogin(GameConfigCache& config_cache, const nlohmann::json& body,
                        const std::optional<std::string>& username,
                        const ClientInfo& client);

ApiResponse handleGetCharacter(GameConfigCache& config_cache, const nlohmann::json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client);

ApiResponse handleBuild(GameConfigCache& config_cache, const nlohmann::json& body,
                        const std::optional<std::string>& username,
                        const ClientInfo& client);

ApiResponse handleGetWorld(GameConfigCache& config_cache, const nlohmann::json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client);

ApiResponse handleGetFiefdom(GameConfigCache& config_cache, const nlohmann::json& body,
                             const std::optional<std::string>& username,
                             const ClientInfo& client);

ApiResponse handleGetReeveReport(GameConfigCache& config_cache, const nlohmann::json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client);

ApiResponse handleSally(GameConfigCache& config_cache, const nlohmann::json& body,
                        const std::optional<std::string>& username,
                        const ClientInfo& client);

ApiResponse handleCampaign(GameConfigCache& config_cache, const nlohmann::json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client);

ApiResponse handleHunt(GameConfigCache& config_cache, const nlohmann::json& body,
                       const std::optional<std::string>& username,
                       const ClientInfo& client);

ApiResponse handleCreateAccount(GameConfigCache& config_cache, const nlohmann::json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client);

ApiResponse handleCreateCharacter(GameConfigCache& config_cache, const nlohmann::json& body,
                                  const std::optional<std::string>& username,
                                  const ClientInfo& client);

ApiResponse handleUpdateUserProfile(GameConfigCache& config_cache, const nlohmann::json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client);

ApiResponse handleUpdateCharacterProfile(GameConfigCache& config_cache, const nlohmann::json& body,
                                           const std::optional<std::string>& username,
                                           const ClientInfo& client);

ApiResponse handleGetGameInfo(GameConfigCache& config_cache, const nlohmann::json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client);

ApiResponse handleGetPlayerState(GameConfigCache& config_cache, const nlohmann::json& body,
                                  const std::optional<std::string>& username,
                                  const ClientInfo& client);

ApiResponse handleGetTourCatalog(GameConfigCache& config_cache, const nlohmann::json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client);

ApiResponse handleGetTourProgress(GameConfigCache& config_cache, const nlohmann::json& body,
                                  const std::optional<std::string>& username,
                                  const ClientInfo& client);

ApiResponse handleUpdateTourProgress(GameConfigCache& config_cache, const nlohmann::json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client);

ApiResponse handleStartMiniGame(GameConfigCache& config_cache, const nlohmann::json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client);

ApiResponse handleEndMiniGame(GameConfigCache& config_cache, const nlohmann::json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client);

ApiResponse handleGetMiniGameConfig(GameConfigCache& config_cache, const nlohmann::json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client);

ApiResponse handleEstimateOngoingRewards(GameConfigCache& config_cache, const nlohmann::json& body,
                                         const std::optional<std::string>& username,
                                         const ClientInfo& client);

ApiResponse handleGetTexts(GameConfigCache& config_cache, const nlohmann::json& body,
                            const std::optional<std::string>& username,
                            const ClientInfo& client);

ApiResponse handleGetCharacterTexts(GameConfigCache& config_cache, const nlohmann::json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client);

ApiResponse handleSetCharacterArchetype(GameConfigCache& config_cache, const nlohmann::json& body,
                                         const std::optional<std::string>& username,
                                         const ClientInfo& client);

ApiResponse handleSwitchInitialCampaign(GameConfigCache& config_cache, const nlohmann::json& body,
                                        const std::optional<std::string>& username,
                                        const ClientInfo& client);

ApiResponse handleGetBaronies(GameConfigCache& config_cache, const nlohmann::json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client);

ApiResponse handleGetBaronyMembers(GameConfigCache& config_cache, const nlohmann::json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client);

ApiResponse handleJoinBarony(GameConfigCache& config_cache, const nlohmann::json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client);

ApiResponse handleCreateBarony(GameConfigCache& config_cache, const nlohmann::json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client);

ApiResponse handleStartBaronTrack(GameConfigCache& config_cache, const nlohmann::json& body,
                                  const std::optional<std::string>& username,
                                  const ClientInfo& client);

ApiResponse handleSetBaronyAcceptsMinors(GameConfigCache& config_cache,
                                         const nlohmann::json& body,
                                         const std::optional<std::string>& username,
                                         const ClientInfo& client);

ApiResponse handleGetSafeContent(GameConfigCache& config_cache, const nlohmann::json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client);

ApiResponse handleAdminSetBaronyIdentity(GameConfigCache& config_cache,
                                         const nlohmann::json& body,
                                         const std::optional<std::string>& username,
                                         const ClientInfo& client);

ApiResponse handleAdminSetAdultStatus(GameConfigCache& config_cache, const nlohmann::json& body,
                                      const std::optional<std::string>& username,
                                      const ClientInfo& client);

ApiResponse handleAdminGetDeletedMessages(GameConfigCache& config_cache,
                                          const nlohmann::json& body,
                                          const std::optional<std::string>& username,
                                          const ClientInfo& client);

ApiResponse handleFoundFreehold(GameConfigCache& config_cache, const nlohmann::json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client);

ApiResponse handleLeaveBarony(GameConfigCache& config_cache, const nlohmann::json& body,
                              const std::optional<std::string>& username,
                              const ClientInfo& client);

ApiResponse handleApplyForMesneLord(GameConfigCache& config_cache, const nlohmann::json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client);

ApiResponse handleGetLetters(GameConfigCache& config_cache, const nlohmann::json& body,
                             const std::optional<std::string>& username,
                             const ClientInfo& client);

ApiResponse handleMarkLetterRead(GameConfigCache& config_cache, const nlohmann::json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client);

ApiResponse handleSetFiefdomImport(GameConfigCache& config_cache, const nlohmann::json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client);

ApiResponse handleSetFiefdomReserve(GameConfigCache& config_cache, const nlohmann::json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client);

ApiResponse handleSetBuildingOutputRate(GameConfigCache& config_cache, const nlohmann::json& body,
                                        const std::optional<std::string>& username,
                                        const ClientInfo& client);

ApiResponse handleSetCharacterSex(GameConfigCache& config_cache, const nlohmann::json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client);

ApiResponse handleGetAvatarPool(GameConfigCache& config_cache, const nlohmann::json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client);

ApiResponse handleGetPortraitFrames(GameConfigCache& config_cache, const nlohmann::json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client);

ApiResponse handleSetCharacterAvatar(GameConfigCache& config_cache, const nlohmann::json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client);

ApiResponse handleTDRound(GameConfigCache& config_cache, const nlohmann::json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client);

ApiResponse handleWeedingStart(GameConfigCache& config_cache, const nlohmann::json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client);

ApiResponse handleWeedingTurn(GameConfigCache& config_cache, const nlohmann::json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client);

ApiResponse handleGetUITextures(GameConfigCache& config_cache, const nlohmann::json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client);

ApiResponse handleAcknowledgeLandPatent(GameConfigCache& config_cache, const nlohmann::json& body,
                                         const std::optional<std::string>& username,
                                         const ClientInfo& client);

ApiResponse handleAcknowledgeManorIntro(GameConfigCache& config_cache, const nlohmann::json& body,
                                         const std::optional<std::string>& username,
                                         const ClientInfo& client);

ApiResponse handleGetBuildingConfigs(GameConfigCache& config_cache, const nlohmann::json& body,
                                      const std::optional<std::string>& username,
                                      const ClientInfo& client);

ApiResponse handleCombatCreate(GameConfigCache& config_cache, const nlohmann::json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client);

ApiResponse handleCombatJoin(GameConfigCache& config_cache, const nlohmann::json& body,
                             const std::optional<std::string>& username,
                             const ClientInfo& client);

ApiResponse handleCombatList(GameConfigCache& config_cache, const nlohmann::json& body,
                             const std::optional<std::string>& username,
                             const ClientInfo& client);

ApiResponse handleCombatMatchmaking(GameConfigCache& config_cache, const nlohmann::json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client);

ApiResponse handleCombatGetConfigs(GameConfigCache& config_cache, const nlohmann::json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client);

ApiResponse handleGetCombatOfferings(GameConfigCache& config_cache, const nlohmann::json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client);

ApiResponse handleGetStore(GameConfigCache& config_cache, const nlohmann::json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client);

ApiResponse handleGetCosmetics(GameConfigCache& config_cache, const nlohmann::json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client);

ApiResponse handlePurchasePremiumItem(GameConfigCache& config_cache, const nlohmann::json& body,
                                      const std::optional<std::string>& username,
                                      const ClientInfo& client);

ApiResponse handlePurchasePlatinum(GameConfigCache& config_cache, const nlohmann::json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client);

ApiResponse handleSettlePlatinum(GameConfigCache& config_cache, const nlohmann::json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client);

ApiResponse handleEquipCosmetic(GameConfigCache& config_cache, const nlohmann::json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client);

ApiResponse handleDeassignCosmetic(GameConfigCache& config_cache, const nlohmann::json& body,
                                   const std::optional<std::string>& username,
                                   const ClientInfo& client);

ApiResponse handleRefundPremiumItem(GameConfigCache& config_cache, const nlohmann::json& body,
                                    const std::optional<std::string>& username,
                                    const ClientInfo& client);

ApiResponse handleGetRetinue(GameConfigCache& config_cache, const nlohmann::json& body,
                             const std::optional<std::string>& username,
                             const ClientInfo& client);

ApiResponse handleListRecruitCandidates(GameConfigCache& config_cache, const nlohmann::json& body,
                                        const std::optional<std::string>& username,
                                        const ClientInfo& client);

ApiResponse handleHireRecruit(GameConfigCache& config_cache, const nlohmann::json& body,
                              const std::optional<std::string>& username,
                              const ClientInfo& client);

ApiResponse handleSetRetinuePriority(GameConfigCache& config_cache, const nlohmann::json& body,
                                     const std::optional<std::string>& username,
                                     const ClientInfo& client);

ApiResponse handleGetTechTrees(GameConfigCache& config_cache, const nlohmann::json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client);

ApiResponse handleLearnTechNode(GameConfigCache& config_cache, const nlohmann::json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client);

ApiResponse handleStartForgeOrder(GameConfigCache& config_cache, const nlohmann::json& body,
                                  const std::optional<std::string>& username,
                                  const ClientInfo& client);

ApiResponse handleGetRetinueGear(GameConfigCache& config_cache, const nlohmann::json& body,
                                 const std::optional<std::string>& username,
                                 const ClientInfo& client);

ApiResponse handleEquipGear(GameConfigCache& config_cache, const nlohmann::json& body,
                            const std::optional<std::string>& username,
                            const ClientInfo& client);

ApiResponse handleDeassignGear(GameConfigCache& config_cache, const nlohmann::json& body,
                               const std::optional<std::string>& username,
                               const ClientInfo& client);

ApiResponse handleSellItem(GameConfigCache& config_cache, const nlohmann::json& body,
                           const std::optional<std::string>& username,
                           const ClientInfo& client);

ApiResponse handleBuyGearCity(GameConfigCache& config_cache, const nlohmann::json& body,
                              const std::optional<std::string>& username,
                              const ClientInfo& client);

ApiResponse handleHireTeacher(GameConfigCache& config_cache, const nlohmann::json& body,
                              const std::optional<std::string>& username,
                              const ClientInfo& client);

ApiResponse handleApplyBookItem(GameConfigCache& config_cache, const nlohmann::json& body,
                                const std::optional<std::string>& username,
                                const ClientInfo& client);

// Defined in chat/ChatHandlers.cpp; registers the chat endpoint family.
void register_chat_handlers(std::unordered_map<std::string, ApiHandler>& handlers);

// Defined in staff/StaffHandlers.cpp; registers player support/notifications
// and the staff console endpoints.
void register_staff_handlers(std::unordered_map<std::string, ApiHandler>& handlers);

// Defined in registration/InvitationHandlers.cpp; registers player invitation
// status/generation and the staff invite-management endpoints.
void register_invitation_handlers(std::unordered_map<std::string, ApiHandler>& handlers);

inline std::unordered_map<std::string, ApiHandler> getEndpointHandlers(GameConfigCache& config_cache) {
    using Json = const nlohmann::json&;
    using Username = const std::optional<std::string>&;
    using Client = const ClientInfo&;
    std::unordered_map<std::string, ApiHandler> handlers;
    auto add = [&](const std::string& name, ApiHandler handler) { handlers[name] = std::move(handler); };
    add("login",                  [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleLogin(c, b, u, cl); });
    add("getCharacter",           [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetCharacter(c, b, u, cl); });
    add("Build",                  [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleBuild(c, b, u, cl); });
    add("getWorld",               [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetWorld(c, b, u, cl); });
    add("getFiefdom",             [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetFiefdom(c, b, u, cl); });
    add("getReeveReport",         [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetReeveReport(c, b, u, cl); });
    add("sally",                  [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSally(c, b, u, cl); });
    add("campaign",               [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleCampaign(c, b, u, cl); });
    add("hunt",                   [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleHunt(c, b, u, cl); });
    add("createAccount",          [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleCreateAccount(c, b, u, cl); });
    add("createCharacter",        [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleCreateCharacter(c, b, u, cl); });
    add("updateUserProfile",      [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleUpdateUserProfile(c, b, u, cl); });
    add("updateCharacterProfile", [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleUpdateCharacterProfile(c, b, u, cl); });
    add("getGameInfo",            [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetGameInfo(c, b, u, cl); });
    add("getPlayerState",         [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetPlayerState(c, b, u, cl); });
    add("getTourCatalog",         [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetTourCatalog(c, b, u, cl); });
    add("getTourProgress",        [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetTourProgress(c, b, u, cl); });
    add("updateTourProgress",     [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleUpdateTourProgress(c, b, u, cl); });
    add("startMiniGame",          [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleStartMiniGame(c, b, u, cl); });
    add("endMiniGame",            [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleEndMiniGame(c, b, u, cl); });
    add("getMiniGameConfig",      [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetMiniGameConfig(c, b, u, cl); });
    add("getTexts",               [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetTexts(c, b, u, cl); });
    add("getCharacterTexts",      [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetCharacterTexts(c, b, u, cl); });
    add("setCharacterArchetype",  [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSetCharacterArchetype(c, b, u, cl); });
    add("switchInitialCampaign",  [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSwitchInitialCampaign(c, b, u, cl); });
    add("setFiefdomImport",       [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSetFiefdomImport(c, b, u, cl); });
    add("setFiefdomReserve",      [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSetFiefdomReserve(c, b, u, cl); });
    add("setBuildingOutputRate",  [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSetBuildingOutputRate(c, b, u, cl); });
    add("getBaronies",            [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetBaronies(c, b, u, cl); });
    add("setBaronyAcceptsMinors", [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSetBaronyAcceptsMinors(c, b, u, cl); });
    add("getBaronyMembers",       [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetBaronyMembers(c, b, u, cl); });
    add("joinBarony",             [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleJoinBarony(c, b, u, cl); });
    add("createBarony",           [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleCreateBarony(c, b, u, cl); });
    add("startBaronTrack",        [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleStartBaronTrack(c, b, u, cl); });
    add("foundFreehold",          [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleFoundFreehold(c, b, u, cl); });
    add("leaveBarony",            [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleLeaveBarony(c, b, u, cl); });
    add("applyForMesneLord",      [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleApplyForMesneLord(c, b, u, cl); });
    add("getLetters",             [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetLetters(c, b, u, cl); });
    add("markLetterRead",         [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleMarkLetterRead(c, b, u, cl); });
    add("setCharacterSex",        [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSetCharacterSex(c, b, u, cl); });
    add("getAvatarPool",          [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetAvatarPool(c, b, u, cl); });
    add("getPortraitFrames",      [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetPortraitFrames(c, b, u, cl); });
    add("getSafeContent",         [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetSafeContent(c, b, u, cl); });
    add("setCharacterAvatar",     [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSetCharacterAvatar(c, b, u, cl); });
    add("tdRound",                [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleTDRound(c, b, u, cl); });
    add("weedingStart",           [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleWeedingStart(c, b, u, cl); });
    add("weedingTurn",            [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleWeedingTurn(c, b, u, cl); });
    add("getBuildingConfigs",     [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetBuildingConfigs(c, b, u, cl); });
    add("acknowledgeLandPatent",  [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleAcknowledgeLandPatent(c, b, u, cl); });
    add("acknowledgeManorIntro",  [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleAcknowledgeManorIntro(c, b, u, cl); });
    add("estimateOngoingRewards", [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleEstimateOngoingRewards(c, b, u, cl); });
    add("combatCreate",          [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleCombatCreate(c, b, u, cl); });
    add("combatJoin",            [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleCombatJoin(c, b, u, cl); });
    add("combatList",            [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleCombatList(c, b, u, cl); });
    add("combatMatchmaking",     [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleCombatMatchmaking(c, b, u, cl); });
    add("combatGetConfigs",      [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleCombatGetConfigs(c, b, u, cl); });
    add("getCombatOfferings",    [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetCombatOfferings(c, b, u, cl); });
    add("getStore",              [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetStore(c, b, u, cl); });
    add("getCosmetics",          [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetCosmetics(c, b, u, cl); });
    add("purchasePremiumItem",   [&](GameConfigCache& c, Json b, Username u, Client cl) { return handlePurchasePremiumItem(c, b, u, cl); });
    add("purchasePlatinum",      [&](GameConfigCache& c, Json b, Username u, Client cl) { return handlePurchasePlatinum(c, b, u, cl); });
    add("settlePlatinum",        [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSettlePlatinum(c, b, u, cl); });
    add("equipCosmetic",         [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleEquipCosmetic(c, b, u, cl); });
    add("deassignCosmetic",      [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleDeassignCosmetic(c, b, u, cl); });
    add("refundPremiumItem",     [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleRefundPremiumItem(c, b, u, cl); });
    add("getRetinue",            [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetRetinue(c, b, u, cl); });
    add("listRecruitCandidates", [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleListRecruitCandidates(c, b, u, cl); });
    add("hireRecruit",           [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleHireRecruit(c, b, u, cl); });
    add("setRetinuePriority",    [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSetRetinuePriority(c, b, u, cl); });
    add("getTechTrees",           [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetTechTrees(c, b, u, cl); });
    add("learnTechNode",          [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleLearnTechNode(c, b, u, cl); });
    add("startForgeOrder",        [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleStartForgeOrder(c, b, u, cl); });
    add("getRetinueGear",         [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleGetRetinueGear(c, b, u, cl); });
    add("equipGear",              [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleEquipGear(c, b, u, cl); });
    add("deassignGear",           [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleDeassignGear(c, b, u, cl); });
    add("sellItem",               [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleSellItem(c, b, u, cl); });
    add("buyGearCity",            [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleBuyGearCity(c, b, u, cl); });
    add("hireTeacher",            [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleHireTeacher(c, b, u, cl); });
    add("applyBookItem",          [&](GameConfigCache& c, Json b, Username u, Client cl) { return handleApplyBookItem(c, b, u, cl); });
    register_chat_handlers(handlers);
    register_staff_handlers(handlers);
    register_invitation_handlers(handlers);
    return handlers;
}
