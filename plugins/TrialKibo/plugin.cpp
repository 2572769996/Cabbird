// Local trial kibo. Species, feature and genes come from the live process.
// Classes, fields and methods use runtime metadata; dictionary layouts use the package profile.
#include "cabbird/sdk/il2cpp.hpp"
#include "cabbird/sdk/cpp.hpp"
#include "cabbird/sdk/localization.hpp"
#include "cabbird/sdk/profile.hpp"
#include "cabbird/sdk/config_save_queue.hpp"
#include "cabbird/sdk/services/game_lifecycle.h"
#include <nlohmann/json.hpp>
#include <array>
#include "runtime_files.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "user32.lib")

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace {
using cabbird::sdk::Ok;
using cabbird::sdk::StringView;
using cabbird::sdk::Succeeded;

CabbirdStatusV1 Fail(uint32_t code) noexcept { return {code, 0, {nullptr, 0}}; }
using cabbird::sdk::il2cpp::Context;
using cabbird::sdk::il2cpp::Il2CppClass;
using cabbird::sdk::il2cpp::Il2CppObject;
using cabbird::sdk::il2cpp::MethodInfo;
using Object = CabbirdIl2CppObjectV1;

cabbird::sdk::Localizer g_text;
std::string Tr(const char* key, const char* fallback) { return g_text.Text(key, fallback); }
std::string LocalizedStatus(const char* key, const char* fallback, std::initializer_list<std::string_view> arguments) {
    return g_text.Format(key, fallback, {arguments.begin(), arguments.size()});
}

struct DictionaryLayout {
    uint32_t wide_size{}, narrow_size{}, hash{}, next{}, key{}, wide_value{}, narrow_value{};
};
DictionaryLayout g_layout;

bool LoadLayout(const cabbird::sdk::Host& services, std::string& error) {
    const auto profile = cabbird::sdk::LoadProfile(services, "compatibility.profile.json",
        {"ap", "GameAssembly.dll", "il2cpp", "trial-kibo-dictionaries-v1"});
    if (!profile) { error = profile.error(); return false; }
    try {
        const auto& p = profile.value();
        DictionaryLayout layout{p.Value("entryWideSize", 256, 8), p.Value("entryNarrowSize", 256, 4),
            p.Value("hash", 256, 4), p.Value("next", 256, 4), p.Value("key", 256, 8),
            p.Value("valueWide", 256, 8), p.Value("valueNarrow", 256, 4)};
        if (layout.hash + sizeof(int32_t) > layout.next || layout.next + sizeof(int32_t) > layout.key ||
            layout.key + sizeof(uint64_t) > layout.wide_value || layout.wide_value + sizeof(uint64_t) > layout.wide_size ||
            layout.key + sizeof(int32_t) > layout.narrow_value || layout.narrow_value + sizeof(int32_t) > layout.narrow_size)
            throw std::runtime_error("overlapping or undersized dictionary entry layout");
        g_layout = layout;
        return true;
    } catch (const std::exception& e) { error = e.what(); return false; }
}

constexpr uint32_t kFieldStatic = 0x0010;
std::string g_plugin_dir;
std::string g_out_dir;
std::string g_cfg_path;
trial_kibo::RuntimeFiles g_files;
std::vector<std::string> g_lua_paths;

std::string Utf8ToAcp(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), nullptr, 0);
    if (wlen <= 0) return utf8;
    std::wstring wide(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()), wide.data(), wlen);
    const int alen = WideCharToMultiByte(CP_ACP, 0, wide.c_str(), wlen, nullptr, 0, nullptr, nullptr);
    if (alen <= 0) return utf8;
    std::string acp(static_cast<size_t>(alen), '\0');
    WideCharToMultiByte(CP_ACP, 0, wide.c_str(), wlen, acp.data(), alen, nullptr, nullptr);
    return acp;
}

std::string AcpToUtf8(const std::string& acp) {
    if (acp.empty()) return {};
    const int wlen = MultiByteToWideChar(CP_ACP, 0, acp.c_str(), static_cast<int>(acp.size()), nullptr, 0);
    if (wlen <= 0) return acp;
    std::wstring wide(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(CP_ACP, 0, acp.c_str(), static_cast<int>(acp.size()), wide.data(), wlen);
    const int ulen = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), wlen, nullptr, 0, nullptr, nullptr);
    if (ulen <= 0) return acp;
    std::string utf8(static_cast<size_t>(ulen), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), wlen, utf8.data(), ulen, nullptr, nullptr);
    return utf8;
}

void InitPluginPaths(const cabbird::sdk::Host& services) {
    std::string dir;
    if (const auto* core = services.Query<CabbirdCoreServiceV1>(CABBIRD_CORE_SERVICE_V1_ID).get();
        core != nullptr && core->plugin_directory != nullptr) {
        char buf[1024]{};
        size_t sz = sizeof(buf);
        if (Succeeded(core->plugin_directory(core->user, buf, &sz)) && buf[0] != '\0') {
            dir = Utf8ToAcp(std::string(buf));
        }
    }
    if (dir.empty()) {
        HMODULE hm = nullptr;
        char buf[MAX_PATH]{};
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(&InitPluginPaths), &hm) &&
            GetModuleFileNameA(hm, buf, MAX_PATH) > 0) {
            std::string s(buf);
            const auto slash = s.find_last_of("\\/");
            if (slash != std::string::npos) dir = s.substr(0, slash);
        }
    }
    while (!dir.empty() && (dir.back() == '\\' || dir.back() == '/')) dir.pop_back();
    if (dir.empty()) dir = ".";
    g_plugin_dir = dir;
    g_out_dir = g_plugin_dir + "\\out";
    g_cfg_path = g_plugin_dir + "\\trial-kibo.cfg";
}

const std::string& PluginDir() {
    if (g_plugin_dir.empty()) {
        g_plugin_dir = ".";
        g_out_dir = ".\\out";
        g_cfg_path = ".\\trial-kibo.cfg";
    }
    return g_plugin_dir;
}
const std::string& OutDir() {
    (void)PluginDir();
    return g_out_dir;
}
const std::string& CfgPath() {
    (void)PluginDir();
    return g_cfg_path;
}
#define kOutDir (OutDir().c_str())
#define kCfg (CfgPath().c_str())
constexpr int kMaxPets = 2048;
constexpr int kMaxRows = 8000;

struct Gene {
    uint32_t id{};
    uint32_t level{0};
    uint32_t pos{1};
};

struct Owned {
    uint64_t guid{};
    int32_t config_id{};
    int32_t level{};
    uint32_t feature{};
    uint32_t rank{};
    uint32_t special{};
    std::string name;
    std::vector<Gene> genes;
};

struct Job {
    int kind{};
    uint32_t seed_index{};
    uint32_t level{10};
    uint32_t rank{1};
    uint32_t favor_lv{1};
    uint32_t star_soul_stage{1};
    uint32_t star_soul_node{1};
    uint32_t wear_skin_id{0};
    uint32_t talent_ids[3]{0, 0, 0};
    uint32_t attr_value{};
    uint32_t star_color_id{1001};
    uint32_t equip_slot{0};  // 0=active hero, 1..3=formation slot 1..3
    uint32_t target_box{0};  // 0=auto from last box, 1..20=preferred box
    uint32_t target_slot{0}; // 0=auto first free slot, 1..30=preferred slot
    // 6-dim comprehension levels: [0]=HP(5), [1]=ATK(1), [2]=DEF(3), [3]=BREAK(230), [4]=CRIT%(7), [5]=SPD(229)
    uint32_t dim_lv[6]{6, 6, 6, 6, 6, 6};
    uint32_t special{};
    int write_feature{};
    int write_genes{};
    int write_special{};
    int flash{};
    int color{};
    int colorful{};
    int auto_local_sp{1};
    int enable_hotkeys{1};
    char species[128]{};
    char feature[64]{};
    char genes[512]{};
    char custom_name[64]{};
};

struct SelectedGeneState {
    bool operator==(const SelectedGeneState&) const = default;
    int32_t id{};
    uint32_t level{0};
};

struct CatalogEntry {
    int32_t id{};
    std::string name;
    int32_t rarity{};
    int32_t mount_tag{};   // 0=none, 1=ride, 2=fly
    int32_t elem{};        // 1=火 2=风 3=地 4=木 5=冰 6=水 7=雷 8=光 9=暗
    int32_t battle_tag{};  // 2001=输出 2002=击破 2003=辅助 2004=恢复
};

struct SkinEntry {
    int32_t id{};
    int32_t kibo_id{};
    int32_t is_normal{};
    std::string name;
};

struct TalentEntry {
    int32_t id{};
    int32_t lv{};
    std::string name;
};

struct UiState {
    bool operator==(const UiState&) const = default;
    uint32_t seed_index{};
    uint32_t level{10};
    uint32_t rank{1};
    uint32_t favor_lv{1};
    uint32_t star_soul_stage{1};
    uint32_t star_soul_node{1};
    uint32_t wear_skin_id{0};
    uint32_t talent_ids[3]{0, 0, 0};
    uint32_t attr_value{};
    uint32_t star_color_id{1001};
    uint32_t target_box{0};
    uint32_t target_slot{0};
    uint32_t dim_lv[6]{6, 6, 6, 6, 6, 6};
    int write_feature{1};
    int write_genes{};
    int write_special{1};
    int flash{};
    int color{};
    int colorful{};
    int auto_local_sp{1};
    int enable_hotkeys{1};
    char species[128]{};
    char feature[64]{};
    char genes[512]{};
    char custom_name[64]{};
    char talent_filter[64]{};
    // Point-and-click picker state. IDs are authoritative; the text fields above
    // are rebuilt from these at Queue time so the spawn path stays unchanged.
    int32_t species_id{};
    int32_t feature_id{3};
    int32_t special_mode{0};          // PetSpecialType 0..5
    int32_t species_mount_filter{0};  // 0=all, 1=rideable, 2=flyable
    int32_t species_elem_filter{0};   // 0=all, 1..9=main element
    int32_t species_role_filter{0};   // 0=all, 2001..2004=battleTag
    int32_t dna_rarity_filter{0};     // 0=all, 6/5/4/3=exact rarity, -1=negative(1..2)
    char species_filter[64]{};
    char dna_filter[64]{};
    std::vector<SelectedGeneState> selected_genes;
    int picker_synced{};
};

struct NameTable {
    std::unordered_map<std::string, int32_t> by_name;
    std::unordered_map<int32_t, std::string> by_id;
};

struct Plugin {
    const CabbirdUiServiceV1* ui{};
    const CabbirdWindowServiceV1* windows{};
    const CabbirdIl2CppServiceV1* il2cpp{};
    const CabbirdGameLifecycleServiceV1* lifecycle{};
    CabbirdGenerationHandleV1 cleanup{};
    CabbirdGenerationHandleV1 window{};
    std::recursive_mutex gate;
    UiState ui_state{};
    UiState saved_state{};
    std::array<nlohmann::json, 4> presets{};
    bool presets_dirty{};
    CabbirdGenerationHandleV1 preset_load{};
    size_t preset_load_slot{};
    const CabbirdConfigServiceV1* config{};
    cabbird::sdk::ConfigSaveQueue save;
    const CabbirdCoreServiceV1* core{};
    Job pending{};
    bool busy{};
    std::vector<std::string> lines;
    std::vector<CatalogEntry> pet_catalog;
    std::vector<CatalogEntry> dna_catalog;
    std::vector<CatalogEntry> feature_catalog;
    std::vector<SkinEntry> skin_catalog;
    std::vector<TalentEntry> talent_catalog;
    std::vector<uint64_t> spawned_guids;
    int catalog_loaded{};
    bool auto_mount_appearance{};
    bool game_state_touched{};
    bool local_mount_owned{};
    int auto_mount_retries{};
    double auto_mount_timer{};
    Job auto_mount_job{};
    // Deferred void rescue after RideLocalMount (entity create can be async).
    bool mount_void_rescue{};
    int mount_void_retries{};
    double mount_void_timer{};
    float mount_rescue_pos[3]{};
    float mount_rescue_rot[4]{0.f, 0.f, 0.f, 1.f};
    bool mount_rescue_valid{};
    double local_sp_timer{};
    bool hk_prev[3]{};
};

bool Has(const CabbirdUiServiceV1* ui, size_t offset, size_t width) {
    return ui != nullptr && ui->struct_size >= offset + width;
}

void SetLines(Plugin& plugin, std::vector<std::string> lines) {
    std::lock_guard<std::recursive_mutex> lock(plugin.gate);
    plugin.lines = std::move(lines);
}

std::string Trim(std::string text) {
    while (!text.empty() && (text.back() == '\r' || text.back() == ' ' || text.back() == '\t')) text.pop_back();
    size_t start = 0;
    while (start < text.size() && (text[start] == ' ' || text[start] == '\t')) ++start;
    return text.substr(start);
}

void CopyText(char* dest, size_t dest_size, const std::string& value) {
    if (dest == nullptr || dest_size == 0) return;
    std::snprintf(dest, dest_size, "%s", value.c_str());
}

uint32_t EncodeSpecial(int color, int flash, int colorful) {
    // PetSpecialType: 0普通 1异色 2闪光 3闪光异色 4星彩 5闪光星彩
    if (flash && colorful) return 5;
    if (colorful) return 4;
    if (flash && color) return 3;
    if (flash) return 2;
    if (color) return 1;
    return 0;
}

std::string SpecialName(uint32_t special) {
    switch (special) {
        case 1: return Tr("trial.text-001", "Alternate color");
        case 2: return Tr("trial.text-002", "Shiny");
        case 3: return Tr("trial.text-003", "Shiny alternate color");
        case 4: return Tr("trial.text-004", "Star color");
        case 5: return Tr("trial.text-005", "Shiny star color");
        default: return Tr("trial.text-006", "Normal");
    }
}

uint32_t FavorValForLevel(uint32_t lv) {
    // From CN/tables/pet_favorability.json: Lv.1..10 cumulative favor_val thresholds
    static constexpr uint32_t kThresholds[11] = {0, 0, 50, 100, 200, 400, 600, 800, 1000, 2000, 3000};
    if (lv < 1) return 0;
    if (lv > 10) return 3000;
    return kThresholds[lv];
}

std::string DnaRarityTag(int32_t rarity) {
    switch (rarity) {
        case 6: return Tr("trial.text-007", "[Rainbow 6]");
        case 5: return Tr("trial.text-008", "[Gold 5]");
        case 4: return Tr("trial.text-009", "[Purple 4]");
        case 3: return Tr("trial.text-010", "[Blue 3]");
        case 2: return Tr("trial.text-011", "[Negative 2]");
        case 1: return Tr("trial.text-012", "[Negative 1]");
        default: return "";
    }
}

std::string StarColorName(uint32_t id) {
    switch (id) {
        case 1001: return Tr("trial.text-013", "Flame orange gold");
        case 1002: return Tr("trial.text-014", "Crimson flame");
        case 1003: return Tr("trial.text-015", "Amber gold");
        case 1004: return Tr("trial.text-016", "Emerald green");
        case 1005: return Tr("trial.text-017", "Spring green");
        case 1006: return Tr("trial.text-018", "Aqua blue");
        case 1007: return Tr("trial.text-019", "Sky blue");
        case 1008: return Tr("trial.text-020", "Deep violet blue");
        case 1009: return Tr("trial.text-021", "Ocean indigo");
        case 1010: return Tr("trial.text-022", "Neon purple");
        case 1011: return Tr("trial.text-023", "Aurora turquoise");
        case 1012: return Tr("trial.text-024", "Scarlet flame");
        case 1013: return Tr("trial.text-025", "Rose red");
        case 1014: return Tr("trial.text-026", "Silver mist blue");
        case 1015: return Tr("trial.text-027", "Sunset gold");
        default: return Tr("trial.text-028", "Off");
    }
}

std::string ElemName(int32_t elem) {
    switch (elem) {
        case 1: return Tr("trial.text-029", "Fire");
        case 2: return Tr("trial.text-030", "Wind");
        case 3: return Tr("trial.text-031", "Earth");
        case 4: return Tr("trial.text-032", "Wood");
        case 5: return Tr("trial.text-033", "Ice");
        case 6: return Tr("trial.text-034", "Water");
        case 7: return Tr("trial.text-035", "Thunder");
        case 8: return Tr("trial.text-036", "Light");
        case 9: return Tr("trial.text-037", "Dark");
        default: return "";
    }
}

std::string RoleName(int32_t tag) {
    switch (tag) {
        case 2001: return Tr("trial.text-038", "Damage");
        case 2002: return Tr("trial.text-039", "Break");
        case 2003: return Tr("trial.text-040", "Support");
        case 2004: return Tr("trial.text-041", "Healing");
        default: return "";
    }
}

void WriteSpecialTable() {

    trial_kibo::FileOutput out(g_files, std::string(kOutDir) + "\\special.txt", std::ios::trunc | std::ios::binary);
    if (!out) return;
    out << "\xEF\xBB\xBF";
    out << "id\tname\n"
        << Tr("trial.text-042", "0\tNormal\n")
        << Tr("trial.text-043", "1\tAlternate color\n")
        << Tr("trial.text-044", "2\tShiny\n")
        << Tr("trial.text-045", "3\tShiny alternate color\n")
        << Tr("trial.text-046", "4\tStar color\n")
        << Tr("trial.text-047", "5\tShiny star color\n");
}

NameTable LoadNameTable(const char* file_name) {
    NameTable table;
    trial_kibo::FileInput in(g_files, std::string(kOutDir) + "\\" + file_name);
    if (!in) return table;
    std::string line;
    bool header = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && static_cast<unsigned char>(line[0]) == 0xEF) {
            if (line.size() >= 3) line = line.substr(3);
        }
        if (header) {
            header = false;
            continue;
        }
        if (line.empty()) continue;
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const int32_t id = std::atoi(line.substr(0, tab).c_str());
        std::string name = Trim(line.substr(tab + 1));
        const auto tab2 = name.find('\t');
        if (tab2 != std::string::npos) name = Trim(name.substr(0, tab2));
        if (id == 0 || name.empty()) continue;
        table.by_id.emplace(id, name);
        table.by_name.emplace(name, id);
    }
    return table;
}

std::vector<CatalogEntry> LoadCatalogFile(const char* file_name, bool has_rarity) {
    std::vector<CatalogEntry> entries;
    trial_kibo::FileInput in(g_files, std::string(kOutDir) + "\\" + file_name);
    if (!in) return entries;
    std::string line;
    bool header = true;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty() && static_cast<unsigned char>(line[0]) == 0xEF && line.size() >= 3) line = line.substr(3);
        if (header) {
            header = false;
            continue;
        }
        if (line.empty()) continue;
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        CatalogEntry entry;
        entry.id = std::atoi(line.substr(0, tab).c_str());
        const auto rest = line.substr(tab + 1);
        const auto tab2 = rest.find('\t');
        entry.name = Trim(tab2 == std::string::npos ? rest : rest.substr(0, tab2));
        if (has_rarity && tab2 != std::string::npos) entry.rarity = std::atoi(rest.substr(tab2 + 1).c_str());
        if (entry.id == 0 || entry.name.empty()) continue;
        entries.push_back(std::move(entry));
    }
    return entries;
}

const CatalogEntry* FindCatalog(const std::vector<CatalogEntry>& catalog, int32_t id) {
    for (const auto& entry : catalog) {
        if (entry.id == id) return &entry;
    }
    return nullptr;
}

bool FilterHit(const CatalogEntry& entry, const char* filter) {
    if (filter == nullptr || filter[0] == '\0') return true;
    if (entry.name.find(filter) != std::string::npos) return true;
    if (entry.mount_tag == 2 && std::string(filter).find(Tr("trial.text-048", "Flying")) != std::string::npos) return true;
    if (entry.mount_tag == 1 && std::string(filter).find(Tr("trial.text-049", "Rideable")) != std::string::npos) return true;
    return std::to_string(entry.id).find(filter) != std::string::npos;
}

bool ResolveNamedId(const NameTable& table, const std::string& raw, int32_t& id, std::string& error, const std::string& label) {
    const auto text = Trim(raw);
    if (text.empty()) {
        id = 0;
        return true;
    }
    char* end = nullptr;
    const auto numeric = std::strtol(text.c_str(), &end, 10);
    if (end != text.c_str() && *end == '\0') {
        id = static_cast<int32_t>(numeric);
        return true;
    }
    const auto it = table.by_name.find(text);
    if (it == table.by_name.end()) {
        error = std::string(Tr("trial.text-050", "Cannot find")) + label + "「" + text + Tr("trial.text-051", "\". Export the table first or use a name from the table");
        return false;
    }
    id = it->second;
    return true;
}

bool LoadCfgFromPath(const std::string& path, UiState& state) {
    std::ifstream in(path);
    if (!in) return false;
    state.custom_name[0] = '\0';
    state.wear_skin_id = 0;
    state.talent_ids[0] = state.talent_ids[1] = state.talent_ids[2] = 0;
    std::string line;
    while (std::getline(in, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == '#') continue;
        const auto split = line.find('=');
        if (split == std::string::npos) continue;
        const auto key = line.substr(0, split);
        const auto value = line.substr(split + 1);
        if (key == "genes") CopyText(state.genes, sizeof(state.genes), value);
        else if (key == "species") CopyText(state.species, sizeof(state.species), value);
        else if (key == "feature") CopyText(state.feature, sizeof(state.feature), value);
        else if (key == "customName") CopyText(state.custom_name, sizeof(state.custom_name), value);
        else if (key == "talents") {
            size_t pos = 0, idx = 0;
            while (pos < value.size() && idx < 3) {
                auto comma = value.find(',', pos);
                auto tok = value.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
                state.talent_ids[idx++] = static_cast<uint32_t>(std::strtoul(tok.c_str(), nullptr, 10));
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
        } else {
            const auto number = static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 10));
            if (key == "seedIndex") state.seed_index = number;
            else if (key == "level" && number >= 1 && number <= 90) state.level = number;
            else if (key == "rank" && number >= 1 && number <= 6) state.rank = number;
            else if (key == "favorLv" && number >= 1 && number <= 10) state.favor_lv = number;
            else if (key == "starSoulStage" && number >= 1 && number <= 6) state.star_soul_stage = number;
            else if (key == "starSoulNode" && number >= 1 && number <= 6) state.star_soul_node = number;
            else if (key == "wearSkinId") state.wear_skin_id = number;
            else if (key == "attrValue") state.attr_value = number;
            else if (key == "starColorId" && (number == 0 || (number >= 1001 && number <= 1015))) state.star_color_id = number;
            else if (key == "targetBox" && number <= 20) state.target_box = number;
            else if (key == "targetSlot" && number <= 30) state.target_slot = number;
            else if (key == "dimHp" && number >= 1 && number <= 10) state.dim_lv[0] = number;
            else if (key == "dimAtk" && number >= 1 && number <= 10) state.dim_lv[1] = number;
            else if (key == "dimDef" && number >= 1 && number <= 10) state.dim_lv[2] = number;
            else if (key == "dimBreak" && number >= 1 && number <= 10) state.dim_lv[3] = number;
            else if (key == "dimCrit" && number >= 1 && number <= 10) state.dim_lv[4] = number;
            else if (key == "dimSpd" && number >= 1 && number <= 10) state.dim_lv[5] = number;
            else if (key == "writeFeature") state.write_feature = number ? 1 : 0;
            else if (key == "writeGenes") state.write_genes = number ? 1 : 0;
            else if (key == "writeSpecial") state.write_special = number ? 1 : 0;
            else if (key == "flash") state.flash = number ? 1 : 0;
            else if (key == "color") state.color = number ? 1 : 0;
            else if (key == "colorful") state.colorful = number ? 1 : 0;
            else if (key == "autoLocalSp") state.auto_local_sp = number ? 1 : 0;
            else if (key == "enableHotkeys") state.enable_hotkeys = number ? 1 : 0;
            else if (key == "configId" && state.species[0] == '\0' && number != 0)
                CopyText(state.species, sizeof(state.species), std::to_string(number));
        }
    }
    state.special_mode = state.write_special != 0
        ? static_cast<int32_t>(EncodeSpecial(state.color, state.flash, state.colorful)) : -1;
    return true;
}

std::string PresetPath(size_t slot) {
    return PluginDir() + "\\preset_" + std::to_string(slot + 1) + ".cfg";
}

std::string EncodeLegacyPreset(const UiState& state) {
    std::ostringstream out;
    out << "species=" << state.species << '\n'
        << "feature=" << state.feature << '\n'
        << "customName=" << state.custom_name << '\n'
        << "seedIndex=" << state.seed_index << '\n'
        << "level=" << state.level << '\n'
        << "rank=" << state.rank << '\n'
        << "favorLv=" << state.favor_lv << '\n'
        << "starSoulStage=" << state.star_soul_stage << '\n'
        << "starSoulNode=" << state.star_soul_node << '\n'
        << "wearSkinId=" << state.wear_skin_id << '\n'
        << "talents=" << state.talent_ids[0] << ',' << state.talent_ids[1] << ',' << state.talent_ids[2] << '\n'
        << "attrValue=" << state.attr_value << '\n'
        << "starColorId=" << state.star_color_id << '\n'
        << "targetBox=" << state.target_box << '\n'
        << "targetSlot=" << state.target_slot << '\n'
        << "dimHp=" << state.dim_lv[0] << '\n'
        << "dimAtk=" << state.dim_lv[1] << '\n'
        << "dimDef=" << state.dim_lv[2] << '\n'
        << "dimBreak=" << state.dim_lv[3] << '\n'
        << "dimCrit=" << state.dim_lv[4] << '\n'
        << "dimSpd=" << state.dim_lv[5] << '\n'
        << "writeFeature=" << state.write_feature << '\n'
        << "writeGenes=" << state.write_genes << '\n'
        << "writeSpecial=" << state.write_special << '\n'
        << "flash=" << state.flash << '\n'
        << "color=" << state.color << '\n'
        << "colorful=" << state.colorful << '\n'
        << "autoLocalSp=" << state.auto_local_sp << '\n'
        << "enableHotkeys=" << state.enable_hotkeys << '\n'
        << "genes=" << state.genes << '\n';
    return out.str();
}

constexpr const char* kSettingsId = "trial-kibo-settings-v1";


nlohmann::json EncodeState(const UiState& state) {
    nlohmann::json j = nlohmann::json::object();
    j["seed_index"] = state.seed_index;
    j["level"] = state.level;
    j["rank"] = state.rank;
    j["favor_lv"] = state.favor_lv;
    j["star_soul_stage"] = state.star_soul_stage;
    j["star_soul_node"] = state.star_soul_node;
    j["wear_skin_id"] = state.wear_skin_id;
    j["attr_value"] = state.attr_value;
    j["star_color_id"] = state.star_color_id;
    j["target_box"] = state.target_box;
    j["target_slot"] = state.target_slot;
    j["write_feature"] = state.write_feature;
    j["write_genes"] = state.write_genes;
    j["write_special"] = state.write_special;
    j["flash"] = state.flash;
    j["color"] = state.color;
    j["colorful"] = state.colorful;
    j["auto_local_sp"] = state.auto_local_sp;
    j["enable_hotkeys"] = state.enable_hotkeys;
    j["species_id"] = state.species_id;
    j["feature_id"] = state.feature_id;
    j["special_mode"] = state.special_mode;
    j["species_mount_filter"] = state.species_mount_filter;
    j["species_elem_filter"] = state.species_elem_filter;
    j["species_role_filter"] = state.species_role_filter;
    j["dna_rarity_filter"] = state.dna_rarity_filter;
    j["species"] = state.species;
    j["feature"] = state.feature;
    j["genes"] = state.genes;
    j["custom_name"] = state.custom_name;
    j["talent_filter"] = state.talent_filter;
    j["species_filter"] = state.species_filter;
    j["dna_filter"] = state.dna_filter;
    j["talent_ids"] = state.talent_ids;
    j["dim_lv"] = state.dim_lv;
    j["selected_genes"] = nlohmann::json::array();
    for (const auto& gene : state.selected_genes)
        j["selected_genes"].push_back({{"id", gene.id}, {"level", gene.level}});
    return j;
}

UiState DecodeState(const nlohmann::json& j) {
    UiState state;
    auto integer = [&](const nlohmann::json& v, int64_t lo, int64_t hi) {
        const auto n = v.get<int64_t>();
        if (n < lo || n > hi) throw std::runtime_error("stored setting exceeds its bounds");
        return n;
    };
    state.seed_index = static_cast<uint32_t>(integer(j.at("seed_index"), 0, 4294967295));
    state.level = static_cast<uint32_t>(integer(j.at("level"), 1, 90));
    state.rank = static_cast<uint32_t>(integer(j.at("rank"), 1, 6));
    state.favor_lv = static_cast<uint32_t>(integer(j.at("favor_lv"), 1, 10));
    state.star_soul_stage = static_cast<uint32_t>(integer(j.at("star_soul_stage"), 1, 6));
    state.star_soul_node = static_cast<uint32_t>(integer(j.at("star_soul_node"), 1, 6));
    state.wear_skin_id = static_cast<uint32_t>(integer(j.at("wear_skin_id"), 0, 4294967295));
    state.attr_value = static_cast<uint32_t>(integer(j.at("attr_value"), 0, 4294967295));
    state.star_color_id = static_cast<uint32_t>(integer(j.at("star_color_id"), 0, 1015));
    state.target_box = static_cast<uint32_t>(integer(j.at("target_box"), 0, 20));
    state.target_slot = static_cast<uint32_t>(integer(j.at("target_slot"), 0, 30));
    state.write_feature = static_cast<int>(integer(j.at("write_feature"), 0, 1));
    state.write_genes = static_cast<int>(integer(j.at("write_genes"), 0, 1));
    state.write_special = static_cast<int>(integer(j.at("write_special"), 0, 1));
    state.flash = static_cast<int>(integer(j.at("flash"), 0, 1));
    state.color = static_cast<int>(integer(j.at("color"), 0, 1));
    state.colorful = static_cast<int>(integer(j.at("colorful"), 0, 1));
    state.auto_local_sp = static_cast<int>(integer(j.at("auto_local_sp"), 0, 1));
    state.enable_hotkeys = static_cast<int>(integer(j.at("enable_hotkeys"), 0, 1));
    state.species_id = static_cast<int32_t>(integer(j.at("species_id"), 0, 2147483647));
    state.feature_id = static_cast<int32_t>(integer(j.at("feature_id"), 0, 2147483647));
    state.special_mode = static_cast<int32_t>(integer(j.at("special_mode"), -1, 5));
    state.species_mount_filter = static_cast<int32_t>(integer(j.at("species_mount_filter"), 0, 2));
    state.species_elem_filter = static_cast<int32_t>(integer(j.at("species_elem_filter"), 0, 9));
    state.species_role_filter = static_cast<int32_t>(integer(j.at("species_role_filter"), 0, 2004));
    state.dna_rarity_filter = static_cast<int32_t>(integer(j.at("dna_rarity_filter"), -1, 6));
    { const auto text = j.at("species").get<std::string>();
      if (text.size() >= sizeof(state.species) || text.find('\0') != std::string::npos) throw std::runtime_error("invalid stored text");
      CopyText(state.species, sizeof(state.species), text); }
    { const auto text = j.at("feature").get<std::string>();
      if (text.size() >= sizeof(state.feature) || text.find('\0') != std::string::npos) throw std::runtime_error("invalid stored text");
      CopyText(state.feature, sizeof(state.feature), text); }
    { const auto text = j.at("genes").get<std::string>();
      if (text.size() >= sizeof(state.genes) || text.find('\0') != std::string::npos) throw std::runtime_error("invalid stored text");
      CopyText(state.genes, sizeof(state.genes), text); }
    { const auto text = j.at("custom_name").get<std::string>();
      if (text.size() >= sizeof(state.custom_name) || text.find('\0') != std::string::npos) throw std::runtime_error("invalid stored text");
      CopyText(state.custom_name, sizeof(state.custom_name), text); }
    { const auto text = j.at("talent_filter").get<std::string>();
      if (text.size() >= sizeof(state.talent_filter) || text.find('\0') != std::string::npos) throw std::runtime_error("invalid stored text");
      CopyText(state.talent_filter, sizeof(state.talent_filter), text); }
    { const auto text = j.at("species_filter").get<std::string>();
      if (text.size() >= sizeof(state.species_filter) || text.find('\0') != std::string::npos) throw std::runtime_error("invalid stored text");
      CopyText(state.species_filter, sizeof(state.species_filter), text); }
    { const auto text = j.at("dna_filter").get<std::string>();
      if (text.size() >= sizeof(state.dna_filter) || text.find('\0') != std::string::npos) throw std::runtime_error("invalid stored text");
      CopyText(state.dna_filter, sizeof(state.dna_filter), text); }
    if (j.at("talent_ids").size() != 3) throw std::runtime_error("invalid stored array");
    for (size_t i = 0; i < 3; ++i) state.talent_ids[i] = static_cast<uint32_t>(integer(j.at("talent_ids").at(i), 0, 4294967295));
    if (j.at("dim_lv").size() != 6) throw std::runtime_error("invalid stored array");
    for (size_t i = 0; i < 6; ++i) state.dim_lv[i] = static_cast<uint32_t>(integer(j.at("dim_lv").at(i), 1, 10));
    if (j.at("selected_genes").size() > 12) throw std::runtime_error("too many stored genes");
    for (const auto& gene : j.at("selected_genes"))
        state.selected_genes.push_back({static_cast<int32_t>(integer(gene.at("id"), 1, INT32_MAX)),
            static_cast<uint32_t>(integer(gene.at("level"), 0, 10))});
    // Numeric picker IDs are persisted directly; do not reparse localized names.
    state.picker_synced = 1;
    return state;
}

void SaveSettings(Plugin& plugin) {
    if (plugin.ui_state == plugin.saved_state && !plugin.presets_dirty) return;
    const auto document = nlohmann::json{{"current", EncodeState(plugin.ui_state)}, {"presets", plugin.presets}}.dump();
    if (plugin.save.Queue(document)) {
        plugin.saved_state = plugin.ui_state;
        plugin.presets_dirty = false;
    }
}

void SyncPicker(Plugin& plugin, UiState& form);
void EnsureCatalog(Plugin& plugin);
void SyncLegacyPreset(Plugin& plugin, UiState& form);

bool LoadSettings(Plugin& plugin, const CabbirdHostApiV1* host) {
    const auto [found, schema_text] = g_files.Read(OutDir() + "\\settings.schema.json");
    if (!found) return false;
    CabbirdGenerationHandleV1 schema{};
    if (!Succeeded(plugin.config->register_schema(plugin.config->user, StringView(kSettingsId), 1,
            {reinterpret_cast<const uint8_t*>(schema_text.data()), schema_text.size()}, &schema))) return false;
    plugin.save.Bind(host, plugin.config, kSettingsId, 1);
    uint32_t version{};
    size_t size{};
    auto status = plugin.config->read(plugin.config->user, StringView(kSettingsId), &version, {nullptr, 0}, &size);
    if (status.code == CABBIRD_STATUS_V1_NOT_FOUND) {
        LoadCfgFromPath(kCfg, plugin.ui_state);
        EnsureCatalog(plugin);
        for (size_t i = 0; i < plugin.presets.size(); ++i) {
            UiState preset;
            if (LoadCfgFromPath(PresetPath(i), preset)) {
                SyncLegacyPreset(plugin, preset);
                plugin.presets[i] = EncodeState(preset);
            }
        }
        plugin.presets_dirty = true;
        SaveSettings(plugin);
        return true;
    }
    if (!Succeeded(status) || version != 1 || size == 0 || size > 65536) return false;
    std::vector<uint8_t> bytes(size);
    status = plugin.config->read(plugin.config->user, StringView(kSettingsId), &version,
        {bytes.data(), bytes.size()}, &size);
    if (!Succeeded(status) || version != 1 || size > bytes.size()) return false;
    const auto j = nlohmann::json::parse(bytes.begin(), bytes.begin() + size);
    const auto state = DecodeState(j.at("current"));
    const auto presets = j.at("presets").get<std::array<nlohmann::json, 4>>();
    for (const auto& preset : presets) if (!preset.is_null()) (void)DecodeState(preset);
    plugin.ui_state = state;
    plugin.saved_state = state;
    plugin.presets = presets;
    return true;
}

bool ParseGenes(const char* text, const NameTable& dna_names, std::vector<Gene>& out, std::string& error) {
    out.clear();
    if (text == nullptr || text[0] == '\0') return true;
    const std::string source(text);
    size_t cursor = 0;
    uint32_t index = 0;
    while (cursor < source.size()) {
        while (cursor < source.size() && (source[cursor] == ' ' || source[cursor] == ',')) ++cursor;
        if (cursor >= source.size()) break;
        size_t end = cursor;
        while (end < source.size() && source[end] != ',') ++end;
        std::string token = Trim(source.substr(cursor, end - cursor));
        cursor = end;
        if (token.empty()) continue;

        std::string name_or_id = token;
        unsigned long level = 0;
        unsigned long pos = index + 1;
        const auto colon1 = token.find(':');
        if (colon1 != std::string::npos) {
            name_or_id = Trim(token.substr(0, colon1));
            const auto rest = token.substr(colon1 + 1);
            const auto colon2 = rest.find(':');
            char* parse_end = nullptr;
            if (colon2 == std::string::npos) {
                level = std::strtoul(rest.c_str(), &parse_end, 10);
                if (parse_end == rest.c_str()) {
                    error = Tr("trial.text-052", "Gene \"") + token + Tr("trial.text-053", "\" has an invalid level. Use name:level:position");
                    return false;
                }
            } else {
                level = std::strtoul(rest.substr(0, colon2).c_str(), &parse_end, 10);
                if (parse_end == rest.c_str()) {
                    error = Tr("trial.text-052", "Gene \"") + token + Tr("trial.text-054", "\" has an invalid level");
                    return false;
                }
                const auto pos_text = rest.substr(colon2 + 1);
                pos = std::strtoul(pos_text.c_str(), &parse_end, 10);
                if (parse_end == pos_text.c_str()) {
                    error = Tr("trial.text-052", "Gene \"") + token + Tr("trial.text-055", "\" has an invalid position");
                    return false;
                }
            }
        }

        int32_t id = 0;
        if (!ResolveNamedId(dna_names, name_or_id, id, error, Tr("trial.text-056", "Gene"))) return false;
        if (id <= 0) {
            error = Tr("trial.text-052", "Gene \"") + name_or_id + Tr("trial.text-057", "\" is invalid");
            return false;
        }
        out.push_back(Gene{static_cast<uint32_t>(id), static_cast<uint32_t>(level), static_cast<uint32_t>(pos)});
        ++index;
    }
    return true;
}

std::string GenesText(const std::vector<Gene>& genes) {
    std::ostringstream out;
    for (size_t i = 0; i < genes.size(); ++i) {
        if (i != 0) out << ',';
        out << genes[i].id << ':' << genes[i].level << ':' << genes[i].pos;
    }
    return out.str();
}

uint64_t TrialGuid(uint64_t owned, uint32_t config_id) {
    return (owned & 0xFF000000FFFFFFFFULL) |
        ((static_cast<uint64_t>(config_id) & 0x00FFFFFFULL) << 32);
}

bool InvokeDone(Context& runtime, const MethodInfo* method, Il2CppObject* instance, void** args, Object** exception) {
    Object* ignored = nullptr;
    return runtime.Invoke(method, instance, args, &ignored, exception);
}

bool InvokeI32(Context& runtime, const MethodInfo* method, Il2CppObject* instance, void** args, int32_t& value) {
    Object* boxed = nullptr;
    if (!runtime.Invoke(method, instance, args, &boxed) || boxed == nullptr) return false;
    const auto* raw = static_cast<const int32_t*>(runtime.Functions().il2cpp_object_unbox(boxed));
    if (raw == nullptr) return false;
    value = *raw;
    return true;
}

bool InvokeU32(Context& runtime, const MethodInfo* method, Il2CppObject* instance, void** args, uint32_t& value) {
    int32_t raw = 0;
    if (!InvokeI32(runtime, method, instance, args, raw)) return false;
    value = static_cast<uint32_t>(raw);
    return true;
}

bool ReadI32(Context& runtime, Il2CppObject* object, const char* name, int32_t& value) {
    auto* field = runtime.FindField(runtime.Functions().il2cpp_object_get_class(object), name);
    if (field == nullptr) return false;
    runtime.Functions().il2cpp_field_get_value(object, field, &value);
    return true;
}

bool ReadU32(Context& runtime, Il2CppObject* object, const char* name, uint32_t& value) {
    int32_t raw = 0;
    if (!ReadI32(runtime, object, name, raw)) return false;
    value = static_cast<uint32_t>(raw);
    return true;
}

bool ReadU64(Context& runtime, Il2CppObject* object, const char* name, uint64_t& value) {
    auto* field = runtime.FindField(runtime.Functions().il2cpp_object_get_class(object), name);
    if (field == nullptr) return false;
    runtime.Functions().il2cpp_field_get_value(object, field, &value);
    return true;
}

bool ReadObject(Context& runtime, Il2CppObject* object, const char* name, Object*& value) {
    auto* field = runtime.FindField(runtime.Functions().il2cpp_object_get_class(object), name);
    if (field == nullptr) return false;
    value = nullptr;
    runtime.Functions().il2cpp_field_get_value(object, field, &value);
    return true;
}

Object* StaticObject(Context& runtime, Il2CppClass* klass, const char* name) {
    auto* field = runtime.FindField(klass, name);
    if (field == nullptr) return nullptr;
    if ((runtime.Functions().il2cpp_field_get_flags(field) & kFieldStatic) == 0) return nullptr;
    Object* value = nullptr;
    runtime.Functions().il2cpp_field_static_get_value(field, &value);
    return value;
}

Object* TypeObject(Context& runtime, Il2CppClass* klass) {
    if (klass == nullptr) return nullptr;
    auto* type = runtime.Functions().il2cpp_class_get_type(klass);
    if (type == nullptr) return nullptr;
    return runtime.Functions().il2cpp_type_get_object(type);
}

std::string ClassName(Context& runtime, Il2CppClass* klass) {
    if (klass == nullptr) return {};
    auto* type = runtime.Functions().il2cpp_class_get_type(klass);
    return type == nullptr ? std::string{} : runtime.TypeName(type);
}

bool NameHas(const std::string& name, const char* needle) {
    return needle != nullptr && name.find(needle) != std::string::npos;
}

bool ReadPointer(std::uintptr_t address, Object** out) {
    if (out == nullptr) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(address), sizeof(*out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = nullptr;
        return false;
    }
}

bool ReadI32Raw(std::uintptr_t address, int32_t* out) {
    if (out == nullptr) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(address), sizeof(*out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = 0;
        return false;
    }
}

bool ReadF32Raw(std::uintptr_t address, float* out) {
    if (out == nullptr) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(address), sizeof(*out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = 0;
        return false;
    }
}

bool ReadU64Raw(std::uintptr_t address, uint64_t* out) {
    if (out == nullptr) return false;
    __try {
        std::memcpy(out, reinterpret_cast<const void*>(address), sizeof(*out));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *out = 0;
        return false;
    }
}

bool WriteI32Raw(std::uintptr_t address, int32_t value) {
    __try {
        std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteU64Raw(std::uintptr_t address, uint64_t value) {
    __try {
        std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WritePointerRaw(std::uintptr_t address, Object* value) {
    __try {
        std::memcpy(reinterpret_cast<void*>(address), &value, sizeof(value));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool PlausibleObject(const Object* value) {
    const auto address = reinterpret_cast<std::uintptr_t>(value);
    return address >= 0x10000 && address < 0x0000800000000000ULL && (address & 7U) == 0;
}

Object* DictionaryValueByClass(Context& runtime, Object* dictionary, const char* needle) {
    if (dictionary == nullptr || needle == nullptr) return nullptr;
    int32_t count = 0;
    Object* entries = nullptr;
    if (!ReadI32(runtime, dictionary, "_count", count) || !ReadObject(runtime, dictionary, "_entries", entries) ||
        entries == nullptr || count <= 0 || count > 20000) {
        return nullptr;
    }
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return nullptr;
    // Same entry layout the loaded player-teleport profile uses for this client:
    // 24-byte dictionary entries, reference value at byte 16.
    const uint32_t stride = g_layout.wide_size;
    const uint32_t value_offset = g_layout.wide_value;
    const auto length = runtime.Functions().il2cpp_array_length(entries);
    if (length < static_cast<uint32_t>(count)) return nullptr;
    for (int32_t row = 0; row < count; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * stride;
        int32_t hash = 0;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash == -1) continue;
        Object* value = nullptr;
        if (!ReadPointer(entry + value_offset, &value) || !PlausibleObject(value)) continue;
        const auto name = ClassName(runtime, runtime.Functions().il2cpp_object_get_class(value));
        if (name == needle || (name.size() > std::strlen(needle) && name.ends_with(needle) && name[name.size() - std::strlen(needle) - 1] == '.'))
            return value;
    }
    return nullptr;
}

std::string ManagedText(Context& runtime, Object* exception) {
    if (exception == nullptr) return {};
    const auto* method = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(exception), "ToString", 0);
    Object* text = nullptr;
    if (method == nullptr || !runtime.Invoke(method, exception, nullptr, &text) || text == nullptr) return Tr("trial.text-058", "Managed invocation failed");
    const auto value = runtime.ReadString(text);
    return value ? *value : Tr("trial.text-058", "Managed invocation failed");
}

bool ForEachPair(Context& runtime, Object* dictionary, bool (*visit)(Context&, Object*, void*), void* user, std::string& error) {
    if (dictionary == nullptr) {
        error = Tr("trial.text-059", "Dictionary is empty");
        return false;
    }
    auto* dictionary_class = runtime.Functions().il2cpp_object_get_class(dictionary);
    const auto* get_enumerator = runtime.FindMethod(dictionary_class, "GetEnumerator", 0);
    Object* enumerator = nullptr;
    if (get_enumerator == nullptr || !runtime.Invoke(get_enumerator, dictionary, nullptr, &enumerator) || enumerator == nullptr) {
        error = Tr("trial.text-060", "Dictionary has no GetEnumerator");
        return false;
    }
    auto* enumerator_class = runtime.Functions().il2cpp_object_get_class(enumerator);
    const auto* move_next = runtime.FindMethod(enumerator_class, "MoveNext", 0);
    const auto* get_current = runtime.FindMethod(enumerator_class, "get_Current", 0);
    if (move_next == nullptr || get_current == nullptr) {
        error = Tr("trial.text-061", "Dictionary enumerator has no MoveNext or Current");
        return false;
    }
    for (int step = 0; step < 20000; ++step) {
        Object* boxed = nullptr;
        if (!runtime.Invoke(move_next, enumerator, nullptr, &boxed) || boxed == nullptr) {
            error = Tr("trial.text-062", "MoveNext failed");
            return false;
        }
        const auto* flag = static_cast<const uint8_t*>(runtime.Functions().il2cpp_object_unbox(boxed));
        if (flag == nullptr || *flag == 0) return true;
        Object* pair = nullptr;
        if (!runtime.Invoke(get_current, enumerator, nullptr, &pair) || pair == nullptr) {
            error = Tr("trial.text-063", "Current failed");
            return false;
        }
        if (!visit(runtime, pair, user)) return true;
    }
    return true;
}

struct PetCollect {
    std::vector<Owned>* pets{};
    std::string* error{};
};

bool ReadGenes(Context& runtime, Object* pet, std::vector<Gene>& genes, std::string&) {
    Object* list = nullptr;
    if (!ReadObject(runtime, pet, "geneInfos", list) || !PlausibleObject(list)) return true;
    int32_t count = 0;
    Object* items = nullptr;
    if (!ReadI32(runtime, list, "_size", count) || !ReadObject(runtime, list, "_items", items) || !PlausibleObject(items)) return true;
    if (count < 0 || count > 64) count = 64;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return true;
    for (int32_t index = 0; index < count; ++index) {
        Object* gene = nullptr;
        const auto address = reinterpret_cast<std::uintptr_t>(items) + header + static_cast<std::size_t>(index) * sizeof(void*);
        if (!ReadPointer(address, &gene) || !PlausibleObject(gene)) continue;
        Gene item{};
        ReadU32(runtime, gene, "geneId", item.id);
        ReadU32(runtime, gene, "geneLv", item.level);
        ReadU32(runtime, gene, "pos", item.pos);
        genes.push_back(item);
    }
    return true;
}

bool CollectPet(Context& runtime, Object* pair, void* user) {
    auto* collect = static_cast<PetCollect*>(user);
    if (static_cast<int>(collect->pets->size()) >= kMaxPets) return false;
    Owned owned{};
    Object* pet = nullptr;
    if (!ReadU64(runtime, pair, "key", owned.guid) || !ReadObject(runtime, pair, "value", pet) || pet == nullptr) {
        *collect->error = Tr("trial.text-064", "Cannot read the kibo dictionary key or value");
        return false;
    }
    ReadI32(runtime, pet, "configId", owned.config_id);
    ReadI32(runtime, pet, "lv", owned.level);
    ReadU32(runtime, pet, "feature", owned.feature);
    ReadU32(runtime, pet, "rank", owned.rank);
    ReadU32(runtime, pet, "special", owned.special);
    Object* name = nullptr;
    if (ReadObject(runtime, pet, "petName", name) && name != nullptr) {
        if (const auto text = runtime.ReadString(name)) owned.name = *text;
    }
    if (!ReadGenes(runtime, pet, owned.genes, *collect->error)) return false;
    collect->pets->push_back(std::move(owned));
    return true;
}

Object* PetStore(Context& runtime, std::string& error) {
    auto* play_class = runtime.FindClassAnyImage("Azur.Gameplay.Core.Play", "AzurPlay");
    auto* plays = StaticObject(runtime, play_class, "m_AzurPlaysDict");
    auto* home = DictionaryValueByClass(runtime, plays, "HomeManager");
    Object* store = nullptr;
    if (PlausibleObject(home)) ReadObject(runtime, home, "m_petStore", store);
    if (PlausibleObject(store)) return store;
    auto* manager_class = runtime.FindClassAnyImage("Lens.Gameplay.UI", "StoreManager");
    auto* manager = StaticObject(runtime, manager_class, "p_instance");
    Object* stores = nullptr;
    if (PlausibleObject(manager)) ReadObject(runtime, manager, "m_typeDict", stores);
    store = DictionaryValueByClass(runtime, stores, "PetStore");
    if (PlausibleObject(store)) return store;
    error = Tr("trial.text-065", "PetStore not found. Enter the game world before exporting");
    return nullptr;
}

int32_t DictionaryCount(Context& runtime, Object* dictionary) {
    int32_t count = 0;
    if (!PlausibleObject(dictionary) || !ReadI32(runtime, dictionary, "_count", count)) return -1;
    return count;
}

bool AppendPets(Context& runtime, Object* dictionary, std::vector<Owned>& pets, std::string& error) {
    int32_t count = 0;
    Object* entries = nullptr;
    if (!PlausibleObject(dictionary) || !ReadI32(runtime, dictionary, "_count", count) ||
        !ReadObject(runtime, dictionary, "_entries", entries) || !PlausibleObject(entries) || count <= 0) {
        return true;
    }
    const auto header = runtime.ArrayElementBase();
    if (header == 0 || count > 20000) {
        error = Tr("trial.text-066", "Invalid kibo dictionary entries");
        return false;
    }
    for (int32_t row = 0; row < count && static_cast<int>(pets.size()) < kMaxPets; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
        int32_t hash = 0;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash == -1) continue;
        Owned owned{};
        Object* pet = nullptr;
        if (!ReadU64Raw(entry + g_layout.key, &owned.guid) || !ReadPointer(entry + g_layout.wide_value, &pet) || !PlausibleObject(pet)) continue;
        if (std::any_of(pets.begin(), pets.end(), [&](const Owned& existing) { return existing.guid == owned.guid; })) continue;
        ReadI32(runtime, pet, "configId", owned.config_id);
        ReadI32(runtime, pet, "lv", owned.level);
        ReadU32(runtime, pet, "feature", owned.feature);
        ReadU32(runtime, pet, "rank", owned.rank);
        ReadU32(runtime, pet, "special", owned.special);
        Object* name = nullptr;
        if (ReadObject(runtime, pet, "petName", name) && PlausibleObject(name)) {
            if (const auto text = runtime.ReadString(name)) owned.name = *text;
        }
        if (!ReadGenes(runtime, pet, owned.genes, error)) return false;
        pets.push_back(std::move(owned));
    }
    return true;
}

bool LoadOwned(Context& runtime, std::vector<Owned>& pets, std::string& error) {
    auto* store = PetStore(runtime, error);
    if (store == nullptr) return false;
    Object* owned = nullptr;
    Object* all = nullptr;
    ReadObject(runtime, store, "ownPetDic", owned);
    ReadObject(runtime, store, "petDic", all);
    const auto owned_count = DictionaryCount(runtime, owned);
    const auto all_count = DictionaryCount(runtime, all);
    if (!AppendPets(runtime, owned, pets, error) || !AppendPets(runtime, all, pets, error)) return false;
    error = "ownPetDic=" + std::to_string(owned_count) + " petDic=" + std::to_string(all_count);
    return true;
}

void WriteOwned(const std::vector<Owned>& pets) {

    trial_kibo::FileOutput out(g_files, std::string(kOutDir) + "\\owned_pets.txt", std::ios::trunc | std::ios::binary);
    if (!out) return;
    out << "\xEF\xBB\xBF";
    out << "index\tguid\tconfigId\tfeature\tlevel\trank\tspecial\tspecialName\tname\tgenes\n";
    for (size_t i = 0; i < pets.size(); ++i) {
        const auto& pet = pets[i];
        out << i << '\t' << pet.guid << '\t' << pet.config_id << '\t' << pet.feature << '\t'
            << pet.level << '\t' << pet.rank << '\t' << pet.special << '\t' << SpecialName(pet.special) << '\t'
            << pet.name << '\t' << GenesText(pet.genes) << '\n';
    }
}

std::string LangValue(Context& runtime, Object* lang) {
    if (lang == nullptr) return {};
    const auto* get_value = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(lang), "get_value", 0);
    Object* text = nullptr;
    if (get_value == nullptr || !runtime.Invoke(get_value, lang, nullptr, &text) || text == nullptr) return {};
    const auto value = runtime.ReadString(text);
    return value ? *value : std::string{};
}

Object* TableInstance(Context& runtime, const char* name, std::string& error) {
    auto* klass = runtime.FindClassAnyImage("Azur.Gameplay.Table", name);
    if (klass == nullptr) {
        error = std::string(Tr("trial.text-067", "Table not found: ")) + name;
        return nullptr;
    }
    if (auto* instance = StaticObject(runtime, klass, "s_Instance"); PlausibleObject(instance)) return instance;
    const auto* get_instance = runtime.FindMethod(klass, "GetInstance", 1);
    bool force = false;
    void* instance_args[]{&force};
    Object* created = nullptr;
    if (get_instance != nullptr && runtime.Invoke(get_instance, nullptr, instance_args, &created) && PlausibleObject(created))
        return created;
    error = std::string(name) + Tr("trial.text-068", " is not loaded");
    return nullptr;
}

struct KeyCollect {
    std::vector<int32_t>* keys{};
};

bool CollectKey(Context& runtime, Object* pair, void* user) {
    auto* collect = static_cast<KeyCollect*>(user);
    if (static_cast<int>(collect->keys->size()) >= kMaxRows) return false;
    int32_t key = 0;
    if (!ReadI32(runtime, pair, "key", key)) return false;
    collect->keys->push_back(key);
    return true;
}

const MethodInfo* MethodOf(Context& runtime, Object* object, const char* name, int argc) {
    if (!PlausibleObject(object)) return nullptr;
    for (auto* klass = runtime.Functions().il2cpp_object_get_class(object); klass != nullptr;
         klass = runtime.Functions().il2cpp_class_get_parent(klass)) {
        if (const auto* method = runtime.Functions().il2cpp_class_get_method_from_name(klass, name, argc)) return method;
    }
    return nullptr;
}

std::vector<std::string> SchemeNames(Context& runtime, Object* reader) {
    std::vector<std::string> names;
    Object* array = nullptr;
    if (!ReadObject(runtime, reader, "m_SchemeNames", array) || !PlausibleObject(array)) return names;
    const auto count = runtime.Functions().il2cpp_array_length(array);
    const auto header = runtime.ArrayElementBase();
    if (header == 0 || count > 256) return names;
    for (uint32_t index = 0; index < count; ++index) {
        Object* item = nullptr;
        const auto address = reinterpret_cast<std::uintptr_t>(array) + header + static_cast<std::size_t>(index) * sizeof(void*);
        if (!ReadPointer(address, &item) || !PlausibleObject(item)) {
            names.emplace_back();
            continue;
        }
        names.push_back(runtime.ReadString(item).value_or(""));
    }
    return names;
}

bool ColumnExists(const std::vector<std::string>& names, const char* column) {
    return std::find(names.begin(), names.end(), column) != names.end();
}

std::vector<int32_t> FieldTypes(Context& runtime, Object* reader) {
    std::vector<int32_t> types;
    Object* array = nullptr;
    if (!ReadObject(runtime, reader, "m_FieldTypes", array) || !PlausibleObject(array)) return types;
    const auto count = runtime.Functions().il2cpp_array_length(array);
    const auto header = runtime.ArrayElementBase();
    if (header == 0 || count > 256) return types;
    for (uint32_t index = 0; index < count; ++index) {
        int32_t value = 0;
        if (!ReadI32Raw(reinterpret_cast<std::uintptr_t>(array) + header + static_cast<std::size_t>(index) * 4, &value)) break;
        types.push_back(value);
    }
    return types;
}

Object* ColumnObject(Context& runtime, Object* reader, const char* column) {
    Object* array = nullptr;
    if (!ReadObject(runtime, reader, "m_SchemeNames", array) || !PlausibleObject(array)) return nullptr;
    const auto count = runtime.Functions().il2cpp_array_length(array);
    const auto header = runtime.ArrayElementBase();
    if (header == 0 || count > 256) return nullptr;
    for (uint32_t index = 0; index < count; ++index) {
        Object* item = nullptr;
        const auto address = reinterpret_cast<std::uintptr_t>(array) + header + static_cast<std::size_t>(index) * sizeof(void*);
        if (!ReadPointer(address, &item) || !PlausibleObject(item)) continue;
        if (runtime.ReadString(item).value_or("") == column) return item;
    }
    return nullptr;
}

std::string ReadLang(Context& runtime, Object* reader, const MethodInfo* method, Object* column) {
    if (method == nullptr || column == nullptr) return {};
    void* args[]{column};
    Object* lang = nullptr;
    Object* exception = nullptr;
    if (!runtime.Invoke(method, reader, args, &lang, &exception) || !PlausibleObject(lang)) return {};
    const auto* get_value = MethodOf(runtime, lang, "get_value", 0);
    Object* text = nullptr;
    if (get_value == nullptr || !runtime.Invoke(get_value, lang, nullptr, &text) || !PlausibleObject(text)) return {};
    return runtime.ReadString(text).value_or("");
}

const MethodInfo* ClosedMethod(Context& runtime, Il2CppClass* klass, const char* name, int argc) {
    for (; klass != nullptr; klass = runtime.Functions().il2cpp_class_get_parent(klass)) {
        const auto type_name = ClassName(runtime, klass);
        const auto tick = type_name.find('`');
        if (tick != std::string::npos && type_name.find('<', tick) == std::string::npos &&
            type_name.find('[', tick) == std::string::npos) continue;
        if (const auto* method = runtime.Functions().il2cpp_class_get_method_from_name(klass, name, argc)) return method;
    }
    return nullptr;
}

bool MoveNext(Context& runtime, Object* enumerator, const MethodInfo* method) {
    Object* boxed = nullptr;
    if (method == nullptr || !runtime.Invoke(method, enumerator, nullptr, &boxed) || boxed == nullptr) return false;
    const auto* flag = static_cast<const uint8_t*>(runtime.Functions().il2cpp_object_unbox(boxed));
    return flag != nullptr && *flag != 0;
}

std::string LangText(Context& runtime, Object* lang) {
    if (!PlausibleObject(lang)) return {};
    const auto* get_value = MethodOf(runtime, lang, "get_value", 0);
    Object* text = nullptr;
    if (get_value == nullptr || !runtime.Invoke(get_value, lang, nullptr, &text) || !PlausibleObject(text)) return {};
    return runtime.ReadString(text).value_or("");
}

bool ClassLooksLikeValueType(Context& runtime, Object* boxed) {
    if (!PlausibleObject(boxed)) return false;
    const auto name = ClassName(runtime, runtime.Functions().il2cpp_object_get_class(boxed));
    return name.find("TDPet") != std::string::npos || name.find("VString") != std::string::npos ||
           name.find("ValueType") != std::string::npos;
}

Object* ValueThis(Context& runtime, Object* boxed) {
    if (!PlausibleObject(boxed)) return nullptr;
    if (!ClassLooksLikeValueType(runtime, boxed)) return boxed;
    void* raw = runtime.Functions().il2cpp_object_unbox(boxed);
    return raw != nullptr ? reinterpret_cast<Object*>(raw) : nullptr;
}

std::string ReadBoxedString(Context& runtime, Object* boxed) {
    if (!PlausibleObject(boxed)) return {};
    return runtime.ReadString(boxed).value_or("");
}

bool UsableDisplayName(const std::string& name) {
    if (name.empty() || name == "0") return false;
    return name.find_first_not_of("0123456789-") != std::string::npos;
}

std::string LookupLang(Context& runtime, const MethodInfo* get_lang_value, Object* group_object, long long lang_key) {
    if (get_lang_value == nullptr || group_object == nullptr || lang_key == 0) return {};
    void* lang_args[]{group_object, &lang_key};
    Object* text = nullptr;
    if (!runtime.Invoke(get_lang_value, nullptr, lang_args, &text) || !PlausibleObject(text)) return {};
    return ReadBoxedString(runtime, text);
}

Object* RemapGroup(Context& runtime, const char* group_name) {
    Object* group = runtime.Functions().il2cpp_string_new(group_name);
    auto* helper = runtime.FindClassAnyImage("Azur.Gameplay.Core.Table", "TableHelper");
    const auto* get_table_name = helper != nullptr ? runtime.FindMethod(helper, "GetTableName", 1) : nullptr;
    if (get_table_name == nullptr || group == nullptr) return group;
    void* args[]{group};
    Object* remapped = nullptr;
    if (runtime.Invoke(get_table_name, nullptr, args, &remapped) && PlausibleObject(remapped)) return remapped;
    return group;
}

std::string ResolveRowName(Context& runtime, Object* row, Object* table, Object* reader,
                           const MethodInfo* get_vstring, const MethodInfo* get_lang_value, Object* group_object,
                           bool feature, bool has_rarity, int32_t row_offset, std::string& sample) {
    sample.clear();
    const char* scheme = feature ? "feature" : "name";

    // Path A: read the row stream the same way DataStreamReaderXCMMap does.
    if (PlausibleObject(reader) && row_offset > 0) {
        const auto* begin = MethodOf(runtime, reader, "BeginDataRow", 1);
        const auto* read_cur = MethodOf(runtime, reader, "ReadCurRowString", 1);
        const auto* read_lang = MethodOf(runtime, reader, "ReadLangString", 1);
        if (begin != nullptr) {
            void* begin_args[]{&row_offset};
            Object* ignored = nullptr;
            InvokeDone(runtime, begin, reader, begin_args, &ignored);
        }
        if (read_cur != nullptr) {
            Object* scheme_object = runtime.Functions().il2cpp_string_new(scheme);
            void* cur_args[]{scheme_object};
            Object* key_text_object = nullptr;
            Object* exception = nullptr;
            if (runtime.Invoke(read_cur, reader, cur_args, &key_text_object, &exception) && PlausibleObject(key_text_object)) {
                const auto key_text = ReadBoxedString(runtime, key_text_object);
                if (!key_text.empty()) {
                    long long lang_key = std::strtoll(key_text.c_str(), nullptr, 10);
                    auto name = LookupLang(runtime, get_lang_value, group_object, lang_key);
                    if (UsableDisplayName(name)) return name;
                    if (UsableDisplayName(key_text)) return key_text;
                    sample = std::string("ReadCurRowString key=") + key_text + " langEmpty";
                }
            } else if (exception != nullptr) {
                sample = "ReadCurRowString " + ManagedText(runtime, exception);
            }
        }
        if (read_lang != nullptr && begin != nullptr) {
            // name/feature is column 1 after id; seek to row start, skip id, then ReadLangString(group).
            void* begin_args[]{&row_offset};
            Object* ignored = nullptr;
            InvokeDone(runtime, begin, reader, begin_args, &ignored);
            if (const auto* read_int = MethodOf(runtime, reader, "ReadInt", 0)) {
                Object* boxed = nullptr;
                runtime.Invoke(read_int, reader, nullptr, &boxed);
            }
            void* lang_args[]{group_object};
            Object* lang = nullptr;
            Object* exception = nullptr;
            if (runtime.Invoke(read_lang, reader, lang_args, &lang, &exception) && PlausibleObject(lang)) {
                long long lang_key = 0;
                if (auto* field = runtime.FindField(runtime.Functions().il2cpp_object_get_class(lang), "langKey"))
                    runtime.Functions().il2cpp_field_get_value(lang, field, &lang_key);
                auto name = LangText(runtime, lang);
                if (!UsableDisplayName(name)) name = LookupLang(runtime, get_lang_value, group_object, lang_key);
                if (UsableDisplayName(name)) return name;
                if (sample.empty()) sample = "ReadLangString langKey=" + std::to_string(lang_key);
            } else if (exception != nullptr && sample.empty()) {
                sample = "ReadLangString " + ManagedText(runtime, exception);
            }
        }
    }

    Object* self = ValueThis(runtime, row);
    if (self == nullptr) return {};

    // Path B: TDPet.GetName(0) / get_name / get_feature on the unboxed row.
    if (!feature && !has_rarity) {
        const auto* get_name = MethodOf(runtime, row, "GetName", 1);
        if (get_name != nullptr) {
            int32_t special = 0;
            void* args[]{&special};
            Object* text = nullptr;
            Object* exception = nullptr;
            if (runtime.Invoke(get_name, self, args, &text, &exception) && PlausibleObject(text)) {
                const auto name = ReadBoxedString(runtime, text);
                if (UsableDisplayName(name)) return name;
                if (sample.empty()) sample = "GetName=[" + name + "]";
            } else if (exception != nullptr && sample.empty()) {
                sample = "GetName " + ManagedText(runtime, exception);
            }
        }
    }

    const char* prop = feature ? "get_feature" : "get_name";
    if (const auto* getter = MethodOf(runtime, row, prop, 0)) {
        Object* lang = nullptr;
        Object* exception = nullptr;
        if (runtime.Invoke(getter, self, nullptr, &lang, &exception) && PlausibleObject(lang)) {
            long long lang_key = 0;
            Object* group = nullptr;
            ReadObject(runtime, lang, "group", group);
            if (auto* field = runtime.FindField(runtime.Functions().il2cpp_object_get_class(lang), "langKey"))
                runtime.Functions().il2cpp_field_get_value(lang, field, &lang_key);
            auto name = LangText(runtime, lang);
            if (!UsableDisplayName(name)) {
                Object* use_group = PlausibleObject(group) ? group : group_object;
                name = LookupLang(runtime, get_lang_value, use_group, lang_key);
            }
            if (UsableDisplayName(name)) return name;
            if (sample.empty())
                sample = std::string(prop) + " langKey=" + std::to_string(lang_key) +
                         " group=" + (PlausibleObject(group) ? ReadBoxedString(runtime, group) : "-");
        } else if (exception != nullptr && sample.empty()) {
            sample = std::string(prop) + " " + ManagedText(runtime, exception);
        }
    }

    if (get_vstring == nullptr || row_offset <= 0) return {};
    int32_t column_name = 1;
    void* value_args[]{&row_offset, &column_name};
    Object* vstring = nullptr;
    Object* exception = nullptr;
    if (!runtime.Invoke(get_vstring, table, value_args, &vstring, &exception) || !PlausibleObject(vstring)) {
        if (sample.empty()) sample = exception != nullptr ? ManagedText(runtime, exception) : "GetVString fail";
        return {};
    }
    int32_t vs_key = 0;
    if (void* raw = runtime.Functions().il2cpp_object_unbox(vstring))
        vs_key = *static_cast<const int32_t*>(raw);
    const auto* get_value = MethodOf(runtime, vstring, "get_value", 0);
    Object* key_text_object = nullptr;
    std::string key_text;
    Object* vs_this = ValueThis(runtime, vstring);
    if (get_value != nullptr && vs_this != nullptr &&
        runtime.Invoke(get_value, vs_this, nullptr, &key_text_object) && PlausibleObject(key_text_object))
        key_text = ReadBoxedString(runtime, key_text_object);
    std::string name;
    if (!key_text.empty()) {
        long long lang_key = std::strtoll(key_text.c_str(), nullptr, 10);
        name = LookupLang(runtime, get_lang_value, group_object, lang_key);
        if (!UsableDisplayName(name) && UsableDisplayName(key_text)) name = key_text;
    }
    if (!UsableDisplayName(name) && sample.empty())
        sample = "vsKey=" + std::to_string(vs_key) + " keyText=[" + key_text + "]";
    return UsableDisplayName(name) ? name : std::string{};
}

bool DumpTable(Context& runtime, const char* table_name, const char* file_name, bool feature, std::string& summary) {

    trial_kibo::FileOutput diag(g_files, std::string(kOutDir) + "\\dump_status.txt", std::ios::app | std::ios::binary);
    auto note = [&](const std::string& text) {
        if (diag) diag << table_name << " " << text << "\n" << std::flush;
    };
    std::string error;
    auto* table = TableInstance(runtime, table_name, error);
    if (table == nullptr) {
        summary = error;
        note(error);
        return false;
    }
    auto* table_class = runtime.Functions().il2cpp_object_get_class(table);
    const auto* get_count = ClosedMethod(runtime, table_class, "get_count", 0);
    int32_t count_value = -1;
    if (get_count != nullptr) InvokeI32(runtime, get_count, table, nullptr, count_value);
    int32_t row_count = -1;
    int32_t key_start = -1;
    int32_t data_start = -1;
    int32_t row_width = -1;
    ReadI32(runtime, table, "m_RowCount", row_count);
    ReadI32(runtime, table, "m_KeyStart", key_start);
    ReadI32(runtime, table, "m_DataStart", data_start);
    ReadI32(runtime, table, "m_DataRowWidth", row_width);
    Object* reader = nullptr;
    ReadObject(runtime, table, "m_DataR", reader);
    bool has_id_list = false;
    if (PlausibleObject(reader)) {
        const auto* get_has = MethodOf(runtime, reader, "get_hasIdList", 0);
        Object* boxed = nullptr;
        if (get_has != nullptr && runtime.Invoke(get_has, reader, nullptr, &boxed) && boxed != nullptr) {
            const auto* flag = static_cast<const uint8_t*>(runtime.Functions().il2cpp_object_unbox(boxed));
            has_id_list = flag != nullptr && *flag != 0;
        }
    }
    note("count=" + std::to_string(count_value) + " rows=" + std::to_string(row_count) +
         " keyStart=" + std::to_string(key_start) + " dataStart=" + std::to_string(data_start) +
         " rowWidth=" + std::to_string(row_width) + " hasIdList=" + std::to_string(has_id_list ? 1 : 0) +
         " reader=" + std::string(PlausibleObject(reader) ? "yes" : "no"));
    std::vector<int32_t> keys;
    if (PlausibleObject(reader) && has_id_list && key_start > 0 && row_count > 0) {
        const auto* set_pos = MethodOf(runtime, reader, "SetCurPos", 1);
        const auto* get_pos = MethodOf(runtime, reader, "GetCurPos", 0);
        const auto* read_int = MethodOf(runtime, reader, "ReadInt", 0);
        int32_t saved = 0;
        if (get_pos != nullptr) InvokeI32(runtime, get_pos, reader, nullptr, saved);
        if (set_pos != nullptr && read_int != nullptr) {
            const int32_t limit = row_count < 20000 ? row_count : 20000;
            for (int32_t index = 0; index < limit; ++index) {
                int32_t position = key_start + index * static_cast<int32_t>(sizeof(int32_t));
                void* seek_args[]{&position};
                Object* exception = nullptr;
                if (!InvokeDone(runtime, set_pos, reader, seek_args, &exception)) break;
                int32_t key = 0;
                if (!InvokeI32(runtime, read_int, reader, nullptr, key)) break;
                keys.push_back(key);
            }
        }
        if (set_pos != nullptr) {
            void* restore_args[]{&saved};
            Object* ignored = nullptr;
            InvokeDone(runtime, set_pos, reader, restore_args, &ignored);
        }
    }
    if (keys.empty()) {
        Object* offsets = nullptr;
        if (ReadObject(runtime, table, "m_DataOffset", offsets) && PlausibleObject(offsets)) {
            int32_t count = 0;
            Object* entries = nullptr;
            if (ReadI32(runtime, offsets, "_count", count) && ReadObject(runtime, offsets, "_entries", entries) &&
                PlausibleObject(entries) && count > 0 && count <= 20000) {
                const auto header = runtime.ArrayElementBase();
                for (int32_t row = 0; row < count && header != 0; ++row) {
                    const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.narrow_size;
                    int32_t hash = 0;
                    int32_t key = 0;
                    if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash == -1 || !ReadI32Raw(entry + g_layout.key, &key)) continue;
                    keys.push_back(key);
                }
            }
        }
    }
    note("keys=" + std::to_string(keys.size()));
    if (keys.empty()) {
        summary = LocalizedStatus("status.no-table-keys", "{0} has no keys, rows={1}", {table_name, std::to_string(row_count)});
        return false;
    }
    const auto* get_data = ClosedMethod(runtime, table_class, "GetData", 1);
    if (get_data == nullptr) {
        summary = std::string(table_name) + Tr("trial.text-070", " has no usable GetData");
        note("getdata=none");
        return false;
    }
    const bool has_rarity = std::string(table_name).find("Dna") != std::string::npos;
    const auto* get_vstring = ClosedMethod(runtime, table_class, "GetVString", 2);
    const auto* get_int = ClosedMethod(runtime, table_class, "GetInt", 2);
    const char* group_name = feature ? "pet_feature" : (has_rarity ? "pet_dna" : "pet");
    auto* lang_class = runtime.FindClassAnyImage("Azur.Gameplay.Core.Table", "TableMgr");
    const auto* get_lang_value = lang_class != nullptr ? runtime.FindMethod(lang_class, "GetLangValue", 2) : nullptr;
    Object* group_object = RemapGroup(runtime, group_name);
    note(std::string("group=") + (PlausibleObject(group_object) ? ReadBoxedString(runtime, group_object) : "-") +
         " langApi=" + (get_lang_value ? "yes" : "no"));
    trial_kibo::FileOutput out(g_files, std::string(kOutDir) + "\\" + file_name, std::ios::trunc | std::ios::binary);
    if (!out) {
        summary = Tr("trial.text-071", "File write failed");
        return false;
    }
    out << "\xEF\xBB\xBF";
    out << "id\tname";
    if (has_rarity) out << "\trarity";
    out << '\n';
    int written = 0;
    int named = 0;
    int mismatched = 0;
    int samples = 0;
    int32_t column_id = 0;
    int32_t column_rarity = 2;
    for (const int32_t key : keys) {
        int32_t query = key;
        void* args[]{&query};
        Object* row = nullptr;
        Object* exception = nullptr;
        if (!runtime.Invoke(get_data, nullptr, args, &row, &exception) || !PlausibleObject(row)) continue;
        int32_t row_offset = 0;
        ReadI32(runtime, row, "rowOffset", row_offset);
        if (row_offset <= 0) continue;
        if (get_int != nullptr) {
            void* id_args[]{&row_offset, &column_id};
            int32_t real_id = 0;
            if (InvokeI32(runtime, get_int, table, id_args, real_id) && real_id != key) ++mismatched;
        }
        std::string sample;
        std::string name = ResolveRowName(runtime, row, table, reader, get_vstring, get_lang_value, group_object,
                                          feature, has_rarity, row_offset, sample);
        if (name.empty() && samples < 3) {
            note("sample id=" + std::to_string(key) + " " + (sample.empty() ? "empty" : sample));
            ++samples;
        }
        out << key << '\t' << name;
        if (has_rarity) {
            int32_t rarity = 0;
            if (get_int != nullptr) {
                void* rarity_args[]{&row_offset, &column_rarity};
                InvokeI32(runtime, get_int, table, rarity_args, rarity);
            }
            out << '\t' << rarity;
        }
        out << '\n';
        ++written;
        if (!name.empty()) ++named;
        if (written >= 20000) break;
    }
    note("written=" + std::to_string(written) + " named=" + std::to_string(named) +
         " idMismatch=" + std::to_string(mismatched));
    summary = LocalizedStatus("status.table-exported", "{0}: {1} rows, {2} named", {file_name, std::to_string(written), std::to_string(named)});
    return written > 0;
}

using ObjectNewFn = Object* (*)(Il2CppClass*);

Object* CallObjectNew(ObjectNewFn function, Il2CppClass* klass) {
    if (function == nullptr || klass == nullptr) return nullptr;
    __try {
        return function(klass);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

Object* NewObject(Context& runtime, Il2CppClass* klass, std::string& error) {
    auto* type = TypeObject(runtime, klass);
    if (klass == nullptr || type == nullptr) {
        error = Tr("trial.text-075", "Type unavailable");
        return nullptr;
    }
    const auto class_name = ClassName(runtime, klass);
    Object* exception = nullptr;
    Object* created = nullptr;
    std::string last_error;

    auto try_note = [&](const std::string& tag, Object* exc) {
        if (!last_error.empty()) last_error += " | ";
        last_error += tag;
        last_error += exc != nullptr ? ManagedText(runtime, exc) : Tr("trial.text-076", "Returned null");
    };

    // 1) ProtoFactory.Get(Type) — correct for ProtoPoolBase when the method is present.
    auto* factory = runtime.FindClassAnyImage("", "ProtoFactory");
    if (factory == nullptr) factory = runtime.FindClassAnyImage("Protocal", "ProtoFactory");
    if (factory == nullptr) factory = runtime.FindClassAnyImage("ProtoBuf", "ProtoFactory");
    const auto* pool_get = factory != nullptr
                               ? runtime.FindMethodBySignature(factory, "Get", {"System.Type"})
                               : nullptr;
    if (pool_get != nullptr) {
        void* pool_args[]{type};
        exception = nullptr;
        created = nullptr;
        if (runtime.Invoke(pool_get, nullptr, pool_args, &created, &exception) && PlausibleObject(created))
            return created;
        try_note("ProtoFactory.Get：", exception);
    }

    // 2) ProtoFactory.Get<T>() via reflection MakeGenericMethod.
    if (factory != nullptr) {
        auto* method_class = runtime.FindClassAnyImage("System.Reflection", "MethodInfo");
        auto* type_class = runtime.FindClassAnyImage("System", "Type");
        const auto* get_method = runtime.FindMethodBySignature(type_class, "GetMethod",
                                                               {"System.String", "System.Type[]"});
        const auto* empty_types = runtime.FindMethod(type_class, "get_EmptyTypes", 0);
        const auto* make_generic =
            method_class != nullptr
                ? runtime.FindMethodBySignature(method_class, "MakeGenericMethod", {"System.Type[]"})
                : nullptr;
        Object* factory_type = TypeObject(runtime, factory);
        Object* empty = nullptr;
        if (empty_types != nullptr) runtime.Invoke(empty_types, nullptr, nullptr, &empty);
        if (get_method != nullptr && make_generic != nullptr && PlausibleObject(factory_type) && PlausibleObject(empty)) {
            Object* name = runtime.Functions().il2cpp_string_new("Get");
            void* get_args[]{name, empty};
            Object* open = nullptr;
            exception = nullptr;
            if (runtime.Invoke(get_method, factory_type, get_args, &open, &exception) && PlausibleObject(open)) {
                auto* array_class = runtime.FindClassAnyImage("System", "Array");
                const auto* create_array =
                    runtime.FindMethodBySignature(array_class, "CreateInstance", {"System.Type", "System.Int32"});
                auto* type_of_type = TypeObject(runtime, type_class);
                int32_t one = 1;
                void* arr_args[]{type_of_type, &one};
                Object* type_array = nullptr;
                if (create_array != nullptr &&
                    runtime.Invoke(create_array, nullptr, arr_args, &type_array) && PlausibleObject(type_array)) {
                    const auto* set_value =
                        runtime.FindMethodBySignature(array_class, "SetValue", {"System.Object", "System.Int32"});
                    int32_t index = 0;
                    void* set_args[]{type, &index};
                    if (set_value != nullptr && InvokeDone(runtime, set_value, type_array, set_args, &exception)) {
                        void* make_args[]{type_array};
                        Object* closed = nullptr;
                        exception = nullptr;
                        if (runtime.Invoke(make_generic, open, make_args, &closed, &exception) && PlausibleObject(closed)) {
                            const auto* invoke = runtime.FindMethodBySignature(
                                method_class, "Invoke", {"System.Object", "System.Object[]"});
                            Object* null_obj = nullptr;
                            Object* null_args = nullptr;
                            void* invoke_args[]{null_obj, null_args};
                            created = nullptr;
                            exception = nullptr;
                            if (invoke != nullptr &&
                                runtime.Invoke(invoke, closed, invoke_args, &created, &exception) &&
                                PlausibleObject(created))
                                return created;
                            try_note("ProtoFactory.Get<T>：", exception);
                        } else {
                            try_note("MakeGenericMethod：", exception);
                        }
                    }
                }
            } else {
                try_note("Type.GetMethod(Get)：", exception);
            }
        }
    }

    // 3) Uninitialized object + .ctor — initializes readonly geneInfos lists.
    auto* formatter = runtime.FindClassAnyImage("System.Runtime.Serialization", "FormatterServices");
    const auto* uninit = formatter != nullptr
                             ? runtime.FindMethodBySignature(formatter, "GetUninitializedObject", {"System.Type"})
                             : nullptr;
    if (uninit != nullptr) {
        void* uninit_args[]{type};
        exception = nullptr;
        created = nullptr;
        if (runtime.Invoke(uninit, nullptr, uninit_args, &created, &exception) && PlausibleObject(created)) {
            const auto* ctor = runtime.FindMethod(klass, ".ctor", 0);
            if (ctor != nullptr) {
                Object* ctor_exc = nullptr;
                if (InvokeDone(runtime, ctor, created, nullptr, &ctor_exc)) return created;
                try_note("ctor：", ctor_exc);
            } else {
                return created;
            }
        } else {
            try_note("GetUninitializedObject：", exception);
        }
    }

    // 4) Activator.CreateInstance(Type, nonPublic) then the plain overload.
    auto* activator = runtime.FindClassAnyImage("System", "Activator");
    const auto* create_nonpublic = activator != nullptr
                                       ? runtime.FindMethodBySignature(activator, "CreateInstance",
                                                                       {"System.Type", "System.Boolean"})
                                       : nullptr;
    if (create_nonpublic != nullptr) {
        bool non_public = true;
        void* args[]{type, &non_public};
        exception = nullptr;
        created = nullptr;
        if (runtime.Invoke(create_nonpublic, nullptr, args, &created, &exception) && PlausibleObject(created))
            return created;
        try_note("Activator(nonPublic)：", exception);
    }
    const auto* create = activator != nullptr
                             ? runtime.FindMethodBySignature(activator, "CreateInstance", {"System.Type"})
                             : nullptr;
    if (create != nullptr) {
        void* args[]{type};
        exception = nullptr;
        created = nullptr;
        if (runtime.Invoke(create, nullptr, args, &created, &exception) && PlausibleObject(created)) return created;
        try_note("Activator：", exception);
    }

    // 5) il2cpp_object_new is not on the Cabbird API. Resolve it from the loaded
    // GameAssembly export table and run the instance constructor afterwards.
    static ObjectNewFn object_new = nullptr;
    static bool object_new_tried = false;
    if (!object_new_tried) {
        object_new_tried = true;
        if (const auto module = GetModuleHandleA("GameAssembly.dll"))
            object_new = reinterpret_cast<ObjectNewFn>(GetProcAddress(module, "il2cpp_object_new"));
    }
    if (object_new != nullptr) {
        Object* allocated = CallObjectNew(object_new, klass);
        if (PlausibleObject(allocated)) {
            const auto* ctor = runtime.FindMethod(klass, ".ctor", 0);
            if (ctor == nullptr) return allocated;
            Object* ctor_exc = nullptr;
            if (InvokeDone(runtime, ctor, allocated, nullptr, &ctor_exc)) return allocated;
            try_note("object_new ctor：", ctor_exc);
        } else {
            try_note("il2cpp_object_new：", nullptr);
        }
    } else {
        try_note(Tr("trial.text-077", "il2cpp_object_new is not exported: "), nullptr);
    }

    error = class_name + Tr("trial.text-078", " could not be created") + (last_error.empty() ? "" : " " + last_error);
    return nullptr;
}

Object* CloneObject(Context& runtime, Object* source) {
    if (!PlausibleObject(source)) return nullptr;
    const auto* clone = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(source), "MemberwiseClone", 0);
    if (clone == nullptr) return nullptr;
    Object* copied = nullptr;
    Object* exception = nullptr;
    if (!runtime.Invoke(clone, source, nullptr, &copied, &exception) || !PlausibleObject(copied)) return nullptr;
    return copied;
}

void SpawnNote(const std::string& text);

using FieldSetFn = void (*)(Object*, void*, void*);

FieldSetFn FieldSet() {
    static FieldSetFn function = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (const auto module = GetModuleHandleA("GameAssembly.dll"))
            function = reinterpret_cast<FieldSetFn>(GetProcAddress(module, "il2cpp_field_set_value"));
    }
    return function;
}

bool CallFieldSet(FieldSetFn function, Object* object, void* field, void* value) {
    if (function == nullptr || object == nullptr || field == nullptr || value == nullptr) return false;
    __try {
        function(object, field, value);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteFieldRaw(Context& runtime, Object* object, const char* name, void* value) {
    if (!PlausibleObject(object) || name == nullptr) return false;
    auto* field = runtime.FindField(runtime.Functions().il2cpp_object_get_class(object), name);
    return CallFieldSet(FieldSet(), object, field, value);
}

// For reference-type fields, il2cpp_field_set_value stores `value` directly as the managed pointer (NOT &value).
bool WriteObjectField(Context& runtime, Object* object, const char* name, Object* ref_value) {
    return WriteFieldRaw(runtime, object, name, ref_value);
}

const MethodInfo* FindMethodParam(Context& runtime, Il2CppClass* klass, const char* name, const char* param_needle) {
    if (klass == nullptr || name == nullptr || runtime.Functions().il2cpp_class_get_methods == nullptr) return nullptr;
    void* iter = nullptr;
    while (const auto* method = runtime.Functions().il2cpp_class_get_methods(klass, &iter)) {
        const char* method_name = runtime.Functions().il2cpp_method_get_name(method);
        if (method_name == nullptr || std::strcmp(method_name, name) != 0) continue;
        if (runtime.Functions().il2cpp_method_get_param_count(method) != 1) continue;
        const auto* param = runtime.Functions().il2cpp_method_get_param(method, 0);
        if (param == nullptr) continue;
        if (runtime.TypeName(param).find(param_needle) != std::string::npos) return method;
    }
    return nullptr;
}

void DetachListField(Context& runtime, Object* clone, const char* name) {
    Object* list = nullptr;
    if (!ReadObject(runtime, clone, name, list) || !PlausibleObject(list)) return;
    Object* copy = CloneObject(runtime, list);
    if (!PlausibleObject(copy)) return;
    Object* items = nullptr;
    if (ReadObject(runtime, copy, "_items", items) && PlausibleObject(items)) {
        Object* items_copy = CloneObject(runtime, items);
        if (PlausibleObject(items_copy)) WriteObjectField(runtime, copy, "_items", items_copy);
    }
    int32_t zero = 0;
    WriteFieldRaw(runtime, copy, "_size", &zero);
    WriteObjectField(runtime, clone, name, copy);
}

bool ListAppend(Context& runtime, Object* list, Object* item) {
    if (!PlausibleObject(list) || !PlausibleObject(item)) return false;
    auto* list_class = runtime.Functions().il2cpp_object_get_class(list);
    const auto* add = runtime.FindMethod(list_class, "Add", 1);
    Object* exception = nullptr;
    void* add_args[]{item};
    if (add != nullptr && InvokeDone(runtime, add, list, add_args, &exception)) return true;
    int32_t size = 0;
    Object* items = nullptr;
    if (!ReadI32(runtime, list, "_size", size) || size < 0 || !ReadObject(runtime, list, "_items", items) ||
        !PlausibleObject(items))
        return false;
    if (static_cast<uint32_t>(size) >= runtime.Functions().il2cpp_array_length(items)) return false;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return false;
    const auto slot = reinterpret_cast<std::uintptr_t>(items) + header + static_cast<std::size_t>(size) * sizeof(void*);
    if (!WritePointerRaw(slot, item)) return false;
    int32_t next = size + 1;
    return WriteFieldRaw(runtime, list, "_size", &next);
}

bool DictionaryContains(Context& runtime, Object* dictionary, uint64_t key) {
    int32_t count = 0;
    Object* entries = nullptr;
    if (!ReadI32(runtime, dictionary, "_count", count) || !ReadObject(runtime, dictionary, "_entries", entries) ||
        !PlausibleObject(entries) || count <= 0)
        return false;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return false;
    const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
    for (int32_t row = 0; row < limit; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
        int32_t hash = 0;
        uint64_t existing = 0;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0 || !ReadU64Raw(entry + g_layout.key, &existing)) continue;
        if (existing == key) return true;
    }
    return false;
}

int DictionaryBucketBase(Context& runtime, Object* entries, Object* buckets, std::size_t header, int32_t count) {
    const auto entry_limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
    const auto bucket_length = static_cast<int32_t>(runtime.Functions().il2cpp_array_length(buckets));
    if (entry_limit <= 0 || bucket_length <= 0) return -1;
    for (int32_t row = 0; row < entry_limit && row < 32; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
        int32_t hash = 0;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0) continue;
        const auto bucket = reinterpret_cast<std::uintptr_t>(buckets) + header +
                            static_cast<std::size_t>(hash % bucket_length) * sizeof(int32_t);
        int32_t stored = 0;
        if (!ReadI32Raw(bucket, &stored)) continue;
        if (stored == row + 1) return 1;
        if (stored == row) return 0;
    }
    return -1;
}

bool DictionaryAppend(Context& runtime, Object* dictionary, uint64_t key, Object* value) {
    int32_t count = 0;
    int32_t free_count = 0;
    int32_t free_list = -1;
    Object* entries = nullptr;
    Object* buckets = nullptr;
    if (!ReadI32(runtime, dictionary, "_count", count) || count < 0 ||
        !ReadObject(runtime, dictionary, "_entries", entries) || !PlausibleObject(entries))
        return false;
    ReadI32(runtime, dictionary, "_freeCount", free_count);
    ReadI32(runtime, dictionary, "_freeList", free_list);
    ReadObject(runtime, dictionary, "_buckets", buckets);
    const auto header = runtime.ArrayElementBase();
    const auto entry_length = static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries));
    if (header == 0 || entry_length <= 0) return false;

    int32_t index = count;
    int32_t chained_next = -1;
    if (free_count > 0 && free_list >= 0 && free_list < entry_length) {
        index = free_list;
        const auto free_entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(index) * g_layout.wide_size;
        if (!ReadI32Raw(free_entry + g_layout.next, &chained_next)) return false;
    } else if (count >= entry_length) {
        return false;
    }

    int32_t hash = static_cast<int32_t>((key ^ (key >> 32)) & 0x7FFFFFFF);
    if (hash == 0) hash = 1;
    const auto slot = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(index) * g_layout.wide_size;
    int32_t next = -1;
    if (PlausibleObject(buckets)) {
        const int base = DictionaryBucketBase(runtime, entries, buckets, header, count);
        const auto bucket_length = static_cast<int32_t>(runtime.Functions().il2cpp_array_length(buckets));
        if (base >= 0 && bucket_length > 0) {
            const auto bucket = reinterpret_cast<std::uintptr_t>(buckets) + header +
                                static_cast<std::size_t>(hash % bucket_length) * sizeof(int32_t);
            int32_t stored = 0;
            if (!ReadI32Raw(bucket, &stored)) return false;
            next = base == 1 ? stored - 1 : stored;
            const int32_t replacement = base == 1 ? index + 1 : index;
            if (!WriteI32Raw(bucket, replacement)) return false;
            SpawnNote("dict-bucket-base=" + std::to_string(base));
        } else {
            SpawnNote("dict-bucket-base=unknown");
        }
    }
    if (!WriteI32Raw(slot + g_layout.hash, hash) || !WriteI32Raw(slot + g_layout.next, next) || !WriteU64Raw(slot + g_layout.key, key) ||
        !WritePointerRaw(slot + g_layout.wide_value, value))
        return false;
    if (free_count > 0 && index == free_list) {
        int32_t left = free_count - 1;
        if (!WriteFieldRaw(runtime, dictionary, "_freeList", &chained_next) ||
            !WriteFieldRaw(runtime, dictionary, "_freeCount", &left))
            return false;
    } else {
        int32_t next_count = count + 1;
        if (!WriteFieldRaw(runtime, dictionary, "_count", &next_count)) return false;
    }
    int32_t version = 0;
    if (ReadI32(runtime, dictionary, "_version", version)) {
        int32_t next_version = version + 1;
        WriteFieldRaw(runtime, dictionary, "_version", &next_version);
    }
    return true;
}

ObjectNewFn ObjectAllocator() {
    static ObjectNewFn function = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (const auto module = GetModuleHandleA("GameAssembly.dll"))
            function = reinterpret_cast<ObjectNewFn>(GetProcAddress(module, "il2cpp_object_new"));
    }
    return function;
}

Object* NewPetData(Context& runtime, uint64_t guid, std::string& error) {
    auto* klass = runtime.FindClassAnyImage("Lens.Gameplay.UI", "PetData");
    if (klass == nullptr) {
        error = Tr("trial.text-079", "PetData not found");
        return nullptr;
    }
    Object* pet = CallObjectNew(ObjectAllocator(), klass);
    if (!PlausibleObject(pet)) {
        error = Tr("trial.text-080", "PetData allocation failed");
        return nullptr;
    }
    const auto* ctor = runtime.FindMethodBySignature(klass, ".ctor", {"System.UInt64"});
    SpawnNote(std::string("pet-ctor=") + (ctor != nullptr ? "y" : "n"));
    if (ctor == nullptr) {
        error = Tr("trial.text-081", "PetData.ctor(ulong) not found");
        return nullptr;
    }
    Object* exception = nullptr;
    void* args[]{&guid};
    if (!InvokeDone(runtime, ctor, pet, args, &exception)) {
        error = exception != nullptr ? ManagedText(runtime, exception) : Tr("trial.text-082", "PetData construction failed");
        SpawnNote("FAIL pet-ctor: " + error);
        return nullptr;
    }
    SpawnNote("pet-ctor=ok");
    return pet;
}

bool AddOwnedGene(Context& runtime, Object* list, const Gene& gene) {
    if (!PlausibleObject(list)) return false;
    auto* gene_class = runtime.FindClassAnyImage("Lens.Gameplay.UI", "CNewGeneInfo");
    std::string gene_error;
    Object* item = gene_class != nullptr ? NewObject(runtime, gene_class, gene_error) : nullptr;
    if (!PlausibleObject(item)) {
        SpawnNote("gene-new-fail " + gene_error);
        return false;
    }
    uint32_t id = gene.id;
    uint32_t gene_level = gene.level;
    uint32_t pos = gene.pos;
    if (!WriteFieldRaw(runtime, item, "geneId", &id) || !WriteFieldRaw(runtime, item, "geneLv", &gene_level) ||
        !WriteFieldRaw(runtime, item, "pos", &pos)) {
        SpawnNote("gene-field-fail " + std::to_string(id));
        return false;
    }
    const auto* add = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(list), "Add", 1);
    Object* exception = nullptr;
    void* add_args[]{item};
    if (add == nullptr || !InvokeDone(runtime, add, list, add_args, &exception)) {
        SpawnNote("gene-add-fail " + std::to_string(id));
        return false;
    }
    return true;
}

bool DictionaryHasU32(Context& runtime, Object* dictionary, uint32_t key) {
    int32_t count = 0;
    Object* entries = nullptr;
    if (!ReadI32(runtime, dictionary, "_count", count) || !ReadObject(runtime, dictionary, "_entries", entries) ||
        !PlausibleObject(entries) || count <= 0)
        return false;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return false;
    const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
    for (int32_t row = 0; row < limit; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
        int32_t hash = 0;
        int32_t existing = 0;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0 || !ReadI32Raw(entry + g_layout.key, &existing)) continue;
        if (static_cast<uint32_t>(existing) == key) return true;
    }
    return false;
}

bool DictionaryFirstObject(Context& runtime, Object* dictionary, uint32_t& key, Object*& value) {
    int32_t count = 0;
    Object* entries = nullptr;
    if (!ReadI32(runtime, dictionary, "_count", count) || !ReadObject(runtime, dictionary, "_entries", entries) ||
        !PlausibleObject(entries) || count <= 0)
        return false;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return false;
    const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
    for (int32_t row = 0; row < limit; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
        int32_t hash = 0;
        int32_t existing = 0;
        Object* found = nullptr;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0 || !ReadI32Raw(entry + g_layout.key, &existing) ||
            !ReadPointer(entry + g_layout.wide_value, &found) || !PlausibleObject(found))
            continue;
        key = static_cast<uint32_t>(existing);
        value = found;
        return true;
    }
    return false;
}

bool DictionaryFindObject(Context& runtime, Object* dictionary, uint32_t key, Object*& value) {
    int32_t count = 0;
    Object* entries = nullptr;
    if (!ReadI32(runtime, dictionary, "_count", count) || !ReadObject(runtime, dictionary, "_entries", entries) ||
        !PlausibleObject(entries) || count <= 0)
        return false;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return false;
    const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
    for (int32_t row = 0; row < limit; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
        int32_t hash = 0;
        int32_t existing = 0;
        Object* found = nullptr;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0 || !ReadI32Raw(entry + g_layout.key, &existing) ||
            static_cast<uint32_t>(existing) != key ||
            !ReadPointer(entry + g_layout.wide_value, &found) || !PlausibleObject(found))
            continue;
        value = found;
        return true;
    }
    return false;
}

Object* DictionaryValue(Context& runtime, Object* container) {
    if (!PlausibleObject(container)) return nullptr;
    const auto name = ClassName(runtime, runtime.Functions().il2cpp_object_get_class(container));
    if (name.find("Dictionary") != std::string::npos && name.find("Observable") == std::string::npos) return container;
    Object* value = nullptr;
    if (ReadObject(runtime, container, "_value", value) && PlausibleObject(value)) return value;
    return nullptr;
}

uint64_t AllocateFreeGuid(Context& runtime, Object* owned, Object* all, uint64_t seed_guid, uint32_t config_id) {
    const uint64_t base = TrialGuid(seed_guid, config_id);
    for (uint32_t salt = 0; salt < 128; ++salt) {
        const uint64_t guid = base ^ static_cast<uint64_t>(salt);
        const bool in_owned = PlausibleObject(owned) && DictionaryContains(runtime, owned, guid);
        const bool in_all = PlausibleObject(all) && all != owned && DictionaryContains(runtime, all, guid);
        if (!in_owned && !in_all) return guid;
    }
    return 0;
}

bool DictionarySetU32U64(Context& runtime, Object* dictionary, uint32_t key, uint64_t value, std::string& error) {
    auto* dict_class = runtime.Functions().il2cpp_object_get_class(dictionary);
    const auto* set_item = runtime.FindMethod(dict_class, "set_Item", 2);
    Object* exception = nullptr;
    void* args[]{&key, &value};
    if (set_item == nullptr || !InvokeDone(runtime, set_item, dictionary, args, &exception)) {
        error = exception != nullptr ? ManagedText(runtime, exception) : Tr("trial.text-083", "Box slot replacement failed");
        return false;
    }
    return true;
}

bool SlotGuid(Context& runtime, Object* slots, uint32_t key, uint64_t& guid) {
    int32_t count = 0;
    Object* entries = nullptr;
    if (!ReadI32(runtime, slots, "_count", count) || !ReadObject(runtime, slots, "_entries", entries) ||
        !PlausibleObject(entries) || count <= 0)
        return false;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return false;
    const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
    for (int32_t row = 0; row < limit; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
        int32_t hash = 0;
        int32_t existing = 0;
        uint64_t value = 0;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0 || !ReadI32Raw(entry + g_layout.key, &existing) ||
            static_cast<uint32_t>(existing) != key || !ReadU64Raw(entry + g_layout.wide_value, &value))
            continue;
        guid = value;
        return true;
    }
    return false;
}

bool DictionaryAddU32U64(Context& runtime, Object* dictionary, uint32_t key, uint64_t value, std::string& error) {
    auto* dict_class = runtime.Functions().il2cpp_object_get_class(dictionary);
    const auto* add = runtime.FindMethod(dict_class, "Add", 2);
    Object* exception = nullptr;
    void* args[]{&key, &value};
    if (add == nullptr || !InvokeDone(runtime, add, dictionary, args, &exception)) {
        error = exception != nullptr ? ManagedText(runtime, exception) : Tr("trial.text-084", "Box slot write failed");
        return false;
    }
    return true;
}

bool DictionaryAddU64U32(Context& runtime, Object* dictionary, uint64_t key, uint32_t value, std::string& error) {
    auto* dict_class = runtime.Functions().il2cpp_object_get_class(dictionary);
    const auto* add = runtime.FindMethod(dict_class, "Add", 2);
    Object* exception = nullptr;
    void* args[]{&key, &value};
    if (add == nullptr || !InvokeDone(runtime, add, dictionary, args, &exception)) {
        error = exception != nullptr ? ManagedText(runtime, exception) : Tr("trial.text-085", "Box index write failed");
        return false;
    }
    return true;
}

bool DictionaryRemoveU32(Context& runtime, Object* dictionary, uint32_t key) {
    if (!PlausibleObject(dictionary)) return false;
    auto* dict_class = runtime.Functions().il2cpp_object_get_class(dictionary);
    const auto* remove = runtime.FindMethod(dict_class, "Remove", 1);
    Object* exception = nullptr;
    void* args[]{&key};
    return remove != nullptr && InvokeDone(runtime, remove, dictionary, args, &exception);
}

void RemoveGuidFromSlots(Context& runtime, Object* slots, uint64_t guid) {
    int32_t count = 0;
    Object* entries = nullptr;
    if (!ReadI32(runtime, slots, "_count", count) || !ReadObject(runtime, slots, "_entries", entries) ||
        !PlausibleObject(entries) || count <= 0)
        return;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return;
    const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
    std::vector<uint32_t> keys;
    for (int32_t row = 0; row < limit; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
        int32_t hash = 0;
        int32_t key = 0;
        uint64_t value = 0;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0 || !ReadI32Raw(entry + g_layout.key, &key) || !ReadU64Raw(entry + g_layout.wide_value, &value))
            continue;
        if (value == guid) keys.push_back(static_cast<uint32_t>(key));
    }
    for (const uint32_t key : keys) DictionaryRemoveU32(runtime, slots, key);
}

uint64_t ReadLoggedGuid() {
    trial_kibo::FileInput in(g_files, std::string(kOutDir) + "\\spawn_status.txt");
    if (!in) return 0;
    uint64_t guid = 0;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("guid=", 0) == 0) guid = std::strtoull(line.c_str() + 5, nullptr, 10);
    }
    return guid;
}

void RefreshCottage(Context& runtime, uint64_t guid, uint32_t box_id);

bool PlaceInBox(Context& runtime, Object* store, Object* seed_pet, Object* pet, uint64_t guid,
                uint32_t& out_box_zero, uint32_t& out_slot_zero) {
    (void)seed_pet;
    out_box_zero = 0;
    out_slot_zero = 0;
    Object* boxes = nullptr;
    ReadObject(runtime, store, "petBoxDict", boxes);
    Object* box_map = DictionaryValue(runtime, boxes);
    if (!PlausibleObject(box_map)) {
        SpawnNote("box-map-missing");
        return false;
    }
    int32_t count = 0;
    Object* entries = nullptr;
    if (!ReadI32(runtime, box_map, "_count", count) || !ReadObject(runtime, box_map, "_entries", entries) ||
        !PlausibleObject(entries) || count <= 0) {
        SpawnNote("box-empty");
        return false;
    }
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return false;
    const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
    std::vector<std::pair<uint32_t, Object*>> boxes_found;
    for (int32_t row = 0; row < limit; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
        int32_t hash = 0;
        int32_t key = 0;
        Object* inner = nullptr;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0 || !ReadI32Raw(entry + g_layout.key, &key) ||
            !ReadPointer(entry + g_layout.wide_value, &inner) || !PlausibleObject(inner))
            continue;
        boxes_found.push_back({static_cast<uint32_t>(key), inner});
    }
    for (const auto& found : boxes_found) {
        Object* slots = DictionaryValue(runtime, found.second);
        if (PlausibleObject(slots)) RemoveGuidFromSlots(runtime, slots, guid);
    }
    if (boxes_found.empty()) {
        SpawnNote("box-empty");
        return false;
    }
    Object* owned = nullptr;
    ReadObject(runtime, store, "ownPetDic", owned);
    uint32_t chosen_box = 0;
    uint32_t chosen_slot = 0;
    Object* chosen_inner = nullptr;
    Object* chosen_slots = nullptr;
    bool have_slot = false;
    for (const auto& found : boxes_found) {
        Object* slots = DictionaryValue(runtime, found.second);
        if (!PlausibleObject(slots)) continue;
        for (uint32_t slot = 0; slot < 30; ++slot) {
            uint64_t existing = 0;
            const bool occupied = SlotGuid(runtime, slots, slot, existing) && existing != 0 && existing != guid &&
                                  PlausibleObject(owned) && DictionaryContains(runtime, owned, existing);
            if (occupied) continue;
            if (!have_slot || found.first < chosen_box) {
                chosen_box = found.first;
                chosen_slot = slot;
                chosen_inner = found.second;
                chosen_slots = slots;
                have_slot = true;
            }
            break;
        }
    }
    if (!have_slot) {
        SpawnNote("bag-full");
        return false;
    }
    std::string box_error;
    if (!DictionarySetU32U64(runtime, chosen_slots, chosen_slot, guid, box_error)) {
        SpawnNote("FAIL box-slot: " + box_error);
        return false;
    }
    Object* names = nullptr;
    ReadObject(runtime, store, "petBoxNameDict", names);
    Object* named = nullptr;
    if (DictionaryFindObject(runtime, names, chosen_box, named)) {
        if (const auto text = runtime.ReadString(named)) SpawnNote("box-name=" + *text);
    }
    const uint32_t encoded_box_id = (chosen_box + 1U) * 100U + (chosen_slot + 1U);
    uint32_t index_value = chosen_box;
    Object* index = nullptr;
    ReadObject(runtime, store, "m_petGuid2BoxId", index);
    Object* index_map = DictionaryValue(runtime, index);
    if (PlausibleObject(index_map)) {
        // Auto-detect whether m_petGuid2BoxId stores 0-based box index (e.g. 15) or encoded boxId (e.g. 1621).
        int32_t icount = 0;
        Object* ientries = nullptr;
        const auto iheader = runtime.ArrayElementBase();
        if (iheader != 0 && ReadI32(runtime, index_map, "_count", icount) && icount > 0 &&
            ReadObject(runtime, index_map, "_entries", ientries) && PlausibleObject(ientries)) {
            const auto ilimit = std::min(icount, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(ientries)));
            for (int32_t row = 0; row < ilimit; ++row) {
                const auto entry = reinterpret_cast<std::uintptr_t>(ientries) + iheader + static_cast<std::size_t>(row) * g_layout.wide_size;
                int32_t hash = 0;
                int32_t val = 0;
                if (ReadI32Raw(entry + g_layout.hash, &hash) && hash >= 0 && ReadI32Raw(entry + g_layout.wide_value, &val) && val > 0) {
                    if (val >= 100) index_value = encoded_box_id;
                    SpawnNote("guid2box-sample=" + std::to_string(val) + " write=" + std::to_string(index_value));
                    break;
                }
            }
        }
        if (DictionaryContains(runtime, index_map, guid)) {
            auto* dict_class = runtime.Functions().il2cpp_object_get_class(index_map);
            const auto* set_item = runtime.FindMethod(dict_class, "set_Item", 2);
            Object* exception = nullptr;
            uint64_t key = guid;
            uint32_t value = index_value;
            void* args[]{&key, &value};
            if (set_item == nullptr || !InvokeDone(runtime, set_item, index_map, args, &exception))
                SpawnNote("box-index-fail");
        } else {
            std::string index_error;
            if (!DictionaryAddU64U32(runtime, index_map, guid, index_value, index_error))
                SpawnNote("box-index-fail " + index_error);
        }
    }
    uint32_t box_id_field = encoded_box_id;
    WriteFieldRaw(runtime, pet, "boxId", &box_id_field);
    SpawnNote("bag box=" + std::to_string(chosen_box) + " slot=" + std::to_string(chosen_slot) +
              " boxId=" + std::to_string(encoded_box_id));
    if (!DictionarySetU32U64(runtime, chosen_inner, chosen_slot, guid, box_error))
        SpawnNote("observable-set " + box_error);
    else
        SpawnNote("observable-set=ok");
    out_box_zero = chosen_box;
    out_slot_zero = chosen_slot;
    return true;
}

std::string PageLabel(Context& runtime, Object* page) {
    const auto cls = ClassName(runtime, runtime.Functions().il2cpp_object_get_class(page));
    const auto* get_name = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(page), "get_name", 0);
    Object* text = nullptr;
    if (get_name != nullptr) runtime.Invoke(get_name, page, nullptr, &text);
    const auto name = PlausibleObject(text) ? runtime.ReadString(text).value_or("") : std::string{};
    return name.empty() ? cls : cls + "/" + name;
}

// Page and CellPetBox are not UnityEngine.Object, so FindObjectsOfTypeAll cannot see them.
// Open pages live in UIManager.m_groupMode -> UIGroupBase.dataList -> ScriptablePageMode.page.
Object* FindCottagePage(Context& runtime) {
    auto* manager = runtime.FindClassAnyImage("Azur.Gameplay.UI", "UIManager");
    if (manager == nullptr) {
        SpawnNote("ui-manager=missing");
        return nullptr;
    }
    Object* map = DictionaryValue(runtime, StaticObject(runtime, manager, "m_groupMode"));
    int32_t count = 0;
    Object* entries = nullptr;
    if (!PlausibleObject(map) || !ReadI32(runtime, map, "_count", count) || count <= 0 || count > 16 ||
        !ReadObject(runtime, map, "_entries", entries) || !PlausibleObject(entries)) {
        SpawnNote("ui-groups=missing");
        return nullptr;
    }
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return nullptr;
    const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
    SpawnNote("ui-groups=" + std::to_string(limit));
    Object* found = nullptr;
    int pages = 0;
    std::string seen;
    for (int32_t row = 0; row < limit; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
        int32_t hash = 0;
        Object* group = nullptr;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0 || !ReadPointer(entry + g_layout.wide_value, &group) || !PlausibleObject(group))
            continue;
        Object* data = nullptr;
        int32_t size = 0;
        Object* items = nullptr;
        if (!ReadObject(runtime, group, "dataList", data) || !PlausibleObject(data) ||
            !ReadI32(runtime, data, "_size", size) || size <= 0 || size > 32 ||
            !ReadObject(runtime, data, "_items", items) || !PlausibleObject(items)) {
            SpawnNote("group=" + ClassName(runtime, runtime.Functions().il2cpp_object_get_class(group)) + " list=0");
            continue;
        }
        SpawnNote("group=" + ClassName(runtime, runtime.Functions().il2cpp_object_get_class(group)) +
                  " list=" + std::to_string(size));
        const auto item_header = runtime.ArrayElementBase();
        if (item_header == 0) continue;
        const auto item_limit = std::min(size, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(items)));
        for (int32_t index = 0; index < item_limit; ++index) {
            Object* mode = nullptr;
            if (!ReadPointer(reinterpret_cast<std::uintptr_t>(items) + item_header +
                                 static_cast<std::size_t>(index) * sizeof(void*),
                             &mode) ||
                !PlausibleObject(mode))
                continue;
            const auto* get_page = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(mode), "get_page", 0);
            Object* page = nullptr;
            Object* exception = nullptr;
            if (get_page == nullptr || !runtime.Invoke(get_page, mode, nullptr, &page, &exception) ||
                !PlausibleObject(page))
                continue;
            ++pages;
            const auto label = PageLabel(runtime, page);
            if (seen.size() < 220) {
                if (!seen.empty()) seen += ',';
                seen += label;
            }
            const auto cls = ClassName(runtime, runtime.Functions().il2cpp_object_get_class(page));
            if (label.find("pagePetBox") != std::string::npos) {
                found = page;
            } else if (found == nullptr && cls.find("PageShowPetManage") != std::string::npos) {
                found = page;
            }
        }
    }
    if (!seen.empty()) SpawnNote("open-pages=" + seen);
    SpawnNote("open-count=" + std::to_string(pages));
    return found;
}

void RefreshCottage(Context& runtime, uint64_t guid, uint32_t box_id) {
    (void)guid;
    (void)box_id;
    Object* page = FindCottagePage(runtime);
    if (!PlausibleObject(page)) {
        SpawnNote("cottage-page=missing");
        return;
    }
    const auto label = PageLabel(runtime, page);
    SpawnNote("cottage-page=ok " + label);
    auto* page_class = runtime.Functions().il2cpp_object_get_class(page);
    const auto cls = ClassName(runtime, page_class);
    if (cls.find("LuaPage") != std::string::npos) {
        Object* fn_view = nullptr;
        Object* fn_panel = nullptr;
        Object* fn_show = nullptr;
        ReadObject(runtime, page, "luaRefreshPageView", fn_view);
        ReadObject(runtime, page, "luaRefreshPagePanel", fn_panel);
        ReadObject(runtime, page, "luaShow", fn_show);
        SpawnNote(std::string("lua-funcs view=") + (PlausibleObject(fn_view) ? "y" : "n") +
                  " panel=" + (PlausibleObject(fn_panel) ? "y" : "n") +
                  " show=" + (PlausibleObject(fn_show) ? "y" : "n"));
        // LuaPage.RefreshPagePanel has unique RVA 0x48A9390 (calls luaRefreshPageView / luaRefreshPagePanel).
        const auto* refresh_panel = runtime.FindMethod(page_class, "RefreshPagePanel", 0);
        if (refresh_panel == nullptr) {
            SpawnNote("page-RefreshPagePanel=none");
        } else {
            Object* exc = nullptr;
            const bool ok = InvokeDone(runtime, refresh_panel, page, nullptr, &exc);
            SpawnNote(std::string("page-RefreshPagePanel=") + (ok ? "y" : "n") +
                      (exc != nullptr ? " " + ManagedText(runtime, exc) : ""));
        }
        return;
    }
    // PageShowPetManage fallback: RefreshData is shared stub 0x112EC30, skip it.
    for (const char* name : {"RefreshBox", "RefreshPetBox", "RefreshPetBoxPart", "RefreshUI"}) {
        const auto* method = runtime.FindMethod(page_class, name, 0);
        if (method == nullptr) {
            SpawnNote(std::string("page-") + name + "=none");
            continue;
        }
        Object* exc = nullptr;
        const bool ok = InvokeDone(runtime, method, page, nullptr, &exc);
        SpawnNote(std::string("page-") + name + "=" + (ok ? "y" : "n"));
    }
}

bool PublishPet(Context& runtime, Object* dictionary, uint64_t guid, Object* pet, std::string& error) {
    if (!PlausibleObject(dictionary)) return false;
    if (DictionaryContains(runtime, dictionary, guid)) {
        error = Tr("trial.text-086", "GUID already exists; original kibo retained");
        SpawnNote("FAIL dict-exists");
        return false;
    }
    auto* dict_class = runtime.Functions().il2cpp_object_get_class(dictionary);
    const auto* put = runtime.FindMethod(dict_class, "Add", 2);
    if (put == nullptr) put = runtime.FindMethod(dict_class, "set_Item", 2);
    Object* exception = nullptr;
    // Reference type parameter in il2cpp_runtime_invoke must pass Object* directly, NOT &pet (stack address!).
    void* put_args[]{&guid, pet};
    if (put == nullptr || !InvokeDone(runtime, put, dictionary, put_args, &exception)) {
        error = exception != nullptr ? ManagedText(runtime, exception) : Tr("trial.text-087", "Inventory dictionary write failed");
        SpawnNote("FAIL dict: " + error);
        return false;
    }
    return true;
}

Object* FindOwnedPetObject(Context& runtime, uint64_t guid);

Object* NewLike(Context& runtime, Object* sample) {
    if (!PlausibleObject(sample)) return nullptr;
    auto* klass = runtime.Functions().il2cpp_object_get_class(sample);
    Object* created = CallObjectNew(ObjectAllocator(), klass);
    if (!PlausibleObject(created)) return nullptr;
    if (const auto* ctor = runtime.FindMethod(klass, ".ctor", 0)) {
        Object* exception = nullptr;
        if (!InvokeDone(runtime, ctor, created, nullptr, &exception)) return nullptr;
    }
    return created;
}

Object* PetRow(Context& runtime, int32_t config_id) {
    std::string error;
    auto* table = TableInstance(runtime, "TDPetTable", error);
    if (table == nullptr) {
        SpawnNote("pet-row " + error);
        return nullptr;
    }
    const auto* get_data = MethodOf(runtime, table, "GetData", 1);
    if (get_data == nullptr) get_data = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(table), "GetData", 1);
    if (get_data == nullptr) {
        SpawnNote("pet-row no GetData");
        return nullptr;
    }
    void* args[]{&config_id};
    Object* row = nullptr;
    Object* exception = nullptr;
    if (!runtime.Invoke(get_data, nullptr, args, &row, &exception) || !PlausibleObject(row)) {
        SpawnNote("pet-row miss " + std::to_string(config_id));
        return nullptr;
    }
    return row;
}

int CopyIntFloatAttrs(Context& runtime, Object* source, Object* target) {
    int32_t count = 0;
    Object* entries = nullptr;
    if (!ReadI32(runtime, source, "_count", count) || !ReadObject(runtime, source, "_entries", entries) ||
        !PlausibleObject(entries) || count <= 0)
        return 0;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return 0;
    const auto* add = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(target), "Add", 2);
    if (add == nullptr) return 0;
    const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
    int copied = 0;
    for (int32_t row = 0; row < limit; ++row) {
        const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.narrow_size;
        int32_t hash = 0;
        int32_t id = 0;
        float base = 0;
        if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0 || !ReadI32Raw(entry + g_layout.key, &id) || !ReadF32Raw(entry + g_layout.narrow_value, &base))
            continue;
        struct AttrPack {
            int32_t id;
            float base_value;
            float extra_value;
            float percent;
        } pack{id, base, 0.f, 0.f};
        Object* exception = nullptr;
        void* args[]{&id, &pack};
        if (InvokeDone(runtime, add, target, args, &exception)) ++copied;
    }
    return copied;
}

int CopySkillGroups(Context& runtime, Object* groups, Object* skill_list, Object* skill_dict, Il2CppClass* info_class,
                    Il2CppClass* skill_class, uint32_t skill_type) {
    int32_t count = 0;
    Object* items = nullptr;
    if (!ReadI32(runtime, groups, "_size", count) || count <= 0 || !ReadObject(runtime, groups, "_items", items) ||
        !PlausibleObject(items))
        return 0;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return 0;
    const auto* add_info = PlausibleObject(skill_list)
                               ? runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(skill_list), "Add", 1)
                               : nullptr;
    const auto* add_skill = PlausibleObject(skill_dict)
                                ? runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(skill_dict), "Add", 2)
                                : nullptr;
    int copied = 0;
    const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(items)));
    for (int32_t index = 0; index < limit; ++index) {
        Object* inner = nullptr;
        if (!ReadPointer(reinterpret_cast<std::uintptr_t>(items) + header + static_cast<std::size_t>(index) * sizeof(void*),
                         &inner) ||
            !PlausibleObject(inner))
            continue;
        int32_t size = 0;
        Object* numbers = nullptr;
        if (!ReadI32(runtime, inner, "_size", size) || size <= 0 || !ReadObject(runtime, inner, "_items", numbers) ||
            !PlausibleObject(numbers))
            continue;
        const auto number_header = runtime.ArrayElementBase();
        if (number_header == 0) continue;
        auto read_at = [&](int32_t slot) {
            int32_t value = 0;
            ReadI32Raw(reinterpret_cast<std::uintptr_t>(numbers) + number_header + static_cast<std::size_t>(slot) * 4, &value);
            return value;
        };
        int32_t raw[8]{};
        const int32_t nraw = std::min(size, 8);
        int32_t skill_id = 0;
        int32_t skill_level = 1;
        int32_t skill_slot = index;
        for (int32_t n = 0; n < nraw; ++n) raw[n] = read_at(n);
        if (nraw >= 3 && raw[1] > 1000) {
            // Verified against live petItem.skills: tuple is [skill_slot, skill_id, skill_lv].
            skill_slot = raw[0];
            skill_id = raw[1];
            skill_level = raw[2] > 0 ? raw[2] : 1;
        } else {
            for (int32_t n = 0; n < nraw; ++n) {
                if (raw[n] > skill_id) skill_id = raw[n];
            }
            for (int32_t n = 0; n < nraw; ++n) {
                if (raw[n] == skill_id) continue;
                if (raw[n] > 0 && raw[n] < 100) skill_level = raw[n];
                else if (raw[n] >= 0 && raw[n] < 1000) skill_slot = raw[n];
            }
        }
        if (copied == 0) {
            std::string raw_text;
            for (int32_t n = 0; n < nraw; ++n) {
                if (n != 0) raw_text += ',';
                raw_text += std::to_string(raw[n]);
            }
            SpawnNote("skill-raw [" + raw_text + "] id=" + std::to_string(skill_id) +
                      " lv=" + std::to_string(skill_level) + " slot=" + std::to_string(skill_slot));
        }
        if (PlausibleObject(skill_list) && add_info != nullptr && info_class != nullptr) {
            std::string error;
            Object* info = NewObject(runtime, info_class, error);
            if (PlausibleObject(info)) {
                uint32_t id = static_cast<uint32_t>(skill_id);
                uint32_t level = static_cast<uint32_t>(skill_level < 1 ? 1 : skill_level);
                uint32_t slot = static_cast<uint32_t>(skill_slot);
                uint32_t type = skill_type;
                const auto* set_id = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(info), "SetSkillId", 1);
                const auto* set_level = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(info), "SetSkillLv", 1);
                const auto* set_slot = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(info), "SetSkillSlot", 1);
                const auto* set_type = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(info), "SetType", 1);
                Object* exception = nullptr;
                void* id_args[]{&id};
                void* level_args[]{&level};
                void* slot_args[]{&slot};
                void* type_args[]{&type};
                if (set_id && set_level && set_slot &&
                    InvokeDone(runtime, set_id, info, id_args, &exception) &&
                    InvokeDone(runtime, set_level, info, level_args, &exception) &&
                    InvokeDone(runtime, set_slot, info, slot_args, &exception)) {
                    if (set_type) InvokeDone(runtime, set_type, info, type_args, &exception);
                    void* add_args[]{info};
                    if (InvokeDone(runtime, add_info, skill_list, add_args, &exception)) ++copied;
                }
            }
        }
        if (PlausibleObject(skill_dict) && add_skill != nullptr && skill_class != nullptr) {
            Object* skill = CallObjectNew(ObjectAllocator(), skill_class);
            if (PlausibleObject(skill)) {
                if (const auto* ctor = runtime.FindMethod(skill_class, ".ctor", 0)) {
                    Object* exception = nullptr;
                    InvokeDone(runtime, ctor, skill, nullptr, &exception);
                }
                int32_t id = skill_id;
                int32_t level = skill_level < 1 ? 1 : skill_level;
                int32_t slot = skill_slot;
                int32_t type = static_cast<int32_t>(skill_type);
                WriteFieldRaw(runtime, skill, "skillId", &id);
                WriteFieldRaw(runtime, skill, "level", &level);
                WriteFieldRaw(runtime, skill, "skillSlot", &slot);
                WriteFieldRaw(runtime, skill, "type", &type);
                Object* exception = nullptr;
                void* add_args[]{&id, skill};
                InvokeDone(runtime, add_skill, skill_dict, add_args, &exception);
            }
        }
    }
    return copied;
}

int CollectPairs(Context& runtime, Object* source, std::unordered_map<int32_t, float>* floats,
                  std::unordered_map<int32_t, int32_t>* ints) {
    if (!PlausibleObject(source)) return 0;
    int32_t declared = 0;
    if (!ReadI32(runtime, source, "_count", declared) || declared <= 0 || declared > 48) return 0;
    const auto* get_enum = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(source), "GetEnumerator", 0);
    Object* enumerator = nullptr;
    if (get_enum == nullptr || !runtime.Invoke(get_enum, source, nullptr, &enumerator) || !PlausibleObject(enumerator))
        return 0;
    auto* enum_class = runtime.Functions().il2cpp_object_get_class(enumerator);
    const auto* move = runtime.FindMethod(enum_class, "MoveNext", 0);
    const auto* current = runtime.FindMethod(enum_class, "get_Current", 0);
    if (move == nullptr || current == nullptr) return 0;
    int copied = 0;
    for (int32_t guard = 0; guard < declared; ++guard) {
        Object* boxed = nullptr;
        if (!runtime.Invoke(move, enumerator, nullptr, &boxed) || boxed == nullptr) break;
        const auto* flag = static_cast<const uint8_t*>(runtime.Functions().il2cpp_object_unbox(boxed));
        if (flag == nullptr || *flag == 0) break;
        Object* pair = nullptr;
        if (!runtime.Invoke(current, enumerator, nullptr, &pair) || !PlausibleObject(pair)) break;
        void* raw = runtime.Functions().il2cpp_object_unbox(pair);
        if (raw == nullptr) continue;
        int32_t key = 0;
        std::memcpy(&key, raw, sizeof(key));
        if (key <= 0 || key > 100000) continue;
        if (floats != nullptr) {
            float value = 0;
            std::memcpy(&value, static_cast<const char*>(raw) + sizeof(key), sizeof(value));
            if (value < 0.f || value > 1000000.f) continue;
            (*floats)[key] = value;
        }
        if (ints != nullptr) {
            int32_t value = 0;
            std::memcpy(&value, static_cast<const char*>(raw) + sizeof(key), sizeof(value));
            (*ints)[key] = value;
        }
        ++copied;
    }
    return copied;
}

int WriteAttrs(Context& runtime, Object* target, const std::unordered_map<int32_t, float>& base,
               const std::unordered_map<int32_t, float>& growth, uint32_t level, uint32_t attr_value) {
    const auto* add = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(target), "Add", 2);
    const auto* set_item = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(target), "set_Item", 2);
    if (add == nullptr && set_item == nullptr) return 0;
    std::unordered_map<int32_t, float> ids = base;
    for (const auto& item : growth) ids.emplace(item.first, 0.f);
    const float steps = level > 0 ? static_cast<float>(level - 1) : 0.f;
    int copied = 0;
    for (const auto& item : ids) {
        const float table_base = item.second;
        const float grown = growth.count(item.first) ? growth.at(item.first) : 0.f;
        const float chosen = attr_value > 0 ? static_cast<float>(attr_value) : table_base;
        struct AttrPack {
            int32_t id;
            float base_value;
            float extra_value;
            float percent;
        } pack{item.first, chosen, grown * steps, 0.f};
        int32_t id = item.first;
        Object* exception = nullptr;
        void* args[]{&id, &pack};
        if ((add != nullptr && InvokeDone(runtime, add, target, args, &exception)) ||
            (set_item != nullptr && InvokeDone(runtime, set_item, target, args, &exception)))
            ++copied;
    }
    return copied;
}

int CopyIntIntSkills(Context& runtime, const std::unordered_map<int32_t, int32_t>& pairs, Object* skill_list,
                     Object* skill_dict, Il2CppClass* info_class, Il2CppClass* skill_class, uint32_t skill_type) {
    int copied = 0;
    for (const auto& item : pairs) {
        const bool value_is_id = item.first < 1000 && item.second > 1000;
        const int32_t skill_id = value_is_id ? item.second : item.first;
        const int32_t skill_level = value_is_id ? 1 : (item.second < 1 ? 1 : item.second);
        const int32_t skill_slot = value_is_id ? item.first : static_cast<int32_t>(copied);
        if (PlausibleObject(skill_list) && info_class != nullptr) {
            std::string error;
            Object* info = NewObject(runtime, info_class, error);
            if (PlausibleObject(info)) {
                uint32_t id = static_cast<uint32_t>(skill_id);
                uint32_t level = static_cast<uint32_t>(skill_level);
                uint32_t slot = static_cast<uint32_t>(skill_slot);
                const auto* set_id = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(info), "SetSkillId", 1);
                const auto* set_level = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(info), "SetSkillLv", 1);
                const auto* set_slot = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(info), "SetSkillSlot", 1);
                const auto* set_type = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(info), "SetType", 1);
                const auto* add_info = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(skill_list), "Add", 1);
                Object* exception = nullptr;
                void* id_args[]{&id};
                void* level_args[]{&level};
                void* slot_args[]{&slot};
                void* type_args[]{&skill_type};
                if (set_id && set_level && set_slot && add_info &&
                    InvokeDone(runtime, set_id, info, id_args, &exception) &&
                    InvokeDone(runtime, set_level, info, level_args, &exception) &&
                    InvokeDone(runtime, set_slot, info, slot_args, &exception)) {
                    if (set_type) InvokeDone(runtime, set_type, info, type_args, &exception);
                    void* add_args[]{info};
                    if (InvokeDone(runtime, add_info, skill_list, add_args, &exception)) ++copied;
                }
            }
        }
        if (PlausibleObject(skill_dict) && skill_class != nullptr) {
            Object* skill = CallObjectNew(ObjectAllocator(), skill_class);
            if (PlausibleObject(skill)) {
                if (const auto* ctor = runtime.FindMethod(skill_class, ".ctor", 0)) {
                    Object* exception = nullptr;
                    InvokeDone(runtime, ctor, skill, nullptr, &exception);
                }
                int32_t id = skill_id;
                int32_t level = skill_level;
                int32_t slot = skill_slot;
                int32_t type = static_cast<int32_t>(skill_type);
                WriteFieldRaw(runtime, skill, "skillId", &id);
                WriteFieldRaw(runtime, skill, "level", &level);
                WriteFieldRaw(runtime, skill, "skillSlot", &slot);
                WriteFieldRaw(runtime, skill, "type", &type);
                const auto* set_item = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(skill_dict), "set_Item", 2);
                Object* exception = nullptr;
                void* args[]{&id, skill};
                if (set_item != nullptr) InvokeDone(runtime, set_item, skill_dict, args, &exception);
            }
        }
    }
    return copied;
}

bool FillSpeciesCombat(Context& runtime, Object* seed_pet, Object* pet, int32_t config_id, uint32_t level,
                       uint32_t attr_value) {
    Object* row = PetRow(runtime, config_id);
    Object* self = ValueThis(runtime, row);
    if (self == nullptr) {
        SpawnNote("combat-row-missing");
        return false;
    }
    auto call = [&](const char* name) {
        const auto* method = MethodOf(runtime, row, name, 0);
        Object* result = nullptr;
        Object* exception = nullptr;
        if (method == nullptr || !runtime.Invoke(method, self, nullptr, &result, &exception) || !PlausibleObject(result))
            return static_cast<Object*>(nullptr);
        return result;
    };
    Object* base_attrs = call("GetBaseAttribute");
    Object* kibo_attrs = call("GetKiboBaseAttribute");
    Object* growth_attrs = call("GetGrowthAttribute");
    std::unordered_map<int32_t, float> base;
    std::unordered_map<int32_t, float> growth;
    const int base_n = CollectPairs(runtime, base_attrs, &base, nullptr);
    const int kibo_n = CollectPairs(runtime, kibo_attrs, &base, nullptr);
    const int growth_n = CollectPairs(runtime, growth_attrs, &growth, nullptr);
    SpawnNote("attr-src base=" + std::to_string(base_n) + " kibo=" + std::to_string(kibo_n) +
              " growth=" + std::to_string(growth_n));
    auto read_attr_text = [&](const char* getter, std::unordered_map<int32_t, float>& dest) {
        const auto* method = MethodOf(runtime, row, getter, 0);
        Object* text = nullptr;
        Object* exception = nullptr;
        if (method == nullptr || !runtime.Invoke(method, self, nullptr, &text, &exception) || !PlausibleObject(text))
            return;
        const auto raw = runtime.ReadString(text).value_or("");
        if (raw.empty()) return;
        SpawnNote(std::string(getter) + "=" + raw.substr(0, 80));
        std::string token;
        auto flush = [&](const std::string& part) {
            const auto sep = part.find_first_of("#:=,");
            if (sep == std::string::npos || sep == 0) return;
            const int32_t id = std::atoi(part.c_str());
            char* end = nullptr;
            const float value = std::strtof(part.c_str() + sep + 1, &end);
            if (id > 0 && id < 100000 && end != part.c_str() + sep + 1) dest[id] = value;
        };
        for (char ch : raw) {
            if (ch == '|' || ch == ';' || ch == '\n') {
                if (!token.empty()) flush(token);
                token.clear();
            } else if (ch != ' ') {
                token.push_back(ch);
            }
        }
        if (!token.empty()) flush(token);
        if (!dest.empty()) return;
        std::vector<double> numbers;
        std::string piece;
        auto push_piece = [&]() {
            if (piece.empty()) return;
            char* end = nullptr;
            const double number = std::strtod(piece.c_str(), &end);
            if (end != piece.c_str()) numbers.push_back(number);
            piece.clear();
        };
        for (char ch : raw) {
            if ((ch >= '0' && ch <= '9') || ch == '.' || ch == '-') piece.push_back(ch);
            else push_piece();
        }
        push_piece();
        for (size_t i = 0; i + 1 < numbers.size(); i += 2) {
            const int32_t id = static_cast<int32_t>(numbers[i]);
            if (id > 0 && id < 100000) dest[id] = static_cast<float>(numbers[i + 1]);
        }
    };
    if (base.empty()) {
        read_attr_text("get_baseAttribute", base);
        read_attr_text("get_kiboBaseAttribute", base);
    }
    if (growth.empty()) read_attr_text("get_growthAttribute", growth);

    Object* seed_attrs = nullptr;
    Object* seed_skills = nullptr;
    Object* seed_inherent = nullptr;
    if (PlausibleObject(seed_pet)) {
        ReadObject(runtime, seed_pet, "attrDict", seed_attrs);
        ReadObject(runtime, seed_pet, "skills", seed_skills);
        ReadObject(runtime, seed_pet, "inherentSkills", seed_inherent);
    }
    Object* attr_dict = NewLike(runtime, seed_attrs);
    Object* skill_list = NewLike(runtime, seed_skills);
    Object* inherent = NewLike(runtime, seed_inherent);
    if (!PlausibleObject(attr_dict) || !PlausibleObject(skill_list) || !PlausibleObject(inherent)) {
        SpawnNote("combat-container-missing");
        return false;
    }
    WriteObjectField(runtime, pet, "attrDict", attr_dict);
    WriteObjectField(runtime, pet, "skills", skill_list);
    WriteObjectField(runtime, pet, "inherentSkills", inherent);
    for (const char* field : {"geneSkills", "mountSkills", "petSlotInfo", "geneAttrDict", "nonGeneAttrDict", "localAttrDict"}) {
        Object* sample = nullptr;
        if (PlausibleObject(seed_pet)) ReadObject(runtime, seed_pet, field, sample);
        Object* empty = NewLike(runtime, sample);
        if (PlausibleObject(empty)) WriteObjectField(runtime, pet, field, empty);
    }
    if (base.empty() && attr_value > 0 && PlausibleObject(seed_attrs)) {
        std::unordered_map<int32_t, int32_t> seed_ids;
        CollectPairs(runtime, seed_attrs, nullptr, &seed_ids);
        for (const auto& item : seed_ids) base.emplace(item.first, static_cast<float>(attr_value));
    }
    const int attrs = WriteAttrs(runtime, attr_dict, base, growth, level, attr_value);
    auto* info_class = runtime.FindClassAnyImage("Protocal.Cs", "PetSkillInfo");
    auto* skill_class = runtime.FindClassAnyImage("Lens.Gameplay.Modules.BigWorld", "SkillInfo");
    if (skill_class == nullptr) skill_class = runtime.FindClassAnyImage("Lens.Gameplay.Modules.BigWorld.InjectData", "SkillInfo");
    Object* mount = nullptr;
    ReadObject(runtime, pet, "mountSkills", mount);
    int skills = 0;
    std::string skill_note = "skills";
    auto take_groups = [&](const char* name, Object* groups, Object* dict, uint32_t type) {
        const int n = PlausibleObject(groups) ? CopySkillGroups(runtime, groups, skill_list, dict, info_class, skill_class, type) : 0;
        skill_note += std::string(" ") + name + "=" + std::to_string(n);
        skills += n;
    };
    auto take_dict = [&](const char* name, Object* source, Object* dict, uint32_t type) {
        std::unordered_map<int32_t, int32_t> pairs;
        CollectPairs(runtime, source, nullptr, &pairs);
        const int n = CopyIntIntSkills(runtime, pairs, skill_list, dict, info_class, skill_class, type);
        skill_note += std::string(" ") + name + "=" + std::to_string(n);
        skills += n;
    };
    take_groups("list", call("GetSkillList"), inherent, 0);
    take_groups("kibo", call("GetKiBoSkillList"), mount != nullptr ? mount : inherent, 1);
    take_groups("sign", call("GetSignatureSkillList"), inherent, 2);
    take_groups("blink", call("GetBlinkSkillList"), inherent, 3);
    take_groups("rprop", call("GetRPropertySkillList"), inherent, 4);
    take_dict("fixed", call("GetFixedSkillList"), inherent, 5);
    take_dict("break", call("GetBreakSkillList"), inherent, 6);
    take_dict("bprop", call("GetBPropertySkillList"), inherent, 7);
    take_dict("fprop", call("GetFPropertySkillList"), inherent, 8);
    take_dict("kibob", call("GetKiBoBPropertySkillList"), mount != nullptr ? mount : inherent, 9);
    SpawnNote(skill_note);
    SpawnNote("combat attr=" + std::to_string(attrs) + " value=" + std::to_string(attr_value) +
              " level=" + std::to_string(level) + " skill=" + std::to_string(skills));
    if (attrs > 48) {
        SpawnNote("attr-illegal");
        return false;
    }
    return attrs > 0 && skills > 0 && skills <= 64;
}

bool PlaceInBox(Context& runtime, Object* store, Object* seed_pet, Object* pet, uint64_t guid,
                uint32_t& out_box_zero, uint32_t& out_slot_zero);

std::string LuaEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        if (c != '\r' && c != '\n') out.push_back(c);
    }
    return out;
}

// Lua shares diagnostic text through AppDomain data; no disk access in Game.
std::string LuaLogPreamble(const std::string& path) {
    if (std::find(g_lua_paths.begin(), g_lua_paths.end(), path) == g_lua_paths.end()) g_lua_paths.push_back(path);
    const auto key = LuaEscape("cabbird.trial-kibo:" + AcpToUtf8(path));
    return "local __lp=\"" + key + "\"\n"
        "local function __append(s) local d=CS.System.AppDomain.CurrentDomain; d:SetData(__lp, (d:GetData(__lp) or \"\")..tostring(s)) end\n"
        "local f={write=function(_,s) __append(s) end,flush=function() end,close=function() end}\n"
        "local function note(s) __append(tostring(s)..\"\\n\") end\n";
}

void CaptureLuaLog(Context& runtime, const std::string& path, Object* result) {
    // Diagnostic scripts can produce more than the SDK's default name limit.
    const auto text = runtime.ReadString(result, static_cast<size_t>(INT32_MAX));
    if (!text) throw std::runtime_error("invalid Lua diagnostic string");
    g_files.Append(path, text->data(), text->size());
}

void CollectLuaLogs(Context& runtime) {
    if (g_lua_paths.empty()) return;
    auto* klass = runtime.FindClassAnyImage("System", "AppDomain");
    const auto* current = klass ? runtime.FindMethod(klass, "get_CurrentDomain", 0) : nullptr;
    const auto* get = klass ? runtime.FindMethodBySignature(klass, "GetData", {"System.String"}) : nullptr;
    const auto* set = klass ? runtime.FindMethodBySignature(klass, "SetData", {"System.String", "System.Object"}) : nullptr;
    Object* domain{};
    if (!current || !get || !set || !runtime.Invoke(current, nullptr, nullptr, &domain) || !domain)
        throw std::runtime_error("AppDomain diagnostic bridge unavailable");
    for (const auto& path : g_lua_paths) {
        const auto key_text = "cabbird.trial-kibo:" + AcpToUtf8(path);
        Object* key = runtime.Functions().il2cpp_string_new(key_text.c_str());
        void* args[]{key};
        Object* result{};
        if (!runtime.Invoke(get, domain, args, &result)) throw std::runtime_error("AppDomain.GetData failed");
        if (result) {
            CaptureLuaLog(runtime, path, result);
            void* clear_args[]{key, nullptr};
            Object* ignored{};
            if (!runtime.Invoke(set, domain, clear_args, &ignored)) throw std::runtime_error("AppDomain.SetData failed");
        }
    }
    g_lua_paths.clear();
}

bool RunLuaString(Context& runtime, const std::string& code, std::string& error) {
    auto* lua_mgr = runtime.FindClassAnyImage("Lens.Framework.Managers", "LuaManager");
    const auto* do_string = lua_mgr != nullptr ? runtime.FindMethodBySignature(lua_mgr, "DoString", {"System.String"}) : nullptr;
    if (do_string == nullptr) {
        error = "LuaManager.DoString not found";
        return false;
    }
    Object* script_str = runtime.Functions().il2cpp_string_new(code.c_str());
    if (!PlausibleObject(script_str)) {
        error = "il2cpp_string_new failed";
        return false;
    }
    void* args[]{script_str};
    Object* exc = nullptr;
    const bool invoked = InvokeDone(runtime, do_string, nullptr, args, &exc);
    CollectLuaLogs(runtime);
    if (!invoked) {
        error = exc != nullptr ? ManagedText(runtime, exc) : "DoString invoke failed";
        return false;
    }
    return true;
}

void SyncToLuaPetStore(Context& runtime, uint64_t guid, uint64_t seed_guid, uint32_t config_id,
                       const std::string& display_name, uint32_t level, uint32_t rank, uint32_t feature,
                       uint32_t special, uint32_t box_zero, uint32_t slot_zero, const std::vector<Gene>& genes) {
    const uint32_t box1 = box_zero + 1U;
    const uint32_t slot1 = slot_zero + 1U;
    const uint32_t box_id = box1 * 100U + slot1;

    std::ostringstream gbuf;
    gbuf << "{";
    for (size_t i = 0; i < genes.size(); ++i) {
        if (i != 0) gbuf << ",";
        const uint32_t pos = genes[i].pos > 0 ? genes[i].pos : static_cast<uint32_t>(i + 1);
        gbuf << "{gene_id=" << genes[i].id << ",gene_lv=" << genes[i].level << ",pos=" << pos << "}";
    }
    gbuf << "}";

    std::ostringstream lua;
    lua << LuaLogPreamble(OutDir() + "\\spawn_status.txt")
        << "local ok,err=pcall(function()\n"
        << "  if not L_PetStore or not L_PetStore.data then note(\"lua-store=missing\") return end\n"
        << "  local guid=" << guid << "\n"
        << "  local seedGuid=" << seed_guid << "\n"
        << "  local box1=" << box1 << " local slot1=" << slot1 << " local boxId=" << box_id << "\n"
        << "  local genes=" << gbuf.str() << "\n"
        << "  local comp={\n"
        << "    {attr_id=1,cur_exp=0,feed_fruit=false,init_level=6,level=6,value=130},\n"
        << "    {attr_id=5,cur_exp=0,feed_fruit=false,init_level=6,level=6,value=130},\n"
        << "    {attr_id=3,cur_exp=0,feed_fruit=false,init_level=6,level=6,value=130},\n"
        << "    {attr_id=7,cur_exp=0,feed_fruit=false,init_level=6,level=6,value=220},\n"
        << "    {attr_id=230,cur_exp=0,feed_fruit=false,init_level=6,level=6,value=130},\n"
        << "    {attr_id=229,cur_exp=0,feed_fruit=false,init_level=6,level=6,value=130}\n"
        << "  }\n"
        << "  local sdata={\n"
        << "    guid=guid, id=" << config_id << ", petId=" << config_id << ", config_id=" << config_id
        << ", lv=" << level << ", base_lv=" << level
        << ", rank=" << rank << ", feature=" << feature << ", special=" << special
        << ", box_id=boxId, pet_name=\"" << LuaEscape(display_name) << "\""
        << ", hero_id=0, exp=0, is_lock=false, canNotRelease=false"
        << ", satiety=100, satiety_val=100, favor_lv=1, favor_val=0, daily_favor_count=0"
        << ", catch_item=1000008, catch_level=" << level << ", catchLevel=" << level
        << ", color=0, color_mat_id=0, colorMatId=0, wear_skin_id=0"
        << ", grade=" << (5000U + level * 50U) << ", gene_state=0, gene_value=0, ur_pos=0, speed=0"
        << ", canteen_id=0, capacity_id=0, roulette_pos=0, show_build_guid=0"
        << ", work_status=0, work_build=0, work_start_time=0, work_pause=false, work_hungry=false"
        << ", auto_work_state=0, station_time=0, tour_state=0, card_index=0, enemy_type=0, enemyType=0"
        << ", type=0, stage=1, node=1, mutation_times=0, mutation_info={gene_id=0, pos=0}"
        << ", gene_infos=genes, comprehension=comp, kibo_comprehension=comp"
        << ", skills={}, talent_ids={}, labor_info_list={}, daily_favor_info_list={}\n"
        << "  }\n"
        << "  local built=false\n"
        << "  if L_PetStore.rsp_syncPet then\n"
        << "    local rok,rerr=pcall(function() L_PetStore:rsp_syncPet({pets={sdata}, is_init=false}) end)\n"
        << "    built=(L_PetStore.data.petList[guid] ~= nil)\n"
        << "    note(\"lua-rsp_syncPet=\"..(rok and \"ok\" or tostring(rerr))..\" built=\"..(built and \"y\" or \"n\"))\n"
        << "  end\n"
        << "  if not built then\n"
        << "    local seed=L_PetStore.data.petList[seedGuid]\n"
        << "    if not seed then for _,v in pairs(L_PetStore.data.petList) do seed=v break end end\n"
        << "    if seed then\n"
        << "      local item={}\n"
        << "      for k,v in pairs(seed) do item[k]=v end\n"
        << "      setmetatable(item, getmetatable(seed))\n"
        << "      item.guid=guid; item.id=" << config_id << "; item.petId=" << config_id
        << "; item.lv=" << level << "; item.base_lv=" << level << "; item.rank=" << rank
        << "; item.feature=" << feature << "; item.special=" << special
        << "; item.box_id=boxId; item.pet_name=\"" << LuaEscape(display_name) << "\""
        << "; item.hero_id=0; item.is_lock=false; item.gene_infos=genes; item.comprehension=comp"
        << "; item.grade=" << (5000U + level * 50U) << "\n"
        << "      L_PetStore.data.petList[guid]=item\n"
        << "      built=true\n"
        << "      note(\"lua-clone-seed=ok\")\n"
        << "    end\n"
        << "  end\n"
        << "  if built then\n"
        << "    local p=L_PetStore.data.petList[guid]\n"
        << "    if p then p.box_id=boxId end\n"
        << "    if L_PetStore.data.petBoxList and L_PetStore.data.petBoxList[box1] then\n"
        << "      L_PetStore.data.petBoxList[box1][slot1]=guid\n"
        << "    end\n"
        << "    if L_PetStore.data.petBoxIndex then\n"
        << "      L_PetStore.data.petBoxIndex[guid]={index=box1, slot=slot1}\n"
        << "    end\n"
        << "    local total=0 for _ in pairs(L_PetStore.data.petList) do total=total+1 end\n"
        << "    note(\"lua-box=\"..box1..\"/\"..slot1..\" totalPets=\"..total)\n"
        << "    if L_PetStore.call and L_PetStore.event then\n"
        << "      pcall(function() L_PetStore:call(L_PetStore.event.refreshPet, guid) end)\n"
        << "      pcall(function() L_PetStore:call(L_PetStore.event.refreshPetBox) end)\n"
        << "      pcall(function() L_PetStore:call(L_PetStore.event.refreshSinglePetBox, box1) end)\n"
        << "      pcall(function() L_PetStore:call(L_PetStore.event.refreshPetDatas) end)\n"
        << "      note(\"lua-events=sent\")\n"
        << "    end\n"
        << "    if L_UI and L_UI.getPage then\n"
        << "      local pg=L_UI:getPage(\"pagePetBox\")\n"
        << "      if type(pg)==\"table\" then\n"
        << "        local rfn={}\n"
        << "        local mt=getmetatable(pg)\n"
        << "        local idx=type(mt)==\"table\" and mt.__index or nil\n"
        << "        if type(idx)==\"table\" then\n"
        << "          for k,v in pairs(idx) do\n"
        << "            if type(v)==\"function\" and (tostring(k):lower():find(\"refresh\") or tostring(k):lower():find(\"box\")) then\n"
        << "              table.insert(rfn, tostring(k))\n"
        << "            end\n"
        << "          end\n"
        << "        end\n"
        << "        table.sort(rfn)\n"
        << "        note(\"pagePetBox-fns=\"..table.concat(rfn, \",\"))\n"
        << "      end\n"
        << "    end\n"
        << "  end\n"
        << "end)\n"
        << "if not ok then note(\"lua-err=\"..tostring(err)) end\n"
        << "if f then f:close() end\n";

    std::string lua_err;
    if (!RunLuaString(runtime, lua.str(), lua_err)) {
        SpawnNote("lua-dostring-fail=" + lua_err);
    }
}

bool RemoveFromLuaPetStore(Context& runtime, const std::vector<uint64_t>& guids, bool uninstall_guard = false) {
    if (guids.empty() && !uninstall_guard) return true;
    const auto log_path = OutDir() + "\\clear_status.txt";
    g_files.Reset(log_path);
    std::ostringstream lua;
    lua << LuaLogPreamble(log_path)
        << "local ok,err=pcall(function()\n"
        << "  if not L_PetStore or not L_PetStore.data then return end\n"
        << "  local guids={";
    for (size_t i = 0; i < guids.size(); ++i) {
        if (i != 0) lua << ",";
        lua << guids[i];
    }
    lua << "}\n"
        << "  for _,g in ipairs(guids) do\n"
        << "    local idx=L_PetStore.data.petBoxIndex and L_PetStore.data.petBoxIndex[g]\n"
        << "    if idx and L_PetStore.data.petBoxList and L_PetStore.data.petBoxList[idx.index] then\n"
        << "      if L_PetStore.data.petBoxList[idx.index][idx.slot]==g then\n"
        << "        L_PetStore.data.petBoxList[idx.index][idx.slot]=0\n"
        << "      end\n"
        << "    end\n"
        << "    if L_PetStore.data.petBoxIndex then L_PetStore.data.petBoxIndex[g]=nil end\n"
        << "    if L_PetStore.data.petList then L_PetStore.data.petList[g]=nil end\n"
        << "    local tg = rawget(_G, \"__trialKiboGuids\")\n"
        << "    if type(tg)==\"table\" then tg[g]=nil end\n"
        << "  end\n"
        << "  local csWorld=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld\n"
        << "  local csPm=csWorld and csWorld.playerMgr or nil\n"
        << "  local csFm=csWorld and csWorld.formationMgr or nil\n"
        << "  if csFm then\n"
        << "    local ftOk, fType = pcall(function() return csFm:GetCurFormationType() end)\n"
        << "    local fOk, form = pcall(function() return csFm:GetFormation(ftOk and fType or 1) end)\n"
        << "    if fOk and form and form.petData then\n"
        << "      for i=0,form.petData.Count-1 do\n"
        << "        for _,g in ipairs(guids) do\n"
        << "          if form.petData[i]==g then pcall(function() form.petData[i]=0 end) end\n"
        << "        end\n"
        << "      end\n"
        << "    end\n"
        << "  end\n"
        << "  local bakTbl = rawget(_G, \"__trialKiboBackup\")\n"
        << "  if type(bakTbl)==\"table\" then\n"
        << "    for hGuid,bak in pairs(bakTbl) do\n"
        << "      if csPm and csPm.myPlayerData and csPm.myPlayerData.heroData then\n"
        << "        local h=csPm.myPlayerData.heroData:GetHero(hGuid)\n"
        << "        if h then h.petId=bak.petId end\n"
        << "      end\n"
        << "      if L_HeroStore and L_HeroStore.getHero then\n"
        << "        local lok, lh = pcall(function() return L_HeroStore:getHero(hGuid) end)\n"
        << "        if lok and lh ~= nil then\n"
        << "          pcall(function() lh.pet_id=bak.petId end)\n"
        << "          pcall(function() lh.petId=bak.petId end)\n"
        << "        end\n"
        << "      end\n"
        << "    end\n"
        << "    rawset(_G, \"__trialKiboBackup\", nil)\n"
        << "  end\n"
        << "  if L_PetStore.call and L_PetStore.event then\n"
        << "    pcall(function() L_PetStore:call(L_PetStore.event.refreshPetBox) end)\n"
        << "    pcall(function() L_PetStore:call(L_PetStore.event.refreshPet) end)\n"
        << "  end\n";
    if (uninstall_guard) {
        lua << "  local guard=rawget(_G, \"__trialKiboGuardV1\")\n"
            << "  if type(guard)==\"table\" then\n"
            << "    for _,r in ipairs(guard) do\n"
            << "      if r.target[r.key]==r.wrapper then r.target[r.key]=r.original end\n"
            << "    end\n"
            << "    rawset(_G, \"__trialKiboGuardV1\", nil)\n"
            << "    rawset(_G, \"__trialKiboGuids\", nil)\n"
            << "  end\n";
    }
    lua << "  note(\"CLEARED\")\n"
        << "end)\n"
        << "if not ok then note(\"clear-err=\"..tostring(err)) end\n";
    std::string error;
    return RunLuaString(runtime, lua.str(), error) &&
        g_files.Read(log_path).second.find("CLEARED\n") != std::string::npos;
}

bool DictionaryRemoveU64(Context& runtime, Object* dictionary, uint64_t key) {
    if (!PlausibleObject(dictionary)) return false;
    auto* dict_class = runtime.Functions().il2cpp_object_get_class(dictionary);
    const auto* remove = runtime.FindMethod(dict_class, "Remove", 1);
    Object* exception = nullptr;
    void* args[]{&key};
    return remove != nullptr && InvokeDone(runtime, remove, dictionary, args, &exception);
}

bool PutTrialPetData(Context& runtime, Object* store, Object* seed_pet, uint64_t seed_guid, uint32_t config_id,
                     const std::string& display_name, uint32_t level, uint32_t feature, uint32_t rank, uint32_t special,
                     uint32_t attr_value, const std::vector<Gene>& genes, uint64_t& out_guid, std::string& error) {
    Object* owned_dict = nullptr;
    Object* all_dict = nullptr;
    ReadObject(runtime, store, "ownPetDic", owned_dict);
    ReadObject(runtime, store, "petDic", all_dict);
    const uint64_t free_guid = AllocateFreeGuid(runtime, owned_dict, all_dict, seed_guid, config_id);
    if (free_guid == 0) {
        error = Tr("trial.text-088", "No free GUID found");
        SpawnNote("FAIL guid");
        return false;
    }
    uint64_t guid = free_guid;
    out_guid = guid;
    SpawnNote("guid=" + std::to_string(guid));

    Object* pet = NewPetData(runtime, guid, error);
    if (!PlausibleObject(pet)) return false;
    SpawnNote("petdata-new=ok");

    // The constructor allocates this object's own lists. Do not clone the seed's.
    int32_t config_value = static_cast<int32_t>(config_id);
    int32_t level_value = static_cast<int32_t>(level);
    uint32_t base_lv_value = level;
    int32_t special_value = static_cast<int32_t>(special);
    uint64_t hero = 0;
    uint32_t box_id = 0;
    uint32_t type_value = 0;
    uint32_t grade_value = 5000U + level * 50U;
    uint8_t has_server_attr = 1;
    const bool fields_ok = WriteFieldRaw(runtime, pet, "guid", &guid) &&
                           WriteFieldRaw(runtime, pet, "configId", &config_value) &&
                           WriteFieldRaw(runtime, pet, "lv", &level_value) &&
                           WriteFieldRaw(runtime, pet, "feature", &feature) &&
                           WriteFieldRaw(runtime, pet, "rank", &rank) &&
                           WriteFieldRaw(runtime, pet, "special", &special_value) &&
                           WriteFieldRaw(runtime, pet, "heroId", &hero) &&
                           WriteFieldRaw(runtime, pet, "boxId", &box_id);
    WriteFieldRaw(runtime, pet, "baseLv", &base_lv_value);
    WriteFieldRaw(runtime, pet, "type", &type_value);
    WriteFieldRaw(runtime, pet, "grade", &grade_value);
    WriteFieldRaw(runtime, pet, "hasServerAttr", &has_server_attr);
    if (!display_name.empty()) {
        Object* name_str = runtime.Functions().il2cpp_string_new(display_name.c_str());
        if (PlausibleObject(name_str)) WriteObjectField(runtime, pet, "petName", name_str);
    }
    SpawnNote(std::string("fields=") + (fields_ok ? "ok" : "incomplete"));
    if (!WriteFieldRaw(runtime, pet, "guid", &guid) || !WriteFieldRaw(runtime, pet, "configId", &config_value)) {
        error = Tr("trial.text-089", "PetData GUID/species write failed");
        return false;
    }

    Object* seed_genes = nullptr;
    if (PlausibleObject(seed_pet)) ReadObject(runtime, seed_pet, "geneInfos", seed_genes);
    Object* gene_list = nullptr;
    ReadObject(runtime, pet, "geneInfos", gene_list);
    if (!PlausibleObject(gene_list) || gene_list == seed_genes) {
        SpawnNote("genes-skipped=" + std::to_string(genes.size()));
    } else {
        int copied = 0;
        for (const auto& gene : genes) {
            if (AddOwnedGene(runtime, gene_list, gene)) ++copied;
        }
        SpawnNote("genes-copied=" + std::to_string(copied) + "/" + std::to_string(genes.size()));
    }

    if (!FillSpeciesCombat(runtime, seed_pet, pet, static_cast<int32_t>(config_id), level, attr_value)) {
        error = Tr("trial.text-090", "Kibo attributes and skills could not be read; no kibo added");
        return false;
    }

    if (!PlausibleObject(owned_dict) && !PlausibleObject(all_dict)) {
        error = Tr("trial.text-091", "Inventory dictionary not found");
        SpawnNote("FAIL dict-missing");
        return false;
    }
    if (PlausibleObject(owned_dict) && !PublishPet(runtime, owned_dict, guid, pet, error)) return false;
    SpawnNote(PlausibleObject(owned_dict) ? "dict-own=ok" : "dict-own=missing");
    if (PlausibleObject(all_dict) && all_dict != owned_dict && !PublishPet(runtime, all_dict, guid, pet, error)) return false;
    if (PlausibleObject(all_dict) && all_dict != owned_dict) SpawnNote("dict-all=ok");
    uint32_t placed_box = 0;
    uint32_t placed_slot = 0;
    if (PlaceInBox(runtime, store, seed_pet, pet, guid, placed_box, placed_slot)) {
        SyncToLuaPetStore(runtime, guid, seed_guid, config_id, display_name, level, rank, feature, special,
                          placed_box, placed_slot, genes);
        RefreshCottage(runtime, guid, placed_box);
    }
    SpawnNote("published");
    return true;
}

std::vector<std::string> CleanupTrialPets(Context& runtime, std::vector<uint64_t>& guids) {
    std::string error;
    auto* store = PetStore(runtime, error);
    if (store == nullptr) return {error};
    if (guids.empty()) {
        if (const uint64_t logged = ReadLoggedGuid(); logged != 0) guids.push_back(logged);
    }
    if (guids.empty()) return {Tr("trial.text-092", "No trial kibo to clear")};
    Object* owned_dict = nullptr;
    Object* all_dict = nullptr;
    Object* index = nullptr;
    Object* boxes = nullptr;
    ReadObject(runtime, store, "ownPetDic", owned_dict);
    ReadObject(runtime, store, "petDic", all_dict);
    ReadObject(runtime, store, "m_petGuid2BoxId", index);
    ReadObject(runtime, store, "petBoxDict", boxes);
    Object* index_map = DictionaryValue(runtime, index);
    Object* box_map = DictionaryValue(runtime, boxes);

    int removed = 0;
    for (const uint64_t guid : guids) {
        bool hit = false;
        if (PlausibleObject(owned_dict) && DictionaryContains(runtime, owned_dict, guid))
            hit = DictionaryRemoveU64(runtime, owned_dict, guid) || hit;
        if (PlausibleObject(all_dict) && all_dict != owned_dict && DictionaryContains(runtime, all_dict, guid))
            hit = DictionaryRemoveU64(runtime, all_dict, guid) || hit;
        if (PlausibleObject(index_map) && DictionaryContains(runtime, index_map, guid))
            DictionaryRemoveU64(runtime, index_map, guid);
        if (PlausibleObject(box_map)) {
            int32_t count = 0;
            Object* entries = nullptr;
            const auto header = runtime.ArrayElementBase();
            if (header != 0 && ReadI32(runtime, box_map, "_count", count) && count > 0 &&
                ReadObject(runtime, box_map, "_entries", entries) && PlausibleObject(entries)) {
                const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
                for (int32_t row = 0; row < limit; ++row) {
                    const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
                    int32_t hash = 0;
                    Object* inner = nullptr;
                    if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash < 0 || !ReadPointer(entry + g_layout.wide_value, &inner) || !PlausibleObject(inner))
                        continue;
                    Object* slots = DictionaryValue(runtime, inner);
                    if (PlausibleObject(slots)) RemoveGuidFromSlots(runtime, slots, guid);
                }
            }
        }
        if (hit) ++removed;
    }
    RemoveFromLuaPetStore(runtime, guids);
    guids.clear();
    RefreshCottage(runtime, 0, 0);
    return {LocalizedStatus("status.trial-cleared", "Cleared {0} local trial kibo and refreshed the cottage", {std::to_string(removed)})};
}

bool SetFieldViaReflection(Context& runtime, Object* target, const char* field_name, Object* value) {
    if (!PlausibleObject(target) || value == nullptr) return false;
    auto* target_class = runtime.Functions().il2cpp_object_get_class(target);
    auto* type = TypeObject(runtime, target_class);
    if (!PlausibleObject(type)) return false;
    auto* type_class = runtime.Functions().il2cpp_object_get_class(type);
    const auto* get_field = runtime.FindMethod(type_class, "GetField", 2);
    if (get_field == nullptr) return false;
    Object* name = runtime.Functions().il2cpp_string_new(field_name);
    int32_t binding = 36;  // BindingFlags.Instance | NonPublic
    void* field_args[]{name, &binding};
    Object* field = nullptr;
    Object* exception = nullptr;
    if (!runtime.Invoke(get_field, type, field_args, &field, &exception) || !PlausibleObject(field)) return false;
    const auto* set_value = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(field), "SetValue", 2);
    if (set_value == nullptr) return false;
    void* set_args[]{target, value};
    return InvokeDone(runtime, set_value, field, set_args, &exception);
}

Object* FindOwnedPetObject(Context& runtime, uint64_t guid) {
    std::string error;
    auto* store = PetStore(runtime, error);
    if (store == nullptr) return nullptr;
    for (const char* dict_name : {"ownPetDic", "petDic"}) {
        Object* dictionary = nullptr;
        ReadObject(runtime, store, dict_name, dictionary);
        if (!PlausibleObject(dictionary)) continue;
        int32_t count = 0;
        Object* entries = nullptr;
        if (!ReadI32(runtime, dictionary, "_count", count) || !ReadObject(runtime, dictionary, "_entries", entries) ||
            !PlausibleObject(entries) || count <= 0 || count > 20000)
            continue;
        const auto header = runtime.ArrayElementBase();
        if (header == 0) continue;
        for (int32_t row = 0; row < count; ++row) {
            const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
            int32_t hash = 0;
            uint64_t key = 0;
            Object* value = nullptr;
            if (!ReadI32Raw(entry + g_layout.hash, &hash) || hash == -1 || !ReadU64Raw(entry + g_layout.key, &key) ||
                !ReadPointer(entry + g_layout.wide_value, &value) || !PlausibleObject(value))
                continue;
            if (key == guid) return value;
        }
    }
    return nullptr;
}

Object* ListFirstElement(Context& runtime, Object* list) {
    if (!PlausibleObject(list)) return nullptr;
    int32_t size = 0;
    Object* items = nullptr;
    if (!ReadI32(runtime, list, "_size", size) || size <= 0 || !ReadObject(runtime, list, "_items", items) ||
        !PlausibleObject(items))
        return nullptr;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return nullptr;
    Object* first = nullptr;
    if (!ReadPointer(reinterpret_cast<std::uintptr_t>(items) + header, &first) || !PlausibleObject(first)) return nullptr;
    return first;
}

Object* NewList(Context& runtime, Il2CppClass* element, std::string& error) {
    auto* list_def = runtime.FindClassAnyImage("System.Collections.Generic", "List`1");
    auto* array_class = runtime.FindClassAnyImage("System", "Array");
    auto* type_class = runtime.FindClassAnyImage("System", "Type");
    const auto* make = runtime.FindMethod(type_class, "MakeGenericType", 1);
    const auto* create_array = runtime.FindMethodBySignature(array_class, "CreateInstance", {"System.Type", "System.Int32"});
    if (list_def == nullptr || make == nullptr || create_array == nullptr) {
        error = Tr("trial.text-095", "Cannot create List<PetbaseInfo>");
        return nullptr;
    }
    auto* type_of_type = TypeObject(runtime, type_class);
    int32_t length = 1;
    void* array_args[]{type_of_type, &length};
    Object* array = nullptr;
    if (!runtime.Invoke(create_array, nullptr, array_args, &array) || array == nullptr) {
        error = Tr("trial.text-096", "Type array creation failed");
        return nullptr;
    }
    const auto* set_value = runtime.FindMethodBySignature(array_class, "SetValue", {"System.Object", "System.Int32"});
    auto* element_type = TypeObject(runtime, element);
    int32_t index = 0;
    void* set_args[]{element_type, &index};
    Object* exception = nullptr;
    if (set_value == nullptr || !InvokeDone(runtime, set_value, array, set_args, &exception)) {
        error = exception != nullptr ? ManagedText(runtime, exception) : Tr("trial.text-097", "Type array write failed");
        return nullptr;
    }
    auto* list_type_obj = TypeObject(runtime, list_def);
    void* make_args[]{array};
    Object* constructed = nullptr;
    if (!runtime.Invoke(make, list_type_obj, make_args, &constructed, &exception) || constructed == nullptr) {
        error = exception != nullptr ? ManagedText(runtime, exception) : Tr("trial.text-098", "MakeGenericType failed");
        return nullptr;
    }
    auto* activator = runtime.FindClassAnyImage("System", "Activator");
    const auto* create = runtime.FindMethodBySignature(activator, "CreateInstance", {"System.Type"});
    void* create_args[]{constructed};
    Object* list = nullptr;
    if (create == nullptr || !runtime.Invoke(create, nullptr, create_args, &list, &exception) || list == nullptr) {
        error = exception != nullptr ? ManagedText(runtime, exception) : Tr("trial.text-099", "List creation failed");
        return nullptr;
    }
    return list;
}

bool AddGene(Context& runtime, Object* list, const Gene& gene, Object* gene_template, std::string& error) {
    auto* info_class = runtime.FindClassAnyImage("Protocal.Cs", "NewGeneInfo");
    Object* info = gene_template != nullptr ? CloneObject(runtime, gene_template) : nullptr;
    if (info == nullptr) info = NewObject(runtime, info_class, error);
    if (info == nullptr) return false;
    auto* info_type = runtime.Functions().il2cpp_object_get_class(info);
    const auto* set_id = runtime.FindMethod(info_type, "SetGeneId", 1);
    const auto* set_level = runtime.FindMethod(info_type, "SetGeneLv", 1);
    const auto* set_pos = runtime.FindMethod(info_type, "SetPos", 1);
    uint32_t id = gene.id;
    uint32_t level = gene.level;
    uint32_t pos = gene.pos;
    void* id_args[]{&id};
    void* level_args[]{&level};
    void* pos_args[]{&pos};
    Object* exception = nullptr;
    if (set_id == nullptr || set_level == nullptr || set_pos == nullptr ||
        !InvokeDone(runtime, set_id, info, id_args, &exception) ||
        !InvokeDone(runtime, set_level, info, level_args, &exception) ||
        !InvokeDone(runtime, set_pos, info, pos_args, &exception)) {
        error = exception != nullptr ? ManagedText(runtime, exception) : Tr("trial.text-100", "Gene write failed");
        return false;
    }
    const auto* add = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(list), "Add", 1);
    void* add_args[]{info};
    if (add == nullptr || !InvokeDone(runtime, add, list, add_args, &exception)) {
        error = exception != nullptr ? ManagedText(runtime, exception) : Tr("trial.text-101", "Gene list Add failed");
        return false;
    }
    return true;
}

void SpawnNote(const std::string& text) {

    trial_kibo::FileOutput out(g_files, std::string(kOutDir) + "\\spawn_status.txt", std::ios::app | std::ios::binary);
    if (out) out << text << "\n" << std::flush;
}

struct SkillEntry {
    int32_t slot{};
    int32_t id{};
    int32_t level{1};
};

void CollectSpeciesSkills(Context& runtime, int32_t config_id, std::vector<SkillEntry>& out, bool verbose = true) {
    out.clear();
    Object* row = PetRow(runtime, config_id);
    Object* self = ValueThis(runtime, row);
    if (self == nullptr) return;
    const auto header = runtime.ArrayElementBase();
    if (header == 0) return;

    std::unordered_map<int32_t, bool> used_slots;
    auto push_unique = [&](int32_t slot, int32_t id, int32_t lv) {
        if (id <= 1000 || slot <= 0) return;
        if (used_slots.count(slot)) return;
        used_slots[slot] = true;
        out.push_back(SkillEntry{slot, id, lv > 0 ? lv : 1});
    };

    auto take_list = [&](const char* getter, int32_t base_slot, bool prefer_raw_slot) {
        const auto* method = MethodOf(runtime, row, getter, 0);
        Object* groups = nullptr;
        Object* exc = nullptr;
        if (method == nullptr || !runtime.Invoke(method, self, nullptr, &groups, &exc) || !PlausibleObject(groups)) return;
        int32_t count = 0;
        Object* items = nullptr;
        if (!ReadI32(runtime, groups, "_size", count) || count <= 0 || !ReadObject(runtime, groups, "_items", items) ||
            !PlausibleObject(items))
            return;
        const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(items)));
        int idx = 0;
        for (int32_t i = 0; i < limit; ++i) {
            Object* inner = nullptr;
            if (!ReadPointer(reinterpret_cast<std::uintptr_t>(items) + header + static_cast<std::size_t>(i) * sizeof(void*),
                             &inner) ||
                !PlausibleObject(inner))
                continue;
            int32_t size = 0;
            Object* numbers = nullptr;
            if (!ReadI32(runtime, inner, "_size", size) || size <= 0 || !ReadObject(runtime, inner, "_items", numbers) ||
                !PlausibleObject(numbers))
                continue;
            int32_t raw[8]{};
            const int32_t nraw = std::min(size, 8);
            for (int32_t n = 0; n < nraw; ++n) {
                ReadI32Raw(reinterpret_cast<std::uintptr_t>(numbers) + header + static_cast<std::size_t>(n) * 4, &raw[n]);
            }
            int32_t sid = 0;
            int32_t slv = 1;
            int32_t sslot = base_slot + idx;
            if (nraw >= 3 && raw[1] > 1000) {
                sid = raw[1];
                slv = raw[2] > 0 ? raw[2] : 1;
                if (prefer_raw_slot && raw[0] >= 100 && raw[0] < 1000) sslot = raw[0];
            } else {
                for (int32_t n = 0; n < nraw; ++n) {
                    if (raw[n] > sid) sid = raw[n];
                }
            }
            if (sid > 1000) {
                push_unique(sslot, sid, slv);
                ++idx;
            }
        }
    };

    // Unified slot mapping verified against TDPet.cs & live petItem.skills/skillSlotInfo:
    // col 64 signatureSkillList -> 206 (big icon 特技)
    // col 67 skillList          -> 1, 2 (普攻/技能)
    // col 65 blinkSkillList     -> 205 (闪现)
    // col 78 kiboSkillList      -> 101, 102, 103 (奇波对决技能)
    // col 69 rPropertyskillList -> 501, 502 (随机属性被动)
    take_list("GetSignatureSkillList", 206, false);
    take_list("GetSkillList", 1, false);
    take_list("GetBlinkSkillList", 205, true);
    take_list("GetKiBoSkillList", 101, false);
    take_list("GetRPropertySkillList", 501, false);

    // Dictionary<int,int> skill columns read cleanly via TDPetTable.GetVString(rowOffset, col):
    // col 71 breakSkillList        -> 601, 602, 604 (合击/破韧)
    // col 72 fixedSkillList        -> 504+
    // col 70 fPropertyskillList    -> 506+
    // col 79 bPropertyskillList    -> 507+
    std::string tbl_err;
    Object* table = TableInstance(runtime, "TDPetTable", tbl_err);
    int32_t row_offset = 0;
    if (PlausibleObject(table) && ReadI32(runtime, row, "rowOffset", row_offset) && row_offset > 0) {
        const auto* get_vstring = ClosedMethod(runtime, runtime.Functions().il2cpp_object_get_class(table), "GetVString", 2);
        auto read_vstring_dict = [&](int32_t col, int32_t default_slot) {
            if (get_vstring == nullptr) return;
            void* vargs[]{&row_offset, &col};
            Object* vs = nullptr;
            Object* exc = nullptr;
            if (!runtime.Invoke(get_vstring, table, vargs, &vs, &exc) || !PlausibleObject(vs)) return;
            Object* vs_this = ValueThis(runtime, vs);
            const auto* get_val = MethodOf(runtime, vs, "get_value", 0);
            Object* text_obj = nullptr;
            if (vs_this == nullptr || get_val == nullptr || !runtime.Invoke(get_val, vs_this, nullptr, &text_obj) ||
                !PlausibleObject(text_obj))
                return;
            const auto raw = ReadBoxedString(runtime, text_obj);
            if (raw.empty()) return;
            if (verbose) SpawnNote("skill-col" + std::to_string(col) + "=" + raw.substr(0, 80));
            std::string token;
            int idx = 0;
            auto flush = [&](const std::string& part) {
                const auto sep = part.find_first_of("#:=,");
                if (sep == std::string::npos || sep == 0) return;
                const int32_t a = std::atoi(part.c_str());
                const int32_t b = std::atoi(part.c_str() + sep + 1);
                int32_t sid = 0;
                int32_t slot = default_slot + idx;
                if (b > 1000) {
                    sid = b;
                    if (a >= 100 && a < 1000) slot = a;
                } else if (a > 1000) {
                    sid = a;
                    if (b >= 100 && b < 1000) slot = b;
                }
                if (sid > 1000) {
                    push_unique(slot, sid, 1);
                    ++idx;
                }
            };
            for (char ch : raw) {
                if (ch == '|' || ch == ';' || ch == '\n') {
                    if (!token.empty()) flush(token);
                    token.clear();
                } else if (ch != ' ') {
                    token.push_back(ch);
                }
            }
            if (!token.empty()) flush(token);
        };
        read_vstring_dict(71, 601);
        read_vstring_dict(72, 504);
        read_vstring_dict(70, 506);
        read_vstring_dict(79, 507);
    }
}

std::string AuditAllPetSkills(Context& runtime) {
    const auto pet_names = LoadNameTable("pet_names.txt");
    if (pet_names.by_id.empty()) return Tr("trial.text-102", "Skill audit skipped: pet_names.txt is missing");
    std::vector<std::pair<int32_t, std::string>> sorted(pet_names.by_id.begin(), pet_names.by_id.end());
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    trial_kibo::FileOutput out(g_files, std::string(kOutDir) + "\\pet_skills_audit.txt", std::ios::trunc | std::ios::binary);
    if (!out) return Tr("trial.text-103", "Cannot write pet_skills_audit.txt");
    out << "\xEF\xBB\xBF";
    out << Tr("trial.text-104", "id\tname\ttotal\tslot206(signature)\tslot1\tslot2\tslot601(combined)\tslot101(duel)\tstatus\n");
    int full4 = 0;
    int missing = 0;
    for (const auto& [id, name] : sorted) {
        std::vector<SkillEntry> sk;
        CollectSpeciesSkills(runtime, id, sk, false);
        int32_t s206 = 0, s1 = 0, s2 = 0, s601 = 0, s101 = 0;
        for (const auto& e : sk) {
            if (e.slot == 206) s206 = e.id;
            else if (e.slot == 1) s1 = e.id;
            else if (e.slot == 2) s2 = e.id;
            else if (e.slot == 601) s601 = e.id;
            else if (e.slot == 101) s101 = e.id;
        }
        std::string miss;
        if (s206 == 0) miss += Tr("trial.text-105", "Missing206 ");
        if (s1 == 0) miss += Tr("trial.text-106", "Missing1 ");
        if (s2 == 0) miss += Tr("trial.text-107", "Missing2 ");
        if (s601 == 0) miss += Tr("trial.text-108", "Missing601 ");
        if (miss.empty()) {
            ++full4;
            miss = "OK";
        } else {
            ++missing;
        }
        out << id << '\t' << name << '\t' << sk.size() << '\t' << s206 << '\t' << s1 << '\t' << s2 << '\t' << s601
            << '\t' << s101 << '\t' << miss << '\n';
    }
    return LocalizedStatus("status.skill-audit", "Audited {0} kibo: {1} complete, {2} with missing skills", {std::to_string(sorted.size()), std::to_string(full4), std::to_string(missing)});
}

void RegisterPetInCSharpPetDicOnly(Context& runtime, uint64_t guid, uint32_t config_id, const std::string& display_name,
                                   uint32_t level, uint32_t feature, uint32_t rank, uint32_t special,
                                   uint32_t attr_value, const std::vector<Gene>& genes) {
    std::string err;
    auto* store = PetStore(runtime, err);
    if (!PlausibleObject(store)) return;
    Object* all_dict = nullptr;
    ReadObject(runtime, store, "petDic", all_dict);
    if (!PlausibleObject(all_dict) || DictionaryContains(runtime, all_dict, guid)) return;

    // Borrow a real pet only for container class templates (NewLike creates fresh empty containers).
    Object* seed_pet = nullptr;
    {
        Object* owned = nullptr;
        ReadObject(runtime, store, "ownPetDic", owned);
        int32_t count = 0;
        Object* entries = nullptr;
        const auto header = runtime.ArrayElementBase();
        if (header != 0 && PlausibleObject(owned) && ReadI32(runtime, owned, "_count", count) && count > 0 &&
            ReadObject(runtime, owned, "_entries", entries) && PlausibleObject(entries)) {
            const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
            for (int32_t row = 0; row < limit; ++row) {
                const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
                int32_t hash = 0;
                Object* candidate = nullptr;
                if (ReadI32Raw(entry + g_layout.hash, &hash) && hash >= 0 && ReadPointer(entry + g_layout.wide_value, &candidate) && PlausibleObject(candidate)) {
                    seed_pet = candidate;
                    break;
                }
            }
        }
    }

    Object* pet = NewPetData(runtime, guid, err);
    if (!PlausibleObject(pet)) return;
    int32_t config_value = static_cast<int32_t>(config_id);
    int32_t level_value = static_cast<int32_t>(level);
    uint32_t base_lv_value = level;
    int32_t special_value = static_cast<int32_t>(special);
    uint64_t hero = 0;
    uint32_t box_id = 2001;
    uint32_t type_value = 0;
    uint32_t grade_value = 5000U + level * 50U;
    uint8_t has_server_attr = 1;
    WriteFieldRaw(runtime, pet, "guid", &guid);
    WriteFieldRaw(runtime, pet, "configId", &config_value);
    WriteFieldRaw(runtime, pet, "lv", &level_value);
    WriteFieldRaw(runtime, pet, "baseLv", &base_lv_value);
    WriteFieldRaw(runtime, pet, "feature", &feature);
    WriteFieldRaw(runtime, pet, "rank", &rank);
    WriteFieldRaw(runtime, pet, "special", &special_value);
    WriteFieldRaw(runtime, pet, "heroId", &hero);
    WriteFieldRaw(runtime, pet, "boxId", &box_id);
    WriteFieldRaw(runtime, pet, "type", &type_value);
    WriteFieldRaw(runtime, pet, "grade", &grade_value);
    WriteFieldRaw(runtime, pet, "hasServerAttr", &has_server_attr);
    if (!display_name.empty()) {
        Object* name_str = runtime.Functions().il2cpp_string_new(display_name.c_str());
        if (PlausibleObject(name_str)) WriteObjectField(runtime, pet, "petName", name_str);
    }
    Object* gene_list = nullptr;
    ReadObject(runtime, pet, "geneInfos", gene_list);
    if (PlausibleObject(gene_list)) {
        for (const auto& g : genes) AddOwnedGene(runtime, gene_list, g);
    }
    FillSpeciesCombat(runtime, seed_pet, pet, config_value, level, attr_value);
    // Insert into petDic only (never touch ownPetDic / petBoxDict) so server catch sync never collides.
    std::string pub_err;
    if (PublishPet(runtime, all_dict, guid, pet, pub_err)) {
        SpawnNote("cs-petDic=ok");
    } else {
        SpawnNote("cs-petDic-skip=" + pub_err);
    }
}

uint32_t StarSoulMaxNode(uint32_t stage) {
    static constexpr uint32_t kMaxNodes[7] = {1, 2, 3, 4, 5, 6, 1};
    return (stage >= 1 && stage <= 6) ? kMaxNodes[stage] : 1U;
}

uint32_t StarSoulSkillBonus(uint32_t stage, uint32_t node) {
    if (stage >= 6) return 5U;
    if (stage == 5) return 4U;
    if (stage == 4) return 3U;
    if (stage == 3) return 2U;
    if (stage == 2) return 1U;
    return (stage == 1 && node >= 2) ? 1U : 0U;
}

bool EnsureClonedPetInCSharpPetDic(Context& runtime, uint64_t guid, uint64_t seed_guid, uint32_t config_id,
                                   const std::string& display_name, uint32_t level, uint32_t feature, uint32_t rank,
                                   uint32_t special, uint32_t attr_value, const std::vector<Gene>& genes,
                                   std::function<void(const std::string&)> note, uint32_t favor_lv = 1,
                                   uint32_t color_mat_id = 0, uint32_t star_soul_stage = 1, uint32_t star_soul_node = 1,
                                   uint32_t wear_skin_id = 0) {
    std::string err;
    auto* store = PetStore(runtime, err);
    if (!PlausibleObject(store)) {
        note("cs-store=missing");
        return false;
    }
    Object* all_dict = nullptr;
    ReadObject(runtime, store, "petDic", all_dict);
    if (!PlausibleObject(all_dict)) {
        note("cs-petDic=missing");
        return false;
    }
    if (DictionaryContains(runtime, all_dict, guid)) {
        note("cs-petDic=already");
        return true;
    }

    // Pick a real seed pet guid from ownPetDic if seed_guid is 0.
    Object* seed_pet = seed_guid != 0 ? FindOwnedPetObject(runtime, seed_guid) : nullptr;
    if (!PlausibleObject(seed_pet)) {
        Object* owned = nullptr;
        ReadObject(runtime, store, "ownPetDic", owned);
        int32_t count = 0;
        Object* entries = nullptr;
        const auto header = runtime.ArrayElementBase();
        if (header != 0 && PlausibleObject(owned) && ReadI32(runtime, owned, "_count", count) && count > 0 &&
            ReadObject(runtime, owned, "_entries", entries) && PlausibleObject(entries)) {
            const auto limit = std::min(count, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(entries)));
            int32_t best_score = -1;
            int32_t best_lv = 0;
            uint64_t best_hero = 0;
            for (int32_t row = 0; row < limit; ++row) {
                const auto entry = reinterpret_cast<std::uintptr_t>(entries) + header + static_cast<std::size_t>(row) * g_layout.wide_size;
                int32_t hash = 0;
                uint64_t k = 0;
                Object* candidate = nullptr;
                if (ReadI32Raw(entry + g_layout.hash, &hash) && hash >= 0 && ReadU64Raw(entry + g_layout.key, &k) &&
                    ReadPointer(entry + g_layout.wide_value, &candidate) && PlausibleObject(candidate)) {
                    int32_t clv = 0;
                    uint64_t chero = 0;
                    int32_t cattr = 0;
                    ReadI32(runtime, candidate, "lv", clv);
                    ReadU64(runtime, candidate, "heroId", chero);
                    Object* cad = nullptr;
                    if (ReadObject(runtime, candidate, "attrDict", cad) && PlausibleObject(cad)) {
                        ReadI32(runtime, cad, "_count", cattr);
                    }
                    // Strongly prefer a real pet that has populated server attrDict (equipped pets) and highest level.
                    const int32_t score = (cattr > 0 ? 100000 : 0) + (chero != 0 ? 10000 : 0) + clv;
                    if (score > best_score) {
                        best_score = score;
                        best_lv = clv;
                        best_hero = chero;
                        seed_guid = k;
                        seed_pet = candidate;
                    }
                }
            }
            if (seed_guid != 0) {
                note("cs-seed-picked guid=" + std::to_string(seed_guid) + " lv=" + std::to_string(best_lv) +
                     " hero=" + std::to_string(best_hero) + " score=" + std::to_string(best_score));
            }
        }
    }
    if (seed_guid == 0 || !PlausibleObject(seed_pet)) {
        note("cs-seed=missing");
        return false;
    }

    // Use game's own PetStore.GetClonePet(ulong) (unique RVA 0x34EA3D0) so all internal
    // objects (attrInfoCollection, attrModuleInfo, comprehension, etc.) are properly initialized.
    auto* store_cls = runtime.Functions().il2cpp_object_get_class(store);
    const auto* get_clone = runtime.FindMethodBySignature(store_cls, "GetClonePet", {"System.UInt64"});
    Object* pet = nullptr;
    Object* exc = nullptr;
    if (get_clone != nullptr) {
        uint64_t arg = seed_guid;
        void* args[]{&arg};
        if (!runtime.Invoke(get_clone, store, args, &pet, &exc)) {
            note("cs-GetClonePet-err=" + (exc != nullptr ? ManagedText(runtime, exc) : "invoke-fail"));
            pet = nullptr;
        }
    }
    if (!PlausibleObject(pet) || pet == seed_pet) {
        note(std::string("cs-GetClonePet=") + (PlausibleObject(pet) ? "same-as-seed" : "null"));
        return false;
    }
    note("cs-GetClonePet=ok");

    int32_t config_value = static_cast<int32_t>(config_id);
    int32_t level_value = static_cast<int32_t>(level);
    uint32_t base_lv_value = level;
    int32_t special_value = static_cast<int32_t>(special);
    uint64_t hero = 0;
    uint32_t box_id = 2001;
    uint32_t type_value = 0;
    uint32_t grade_value = 5000U + level * 50U;
    uint32_t flv = (favor_lv >= 1 && favor_lv <= 10) ? favor_lv : 1U;
    uint32_t fval = FavorValForLevel(flv);
    WriteFieldRaw(runtime, pet, "guid", &guid);
    WriteFieldRaw(runtime, pet, "configId", &config_value);
    WriteFieldRaw(runtime, pet, "lv", &level_value);
    WriteFieldRaw(runtime, pet, "baseLv", &base_lv_value);
    WriteFieldRaw(runtime, pet, "feature", &feature);
    WriteFieldRaw(runtime, pet, "rank", &rank);
    WriteFieldRaw(runtime, pet, "special", &special_value);
    WriteFieldRaw(runtime, pet, "favorLv", &flv);
    WriteFieldRaw(runtime, pet, "favorVal", &fval);
    if (color_mat_id >= 1001 && color_mat_id <= 1015) {
        WriteFieldRaw(runtime, pet, "colorMatId", &color_mat_id);
    }
    if (wear_skin_id > 0) {
        WriteFieldRaw(runtime, pet, "wearSkinId", &wear_skin_id);
    }
    int32_t ss_stage = (star_soul_stage >= 1 && star_soul_stage <= 6) ? static_cast<int32_t>(star_soul_stage) : 1;
    const uint32_t ss_max = StarSoulMaxNode(static_cast<uint32_t>(ss_stage));
    int32_t ss_node = (star_soul_node >= 1 && star_soul_node <= ss_max) ? static_cast<int32_t>(star_soul_node) : 1;
    WriteFieldRaw(runtime, pet, "starSoulStage", &ss_stage);
    WriteFieldRaw(runtime, pet, "starSoulNode", &ss_node);
    WriteFieldRaw(runtime, pet, "heroId", &hero);
    WriteFieldRaw(runtime, pet, "boxId", &box_id);
    WriteFieldRaw(runtime, pet, "type", &type_value);
    WriteFieldRaw(runtime, pet, "grade", &grade_value);
    // Keep GetClonePet's own intact containers (attrDict/skills/attrInfoCollection/etc.) untouched first
    // to verify zero-crash world entity spawn; only update value fields.
    (void)display_name;
    (void)attr_value;
    (void)genes;

    std::string pub_err;
    if (PublishPet(runtime, all_dict, guid, pet, pub_err)) {
        note("cs-petDic=ok");
        return true;
    }
    note("cs-petDic-fail=" + pub_err);
    return false;
}

void SyncCSharpPetCombatAndAttrs(Context& runtime, uint64_t guid, uint32_t target_lv, const uint32_t dim_lv[6],
                                 const std::vector<SkillEntry>& skills, const std::vector<Gene>& genes,
                                 const std::string& log_file, uint32_t star_soul_stage = 1, uint32_t star_soul_node = 1,
                                 uint32_t wear_skin_id = 0, const uint32_t* talent_ids = nullptr,
                                 const std::string& custom_name = {}) {
    auto clamp_dim = [](uint32_t v) { return (v >= 1 && v <= 10) ? v : 6U; };
    const uint32_t d_hp = clamp_dim(dim_lv[0]);
    const uint32_t d_atk = clamp_dim(dim_lv[1]);
    const uint32_t d_def = clamp_dim(dim_lv[2]);
    const uint32_t d_brk = clamp_dim(dim_lv[3]);
    const uint32_t d_crt = clamp_dim(dim_lv[4]);
    const uint32_t d_spd = clamp_dim(dim_lv[5]);
    const uint32_t use_lv = target_lv > 0 ? target_lv : 60U;
    const uint32_t ss_stage = (star_soul_stage >= 1 && star_soul_stage <= 6) ? star_soul_stage : 1U;
    const uint32_t ss_max = StarSoulMaxNode(ss_stage);
    const uint32_t ss_node = (star_soul_node >= 1 && star_soul_node <= ss_max) ? star_soul_node : 1U;
    const uint32_t ss_sk_bonus = StarSoulSkillBonus(ss_stage, ss_node);

    std::ostringstream sbuf;
    sbuf << "{";
    for (size_t i = 0; i < skills.size(); ++i) {
        if (i != 0) sbuf << ",";
        sbuf << "{id=" << skills[i].id << ",lv=" << skills[i].level << ",slot=" << skills[i].slot << "}";
    }
    sbuf << "}";

    std::ostringstream gbuf;
    gbuf << "{";
    const size_t max_g = std::min<size_t>(genes.size(), 4);
    for (size_t i = 0; i < max_g; ++i) {
        if (i != 0) gbuf << ",";
        const uint32_t pos = (genes[i].pos >= 1 && genes[i].pos <= 4) ? genes[i].pos : static_cast<uint32_t>(i + 1);
        gbuf << "{id=" << genes[i].id << ",lv=" << genes[i].level << ",pos=" << pos << "}";
    }
    gbuf << "}";

    std::ostringstream lua;
    lua << LuaLogPreamble(log_file)
        << "local ok,err=pcall(function()\n"
        << "  local guid=" << guid << "\n"
        << "  local targetLv=" << use_lv << "\n"
        << "  local csPet = L_PetStore and L_PetStore.getCsPetData and L_PetStore:getCsPetData(guid) or nil\n"
        << "  if not csPet then note(\"cs-sync=no-pet\") return end\n"
        << "  pcall(function() csPet.lv = targetLv; csPet.baseLv = targetLv; csPet.starSoulStage = " << ss_stage
        << "; csPet.starSoulNode = " << ss_node << "; csPet.wearSkinId = " << wear_skin_id << " end)\n"
        << (custom_name.empty() ? "" : ("  pcall(function() csPet.petName = \"" + LuaEscape(custom_name) + "\" end)\n"))
        << "  if csPet.talentIds then\n"
        << "    pcall(function()\n"
        << "      csPet.talentIds:Clear()\n"
        << ((talent_ids && talent_ids[0] > 0) ? ("      csPet.talentIds:Add(" + std::to_string(talent_ids[0]) + ")\n") : "")
        << ((talent_ids && talent_ids[1] > 0) ? ("      csPet.talentIds:Add(" + std::to_string(talent_ids[1]) + ")\n") : "")
        << ((talent_ids && talent_ids[2] > 0) ? ("      csPet.talentIds:Add(" + std::to_string(talent_ids[2]) + ")\n") : "")
        << "    end)\n"
        << "  end\n"
        << "  if csPet.comprehension then\n"
        << "    local dimMap = {[5]={lv=" << d_hp << ",v=" << (70U + d_hp * 10U) << "}, [1]={lv=" << d_atk << ",v=" << (70U + d_atk * 10U) << "}, [3]={lv=" << d_def << ",v=" << (70U + d_def * 10U) << "}, [230]={lv=" << d_brk << ",v=" << (70U + d_brk * 10U) << "}, [7]={lv=" << d_crt << ",v=" << (160U + d_crt * 10U) << "}, [229]={lv=" << d_spd << ",v=" << (70U + d_spd * 10U) << "}}\n"
        << "    pcall(function()\n"
        << "      for i = 0, csPet.comprehension.Count - 1 do\n"
        << "        local c = csPet.comprehension[i]\n"
        << "        local dm = c and dimMap[c.attrId] or nil\n"
        << "        if dm then c.level = dm.lv; c.initLevel = dm.lv; c.value = dm.v end\n"
        << "      end\n"
        << "    end)\n"
        << "  end\n"
        << "  -- 1. Sync up to 4 genes onto csPet.geneInfos for PetGeneAttrProvider\n"
        << "  local genes = " << gbuf.str() << "\n"
        << "  local clsGene = CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.UI and CS.Lens.Gameplay.UI.CNewGeneInfo\n"
        << "  if csPet.geneInfos and clsGene then\n"
        << "    pcall(function() csPet.geneInfos:Clear() end)\n"
        << "    for _, g in ipairs(genes) do\n"
        << "      pcall(function()\n"
        << "        local cg = clsGene()\n"
        << "        cg.pos = g.pos; cg.geneId = g.id; cg.geneLv = g.lv\n"
        << "        csPet.geneInfos:Add(cg)\n"
        << "      end)\n"
        << "    end\n"
        << "  end\n"
        << "  -- 2. Compute 1:1 official attributes using game's own PetBaseAttrProvider + PetCatalogAttrProvider + PetStarSoulAttrProvider + PetGeneAttrProvider!\n"
        << "  local uiNs = CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.UI\n"
        << "  local officialCount = 0\n"
        << "  if uiNs and uiNs.PetAttrCalcContext and uiNs.PetAttrContributions and uiNs.PetBaseAttrProvider then\n"
        << "    local cok, cerr = pcall(function()\n"
        << "      local ctx = uiNs.PetAttrCalcContext.Create(csPet)\n"
        << "      ctx.lv = targetLv\n"
        << "      ctx.configId = csPet.configId\n"
        << "      ctx.isKiboArena = false\n"
        << "      ctx:SetComprehensionFactorOverride(5, " << ((70U + d_hp * 10U) / 100.0) << ")\n"
        << "      ctx:SetComprehensionFactorOverride(1, " << ((70U + d_atk * 10U) / 100.0) << ")\n"
        << "      ctx:SetComprehensionFactorOverride(3, " << ((70U + d_def * 10U) / 100.0) << ")\n"
        << "      ctx:SetComprehensionFactorOverride(230, " << ((70U + d_brk * 10U) / 100.0) << ")\n"
        << "      ctx:SetComprehensionFactorOverride(7, " << ((160U + d_crt * 10U) / 100.0) << ")\n"
        << "      ctx:SetComprehensionFactorOverride(229, " << ((70U + d_spd * 10U) / 100.0) << ")\n"
        << "      local ngContrib = uiNs.PetAttrContributions()\n"
        << "      local gaContrib = uiNs.PetAttrContributions()\n"
        << "      local totContrib = uiNs.PetAttrContributions()\n"
        << "      -- Seed all non-6-dim official base attributes (~87 entries, incl. critDmg=8, speed=35, element/energy attrs)\n"
        << "      -- from TDTemplateValueTable.GetPetConfigAtt(configId, targetLv, false) before running the 4 providers!\n"
        << "      local seededBase = 0\n"
        << "      local tblNs = CS and CS.Azur and CS.Azur.Gameplay and CS.Azur.Gameplay.Table\n"
        << "      if tblNs and tblNs.TDTemplateValueTable and tblNs.TDTemplateValueTable.GetPetConfigAtt then\n"
        << "        local fok, fullBase = pcall(function() return tblNs.TDTemplateValueTable.GetPetConfigAtt(csPet.configId, targetLv, false) end)\n"
        << "        if fok and fullBase then\n"
        << "          local sixDim = {[1]=true, [3]=true, [5]=true, [7]=true, [229]=true, [230]=true}\n"
        << "          local e = fullBase:GetEnumerator()\n"
        << "          while e:MoveNext() do\n"
        << "            local kv = e.Current\n"
        << "            if not sixDim[kv.Key] then\n"
        << "              pcall(function() ngContrib:AddBase(kv.Key, kv.Value); totContrib:AddBase(kv.Key, kv.Value) end)\n"
        << "              seededBase = seededBase + 1\n"
        << "            end\n"
        << "          end\n"
        << "        end\n"
        << "      end\n"
        << "      local pBase = uiNs.PetBaseAttrProvider()\n"
        << "      pBase:Calculate(ctx, ngContrib.Attrs, ngContrib)\n"
        << "      pBase:Calculate(ctx, totContrib.Attrs, totContrib)\n"
        << "      if uiNs.PetCatalogAttrProvider then\n"
        << "        local pCat = uiNs.PetCatalogAttrProvider()\n"
        << "        pcall(function() pCat:Calculate(ctx, ngContrib.Attrs, ngContrib) end)\n"
        << "        pcall(function() pCat:Calculate(ctx, totContrib.Attrs, totContrib) end)\n"
        << "      end\n"
        << "      if uiNs.PetStarSoulAttrProvider then\n"
        << "        local pSoul = uiNs.PetStarSoulAttrProvider()\n"
        << "        pcall(function() pSoul:Calculate(ctx, ngContrib.Attrs, ngContrib) end)\n"
        << "        pcall(function() pSoul:Calculate(ctx, totContrib.Attrs, totContrib) end)\n"
        << "      end\n"
        << "      if uiNs.PetGeneAttrProvider then\n"
        << "        local pGene = uiNs.PetGeneAttrProvider()\n"
        << "        pcall(function() pGene:Calculate(ctx, gaContrib.Attrs, gaContrib) end)\n"
        << "        pcall(function() pGene:Calculate(ctx, totContrib.Attrs, totContrib) end)\n"
        << "      end\n"
        << "      local function copyRaw(src, dst)\n"
        << "        if not src or not dst then return 0 end\n"
        << "        local n = 0\n"
        << "        pcall(function() dst:Clear() end)\n"
        << "        local e = src:GetEnumerator()\n"
        << "        while e:MoveNext() do\n"
        << "          local kv = e.Current\n"
        << "          pcall(function() dst[kv.Key] = kv.Value end)\n"
        << "          n = n + 1\n"
        << "        end\n"
        << "        return n\n"
        << "      end\n"
        << "      if totContrib.Attrs and totContrib.Attrs.Count > 0 then\n"
        << "        local nTot = copyRaw(totContrib.Attrs, csPet.attrDict)\n"
        << "        local nNg = copyRaw(ngContrib.Attrs, csPet.nonGeneAttrDict)\n"
        << "        local nGa = copyRaw(gaContrib.Attrs, csPet.geneAttrDict)\n"
        << "        local nLa = 0\n"
        << "        if csPet.localAttrDict then\n"
        << "          nLa = copyRaw(totContrib.Attrs, csPet.localAttrDict)\n"
        << "        else\n"
        << "          local laOk = pcall(function() csPet.localAttrDict = totContrib.Attrs end)\n"
        << "          if laOk and csPet.localAttrDict then nLa = csPet.localAttrDict.Count end\n"
        << "        end\n"
        << "        if csPet.attrInfoCollection and csPet.attrDict then\n"
        << "          pcall(function() csPet.attrInfoCollection:SetAttrInfoes(csPet.attrDict) end)\n"
        << "        end\n"
        << "        pcall(function() csPet.hasServerAttr = true; csPet.attrDirty = false end)\n"
        << "        officialCount = nTot\n"
        << "        local atkV = csPet.attrDict:ContainsKey(1) and csPet.attrDict[1].baseValue or -1\n"
        << "        local hpV = csPet.attrDict:ContainsKey(5) and csPet.attrDict[5].baseValue or -1\n"
        << "        local cdV = csPet.attrDict:ContainsKey(8) and csPet.attrDict[8].baseValue or -1\n"
        << "        note(string.format(\"cs-official-attrs seeded=%d tot=%d ng=%d ga=%d la=%d atk=%.1f hp=%.1f critDmg=%.0f\", seededBase, nTot, nNg, nGa, nLa, atkV, hpV, cdV))\n"
        << "      end\n"
        << "    end)\n"
        << "    if not cok then note(\"cs-official-err=\"..tostring(cerr)) end\n"
        << "  end\n"
        << "  -- Fallback to real pet donor only if official table had no entry for this configId\n"
        << "  if officialCount == 0 and csPet.attrDict and csPet.attrDict.Count == 0 and L_PetStore and L_PetStore.data and L_PetStore.data.petList then\n"
        << "    local tg = rawget(_G, \"__trialKiboGuids\") or {}\n"
        << "    local bestDonor = nil\n"
        << "    local bestLv = -1\n"
        << "    for g, _ in pairs(L_PetStore.data.petList) do\n"
        << "      if not tg[g] and g ~= guid then\n"
        << "        local dok, d = pcall(function() return L_PetStore:getCsPetData(g) end)\n"
        << "        if dok and d and d.attrDict and d.attrDict.Count > 0 and (d.lv or 0) > bestLv then\n"
        << "          bestLv = d.lv or 0; bestDonor = d\n"
        << "        end\n"
        << "      end\n"
        << "    end\n"
        << "    if bestDonor then\n"
        << "      local e = bestDonor.attrDict:GetEnumerator()\n"
        << "      while e:MoveNext() do pcall(function() csPet.attrDict[e.Current.Key] = e.Current.Value end) end\n"
        << "      if csPet.attrInfoCollection then pcall(function() csPet.attrInfoCollection:SetAttrInfoes(csPet.attrDict) end) end\n"
        << "      pcall(function() csPet.hasServerAttr = true; csPet.attrDirty = false end)\n"
        << "      note(\"cs-fallback-donor-lv=\"..tostring(bestLv))\n"
        << "    end\n"
        << "  end\n"
        << "  -- Populate csPet.inherentSkills (read by GetInjectPetData 0x44C86C0 -> PetEntity SkillProperty!),\n"
        << "  -- csPet.petSlotInfo, and csPet.skillDic with valid skillSlot + skillId + level.\n"
        << "  -- NEVER clear/recreate pooled Protocal.Cs.PetSkillInfo in csPet.skills (breaks RecreateFormationEntity).\n"
        << "  local clsInjectSkill = CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.BigWorld and CS.Lens.Gameplay.Modules.BigWorld.InjectData and CS.Lens.Gameplay.Modules.BigWorld.InjectData.SkillInfo\n"
        << "  local skills = " << sbuf.str() << "\n"
        << "  local ssBonus = " << ss_sk_bonus << "\n"
        << "  if #skills > 0 and clsInjectSkill then\n"
        << "    local skOk = 0\n"
        << "    local sk206 = 0\n"
        << "    local sk601 = 0\n"
        << "    if csPet.inherentSkills then pcall(function() csPet.inherentSkills:Clear() end) end\n"
        << "    if csPet.petSlotInfo then pcall(function() csPet.petSlotInfo:Clear() end) end\n"
        << "    for _, sk in ipairs(skills) do\n"
        << "      local baseLv = sk.lv > 0 and sk.lv or 1\n"
        << "      local lv = baseLv\n"
        << "      if sk.slot == 1 or sk.slot == 2 or sk.slot == 206 or sk.slot == 601 then lv = baseLv + ssBonus end\n"
        << "      local isCombat = (sk.slot == 1 or sk.slot == 2 or sk.slot == 205 or sk.slot == 206 or (sk.slot >= 501 and sk.slot <= 508) or sk.slot == 601 or sk.slot == 602 or sk.slot == 604)\n"
        << "      if isCombat then\n"
        << "        pcall(function()\n"
        << "          local si = clsInjectSkill()\n"
        << "          si.skillId = sk.id; si.level = lv; si.skillSlot = sk.slot; si.type = 0\n"
        << "          if csPet.inherentSkills then csPet.inherentSkills[sk.id] = si end\n"
        << "          if csPet.petSlotInfo then csPet.petSlotInfo[sk.slot] = si end\n"
        << "          if csPet.skillDic then csPet.skillDic[sk.id] = lv end\n"
        << "          if sk.slot == 206 then sk206 = sk.id end\n"
        << "          if sk.slot == 601 then sk601 = sk.id end\n"
        << "          skOk = skOk + 1\n"
        << "        end)\n"
        << "      end\n"
        << "    end\n"
        << "    note(string.format(\"cs-inherent-slots-set=%d has206=%d has601=%d starSoul=%d-%d\", skOk, sk206, sk601, " << ss_stage << ", " << ss_node << "))\n"
        << "  end\n"
        << "  if L_PetStore and L_PetStore.call and L_PetStore.event then\n"
        << "    pcall(function() L_PetStore:call(L_PetStore.event.refreshPet, guid) end)\n"
        << "    pcall(function() L_PetStore:call(L_PetStore.event.refreshPetBox) end)\n"
        << "  end\n"
        << "end)\n"
        << "if not ok then note(\"cs-sync-err=\"..tostring(err)) end\n"
        << "if f then f:close() end\n";

    std::string ignored;
    RunLuaString(runtime, lua.str(), ignored);

    // Register PetSkillFailInfo{ alwaysSuccess = true } in PetManager.m_petSkillFailDic[guid]
    // so PetManager.GetCurPetSkillEnable(guid) (RVA 0x4517E20) returns true locally without
    // calling TryReqPetSkillFailVec to the server for our local trial GUID!
    auto* play_cls = runtime.FindClassAnyImage("Azur.Gameplay.Core.Play", "AzurPlay");
    auto* plays = play_cls != nullptr ? StaticObject(runtime, play_cls, "m_AzurPlaysDict") : nullptr;
    Object* pet_mgr = DictionaryValueByClass(runtime, plays, "PetManager");
    Object* fail_dic = nullptr;
    if (PlausibleObject(pet_mgr) && ReadObject(runtime, pet_mgr, "m_petSkillFailDic", fail_dic) && PlausibleObject(fail_dic)) {
        Il2CppClass* info_cls = runtime.FindClassAnyImage("Azur.Gameplay.PlayerModule", "PetManager/PetSkillFailInfo");
        if (info_cls == nullptr) info_cls = runtime.FindClassAnyImage("Azur.Gameplay.PlayerModule", "PetSkillFailInfo");
        if (info_cls == nullptr) info_cls = runtime.FindClassAnyImage("", "PetSkillFailInfo");
        if (info_cls == nullptr) {
            int32_t fcnt = 0;
            Object* fentries = nullptr;
            const auto fhdr = runtime.ArrayElementBase();
            if (fhdr != 0 && ReadI32(runtime, fail_dic, "_count", fcnt) && fcnt > 0 &&
                ReadObject(runtime, fail_dic, "_entries", fentries) && PlausibleObject(fentries)) {
                const auto flim = std::min(fcnt, static_cast<int32_t>(runtime.Functions().il2cpp_array_length(fentries)));
                for (int32_t r = 0; r < flim; ++r) {
                    const auto ent = reinterpret_cast<std::uintptr_t>(fentries) + fhdr + static_cast<std::size_t>(r) * g_layout.wide_size;
                    int32_t h = 0;
                    Object* v = nullptr;
                    if (ReadI32Raw(ent + g_layout.hash, &h) && h >= 0 && ReadPointer(ent + g_layout.wide_value, &v) && PlausibleObject(v)) {
                        info_cls = runtime.Functions().il2cpp_object_get_class(v);
                        break;
                    }
                }
            }
        }
        bool q_ok = false;
        if (info_cls != nullptr) {
            std::string nerr;
            if (Object* info = NewObject(runtime, info_cls, nerr); PlausibleObject(info)) {
                uint8_t always_ok = 1;
                WriteFieldRaw(runtime, info, "alwaysSuccess", &always_ok);
                auto* dic_cls = runtime.Functions().il2cpp_object_get_class(fail_dic);
                const auto* set_item = runtime.FindMethod(dic_cls, "set_Item", 2);
                if (set_item != nullptr) {
                    uint64_t key = guid;
                    void* sargs[]{&key, info};
                    Object* exc = nullptr;
                    q_ok = InvokeDone(runtime, set_item, fail_dic, sargs, &exc);
                }
            }
        }
        trial_kibo::FileOutput app(g_files, log_file, std::ios::app | std::ios::binary);
        if (app) app << "q-skill-enable=" << (q_ok ? "y" : (info_cls == nullptr ? "no-cls" : "n")) << "\n";
    }
}

std::vector<std::string> EquipTrialPetToCurrentHero(Context& runtime, const Job& job, uint64_t guid) {

    const std::string log_path = std::string(kOutDir) + "\\equip_status.txt";
    { trial_kibo::FileOutput reset(g_files, log_path, std::ios::trunc); }
    auto note = [&](const std::string& s) {
        trial_kibo::FileOutput app(g_files, log_path, std::ios::app | std::ios::binary);
        if (app) app << s << "\n" << std::flush;
    };
    if (guid == 0) guid = ReadLoggedGuid();
    if (guid == 0) return {Tr("trial.text-113", "Generate a trial kibo first")};
    note("equip-start guid=" + std::to_string(guid));

    // Safety: avoid calling RefreshFormation/RecreateFormationEntity while riding a mount (can corrupt rider state).
    {
        auto* play_cls = runtime.FindClassAnyImage("Azur.Gameplay.Core.Play", "AzurPlay");
        auto* plays = play_cls != nullptr ? StaticObject(runtime, play_cls, "m_AzurPlaysDict") : nullptr;
        Object* mount_mgr = DictionaryValueByClass(runtime, plays, "MountManager");
        if (PlausibleObject(mount_mgr)) {
            auto* mm_cls = runtime.Functions().il2cpp_object_get_class(mount_mgr);
            if (const auto* fn = runtime.FindMethod(mm_cls, "IsRidingAnyMount", 0)) {
                Object* boxed = nullptr;
                if (runtime.Invoke(fn, mount_mgr, nullptr, &boxed) && boxed != nullptr) {
                    if (const auto* flag = static_cast<const uint8_t*>(runtime.Functions().il2cpp_object_unbox(boxed));
                        flag != nullptr && *flag != 0) {
                        return {Tr("trial.text-114", "Dismount with the plugin before equipping a kibo")};
                    }
                }
            }
        }
    }

    // Step 1: Clone a complete real C# PetData via PetStore.GetClonePet and register into petDic.
    const auto pet_names = LoadNameTable("pet_names.txt");
    const auto feature_names = LoadNameTable("pet_feature.txt");
    std::string err;
    int32_t species_id = static_cast<int32_t>((guid >> 32) & 0x00FFFFFFULL);
    if (job.species[0] != '\0') {
        int32_t resolved = 0;
        if (ResolveNamedId(pet_names, job.species, resolved, err, Tr("trial.text-115", "Kibo")) && resolved > 0) species_id = resolved;
    }
    std::string display_name;
    if (const auto it = pet_names.by_id.find(species_id); it != pet_names.by_id.end()) display_name = it->second;
    int32_t feature_id = 3;
    if (job.write_feature != 0 && job.feature[0] != '\0') {
        int32_t rf = 0;
        if (ResolveNamedId(feature_names, job.feature, rf, err, Tr("trial.text-116", "Feature")) && rf > 0) feature_id = rf;
    }
    const uint32_t use_lv = job.level > 0 ? job.level : 10U;
    const uint32_t special = job.write_special != 0 ? EncodeSpecial(job.color, job.flash, job.colorful) : 0U;
    const uint32_t use_cmat = (special == 4 || special == 5) && job.star_color_id >= 1001 && job.star_color_id <= 1015 ? job.star_color_id : 0U;
    const auto dna_names = LoadNameTable("pet_dna.txt");
    std::vector<Gene> equip_genes;
    if (job.write_genes != 0) {
        std::string gerr;
        ParseGenes(job.genes, dna_names, equip_genes, gerr);
    }
    if (!EnsureClonedPetInCSharpPetDic(runtime, guid, 0, static_cast<uint32_t>(species_id), display_name, use_lv,
                                       static_cast<uint32_t>(feature_id), job.rank, special, job.attr_value, equip_genes,
                                       note, job.favor_lv, use_cmat, job.star_soul_stage, job.star_soul_node, job.wear_skin_id)) {
        return {Tr("trial.text-117", "Full C# PetData clone failed; formation retained. See out\\equip_status.txt")};
    }
    std::vector<SkillEntry> equip_skills;
    if (species_id > 0) CollectSpeciesSkills(runtime, species_id, equip_skills);
    SyncCSharpPetCombatAndAttrs(runtime, guid, use_lv, job.dim_lv, equip_skills, equip_genes, log_path,
                                job.star_soul_stage, job.star_soul_node, job.wear_skin_id, job.talent_ids,
                                job.custom_name);

    // Step 2: Resolve FormationManager & bind petId on MyPlayerData.heroData.GetHero(heroGuid).
    auto* world_cls = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
    Object* fm = world_cls != nullptr ? StaticObject(runtime, world_cls, "<formationMgr>k__BackingField") : nullptr;
    Object* pm = world_cls != nullptr ? StaticObject(runtime, world_cls, "<playerMgr>k__BackingField") : nullptr;
    note(std::string("world fm=") + (PlausibleObject(fm) ? "y" : "n") + " pm=" + (PlausibleObject(pm) ? "y" : "n"));
    if (!PlausibleObject(fm)) return {Tr("trial.text-118", "FormationManager not found. Enter the game world")};

    std::ostringstream lua;
    lua << LuaLogPreamble(OutDir() + "\\equip_status.txt")
        << "local ok,err=pcall(function()\n"
        << "  local guid=" << guid << "\n"
        << "  local csWorld=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld\n"
        << "  local csPm=csWorld and csWorld.playerMgr or nil\n"
        << "  local csFm=csWorld and csWorld.formationMgr or nil\n"
        << "  local mp=csPm and csPm.myPlayerData or nil\n"
        << "  note(\"myPlayerData=\"..(mp and \"y\" or \"n\")..\" csFm=\"..(csFm and \"y\" or \"n\"))\n"
        << "  local heroGuid=0\n"
        << "  local slotIdx=-1\n"
        << "  local curForm=nil\n"
        << "  local wantSlot=" << job.equip_slot << "\n"
        << "  if csFm then\n"
        << "    local ftOk, fType = pcall(function() return csFm:GetCurFormationType() end)\n"
        << "    if not ftOk or not fType then fType = 1 end\n"
        << "    local fOk, form = pcall(function() return csFm:GetFormation(fType) end)\n"
        << "    if fOk and form then\n"
        << "      curForm = form\n"
        << "      local pCnt = form.posData and form.posData.Count or 0\n"
        << "      local petCnt = form.petData and form.petData.Count or 0\n"
        << "      note(\"form type=\"..tostring(fType)..\" posCnt=\"..tostring(pCnt)..\" petCnt=\"..tostring(petCnt))\n"
        << "      if wantSlot >= 1 and wantSlot <= pCnt then\n"
        << "        local h = form.posData[wantSlot - 1]\n"
        << "        if h and h > 0 then heroGuid = h; slotIdx = wantSlot - 1; note(\"slot-heroGuid=\"..tostring(heroGuid)..\" slotIdx=\"..tostring(slotIdx)) end\n"
        << "      end\n"
        << "    end\n"
        << "  end\n"
        << "  if heroGuid==0 and mp and mp.GetFormationHero then\n"
        << "    local fhOk, fh = pcall(function() return mp:GetFormationHero() end)\n"
        << "    if fhOk and fh and fh.createData and fh.createData.heroGuid and fh.createData.heroGuid > 0 then\n"
        << "      heroGuid = fh.createData.heroGuid\n"
        << "      note(\"active-formation-heroGuid=\"..tostring(heroGuid)..\" heroCfg=\"..tostring(fh.createData.heroConfigId))\n"
        << "    end\n"
        << "  end\n"
        << "  if heroGuid > 0 and slotIdx < 0 and curForm and curForm.posData then\n"
        << "    for i = 0, curForm.posData.Count - 1 do\n"
        << "      if curForm.posData[i] == heroGuid then slotIdx = i; break end\n"
        << "    end\n"
        << "  end\n"
        << "  note(\"final-heroGuid=\"..tostring(heroGuid)..\" slotIdx=\"..tostring(slotIdx))\n"
        << "  if heroGuid==0 or not mp or not mp.heroData then note(\"FAIL no-hero-or-mp\") return end\n"
        << "  if curForm and curForm.petData and slotIdx >= 0 then\n"
        << "    while curForm.petData.Count <= slotIdx do curForm.petData:Add(0) end\n"
        << "    local oldPet = curForm.petData[slotIdx]\n"
        << "    local setOk, setErr = pcall(function() curForm.petData[slotIdx] = guid end)\n"
        << "    note(\"form-petData[\" .. tostring(slotIdx) .. \"] old=\" .. tostring(oldPet) .. \" set=\" .. (setOk and tostring(curForm.petData[slotIdx]) or tostring(setErr)))\n"
        << "  end\n"
        << "  local csHero=mp.heroData:GetHero(heroGuid)\n"
        << "  if csHero then\n"
        << "    note(\"csHero-before petId=\"..tostring(csHero.petId)..\" trailPetId=\"..tostring(csHero.trailPetId))\n"
        << "    if rawget(_G, \"__trialKiboBackup\") == nil then rawset(_G, \"__trialKiboBackup\", {}) end\n"
        << "    local bakTbl = rawget(_G, \"__trialKiboBackup\")\n"
        << "    if bakTbl[heroGuid] == nil then bakTbl[heroGuid] = {petId=csHero.petId, trailPetId=csHero.trailPetId} end\n"
        << "    csHero.petId=guid\n"
        << "    note(\"csHero-after petId=\"..tostring(csHero.petId))\n"
        << "  else\n"
        << "    note(\"csHero=missing\")\n"
        << "  end\n"
        << "  if L_HeroStore and L_HeroStore.getHero then\n"
        << "    local lok, lh = pcall(function() return L_HeroStore:getHero(heroGuid) end)\n"
        << "    if lok and lh ~= nil then\n"
        << "      pcall(function() lh.pet_id = guid end)\n"
        << "      pcall(function() lh.petId = guid end)\n"
        << "      note(\"luaHero-set=\"..type(lh))\n"
        << "    end\n"
        << "  end\n"
        << "  if L_PetStore and L_PetStore.data and L_PetStore.data.petList and L_PetStore.data.petList[guid] then\n"
        << "    L_PetStore.data.petList[guid].hero_id=heroGuid\n"
        << "  end\n"
        << "  if L_PetStore and L_PetStore.getCsPetData then\n"
        << "    local cok, csPet = pcall(function() return L_PetStore:getCsPetData(guid) end)\n"
        << "    if cok and csPet then\n"
        << "      pcall(function() csPet.heroId = heroGuid end)\n"
        << "      note(\"csPet-heroId=ok\")\n"
        << "    end\n"
        << "  end\n"
        << "  if L_HeroStore and L_HeroStore.call and L_HeroStore.event then\n"
        << "    if L_HeroStore.event.heroSync then pcall(function() L_HeroStore:call(L_HeroStore.event.heroSync, heroGuid) end) end\n"
        << "    if L_HeroStore.event.refreshHero then pcall(function() L_HeroStore:call(L_HeroStore.event.refreshHero, heroGuid) end) end\n"
        << "  end\n"
        << "  if L_FormationStore and L_FormationStore.call and L_FormationStore.event then\n"
        << "    for evName, evId in pairs(L_FormationStore.event) do\n"
        << "      if type(evName)==\"string\" and (evName:find(\"Pet\") or evName:find(\"pet\") or evName:find(\"Refresh\") or evName:find(\"Update\")) then\n"
        << "        pcall(function() L_FormationStore:call(evId) end)\n"
        << "      end\n"
        << "    end\n"
        << "  end\n"
        << "  if L_PetStore and L_PetStore.call and L_PetStore.event then\n"
        << "    pcall(function() L_PetStore:call(L_PetStore.event.refreshPetCombindHero, guid) end)\n"
        << "    pcall(function() L_PetStore:call(L_PetStore.event.refreshPet, guid) end)\n"
        << "  end\n"
        << "  -- Rebuild world pet entity via PlayerUnitAdapter.RefreshFormation(nil, true) (unique RVA 0x45466E0)\n"
        << "  local adapter = csPm and csPm.myPlayerUnitAdapter or nil\n"
        << "  note(\"adapter=\"..(adapter and \"y\" or \"n\"))\n"
        << "  if adapter then\n"
        << "    local fh = (slotIdx >= 0 and mp.GetFormationHero) and mp:GetFormationHero(slotIdx) or mp:GetFormationHero()\n"
        << "    if fh and fh.createData then\n"
        << "      note(\"fh-before petGuid=\"..tostring(fh.createData.petGuid)..\" petCfg=\"..tostring(fh.createData.petConfigId)..\" petEnt=\"..tostring(fh.petEntityId))\n"
        << "      fh.createData.petGuid = guid\n"
        << "      fh.createData.petConfigId = " << species_id << "\n"
        << "    end\n"
        << "    local rfOk, rfErr = pcall(function() adapter:RefreshFormation(nil, true) end)\n"
        << "    note(\"adapter-RefreshFormation=\"..(rfOk and \"y\" or tostring(rfErr)))\n"
        << "    local reOk, reErr = pcall(function() adapter:RecreateFormationEntity(heroGuid, guid, nil) end)\n"
        << "    note(\"adapter-RecreateFormationEntity=\"..(reOk and \"y\" or tostring(reErr)))\n"
        << "  end\n"
        << "end)\n"
        << "if not ok then note(\"lua-equip-err=\"..tostring(err)) end\n"
        << "if f then f:close() end\n";

    std::string lua_err;
    if (!RunLuaString(runtime, lua.str(), lua_err)) {
        note("lua-dostring-fail=" + lua_err);
        return {Tr("trial.text-119", "Lua equip failed: ") + lua_err};
    }

    // Step 3: Trigger C# FormationManager.RefreshMyPlayerFormationData() & TempDispatchSwitchToFormation(true)
    auto* fm_cls = runtime.Functions().il2cpp_object_get_class(fm);
    const auto* refresh_fm = runtime.FindMethod(fm_cls, "RefreshMyPlayerFormationData", 0);
    const auto* dispatch_fm = runtime.FindMethod(fm_cls, "TempDispatchSwitchToFormation", 1);
    if (refresh_fm != nullptr) {
        Object* exc = nullptr;
        const bool ok = InvokeDone(runtime, refresh_fm, fm, nullptr, &exc);
        note(std::string("fm-RefreshMyPlayerFormationData=") + (ok ? "y" : "n") +
             (exc != nullptr ? " " + ManagedText(runtime, exc) : ""));
    }
    if (dispatch_fm != nullptr) {
        bool flag = true;
        void* dargs[]{&flag};
        Object* exc = nullptr;
        const bool ok = InvokeDone(runtime, dispatch_fm, fm, dargs, &exc);
        note(std::string("fm-TempDispatchSwitchToFormation=") + (ok ? "y" : "n") +
             (exc != nullptr ? " " + ManagedText(runtime, exc) : ""));
    }
    note("EQUIP_DONE");
    return {Tr("trial.text-120", "Equipped the trial kibo and refreshed the formation. See out\\equip_status.txt")};
}

std::vector<std::string> MountTrialPetLocally(Context& runtime, const Job& job, uint64_t guid, bool* out_started_ride = nullptr,
                                              float* out_rescue_pos = nullptr, float* out_rescue_rot = nullptr,
                                              bool* out_rescue_valid = nullptr, bool* out_dismounted = nullptr) {
    if (out_started_ride != nullptr) *out_started_ride = false;
    if (out_rescue_valid != nullptr) *out_rescue_valid = false;
    if (out_dismounted != nullptr) *out_dismounted = false;

    const std::string log_path = std::string(kOutDir) + "\\mount_status.txt";
    { trial_kibo::FileOutput reset(g_files, log_path, std::ios::trunc); }
    auto note = [&](const std::string& s) {
        trial_kibo::FileOutput app(g_files, log_path, std::ios::app | std::ios::binary);
        if (app) app << s << "\n" << std::flush;
    };
    if (guid == 0) guid = ReadLoggedGuid();
    if (guid == 0) return {Tr("trial.text-113", "Generate a trial kibo first")};
    note("mount-start guid=" + std::to_string(guid));

    const auto pet_names = LoadNameTable("pet_names.txt");
    const auto feature_names = LoadNameTable("pet_feature.txt");
    std::string err;
    int32_t species_id = static_cast<int32_t>((guid >> 32) & 0x00FFFFFFULL);
    if (job.species[0] != '\0') {
        int32_t resolved = 0;
        if (ResolveNamedId(pet_names, job.species, resolved, err, Tr("trial.text-115", "Kibo")) && resolved > 0) species_id = resolved;
    }
    std::string display_name;
    if (const auto it = pet_names.by_id.find(species_id); it != pet_names.by_id.end()) display_name = it->second;
    int32_t feature_id = 3;
    if (job.write_feature != 0 && job.feature[0] != '\0') {
        int32_t rf = 0;
        if (ResolveNamedId(feature_names, job.feature, rf, err, Tr("trial.text-116", "Feature")) && rf > 0) feature_id = rf;
    }
    const uint32_t use_lv = job.level > 0 ? job.level : 10U;
    const uint32_t special = job.write_special != 0 ? EncodeSpecial(job.color, job.flash, job.colorful) : 0U;
    std::vector<Gene> empty_genes;
    if (!EnsureClonedPetInCSharpPetDic(runtime, guid, 0, static_cast<uint32_t>(species_id), display_name, use_lv,
                                       static_cast<uint32_t>(feature_id), job.rank, special, job.attr_value, empty_genes,
                                       note)) {
        return {Tr("trial.text-121", "C# PetData clone failed. See out\\mount_status.txt")};
    }

    auto* play_cls = runtime.FindClassAnyImage("Azur.Gameplay.Core.Play", "AzurPlay");
    auto* plays = StaticObject(runtime, play_cls, "m_AzurPlaysDict");
    Object* mount_mgr = DictionaryValueByClass(runtime, plays, "MountManager");
    if (!PlausibleObject(mount_mgr)) {
        auto* world_cls = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
        if (world_cls != nullptr) mount_mgr = StaticObject(runtime, world_cls, "<mountMgr>k__BackingField");
    }
    note(std::string("mountMgr=") + (PlausibleObject(mount_mgr) ? "y" : "n"));
    if (!PlausibleObject(mount_mgr)) {
        return {Tr("trial.text-122", "MountManager not found. Enter the game world")};
    }

    auto* mm_cls = runtime.Functions().il2cpp_object_get_class(mount_mgr);
    auto read_bool_fn = [&](const char* name) {
        if (const auto* fn = runtime.FindMethod(mm_cls, name, 0)) {
            Object* boxed = nullptr;
            if (runtime.Invoke(fn, mount_mgr, nullptr, &boxed) && boxed != nullptr) {
                if (const auto* flag = static_cast<const uint8_t*>(runtime.Functions().il2cpp_object_unbox(boxed)))
                    return *flag != 0;
            }
        }
        return false;
    };
    const bool is_local = read_bool_fn("get_IsLocalMount");
    const bool is_any = read_bool_fn("IsRidingAnyMount");
    note(std::string("isLocalMount=") + (is_local ? "true" : "false") +
         " isAnyMount=" + (is_any ? "true" : "false") + " cfg=" + std::to_string(species_id));

    if (is_local || is_any) {
        bool ok = false;
        if (is_local) {
            const auto* leave_fn = runtime.FindMethod(mm_cls, "LeaveLocalMount", 2);
            bool b_immediate = false;
            void* args[]{nullptr, &b_immediate};
            Object* exc = nullptr;
            ok = leave_fn != nullptr && InvokeDone(runtime, leave_fn, mount_mgr, args, &exc);
            note(std::string("LeaveLocalMount=") + (ok ? "y" : "n") + (exc != nullptr ? " " + ManagedText(runtime, exc) : ""));
        } else {
            const auto* leave_fn = runtime.FindMethod(mm_cls, "TempDispatchLeaveMount", 1);
            bool b_flag = true;
            void* args[]{&b_flag};
            Object* exc = nullptr;
            ok = leave_fn != nullptr && InvokeDone(runtime, leave_fn, mount_mgr, args, &exc);
            note(std::string("TempDispatchLeaveMount=") + (ok ? "y" : "n") + (exc != nullptr ? " " + ManagedText(runtime, exc) : ""));
        }
        note("MOUNT_DONE");
        if (ok && out_dismounted != nullptr) *out_dismounted = true;
        return {ok ? Tr("trial.text-123", "Dismounted") : Tr("trial.text-124", "Dismount failed. See out\\mount_status.txt")};
    } else {
        // Guard 1: Verify species_id is actually a mount in out\mount_list.txt (non-mounts cause void teleport).
        bool is_valid_mount = false;
        {
            trial_kibo::FileInput min(g_files, std::string(kOutDir) + "\\mount_list.txt");
            std::string line;
            bool hdr = true;
            while (std::getline(min, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (!line.empty() && static_cast<unsigned char>(line[0]) == 0xEF && line.size() >= 3) line = line.substr(3);
                if (hdr) { hdr = false; continue; }
                const auto t1 = line.find('\t');
                if (t1 == std::string::npos) continue;
                if (std::atoi(line.substr(0, t1).c_str()) == species_id) {
                    is_valid_mount = true;
                    break;
                }
            }
        }
        if (!is_valid_mount) {
            note("FAIL not-a-mount cfg=" + std::to_string(species_id));
            return {LocalizedStatus("status.not-mount", "Kibo ({0}) is not a mount. Filter for Flying or Rideable", {std::to_string(species_id)})};
        }

        // Capture LIVE hero world pose from the active HeroEntity's Transform FIRST (TryGetLiveControlling
        // can hold a stale fixed position from the last teleport/dismount!). Fall back to TryGetLiveControlling
        // only if the live HeroEntity transform is unavailable.
        struct Vec3 { float x, y, z; };
        struct Quat { float x, y, z, w; };
        Vec3 live_pos{0.0f, 0.0f, 0.0f};
        Quat live_rot{0.0f, 0.0f, 0.0f, 1.0f};
        bool got_live = false;
        std::string pose_src = "none";
        {
            const std::string pose_file = std::string(kOutDir) + "\\live_pose.txt";
            trial_kibo::FileOutput trunc_pose(g_files, pose_file, std::ios::trunc | std::ios::binary);
            trunc_pose.close();
            std::ostringstream plua;
            plua << LuaLogPreamble(pose_file) << "pcall(function()\n"
                 << "  local csWorld=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld\n"
                 << "  local mp=csWorld and csWorld.playerMgr and csWorld.playerMgr.myPlayerData or nil\n"
                 << "  local em=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.BigWorld and CS.Lens.Gameplay.Modules.BigWorld.EntityManager\n"
                 << "  local ent=nil\n"
                 << "  if mp and mp.GetHeroEntity then pcall(function() ent = mp:GetHeroEntity() end) end\n"
                 << "  if (not ent) and mp and mp.GetFormationHero and em and em.GetEntity then\n"
                 << "    local ok, fh = pcall(function() return mp:GetFormationHero() end)\n"
                 << "    if ok and fh and fh.heroEntityId and fh.heroEntityId > 0 then\n"
                 << "      pcall(function() ent = em.GetEntity(fh.heroEntityId) end)\n"
                 << "    end\n"
                 << "  end\n"
                 << "  if not ent then return end\n"
                 << "  local go = ent.gameObject or (ent.model and ent.model.gameObject) or nil\n"
                 << "  local p, r = nil, nil\n"
                 << "  if go and go.transform then p = go.transform.position; r = go.transform.rotation end\n"
                 << "  if (not p) or (math.abs(p.x)+math.abs(p.z)<0.5 and math.abs(p.y)<0.5) then\n"
                 << "    if ent.LogicPosition then p = ent.LogicPosition end\n"
                 << "  end\n"
                 << "  if p and (math.abs(p.x)+math.abs(p.z)>=0.5 or math.abs(p.y)>=0.5) then\n"
                 << "    local qx,qy,qz,qw = 0,0,0,1\n"
                 << "    if r then qx,qy,qz,qw = r.x,r.y,r.z,r.w end\n"
                 << "    f:write(string.format(\"%.6f %.6f %.6f %.6f %.6f %.6f %.6f\", p.x,p.y,p.z,qx,qy,qz,qw))\n"
                 << "  end\n"
                 << "end)\n";
            std::string perr;
            if (RunLuaString(runtime, plua.str(), perr)) {
                trial_kibo::FileInput pin(g_files, pose_file);
                if (pin >> live_pos.x >> live_pos.y >> live_pos.z >> live_rot.x >> live_rot.y >> live_rot.z >> live_rot.w) {
                    got_live = true;
                    pose_src = "hero-transform";
                }
            }
        }

        Object* pos_mgr = DictionaryValueByClass(runtime, plays, "PositionManager");
        auto* pm_cls = PlausibleObject(pos_mgr) ? runtime.Functions().il2cpp_object_get_class(pos_mgr) : nullptr;

        if (pm_cls != nullptr) {
            if (!got_live) {
                if (const auto* try_live = runtime.FindMethod(pm_cls, "TryGetLiveControlling", 2)) {
                    void* largs[]{&live_pos, &live_rot};
                    Object* boxed = nullptr;
                    if (runtime.Invoke(try_live, pos_mgr, largs, &boxed) && boxed != nullptr) {
                        if (const auto* flag = static_cast<const uint8_t*>(runtime.Functions().il2cpp_object_unbox(boxed))) {
                            got_live = (*flag != 0);
                            if (got_live) pose_src = "live-controlling";
                        }
                    }
                }
            }
            if (got_live) {
                note("pose-src=" + pose_src);
                if (out_rescue_pos != nullptr) {
                    out_rescue_pos[0] = live_pos.x;
                    out_rescue_pos[1] = live_pos.y;
                    out_rescue_pos[2] = live_pos.z;
                }
                if (out_rescue_rot != nullptr) {
                    out_rescue_rot[0] = live_rot.x;
                    out_rescue_rot[1] = live_rot.y;
                    out_rescue_rot[2] = live_rot.z;
                    out_rescue_rot[3] = live_rot.w;
                }
                if (out_rescue_valid != nullptr) *out_rescue_valid = true;
                const auto* set_fn = runtime.FindMethod(pm_cls, "Set", 3);
                // Overwrite all EPosLedgerSource slots with real live hero pose so neither MountContext (0xB0)
                // nor ServerSceneBirth/ClientSceneBirth/Photo can spawn the mount at a stale fixed spot.
                if (set_fn != nullptr) {
                    std::string detail;
                    for (int32_t src : {0x80, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01, 0x40}) {
                        void* sargs[]{&src, &live_pos, &live_rot};
                        Object* sexc = nullptr;
                        const bool sok = InvokeDone(runtime, set_fn, pos_mgr, sargs, &sexc);
                        char piece[40]{};
                        std::snprintf(piece, sizeof(piece), "0x%X=%s ", src, sok ? "y" : "n");
                        detail += piece;
                    }
                    char buf[192]{};
                    std::snprintf(buf, sizeof(buf), "seed-ledger %spos=(%.2f,%.2f,%.2f)", detail.c_str(),
                                  live_pos.x, live_pos.y, live_pos.z);
                    note(buf);
                }
            } else {
                note("seed-ledger=no-live-pose");
            }
        } else {
            note("posMgr=missing");
        }

        // Log pre-ride state so we can see immediately if curRideState / heroEntity / ResolveLocalMountState blocks RideMount
        {
            std::ostringstream diag;
            diag << LuaLogPreamble(OutDir() + "\\mount_status.txt")
                 << "pcall(function()\n"
                 << "  local csWorld=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld\n"
                 << "  local mp=csWorld and csWorld.playerMgr and csWorld.playerMgr.myPlayerData or nil\n"
                 << "  local hEnt = mp and mp.GetHeroEntity and mp:GetHeroEntity() or nil\n"
                 << "  local inTr = mp and mp.GetPlayerIsMountTransitioning and mp:GetPlayerIsMountTransitioning() or false\n"
                 << "  local inRf = mp and mp.GetPlayerIsInRidingFlow and mp:GetPlayerIsInRidingFlow() or false\n"
                 << "  note(\"pre-diag heroEnt=\"..(hEnt and \"y\" or \"nil\")..\" inTrans=\"..tostring(inTr)..\" inFlow=\"..tostring(inRf))\n"
                 << "end)\n"
                 << "if f then f:close() end\n";
            std::string derr;
            RunLuaString(runtime, diag.str(), derr);
        }

        // RideLocalMount creates the actual mount entity cleanly; TempDispatchRideMount alone
        // switches control without spawning a mount entity (causing the character to stand still).
        const auto* ride_fn = runtime.FindMethod(mm_cls, "RideLocalMount", 6);
        int32_t cfg_val = species_id;
        bool b_flag = true;
        struct NullableInt32 {
            uint8_t has_value;
            uint8_t pad[3];
            int32_t value;
        } null_status{0, {0, 0, 0}, 0};
        int32_t create_type = 0;
        void* args[]{&cfg_val, &b_flag, nullptr, &null_status, &create_type, nullptr};
        Object* exc = nullptr;
        const bool ok = ride_fn != nullptr && InvokeDone(runtime, ride_fn, mount_mgr, args, &exc);
        note(std::string("RideLocalMount=") + (ok ? "y" : "n") + (exc != nullptr ? " " + ManagedText(runtime, exc) : ""));
        if (ok && out_started_ride != nullptr) *out_started_ride = true;

        // If prepare still placed the mount in the void, move mount only to the captured live pose.
        // Do not write rider world pos (breaks saddle parenting -> sky/fixed drops).
        if (ok && got_live) {
            std::ostringstream fix;
            fix << LuaLogPreamble(OutDir() + "\\mount_status.txt")
                << "local ok,err=pcall(function()\n"
                << "  local px,py,pz=" << live_pos.x << "," << live_pos.y << "," << live_pos.z << "\n"
                << "  local qx,qy,qz,qw=" << live_rot.x << "," << live_rot.y << "," << live_rot.z << "," << live_rot.w << "\n"
                << "  local csWorld=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld\n"
                << "  local mp=csWorld and csWorld.playerMgr and csWorld.playerMgr.myPlayerData or nil\n"
                << "  local em=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.BigWorld and CS.Lens.Gameplay.Modules.BigWorld.EntityManager\n"
                << "  local function needRelocate(p)\n"
                << "    if not p then return true end\n"
                << "    if (math.abs(p.x)+math.abs(p.z) < 8.0) and (math.abs(p.y) < 8.0) then return true end\n"
                << "    local dx, dy, dz = p.x - px, p.y - py, p.z - pz\n"
                << "    return (dx*dx + dy*dy + dz*dz) > 36.0\n"
                << "  end\n"
                << "  local function readPos(ent)\n"
                << "    if not ent then return nil end\n"
                << "    local go=ent.gameObject or (ent.model and ent.model.gameObject) or nil\n"
                << "    if go and go.transform then return go.transform.position end\n"
                << "    local okp, lp = pcall(function() return ent.LogicPosition end)\n"
                << "    if okp and lp then return lp end\n"
                << "    return nil\n"
                << "  end\n"
                << "  local mid, rid = 0, 0\n"
                << "  if mp and mp.mountData then mid=mp.mountData.mountEntityId or 0; rid=mp.mountData.riderEntityId or 0 end\n"
                << "  note(\"post mid=\"..tostring(mid)..\" rid=\"..tostring(rid))\n"
                << "  local mountEnt, riderEnt = nil, nil\n"
                << "  if em and em.GetEntity then\n"
                << "    if mid>0 then local eok,e=pcall(function() return em.GetEntity(mid) end); if eok then mountEnt=e end end\n"
                << "    if rid>0 then local eok,e=pcall(function() return em.GetEntity(rid) end); if eok then riderEnt=e end end\n"
                << "  end\n"
                << "  if mountEnt and mountEnt.MountEntityHandle then\n"
                << "    local h=mountEnt.MountEntityHandle\n"
                << "    local sub=(h and h.entity) or (h and h.GetEntity and h:GetEntity()) or nil\n"
                << "    if sub then mountEnt=sub end\n"
                << "  end\n"
                << "  local mp_=readPos(mountEnt); local rp=readPos(riderEnt)\n"
                << "  if mp_ then note(string.format(\"mount-pos=(%.2f,%.2f,%.2f)\", mp_.x,mp_.y,mp_.z)) else note(\"mount=nil\") end\n"
                << "  if rp then note(string.format(\"rider-pos=(%.2f,%.2f,%.2f)\", rp.x,rp.y,rp.z)) else note(\"rider=nil\") end\n"
                << "  if mountEnt and needRelocate(mp_) then\n"
                << "    local v3=CS.UnityEngine.Vector3(px,py,pz)\n"
                << "    local q=CS.UnityEngine.Quaternion(qx,qy,qz,qw)\n"
                << "    pcall(function() if mountEnt.SetPosition then mountEnt:SetPosition(v3) end end)\n"
                << "    pcall(function() if mountEnt.LogicPosition ~= nil then mountEnt.LogicPosition = v3 end end)\n"
                << "    local go=mountEnt.gameObject or (mountEnt.model and mountEnt.model.gameObject) or nil\n"
                << "    if go and go.transform then\n"
                << "      pcall(function() go.transform.position = v3 end)\n"
                << "      pcall(function() go.transform.rotation = q end)\n"
                << "      local p=go.transform.position\n"
                << "      note(string.format(\"mount-relocate=(%.2f,%.2f,%.2f)\", p.x,p.y,p.z))\n"
                << "    end\n"
                << "  end\n"
                << "end)\n"
                << "if not ok then note(\"post-fix-err=\"..tostring(err)) end\n"
                << "if f then f:close() end\n";
            std::string lua_err;
            if (!RunLuaString(runtime, fix.str(), lua_err))
                note("post-fix-lua-fail=" + lua_err);
        }

        note("MOUNT_DONE");
        return {ok ? Tr("trial.text-127", "Mounted locally and queued appearance sync. Click again to dismount")
                   : Tr("trial.text-128", "RideLocalMount failed. See out\\mount_status.txt")};
    }
}

// Deferred rescue: RideLocalMount often finishes entity create a few frames later with a void pose.
// Re-seed Mount ledger and move mount entity only when still near (0,0,0).
bool RescueMountFromVoid(Context& runtime, float px, float py, float pz, float qx, float qy, float qz, float qw,
                         bool* out_still_void) {
    if (out_still_void != nullptr) *out_still_void = true;

    const std::string log_path = std::string(kOutDir) + "\\mount_status.txt";
    auto note = [&](const std::string& s) {
        trial_kibo::FileOutput app(g_files, log_path, std::ios::app | std::ios::binary);
        if (app) app << s << "\n" << std::flush;
    };

    auto* play_cls = runtime.FindClassAnyImage("Azur.Gameplay.Core.Play", "AzurPlay");
    auto* plays = StaticObject(runtime, play_cls, "m_AzurPlaysDict");
    if (Object* pos_mgr = DictionaryValueByClass(runtime, plays, "PositionManager"); PlausibleObject(pos_mgr)) {
        auto* pm_cls = runtime.Functions().il2cpp_object_get_class(pos_mgr);
        struct Vec3 { float x, y, z; } pos{px, py, pz};
        struct Quat { float x, y, z, w; } rot{qx, qy, qz, qw};
        if (const auto* set_fn = runtime.FindMethod(pm_cls, "Set", 3)) {
            // Overwrite only; never Invalidate LiveControlling (hero vanishes).
            for (int32_t src : {0x80, 0x20, 0x10}) {
                void* sargs[]{&src, &pos, &rot};
                Object* sexc = nullptr;
                const bool sok = InvokeDone(runtime, set_fn, pos_mgr, sargs, &sexc);
                char buf[48]{};
                std::snprintf(buf, sizeof(buf), "rescue-seed-0x%X=%s", src, sok ? "y" : "n");
                note(buf);
            }
        }
    }

    std::ostringstream lua;
    lua << LuaLogPreamble(OutDir() + "\\mount_status.txt")
        << "local still=true\n"
        << "local ok,err=pcall(function()\n"
        << "  local px,py,pz=" << px << "," << py << "," << pz << "\n"
        << "  local qx,qy,qz,qw=" << qx << "," << qy << "," << qz << "," << qw << "\n"
        << "  local csWorld=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld\n"
        << "  local mp=csWorld and csWorld.playerMgr and csWorld.playerMgr.myPlayerData or nil\n"
        << "  local em=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.BigWorld and CS.Lens.Gameplay.Modules.BigWorld.EntityManager\n"
        << "  local function needRelocate(p)\n"
        << "    if not p then return true end\n"
        << "    if (math.abs(p.x)+math.abs(p.z) < 8.0) and (math.abs(p.y) < 8.0) then return true end\n"
        << "    local dx, dy, dz = p.x - px, p.y - py, p.z - pz\n"
        << "    return (dx*dx + dy*dy + dz*dz) > 36.0\n"
        << "  end\n"
        << "  local function readPos(ent)\n"
        << "    if not ent then return nil end\n"
        << "    local go=ent.gameObject or (ent.model and ent.model.gameObject) or nil\n"
        << "    if go and go.transform then return go.transform.position end\n"
        << "    local okp, lp = pcall(function() return ent.LogicPosition end)\n"
        << "    if okp and lp then return lp end\n"
        << "    return nil\n"
        << "  end\n"
        << "  if not (mp and mp.mountData) then note(\"rescue-no-mountData\") return end\n"
        << "  local mid=mp.mountData.mountEntityId or 0\n"
        << "  note(\"rescue-mid=\"..tostring(mid))\n"
        << "  if mid<=0 or not em or not em.GetEntity then return end\n"
        << "  local eok, mountEnt = pcall(function() return em.GetEntity(mid) end)\n"
        << "  if not (eok and mountEnt) then note(\"rescue-mount=nil\") return end\n"
        << "  if mountEnt.MountEntityHandle then\n"
        << "    local h=mountEnt.MountEntityHandle\n"
        << "    local sub=(h and h.entity) or (h and h.GetEntity and h:GetEntity()) or nil\n"
        << "    if sub then mountEnt=sub end\n"
        << "  end\n"
        << "  local cur=readPos(mountEnt)\n"
        << "  if cur then note(string.format(\"rescue-cur=(%.2f,%.2f,%.2f)\", cur.x,cur.y,cur.z)) end\n"
        << "  if not needRelocate(cur) then still=false; note(\"rescue-ok-already\") return end\n"
        << "  local v3=CS.UnityEngine.Vector3(px,py,pz)\n"
        << "  local q=CS.UnityEngine.Quaternion(qx,qy,qz,qw)\n"
        << "  pcall(function() if mountEnt.SetPosition then mountEnt:SetPosition(v3) end end)\n"
        << "  pcall(function() if mountEnt.LogicPosition ~= nil then mountEnt.LogicPosition = v3 end end)\n"
        << "  local go=mountEnt.gameObject or (mountEnt.model and mountEnt.model.gameObject) or nil\n"
        << "  if go and go.transform then\n"
        << "    pcall(function() go.transform.position = v3 end)\n"
        << "    pcall(function() go.transform.rotation = q end)\n"
        << "    local p=go.transform.position\n"
        << "    note(string.format(\"rescue-set=(%.2f,%.2f,%.2f)\", p.x,p.y,p.z))\n"
        << "    still = needRelocate(p)\n"
        << "  end\n"
        << "end)\n"
        << "if not ok then note(\"rescue-err=\"..tostring(err)) end\n"
        << "if f then f:write(still and \"rescue-still-void\\n\" or \"rescue-cleared\\n\") f:close() end\n"
        << "return still\n";

    // Prefer writing status via lua notes; still-void detected by log scan below.
    std::string lua_err;
    if (!RunLuaString(runtime, lua.str(), lua_err)) {
        note("rescue-lua-fail=" + lua_err);
        return false;
    }
    bool still = true;
    {
        trial_kibo::FileInput fin(g_files, log_path);
        std::string content((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
        if (content.find("rescue-cleared") != std::string::npos ||
            content.find("rescue-ok-already") != std::string::npos)
            still = false;
        // Use only the last marker: truncate ambiguity by checking suffix.
        const auto cleared = content.rfind("rescue-cleared");
        const auto stillm = content.rfind("rescue-still-void");
        const auto already = content.rfind("rescue-ok-already");
        size_t best_ok = std::string::npos;
        if (cleared != std::string::npos) best_ok = cleared;
        if (already != std::string::npos && (best_ok == std::string::npos || already > best_ok)) best_ok = already;
        if (best_ok != std::string::npos && (stillm == std::string::npos || best_ok > stillm))
            still = false;
        else if (stillm != std::string::npos)
            still = true;
    }
    if (out_still_void != nullptr) *out_still_void = still;
    return !still;
}

std::vector<std::string> ApplyMountFlashAppearance(Context& runtime, const Job& job, bool* out_applied = nullptr) {
    if (out_applied != nullptr) *out_applied = false;

    const std::string log_path = std::string(kOutDir) + "\\flash_status.txt";
    { trial_kibo::FileOutput reset(g_files, log_path, std::ios::trunc); }
    auto note = [&](const std::string& s) {
        trial_kibo::FileOutput app(g_files, log_path, std::ios::app | std::ios::binary);
        if (app) app << s << "\n" << std::flush;
    };

    const uint32_t special = job.write_special != 0 ? EncodeSpecial(job.color, job.flash, job.colorful) : 2U;
    const bool want_flash = (special == 2 || special == 3 || special == 5);
    const bool want_star = (special == 4 || special == 5);
    if (!want_flash && !want_star) {
        return {Tr("trial.text-129", "Current appearance is \"") + std::string(SpecialName(special)) + Tr("trial.text-130", "\". Select Shiny, Star color or Shiny star color")};
    }
    const uint32_t star_id = (job.star_color_id >= 1001 && job.star_color_id <= 1015) ? job.star_color_id : 1001U;
    note("flash-start special=" + std::to_string(special) + " wantFlash=" + (want_flash ? "1" : "0") +
         " wantStar=" + (want_star ? "1" : "0") + " starColorId=" + std::to_string(star_id));

    // Resolve PetManager and MountManager from AzurPlay.m_AzurPlaysDict
    auto* play_cls = runtime.FindClassAnyImage("Azur.Gameplay.Core.Play", "AzurPlay");
    auto* plays = StaticObject(runtime, play_cls, "m_AzurPlaysDict");
    Object* pet_mgr = DictionaryValueByClass(runtime, plays, "PetManager");
    Object* mount_mgr = DictionaryValueByClass(runtime, plays, "MountManager");
    note(std::string("petMgr=") + (PlausibleObject(pet_mgr) ? "y" : "n") +
         " mountMgr=" + (PlausibleObject(mount_mgr) ? "y" : "n"));
    if (!PlausibleObject(pet_mgr) || !PlausibleObject(mount_mgr)) {
        return {Tr("trial.text-131", "PetManager or MountManager not found. Enter the game world")};
    }

    // Resolve mount EntityHandle -> MountEntity -> GameObject
    Object* adapter = nullptr;
    ReadObject(runtime, mount_mgr, "m_LocalMountAdapter", adapter);
    Object* mount_data = nullptr;
    if (PlausibleObject(adapter)) {
        // PlayableUnitAdapter inherits PlayerUnitAdapter; check its mountData via myPlayerData fallback too
        ReadObject(runtime, adapter, "m_MountData", mount_data);
    }
    if (!PlausibleObject(mount_data)) {
        auto* world_cls = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
        Object* pm = world_cls != nullptr ? StaticObject(runtime, world_cls, "<playerMgr>k__BackingField") : nullptr;
        Object* mp = nullptr;
        if (PlausibleObject(pm)) {
            if (const auto* get_mp = runtime.FindMethod(runtime.Functions().il2cpp_object_get_class(pm), "get_myPlayerData", 0))
                runtime.Invoke(get_mp, pm, nullptr, &mp);
        }
        if (PlausibleObject(mp)) ReadObject(runtime, mp, "mountData", mount_data);
    }
    note(std::string("localAdapter=") + (PlausibleObject(adapter) ? "y" : "n") +
         " mountData=" + (PlausibleObject(mount_data) ? "y" : "n"));

    // Use Lua to safely traverse the live EntityManager / MountEntity (works for both local & normal mounts)
    // and also find MountEntity GameObject via UnityEngine.GameObject/EntityManager.
    std::ostringstream lua;
    lua << LuaLogPreamble(OutDir() + "\\flash_status.txt")
        << "local ok,err=pcall(function()\n"
        << "  local wantFlash=" << (want_flash ? "true" : "false") << "\n"
        << "  local wantStar=" << (want_star ? "true" : "false") << "\n"
        << "  local csWorld=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld\n"
        << "  local csPm=csWorld and csWorld.playerMgr or nil\n"
        << "  local mp=csPm and csPm.myPlayerData or nil\n"
        << "  local em=CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.BigWorld and CS.Lens.Gameplay.Modules.BigWorld.EntityManager\n"
        << "  if mp and mp.GetPlayerIsMountTransitioning and mp:GetPlayerIsMountTransitioning() then\n"
        << "    note(\"mount-transitioning=true (defer)\")\n"
        << "    return\n"
        << "  end\n"
        << "  local mountEnt=nil\n"
        << "  if mp and mp.mountData then\n"
        << "    local eid=mp.mountData.mountEntityId\n"
        << "    note(\"mp.mountEntityId=\"..tostring(eid))\n"
        << "    if eid and eid>0 and em and em.GetEntity then\n"
        << "      local eok, ent = pcall(function() return em.GetEntity(eid) end)\n"
        << "      if eok and ent then mountEnt=ent end\n"
        << "    end\n"
        << "  end\n"
        << "  if not mountEnt then note(\"mountEnt=nil (not riding)\") return end\n"
        << "  -- Target pure mount sub-entity (MountEntityHandle) so we never apply flash/starcolor to the rider character!\n"
        << "  local targetEnt = mountEnt\n"
        << "  if mountEnt.MountEntityHandle then\n"
        << "    local h = mountEnt.MountEntityHandle\n"
        << "    local sub = (h and h.entity) or (h and h.GetEntity and h:GetEntity()) or nil\n"
        << "    if sub then targetEnt = sub; note(\"using MountEntityHandle sub-entity\") end\n"
        << "  end\n"
        << "  note(\"targetEnt=\"..tostring(targetEnt))\n"
        << "  local go = targetEnt.gameObject or (targetEnt.model and targetEnt.model.gameObject) or nil\n"
        << "  note(\"targetGo=\"..tostring(go))\n"
        << "  -- Temporarily detach rider & hero transforms BEFORE OnSetStarColor / SetFlashEffectActive / InitFlashEffectSync\n"
        << "  -- so none of them walk into the rider hierarchy and apply starcolor/flash VFX to the character!\n"
        << "  local detached = {}\n"
        << "  local function tryDetach(ent, tag)\n"
        << "    if not ent then return end\n"
        << "    local rGo = ent.gameObject or (ent.model and ent.model.gameObject) or nil\n"
        << "    if not rGo or not rGo.transform or not rGo.transform.parent then return end\n"
        << "    local tr = rGo.transform\n"
        << "    for _, d in ipairs(detached) do if d.tr == tr then return end end\n"
        << "    local sp = tr.parent\n"
        << "    local dok = pcall(function() tr:SetParent(nil, true) end)\n"
        << "    if dok then\n"
        << "      table.insert(detached, {tr=tr, parent=sp, tag=tag})\n"
        << "      note(\"rider-detached(\"..tag..\")=y\")\n"
        << "    end\n"
        << "  end\n"
        << "  if mp and mp.mountData and mp.mountData.riderEntityId and mp.mountData.riderEntityId > 0 and em and em.GetEntity then\n"
        << "    local rok, rEnt = pcall(function() return em.GetEntity(mp.mountData.riderEntityId) end)\n"
        << "    if rok and rEnt then tryDetach(rEnt, \"rider\") end\n"
        << "  end\n"
        << "  if mp and mp.GetHeroEntity then\n"
        << "    local hok, hEnt = pcall(function() return mp:GetHeroEntity() end)\n"
        << "    if hok and hEnt then tryDetach(hEnt, \"hero\") end\n"
        << "  end\n"
        << "  local keepPos, keepRot = nil, nil\n"
        << "  if go and go.transform then\n"
        << "    keepPos = go.transform.position\n"
        << "    keepRot = go.transform.rotation\n"
        << "  end\n"
        << "  if wantStar and targetEnt.OnSetStarColor then\n"
        << "    local sok, serr = pcall(function() targetEnt:OnSetStarColor(" << star_id << ") end)\n"
        << "    note(\"OnSetStarColor(" << star_id << ")=\"..(sok and \"y\" or tostring(serr)))\n"
        << "  end\n"
        << "  if wantFlash and targetEnt.SetFlashEffectActive then\n"
        << "    local fok, ferr = pcall(function() targetEnt:SetFlashEffectActive(true) end)\n"
        << "    note(\"SetFlashEffectActive=\"..(fok and \"y\" or tostring(ferr)))\n"
        << "  end\n"
        << "  if wantFlash and go then\n"
        << "    local petMgr = csWorld and csWorld.petMgr or nil\n"
        << "    if petMgr and petMgr.InitFlashEffectSync then\n"
        << "      -- Pick the mount's own SkinnedMeshRenderer child (never an ancestor of the rider saddle!)\n"
        << "      -- because InitFlashEffectSync stores a live ref to the passed GO and its components\n"
        << "      -- re-scan children on Start/Update AFTER rider is reattached!\n"
        << "      local flashTarget = go\n"
        << "      pcall(function()\n"
        << "        local smrs = go:GetComponentsInChildren(typeof(CS.UnityEngine.SkinnedMeshRenderer))\n"
        << "        if smrs and smrs.Length and smrs.Length > 0 then\n"
        << "          local fallback = nil\n"
        << "          for i = 0, smrs.Length - 1 do\n"
        << "            local s = smrs[i]\n"
        << "            if s and s.gameObject and s.gameObject ~= go then\n"
        << "              local nm = string.lower(s.gameObject.name or \"\")\n"
        << "              if not fallback then fallback = s.gameObject end\n"
        << "              if not nm:find(\"saddle\") and not nm:find(\"weapon\") then\n"
        << "                flashTarget = s.gameObject\n"
        << "                break\n"
        << "              end\n"
        << "            end\n"
        << "          end\n"
        << "          if flashTarget == go and fallback then flashTarget = fallback end\n"
        << "        end\n"
        << "      end)\n"
        << "      note(\"flashTarget=\"..tostring(flashTarget))\n"
        << "      local iok, ierr = pcall(function() petMgr:InitFlashEffectSync(flashTarget) end)\n"
        << "      note(\"InitFlashEffectSync=\"..(iok and \"y\" or tostring(ierr)))\n"
        << "    end\n"
        << "  end\n"
        << "  for i = #detached, 1, -1 do\n"
        << "    local d = detached[i]\n"
        << "    pcall(function() d.tr:SetParent(d.parent, true) end)\n"
        << "    note(\"rider-reattached(\"..d.tag..\")=y\")\n"
        << "  end\n"
        << "  -- Only restore the mount GO; do not write rider world pos (breaks saddle attach -> short sky drop).\n"
        << "  if keepPos and go and go.transform then\n"
        << "    local cur=go.transform.position\n"
        << "    local voidish=(math.abs(cur.x)+math.abs(cur.z)<8.0) and (math.abs(cur.y)<8.0)\n"
        << "    if voidish then\n"
        << "      pcall(function() go.transform.position = keepPos end)\n"
        << "      pcall(function() go.transform.rotation = keepRot end)\n"
        << "      if targetEnt and targetEnt.LogicPosition ~= nil then\n"
        << "        pcall(function() targetEnt.LogicPosition = keepPos end)\n"
        << "      end\n"
        << "      note(string.format(\"flash-repose=(%.2f,%.2f,%.2f)\", keepPos.x, keepPos.y, keepPos.z))\n"
        << "    else\n"
        << "      note(string.format(\"flash-keep=(%.2f,%.2f,%.2f)\", cur.x,cur.y,cur.z))\n"
        << "    end\n"
        << "  end\n"
        << "end)\n"
        << "if not ok then note(\"lua-flash-err=\"..tostring(err)) end\n"
        << "if f then f:close() end\n";

    std::string lua_err;
    if (!RunLuaString(runtime, lua.str(), lua_err)) {
        note("lua-dostring-fail=" + lua_err);
        return {Tr("trial.text-132", "Mount appearance call failed: ") + lua_err};
    }

    // Check if mount entity was ready and effect applied (log writes "=y", not "=ok")
    if (out_applied != nullptr) {
        trial_kibo::FileInput fin(g_files, log_path);
        std::string content((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
        *out_applied = (content.find("InitFlashEffectSync=y") != std::string::npos ||
                        content.find(")=y") != std::string::npos);
    }
    note("FLASH_DONE");
    return {Tr("trial.text-133", "Mount appearance requested. See out\\flash_status.txt")};
}

// mode: 0 = auto combat SP tick (+ auto break when target broken), 1 = fill SP full, 2 = trigger Boss Break skill (slot 601)
std::vector<std::string> TickOrFillLocalTrialPetSp(Context& runtime, int mode, double dt_sec, bool write_log) {

    const std::string log_path = std::string(kOutDir) + "\\sp_status.txt";
    if (write_log) {
        trial_kibo::FileOutput trunc(g_files, log_path, std::ios::trunc | std::ios::binary);
    }

    std::ostringstream lua;
    if (write_log) {
        lua << LuaLogPreamble(log_path);
    } else {
        lua << "local function note(_) end\n";
    }
    lua << "local ok,err=pcall(function()\n"
        << "  local tg = rawget(_G, \"__trialKiboGuids\")\n"
        << "  if not tg then note(\"no-trial-guids\") return end\n"
        << "  local csWorld = CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld\n"
        << "  local pm = csWorld and csWorld.playerMgr or nil\n"
        << "  local mp = pm and pm.myPlayerData or nil\n"
        << "  local adapter = pm and pm.myPlayerUnitAdapter or nil\n"
        << "  if not mp or not adapter then note(\"no-mp-adapter\") return end\n"
        << "  local em = CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.BigWorld and CS.Lens.Gameplay.Modules.BigWorld.EntityManager\n"
        << "  local bm = CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.BigWorld and CS.Lens.Gameplay.Modules.BigWorld.BattleManager\n"
        << "  local petEnt = nil\n"
        << "  local petGuid = 0\n"
        << "  local function tryFh(fh, label)\n"
        << "    if not fh or not fh.createData then return false end\n"
        << "    local g = fh.createData.petGuid or 0\n"
        << "    local eid = fh.petEntityId or 0\n"
        << "    note(string.format(\"fh[%s] petGuid=%s eid=%s isTrial=%s\", label, tostring(g), tostring(eid), tostring(tg[g] ~= nil)))\n"
        << "    if g ~= 0 and tg[g] and eid > 0 and em and em.GetEntity then\n"
        << "      local eok, ent = pcall(function() return em.GetEntity(eid) end)\n"
        << "      if eok and ent and ent.data then\n"
        << "        petEnt = ent; petGuid = g\n"
        << "        return true\n"
        << "      end\n"
        << "    end\n"
        << "    return false\n"
        << "  end\n"
        << "  if mp.GetFormationHero then\n"
        << "    local ok0, fh0 = pcall(function() return mp:GetFormationHero() end)\n"
        << "    if ok0 and fh0 then tryFh(fh0, \"cur\") end\n"
        << "    if not petEnt then\n"
        << "      for i = 0, 3 do\n"
        << "        local oki, fhi = pcall(function() return mp:GetFormationHero(i) end)\n"
        << "        if oki and fhi and tryFh(fhi, tostring(i)) then break end\n"
        << "      end\n"
        << "    end\n"
        << "  end\n"
        << "  if not petEnt or not petEnt.data then note(\"no-trial-pet-entity\") return end\n"
        << "  local ap = petEnt.data.aliveProperty\n"
        << "  if not ap then note(\"no-aliveProperty\") return end\n"
        << "  local curSp = ap.sp or 0\n"
        << "  local maxSp = ap.maxSp or 0\n"
        << "  local bwNs = CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.BigWorld\n"
        << "  local breakEnum = bwNs and bwNs.EPetJoinStrikeType and bwNs.EPetJoinStrikeType.Break or 2\n"
        << "  local mode = " << mode << "\n"
        << "  note(string.format(\"mode=%d petGuid=%s curSp=%.3f maxSp=%.3f\", mode, tostring(petGuid), curSp, maxSp))\n"
        << "  if mode == 2 then\n"
        << "    local has601 = false\n"
        << "    pcall(function()\n"
        << "      if petEnt.data.skillProperty and petEnt.data.skillProperty.GetSkillBySlot then\n"
        << "        has601 = (petEnt.data.skillProperty:GetSkillBySlot(601) ~= nil)\n"
        << "      end\n"
        << "    end)\n"
        << "    local bok, berr = pcall(function()\n"
        << "      petEnt.data.jointStrikeCoolDownTime = 0\n"
        << "      petEnt.data.existPetBreakTarget = true\n"
        << "      petEnt.data.jointStrikeType = breakEnum\n"
        << "    end)\n"
        << "    note(\"BreakTrigger=\"..(bok and \"y\" or tostring(berr))..\" has601=\"..(has601 and \"y\" or \"n\"))\n"
        << "    return\n"
        << "  end\n"
        << "  if maxSp <= 0 then return end\n"
        << "  if mode == 1 then\n"
        << "    local sok, serr = pcall(function() ap:SetSp(maxSp, true) end)\n"
        << "    note(\"SetSp(full)=\"..(sok and \"y\" or tostring(serr)))\n"
        << "    return\n"
        << "  end\n"
        << "  local inBattle = false\n"
        << "  if bm and bm.IsInBattle then\n"
        << "    pcall(function() inBattle = bm.IsInBattle(petEnt) end)\n"
        << "    if not inBattle and petEnt.data.heroEntity then\n"
        << "      pcall(function() inBattle = bm.IsInBattle(petEnt.data.heroEntity) end)\n"
        << "    end\n"
        << "  end\n"
        << "  if not inBattle then return end\n"
        << "  -- Auto-light up Break skill (slot 601) when the locked boss/monster enters WeaknessPointBreak state\n"
        << "  pcall(function()\n"
        << "    local tgt = petEnt.data.lockTarget\n"
        << "    if (not tgt or not tgt.data) and petEnt.data.heroEntity and petEnt.data.heroEntity.data then\n"
        << "      tgt = petEnt.data.heroEntity.data.lockTarget\n"
        << "    end\n"
        << "    if tgt and tgt.data and (tgt.data.IsWeaknessPointBreak or tgt.data.IsInBreakCombineState) then\n"
        << "      if petEnt.data.jointStrikeType ~= breakEnum then\n"
        << "        petEnt.data.jointStrikeCoolDownTime = 0\n"
        << "        petEnt.data.existPetBreakTarget = true\n"
        << "        petEnt.data.jointStrikeType = breakEnum\n"
        << "      end\n"
        << "    end\n"
        << "  end)\n"
        << "  if curSp >= maxSp then return end\n"
        << "  local spr = 0\n"
        << "  pcall(function() spr = ap:GetBattlePropertyCurrentValue(110, true, nil) end)\n"
        << "  if (not spr) or spr <= 0 then spr = maxSp * 0.08 end\n"
        << "  if spr < maxSp * 0.02 then spr = maxSp * 0.08 end\n"
        << "  local nextSp = curSp + spr * " << dt_sec << "\n"
        << "  if nextSp > maxSp then nextSp = maxSp end\n"
        << "  pcall(function() ap:SetSp(nextSp, true) end)\n"
        << "end)\n"
        << "if not ok then note(\"sp-err=\"..tostring(err)) end\n";
    if (write_log) lua << "if f then f:close() end\n";

    std::string lua_err;
    if (!RunLuaString(runtime, lua.str(), lua_err)) {
        return {Tr("trial.text-134", "Local energy charge failed: ") + lua_err};
    }
    if (write_log) {
        trial_kibo::FileInput fin(g_files, log_path);
        std::string content((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
        if (mode == 2) {
            if (content.find("BreakTrigger=y") != std::string::npos)
                return {Tr("trial.text-135", "Trial kibo break skill activated. Use the break icon or Q")};
            if (content.find("no-trial-pet-entity") != std::string::npos)
                return {Tr("trial.text-136", "No active trial kibo. Equip it first. See out\\sp_status.txt")};
            return {Tr("trial.text-137", "Break skill requested. See out\\sp_status.txt")};
        }
        if (content.find("SetSp(full)=y") != std::string::npos)
            return {Tr("trial.text-138", "Local trial kibo energy filled. Press Q")};
        if (content.find("no-trial-pet-entity") != std::string::npos)
            return {Tr("trial.text-136", "No active trial kibo. Equip it first. See out\\sp_status.txt")};
        return {Tr("trial.text-139", "Energy fill requested. See out\\sp_status.txt")};
    }
    return {};
}

std::vector<std::string> RestoreOriginalFormation(Context& runtime, bool* out_completed = nullptr) {
    if (out_completed) *out_completed = false;

    const std::string log_path = std::string(kOutDir) + "\\restore_status.txt";
    { trial_kibo::FileOutput reset(g_files, log_path, std::ios::trunc | std::ios::binary); }
    std::ostringstream lua;
    lua << LuaLogPreamble(log_path)
        << "local ok,err=pcall(function()\n"
        << "  local bakTbl = rawget(_G, \"__trialKiboBackup\")\n"
        << "  if type(bakTbl) ~= \"table\" or next(bakTbl)==nil then note(\"no-backup\") return end\n"
        << "  local csWorld = CS and CS.Lens and CS.Lens.Gameplay and CS.Lens.Gameplay.Modules and CS.Lens.Gameplay.Modules.Azur and CS.Lens.Gameplay.Modules.Azur.AzurWorld\n"
        << "  local csPm = csWorld and csWorld.playerMgr or nil\n"
        << "  local csFm = csWorld and csWorld.formationMgr or nil\n"
        << "  local mp = csPm and csPm.myPlayerData or nil\n"
        << "  local curForm = nil\n"
        << "  if csFm and csFm.GetCurFormationType and csFm.GetFormation then\n"
        << "    pcall(function() curForm = csFm:GetFormation(csFm:GetCurFormationType()) end)\n"
        << "  end\n"
        << "  assert(mp and mp.heroData and mp.heroData.GetHero, \"hero-data-unavailable\")\n"
        << "  assert(curForm and curForm.posData and curForm.petData, \"formation-unavailable\")\n"
        << "  local restored = 0\n"
        << "  for hGuid, bak in pairs(bakTbl) do\n"
        << "    local oldPet = bak.petId or 0\n"
        << "    if mp and mp.heroData then\n"
        << "      local h = mp.heroData:GetHero(hGuid)\n"
        << "      assert(h, \"hero-unavailable \"..tostring(hGuid))\n"
        << "      if h then\n"
        << "        local curTrial = h.petId or 0\n"
        << "        if curTrial ~= 0 and curTrial ~= oldPet and L_PetStore and L_PetStore.getCsPetData then\n"
        << "          pcall(function() local cp = L_PetStore:getCsPetData(curTrial); if cp then cp.heroId = 0 end end)\n"
        << "          if L_PetStore.data and L_PetStore.data.petList and L_PetStore.data.petList[curTrial] then\n"
        << "            L_PetStore.data.petList[curTrial].hero_id = 0\n"
        << "          end\n"
        << "        end\n"
        << "        h.petId = oldPet\n"
        << "        assert(h.petId == oldPet, \"hero-pet-restore-failed\")\n"
        << "      end\n"
        << "    end\n"
        << "    if curForm and curForm.posData and curForm.petData then\n"
        << "      for i = 0, curForm.posData.Count - 1 do\n"
        << "        if curForm.posData[i] == hGuid then\n"
        << "          assert(i < curForm.petData.Count, \"formation-pet-slot-unavailable\")\n"
        << "          curForm.petData[i] = oldPet\n"
        << "          assert(curForm.petData[i] == oldPet, \"formation-pet-restore-failed\")\n"
        << "        end\n"
        << "      end\n"
        << "    end\n"
        << "    if L_HeroStore and L_HeroStore.getHero then\n"
        << "      local lok, lh = pcall(function() return L_HeroStore:getHero(hGuid) end)\n"
        << "      if lok and lh ~= nil then\n"
        << "        pcall(function() lh.pet_id = oldPet; lh.petId = oldPet end)\n"
        << "      end\n"
        << "    end\n"
        << "    if L_HeroStore and L_HeroStore.call and L_HeroStore.event then\n"
        << "      if L_HeroStore.event.heroSync then pcall(function() L_HeroStore:call(L_HeroStore.event.heroSync, hGuid) end) end\n"
        << "    end\n"
        << "    local adapter = csPm and csPm.myPlayerUnitAdapter or nil\n"
        << "    if adapter and adapter.RecreateFormationEntity then\n"
        << "      pcall(function() adapter:RecreateFormationEntity(hGuid, oldPet, nil) end)\n"
        << "    end\n"
        << "    bakTbl[hGuid] = nil\n"
        << "    restored = restored + 1\n"
        << "  end\n"
        << "  rawset(_G, \"__trialKiboBackup\", nil)\n"
        << "  local adapter = csPm and csPm.myPlayerUnitAdapter or nil\n"
        << "  if adapter and adapter.RefreshFormation then pcall(function() adapter:RefreshFormation(nil, true) end) end\n"
        << "  if csFm and csFm.RefreshMyPlayerFormationData then pcall(function() csFm:RefreshMyPlayerFormationData() end) end\n"
        << "  if csFm and csFm.TempDispatchSwitchToFormation then pcall(function() csFm:TempDispatchSwitchToFormation() end) end\n"
        << "  note(\"restored=\"..tostring(restored))\n"
        << "  note(\"RESTORED\")\n"
        << "end)\n"
        << "if not ok then note(\"restore-err=\"..tostring(err)) end\n"
        << "if f then f:close() end\n";
    std::string lerr;
    if (!RunLuaString(runtime, lua.str(), lerr)) return {Tr("trial.text-140", "Formation restore failed: ") + lerr};
    trial_kibo::FileInput fin(g_files, log_path);
    std::string content((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
    if (content.find("no-backup\n") != std::string::npos) {
        if (out_completed) *out_completed = true;
        return {Tr("trial.text-141", "No original formation has been saved")};
    }
    if (content.find("\nRESTORED\n") == std::string::npos)
        return {Tr("status.restore-failed", "Formation restore failed. Original backups and trial kibo were retained. See out\\restore_status.txt")};
    if (out_completed) *out_completed = true;
    return {Tr("trial.text-142", "Original formation restored; trial kibo retained in the cottage. See out\\restore_status.txt")};
}

std::vector<std::string> SpawnViaLua(Context& runtime, const Job& job, std::vector<uint64_t>& spawned_guids) {

    { trial_kibo::FileOutput reset(g_files, std::string(kOutDir) + "\\spawn_status.txt", std::ios::trunc); }
    SpawnNote("start-lua species=[" + std::string(job.species) + "] feature=[" + std::string(job.feature) +
              "] genes=[" + std::string(job.genes) + "] writeFeature=" + std::to_string(job.write_feature) +
              " writeGenes=" + std::to_string(job.write_genes) + " writeSpecial=" + std::to_string(job.write_special) +
              " special=" + std::to_string(EncodeSpecial(job.color, job.flash, job.colorful)));

    const auto pet_names = LoadNameTable("pet_names.txt");
    const auto dna_names = LoadNameTable("pet_dna.txt");
    const auto feature_names = LoadNameTable("pet_feature.txt");
    if (pet_names.by_name.empty()) return {Tr("trial.text-143", "Kibo name table is missing. Export the tables first")};

    std::string error;
    int32_t species_id = 0;
    if (job.species[0] != '\0') {
        if (!ResolveNamedId(pet_names, job.species, species_id, error, Tr("trial.text-115", "Kibo"))) return {error};
        if (species_id <= 0) return {Tr("trial.text-144", "Invalid species name")};
    }
    std::string display_name;
    if (job.custom_name[0] != '\0') {
        display_name = job.custom_name;
    } else if (species_id > 0) {
        if (const auto it = pet_names.by_id.find(species_id); it != pet_names.by_id.end()) display_name = it->second;
    }

    int32_t feature_id = 0;
    if (job.write_feature != 0) {
        if (!ResolveNamedId(feature_names, job.feature, feature_id, error, Tr("trial.text-116", "Feature"))) return {error};
        if (feature_id <= 0 && job.feature[0] != '\0') return {Tr("trial.text-145", "Invalid feature name")};
    }

    std::vector<Gene> genes;
    if (job.write_genes != 0 && !ParseGenes(job.genes, dna_names, genes, error)) {
        SpawnNote("FAIL parse-genes: " + error);
        return {error};
    }

    std::vector<SkillEntry> species_skills;
    if (species_id > 0) CollectSpeciesSkills(runtime, species_id, species_skills);
    std::ostringstream sbuf;
    sbuf << "{";
    for (size_t i = 0; i < species_skills.size(); ++i) {
        if (i != 0) sbuf << ",";
        sbuf << "{skill_id=" << species_skills[i].id << ",skill_lv=" << species_skills[i].level
             << ",skill_slot=" << species_skills[i].slot << ",type=0}";
    }
    sbuf << "}";
    SpawnNote("species-skills=" + std::to_string(species_skills.size()));

    const uint32_t special = job.write_special != 0 ? EncodeSpecial(job.color, job.flash, job.colorful) : 0U;
    std::ostringstream gbuf;
    gbuf << "{";
    for (size_t i = 0; i < genes.size(); ++i) {
        if (i != 0) gbuf << ",";
        const uint32_t pos = genes[i].pos > 0 ? genes[i].pos : static_cast<uint32_t>(i + 1);
        gbuf << "{gene_id=" << genes[i].id << ",gene_lv=" << genes[i].level << ",pos=" << pos << "}";
    }
    gbuf << "}";

    auto clamp_dim = [](uint32_t v) { return (v >= 1 && v <= 10) ? v : 6U; };
    const uint32_t d_hp = clamp_dim(job.dim_lv[0]);
    const uint32_t d_atk = clamp_dim(job.dim_lv[1]);
    const uint32_t d_def = clamp_dim(job.dim_lv[2]);
    const uint32_t d_brk = clamp_dim(job.dim_lv[3]);
    const uint32_t d_crt = clamp_dim(job.dim_lv[4]);
    const uint32_t d_spd = clamp_dim(job.dim_lv[5]);
    const uint32_t dim_sum = d_hp + d_atk + d_def + d_brk + d_crt + d_spd;
    const uint32_t favor_lv = (job.favor_lv >= 1 && job.favor_lv <= 10) ? job.favor_lv : 1U;
    const uint32_t favor_val = FavorValForLevel(favor_lv);
    const uint32_t ss_stage = (job.star_soul_stage >= 1 && job.star_soul_stage <= 6) ? job.star_soul_stage : 1U;
    const uint32_t ss_max = StarSoulMaxNode(ss_stage);
    const uint32_t ss_node = (job.star_soul_node >= 1 && job.star_soul_node <= ss_max) ? job.star_soul_node : 1U;
    const uint32_t cmat = (special == 4 || special == 5) && job.star_color_id >= 1001 && job.star_color_id <= 1015
                              ? job.star_color_id
                              : 0U;

    std::ostringstream lua;
    lua << LuaLogPreamble(OutDir() + "\\spawn_status.txt")
        << "local ok,err=pcall(function()\n"
        << "  if not L_PetStore or not L_PetStore.data or not L_PetStore.data.petList then note(\"lua-store=missing\") return end\n"
        << "  local petList=L_PetStore.data.petList\n"
        << "  local seed=nil\n"
        << "  local idx=0\n"
        << "  for _,v in pairs(petList) do\n"
        << "    if type(v)==\"table\" and v.guid and v.guid > 0 then\n"
        << "      if not seed then seed=v end\n"
        << "      if idx==" << job.seed_index << " then seed=v break end\n"
        << "      idx=idx+1\n"
        << "    end\n"
        << "  end\n"
        << "  if not seed then note(\"FAIL no-seed\") return end\n"
        << "  local cfg=" << species_id << "; if cfg<=0 then cfg=seed.id or seed.petId or 500070 end\n"
        << "  local lv=" << job.level << "; if lv<=0 then lv=seed.lv or 1 end\n"
        << "  local rank=" << job.rank << "; if rank<=0 then rank=seed.rank or 0 end\n"
        << "  local feat=" << (job.write_feature != 0 && feature_id > 0 ? feature_id : -1) << "; if feat<0 then feat=seed.feature or 3 end\n"
        << "  local spec=" << (job.write_special != 0 ? static_cast<int>(special) : -1) << "; if spec<0 then spec=seed.special or 0 end\n"
        << "  local name=\"" << LuaEscape(display_name) << "\"; if name==\"\" then name=seed.pet_name or \"\" end\n"
        << "  local writeGenes=" << (job.write_genes != 0 ? "true" : "false") << "\n"
        << "  local genes=" << gbuf.str() << "\n"
        << "  if not writeGenes then genes={} end\n"
        << "  local baseGuid=(seed.guid & 0xFF000000FFFFFFFF) | ((cfg & 0xFFFFFF) << 32)\n"
        << "  local guid=nil\n"
        << "  for salt=0,255 do\n"
        << "    local cand=baseGuid ~ salt\n"
        << "    if petList[cand]==nil then guid=cand break end\n"
        << "  end\n"
        << "  if not guid then note(\"FAIL guid-exhausted\") return end\n"
        << "  -- Flexible placement: preferred box/slot -> auto free slot (last box backwards) -> recycle oldest trial slot if full\n"
        << "  local box1, slot1 = nil, nil\n"
        << "  local boxes = L_PetStore.data.petBoxList\n"
        << "  local tg = rawget(_G, \"__trialKiboGuids\")\n"
        << "  if type(tg)~=\"table\" then tg = {}; rawset(_G, \"__trialKiboGuids\", tg) end\n"
        << "  local prefBox = " << job.target_box << "\n"
        << "  local prefSlot = " << job.target_slot << "\n"
        << "  local function isFreeOrTrial(val)\n"
        << "    return val == nil or val == 0 or tg[val] == true\n"
        << "  end\n"
        << "  if type(boxes)==\"table\" then\n"
        << "    -- 1. Exact preferred box & slot (allows replacing an existing trial pet at that slot, never a real pet)\n"
        << "    if prefBox >= 1 and prefBox <= #boxes and prefSlot >= 1 and prefSlot <= 30 then\n"
        << "      local row = boxes[prefBox]\n"
        << "      if type(row)==\"table\" and isFreeOrTrial(row[prefSlot]) then\n"
        << "        box1 = prefBox; slot1 = prefSlot\n"
        << "      end\n"
        << "    end\n"
        << "    -- 2. Preferred box, first free slot\n"
        << "    if not box1 and prefBox >= 1 and prefBox <= #boxes then\n"
        << "      local row = boxes[prefBox]\n"
        << "      if type(row)==\"table\" then\n"
        << "        for s=1,30 do if row[s]==nil or row[s]==0 then box1=prefBox slot1=s break end end\n"
        << "      end\n"
        << "    end\n"
        << "    -- 3. Any free slot from last box backwards (never collides with newly caught pets)\n"
        << "    if not box1 then\n"
        << "      for b=#boxes,1,-1 do\n"
        << "        local row=boxes[b]\n"
        << "        if type(row)==\"table\" then\n"
        << "          for s=1,30 do\n"
        << "            if row[s]==nil or row[s]==0 then box1=b slot1=s break end\n"
        << "          end\n"
        << "          if box1 then break end\n"
        << "        end\n"
        << "      end\n"
        << "    end\n"
        << "    -- 4. Cottage completely full: safely recycle an existing trial kibo slot (never overwrite real pets)\n"
        << "    if not box1 then\n"
        << "      for b=#boxes,1,-1 do\n"
        << "        local row=boxes[b]\n"
        << "        if type(row)==\"table\" then\n"
        << "          for s=1,30 do\n"
        << "            if row[s] and tg[row[s]]==true then box1=b slot1=s break end\n"
        << "          end\n"
        << "          if box1 then break end\n"
        << "        end\n"
        << "      end\n"
        << "    end\n"
        << "  end\n"
        << "  if not box1 then note(\"FAIL bag-full-all-real\") return end\n"
        << "  local replacedGuid = boxes[box1][slot1]\n"
        << "  if replacedGuid and replacedGuid ~= 0 and tg[replacedGuid] == true then\n"
        << "    if L_PetStore.data.petBoxIndex then L_PetStore.data.petBoxIndex[replacedGuid] = nil end\n"
        << "    petList[replacedGuid] = nil\n"
        << "    tg[replacedGuid] = nil\n"
        << "    note(\"recycled-trial=\"..tostring(replacedGuid))\n"
        << "  end\n"
        << "  local boxId = box1 * 100 + slot1\n"
        << "  local comp={\n"
        << "    {attr_id=1,cur_exp=0,feed_fruit=false,init_level=" << d_atk << ",level=" << d_atk << ",value=" << (70U + d_atk * 10U) << "},\n"
        << "    {attr_id=5,cur_exp=0,feed_fruit=false,init_level=" << d_hp << ",level=" << d_hp << ",value=" << (70U + d_hp * 10U) << "},\n"
        << "    {attr_id=3,cur_exp=0,feed_fruit=false,init_level=" << d_def << ",level=" << d_def << ",value=" << (70U + d_def * 10U) << "},\n"
        << "    {attr_id=7,cur_exp=0,feed_fruit=false,init_level=" << d_crt << ",level=" << d_crt << ",value=" << (160U + d_crt * 10U) << "},\n"
        << "    {attr_id=230,cur_exp=0,feed_fruit=false,init_level=" << d_brk << ",level=" << d_brk << ",value=" << (70U + d_brk * 10U) << "},\n"
        << "    {attr_id=229,cur_exp=0,feed_fruit=false,init_level=" << d_spd << ",level=" << d_spd << ",value=" << (70U + d_spd * 10U) << "}\n"
        << "  }\n"
        << "  local calcGrade=3000+" << (dim_sum * 180U) << "+lv*30\n"
        << "  local rawSkills=" << sbuf.str() << "\n"
        << "  local sdata={\n"
        << "    guid=guid, id=cfg, petId=cfg, config_id=cfg,\n"
        << "    lv=lv, base_lv=lv, rank=rank, feature=feat, special=spec,\n"
        << "    box_id=boxId, pet_name=name,\n"
        << "    hero_id=0, exp=0, is_lock=false, canNotRelease=false,\n"
        << "    satiety=100, satiety_val=100, favor_lv=" << favor_lv << ", favor_val=" << favor_val << ", daily_favor_count=0,\n"
        << "    catch_item=1000008, catch_level=lv, catchLevel=lv,\n"
        << "    color=0, color_mat_id=" << cmat << ", colorMatId=" << cmat << ", wear_skin_id=" << job.wear_skin_id << ",\n"
        << "    grade=calcGrade, gene_state=0, gene_value=0, ur_pos=0, speed=0,\n"
        << "    canteen_id=0, capacity_id=0, roulette_pos=0, show_build_guid=0,\n"
        << "    work_status=0, work_build=0, work_start_time=0, work_pause=false, work_hungry=false,\n"
        << "    auto_work_state=0, station_time=0, tour_state=0, card_index=0, enemy_type=0, enemyType=0,\n"
        << "    type=0, stage=" << ss_stage << ", node=" << ss_node << ", mutation_times=0, mutation_info={gene_id=0, pos=0},\n"
        << "    gene_infos=genes, comprehension=comp, kibo_comprehension=comp,\n"
        << "    skills=rawSkills, talent_ids={"
        << (job.talent_ids[0] > 0 ? std::to_string(job.talent_ids[0]) : "")
        << ((job.talent_ids[0] > 0 && job.talent_ids[1] > 0) ? "," : "")
        << (job.talent_ids[1] > 0 ? std::to_string(job.talent_ids[1]) : "")
        << (((job.talent_ids[0] > 0 || job.talent_ids[1] > 0) && job.talent_ids[2] > 0) ? "," : "")
        << (job.talent_ids[2] > 0 ? std::to_string(job.talent_ids[2]) : "")
        << "}, labor_info_list={}, daily_favor_info_list={}\n"
        << "  }\n"
        << "  local built=false\n"
        << "  if L_PetStore.rsp_syncPet then\n"
        << "    local rok,rerr=pcall(function() L_PetStore:rsp_syncPet({pets={sdata}, is_init=false}) end)\n"
        << "    built=(petList[guid] ~= nil)\n"
        << "    note(\"lua-rsp_syncPet=\"..(rok and \"ok\" or tostring(rerr))..\" built=\"..(built and \"y\" or \"n\"))\n"
        << "  end\n"
        << "  if not built then\n"
        << "    local item={}\n"
        << "    for k,v in pairs(seed) do item[k]=v end\n"
        << "    setmetatable(item, getmetatable(seed))\n"
        << "    item.guid=guid; item.id=cfg; item.petId=cfg; item.lv=lv; item.base_lv=lv; item.rank=rank\n"
        << "    item.feature=feat; item.special=spec; item.box_id=boxId; item.pet_name=name\n"
        << "    item.hero_id=0; item.is_lock=false; item.gene_infos=genes; item.comprehension=comp\n"
        << "    item.favor_lv=" << favor_lv << "; item.favor_val=" << favor_val << "\n"
        << "    item.stage=" << ss_stage << "; item.node=" << ss_node << "\n"
        << "    item.grade=calcGrade\n"
        << "    petList[guid]=item\n"
        << "    built=true\n"
        << "    note(\"lua-clone-seed=ok\")\n"
        << "  end\n"
        << "  local p=petList[guid]\n"
        << "  if p then\n"
        << "    p.box_id=boxId\n"
        << "    p.stage=" << ss_stage << "; p.node=" << ss_node << "\n"
        << "    p.star_soul_stage=" << ss_stage << "; p.star_soul_node=" << ss_node << "\n"
        << "    p.starSoulStage=" << ss_stage << "; p.starSoulNode=" << ss_node << "\n"
        << "    if type(rawSkills)==\"table\" and #rawSkills>0 then\n"
        << "      local skCopy={}\n"
        << "      local slotCopy={}\n"
        << "      for i,sk in ipairs(rawSkills) do\n"
        << "        local entry={skill_id=sk.skill_id, skill_lv=sk.skill_lv, skill_slot=sk.skill_slot, type=0}\n"
        << "        skCopy[i]=entry\n"
        << "        if sk.skill_slot==1 or sk.skill_slot==2 or sk.skill_slot==206 or sk.skill_slot==601 then\n"
        << "          slotCopy[sk.skill_slot]=entry\n"
        << "        end\n"
        << "      end\n"
        << "      p.skills=skCopy\n"
        << "      p.skillSlotInfo=slotCopy\n"
        << "      local sc=0 for _ in pairs(slotCopy) do sc=sc+1 end\n"
        << "      note(\"lua-skills-set=\"..#skCopy..\" slots=\"..sc)\n"
        << "    end\n"
        << "  end\n"
        << "  boxes[box1][slot1]=guid\n"
        << "  if L_PetStore.data.petBoxIndex then L_PetStore.data.petBoxIndex[guid]={index=box1, slot=slot1} end\n"
        << "  note(\"lua-placed box=\"..box1..\" slot=\"..slot1..\" boxId=\"..boxId)\n"
        << "  -- Track local trial GUIDs and guard req_* RPCs so local GUIDs are never sent to server\n"
        << "  -- Prevent the missing-kibo dialog in the native UI\n"
        << "  local tg = rawget(_G, \"__trialKiboGuids\")\n"
        << "  if type(tg)~=\"table\" then tg = {}; rawset(_G, \"__trialKiboGuids\", tg) end\n"
        << "  tg[guid] = true\n"
        << "  note(\"guid=\"..tostring(guid)..\" cfg=\"..cfg..\" lv=\"..lv..\" feat=\"..feat..\" spec=\"..spec)\n"
        << "  if not rawget(_G, \"__trialKiboGuardV1\") then\n"
        << "    local guard={}\n"
        << "    rawset(_G, \"__trialKiboGuardV1\", guard)\n"
        << "    local function hasTrialGuid(val, depth)\n"
        << "      if depth > 3 or val == nil then return false end\n"
        << "      local t = type(val)\n"
        << "      if t == \"number\" then return tg[val] == true end\n"
        << "      if t == \"table\" then\n"
        << "        for k, v in pairs(val) do\n"
        << "          if tg[k] == true or hasTrialGuid(v, depth + 1) then return true end\n"
        << "        end\n"
        << "      end\n"
        << "      return false\n"
        << "    end\n"
        << "    local function wrapStore(store, storeName)\n"
        << "      if type(store)~=\"table\" then return 0 end\n"
        << "      local n = 0\n"
        << "      local targets = {store}\n"
        << "      local mt = getmetatable(store)\n"
        << "      if type(mt)==\"table\" and type(mt.__index)==\"table\" then targets[2] = mt.__index end\n"
        << "      for _, tbl in ipairs(targets) do\n"
        << "        for k, fn in pairs(tbl) do\n"
        << "          if type(k)==\"string\" and k:sub(1,4)==\"req_\" and type(fn)==\"function\" then\n"
        << "            local orig = fn\n"
        << "            tbl[k] = function(self, ...)\n"
        << "              local args = {...}\n"
        << "              for i = 1, #args do\n"
        << "                if hasTrialGuid(args[i], 0) then\n"
        << "                  if L_FlyMsgManager and L_FlyMsgManager.showNormalMsg then\n"
        << "                    pcall(function() L_FlyMsgManager:showNormalMsg(\"" << LuaEscape(g_text.Text("status.trial-controls", "Use the plugin buttons for local trial kibo")) << "\") end)\n"
        << "                  end\n"
        << "                  return\n"
        << "                end\n"
        << "              end\n"
        << "              return orig(self, ...)\n"
        << "            end\n"
        << "            guard[#guard+1]={target=tbl,key=k,original=orig,wrapper=tbl[k]}\n"
        << "            n = n + 1\n"
        << "          end\n"
        << "        end\n"
        << "      end\n"
        << "      return n\n"
        << "    end\n"
        << "    local w1 = wrapStore(L_PetStore, \"L_PetStore\")\n"
        << "    local w2 = wrapStore(L_FormationStore, \"L_FormationStore\")\n"
        << "    local w3 = wrapStore(L_HeroStore, \"L_HeroStore\")\n"
        << "    note(\"lua-guard-installed pet=\"..w1..\" form=\"..w2..\" hero=\"..w3)\n"
        << "  end\n"
        << "  if L_PetStore.call and L_PetStore.event then\n"
        << "    pcall(function() L_PetStore:call(L_PetStore.event.refreshPet, guid) end)\n"
        << "    pcall(function() L_PetStore:call(L_PetStore.event.refreshPetBox) end)\n"
        << "    pcall(function() L_PetStore:call(L_PetStore.event.refreshSinglePetBox, box1) end)\n"
        << "    pcall(function() L_PetStore:call(L_PetStore.event.refreshPetDatas) end)\n"
        << "    note(\"lua-events=sent\")\n"
        << "  end\n"
        << "  if L_UI and L_UI.getPage then\n"
        << "    local pg=L_UI:getPage(\"pagePetBox\")\n"
        << "    if type(pg)==\"table\" and pg.jumpToPetBoxIndex then\n"
        << "      pcall(function() pg:jumpToPetBoxIndex(box1) end)\n"
        << "      note(\"pagePetBox-jump=\"..tostring(box1))\n"
        << "    end\n"
        << "  end\n"
        << "  note(\"DONE\")\n"
        << "end)\n"
        << "if not ok then note(\"lua-err=\"..tostring(err)) end\n"
        << "if f then f:close() end\n";

    std::string lua_err;
    if (!RunLuaString(runtime, lua.str(), lua_err)) {
        SpawnNote("lua-dostring-fail=" + lua_err);
        return {Tr("trial.text-148", "Lua spawn failed: ") + lua_err};
    }
    const uint64_t g = ReadLoggedGuid();
    const auto spawn_log = g_files.Read(OutDir() + "\\spawn_status.txt").second;
    if (g == 0 || spawn_log.find("\nDONE\n") == std::string::npos) {
        // A Lua pcall can return normally without completing placement.
        if (g != 0) spawned_guids.push_back(g);
        if (spawn_log.find("FAIL bag-full-all-real") != std::string::npos)
            return {Tr("status.spawn-full", "The cottage is full of owned kibo. Free a slot before generating a trial kibo")};
        if (spawn_log.find("FAIL guid-exhausted") != std::string::npos)
            return {Tr("status.spawn-guid-exhausted", "No free trial GUID is available. Clear trial kibo before generating more")};
        return {Tr("status.spawn-failed", "Trial kibo generation failed. See out\\spawn_status.txt")};
    }
    {
        spawned_guids.push_back(g);
        if (species_id > 0) {
            const uint32_t use_lv = job.level > 0 ? job.level : 10U;
            const uint32_t use_feat = (job.write_feature != 0 && feature_id > 0) ? static_cast<uint32_t>(feature_id) : 3U;
            EnsureClonedPetInCSharpPetDic(runtime, g, 0, static_cast<uint32_t>(species_id), display_name, use_lv,
                                          use_feat, job.rank, special, job.attr_value, genes, SpawnNote, favor_lv, cmat,
                                          ss_stage, ss_node, job.wear_skin_id);
            SyncCSharpPetCombatAndAttrs(runtime, g, use_lv, job.dim_lv, species_skills, genes,
                                        std::string(kOutDir) + "\\spawn_status.txt", ss_stage, ss_node,
                                        job.wear_skin_id, job.talent_ids, display_name);
        }
    }
    return {LocalizedStatus("status.spawned", "Generated trial kibo with six attributes and {0} skills. See out\\spawn_status.txt", {std::to_string(species_skills.size())})};
}

void MergeOwnedNamesIntoPetFile(const std::vector<Owned>& pets) {
    const std::string pet_path = std::string(kOutDir) + "\\pet.txt";
    const std::string names_path = std::string(kOutDir) + "\\pet_names.txt";
    trial_kibo::FileInput in(g_files, pet_path);
    if (!in) return;
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    in.close();
    std::unordered_map<int32_t, std::string> owned_names;
    for (const auto& pet : pets) {
        if (pet.config_id != 0 && !pet.name.empty()) owned_names.emplace(pet.config_id, pet.name);
    }
    std::istringstream stream(content);
    std::string line;
    std::ostringstream out;
    bool first = true;
    int filled = 0;
    int total = 0;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (first) {
            out << line << '\n';
            first = false;
            continue;
        }
        if (line.empty()) continue;
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        const int32_t id = std::atoi(line.substr(0, tab).c_str());
        std::string name = line.substr(tab + 1);
        if (!UsableDisplayName(name)) {
            if (const auto it = owned_names.find(id); it != owned_names.end()) name = it->second;
        }
        if (UsableDisplayName(name)) ++filled;
        ++total;
        out << id << '\t' << name << '\n';
    }
    const auto text = out.str();
    trial_kibo::FileOutput pet_out(g_files, pet_path, std::ios::trunc | std::ios::binary);
    if (pet_out) pet_out << text;
    trial_kibo::FileOutput names_out(g_files, names_path, std::ios::trunc | std::ios::binary);
    if (names_out) names_out << text;
    (void)filled;
    (void)total;
}

std::vector<std::string> Dump(Context& runtime) {

    { trial_kibo::FileOutput reset(g_files, std::string(kOutDir) + "\\dump_status.txt", std::ios::trunc); }
    std::vector<Owned> pets;
    std::string error;
    std::vector<std::string> lines;
    if (LoadOwned(runtime, pets, error)) {
        WriteOwned(pets);
        lines.push_back(LocalizedStatus("status.owned-exported", "owned_pets.txt: {0} kibo {1}", {std::to_string(pets.size()), error}));
        error.clear();
    } else {
        lines.push_back(error);
    }
    std::string dna;
    std::string feature;
    std::string species;
    DumpTable(runtime, "TDPetTable", "pet.txt", false, species);
    DumpTable(runtime, "TDPetDnaTable", "pet_dna.txt", false, dna);
    DumpTable(runtime, "TDPetFeatureTable", "pet_feature.txt", true, feature);
    MergeOwnedNamesIntoPetFile(pets);
    WriteSpecialTable();
    lines.push_back(species);
    lines.push_back(dna);
    lines.push_back(feature);
    lines.push_back(AuditAllPetSkills(runtime));
    lines.push_back(Tr("trial.text-152", "special.txt wrote appearance types 0-5"));
    lines.push_back(std::string(Tr("trial.text-153", "Directory ")) + kOutDir);
    lines.push_back(Tr("trial.text-154", "Enter species, feature and genes as name:level:position"));
    return lines;
}

std::vector<std::string> ProbeLuaAndPet(Context& runtime) {

    const std::string out_path = std::string(kOutDir) + "\\lua_probe.txt";
    trial_kibo::FileOutput out(g_files, out_path, std::ios::trunc | std::ios::binary);
    if (!out) return {Tr("trial.text-155", "Cannot write lua_probe.txt")};
    out << "=== C# PetStore Box 15 & Real Pet Sample ===\n";
    std::string err;
    if (auto* store = PetStore(runtime, err); PlausibleObject(store)) {
        Object* owned = nullptr;
        Object* boxes = nullptr;
        ReadObject(runtime, store, "ownPetDic", owned);
        ReadObject(runtime, store, "petBoxDict", boxes);
        out << "ownPetDic.count=" << DictionaryCount(runtime, owned) << "\n";
        Object* box_map = DictionaryValue(runtime, boxes);
        if (PlausibleObject(box_map)) {
            Object* box15 = nullptr;
            if (DictionaryFindObject(runtime, box_map, 15, box15)) {
                Object* slots = DictionaryValue(runtime, box15);
                out << "box[15] slots.count=" << DictionaryCount(runtime, slots) << "\n";
                for (uint32_t s = 18; s < 25; ++s) {
                    uint64_t g = 0;
                    if (SlotGuid(runtime, slots, s, g)) {
                        out << "  slot[" << s << "] guid=" << g;
                        if (Object* p = FindOwnedPetObject(runtime, g); PlausibleObject(p)) {
                            int32_t cfg = 0, lv = 0;
                            uint32_t box_id = 0, type = 0, grade = 0, base_lv = 0, feat = 0;
                            ReadI32(runtime, p, "configId", cfg);
                            ReadI32(runtime, p, "lv", lv);
                            ReadU32(runtime, p, "boxId", box_id);
                            ReadU32(runtime, p, "type", type);
                            ReadU32(runtime, p, "grade", grade);
                            ReadU32(runtime, p, "baseLv", base_lv);
                            ReadU32(runtime, p, "feature", feat);
                            Object* ad = nullptr;
                            ReadObject(runtime, p, "attrDict", ad);
                            out << " cfg=" << cfg << " lv=" << lv << " baseLv=" << base_lv << " boxId=" << box_id
                                << " type=" << type << " grade=" << grade << " feat=" << feat
                                << " attrs=" << DictionaryCount(runtime, ad);
                        }
                        out << "\n";
                    }
                }
            }
        }
    } else {
        out << "PetStore err: " << err << "\n";
    }
    out << "\n=== LuaManager.DoString Probe ===\n" << std::flush;
    out.close();

    auto* lua_mgr = runtime.FindClassAnyImage("Lens.Framework.Managers", "LuaManager");
    const auto* do_string = lua_mgr != nullptr ? runtime.FindMethodBySignature(lua_mgr, "DoString", {"System.String"}) : nullptr;
    if (do_string == nullptr) {
        trial_kibo::FileOutput app(g_files, out_path, std::ios::app | std::ios::binary);
        if (app) app << "LuaManager.DoString(string) not found\n" << std::flush;
        return {Tr("trial.text-156", "LuaManager.DoString not found")};
    }

    static const char* kLuaBody = R"LUA(
if not f then return end
local function log(s) f:write(tostring(s) .. "\n"); f:flush() end
local function dump_tbl(t, depth)
    if type(t) ~= "table" then return tostring(t) end
    if depth <= 0 then return "{...}" end
    local parts = {}
    local n = 0
    for k, v in pairs(t) do
        n = n + 1
        if n > 16 then table.insert(parts, "..."); break end
        table.insert(parts, tostring(k) .. "=" .. dump_tbl(v, depth - 1))
    end
    table.sort(parts)
    return "{" .. table.concat(parts, ", ") .. "}"
end
local ok, err = pcall(function()
    local realGuid = L_PetStore.data.petBoxList[16][21]
    local trialGuid = L_PetStore.data.petBoxList[20][1]
    log("realGuid=" .. tostring(realGuid) .. " trialGuid=" .. tostring(trialGuid))
    for _, pair in ipairs({{"REAL", realGuid}, {"TRIAL", trialGuid}}) do
        local tag, g = pair[1], pair[2]
        if g and g ~= 0 then
            local p = L_PetStore.data.petList[g]
            log("=== " .. tag .. " (" .. tostring(g) .. ") ===")
            if p then
                log("  p.skills=" .. dump_tbl(p.skills, 2))
                log("  p.skillSlotInfo=" .. dump_tbl(p.skillSlotInfo, 2))
            end
            for _, fn in ipairs({"getPetSkills", "getNewSkillSlotInfo", "getPetPropertyInherentSkills", "getPetPropertyMap", "getPetProperty", "getCsPetData"}) do
                if L_PetStore[fn] then
                    local ok2, r1, r2 = pcall(function() return L_PetStore[fn](L_PetStore, g) end)
                    log("  " .. fn .. " -> " .. (ok2 and (dump_tbl(r1, 2) .. (r2 ~= nil and (" | " .. dump_tbl(r2, 2)) or "")) or ("ERR:" .. tostring(r1))))
                end
            end
        end
    end
end)
if not ok then log("LUA ERR: " .. tostring(err)) end
f:close()
)LUA";

    const std::string full_probe = LuaLogPreamble(out_path) + kLuaBody;
    Object* script_str = runtime.Functions().il2cpp_string_new(full_probe.c_str());
    // Non-generic reference parameter in il2cpp_runtime_invoke takes Il2CppObject* directly (not &script_str).
    void* args[]{script_str};
    Object* exc = nullptr;
    const bool invoked = InvokeDone(runtime, do_string, nullptr, args, &exc);
    CollectLuaLogs(runtime);
    if (!invoked) {
        trial_kibo::FileOutput app(g_files, out_path, std::ios::app | std::ios::binary);
        if (app) app << "DoString failed: " << (exc != nullptr ? ManagedText(runtime, exc) : "unknown") << "\n";
        return {Tr("trial.text-157", "LuaManager.DoString failed. See out\\lua_probe.txt")};
    }
    return {Tr("trial.text-158", "Lua and owned kibo diagnostics saved to out\\lua_probe.txt")};
}

bool ClearTrialPets(Context& runtime, Plugin& plugin, bool uninstall_guard) {
    if (plugin.local_mount_owned) {
        auto* play = runtime.FindClassAnyImage("Azur.Gameplay.Core.Play", "AzurPlay");
        auto* plays = StaticObject(runtime, play, "m_AzurPlaysDict");
        Object* mount = DictionaryValueByClass(runtime, plays, "MountManager");
        if (!PlausibleObject(mount)) {
            auto* world = runtime.FindClassAnyImage("Lens.Gameplay.Modules.Azur", "AzurWorld");
            mount = StaticObject(runtime, world, "<mountMgr>k__BackingField");
        }
        if (!PlausibleObject(mount)) return false;
        auto* klass = runtime.Functions().il2cpp_object_get_class(mount);
        const auto* leave = runtime.FindMethod(klass, "LeaveLocalMount", 2);
        bool immediate = true;
        void* args[]{nullptr, &immediate};
        Object* exception{};
        if (!leave || !InvokeDone(runtime, leave, mount, args, &exception)) return false;
        plugin.local_mount_owned = false;
    }
    bool restored = false;
    RestoreOriginalFormation(runtime, &restored);
    if (!restored) return false;
    if (!RemoveFromLuaPetStore(runtime, plugin.spawned_guids, uninstall_guard)) return false;
    std::string error;
    if (!plugin.spawned_guids.empty()) {
        auto* store = PetStore(runtime, error);
        Object* dictionary{};
        trial_kibo::FileOutput log(g_files, OutDir() + "\\clear_status.txt", std::ios::app);
        if (!PlausibleObject(store) || !ReadObject(runtime, store, "petDic", dictionary) || !PlausibleObject(dictionary)) {
            log << "FAIL native-pet-store-unavailable\n";
            return false;
        }
        for (const auto guid : plugin.spawned_guids)
            if (!DictionaryRemoveU64(runtime, dictionary, guid)) {
                log << "FAIL native-remove guid=" << guid << '\n';
                return false;
            }
    }
    plugin.spawned_guids.clear();
    plugin.auto_mount_appearance = false;
    plugin.mount_void_rescue = false;
    if (uninstall_guard) plugin.game_state_touched = false;
    return true;
}

CabbirdStatusV1 CABBIRD_CALL CleanupRuntime(void* raw, const CabbirdIl2CppApiV1* api) noexcept {
    try {
        if (!api || api->struct_size < sizeof(*api) || api->api_version != 1)
            return Fail(CABBIRD_STATUS_V1_UNAVAILABLE);
        Context runtime(*api);
        return ClearTrialPets(runtime, *static_cast<Plugin*>(raw), true) ? Ok() : Fail(CABBIRD_STATUS_V1_FAILED);
    } catch (...) { return Fail(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdStatusV1 CABBIRD_CALL Cleanup(void* raw) noexcept {
    try {
        auto& plugin = *static_cast<Plugin*>(raw);
        plugin.pending = {};
        plugin.auto_mount_appearance = false;
        plugin.mount_void_rescue = false;
        if (!plugin.game_state_touched && plugin.spawned_guids.empty() && !plugin.local_mount_owned) return Ok();
        return plugin.il2cpp->with_runtime(plugin.il2cpp->user, CleanupRuntime, &plugin);
    } catch (...) { return Fail(CABBIRD_STATUS_V1_FAILED); }
}

CabbirdStatusV1 CABBIRD_CALL OnRuntime(void* raw, const CabbirdIl2CppApiV1* api) noexcept {
    struct ExportAfter { ~ExportAfter() { g_files.ScheduleFlush(); } } export_after;
    try {
        auto& plugin = *static_cast<Plugin*>(raw);
        if (api == nullptr || api->struct_size < sizeof(*api) || api->api_version != 1) return Fail(CABBIRD_STATUS_V1_UNAVAILABLE);
        Context runtime(*api);
        Job job;
        {
            std::lock_guard<std::recursive_mutex> lock(plugin.gate);
            job = plugin.pending;
            plugin.pending.kind = 0;
            if (job.kind == 2 || job.kind == 5 || job.kind == 6 || job.kind == 7)
                plugin.game_state_touched = true;
        }
        if (job.kind == 1) {
            SetLines(plugin, Dump(runtime));
            std::lock_guard<std::recursive_mutex> lock(plugin.gate);
            plugin.catalog_loaded = 0;
        } else if (job.kind == 2) {
            SetLines(plugin, SpawnViaLua(runtime, job, plugin.spawned_guids));
        } else if (job.kind == 3) {
            if (plugin.spawned_guids.empty()) {
                if (const uint64_t logged = ReadLoggedGuid(); logged != 0) plugin.spawned_guids.push_back(logged);
            }
            const size_t n = plugin.spawned_guids.size();
            if (!ClearTrialPets(runtime, plugin, false)) {
                SetLines(plugin, {Tr("status.clear-failed", "Trial kibo cleanup failed. See out\\clear_status.txt and out\\restore_status.txt")});
                return Ok();
            }
            SetLines(plugin, {LocalizedStatus("status.formation-cleared", "Cleared {0} trial kibo and restored the original kibo", {std::to_string(n)})});
        } else if (job.kind == 4) {
            SetLines(plugin, ProbeLuaAndPet(runtime));
        } else if (job.kind == 5) {
            const uint64_t target_guid = plugin.spawned_guids.empty() ? 0 : plugin.spawned_guids.back();
            SetLines(plugin, EquipTrialPetToCurrentHero(runtime, job, target_guid));
        } else if (job.kind == 6) {
            const uint64_t target_guid = plugin.spawned_guids.empty() ? 0 : plugin.spawned_guids.back();
            bool started_ride = false;
            bool dismounted = false;
            bool rescue_valid = false;
            float rescue_pos[3]{};
            float rescue_rot[4]{0.f, 0.f, 0.f, 1.f};
            SetLines(plugin, MountTrialPetLocally(runtime, job, target_guid, &started_ride, rescue_pos, rescue_rot,
                                                  &rescue_valid, &dismounted));
            std::lock_guard<std::recursive_mutex> lock(plugin.gate);
            if (started_ride) plugin.local_mount_owned = true;
            else if (dismounted) plugin.local_mount_owned = false;
            if (started_ride) {
                if (rescue_valid) {
                    plugin.mount_rescue_valid = true;
                    for (int i = 0; i < 3; ++i) plugin.mount_rescue_pos[i] = rescue_pos[i];
                    for (int i = 0; i < 4; ++i) plugin.mount_rescue_rot[i] = rescue_rot[i];
                    // Fast-poll rescue (every 20ms, up to ~0.6s) so async mount entity is relocated on the very first frame it spawns.
                    plugin.mount_void_rescue = true;
                    plugin.mount_void_retries = 30;
                    plugin.mount_void_timer = 0.02;  // check immediately next tick
                }
                const uint32_t sp = job.write_special != 0 ? EncodeSpecial(job.color, job.flash, job.colorful) : 0U;
                if (sp == 2 || sp == 3 || sp == 4 || sp == 5) {
                    plugin.auto_mount_appearance = true;
                    plugin.auto_mount_retries = 48;
                    plugin.auto_mount_timer = -0.85;  // wait ~1.0s so mount pose settles before flash detach/reattach
                    plugin.auto_mount_job = job;
                } else {
                    plugin.auto_mount_appearance = false;
                }
            } else {
                plugin.auto_mount_appearance = false;
                plugin.mount_void_rescue = false;
            }
        } else if (job.kind == 7) {
            SetLines(plugin, ApplyMountFlashAppearance(runtime, job));
        } else if (job.kind == 8) {
            bool applied = false;
            ApplyMountFlashAppearance(runtime, job, &applied);
            std::lock_guard<std::recursive_mutex> lock(plugin.gate);
            if (applied || --plugin.auto_mount_retries <= 0) {
                plugin.auto_mount_appearance = false;
                if (applied) plugin.lines = {Tr("trial.text-160", "Mount ready with appearance synced. Click again to dismount")};
            }
        } else if (job.kind == 9) {
            bool still_void = true;
            float px = 0, py = 0, pz = 0, qx = 0, qy = 0, qz = 0, qw = 1;
            bool valid = false;
            {
                std::lock_guard<std::recursive_mutex> lock(plugin.gate);
                valid = plugin.mount_rescue_valid;
                px = plugin.mount_rescue_pos[0];
                py = plugin.mount_rescue_pos[1];
                pz = plugin.mount_rescue_pos[2];
                qx = plugin.mount_rescue_rot[0];
                qy = plugin.mount_rescue_rot[1];
                qz = plugin.mount_rescue_rot[2];
                qw = plugin.mount_rescue_rot[3];
            }
            if (valid)
                RescueMountFromVoid(runtime, px, py, pz, qx, qy, qz, qw, &still_void);
            bool give_up_rollback = false;
            {
                std::lock_guard<std::recursive_mutex> lock(plugin.gate);
                if (!still_void || --plugin.mount_void_retries <= 0) {
                    plugin.mount_void_rescue = false;
                    if (!still_void) {
                        plugin.lines = {Tr("trial.text-161", "Mount position recovered. Click again to dismount")};
                    } else {
                        give_up_rollback = true;
                        plugin.auto_mount_appearance = false;
                    }
                }
            }
            if (give_up_rollback) {
                // Mount entity never spawned (mid==0) after retries -> call LeaveLocalMount to restore hero cleanly!
                auto* play_cls = runtime.FindClassAnyImage("Azur.Gameplay.Core.Play", "AzurPlay");
                auto* plays = play_cls != nullptr ? StaticObject(runtime, play_cls, "m_AzurPlaysDict") : nullptr;
                Object* mm = DictionaryValueByClass(runtime, plays, "MountManager");
                if (PlausibleObject(mm)) {
                    auto* mm_cls = runtime.Functions().il2cpp_object_get_class(mm);
                    if (const auto* leave_fn = runtime.FindMethod(mm_cls, "LeaveLocalMount", 2)) {
                        bool imm = true;
                        void* largs[]{nullptr, &imm};
                        Object* exc = nullptr;
                        if (InvokeDone(runtime, leave_fn, mm, largs, &exc)) plugin.local_mount_owned = false;
                    }
                }
                SetLines(plugin, {Tr("trial.text-162", "Mount has no entity (mid=0); dismounted to recover the character. See out\\mount_status.txt")});
            }
        } else if (job.kind == 10) {
            SetLines(plugin, TickOrFillLocalTrialPetSp(runtime, 1, 0.0, true));
        } else if (job.kind == 11) {
            TickOrFillLocalTrialPetSp(runtime, 0, 0.25, false);
        } else if (job.kind == 12) {
            SetLines(plugin, TickOrFillLocalTrialPetSp(runtime, 2, 0.0, true));
        } else if (job.kind == 13) {
            SetLines(plugin, RestoreOriginalFormation(runtime));
        }
        return Ok();
    } catch (...) {
        return Fail(CABBIRD_STATUS_V1_FAILED);
    }
}

void Queue(Plugin& plugin, int kind, bool from_picker, uint32_t equip_slot);

void CABBIRD_CALL Update(void* raw, double dt) noexcept {
    try {
        auto& plugin = *static_cast<Plugin*>(raw);
        Job job;
        {
            std::lock_guard<std::recursive_mutex> lock(plugin.gate);
            if (plugin.busy) return;
            if (plugin.pending.kind == 0) {
                const double step = (dt > 0.0 && dt < 1.0) ? dt : 0.016;
                // Optional foreground-only hotkeys: F6=Mount/Dismount, F7=Fill Q SP, F8=Trigger Boss Break
                if (plugin.ui_state.enable_hotkeys != 0) {
                    DWORD fg_pid = 0;
                    if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &fg_pid);
                    if (fg_pid == GetCurrentProcessId()) {
                        static constexpr int kVks[3] = {VK_F6, VK_F7, VK_F8};
                        static constexpr int kKinds[3] = {6, 10, 12};
                        for (int i = 0; i < 3; ++i) {
                            const bool down = (GetAsyncKeyState(kVks[i]) & 0x8000) != 0;
                            const bool edge = down && !plugin.hk_prev[i];
                            plugin.hk_prev[i] = down;
                            if (edge && plugin.pending.kind == 0) {
                                Queue(plugin, kKinds[i], true, 0);
                            }
                        }
                    } else {
                        plugin.hk_prev[0] = plugin.hk_prev[1] = plugin.hk_prev[2] = false;
                    }
                }
                if (plugin.pending.kind != 0) {
                    // Hotkey queued a job; proceed to execute below.
                } else if (plugin.mount_void_rescue && plugin.mount_rescue_valid) {
                    plugin.mount_void_timer += step;
                    if (plugin.mount_void_timer >= 0.02) {
                        plugin.mount_void_timer = 0.0;
                        plugin.pending = {};
                        plugin.pending.kind = 9;
                    } else {
                        return;
                    }
                } else if (plugin.auto_mount_appearance) {
                    plugin.auto_mount_timer += step;
                    if (plugin.auto_mount_timer < 0.15) return;
                    plugin.auto_mount_timer = 0.0;
                    plugin.pending = plugin.auto_mount_job;
                    plugin.pending.kind = 8;
                } else if (plugin.ui_state.auto_local_sp != 0 && !plugin.spawned_guids.empty()) {
                    plugin.local_sp_timer += step;
                    if (plugin.local_sp_timer < 0.25) return;
                    plugin.local_sp_timer = 0.0;
                    plugin.pending = {};
                    plugin.pending.kind = 11;
                } else {
                    return;
                }
            }
            job = plugin.pending;
            plugin.busy = true;
        }
        const auto status = plugin.il2cpp->with_runtime(plugin.il2cpp->user, OnRuntime, &plugin);
        if (!Succeeded(status)) SetLines(plugin, {Tr("trial.text-163", "IL2CPP call did not enter the game thread")});
        std::lock_guard<std::recursive_mutex> lock(plugin.gate);
        plugin.busy = false;
    } catch (...) {
        auto& plugin = *static_cast<Plugin*>(raw);
        std::lock_guard<std::recursive_mutex> lock(plugin.gate);
        plugin.busy = false;
    }
}

void SyncManualFields(UiState& form) {
    // Picker selections use authoritative numeric IDs directly so duplicate names
    // (e.g. 531053 vs 531159 鲁莽) never collide on reverse lookup.
    if (form.species_id > 0) {
        CopyText(form.species, sizeof(form.species), std::to_string(form.species_id));
    } else {
        form.species[0] = '\0';
    }
    if (form.feature_id > 0) {
        form.write_feature = 1;
        CopyText(form.feature, sizeof(form.feature), std::to_string(form.feature_id));
    } else {
        form.write_feature = 0;
        form.feature[0] = '\0';
    }
    if (!form.selected_genes.empty()) {
        std::string built;
        for (size_t i = 0; i < form.selected_genes.size(); ++i) {
            const auto& gene = form.selected_genes[i];
            if (i != 0) built += ',';
            // Real pets store 1-based pos (1..4).
            built += std::to_string(gene.id) + ':' + std::to_string(gene.level) + ':' + std::to_string(i + 1);
        }
        CopyText(form.genes, sizeof(form.genes), built);
        form.write_genes = 1;
    } else {
        form.write_genes = 0;
        form.genes[0] = '\0';
    }
    if (form.special_mode >= 0) {
        form.write_special = 1;
        form.flash = (form.special_mode == 2 || form.special_mode == 3 || form.special_mode == 5) ? 1 : 0;
        form.color = (form.special_mode == 1 || form.special_mode == 3) ? 1 : 0;
        form.colorful = (form.special_mode == 4 || form.special_mode == 5) ? 1 : 0;
    } else {
        form.write_special = 0;
    }
}

void Queue(Plugin& plugin, int kind, bool from_picker = true, uint32_t equip_slot = 0) {
    std::lock_guard<std::recursive_mutex> lock(plugin.gate);
    if (plugin.busy) return;
    auto& form = plugin.ui_state;
    if (from_picker && (kind == 2 || kind == 5 || kind == 6 || kind == 7)) SyncManualFields(form);
    Job job{};
    job.kind = kind;
    job.seed_index = 0;
    job.level = (form.level >= 1 && form.level <= 90) ? form.level : 10U;
    job.rank = 0;
    job.favor_lv = (form.favor_lv >= 1 && form.favor_lv <= 10) ? form.favor_lv : 1U;
    job.star_soul_stage = (form.star_soul_stage >= 1 && form.star_soul_stage <= 6) ? form.star_soul_stage : 1U;
    const uint32_t ss_max = StarSoulMaxNode(job.star_soul_stage);
    job.star_soul_node = (form.star_soul_node >= 1 && form.star_soul_node <= ss_max) ? form.star_soul_node : 1U;
    job.wear_skin_id = form.wear_skin_id;
    for (int i = 0; i < 3; ++i) job.talent_ids[i] = form.talent_ids[i];
    job.attr_value = 0;
    job.star_color_id = form.star_color_id;
    job.equip_slot = equip_slot;
    job.target_box = form.target_box <= 20 ? form.target_box : 0U;
    job.target_slot = form.target_slot <= 30 ? form.target_slot : 0U;
    for (int i = 0; i < 6; ++i) job.dim_lv[i] = form.dim_lv[i];
    job.write_feature = form.write_feature;
    job.write_genes = form.write_genes;
    job.write_special = form.write_special;
    job.flash = form.flash;
    job.color = form.color;
    job.colorful = form.colorful;
    job.auto_local_sp = form.auto_local_sp;
    job.enable_hotkeys = form.enable_hotkeys;
    job.special = EncodeSpecial(job.color, job.flash, job.colorful);
    std::memcpy(job.species, form.species, sizeof(job.species));
    std::memcpy(job.feature, form.feature, sizeof(job.feature));
    std::memcpy(job.genes, form.genes, sizeof(job.genes));
    std::memcpy(job.custom_name, form.custom_name, sizeof(job.custom_name));
    plugin.pending = job;
}

bool PickButton(const CabbirdUiServiceV1* ui, const std::string& label, float width, bool selected) {
    if (ui == nullptr) return false;
    if (Has(ui, offsetof(CabbirdUiServiceV1, button_selected), sizeof(ui->button_selected)) && ui->button_selected != nullptr)
        return ui->button_selected(ui->user, StringView(label), width, 0.0f, selected ? 1 : 0, 1) != 0;
    return ui->button != nullptr && ui->button(ui->user, StringView(label), width, 0.0f) != 0;
}

void SameLine(const CabbirdUiServiceV1* ui) {
    if (ui != nullptr && Has(ui, offsetof(CabbirdUiServiceV1, same_line), sizeof(ui->same_line)) && ui->same_line != nullptr)
        ui->same_line(ui->user, 0.0f, 6.0f);
}

void EnsureCatalog(Plugin& plugin) {
    if (plugin.catalog_loaded != 0) return;
    plugin.catalog_loaded = 1;
    plugin.pet_catalog = LoadCatalogFile("pet_names.txt", false);
    if (plugin.pet_catalog.empty()) plugin.pet_catalog = LoadCatalogFile("pet.txt", false);
    // Tag rideable/flying pets from out\mount_list.txt if present
    {
        std::unordered_map<int32_t, int32_t> mount_tags;
        trial_kibo::FileInput min(g_files, std::string(kOutDir) + "\\mount_list.txt");
        std::string line;
        bool hdr = true;
        while (std::getline(min, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && static_cast<unsigned char>(line[0]) == 0xEF && line.size() >= 3) line = line.substr(3);
            if (hdr) { hdr = false; continue; }
            const auto t1 = line.find('\t');
            if (t1 == std::string::npos) continue;
            const int32_t id = std::atoi(line.substr(0, t1).c_str());
            const auto t2 = line.find('\t', t1 + 1);
            const auto t3 = t2 != std::string::npos ? line.find('\t', t2 + 1) : std::string::npos;
            const int32_t air = t3 != std::string::npos ? std::atoi(line.substr(t3 + 1).c_str()) : 0;
            if (id > 0) mount_tags[id] = (air == 2 || air == 6) ? 2 : 1;
        }
        for (auto& entry : plugin.pet_catalog) {
            if (const auto it = mount_tags.find(entry.id); it != mount_tags.end()) entry.mount_tag = it->second;
        }
    }
    // Load main element, battle role & official pokedex flag (show==1) from out\pet_meta.txt
    // Removes 43 unreleased/NPC/tower/human placeholder entries so only the 215 real playable kibos appear.
    {
        struct MetaRow { int32_t elem; int32_t tag; int32_t show; };
        std::unordered_map<int32_t, MetaRow> meta;
        trial_kibo::FileInput min(g_files, std::string(kOutDir) + "\\pet_meta.txt");
        std::string line;
        bool hdr = true;
        while (std::getline(min, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && static_cast<unsigned char>(line[0]) == 0xEF && line.size() >= 3) line = line.substr(3);
            if (hdr) { hdr = false; continue; }
            const auto t1 = line.find('\t');
            if (t1 == std::string::npos) continue;
            const auto t2 = line.find('\t', t1 + 1);
            if (t2 == std::string::npos) continue;
            const auto t3 = line.find('\t', t2 + 1);
            const int32_t id = std::atoi(line.substr(0, t1).c_str());
            const int32_t elem = std::atoi(line.substr(t1 + 1, t2 - t1 - 1).c_str());
            const int32_t tag = std::atoi(t3 == std::string::npos ? line.substr(t2 + 1).c_str()
                                                                  : line.substr(t2 + 1, t3 - t2 - 1).c_str());
            const int32_t show = t3 == std::string::npos ? 1 : std::atoi(line.substr(t3 + 1).c_str());
            if (id > 0) meta[id] = {elem, tag, show};
        }
        if (!meta.empty()) {
            std::vector<CatalogEntry> filtered;
            filtered.reserve(plugin.pet_catalog.size());
            for (auto& entry : plugin.pet_catalog) {
                if (const auto it = meta.find(entry.id); it != meta.end()) {
                    if (it->second.show == 0) continue;
                    entry.elem = it->second.elem;
                    entry.battle_tag = it->second.tag;
                }
                filtered.push_back(std::move(entry));
            }
            plugin.pet_catalog = std::move(filtered);
        }
    }
    plugin.dna_catalog = LoadCatalogFile("pet_dna.txt", true);
    std::sort(plugin.dna_catalog.begin(), plugin.dna_catalog.end(), [](const CatalogEntry& a, const CatalogEntry& b) {
        if (a.rarity != b.rarity) return a.rarity > b.rarity;
        return a.id < b.id;
    });
    plugin.feature_catalog = LoadCatalogFile("pet_feature.txt", false);
    plugin.skin_catalog.clear();
    {
        trial_kibo::FileInput sin(g_files, std::string(kOutDir) + "\\pet_skins.txt");
        std::string line;
        bool hdr = true;
        while (std::getline(sin, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (hdr) { hdr = false; continue; }
            const auto t1 = line.find('\t');
            if (t1 == std::string::npos) continue;
            const auto t2 = line.find('\t', t1 + 1);
            if (t2 == std::string::npos) continue;
            const auto t3 = line.find('\t', t2 + 1);
            if (t3 == std::string::npos) continue;
            SkinEntry se{};
            se.id = std::atoi(line.substr(0, t1).c_str());
            se.kibo_id = std::atoi(line.substr(t1 + 1, t2 - t1 - 1).c_str());
            se.is_normal = std::atoi(line.substr(t2 + 1, t3 - t2 - 1).c_str());
            se.name = line.substr(t3 + 1);
            if (se.id > 0) plugin.skin_catalog.push_back(std::move(se));
        }
    }
    plugin.talent_catalog.clear();
    {
        trial_kibo::FileInput tin(g_files, std::string(kOutDir) + "\\home_talents.txt");
        std::string line;
        bool hdr = true;
        while (std::getline(tin, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (hdr) { hdr = false; continue; }
            const auto t1 = line.find('\t');
            if (t1 == std::string::npos) continue;
            const auto t2 = line.find('\t', t1 + 1);
            if (t2 == std::string::npos) continue;
            TalentEntry te{};
            te.id = std::atoi(line.substr(0, t1).c_str());
            te.lv = std::atoi(line.substr(t1 + 1, t2 - t1 - 1).c_str());
            te.name = line.substr(t2 + 1);
            if (te.id > 0) plugin.talent_catalog.push_back(std::move(te));
        }
    }
    SyncPicker(plugin, plugin.ui_state);
}

void SyncPicker(Plugin& plugin, UiState& form) {
    if (form.picker_synced != 0) return;
    form.picker_synced = 1;
    if (form.species[0] != '\0') {
        char* end = nullptr;
        const auto id = std::strtol(form.species, &end, 10);
        if (*end == '\0' && id > 0) form.species_id = id;
        else for (const auto& entry : plugin.pet_catalog) {
            if (entry.name != form.species) continue;
            form.species_id = entry.id;
            break;
        }
    }
    if (form.species_id == 0 && !plugin.pet_catalog.empty()) {
        form.species_id = plugin.pet_catalog.front().id;
        CopyText(form.species, sizeof(form.species), plugin.pet_catalog.front().name);
    }
    if (form.feature[0] != '\0') {
        char* end = nullptr;
        const auto id = std::strtol(form.feature, &end, 10);
        if (*end == '\0' && id > 0) form.feature_id = id;
        else for (const auto& entry : plugin.feature_catalog) {
            if (entry.name != form.feature) continue;
            form.feature_id = entry.id;
            break;
        }
    }
    if (form.feature_id == 0 && !plugin.feature_catalog.empty()) {
        form.feature_id = plugin.feature_catalog.front().id;
        CopyText(form.feature, sizeof(form.feature), plugin.feature_catalog.front().name);
    }
    if (form.genes[0] != '\0' && form.selected_genes.empty()) {
        std::vector<Gene> parsed;
        std::string error;
        if (ParseGenes(form.genes, LoadNameTable("pet_dna.txt"), parsed, error)) {
            for (const auto& gene : parsed) {
                if (form.selected_genes.size() == 12) break;
                form.selected_genes.push_back(SelectedGeneState{static_cast<int32_t>(gene.id), std::min(gene.level, 10U)});
            }
        }
    }
}

void SyncLegacyPreset(Plugin& plugin, UiState& form) {
    // Legacy files retain the exact manual inputs, including gene positions.
    UiState picker = form;
    picker.species_id = 0;
    picker.feature_id = 0;
    picker.selected_genes.clear();
    picker.picker_synced = 0;
    SyncPicker(plugin, picker);
    form.species_id = picker.species_id;
    form.feature_id = form.write_feature != 0 ? picker.feature_id : 0;
    form.selected_genes = std::move(picker.selected_genes);
    form.picker_synced = 1;
}

void CABBIRD_CALL RefreshTables(void* raw, CabbirdGenerationHandleV1) noexcept {
    try {
        auto overrides = g_files.ReadTableOverrides();
        auto& plugin = *static_cast<Plugin*>(raw);
        std::lock_guard lock(plugin.gate);
        g_files.PublishTableOverrides(std::move(overrides));
        plugin.catalog_loaded = 0;
    } catch (...) {}
}

void CABBIRD_CALL LoadPreset(void* raw, CabbirdGenerationHandleV1 task) noexcept {
    try {
        auto& plugin = *static_cast<Plugin*>(raw);
        size_t slot;
        UiState preset;
        bool stored;
        {
            std::lock_guard lock(plugin.gate);
            if (plugin.preset_load.id != task.id) return;
            slot = plugin.preset_load_slot;
            stored = !plugin.presets[slot].is_null();
            if (stored) preset = DecodeState(plugin.presets[slot]);
        }
        const bool imported = LoadCfgFromPath(PresetPath(slot), preset);
        std::lock_guard lock(plugin.gate);
        if (plugin.preset_load.id != task.id) return;
        plugin.preset_load = {};
        if (imported) {
            EnsureCatalog(plugin);
            SyncLegacyPreset(plugin, preset);
            plugin.presets[slot] = EncodeState(preset);
            plugin.presets_dirty = true;
        }
        if (imported || stored) {
            plugin.ui_state = std::move(preset);
            SaveSettings(plugin);
        } else {
            SetLines(plugin, {LocalizedStatus("preset.empty", "Preset {0} is empty", {std::to_string(slot + 1)})});
        }
    } catch (...) {}
}

std::string CatalogLabel(const std::vector<CatalogEntry>& catalog, int32_t id, const std::string& fallback) {
    if (const auto* entry = FindCatalog(catalog, id)) return entry->name;
    return fallback;
}

void DrawPicker(Plugin& plugin) {
    const auto* ui = plugin.ui;
    auto& form = plugin.ui_state;
    const bool numbers = Has(ui, offsetof(CabbirdUiServiceV1, input_uint32), sizeof(ui->input_uint32)) && ui->input_uint32 != nullptr;
    const bool text = Has(ui, offsetof(CabbirdUiServiceV1, input_text), sizeof(ui->input_text)) && ui->input_text != nullptr;
    const bool child = Has(ui, offsetof(CabbirdUiServiceV1, begin_child), sizeof(ui->begin_child)) && ui->begin_child != nullptr &&
                       Has(ui, offsetof(CabbirdUiServiceV1, end_child), sizeof(ui->end_child)) && ui->end_child != nullptr;

    if (form.special_mode < -1 || form.special_mode > 5) form.special_mode = 0;
    const auto species_name = form.species_id > 0 ? CatalogLabel(plugin.pet_catalog, form.species_id, Tr("trial.text-164", "Not selected")) : std::string(Tr("trial.text-164", "Not selected"));
    const auto feature_name = form.feature_id > 0 ? CatalogLabel(plugin.feature_catalog, form.feature_id, Tr("trial.text-165", "Default")) : std::string(Tr("trial.text-165", "Default"));
    const auto special_name = std::string(SpecialName(static_cast<uint32_t>(form.special_mode)));
    const auto dim_summary = std::to_string(form.dim_lv[0]) + "/" + std::to_string(form.dim_lv[1]) + "/" +
                             std::to_string(form.dim_lv[2]) + "/" + std::to_string(form.dim_lv[3]) + "/" +
                             std::to_string(form.dim_lv[4]) + "/" + std::to_string(form.dim_lv[5]);
    ui->text(ui->user, StringView(LocalizedStatus("settings.selection", "{0} | {1} | {2} | Favor Lv{3} | Star soul {4} | Attributes {5} | Genes {6}", {species_name, feature_name, special_name, std::to_string(form.favor_lv),
        std::to_string(form.star_soul_stage) + "-" + std::to_string(form.star_soul_node), dim_summary, std::to_string(form.selected_genes.size())})));

    if (plugin.pet_catalog.empty())
        ui->text(ui->user, StringView(Tr("trial.text-173", "No entries. Export the tables, then refresh the list")));

    ui->text(ui->user, StringView(Tr("trial.text-174", "Presets")));
    for (size_t slot = 0; slot < plugin.presets.size(); ++slot) {
        SameLine(ui);
        const std::array<std::string, 1> number{std::to_string(slot + 1)};
        const std::array<std::string_view, 1> args{number[0]};
        const auto load = g_text.Format("preset.load", "Load {0}", args) + "##prl" + number[0];
        if (ui->button(ui->user, StringView(load), 48.0f, 0.0f)) {
            CabbirdGenerationHandleV1 task{};
            if (g_files.Schedule(LoadPreset, &plugin, task)) {
                plugin.preset_load = task;
                plugin.preset_load_slot = slot;
            }
        }
        SameLine(ui);
        const auto save = g_text.Format("preset.save", "Save {0}", args) + "##prs" + number[0];
        if (ui->button(ui->user, StringView(save), 48.0f, 0.0f)) {
            if (plugin.preset_load_slot == slot) plugin.preset_load = {};
            UiState preset = form;
            SyncManualFields(preset);
            plugin.presets[slot] = EncodeState(preset);
            plugin.presets_dirty = true;
            g_files.Replace(PresetPath(slot), EncodeLegacyPreset(preset));
            g_files.ScheduleFlush();
        }
    }
    if (text) {
        ui->input_text(ui->user, StringView(Tr("trial.text-181", "Custom name (blank for default)")), form.custom_name, sizeof(form.custom_name), 0);
    }
    // Skin picker (shown when selected species has skins in pet_skins.txt)
    if (form.species_id > 0 && !plugin.skin_catalog.empty()) {
        std::vector<const SkinEntry*> matching;
        bool current_valid = (form.wear_skin_id == 0);
        for (const auto& sk : plugin.skin_catalog) {
            if (sk.kibo_id == form.species_id) {
                matching.push_back(&sk);
                if (static_cast<uint32_t>(sk.id) == form.wear_skin_id) current_valid = true;
            }
        }
        if (!current_valid) form.wear_skin_id = 0;
        if (!matching.empty()) {
            ui->text(ui->user, StringView(Tr("trial.text-182", "Kibo skin")));
            SameLine(ui);
            if (PickButton(ui, Tr("trial.text-183", "Default##skin0"), 60.0f, form.wear_skin_id == 0)) form.wear_skin_id = 0;
            for (const auto* sk : matching) {
                SameLine(ui);
                if (PickButton(ui, sk->name + "##sk" + std::to_string(sk->id), 108.0f,
                               form.wear_skin_id == static_cast<uint32_t>(sk->id))) {
                    form.wear_skin_id = static_cast<uint32_t>(sk->id);
                }
            }
        }
    }

    if (numbers) {
        ui->input_uint32(ui->user, StringView(Tr("trial.text-184", "Level (1-90)")), &form.level, 1, 10);
        if (form.level < 1) form.level = 1;
        if (form.level > 90) form.level = 90;
        ui->input_uint32(ui->user, StringView(Tr("trial.text-185", "Favor level (1-10)")), &form.favor_lv, 1, 1);
        if (form.favor_lv < 1) form.favor_lv = 1;
        if (form.favor_lv > 10) form.favor_lv = 10;
        if (ui->button(ui->user, StringView(Tr("settings.favor-one", "Lv1##favor")), 52.0f, 0.0f) != 0) form.favor_lv = 1;
        SameLine(ui);
        if (ui->button(ui->user, StringView(Tr("settings.favor-five", "Lv5##favor")), 52.0f, 0.0f) != 0) form.favor_lv = 5;
        SameLine(ui);
        if (ui->button(ui->user, StringView(Tr("trial.text-186", "Max favor (10)##favor")), 88.0f, 0.0f) != 0) form.favor_lv = 10;
        SameLine(ui);
        ui->text(ui->user, StringView(LocalizedStatus("settings.favor-value", "Favor value {0}", {std::to_string(FavorValForLevel(form.favor_lv))})));
        ui->input_uint32(ui->user, StringView(Tr("trial.text-188", "Star soul stage (1-5 evolution, 6 max)")), &form.star_soul_stage, 1, 1);
        if (form.star_soul_stage < 1) form.star_soul_stage = 1;
        if (form.star_soul_stage > 6) form.star_soul_stage = 6;
        const uint32_t max_ss_node = StarSoulMaxNode(form.star_soul_stage);
        ui->input_uint32(ui->user, StringView(LocalizedStatus("settings.soul-node", "Star soul node (1-{0})", {std::to_string(max_ss_node)})), &form.star_soul_node, 1, 1);
        if (form.star_soul_node < 1) form.star_soul_node = 1;
        if (form.star_soul_node > max_ss_node) form.star_soul_node = max_ss_node;
        if (ui->button(ui->user, StringView(Tr("trial.text-190", "Initial (1-1)##ss")), 82.0f, 0.0f) != 0) {
            form.star_soul_stage = 1;
            form.star_soul_node = 1;
        }
        SameLine(ui);
        if (ui->button(ui->user, StringView(Tr("trial.text-191", "Evolution 1 (1-2)##ss")), 86.0f, 0.0f) != 0) {
            form.star_soul_stage = 1;
            form.star_soul_node = 2;
        }
        SameLine(ui);
        if (ui->button(ui->user, StringView(Tr("trial.text-192", "Max star soul (6-1)##ss")), 96.0f, 0.0f) != 0) {
            form.star_soul_stage = 6;
            form.star_soul_node = 1;
        }
        SameLine(ui);
        ui->text(ui->user, StringView(LocalizedStatus("settings.skill-bonus", "Skill+{0}", {std::to_string(StarSoulSkillBonus(form.star_soul_stage, form.star_soul_node))})));
        ui->input_uint32(ui->user, StringView(Tr("trial.text-194", "Box (0=last, 1-20)")), &form.target_box, 1, 1);
        if (form.target_box > 20) form.target_box = 20;
        ui->input_uint32(ui->user, StringView(Tr("trial.text-195", "Slot (0=free, 1-30)")), &form.target_slot, 1, 1);
        if (form.target_slot > 30) form.target_slot = 30;
    }
    ui->separator(ui->user);

    ui->text(ui->user, StringView(Tr("trial.text-196", "Kibo")));
    if (text) ui->input_text(ui->user, StringView(Tr("trial.text-197", "Search kibo")), form.species_filter, sizeof(form.species_filter), 0);
    if (PickButton(ui, Tr("trial.text-198", "All##mflt"), 48.0f, form.species_mount_filter == 0)) form.species_mount_filter = 0;
    SameLine(ui);
    if (PickButton(ui, Tr("trial.text-199", "Flying##mflt"), 48.0f, form.species_mount_filter == 2)) form.species_mount_filter = 2;
    SameLine(ui);
    if (PickButton(ui, Tr("trial.text-200", "Rideable##mflt"), 48.0f, form.species_mount_filter == 1)) form.species_mount_filter = 1;
    SameLine(ui);
    ui->text(ui->user, StringView(Tr("trial.text-201", "Current: ") + species_name));
    // Cottage-style main element filter
    {
        static const int32_t kElems[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
        const std::string kElemLabels[10] = {Tr("trial.text-202", "All elements"), Tr("trial.text-029", "Fire"), Tr("trial.text-030", "Wind"), Tr("trial.text-031", "Earth"), Tr("trial.text-032", "Wood"), Tr("trial.text-033", "Ice"), Tr("trial.text-034", "Water"), Tr("trial.text-035", "Thunder"), Tr("trial.text-036", "Light"), Tr("trial.text-037", "Dark")};
        for (int i = 0; i < 10; ++i) {
            if (i != 0 && i != 5) SameLine(ui);
            if (PickButton(ui, std::string(kElemLabels[i]) + "##eflt" + std::to_string(i), i == 0 ? 58.0f : 42.0f,
                           form.species_elem_filter == kElems[i]))
                form.species_elem_filter = kElems[i];
        }
    }
    // Cottage-style battle role filter
    {
        static const int32_t kRoles[5] = {0, 2001, 2002, 2003, 2004};
        const std::string kRoleLabels[5] = {Tr("trial.text-203", "All roles"), Tr("trial.text-038", "Damage"), Tr("trial.text-039", "Break"), Tr("trial.text-040", "Support"), Tr("trial.text-041", "Healing")};
        for (int i = 0; i < 5; ++i) {
            if (i != 0) SameLine(ui);
            if (PickButton(ui, std::string(kRoleLabels[i]) + "##rrole" + std::to_string(i), i == 0 ? 58.0f : 48.0f,
                           form.species_role_filter == kRoles[i]))
                form.species_role_filter = kRoles[i];
        }
    }
    if (child) {
        ui->begin_child(ui->user, StringView("trial-kibo.pet-list"), 0.0f, 150.0f, 0);
        int shown = 0;
        for (const auto& entry : plugin.pet_catalog) {
            if (form.species_mount_filter == 2 && entry.mount_tag != 2) continue;
            if (form.species_mount_filter == 1 && entry.mount_tag != 1) continue;
            if (form.species_elem_filter != 0 && entry.elem != form.species_elem_filter) continue;
            if (form.species_role_filter != 0 && entry.battle_tag != form.species_role_filter) continue;
            if (!FilterHit(entry, form.species_filter)) continue;
            ++shown;
            auto label = entry.name;
            const auto en = ElemName(entry.elem);
            const auto rn = RoleName(entry.battle_tag);
            if (en[0] != '\0' || rn[0] != '\0') {
                label += " [";
                if (en[0] != '\0') label += en;
                if (en[0] != '\0' && rn[0] != '\0') label += "/";
                if (rn[0] != '\0') label += rn;
                label += "]";
            }
            if (entry.mount_tag == 2) label += Tr("trial.text-204", " [Flying]");
            else if (entry.mount_tag == 1) label += Tr("trial.text-205", " [Rideable]");
            label += "（" + std::to_string(entry.id) + "）";
            if (PickButton(ui, label, -1.0f, entry.id == form.species_id)) {
                form.species_id = entry.id;
                CopyText(form.species, sizeof(form.species), entry.name);
            }
        }
        if (shown == 0) ui->text(ui->user, StringView(Tr("trial.text-206", "No matching kibo")));
        ui->end_child(ui->user);
    }
    ui->separator(ui->user);

    ui->text(ui->user, StringView(Tr("trial.text-207", "Feature")));
    {
        int col = 0;
        auto feature_button = [&](const std::string& label, int32_t id, bool selected) {
            if (col != 0) SameLine(ui);
            if (PickButton(ui, label, 92.0f, selected)) {
                form.feature_id = id;
                form.write_feature = id > 0 ? 1 : 0;
                if (id > 0) {
                    if (const auto* entry = FindCatalog(plugin.feature_catalog, id))
                        CopyText(form.feature, sizeof(form.feature), entry->name);
                } else {
                    form.feature[0] = '\0';
                }
            }
            col = (col + 1) % 4;
        };
        for (const auto& entry : plugin.feature_catalog) feature_button(entry.name, entry.id, entry.id == form.feature_id);
    }
    ui->separator(ui->user);

    ui->text(ui->user, StringView(Tr("trial.text-208", "Appearance")));
    {
        static const int32_t kRarityOrder[6] = {5, 4, 3, 2, 1, 0};
        int col = 0;
        for (int i = 0; i < 6; ++i) {
            const int32_t mode = kRarityOrder[i];
            if (col != 0) SameLine(ui);
            if (PickButton(ui, SpecialName(static_cast<uint32_t>(mode)), 92.0f, form.special_mode == mode))
                form.special_mode = mode;
            col = (col + 1) % 3;
        }
    }
    ui->separator(ui->user);

    ui->text(ui->user, StringView(Tr("trial.text-209", "Genes")));
    if (text) ui->input_text(ui->user, StringView(Tr("trial.text-210", "Search genes")), form.dna_filter, sizeof(form.dna_filter), 0);
    if (PickButton(ui, Tr("trial.text-211", "All##rflt"), 48.0f, form.dna_rarity_filter == 0)) form.dna_rarity_filter = 0;
    SameLine(ui);
    if (PickButton(ui, Tr("trial.text-212", "Rainbow 6##rflt"), 48.0f, form.dna_rarity_filter == 6)) form.dna_rarity_filter = 6;
    SameLine(ui);
    if (PickButton(ui, Tr("trial.text-213", "Gold 5##rflt"), 48.0f, form.dna_rarity_filter == 5)) form.dna_rarity_filter = 5;
    SameLine(ui);
    if (PickButton(ui, Tr("trial.text-214", "Purple 4##rflt"), 48.0f, form.dna_rarity_filter == 4)) form.dna_rarity_filter = 4;
    SameLine(ui);
    if (PickButton(ui, Tr("trial.text-215", "Blue 3##rflt"), 48.0f, form.dna_rarity_filter == 3)) form.dna_rarity_filter = 3;
    SameLine(ui);
    if (PickButton(ui, Tr("trial.text-216", "Negative##rflt"), 52.0f, form.dna_rarity_filter == -1)) form.dna_rarity_filter = -1;
    if (child) {
        ui->begin_child(ui->user, StringView("trial-kibo.dna-list"), 0.0f, 150.0f, 0);
        int shown = 0;
        for (const auto& entry : plugin.dna_catalog) {
            if (form.dna_rarity_filter > 0 && entry.rarity != form.dna_rarity_filter) continue;
            if (form.dna_rarity_filter == -1 && entry.rarity > 2) continue;
            if (!FilterHit(entry, form.dna_filter)) continue;
            ++shown;
            bool selected = false;
            for (const auto& gene : form.selected_genes) selected = selected || gene.id == entry.id;
            std::string label = DnaRarityTag(entry.rarity);
            if (!label.empty()) label += " ";
            label += entry.name + "（" + std::to_string(entry.id) + "）";
            if (PickButton(ui, label, -1.0f, selected)) {
                const auto it = std::find_if(form.selected_genes.begin(), form.selected_genes.end(),
                                             [&](const SelectedGeneState& gene) { return gene.id == entry.id; });
                if (it != form.selected_genes.end())
                    form.selected_genes.erase(it);
                else if (form.selected_genes.size() < 12)
                    form.selected_genes.push_back(SelectedGeneState{entry.id, 0});
            }
        }
        if (shown == 0) ui->text(ui->user, StringView(Tr("trial.text-217", "No matching genes")));
        ui->end_child(ui->user);
    }
    if (form.selected_genes.empty()) {
        ui->text(ui->user, StringView(Tr("trial.text-218", "No genes selected")));
    } else {
        int remove_index = -1;
        for (size_t i = 0; i < form.selected_genes.size(); ++i) {
            auto& gene = form.selected_genes[i];
            const auto name = CatalogLabel(plugin.dna_catalog, gene.id, std::to_string(gene.id).c_str());
            const auto tag = "##gene_" + std::to_string(i);
            ui->text(ui->user, StringView(std::to_string(i + 1) + ". " + name + " (" + std::to_string(gene.id) + ")  Lv" +
                                          std::to_string(gene.level)));
            SameLine(ui);
            if (ui->button(ui->user, StringView(Tr("settings.gene-down", "Lv-") + tag), 44.0f, 0.0f) != 0 && gene.level > 0) --gene.level;
            SameLine(ui);
            if (ui->button(ui->user, StringView(Tr("settings.gene-up", "Lv+") + tag), 44.0f, 0.0f) != 0 && gene.level < 10) ++gene.level;
            SameLine(ui);
            if (ui->button(ui->user, StringView(Tr("trial.text-219", "Remove") + tag), 52.0f, 0.0f) != 0) remove_index = static_cast<int>(i);
        }
        if (remove_index >= 0) form.selected_genes.erase(form.selected_genes.begin() + remove_index);
        if (ui->button(ui->user, StringView(Tr("trial.text-220", "Clear genes")), 92.0f, 0.0f) != 0) form.selected_genes.clear();
    }
    ui->separator(ui->user);
    ui->text(ui->user, StringView(Tr("trial.text-221", "Attributes (D=3 C=4 B=5 A=6 S=7 SS=8 SSS=9)")));
    if (ui->button(ui->user, StringView(Tr("trial.text-222", "All A (6)##dim")), 68.0f, 0.0f) != 0) { for (int i = 0; i < 6; ++i) form.dim_lv[i] = 6; }
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-223", "All S (7)##dim")), 68.0f, 0.0f) != 0) { for (int i = 0; i < 6; ++i) form.dim_lv[i] = 7; }
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-224", "All SS (8)##dim")), 76.0f, 0.0f) != 0) { for (int i = 0; i < 6; ++i) form.dim_lv[i] = 8; }
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-225", "All SSS (9)##dim")), 82.0f, 0.0f) != 0) { for (int i = 0; i < 6; ++i) form.dim_lv[i] = 9; }
    if (numbers) {
        const std::string kDimLabels[6] = {
            Tr("trial.text-226", "HP aptitude (5)##dim0"), Tr("trial.text-227", "Attack aptitude (1)##dim1"), Tr("trial.text-228", "Defense aptitude (3)##dim2"),
            Tr("trial.text-229", "Break aptitude (230)##dim3"), Tr("trial.text-230", "Critical aptitude (7)##dim4"), Tr("trial.text-231", "Speed aptitude (229)##dim5")
        };
        for (int i = 0; i < 6; ++i) {
            ui->input_uint32(ui->user, StringView(kDimLabels[i]), &form.dim_lv[i], 1, 1);
            if (form.dim_lv[i] < 1) form.dim_lv[i] = 1;
            if (form.dim_lv[i] > 10) form.dim_lv[i] = 10;
        }
    }
    ui->separator(ui->user);
    ui->text(ui->user, StringView(LocalizedStatus("settings.star-material", "Star color material: {0} ({1})", {StarColorName(form.star_color_id), std::to_string(form.star_color_id)})));
    {
        int col = 0;
        auto star_btn = [&](uint32_t id, const std::string& label) {
            if (col != 0) SameLine(ui);
            if (PickButton(ui, label + "##sc" + std::to_string(id), 108.0f, form.star_color_id == id))
                form.star_color_id = id;
            col = (col + 1) % 3;
        };
        star_btn(0, Tr("trial.text-233", "Off (0)"));
        for (uint32_t id = 1001; id <= 1015; ++id) {
            star_btn(id, std::to_string(id) + " " + StarColorName(id));
        }
    }
    if (!plugin.talent_catalog.empty()) {
        ui->separator(ui->user);
        std::string tsum;
        for (int i = 0; i < 3; ++i) {
            if (form.talent_ids[i] == 0) continue;
            if (!tsum.empty()) tsum += " / ";
            std::string nm = std::to_string(form.talent_ids[i]);
            for (const auto& te : plugin.talent_catalog) {
                if (static_cast<uint32_t>(te.id) == form.talent_ids[i]) {
                    nm = te.name + "Lv" + std::to_string(te.lv);
                    break;
                }
            }
            tsum += nm;
        }
        ui->text(ui->user, StringView(Tr("trial.text-234", "Home talents (up to 3): ") + (tsum.empty() ? std::string(Tr("trial.text-235", "None")) : tsum)));
        if (text) ui->input_text(ui->user, StringView(Tr("trial.text-236", "Search home talents")), form.talent_filter, sizeof(form.talent_filter), 0);
        SameLine(ui);
        if (ui->button(ui->user, StringView(Tr("trial.text-237", "Clear talents##tclr")), 76.0f, 0.0f) != 0)
            form.talent_ids[0] = form.talent_ids[1] = form.talent_ids[2] = 0;
        const bool in_tchild = child && ui->begin_child(ui->user, StringView("##talent_list"), 0.0f, 92.0f, 1) != 0;
        if (!child || in_tchild) {
            int tcol = 0;
            for (const auto& te : plugin.talent_catalog) {
                if (!FilterHit(CatalogEntry{te.id, te.name}, form.talent_filter)) continue;
                bool sel = false;
                int sel_idx = -1;
                for (int i = 0; i < 3; ++i) {
                    if (form.talent_ids[i] == static_cast<uint32_t>(te.id)) { sel = true; sel_idx = i; break; }
                }
                if (tcol != 0) SameLine(ui);
                if (PickButton(ui, te.name + " Lv" + std::to_string(te.lv) + "##tal" + std::to_string(te.id), 146.0f, sel)) {
                    if (sel && sel_idx >= 0) {
                        form.talent_ids[sel_idx] = 0;
                    } else {
                        for (int i = 0; i < 3; ++i) {
                            if (form.talent_ids[i] == 0) { form.talent_ids[i] = static_cast<uint32_t>(te.id); break; }
                        }
                    }
                }
                tcol = (tcol + 1) % 3;
            }
        }
        if (child) ui->end_child(ui->user);
    }
    ui->separator(ui->user);
    if (ui->button(ui->user, StringView(Tr("trial.text-238", "Generate trial kibo##picker")), 115.0f, 0.0f) != 0) Queue(plugin, 2, true);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-239", "Equip on current character##picker")), 120.0f, 0.0f) != 0) Queue(plugin, 5, true, 0);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-240", "Mount / Dismount##picker")), 115.0f, 0.0f) != 0) Queue(plugin, 6, true);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-241", "Apply mount appearance##picker")), 100.0f, 0.0f) != 0) Queue(plugin, 7, true);
    if (ui->button(ui->user, StringView(Tr("trial.text-242", "Fill energy (Q)##sp")), 115.0f, 0.0f) != 0) Queue(plugin, 10, true);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-243", "Activate break skill (Boss)##brk")), 125.0f, 0.0f) != 0) Queue(plugin, 12, true);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-244", "Restore formation##restore")), 96.0f, 0.0f) != 0) Queue(plugin, 13, true);
    if (ui->checkbox != nullptr) {
        ui->checkbox(ui->user, StringView(Tr("trial.text-245", "Auto energy / break (trial only)##sp")), &form.auto_local_sp);
        SameLine(ui);
        ui->checkbox(ui->user, StringView(Tr("trial.text-246", "Hotkeys (F6 mount / F7 energy / F8 break)##hk")), &form.enable_hotkeys);
    }
    if (ui->button(ui->user, StringView(Tr("trial.text-247", "Equip slot 1##slot1")), 86.0f, 0.0f) != 0) Queue(plugin, 5, true, 1);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-248", "Equip slot 2##slot2")), 86.0f, 0.0f) != 0) Queue(plugin, 5, true, 2);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-249", "Equip slot 3##slot3")), 86.0f, 0.0f) != 0) Queue(plugin, 5, true, 3);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-250", "Clear trial kibo##picker")), 115.0f, 0.0f) != 0) Queue(plugin, 3, true);
    if (ui->button(ui->user, StringView(Tr("trial.text-251", "Export tables##picker")), 100.0f, 0.0f) != 0) Queue(plugin, 1, true);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-252", "Refresh list##picker")), 86.0f, 0.0f) != 0) {
        CabbirdGenerationHandleV1 task{};
        g_files.Schedule(RefreshTables, &plugin, task);
    }
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-253", "Lua diagnostics##picker")), 86.0f, 0.0f) != 0) Queue(plugin, 4, true);
}

void DrawManual(Plugin& plugin) {
    const auto* ui = plugin.ui;
    auto& form = plugin.ui_state;
    const bool numbers = Has(ui, offsetof(CabbirdUiServiceV1, input_uint32), sizeof(ui->input_uint32)) && ui->input_uint32 != nullptr;
    const bool text = Has(ui, offsetof(CabbirdUiServiceV1, input_text), sizeof(ui->input_text)) && ui->input_text != nullptr;
    if (numbers) {
        ui->input_uint32(ui->user, StringView(Tr("trial.text-254", "Level (1-90)##man")), &form.level, 1, 10);
        if (form.level < 1) form.level = 1;
        if (form.level > 90) form.level = 90;
        ui->input_uint32(ui->user, StringView(Tr("trial.text-255", "Favor level (1-10)##man")), &form.favor_lv, 1, 1);
        if (form.favor_lv < 1) form.favor_lv = 1;
        if (form.favor_lv > 10) form.favor_lv = 10;
        ui->input_uint32(ui->user, StringView(Tr("trial.text-256", "Star color material ID (1001-1015)##man")), &form.star_color_id, 1, 1);
    }
    if (text) {
        ui->input_text(ui->user, StringView(Tr("trial.text-257", "Species name or ID")), form.species, sizeof(form.species), 0);
        ui->input_text(ui->user, StringView(Tr("trial.text-258", "Feature name")), form.feature, sizeof(form.feature), 0);
        ui->input_text(ui->user, StringView(Tr("trial.text-259", "Genes name:level:position")), form.genes, sizeof(form.genes), 0);
    }
    if (ui->checkbox != nullptr) {
        ui->checkbox(ui->user, StringView(Tr("trial.text-260", "Override feature")), &form.write_feature);
        ui->checkbox(ui->user, StringView(Tr("trial.text-261", "Override genes")), &form.write_genes);
        ui->checkbox(ui->user, StringView(Tr("trial.text-262", "Override appearance")), &form.write_special);
        ui->checkbox(ui->user, StringView(Tr("trial.text-002", "Shiny")), &form.flash);
        ui->checkbox(ui->user, StringView(Tr("trial.text-001", "Alternate color")), &form.color);
        ui->checkbox(ui->user, StringView(Tr("trial.text-004", "Star color")), &form.colorful);
    }
    if (!numbers || !text) ui->text(ui->user, StringView(Tr("trial.text-263", "This host does not support the required input fields")));
    if (ui->button(ui->user, StringView(Tr("trial.text-264", "Export tables##manual")), 0.0f, 0.0f) != 0) Queue(plugin, 1, false);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-265", "Generate trial kibo##manual")), 0.0f, 0.0f) != 0) Queue(plugin, 2, false);
    SameLine(ui);
    if (ui->button(ui->user, StringView(Tr("trial.text-266", "Clear trial kibo##manual")), 0.0f, 0.0f) != 0) Queue(plugin, 3, false);
}

void CABBIRD_CALL Draw(void* raw, const CabbirdUiServiceV1*) noexcept {
    try {
        auto& plugin = *static_cast<Plugin*>(raw);
        std::lock_guard<std::recursive_mutex> editor_lock(plugin.gate);
        CabbirdWindowStateV1 state{};
        state.struct_size = sizeof(state);
        if (plugin.window.id == 0 || !Succeeded(plugin.windows->state(plugin.windows->user, plugin.window, &state)) || state.open == 0) return;
        int32_t visible = 0;
        if (!Succeeded(plugin.windows->begin(plugin.windows->user, plugin.window, 0, &visible))) return;
        struct End {
            Plugin& plugin;
            ~End() { static_cast<void>(plugin.windows->end(plugin.windows->user, plugin.window)); }
        } end{plugin};
        if (visible == 0) return;
        const auto* ui = plugin.ui;
        std::vector<std::string> lines;
        {
            std::lock_guard<std::recursive_mutex> lock(plugin.gate);
            lines = plugin.lines;
        }
        for (const auto& line : lines) ui->text(ui->user, StringView(line));
        ui->separator(ui->user);
        EnsureCatalog(plugin);
        const bool tabs = Has(ui, offsetof(CabbirdUiServiceV1, begin_tab_bar), sizeof(ui->begin_tab_bar)) && ui->begin_tab_bar != nullptr &&
                          Has(ui, offsetof(CabbirdUiServiceV1, begin_tab_item), sizeof(ui->begin_tab_item)) && ui->begin_tab_item != nullptr &&
                          Has(ui, offsetof(CabbirdUiServiceV1, end_tab_item), sizeof(ui->end_tab_item)) && ui->end_tab_item != nullptr &&
                          Has(ui, offsetof(CabbirdUiServiceV1, end_tab_bar), sizeof(ui->end_tab_bar)) && ui->end_tab_bar != nullptr;
        if (tabs && ui->begin_tab_bar(ui->user, StringView("trial-kibo.tabs"), 0) != 0) {
            if (ui->begin_tab_item(ui->user, StringView(Tr("trial.text-267", "Picker")), nullptr, 0, 1) != 0) {
                DrawPicker(plugin);
                ui->end_tab_item(ui->user);
            }
            if (ui->begin_tab_item(ui->user, StringView(Tr("trial.text-268", "Manual")), nullptr, 0, 1) != 0) {
                DrawManual(plugin);
                ui->end_tab_item(ui->user);
            }
            ui->end_tab_bar(ui->user);
        } else {
            DrawPicker(plugin);
            ui->separator(ui->user);
            DrawManual(plugin);
        }
        SaveSettings(plugin);
    } catch (...) {}
}

CabbirdStatusV1 CABBIRD_CALL Load(const CabbirdHostApiV1* host, void** output) noexcept {
    if (host == nullptr || output == nullptr) return Fail(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *output = nullptr;
    try {
        auto plugin = std::make_unique<Plugin>();
        const cabbird::sdk::Host services(host);
        g_text = cabbird::sdk::Localizer(host);
        InitPluginPaths(services);
        plugin->ui = services.Query<CabbirdUiServiceV1>(CABBIRD_UI_SERVICE_V1_ID).get();
        plugin->windows = services.Query<CabbirdWindowServiceV1>(CABBIRD_WINDOW_SERVICE_V1_ID).get();
        plugin->il2cpp = services.Query<CabbirdIl2CppServiceV1>(CABBIRD_IL2CPP_SERVICE_V1_ID).get();
        plugin->lifecycle = services.Query<CabbirdGameLifecycleServiceV1>(CABBIRD_GAME_LIFECYCLE_SERVICE_V1_ID).get();
        if (plugin->ui == nullptr || plugin->ui->text == nullptr || plugin->ui->button == nullptr || plugin->ui->separator == nullptr ||
            plugin->windows == nullptr || plugin->windows->register_window == nullptr || plugin->windows->begin == nullptr ||
            plugin->windows->end == nullptr || plugin->windows->state == nullptr ||
            plugin->il2cpp == nullptr || plugin->il2cpp->with_runtime == nullptr ||
            !plugin->lifecycle || plugin->lifecycle->struct_size < sizeof(*plugin->lifecycle) ||
            !plugin->lifecycle->register_stop_cleanup || !plugin->lifecycle->unregister_stop_cleanup)
            return Fail(CABBIRD_STATUS_V1_UNAVAILABLE);
        plugin->config = services.Query<CabbirdConfigServiceV1>(CABBIRD_CONFIG_SERVICE_V1_ID).get();
        plugin->core = services.Query<CabbirdCoreServiceV1>(CABBIRD_CORE_SERVICE_V1_ID).get();
        const auto* scheduler = services.Query<CabbirdSchedulerServiceV1>(CABBIRD_SCHEDULER_SERVICE_V1_ID).get();
        if (!plugin->config || plugin->config->struct_size < sizeof(*plugin->config) ||
            !plugin->config->register_schema || !plugin->config->read || !plugin->config->write_atomic ||
            !scheduler || scheduler->struct_size < sizeof(*scheduler) || !scheduler->schedule)
            return Fail(CABBIRD_STATUS_V1_UNAVAILABLE);
        std::string profile_error;
        if (!LoadLayout(services, profile_error)) {
            if (plugin->core && plugin->core->log) plugin->core->log(plugin->core->user,
                CABBIRD_CORE_LOG_LEVEL_V1_WARNING, StringView(profile_error));
            return Fail(CABBIRD_STATUS_V1_UNAVAILABLE);
        }
        g_files.Bind(host);
        g_files.Load(OutDir(), PluginDir() + "\\assets");
        if (!LoadSettings(*plugin, host)) return Fail(CABBIRD_STATUS_V1_UNAVAILABLE);
        EnsureCatalog(*plugin);
        *output = plugin.release();
        return Ok();
    } catch (...) {
        return Fail(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL Start(void* raw) noexcept {
    try {
        auto& plugin = *static_cast<Plugin*>(raw);
        const auto cleanup = plugin.lifecycle->register_stop_cleanup(plugin.lifecycle->user, Cleanup, &plugin, &plugin.cleanup);
        if (!Succeeded(cleanup)) return cleanup;
        CabbirdWindowSpecV1 spec{};
        spec.struct_size = sizeof(spec);
        spec.id = StringView("trial-kibo");
        const auto title = Tr("window.title", "Trial Kibo");
        spec.title = StringView(title);
        spec.initial_width = 560;
        spec.initial_height = 720;
        spec.minimum_width = 360;
        spec.minimum_height = 420;
        spec.maximum_width = 1200;
        spec.maximum_height = 900;
        spec.default_open = 1;
        return plugin.windows->register_window(plugin.windows->user, &spec, &plugin.window);
    } catch (...) {
        return Fail(CABBIRD_STATUS_V1_FAILED);
    }
}

CabbirdStatusV1 CABBIRD_CALL Stop(void* raw, uint32_t) noexcept {
    try {
        auto& plugin = *static_cast<Plugin*>(raw);
        if (plugin.cleanup.id != 0) {
            const auto status = plugin.lifecycle->unregister_stop_cleanup(plugin.lifecycle->user, plugin.cleanup);
            if (!Succeeded(status) && status.code != CABBIRD_STATUS_V1_NOT_FOUND) return status;
            plugin.cleanup = {};
        }
        SaveSettings(plugin);
        const bool saved = plugin.save.Flush();
        const bool exported = g_files.Flush();
        if (plugin.window.id != 0) {
            const auto status = plugin.windows->release_window(plugin.windows->user, plugin.window);
            if (Succeeded(status) || status.code == CABBIRD_STATUS_V1_NOT_FOUND) plugin.window = {};
        }
        return saved && exported ? Ok() : Fail(CABBIRD_STATUS_V1_FAILED);
    } catch (...) {
        return Fail(CABBIRD_STATUS_V1_FAILED);
    }
}

void CABBIRD_CALL Unload(void* raw) noexcept {
    try { delete static_cast<Plugin*>(raw); } catch (...) {}
}
}  // namespace

CABBIRD_SDK_EXPORT CabbirdStatusV1 CABBIRD_CALL CabbirdPluginEntryV1(CabbirdPluginDescriptorV1* descriptor) {
    if (descriptor == nullptr || descriptor->struct_size < sizeof(*descriptor) ||
        descriptor->api_major != CABBIRD_PLUGIN_API_V1_MAJOR)
        return Fail(CABBIRD_STATUS_V1_INVALID_ARGUMENT);
    *descriptor = {
        sizeof(*descriptor), CABBIRD_PLUGIN_API_V1_MAJOR, CABBIRD_PLUGIN_API_V1_MINOR,
        StringView("cabbird.trial-kibo"), StringView("Trial Kibo"), StringView("W//Z"), StringView("1.0.1"),
        Load, Start, Stop, Unload, Update, Draw};
    return Ok();
}
