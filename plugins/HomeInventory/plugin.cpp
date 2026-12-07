// plugin.cpp -- the export of the pets and the goods of the player.
//
// The game keeps its own stores in its Lua: the bag of the player, the house
// of the farm, the store of the pets and the tables that name them.  The
// scripts of the export read those stores and write the data down as JSON,
// and they are run in the Lua of the game through its own manager.
//
// The work of the plugin is small: it runs the scripts, one step per frame,
// and it writes down what they give back.  The scripts are the ones of the
// AzurLua mod "home.inventory", unchanged.
//
// DOMAIN: every call of the game runs inside the game's own thread, through
// the runtime callback of the host.  The window is another thread, and the
// two do not touch the same things: the game domain publishes a picture of
// the warehouse and the window tells it what it wants.  Nothing is held
// under a lock, for a picture is never changed once it is published.

#include "cabbird/plugin_support/automation.hpp"
#include "cabbird/sdk/cabbird_sdk.h"
#include "cabbird/sdk/cpp.hpp"
#include "cabbird/sdk/localization.hpp"
#include "cabbird/sdk/config_save_queue.hpp"

#include "HomeInventoryLuaScripts.hpp"

#include "release_assist.hpp"
#include "release_scan.hpp"

#include <nlohmann/json.hpp>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <filesystem>
#include <mutex>
#include <tuple>
#include <cstdint>
#include <deque>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace {
namespace sdk = cabbird::sdk;
using namespace cabbird::plugins;
using namespace cabbird::plugins::automation;
using sdk::Host;
using sdk::StringView;
using sdk::Succeeded;

constexpr auto kId = "cabbird.home-inventory";
constexpr auto kName = "Home Inventory";
constexpr auto kLuaManager = "Lens.Framework.Managers.LuaManager";

// The document of the settings of the plugin.
constexpr auto kConfig = "settings";

// The schema of that document.
constexpr auto kConfigSchema = R"json({
  "type": "object",
  "properties": {
    "autoRefresh": { "type": "boolean" },
    "refreshSeconds": { "type": "integer", "minimum": 5, "maximum": 300 },
    "release": { "type": "object" },
    "tierFilter": { "type": "integer", "minimum": -1, "maximum": 3 },
    "search": { "type": "string", "maxLength": 63 }
  }
})json";

struct Settings final {
    bool autoRefresh{false};
    std::uint32_t refreshSeconds{10};
    std::string release{"{}"};
    int tierFilter{-1};
    std::string search;
    std::string to_json() const {
        return nlohmann::json{{"autoRefresh", autoRefresh}, {"refreshSeconds", refreshSeconds},
            {"release", nlohmann::json::parse(release)}, {"tierFilter", tierFilter},
            {"search", search}}.dump();
    }
    void from_json(const std::string& text) {
        const auto j = nlohmann::json::parse(text);
        autoRefresh = j.value("autoRefresh", false);
        refreshSeconds = std::clamp(j.value("refreshSeconds", 10), 5, 300);
        release = j.value("release", nlohmann::json::object()).dump();
        tierFilter = std::clamp(j.value("tierFilter", -1), -1, 3);
        search = j.value("search", std::string{}).substr(0, 63);
    }
};

// What the export is doing and what it has done.
struct Report final {
    // idle, exporting, done or failed.
    std::string stage{"idle"};
    // The name of the step that runs now.
    std::string step{};
    // The number of the kinds of goods and of the pets of the last export.
    std::string goods{};
    std::string pets{};
    std::string species{};
    // The identity of the player, for the files of two accounts do not mix.
    std::string uid{};
    // Why the export failed, if it did.
    std::string error{};
    // How many times the data was written down.
    std::uint32_t exports{};

    std::string summary(const sdk::Localizer& text) const {
        if (stage == "failed") {
            const std::array<std::string_view, 1> values{error};
            return text.Format("export.summary.failed", "the export failed: {0}", values);
        }
        if (stage == "done") {
            const std::array<std::string_view, 4> values{uid, goods, pets, species};
            return text.Format("export.summary.done",
                "UID {0} · goods {1} kinds · pets {2} ({3} kinds)", values);
        }
        if (stage == "exporting" || stage == "writing") {
            const std::array<std::string_view, 1> values{step};
            return text.Format("export.summary.exporting", "the export runs: {0}", values);
        }
        // Nothing is said before there is something to say, for a text that
        // says nothing is a text that is of no use to the player.
        return {};
    }

    // The report is the same when it says the same thing.  The window reads
    // the report, and the report is published when it changes and not on
    // every frame.
    bool operator==(const Report& other) const {
        return stage == other.stage && step == other.step && goods == other.goods &&
               pets == other.pets && species == other.species && uid == other.uid &&
               error == other.error && exports == other.exports;
    }
};

// One row of the list of the pets.
struct ReleaseRow final {
    // The identity of the pet.  It names the row, for the choice of the
    // player must not move when the list of the pets does.
    std::uint64_t guid{};
    std::string name;
    // The tier of the pet, and the text of it.
    int tier{};
    // Whether the pet is of the hard tier.  A pet of that tier is never
    // given away, for the rules say that it is in use or that the player
    // has put something into it.
    bool hardProtected{false};
    std::string tierText;
    std::string reasons;
    // The name of the box of the pet.  The window gives every box a name of
    // its own, and the name tells which pet it belongs to.
    std::string checkName;
};

// The picture of the warehouse.
//
// The game domain makes it and the window reads it.  It is never changed
// once it is published, for the window may hold it while the game domain
// makes the next one.
struct ReleaseView final {
    std::uint64_t rulesVersion{};
    // Grows every time the picture is made again.
    std::uint64_t generation{};
    // Every pet of the warehouse, and not only the ones that are shown.
    std::vector<ReleaseRow> rows;
    // How many pets of the warehouse there are in every tier.
    std::uint32_t tierCounts[4]{};
    // The words of the buttons of the filter, made once when the picture is
    // made.  The window does not make them again every frame, for the making
    // of a word is an allocation and the window must not allocate.
    std::string filterLabels[5];
    // idle, scanning, ready, sending or failed.
    std::string stage{"idle"};
    std::string status{};
};

// What the window tells the game domain.
//
// The window does not touch the things of the game, for they belong to the
// game thread.  It says what it wants and the game thread does it.
struct WindowAsk final {
    // The rules of the release assistant as the player left them.
    ::homeinventory::release::Config rules;
    // Grows every time the rules change.
    std::uint64_t rulesVersion{};
    // The settings of the export.
    bool autoRefresh{false};
    std::uint32_t refreshSeconds{300};
    int tierFilter{-1};
    std::string search;
};

// The pets that are to be given away.
//
// The window asks twice, for the giving away of a pet cannot be undone.
//
// The window says which pets they are and what is to be written down about
// them.  The window does not write the log itself, for the log of the host
// takes a lock and the window must not take one.
struct ReleaseRequest final {
    std::uint64_t generation{};
    std::uint64_t rulesVersion{};
    std::vector<std::uint64_t> guids;
    // The names of the pets, in the same order.
    std::vector<std::string> names;
};

struct Context final {
    explicit Context(const CabbirdHostApiV1* host) : text(host) {}
    cabbird::sdk::Localizer text;
    const CabbirdCoreServiceV1* core{};
    const CabbirdIl2CppServiceV1* il2cpp{};
    const CabbirdUnityMetadataServiceV1* metadata{};
    const CabbirdGameLifecycleServiceV1* lifecycle{};
    CabbirdGenerationHandleV1 cleanup{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdConfigServiceV1* config{};
    const CabbirdPluginStateServiceV1* state{};
    // The worker of the host, for the files of the export are written there
    // and not in the game callback.
    const CabbirdSchedulerServiceV1* scheduler{};
    CabbirdGenerationHandleV1 window{};
    Metadata methods;
    cabbird::sdk::ConfigSaveQueue saves;
    std::wstring stateDirectory{};
    // The method that runs a piece of the Lua of the game.
    const cabbird::plugins::automation::Method* luaDoString{};
    // The step of the export that runs now.
    int step{4};
    // The time the last export ended, for the timer of the refresh.
    // When the last attempt at the export was made, and not when it
    // succeeded, for the game is not ready at the beginning and the write
    // fails then.
    ULONGLONG lastAttempt{};
    // The last data that was written down, for it is not written twice.
    std::string lastGoods;
    std::string lastPets;
    Settings settings;
    // What the export has to say.  It is made in the game domain and the
    // window reads it.
    Report report;
    // The report that was published last.  The report is published when it
    // changes and not on every frame, for the window reads it and the making
    // of a report every frame is an allocation for nothing.
    Report publishedReport;
    std::atomic<std::shared_ptr<const Report>> exportReport;
    std::atomic_bool running{false};
    std::atomic_bool requested{false};

    // The window owns the things below, for the game domain never reads
    // them and it is the only one that writes them.
    //
    // The values of the settings that the window shows and the player
    // changes.  They are told to the game domain in the ask, and the game
    // domain is the one that writes them down.
    bool uiAutoRefresh{false};
    std::uint32_t uiRefreshSeconds{10};
    // The words of the window that do not change.  They are made once, for
    // the making of a word is an allocation and the window must not
    // allocate.
    std::string labelScanPets;
    std::string labelExport;
    std::string labelSearch;
    std::string labelCancel;
    std::string labelWarning;
    std::string labelAutoRefresh;
    std::string labelRefreshSeconds;
    // The words of the rules that the player may change.
    std::string labelMinGrade;
    std::string labelLaborTop;
    std::string labelTalentTop;
    std::string labelMountSpeed;
    std::string labelProtectStarters;
    std::string labelKeepOne;
    std::string labelKeepFastest;
    std::string labelProtectSsDim;
    std::string labelProtectDoubleS;
    std::string labelProtectMatchedTalent;
    // The word of the export, and the report it was made from.  The report
    // is kept, for a report that is let go may be made again at the same
    // place and the word would be the old one.
    std::shared_ptr<const Report> summaryReport;
    std::string summaryText;

    // The release assistant.
    //
    // The pets of the warehouse are read in the game domain, and the rules
    // are worked out there too, for the list is shown in the window and the
    // window is another thread.  The two do not touch the same things: the
    // game domain publishes a picture of the warehouse and the window tells
    // it what it wants.
    ::homeinventory::release::Config releaseConfig;
    // The tables of the last scan, for the rules may be told again without
    // reading the warehouse once more.
    ::homeinventory::release::Tables releaseTables;
    std::vector<::homeinventory::release::Pet> releasePets;
    std::vector<::homeinventory::release::Verdict> releaseVerdicts;
    // The rows of the list, as the game domain has them.  They are built
    // when the scan is done and when the rules change, and not on every
    // frame.
    std::vector<ReleaseRow> releaseRows;
    // How many pets of the warehouse there are in every tier.
    std::uint32_t releaseTierCounts[4]{};
    // The version of the rules the rows were made with.  It is the version
    // the game domain has worked out, and it is not the version of the
    // window.
    std::uint64_t releaseRulesVersion{};
    // How many times the picture of the warehouse was made.
    std::uint64_t releaseGeneration{};
    // The picture of the warehouse, for the window to read.
    std::atomic<std::shared_ptr<const ReleaseView>> releaseView;
    // What the window wants, for the game domain to do.
    std::atomic<std::shared_ptr<const WindowAsk>> windowAsk;
    std::mutex exportMutex;
    std::vector<std::tuple<std::string, std::string, std::string>> pendingExports;
    bool exportWriteScheduled{};
    std::atomic_uint32_t exportsPending{0};
    std::atomic_bool exportWriteFailed{false};
    // The pets that are to be given away.
    std::atomic<std::shared_ptr<const ReleaseRequest>> releaseRequest;
    // The pets the window chose, and their names.  The window fills them and
    // puts them into the request that the game domain takes away, for the
    // game domain never reads them itself.
    std::vector<std::uint64_t> releaseChosenGuids;
    std::vector<std::string> releaseChosenNames;
    // The names of the pets that are chosen, as they are shown to the
    // player.  They are made when the button is armed.
    std::string releaseChosenNamesText;
    // idle, scanning, ready, sending or failed.
    std::string releaseStage{"idle"};
    std::string releaseStatus{};
    // The pets that are given away now, and the answer of the server.
    std::vector<std::uint64_t> releasePending;
    std::vector<std::uint64_t> releaseConfirmed;
    ULONGLONG releaseDeadline{};
    // When the answer of the server is asked for the next time.  The script
    // of the check is a piece of the Lua of the game and it is not free, so
    // it is asked for now and then and not on every frame.
    ULONGLONG releaseCheckAt{};
    std::atomic_bool releaseScanRequested{false};
    // When the scan of the warehouse is to be tried again, and until when
    // it is to be tried, for the metadata of the game is not all there
    // while the game is loading.
    ULONGLONG releaseScanRetry{};
    ULONGLONG releaseScanDeadline{};

    // The window owns the things below, for the game domain never reads
    // them and it is the only one that writes them.
    //
    // The rules as the player left them.
    ::homeinventory::release::Config releaseRules;
    // The version of the rules of the window.  It grows every time the
    // player changes one, and the game domain works the rows out again when
    // it is not the version it has.
    std::uint64_t releaseRulesWindowVersion{};
    // The pets the player chose, by their identity.
    std::unordered_set<std::uint64_t> releaseChosen;
    // The tier the list is filtered by, or -1 for all of them.
    int releaseTierFilter{-1};
    // The text the list is searched by.
    char releaseSearch[64]{};
    // The rows that are shown, and the picture they were taken from.
    std::vector<std::size_t> releaseVisible;
    std::uint64_t releaseVisibleGeneration{};
    bool releaseVisibleDirty{true};
    // Whether the pets are to be given away on the next press of the button.
    // The button asks twice, for the giving away of a pet cannot be undone.
    bool releaseArmed{false};
    // The word of the button of the release, and the number of pets it says.
    // They are made when the number changes and not every frame.
    std::string releaseLabel;
    std::size_t releaseLabelCount{~0ull};
    // Whether the button was armed the last time the word was made, for
    // the word of the two is not the same.
    bool releaseLabelArmed{false};
    // How many of the pets that were chosen are of the hard tier and are
    // not given away.
    // The pets that are chosen and are of the hard tier, and the word that
    // says how many of them there are.  The word is made when the number
    // changes and not every frame.
    std::size_t releaseBlockedCount{~0ull};
    std::string releaseBlockedLabel;
    // The word of the button that chooses every pet of the list.
    std::string selectAllLabel;
    std::size_t selectAllCount{~0ull};
    bool selectAllEvery{false};
};

// The rows of the list of the pets are built from the pets of the scan.
void BuildReleaseRows(Context& c);
void PublishReleaseView(Context& c);
void SayRelease(Context& c, const char* stage, std::string status);

// Tells the game domain what the window wants.
//
// The window and the game domain are threads of their own, and the window
// says what it wants instead of touching the things of the game.
void PublishAsk(Context& c) {
    auto ask = std::make_shared<WindowAsk>();
    ask->rules = c.releaseRules;
    ask->rulesVersion = c.releaseRulesWindowVersion;
    ask->autoRefresh = c.uiAutoRefresh;
    ask->refreshSeconds = c.uiRefreshSeconds;
    ask->tierFilter = c.releaseTierFilter;
    ask->search = c.releaseSearch;
    c.windowAsk.store(std::move(ask), std::memory_order_release);
}

inline CabbirdStatusV1 Success() { return {CABBIRD_STATUS_V1_OK, 0, {nullptr, 0}}; }

// Runs a piece of the Lua of the game and reads the string it gives back.
//
// The scripts of the export give their result in the first element of the
// array the Lua manager returns.
std::string RunLua(const Runtime& r, const cabbird::plugins::automation::Method* doString,
                   std::string_view source) {
    if (!doString) return {};
    auto& api = r.Functions();
    Root script(r, api.il2cpp_string_new(source.data()));
    if (!script.get()) return {};
    void* arguments[]{script.get()};
    cabbird::plugins::automation::Object* raw{};
    if (!r.Invoke(doString, nullptr, arguments, &raw) || raw == nullptr) return {};
    Root response(r, raw);
    if (!response.get()) return {};
    if (api.il2cpp_array_length(response.get()) == 0) return {};
    // The first element of the array is the string of the result.  It is read
    // through the array itself, for the layout of the elements is not a
    // public contract.
    Metadata methods;
    const auto* getValue = methods.Member(r, response.get(), "GetValue", "System.Object",
                                          {"System.Int32"});
    std::int32_t index = 0;
    void* indexArguments[]{&index};
    Root value(r, methods.Invoke(r, getValue, response.get(), indexArguments));
    if (!value.get()) return {};
    // The result of the script is a string, and it is read as one.  A result
    // of another kind is not read at all, for the reading of it as a string
    // would be the reading of something that is not there.
    if (!api.il2cpp_object_get_class || !api.il2cpp_class_get_type) return {};
    if (r.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(value.get()))) !=
        "System.String")
        return {};
    // The text is read by the host, for the host knows the pairs of the
    // letters that are outside the basic plane.  The text of the export is
    // a whole warehouse of pets, and it is bigger than the small limit the
    // host reads by itself.
    const auto text = r.ReadString(value.get(), 8u * 1024u * 1024u);
    if (!text || text->empty()) return {};
    return *text;
}

// The reason the server gives for a refusal, in the words of the player.
std::string ReleaseErrorText(const sdk::Localizer& text, int code) {
    switch (code) {
        case -1:
            // The server did not answer at all, for the answer of the
            // server that says nothing is not a refusal.
            return text.Text("release.status.no_answer", "the server did not answer");
        case -2:
            return text.Text("release.error.receipt", "The release could not be confirmed; read the warehouse again");
        case -3:
            return text.Text("release.error.account_changed", "Account changed; read the warehouse again");
        case 10811:
            return text.Text("release.error.not_exist", "the pet is not there");
        case 10846:
            return text.Text("release.error.not_sent", "the request did not go out");
        case 10979:
            return text.Text("release.error.cannot_release", "the pet cannot be given away");
        case 10557:
            return text.Text("release.error.too_many", "too many pets at once");
        case 10830:
            return text.Text("release.error.locked", "the pet is locked");
        case 10879:
            return text.Text("release.error.at_work", "the pet is at work");
        case 10560:
            return text.Text("release.error.on_hero", "the pet is bound to a hero");
        case 10820:
            return text.Text("release.error.in_battle", "the pet is in a battle");
        case 10561:
            return text.Text("release.error.on_the_wheel", "the pet is on the wheel of a mount");
        case 10559:
            return text.Text("release.error.of_another_kind", "the pet is of another kind");
        default: {
            // The code of the server is not known, and it is told as it is.
            const std::string number = std::to_string(code);
            const std::array<std::string_view, 1> values{number};
            return text.Format("release.error.other", "the server refused: the code is {0}", values);
        }
    }
}

std::string FieldOf(const nlohmann::json& document, const char* key) {
    const auto value = document.find(key);
    if (value == document.end()) return {};
    return value->is_string() ? value->get<std::string>() : value->dump();
}

std::string FieldOf(const std::string& json, const char* key) {
    return FieldOf(nlohmann::json::parse(json), key);
}

bool WriteExport(const Context& c, const std::string& uid, const char* name, const std::string& data) {
    // The game UID is an account directory component, never an arbitrary path.
    if (c.stateDirectory.empty() || uid.empty() || uid.find_first_not_of("0123456789") != std::string::npos)
        return false;
    const auto directory = std::filesystem::path(c.stateDirectory) / uid;
    std::filesystem::create_directories(directory);
    const auto file = directory / name;
    auto temporary = file;
    temporary += L".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        stream.write(data.data(), static_cast<std::streamsize>(data.size()));
        stream.close();
        if (stream.fail()) return false;
    }
    return MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}


// The words of a code a script of the export gives back.
//
// A script says what it could not read by a code in English, for a script
// has no words of the player.  The code is put into the words of the player
// here, before it is written to the log.
std::string ScriptErrorText(const sdk::Localizer& text, const std::string& code) {
    if (code == "no-store")
        return text.Text("export.script.no_store", "the store of the pets is not there");
    if (code == "no-list")
        return text.Text("export.script.no_list", "the list of the pets could not be read");
    if (code == "no-context")
        return text.Text("export.script.no_context",
            "the list of the pets was asked for before the step that opens it ran");
    return code;
}


void CABBIRD_CALL WriteExports(void* raw, CabbirdGenerationHandleV1) noexcept {
    auto& c = *static_cast<Context*>(raw);
    try {
        for (;;) {
            decltype(c.pendingExports) pending;
            {
                std::scoped_lock lock(c.exportMutex);
                if (c.pendingExports.empty()) { c.exportWriteScheduled = false; return; }
                pending.swap(c.pendingExports);
            }
            for (const auto& [uid, name, data] : pending) {
                bool written{};
                try { written = WriteExport(c, uid, name.c_str(), data); } catch (...) {}
                if (!written) {
                    c.exportWriteFailed.store(true, std::memory_order_release);
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                        StringView("HomeInventory: export file write failed"));
                }
                c.exportsPending.fetch_sub(1, std::memory_order_acq_rel);
            }
        }
    } catch (...) {
        c.exportWriteFailed.store(true, std::memory_order_release);
    }
}

bool QueueExport(Context& c, const std::string& uid, const char* name, std::string data) {
    std::scoped_lock lock(c.exportMutex);
    c.pendingExports.emplace_back(uid, name, std::move(data));
    c.exportsPending.fetch_add(1, std::memory_order_acq_rel);
    if (!c.exportWriteScheduled) {
        CabbirdGenerationHandleV1 task{};
        c.exportWriteScheduled = Succeeded(c.scheduler->schedule(c.scheduler->user, 0, WriteExports, &c, &task));
        if (!c.exportWriteScheduled) {
            c.pendingExports.pop_back();
            c.exportsPending.fetch_sub(1, std::memory_order_acq_rel);
            return false;
        }
    }
    return true;
}

// Whether the game has not told the plugin yet what it has, for the game
// is still loading and the metadata of it is not all there.
bool MetadataMissing(const std::string& why) {
    return why.find("type unavailable") != std::string::npos ||
           why.find("method shape unavailable") != std::string::npos;
}


// The scan of the release assistant.
//
// The pets of the warehouse are read in the game domain, and the rules are
// worked out there, for the list is shown in the window and the window is
// another thread.
CabbirdStatusV1 ReleaseScanStep(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    auto& c = *static_cast<Context*>(user);
    try {
        const Runtime runtime(*api);
        auto* manager = c.methods.Find(runtime, kLuaManager);
        // The Lua of the game has to have started, for the world is not
        // there before it has.
        const auto* started = c.methods.Resolve(runtime, manager, "IsLuaStarted", "System.Boolean",
                                                {}, true);
        if (!c.methods.Unbox<bool>(runtime, c.methods.Invoke(runtime, started), "System.Boolean")) {
            SayRelease(c, "failed", c.text.Text("release.status.no_lua",
                "the Lua of the game is not there"));
            return Success();
        }
        const auto* doString = c.methods.Resolve(runtime, manager, "DoString", "System.Object[]",
                                                 {"System.String"}, true);
        if (!doString) {
            SayRelease(c, "failed", c.text.Text("release.status.no_lua",
                "the Lua of the game is not there"));
            return Success();
        }
        const auto script = std::string(cabbird::plugins::homeinventory::scripts::krelease_scan);
        c.luaDoString = doString;
        const auto result = RunLua(runtime, doString, script);
        if (result == "more") return Success();
        if (result.empty()) {
            SayRelease(c, "failed", c.text.Text("release.status.scan_empty",
                "the scan gave nothing back"));
            return Success();
        }
        // A script that could not read the warehouse says so by a code and
        // not by the data, and the code is written to the log.
        if (result.find('{') == std::string::npos) {
            SayRelease(c, "failed", c.text.Text("release.status.scan_failed",
                "the warehouse could not be read"));
            if (c.core && c.core->log) {
                const std::string detail =
                    "KiboRelease: the warehouse could not be read: " + ScriptErrorText(c.text, result);
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
            }
            return Success();
        }
        std::vector<::homeinventory::release::Pet> pets;
        ::homeinventory::release::Tables tables;
        std::string error;
        if (!::homeinventory::release::ParseScan(result, pets, tables, error)) {
            SayRelease(c, "failed", c.text.Text("release.status.scan_failed",
                "the warehouse could not be read"));
            // The reason is written down, for a scan that could not be read
            // is of no use to the player without it.
            if (c.core && c.core->log) {
                const std::string detail =
                    "HomeInventory: the warehouse could not be read: " + error;
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
            }
            return Success();
        }
        // The data of the homestead is not always there.  The pets that are
        // at work in it are then not seen, and the scan marks every pet as
        // uncertain, so none of them is given away.  It is written down as
        // well, for it is a thing that is worth knowing.
        if (FieldOf(result, "home_read") == "false" && c.core && c.core->log) {
            const std::string detail =
                "HomeInventory: the data of the homestead could not be read, and no pet is "
                "given away until it is";
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
        }
        c.releaseTables = tables;
        const auto verdicts = ::homeinventory::release::JudgeAll(c.releaseConfig, tables, pets);
        c.releasePets = std::move(pets);
        c.releaseVerdicts = verdicts;
        c.releaseStage = "ready";
        c.releaseScanRetry = 0;
        c.releaseScanDeadline = 0;
        {
            const auto count = std::to_string(c.releasePets.size());
            const std::array<std::string_view, 1> values{count};
            c.releaseStatus = c.text.Format("release.status.warehouse",
                "the warehouse holds {0} pets", values);
        }
        BuildReleaseRows(c);
        PublishReleaseView(c);
        if (c.core && c.core->log) {
            std::size_t counts[4]{};
            for (const auto& verdict : verdicts) {
                switch (verdict.tier) {
                    case ::homeinventory::release::Tier::HardProtect: ++counts[0]; break;
                    case ::homeinventory::release::Tier::ValueProtect: ++counts[1]; break;
                    case ::homeinventory::release::Tier::FodderOptional: ++counts[2]; break;
                    case ::homeinventory::release::Tier::SafeRelease: ++counts[3]; break;
                }
            }
            const std::string detail = "HomeInventory: the release assistant read " +
                std::to_string(c.releasePets.size()) + " pets: " + std::to_string(counts[0]) +
                " hard, " + std::to_string(counts[1]) + " value, " + std::to_string(counts[2]) +
                " fodder, " + std::to_string(counts[3]) + " safe";
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
            // The reasons of the first level, and how many there are of each.
            // They are the ones that tell a rule that is too wide from a rule
            // that is right.
            std::map<std::string, std::size_t> byReason;
            for (const auto& verdict : verdicts) {
                if (verdict.tier != ::homeinventory::release::Tier::HardProtect) continue;
                for (const auto& reason : verdict.reasons) ++byReason[reason.key];
            }
            for (const auto& entry : byReason) {
                const std::string line = "HomeInventory: the reason " + entry.first + " holds " +
                    std::to_string(entry.second) + " pets";
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(line));
            }
            // What could not be read, and how many pets are held back for
            // it.  A player who sees that every pet is protected finds the
            // field that was not read here.
            std::map<std::string, std::size_t> byField;
            std::size_t unread = 0;
            for (const auto& pet : c.releasePets) {
                if (!pet.uncertain) continue;
                ++unread;
                for (const auto& field : pet.uncertainReasons) ++byField[field];
            }
            if (unread != 0) {
                const std::string line = "KiboRelease: " + std::to_string(unread) +
                    " pets are held back because something about them could not be read";
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(line));
                for (const auto& entry : byField) {
                    const std::string why = "KiboRelease: the field " + entry.first +
                        " was not read on " + std::to_string(entry.second) + " pets";
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(why));
                }
            }
        }
        return Success();
    } catch (const std::exception& e) {
        const std::string why = e.what();
        // The metadata of the game is not all there while the game is
        // loading, and the scan waits for it instead of failing.
        if (MetadataMissing(why)) {
            if (c.releaseScanDeadline == 0) c.releaseScanDeadline = GetTickCount64() + 30000;
            c.releaseScanRetry = GetTickCount64() + 1000;
            SayRelease(c, "scanning", c.text.Text("release.status.waiting_game",
                "the game is still loading, the warehouse is read again in a moment"));
            return Success();
        }
        SayRelease(c, "failed", c.text.Text("release.status.unexpected", "unexpected failure"));
        if (c.core && c.core->log) {
            const std::string detail =
                std::string("HomeInventory: the scan of the warehouse failed: ") + why;
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
        }
        return Success();
    } catch (...) {
        SayRelease(c, "failed", c.text.Text("release.status.unexpected", "unexpected failure"));
        return Success();
    }
}

// Gives the pets that were chosen away.
//
// The message of the game is sent in the Lua of the game, and the answer of
// the server is read with the script of the check, the same way the answer of
// a catch is read.
CabbirdStatusV1 ReleaseDoStep(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    auto& c = *static_cast<Context*>(user);
    try {
        const Runtime runtime(*api);
        auto* manager = c.methods.Find(runtime, kLuaManager);
        // The Lua of the game has to have started, for the world is not
        // there before it has.
        const auto* started = c.methods.Resolve(runtime, manager, "IsLuaStarted", "System.Boolean",
                                                {}, true);
        if (!c.methods.Unbox<bool>(runtime, c.methods.Invoke(runtime, started), "System.Boolean")) {
            SayRelease(c, "failed", c.text.Text("release.status.no_lua",
                "the Lua of the game is not there"));
            return Success();
        }
        const auto* doString = c.methods.Resolve(runtime, manager, "DoString", "System.Object[]",
                                                 {"System.String"}, true);
        if (!doString) {
            SayRelease(c, "failed", c.text.Text("release.status.no_lua",
                "the Lua of the game is not there"));
            return Success();
        }
        c.luaDoString = doString;
        const auto pending = c.releasePending;
        c.releaseConfirmed.clear();
        {
            const auto count = std::to_string(pending.size());
            const std::array<std::string_view, 1> values{count};
            SayRelease(c, "sending", c.text.Format("release.status.sending",
                "the game is asked to give {0} pets away", values));
        }
        // The ids of the pets are given to the script as they are, for they
        // are sixty-four bits and they must not go through a float.
        std::string ids;
        for (const auto guid : pending) {
            if (!ids.empty()) ids += ",";
            ids += std::to_string(guid);
        }
        std::string script = std::string(cabbird::plugins::homeinventory::scripts::krelease_do);
        const auto at = script.find("SCRIPT_IDS");
        if (at != std::string::npos) script.replace(at, 10, ids);
        const auto result = RunLua(runtime, doString, script);
        if (c.core && c.core->log) {
            const std::string detail = "HomeInventory: the release of the pets: " + result;
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
        }
        if (result.empty() || result.rfind("asked", 0) != 0) {
            SayRelease(c, "failed", c.text.Text("release.status.not_taken",
                "the game did not take the request"));
            return Success();
        }
        // The budget of the script of the release: twelve seconds and five
        // for every group of ten pets.  The script has a budget of its own
        // and it is the one that says when the request is over, for the
        // plugin that waits less than it would say that the server did not
        // answer while the server is answering.
        const auto seconds = 15 + pending.size() * 12;
        c.releaseDeadline = GetTickCount64() + static_cast<ULONGLONG>(seconds) * 1000;
        // The answer is asked for at once, and then now and then.
        c.releaseCheckAt = 0;
        return Success();
    } catch (const std::exception& e) {
        SayRelease(c, "failed", c.text.Text("release.status.unexpected", "unexpected failure"));
        if (c.core && c.core->log) {
            const std::string detail =
                std::string("HomeInventory: the release of the pets failed: ") + e.what();
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
        }
        return Success();
    } catch (...) {
        SayRelease(c, "failed", c.text.Text("release.status.unexpected", "unexpected failure"));
        return Success();
    }
}


template<class T>
bool ReceiptNumber(std::string_view text, T& number) {
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
    return error == std::errc{} && end == text.data() + text.size();
}

// Accept only exact, cumulative GUID receipts from this selection. A timeout
// still applies removals confirmed by earlier successful callbacks and store reads.
void ApplyReleaseReceipt(Context& c, std::string_view result) {
    std::vector<std::string_view> parts;
    for (std::size_t at = 0;;) {
        const auto bar = result.find('|', at);
        parts.push_back(result.substr(at, bar == result.npos ? bar : bar - at));
        if (bar == result.npos) break;
        at = bar + 1;
    }
    if (c.releasePending.empty()) return;
    int code{};
    std::size_t count{}, asked{};
    bool valid = parts.size() == 6 && (parts[0] == "true" || parts[0] == "false") &&
        ReceiptNumber(parts[1], code) && ReceiptNumber(parts[2], count) &&
        ReceiptNumber(parts[3], asked) && asked == c.releasePending.size();
    const std::unordered_set<std::uint64_t> selected(c.releasePending.begin(), c.releasePending.end());
    std::unordered_set<std::uint64_t> receipts;
    std::vector<std::uint64_t> gone;
    if (valid && !parts[5].empty()) {
        for (std::size_t at = 0; at < parts[5].size();) {
            const auto comma = parts[5].find(',', at);
            const auto piece = parts[5].substr(at, comma == result.npos ? comma : comma - at);
            std::uint64_t guid{};
            if (!ReceiptNumber(piece, guid) ||
                !selected.contains(guid) || !receipts.insert(guid).second) { valid = false; break; }
            gone.push_back(guid);
            if (comma == result.npos) break;
            at = comma + 1;
            if (at == parts[5].size()) valid = false;
        }
    }
    valid = valid && count == gone.size();
    for (const auto guid : c.releaseConfirmed)
        if (!receipts.contains(guid)) valid = false;
    if (valid) c.releaseConfirmed = std::move(gone);
    if (!valid || parts[0] != "true") {
        if (GetTickCount64() < c.releaseDeadline) return;
        code = -1;
    }
    if (code == 0 && c.releaseConfirmed.size() != c.releasePending.size()) code = -2;
    const auto given = c.releaseConfirmed.size();
    c.releaseStage = code == 0 || (code > 0 && given != 0) ? "ready" : "failed";
    if (code == 0) {
        c.releaseStatus = c.text.Format("release.done", "Released {0} pets",
            std::array<std::string_view, 1>{std::to_string(given)});
    } else {
        const auto reason = ReleaseErrorText(c.text, code);
        c.releaseStatus = given == 0 ? reason : c.text.Format("release.partial",
            "Released {0} pets; remaining pets were not released: {1}",
            std::array<std::string_view, 2>{std::to_string(given), reason});
    }
    const std::unordered_set<std::uint64_t> removed(c.releaseConfirmed.begin(), c.releaseConfirmed.end());
    std::erase_if(c.releasePets, [&removed](const auto& pet) {
        return removed.contains(pet.guid);
    });
    c.releasePending.clear();
    c.releaseConfirmed.clear();
    c.releaseDeadline = 0;
    c.releaseVerdicts = ::homeinventory::release::JudgeAll(c.releaseConfig, c.releaseTables, c.releasePets);
    BuildReleaseRows(c);
    PublishReleaseView(c);
    if (c.core && c.core->log) {
        const auto detail = "HomeInventory: the release of the pets: " + c.releaseStatus;
        c.core->log(c.core->user,
            code == 0 ? CABBIRD_CORE_LOG_LEVEL_V1_INFO : CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
            StringView(detail));
    }
}

CabbirdStatusV1 ReleaseCheckStep(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    auto& c = *static_cast<Context*>(user);
    try {
        const Runtime runtime(*api);
        auto* manager = c.methods.Find(runtime, kLuaManager);
        const auto* doString = c.methods.Resolve(runtime, manager, "DoString", "System.Object[]",
                                                 {"System.String"}, true);
        const auto result = doString ? RunLua(runtime, doString,
            cabbird::plugins::homeinventory::scripts::krelease_check) : std::string{};
        ApplyReleaseReceipt(c, result);
    } catch (...) {
        // Even if Lua becomes unavailable, retain receipts from earlier groups.
        try { ApplyReleaseReceipt(c, {}); } catch (...) {}
    }
    return Success();
}

// The text of a reason of the rules.
//
// The rules name their texts by a key, for the key is known at the run and
// not at the compile.  The catalog of the plugin has the Chinese of every
// reason, and the English of it is the fallback of the call.
std::string ReasonText(const sdk::Localizer& text, const std::string& key,
                        const std::vector<std::string_view>& arguments) {
    if (key == "release.reason.exempt_box")
        return text.Text("release.reason.exempt_box", "a house that is not looked at");
    if (key == "release.reason.ranch")
        return text.Text("release.reason.ranch", "at work in the pasture");
    if (key == "release.reason.home")
        return text.Text("release.reason.home", "at work in the homestead");
    if (key == "release.reason.show")
        return text.Text("release.reason.show", "on a stand");
    if (key == "release.reason.hero")
        return text.Text("release.reason.hero", "bound to a hero");
    if (key == "release.reason.roulette")
        return text.Text("release.reason.roulette", "on the wheel of a mount");
    if (key == "release.reason.locked")
        return text.Text("release.reason.locked", "locked");
    if (key == "release.reason.special")
        return text.Text("release.reason.special", "of another colour");
    if (key == "release.reason.talent_unprotected") {
        const std::array<std::string_view, 2> values{arguments.size() > 0 ? arguments[0] : "",
                                                    arguments.size() > 1 ? arguments[1] : ""};
        return text.Format("release.reason.talent_unprotected",
            "a talent of the third level that fits its work (not in the best {0}, the protection is off): {1}",
            values);
    }
    if (key == "release.reason.fed")
        return text.Text("release.reason.fed", "a fruit was given for it");
    if (key == "release.reason.raised")
        return text.Text("release.reason.raised", "it was raised by hand");
    if (key == "release.reason.starter")
        return text.Text("release.reason.starter", "one of the first pets of the game");
    if (key == "release.reason.whitelist")
        return text.Text("release.reason.whitelist", "of a species that is kept");
    if (key == "release.reason.game_says_no")
        return text.Text("release.reason.game_says_no", "the game says it cannot be given away");
    if (key == "release.reason.uncertain")
        return text.Text("release.reason.uncertain", "something about it could not be read");
    if (key == "release.reason.protected_name")
        return text.Text("release.reason.protected_name", "the player keeps it");
    if (key == "release.reason.ss")
        return text.Text("release.reason.ss", "of SS or SSS");
    if (key == "release.reason.doubles")
        return text.Text("release.reason.doubles", "of two S or better");
    if (key == "release.reason.fastest")
        return text.Text("release.reason.fastest", "the fastest mount of its species");
    if (key == "release.reason.one_gold")
        return text.Text("release.reason.one_gold", "one gold word");
    if (key == "release.reason.one_s")
        return text.Text("release.reason.one_s", "of one S");
    if (key == "release.reason.last_of_species")
        return text.Text("release.reason.last_of_species", "the last one of its species");
    if (key == "release.reason.favor" && arguments.size() >= 1) {
        const std::array<std::string_view, 1> values{arguments[0]};
        return text.Format("release.reason.favor", "favour {0}", values);
    }
    if (key == "release.reason.grade" && arguments.size() >= 1) {
        const std::array<std::string_view, 1> values{arguments[0]};
        return text.Format("release.reason.grade", "grade {0}", values);
    }
    if (key == "release.reason.gold" && arguments.size() >= 1) {
        const std::array<std::string_view, 1> values{arguments[0]};
        return text.Format("release.reason.gold", "{0} gold words", values);
    }
    if (key == "release.reason.labor" && arguments.size() >= 3) {
        const std::array<std::string_view, 3> values{arguments[0], arguments[1], arguments[2]};
        return text.Format("release.reason.labor", "{0} of the best {1} of the warehouse ({2})", values);
    }
    if (key == "release.reason.talent" && arguments.size() >= 1) {
        const std::array<std::string_view, 1> values{arguments[0]};
        return text.Format("release.reason.talent", "a talent of the third level: {0}", values);
    }
    if (key == "release.reason.talent_function" && arguments.size() >= 1) {
        const std::array<std::string_view, 1> values{arguments[0]};
        return text.Format("release.reason.talent_function", "a talent of its own: {0} Lv.3", values);
    }
    if (key == "release.reason.talent_weak" && arguments.size() >= 2) {
        const std::array<std::string_view, 2> values{arguments[0], arguments[1]};
        return text.Format("release.reason.talent_weak",
            "a talent of the third level, not of the best {0}: {1}", values);
    }
    if (key == "release.reason.mount_speed" && arguments.size() >= 1) {
        const std::array<std::string_view, 1> values{arguments[0]};
        return text.Format("release.reason.mount_speed", "a fast mount ({0}%)", values);
    }
    return key;
}

// The text of the tier of a pet.
std::string TierText(const sdk::Localizer& text, ::homeinventory::release::Tier tier) {
    switch (tier) {
        case ::homeinventory::release::Tier::HardProtect:
            return text.Text("release.tier.hard_protect", "hard protect");
        case ::homeinventory::release::Tier::ValueProtect:
            return text.Text("release.tier.value_protect", "value protect");
        case ::homeinventory::release::Tier::FodderOptional:
            return text.Text("release.tier.fodder_optional", "fodder");
        case ::homeinventory::release::Tier::SafeRelease:
            return text.Text("release.tier.safe_release", "safe to give away");
    }
    return text.Text("release.tier.safe_release", "safe to give away");
}

// Builds the rows of the list from the pets of the scan.
//
// The rows are built once and not on every frame, for there are hundreds of
// pets and the window is drawn many times a second.  Every pet of the
// warehouse is in the rows, and the window shows the ones that are wanted.
void BuildReleaseRows(Context& c) {
    std::vector<ReleaseRow> rows;
    std::uint32_t counts[4]{};
    const auto tierOf = [](::homeinventory::release::Tier tier) {
        switch (tier) {
            case ::homeinventory::release::Tier::HardProtect: return 0;
            case ::homeinventory::release::Tier::ValueProtect: return 1;
            case ::homeinventory::release::Tier::FodderOptional: return 2;
            case ::homeinventory::release::Tier::SafeRelease: return 3;
        }
        return 3;
    };
    for (std::size_t index = 0; index < c.releasePets.size(); ++index) {
        const auto tier = tierOf(c.releaseVerdicts[index].tier);
        ++counts[tier];
        ReleaseRow row;
        row.guid = c.releasePets[index].guid;
        row.name = c.releasePets[index].name;
        row.tier = tier;
        row.hardProtected =
            c.releaseVerdicts[index].tier == ::homeinventory::release::Tier::HardProtect;
        row.tierText = TierText(c.text, c.releaseVerdicts[index].tier);
        std::string reasons;
        for (const auto& reason : c.releaseVerdicts[index].reasons) {
            if (!reasons.empty()) reasons += " / ";
            std::vector<std::string_view> arguments;
            arguments.reserve(reason.arguments.size());
            for (const auto& argument : reason.arguments) arguments.push_back(argument);
            reasons += ReasonText(c.text, reason.key, arguments);
        }
        row.reasons = reasons;
        row.checkName = "##rel" + std::to_string(row.guid);
        rows.push_back(std::move(row));
    }
    c.releaseRows = std::move(rows);
    for (int index = 0; index < 4; ++index) c.releaseTierCounts[index] = counts[index];
}

// Publishes the picture of the warehouse for the window to read.
//
// A picture is never changed once it is published, for the window may hold
// it while the game domain makes the next one.
void PublishReleaseView(Context& c) {
    auto view = std::make_shared<ReleaseView>();
    view->generation = ++c.releaseGeneration;
    view->rulesVersion = c.releaseRulesVersion;
    view->rows = c.releaseRows;
    for (int index = 0; index < 4; ++index) view->tierCounts[index] = c.releaseTierCounts[index];
    view->stage = c.releaseStage;
    view->status = c.releaseStatus;
    // The words of the buttons of the filter are made here, once for the
    // picture, and not in the window every frame.
    {
        const auto& counts = view->tierCounts;
        const std::string all = std::to_string(counts[0] + counts[1] + counts[2] + counts[3]);
        const std::string hard = std::to_string(counts[0]);
        const std::string value = std::to_string(counts[1]);
        const std::string fodder = std::to_string(counts[2]);
        const std::string safe = std::to_string(counts[3]);
        const std::array<std::string_view, 1> allArgs{all};
        const std::array<std::string_view, 1> hardArgs{hard};
        const std::array<std::string_view, 1> valueArgs{value};
        const std::array<std::string_view, 1> fodderArgs{fodder};
        const std::array<std::string_view, 1> safeArgs{safe};
        view->filterLabels[0] = c.text.Format("release.filter.all", "All {0}", allArgs);
        view->filterLabels[1] = c.text.Format("release.filter.hard_protect", "hard protect {0}", hardArgs);
        view->filterLabels[2] = c.text.Format("release.filter.value_protect", "value protect {0}", valueArgs);
        view->filterLabels[3] = c.text.Format("release.filter.fodder_optional", "fodder {0}", fodderArgs);
        view->filterLabels[4] = c.text.Format("release.filter.safe_release", "safe to give away {0}", safeArgs);
    }
    c.releaseView.store(std::move(view), std::memory_order_release);
}

// Says what the release assistant is doing now, and shows it to the window.
void SayRelease(Context& c, const char* stage, std::string status) {
    c.releaseStage = stage;
    c.releaseStatus = std::move(status);
    PublishReleaseView(c);
}

// The panel of the release assistant.
//
// The pets of the warehouse are shown with the tier the rules gave them and
// the reasons of it, and the ones that are chosen are given away when the
// player says so.
//
// The window is a thread of its own.  It reads the picture the game domain
// published and it tells the game domain what it wants, and it touches
// nothing else.
void DrawRelease(Context& c, const CabbirdUiServiceV1* ui) {
    const auto view = c.releaseView.load(std::memory_order_acquire);
    if (!view) return;
    const auto stage = view->stage;

    // The rows that are shown: the tier that is wanted and the name that is
    // searched for.  They are found again when the picture changes or when
    // the player asks for another list.
    const auto findVisible = [&c, &view]() {
        c.releaseVisible.clear();
        // The search is a buffer of its own, and it ends with a zero, for
        // the window must not make a string of it every frame.
        const std::string_view search(c.releaseSearch);
        for (std::size_t index = 0; index < view->rows.size(); ++index) {
            const auto& row = view->rows[index];
            if (c.releaseTierFilter >= 0 && row.tier != c.releaseTierFilter) continue;
            if (!search.empty() && row.name.find(search) == std::string::npos) continue;
            c.releaseVisible.push_back(index);
        }
        c.releaseVisibleGeneration = view->generation;
        c.releaseVisibleDirty = false;
    };
    if (c.releaseVisibleDirty || c.releaseVisibleGeneration != view->generation) {
        // The choice of the player is of the pets that are there.
        std::unordered_set<std::uint64_t> present;
        for (const auto& row : view->rows) present.insert(row.guid);
        for (auto it = c.releaseChosen.begin(); it != c.releaseChosen.end();) {
            if (present.count(*it) == 0) it = c.releaseChosen.erase(it);
            else ++it;
        }
        // The names of the pets that were to be given away are of a list
        // that is not there any more.
        c.releaseArmed = false;
        c.releaseChosenGuids.clear();
        c.releaseChosenNames.clear();
        c.releaseChosenNamesText.clear();
        findVisible();
    }

    if (ui->button_enabled && ui->button_enabled(ui->user,
            StringView(c.labelScanPets),
            0.0f, 0.0f, stage != "scanning" && stage != "sending")) {
        c.releaseScanRequested.store(true, std::memory_order_release);
    }
    if (!view->status.empty()) ui->text(ui->user, StringView(view->status));

    // The rules the player may change.
    //
    // The rules are told to the game domain, for the pets of the warehouse
    // are worked out there, and the game domain publishes the rows again.
    const auto rulesChanged = [&c]() {
        ++c.releaseRulesWindowVersion;
        PublishAsk(c);
    };
    if (ui->input_uint32 && ui->checkbox) {
        auto grade = static_cast<std::uint32_t>(c.releaseRules.minGradeRank);
        if (ui->input_uint32(ui->user, StringView(c.labelMinGrade), &grade, 1, 1)) {
            if (grade >= 1 && grade <= 9) {
                c.releaseRules.minGradeRank = static_cast<int>(grade);
                rulesChanged();
            }
        }
        auto labor = static_cast<std::uint32_t>(c.releaseRules.laborTopN);
        if (ui->input_uint32(ui->user, StringView(c.labelLaborTop), &labor, 1, 1)) {
            if (labor >= 1 && labor <= 50) {
                c.releaseRules.laborTopN = static_cast<int>(labor);
                rulesChanged();
            }
        }
        auto talent = static_cast<std::uint32_t>(c.releaseRules.matchedTalentLaborTopN);
        if (ui->input_uint32(ui->user, StringView(c.labelTalentTop), &talent, 1, 5)) {
            if (talent >= 1 && talent <= 50) {
                c.releaseRules.matchedTalentLaborTopN = static_cast<int>(talent);
                rulesChanged();
            }
        }
        auto speed = static_cast<std::uint32_t>(c.releaseRules.minMountSpeedCoeff);
        if (ui->input_uint32(ui->user, StringView(c.labelMountSpeed), &speed, 1, 100)) {
            if (speed >= 100 && speed <= 20000) {
                c.releaseRules.minMountSpeedCoeff = static_cast<int>(speed);
                rulesChanged();
            }
        }
        auto starters = c.releaseRules.protectStarters ? 1 : 0;
        if (ui->checkbox(ui->user, StringView(c.labelProtectStarters), &starters)) {
            c.releaseRules.protectStarters = starters != 0;
            rulesChanged();
        }
        auto one = c.releaseRules.keepOnePerSpecies ? 1 : 0;
        if (ui->checkbox(ui->user, StringView(c.labelKeepOne), &one)) {
            c.releaseRules.keepOnePerSpecies = one != 0;
            rulesChanged();
        }
        auto fastest = c.releaseRules.protectFastestPerMount ? 1 : 0;
        if (ui->checkbox(ui->user, StringView(c.labelKeepFastest), &fastest)) {
            c.releaseRules.protectFastestPerMount = fastest != 0;
            rulesChanged();
        }
        auto ssDim = c.releaseRules.protectSSDim ? 1 : 0;
        if (ui->checkbox(ui->user, StringView(c.labelProtectSsDim), &ssDim)) {
            c.releaseRules.protectSSDim = ssDim != 0;
            rulesChanged();
        }
        auto doubleS = c.releaseRules.protectDoubleS ? 1 : 0;
        if (ui->checkbox(ui->user, StringView(c.labelProtectDoubleS), &doubleS)) {
            c.releaseRules.protectDoubleS = doubleS != 0;
            rulesChanged();
        }
        auto matched = c.releaseRules.protectMatchedLv3Talent ? 1 : 0;
        if (ui->checkbox(ui->user, StringView(c.labelProtectMatchedTalent), &matched)) {
            c.releaseRules.protectMatchedLv3Talent = matched != 0;
            rulesChanged();
        }
    }

    {
        // Only the pets that may be given away are counted, for a pet of
        // the hard tier is not given away and the number of the button must
        // not be one that is bigger than what the button does.
        std::size_t marked = 0;
        std::size_t blocked = 0;
        for (const auto index : c.releaseVisible) {
            const auto& row = view->rows[index];
            if (c.releaseChosen.count(row.guid) == 0) continue;
            if (row.hardProtected) ++blocked;
            else ++marked;
        }
        const auto canRelease = marked != 0 && stage == "ready" &&
            view->rulesVersion == c.releaseRulesWindowVersion && !c.releaseRequest.load(std::memory_order_acquire);
        // The word of the button is made once and is kept, for the making
        // of a word is an allocation and the window must not allocate.  It
        // is made again when the button changes its meaning, for the word
        // of the two is not the same.
        if (c.releaseLabelCount != marked || c.releaseLabelArmed != c.releaseArmed) {
            c.releaseLabelCount = marked;
            c.releaseLabelArmed = c.releaseArmed;
            const auto count = std::to_string(marked);
            const std::array<std::string_view, 1> arguments{count};
            c.releaseLabel = c.releaseArmed
                ? c.text.Format("action.release_confirm", "Confirm the release ({0})", arguments)
                : c.text.Format("action.release_selected", "Release ({0})", arguments);
        }
        // The word of the note about the pets that are left out is made once
        // and is kept, for the same reason.
        if (c.releaseBlockedCount != blocked) {
            c.releaseBlockedCount = blocked;
            if (blocked == 0) {
                c.releaseBlockedLabel.clear();
            } else {
                const auto count = std::to_string(blocked);
                const std::array<std::string_view, 1> arguments{count};
                c.releaseBlockedLabel = c.text.Format("release.warning.protected",
                    "{0} pets of the hard tier are not given away", arguments);
            }
        }
        if (!c.releaseBlockedLabel.empty()) {
            ui->text(ui->user, StringView(c.releaseBlockedLabel));
        }
        const auto& label = c.releaseLabel;
        if (ui->button && canRelease) {
            const auto pressed = ui->button(ui->user, StringView(label), 0.0f, 0.0f);
            if (pressed) {
                if (!c.releaseArmed) {
                    // The first press: the pets that are to be given away are
                    // named, and the button asks for the second press.
                    //
                    // The names are put into the buffers of the context and
                    // are read there by the game domain, which is the one
                    // that writes the log down.
                    c.releaseChosenGuids.clear();
                    c.releaseChosenNames.clear();
                    for (const auto index : c.releaseVisible) {
                        const auto& row = view->rows[index];
                        if (c.releaseChosen.count(row.guid) == 0) continue;
                        // A pet of the hard tier is never given away, and
                        // the rules say why it is of that tier.
                        if (row.hardProtected) continue;
                        c.releaseChosenGuids.push_back(row.guid);
                        c.releaseChosenNames.push_back(row.name);
                    }
                    c.releaseArmed = true;
                    c.releaseChosenNamesText.clear();
                    for (const auto& name : c.releaseChosenNames) {
                        if (!c.releaseChosenNamesText.empty()) c.releaseChosenNamesText += ", ";
                        c.releaseChosenNamesText += name;
                    }
                } else {
                    // The second press: the pets are given away.
                    c.releaseArmed = false;
                    if (!c.releaseChosenGuids.empty()) {
                        auto request = std::make_shared<ReleaseRequest>();
                        request->generation = view->generation;
                        request->rulesVersion = c.releaseRulesWindowVersion;
                        request->guids = c.releaseChosenGuids;
                        request->names = c.releaseChosenNames;
                        c.releaseRequest.store(std::move(request), std::memory_order_release);
                    }
                }
            }
        }
        if (c.releaseArmed) {
            ui->text(ui->user, StringView(c.labelWarning));
            // The names of the pets are made once, when the button is armed,
            // and are kept, for the window must not make a string of them
            // every frame.  They are wrapped, for there may be many of them.
            if (ui->text_wrapped) ui->text_wrapped(ui->user, StringView(c.releaseChosenNamesText));
            else ui->text(ui->user, StringView(c.releaseChosenNamesText));
            // The button that takes the asking back, for the player may
            // change their mind before the second press.
            if (ui->button) {
                if (ui->same_line) ui->same_line(ui->user, 0.0f, 6.0f);
                if (ui->button(ui->user, StringView(c.labelCancel), 0.0f, 0.0f)) {
                    c.releaseArmed = false;
                    c.releaseChosenGuids.clear();
                    c.releaseChosenNames.clear();
                    c.releaseChosenNamesText.clear();
                }
            }
        }
    }

    // The filter of the list: the tier, and the name.
    {
        int filter = c.releaseTierFilter;
        // The search is a buffer of its own, and it ends with a zero, for
        // the window must not make a string of it every frame.
        const std::string_view search(c.releaseSearch);
        bool changed = false;
        if (ui->button_selected) {
            // The buttons of the filter, one for the whole list and one for
            // every tier of it.  Every one of them says how many there are.
            // The words come from the picture, for the window must not make
            // a word of its own every frame.
            const auto press = [&](const std::string& label, int wanted, int value) {
                if (ui->same_line) ui->same_line(ui->user, 0.0f, 6.0f);
                if (ui->button_selected(ui->user, StringView(label), 0.0f, 0.0f, wanted, 1)) {
                    filter = value;
                    changed = true;
                }
            };
            if (ui->button_selected(ui->user, StringView(view->filterLabels[0]), 0.0f, 0.0f, filter < 0, 1)) {
                filter = -1;
                changed = true;
            }
            press(view->filterLabels[1], filter == 0, 0);
            press(view->filterLabels[2], filter == 1, 1);
            press(view->filterLabels[3], filter == 2, 2);
            press(view->filterLabels[4], filter == 3, 3);
        }
        // The button that chooses every pet of the list that is shown, and
        // the one that takes the choice away again.
        //
        // It chooses the pets that may be given away.  A pet of the hard
        // tier is in use, or the player has put something into it, or
        // something about it could not be read, and it is not chosen.  A
        // pet of the other tiers is chosen, for the player asked for a
        // way to choose many at once, and the tiers are what the list
        // shows for the player to take away a pet before the second press.
        if (ui->button) {
            std::size_t offered = 0;
            std::size_t picked = 0;
            for (const auto index : c.releaseVisible) {
                const auto& row = view->rows[index];
                if (row.hardProtected) continue;
                ++offered;
                if (c.releaseChosen.count(row.guid) != 0) ++picked;
            }
            const auto every = offered != 0 && picked == offered;
            // The word of the button is made once and is kept, for the making
            // of a word is an allocation and the window must not allocate.
            if (c.selectAllCount != offered || c.selectAllEvery != every) {
                c.selectAllCount = offered;
                c.selectAllEvery = every;
                const auto count = std::to_string(offered);
                const std::array<std::string_view, 1> countView{count};
                c.selectAllLabel = every
                    ? c.text.Format("release.clear_all", "Clear the choice ({0})", countView)
                    : c.text.Format("release.select_all", "Choose every one ({0})", countView);
            }
            const auto& label = c.selectAllLabel;
            if (offered != 0) {
                if (ui->same_line) ui->same_line(ui->user, 0.0f, 6.0f);
                if (ui->button(ui->user, StringView(label), 0.0f, 0.0f)) {
                    for (const auto index : c.releaseVisible) {
                        const auto& row = view->rows[index];
                        if (every) {
                            c.releaseChosen.erase(row.guid);
                            continue;
                        }
                        // The button chooses every pet that may be given
                        // away.  A pet of the hard tier is not one of them.
                        if (row.hardProtected) continue;
                        c.releaseChosen.insert(row.guid);
                    }
                    // The choice is not the one that was armed, for it is a
                    // different one now.
                    c.releaseArmed = false;
                }
            }
        }
        if (ui->input_text) {
            char buffer[64]{};
            std::memcpy(buffer, c.releaseSearch, sizeof(buffer));
            if (ui->input_text(ui->user, StringView(c.labelSearch),
                    buffer, sizeof(buffer), 0)) {
                std::memcpy(c.releaseSearch, buffer, sizeof(buffer));
                changed = true;
            }
        }
        if (changed) {
            c.releaseTierFilter = filter;
            PublishAsk(c);
            c.releaseVisibleDirty = true;
            // The list is another one, and so is the choice that was armed.
            c.releaseArmed = false;
            findVisible();
        }
    }

    // The list of the pets.
    if (c.releaseVisible.empty()) return;

    // The list is in a child of its own, for it is long and it must be able
    // to be read without moving the rest of the window.  The height is a
    // number of its own, for a child that fills the rest of a window that is
    // already full is a child of nothing.
    const auto child = ui->begin_child && ui->end_child;
    if (child) ui->begin_child(ui->user, StringView("homeinventory-list"), 0.0f, 240.0f, 0);
    if (ui->begin_table && ui->table_next_row && ui->table_next_column && ui->end_table) {
        if (ui->begin_table(ui->user, StringView("homeinventory-grid"), 4,
                CABBIRD_UI_TABLE_V1_SIZING_STRETCH_PROP, 0, 0)) {
            for (const auto index : c.releaseVisible) {
                const auto& row = view->rows[index];
                ui->table_next_row(ui->user);
                ui->table_next_column(ui->user);
                auto picked = c.releaseChosen.count(row.guid) != 0 ? 1 : 0;
                // The name of the box is the identity of the pet, for the
                // window must not make a name of its own every frame.  The
                // name is made in the picture of the warehouse.
                if (ui->checkbox(ui->user, StringView(row.checkName), &picked)) {
                    if (picked) c.releaseChosen.insert(row.guid);
                    else c.releaseChosen.erase(row.guid);
                    // The choice is not the one that was armed, for it is a
                    // different one now.  The second press must give away
                    // what the player sees and not what the player saw
                    // before.
                    c.releaseArmed = false;
                }
                ui->table_next_column(ui->user);
                ui->text(ui->user, StringView(row.name));
                ui->table_next_column(ui->user);
                ui->text(ui->user, StringView(row.tierText));
                ui->table_next_column(ui->user);
                ui->text(ui->user, StringView(row.reasons));
            }
            ui->end_table(ui->user);
        }
    }
    if (child) ui->end_child(ui->user);
}

// The one step of the export that runs now.
CabbirdStatusV1 ExportStep(void* user, const CabbirdIl2CppApiV1* api) noexcept {
    auto& c = *static_cast<Context*>(user);
    try {
        c.lastAttempt = GetTickCount64();
        const Runtime runtime(*api);
        // The manager of the Lua of the game, and the check that the Lua has
        // started at all.
        auto* manager = c.methods.Find(runtime, kLuaManager);
        const auto* started = c.methods.Resolve(runtime, manager, "IsLuaStarted", "System.Boolean",
                                                {}, true);
        if (!c.methods.Unbox<bool>(runtime, c.methods.Invoke(runtime, started), "System.Boolean")) {
            // The Lua of the game has not started yet: the world is not there.
            return Success();
        }
        if (!c.luaDoString) {
            const auto* doString = c.methods.Resolve(runtime, manager, "DoString", "System.Object[]",
                                                     {"System.String"}, true);
            c.luaDoString = doString;
        }
        if (!c.luaDoString) return Success();

        const char* script = nullptr;
        std::string stepName;
        switch (c.step) {
            case 0:
                script = cabbird::plugins::homeinventory::scripts::kexport;
                stepName = "goods";
                break;
            case 1:
                script = cabbird::plugins::homeinventory::scripts::kpet_init;
                stepName = "pets";
                break;
            case 2:
                script = cabbird::plugins::homeinventory::scripts::kpet_batch;
                stepName = "pets";
                break;
            default:
                script = cabbird::plugins::homeinventory::scripts::kpet_finish;
                stepName = "pets";
                break;
        }
        {
            c.report.stage = "exporting";
            c.report.step = stepName;
        }
        if (c.core && c.core->log) {
            const std::string detail = "HomeInventory: the export runs the step of " + stepName;
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
        }
        const auto result = RunLua(runtime, c.luaDoString, script);
        if (result.empty()) {
            c.report.stage = "failed";
            c.report.error = c.text.Text("export.error.nothing",
                "the script of the export gave nothing back");
            c.step = 4;
            return Success();
        }
        if (c.step == 0) {
            // The goods of the player: the bag, the seeds and the buildings.
            const auto document = nlohmann::json::parse(result);
            const auto uid = FieldOf(document, "player_uid");
            const auto goods = FieldOf(document, "item_count");
            {
                c.report.uid = uid;
                c.report.goods = goods;
            }
            if (result != c.lastGoods) {
                if (!QueueExport(c, uid, "inventory.json", result)) {
                    c.report.stage = "failed";
                    c.report.error = c.text.Text("export.error.goods_not_written",
                    "the goods could not be written down");
                    c.step = 4;
                    return Success();
                }
                c.lastGoods = result;
            }
            c.step = 1;
            return Success();
        }
        if (c.step == 1) {
            if (result != "ready") {
                c.report.stage = "failed";
                c.report.error = c.text.Text("export.error.pets_not_read",
                    "the pets could not be read");
                if (c.core && c.core->log) {
                    const std::string detail =
                        "HomeInventory: the export failed: the pets could not be read: " +
                        ScriptErrorText(c.text, result);
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                                StringView(detail));
                }
                c.step = 4;
                return Success();
            }
            c.step = 2;
            return Success();
        }
        if (c.step == 2) {
            // The pets are read in batches, for there are many of them.
            if (result != "done" && result != "more") {
                c.report.stage = "failed";
                c.report.error = c.text.Text("export.error.pets_not_read",
                    "the pets could not be read");
                if (c.core && c.core->log) {
                    const std::string detail =
                        "HomeInventory: the export failed: the pets could not be read: " +
                        ScriptErrorText(c.text, result);
                    c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                                StringView(detail));
                }
                c.step = 4;
                return Success();
            }
            if (result == "done") c.step = 3;
            return Success();
        }
        // The pets of the player, and the state of the farm.
        const auto document = nlohmann::json::parse(result);
        const auto uid = FieldOf(document, "player_uid");
        {
            c.report.uid = uid;
            c.report.pets = FieldOf(document, "total_pets");
            c.report.species = FieldOf(document, "unique_species");
        }
        if (result != c.lastPets) {
            if (!QueueExport(c, uid, "pets.json", result)) {
                c.report.stage = "failed";
                c.report.error = c.text.Text("export.error.pets_not_written",
                "the pets could not be written down");
                c.step = 4;
                return Success();
            }
            c.lastPets = result;
        }
        {
            c.report.stage = "writing";
            c.report.error.clear();
        }
        if (c.core && c.core->log) {
            std::string detail = "HomeInventory: the export files were queued for the worker";
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
        }
        c.step = 4;
        return Success();
    } catch (const std::exception& e) {
        c.report.stage = "failed";
        c.report.error = c.text.Text("export.error.unexpected", "unexpected failure");
        c.step = 4;
        if (c.core && c.core->log) {
            const std::string detail = std::string("HomeInventory: the export failed: ") + e.what();
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
        }
    } catch (...) {
        {
            c.report.stage = "failed";
            c.report.error = c.text.Text("release.status.unexpected", "unexpected failure");
            c.step = 4;
        }
        if (c.core && c.core->log) {
            const std::string detail = "HomeInventory: the export failed unexpectedly";
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
        }
    }
    return Success();
}

}  // namespace

namespace {

CabbirdStatusV1 CABBIRD_CALL CleanupRuntime(void* raw, const CabbirdIl2CppApiV1* api) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        if (!c.luaDoString) return Success();
        const Runtime runtime(*api);
        const auto result = RunLua(runtime, c.luaDoString,
            "package.loaded['__home_inv_ctx']=nil; package.loaded['__home_inv_release']=nil; "
            "package.loaded['__home_inv_release_send']=nil; "
            "package.loaded['__cabbird_home_inventory_scan']=nil; "
            "package.loaded['__cabbird_home_inventory_release_owner']=nil; return 'cleared'");
        return result == "cleared" ? Success() : CabbirdStatusV1{CABBIRD_STATUS_V1_FAILED, 0, {}};
    } catch (...) { return {CABBIRD_STATUS_V1_FAILED, 0, {}}; }
}

CabbirdStatusV1 CABBIRD_CALL Cleanup(void* raw) noexcept {
    auto& c = *static_cast<Context*>(raw);
    c.running.store(false);
    return c.il2cpp->with_runtime(c.il2cpp->user, CleanupRuntime, &c);
}

CabbirdStatusV1 Load(const CabbirdHostApiV1* host, void** output) noexcept {
    if (!host || !output) return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {nullptr, 0}};
    *output = nullptr;
    try {
        auto c = std::make_unique<Context>(host);
        c->core = Host(host).Query<CabbirdCoreServiceV1>(CABBIRD_CORE_SERVICE_V1_ID).get();
        c->il2cpp = Host(host).Query<CabbirdIl2CppServiceV1>(CABBIRD_IL2CPP_SERVICE_V1_ID).get();
        c->metadata = Host(host).Query<CabbirdUnityMetadataServiceV1>(CABBIRD_UNITY_METADATA_SERVICE_V1_ID).get();
        c->windows = Host(host).Query<CabbirdWindowServiceV1>(CABBIRD_WINDOW_SERVICE_V1_ID).get();
        c->config = Host(host).Query<CabbirdConfigServiceV1>(CABBIRD_CONFIG_SERVICE_V1_ID).get();
        c->state = Host(host).Query<CabbirdPluginStateServiceV1>(CABBIRD_PLUGIN_STATE_SERVICE_V1_ID).get();
        c->scheduler = Host(host).Query<CabbirdSchedulerServiceV1>(CABBIRD_SCHEDULER_SERVICE_V1_ID).get();
        c->lifecycle = Host(host).Query<CabbirdGameLifecycleServiceV1>(CABBIRD_GAME_LIFECYCLE_SERVICE_V1_ID).get();
        const auto complete = [](const auto* service) { return service && service->struct_size >= sizeof(*service); };
        if (!complete(c->core) || !complete(c->il2cpp) || !complete(c->metadata) ||
            !complete(c->windows) || !complete(c->config) || !complete(c->state) ||
            !complete(c->scheduler) || !complete(c->lifecycle))
            return {CABBIRD_STATUS_V1_UNAVAILABLE, 0, {nullptr, 0}};
        if (!c->core || !c->core->log || !c->il2cpp || !c->il2cpp->with_runtime || !c->metadata ||
            !c->metadata->resolve_method || !c->windows || !c->windows->register_window || !c->scheduler ||
            !c->scheduler->schedule || !c->state || !c->state->directory || !c->lifecycle ||
            !c->lifecycle->register_stop_cleanup || !c->lifecycle->unregister_stop_cleanup ||
            !c->windows->release_window || !c->windows->begin || !c->windows->end || !c->config ||
            !c->config->register_schema || !c->config->read || !c->config->write_atomic) {
            return {CABBIRD_STATUS_V1_UNAVAILABLE, 0, {nullptr, 0}};
        }
        c->saves.Bind(host, c->config, kConfig, 1);
        // The schema of the settings of the plugin.
        CabbirdGenerationHandleV1 schema{};
        const auto registered = c->config->register_schema(c->config->user, StringView(kConfig), 1,
                                                           {reinterpret_cast<const std::uint8_t*>(
                                                                kConfigSchema),
                                                            std::strlen(kConfigSchema)},
                                                           &schema);
        if (!Succeeded(registered)) return {CABBIRD_STATUS_V1_UNAVAILABLE, 0, {nullptr, 0}};
        // The settings of the plugin, as they were left the last time.
        {
            std::size_t size{};
            std::uint32_t version{};
            const auto asked = c->config->read(c->config->user, StringView(kConfig), &version, {}, &size);
            if ((Succeeded(asked) || asked.code == CABBIRD_STATUS_V1_BUFFER_TOO_SMALL) && size > 0 &&
                size <= 65536 && version == 1) {
                std::vector<std::uint8_t> bytes(size);
                const auto reading = c->config->read(c->config->user, StringView(kConfig), &version,
                                                     {bytes.data(), bytes.size()}, &size);
                if (Succeeded(reading) && version == 1 && size <= bytes.size()) {
                    try {
                        c->settings.from_json(std::string(reinterpret_cast<const char*>(bytes.data()), size));
                        c->releaseConfig.from_json(c->settings.release);
                    } catch (...) {
                        c->settings = {};
                        c->releaseConfig = {};
                        c->core->log(c->core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING,
                            StringView("HomeInventory: invalid saved settings; using defaults"));
                    }
                }
            }
        }
        c->settings.release = c->releaseConfig.to_json();
        c->releaseRules = c->releaseConfig;
        c->uiAutoRefresh = c->settings.autoRefresh;
        c->uiRefreshSeconds = c->settings.refreshSeconds;
        c->releaseTierFilter = c->settings.tierFilter;
        std::memcpy(c->releaseSearch, c->settings.search.c_str(), c->settings.search.size() + 1);
        // The directory the files of the export are written into.
        if (c->state && c->state->directory) {
            std::vector<char> buffer(4096);
            size_t size = buffer.size();
            const auto status = c->state->directory(c->state->user, buffer.data(), &size);
            if (status.code == CABBIRD_STATUS_V1_OK && size > 0 && size < buffer.size()) {
                std::string text(buffer.data(), size);
                while (!text.empty() && text.back() == '\0') text.pop_back();
                const auto characters = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                                            static_cast<int>(text.size()), nullptr, 0);
                if (characters > 0) {
                    std::wstring wide(static_cast<std::size_t>(characters), L'\0');
                    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()),
                                        wide.data(), characters);
                    while (!wide.empty() && wide.back() == L'\0') wide.pop_back();
                    while (wide.size() > 1 && (wide.back() == L'\\' || wide.back() == L'/')) wide.pop_back();
                    if (!wide.empty()) c->stateDirectory = wide + L'\\';
                }
                if (c->core && c->core->log) {
                    const std::string detail = "HomeInventory: the files are written into " + text;
                    c->core->log(c->core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
                }
            }
        }
        const auto cleanup = c->lifecycle->register_stop_cleanup(c->lifecycle->user, Cleanup, c.get(), &c->cleanup);
        if (!Succeeded(cleanup)) return cleanup;
        *output = c.release();
        return Success();
    } catch (...) {
        return {CABBIRD_STATUS_V1_FAILED, 0, {nullptr, 0}};
    }
}

CabbirdStatusV1 Start(void* raw) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        CabbirdWindowSpecV1 spec{};
        spec.struct_size = sizeof(spec);
        spec.id = StringView(kId);
        const auto title = c.text.Text("window.title", "Home Inventory");
        spec.title = StringView(title);
        spec.initial_width = 520;
        spec.initial_height = 460;
        spec.minimum_width = 280;
        spec.minimum_height = 160;
        spec.default_open = 0;
        const auto status = c.windows->register_window(c.windows->user, &spec, &c.window);
        if (!Succeeded(status)) return status;
        c.running.store(true, std::memory_order_release);
        // The words of the window that do not change are made here, for the
        // making of a word is an allocation and the window must not
        // allocate.
        c.labelScanPets = c.text.Text("action.scan_pets", "Read the pets of the warehouse");
        c.labelExport = c.text.Text("action.export", "Export the data");
        c.labelSearch = c.text.Text("release.search", "Search the name");
        c.labelCancel = c.text.Text("action.release_cancel", "Take it back");
        c.labelWarning = c.text.Text("release.warning",
            "Releasing a pet cannot be undone, please be careful");
        c.labelAutoRefresh = c.text.Text("settings.auto_refresh",
            "Write the data down again and again");
        c.labelRefreshSeconds = c.text.Text("settings.refresh_seconds",
            "Seconds between two exports");
        c.labelMinGrade = c.text.Text("release.min_grade", "The grade that is kept");
        c.labelLaborTop = c.text.Text("release.labor_top",
            "The best of the warehouse that are kept for their work");
        c.labelTalentTop = c.text.Text("release.talent_top",
            "The best of the warehouse that are kept for their talent");
        c.labelMountSpeed = c.text.Text("release.mount_speed",
            "The smallest speed of a mount that is kept");
        c.labelProtectStarters = c.text.Text("release.protect_starters",
            "Keep the first pets of the game and their lines");
        c.labelKeepOne = c.text.Text("release.keep_one", "Keep one pet of every species");
        c.labelKeepFastest = c.text.Text("release.keep_fastest",
            "Keep the fastest mount of every species");
        c.labelProtectSsDim = c.text.Text("release.protect_ss_dim",
            "Keep the pets that have a skill of SS or SSS");
        c.labelProtectDoubleS = c.text.Text("release.protect_double_s",
            "Keep the pets that have two skills of S or better");
        c.labelProtectMatchedTalent = c.text.Text("release.protect_matched_talent",
            "Keep the pets that have a talent of the third level that fits their work");
        // The game domain is told what the window wants, for the window is
        // another thread and it cannot touch the things of the game.
        PublishAsk(c);
        // The picture of the warehouse is published at once, for the window
        // has to show the panel before the warehouse is read.
        PublishReleaseView(c);
        // The data is written down when the player asks for it, and not
        // when the plugin is loaded, for the game is not ready then and the
        // write would fail.
        return Success();
    } catch (...) {
        return {CABBIRD_STATUS_V1_FAILED, 0, {nullptr, 0}};
    }
}

CabbirdStatusV1 Stop(void* raw, std::uint32_t) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        c.running.store(false, std::memory_order_release);
        WriteExports(&c, {});
        if (c.cleanup.id) {
            const auto status = c.lifecycle->unregister_stop_cleanup(c.lifecycle->user, c.cleanup);
            if (Succeeded(status) || status.code == CABBIRD_STATUS_V1_NOT_FOUND) c.cleanup = {};
        }
        // The state of the export and of the release is put back to the
        // beginning, for the plugin may be started again and the steps of
        // the export must not go on from where they were.
        c.step = 4;
        c.requested.store(false, std::memory_order_release);
        c.releaseStage = "idle";
        c.releaseStatus.clear();
        c.releasePending.clear();
        c.releaseDeadline = 0;
        c.releaseCheckAt = 0;
        c.releaseScanRetry = 0;
        c.releaseScanDeadline = 0;
        c.releaseScanRequested.store(false, std::memory_order_release);
        c.luaDoString = nullptr;
        c.methods = Metadata{};
        if (const auto ask = c.windowAsk.load(std::memory_order_acquire)) {
            c.settings.autoRefresh = ask->autoRefresh;
            c.settings.refreshSeconds = ask->refreshSeconds;
            c.settings.tierFilter = ask->tierFilter;
            c.settings.search = ask->search;
            c.settings.release = ask->rules.to_json();
            c.saves.Queue(c.settings.to_json());
        }
        if (!c.saves.Flush() && c.core && c.core->log) {
            const std::string detail = "HomeInventory: the settings could not be saved";
            c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
        }
        if (c.window.id) {
            const auto released = c.windows->release_window(c.windows->user, c.window);
            if (Succeeded(released) || released.code == CABBIRD_STATUS_V1_NOT_FOUND) c.window = {};
        }
        return Success();
    } catch (...) {
        return {CABBIRD_STATUS_V1_FAILED, 0, {nullptr, 0}};
    }
}

void Unload(void* raw) noexcept {
    try {
        delete static_cast<Context*>(raw);
    } catch (...) {}
}

// The release assistant runs in the game domain, for the pets of the
// warehouse are read there.
void UpdateRelease(void* raw) noexcept;

void Update(void* raw, double) noexcept {
    // The release assistant is asked for on its own, and it is asked for
    // before the export, for the export returns early when it is done.
    UpdateRelease(raw);
    try {
        auto& c = *static_cast<Context*>(raw);
        if (c.step == 4 && c.report.stage == "writing" &&
            c.exportsPending.load(std::memory_order_acquire) == 0) {
            if (c.exportWriteFailed.load(std::memory_order_acquire)) {
                c.report.stage = "failed";
                c.report.error = c.text.Text("export.error.write", "The export files could not be written");
                c.lastGoods.clear();
                c.lastPets.clear();
            } else {
                c.report.stage = "done";
                ++c.report.exports;
            }
        }
        // What the export has to say is published for the window, for the
        // window is a thread of its own.  It is published when it changes
        // and not on every frame, for the window reads it and the making of
        // a report every frame is an allocation for nothing.
        if (!(c.report == c.publishedReport)) {
            c.publishedReport = c.report;
            c.exportReport.store(std::make_shared<const Report>(c.report));
        }
        if (!c.running.load(std::memory_order_acquire)) return;
        if (!c.il2cpp || !c.il2cpp->with_runtime) return;
        // The export runs one step per frame, for the pets are read in
        // batches and the game must not be held still while they are read.
        if (c.step == 4) {
            if (c.exportsPending.load(std::memory_order_acquire) != 0) return;
            // The export is done.  It starts again when it is asked for, or
            // when the refresh is on and its time has come.
            const auto ask = c.windowAsk.load(std::memory_order_acquire);
            const auto autoRefresh = ask != nullptr && ask->autoRefresh;
            const auto refreshSeconds = ask != nullptr ? ask->refreshSeconds : 0u;
            if (c.requested.exchange(false)) {
                c.step = 0;
                c.exportWriteFailed.store(false, std::memory_order_release);
                c.lastGoods.clear();
                c.lastPets.clear();
            } else if (autoRefresh && refreshSeconds != 0 &&
                       GetTickCount64() - c.lastAttempt >= refreshSeconds * 1000) {
                c.step = 0;
                c.exportWriteFailed.store(false, std::memory_order_release);
                c.lastGoods.clear();
                c.lastPets.clear();
            } else {
                return;
            }
        } else {
            c.requested.store(false, std::memory_order_release);
        }
        c.il2cpp->with_runtime(c.il2cpp->user, ExportStep, &c);
    } catch (...) {}
}

// The release assistant runs in the game domain, for the pets of the
// warehouse are read there.
void UpdateRelease(void* raw) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        if (!c.running.load(std::memory_order_acquire)) return;
        // The settings the player left are made into a document here and are
        // written down here, for the window must not make a document and
        // must not take the lock of the queue.
        //
        // The rules the player left are worked out with the pets of the
        // warehouse again, and the picture of the warehouse is published
        // anew.
        if (const auto ask = c.windowAsk.load(std::memory_order_acquire)) {
            bool changed = false;
            if (ask->autoRefresh != c.settings.autoRefresh) {
                c.settings.autoRefresh = ask->autoRefresh;
                changed = true;
            }
            if (ask->refreshSeconds != c.settings.refreshSeconds) {
                c.settings.refreshSeconds = ask->refreshSeconds;
                changed = true;
            }
            if (ask->tierFilter != c.settings.tierFilter || ask->search != c.settings.search) {
                c.settings.tierFilter = ask->tierFilter;
                c.settings.search = ask->search;
                changed = true;
            }
            if (ask->rulesVersion != c.releaseRulesVersion) {
                c.releaseRulesVersion = ask->rulesVersion;
                c.releaseConfig = ask->rules;
                c.settings.release = c.releaseConfig.to_json();
                changed = true;
                if (!c.releasePets.empty()) {
                    const auto verdicts = ::homeinventory::release::JudgeAll(
                        c.releaseConfig, c.releaseTables, c.releasePets);
                    if (verdicts.size() == c.releasePets.size()) {
                        c.releaseVerdicts = verdicts;
                        BuildReleaseRows(c);
                    }
                }
                PublishReleaseView(c);
            }
            if (changed && !c.saves.Queue(c.settings.to_json()) && c.core && c.core->log) {
                const std::string detail = "HomeInventory: the settings could not be saved";
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(detail));
            }
        }
        if (!c.il2cpp || !c.il2cpp->with_runtime) return;
        if (c.releaseScanRequested.exchange(false)) {
            if (c.releaseStage == "sending") return;
            c.releaseScanRetry = 0;
            c.releaseScanDeadline = GetTickCount64() + 30000;
            SayRelease(c, "scanning", c.text.Text("release.status.scanning",
                "the warehouse is being read"));
        }
        if (c.releaseStage == "scanning") {
            const auto now = GetTickCount64();
            if (now >= c.releaseScanDeadline) {
                SayRelease(c, "failed", c.text.Text("release.status.no_lua",
                    "the Lua of the game is not there"));
            } else if (c.releaseScanRetry == 0 || now >= c.releaseScanRetry) {
                c.releaseScanRetry = 0;
                if (!Succeeded(c.il2cpp->with_runtime(c.il2cpp->user, ReleaseScanStep, &c)))
                    c.releaseScanRetry = now + 1000;
            }
            return;
        }
        // The player asked for the pets to be given away.
        if (auto request = c.releaseRequest.exchange(nullptr)) {
            // The log is written here and not in the window, for the log of
            // the host takes a lock and the window must not take one.
            if (c.core && c.core->log) {
                std::string detail = "HomeInventory: the pets that are to be given away: ";
                for (const auto& name : request->names) {
                    detail += name;
                    detail += ", ";
                }
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(detail));
                const std::string count = "HomeInventory: " +
                    std::to_string(request->guids.size()) +
                    " pets are asked to be given away";
                c.core->log(c.core->user, CABBIRD_CORE_LOG_LEVEL_V1_INFO, StringView(count));
            }
            const bool current = c.releaseStage == "ready" &&
                request->generation == c.releaseGeneration &&
                request->rulesVersion == c.releaseRulesVersion &&
                std::all_of(request->guids.begin(), request->guids.end(), [&c](auto guid) {
                    const auto row = std::find_if(c.releaseRows.begin(), c.releaseRows.end(),
                        [guid](const auto& pet) { return pet.guid == guid; });
                    return row != c.releaseRows.end() && !row->hardProtected;
                });
            if (!current) {
                SayRelease(c, "failed", c.text.Text("release.error.retry",
                    "The operation failed; read the warehouse again"));
                return;
            }
            c.releasePending = request->guids;
            if (!Succeeded(c.il2cpp->with_runtime(c.il2cpp->user, ReleaseDoStep, &c)))
                SayRelease(c, "failed", c.text.Text("release.status.not_taken",
                    "the game did not take the request"));
            return;
        }
        // The answer of the server is asked for now and then, for the script
        // of the check is a piece of the Lua of the game and it is not free.
        if (c.releaseStage == "sending") {
            const auto now = GetTickCount64();
            if (now >= c.releaseCheckAt) {
                c.releaseCheckAt = now + 200;
                if (!Succeeded(c.il2cpp->with_runtime(c.il2cpp->user, ReleaseCheckStep, &c)))
                    ApplyReleaseReceipt(c, {});
            }
        }
    } catch (...) {}
}

void Draw(void* raw, const CabbirdUiServiceV1* ui) noexcept {
    try {
        auto& c = *static_cast<Context*>(raw);
        if (!ui || ui->struct_size < sizeof(*ui) || !ui->button || !ui->text || !c.window.id) return;
        const WindowFrame window(c.windows, c.window);
        if (!window) return;
        // The word of the export is made when the report changes, for the
        // making of a word is an allocation and the window must not
        // allocate.  The report it was made from is kept, for a report that
        // is let go may be made again at the same place.
        const auto report = c.exportReport.load(std::memory_order_acquire);
        if (report) {
            if (c.summaryReport.get() != report.get()) {
                c.summaryReport = report;
                c.summaryText = report->summary(c.text);
            }
            if (!c.summaryText.empty()) ui->text(ui->user, StringView(c.summaryText));
        }
        if (ui->button(ui->user, StringView(c.labelExport), 0.0f, 0.0f)) {
            c.requested.store(true, std::memory_order_release);
        }
        if (ui->checkbox) {
            auto autoRefresh = c.uiAutoRefresh ? 1 : 0;
            if (ui->checkbox(ui->user, StringView(c.labelAutoRefresh), &autoRefresh)) {
                c.uiAutoRefresh = autoRefresh != 0;
                PublishAsk(c);
            }
        }
        if (ui->input_uint32) {
            auto seconds = c.uiRefreshSeconds;
            if (ui->input_uint32(ui->user, StringView(c.labelRefreshSeconds), &seconds, 1, 5)) {
                if (seconds >= 5 && seconds <= 300) {
                    c.uiRefreshSeconds = seconds;
                    PublishAsk(c);
                }
            }
        }
        DrawRelease(c, ui);
        // The settings are written down by the game domain, for the window
        // must not make a document and must not take the lock of the queue.
    } catch (...) {}
}

}  // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* descriptor) {
    if (!descriptor || descriptor->struct_size < sizeof(*descriptor))
        return {CABBIRD_STATUS_V1_INVALID_ARGUMENT, 0, {nullptr, 0}};
    *descriptor = {sizeof(*descriptor), CABBIRD_PLUGIN_API_V1_MAJOR, CABBIRD_PLUGIN_API_V1_MINOR,
                   StringView(kId), StringView(kName), StringView("Cabbird"), StringView("1.1.1"),
                   Load, Start, Stop, Unload, Update, Draw};
    return Success();
}
