// pet_catch.cpp -- the catch of a monster of the game.
//
// The catch is three messages of the protocol of the game:
//
//   1. 11223 asks the server for a card, and the card comes back with a key
//   2. 10714 sends the key with the monster, and the server decides
//   3. 11224 ends the transaction
//
// The channel of the network of the game lives in its Lua, and the replies of
// the server arrive there as well.  The whole catch is therefore done in the
// Lua of the game, and this is the way into it.  Everything the catch needs
// is given to the script as it is written, for the reading of the game from
// the Lua is not reliable.
//
// DOMAIN: every call of the game runs inside the game's own thread, through
// the runtime callback of the host.

#include "pet_catch.hpp"

#include <cmath>
#include <cstring>
#include <tuple>
#include <vector>

namespace rarityscan::petcatch {
namespace {

using cabbird::plugins::automation::Class;
using cabbird::plugins::automation::Method;
using cabbird::plugins::automation::Object;
using cabbird::plugins::automation::Require;
using cabbird::plugins::automation::Root;

// The full names of the types of the game.  Every member of them is checked
// by its name and its shape before it is used.
constexpr auto kAzurWorld = "Lens.Gameplay.Modules.Azur.AzurWorld";
constexpr auto kEntityManager = "Lens.Gameplay.Modules.BigWorld.EntityManager";
constexpr auto kPetCatchManager = "Lens.Gameplay.Modules.BigWorld.PetCatchManager";
constexpr auto kEntityHandle = "Lens.Gameplay.Modules.BigWorld.EntityHandle";
constexpr auto kEntity = "Lens.Gameplay.Modules.BigWorld.Entity";
constexpr auto kEnemyUnit = "Lens.Gameplay.Modules.Azur.EnemyUnit";
constexpr auto kGameTime = "Lens.Gameplay.Modules.Azur.GameTime";

// The number of monsters that are asked about in one scan.
//
// The monsters are read one after the other and every one of them costs a
// few calls of the game, so there is a limit to it.  The limit is high
// enough for a busy place, and when it is reached the plugin says that it
// did not look at every monster, for the monster of the row may be one of
// the ones that were not read.
constexpr std::int32_t kScanLimit = 256;

// The reach of a catch, in metres.  The server will not take a catch of a
// monster that is further away than this.
constexpr float kCatchRange = 25.0f;

}  // namespace

// The script that reads the state of the catch that is being made.
//
// The state is kept in the Lua of the game, for the replies of the server
// arrive there.  The pieces of it are joined by a bar, for a table would have
// to be built in the Lua of the game and read back.
const char* const kCatchRead = R"lua(
local S = rawget(_G, '__petcatch')
if not S then return 'idle|0|nil|0|0|' end
local cap = S.cap
if not cap then return 'idle|0|nil|0|0|' end
if cap.stage ~= 'idle' and cap.stage ~= 'done' and cap.stage ~= 'failed' then
  if os.time() > (cap.deadline or 0) then cap.stage = 'failed' cap.error = 'timeout' end
end
return tostring(cap.stage) .. '|' .. tostring(cap.key or 0) .. '|' ..
       tostring(cap.success) .. '|' .. tostring(cap.guid or 0) .. '|' ..
       tostring(cap.uuid or 0) .. '|' .. tostring(cap.error or '')
)lua";

// The script that begins a catch.  The identity of the monster, the item of
// the ball, the period of the day and the place of the monster are given to
// it as they are read from the game.
std::string BuildCatchScript(const std::string& uuid, int ball, int period, float x, float y,
                             float z) {
    return std::string(R"lua(
local S = rawget(_G, '__petcatch')
if not S then S = {} rawset(_G, '__petcatch', S) end
S.cap = {stage = 'card', key = nil, success = false, guid = 0, uuid = )lua") +
           uuid + R"lua(, error = '', deadline = os.time() + 12}
local cap = S.cap
S.pos = {x = )lua" + std::to_string(x) + R"lua(, y = )lua" + std::to_string(y) +
           R"lua(, z = )lua" + std::to_string(z) + R"lua(}
local net = rawget(_G, 'L_Net')
if not net or not net.sendMessage then cap.stage = 'failed' cap.error = 'no-net' return 'failed' end
local ok, ids = pcall(require, 'proto.MsgGenCode')
if not ok or not ids then cap.stage = 'failed' cap.error = 'no-ids' return 'failed' end
if ids.CSProtoCatchPetCard ~= 11223 or ids.CSProtoCatchPet ~= 10714 or
   ids.CSProtoCatchPetPlayOver ~= 11224 then
  cap.stage = 'failed' cap.error = 'wrong-ids' return 'failed'
end
local uuid = tonumber(')lua" + uuid + R"lua(')
if uuid == nil or tostring(uuid) ~= ')lua" + uuid + R"lua(' then
  cap.stage = 'failed' cap.error = 'uuid-lost' return 'failed'
end
local ball = )lua" + std::to_string(ball) + R"lua(
local period = )lua" + std::to_string(period) + R"lua(
net:sendMessage(ids.CSProtoCatchPetCard, {client_param = uuid, item_id = ball, is_create = true},
  function(rsp, code)
    if cap.stage ~= 'card' then return end
    local c = tonumber(code) or 0
    if c ~= 0 then cap.stage = 'failed' cap.error = 'card-code-' .. tostring(c) return end
    if type(rsp) ~= 'table' then cap.stage = 'failed' cap.error = 'card-empty' return end
    local key = tonumber(rsp.catch_key)
    if key == nil or key <= 0 then cap.stage = 'failed' cap.error = 'no-key' return end
    cap.key = key
    cap.stage = 'pet'
    local pos = S.pos or {x = 0, y = 0, z = 0}
    net:sendMessage(ids.CSProtoCatchPet,
      {tar_id = uuid, item_id = ball, catch_key = key, day_weather = period,
       position = {x = pos.x, y = pos.y, z = pos.z}},
      function(rsp2, code2)
        if cap.stage ~= 'pet' then return end
        local c2 = tonumber(code2) or 0
        -- The transaction is ended either way, for the card was sent and the
        -- server has to be told that the catch is over.
        local over = function()
          net:sendMessage(ids.CSProtoCatchPetPlayOver, {tar_id = uuid, day_weather = period},
            function(_, code3)
              if cap.stage ~= 'over' then return end
              local c3 = tonumber(code3) or 0
              if c3 ~= 0 then
                cap.stage = 'failed'
                cap.error = cap.error ~= '' and cap.error or ('over-code-' .. tostring(c3))
              elseif cap.success then
                cap.stage = 'done'
              else
                cap.stage = 'failed'
                if cap.error == '' then cap.error = 'not-caught' end
              end
            end)
        end
        if c2 ~= 0 then
          local named = ''
          local okErr, errs = pcall(require, 'proto.ErrCode')
          if okErr and errs then named = ' ' .. tostring(errs[c2] or '') end
          cap.stage = 'over'
          cap.error = 'pet-code-' .. tostring(c2) .. named
          over()
          return
        end
        cap.success = (type(rsp2) == 'table' and rsp2.success == true)
        cap.guid = tostring(rsp2 and rsp2.guid or 0)
        cap.stage = 'over'
        over()
      end)
  end)
return 'card'
)lua";
}

// The script that keeps the place of the monster fresh, for the monster may
// walk while the card is on its way.
std::string BuildPositionScript(float x, float y, float z) {
    return "local S = rawget(_G, '__petcatch') if S then S.pos = {x = " + std::to_string(x) +
           ", y = " + std::to_string(y) + ", z = " + std::to_string(z) + "} end return 'ok'";
}

// Runs a piece of the Lua of the game and reads the string it gives back.
//
// The game keeps its own network channel in its Lua, and the replies of the
// server arrive in the Lua as well.  The whole catch is therefore done in the
// Lua of the game, and this is the way into it.
std::string RunLua(const Runtime& r, const Method* doString, std::string_view source) {
    try {
    if (!doString) return {};
    auto& api = r.Functions();
    // The script is plain ASCII, for the string of the game is made of UTF-8
    // and the length of it is what the runtime knows.
    // The string of the runtime is made from a byte string that ends at a
    // zero: the view does not promise one.
    const std::string sourceText(source);
    Root script(r, api.il2cpp_string_new(sourceText.c_str()));
    if (!script.get()) return {};
    void* arguments[]{script.get()};
    Object* raw{};
    if (!r.Invoke(doString, nullptr, arguments, &raw) || raw == nullptr) return {};
    Root response(r, raw);
    if (!response.get()) return {};
    const auto count = api.il2cpp_array_length(response.get());
    if (count == 0) return {};
    // The elements of the array are references, and the first one is the
    // string of the result.
    auto* base = reinterpret_cast<std::uint8_t*>(response.get()) + api.il2cpp_array_object_header_size();
    auto* first = reinterpret_cast<CabbirdIl2CppObjectV1*>(*reinterpret_cast<void**>(base));
    if (!first) return {};
    // The element is read as a string only when the runtime says it is one.
    if (r.TypeName(api.il2cpp_class_get_type(api.il2cpp_object_get_class(first))) != "System.String")
        return {};
    // The host reads the text, for the host knows the pairs of the letters
    // that are outside the basic plane.  A hand written conversion would
    // make a pair of them into two letters that are not there.
    const auto result = r.ReadString(first);
    if (!result) return {};
    return *result;
    } catch (...) {
        return {};
    }
}

namespace {

// The pieces of a line of the state, split by the bar.
std::vector<std::string> Split(const std::string& line) {
    std::vector<std::string> parts;
    std::size_t at = 0;
    while (true) {
        const auto bar = line.find('|', at);
        if (bar == std::string::npos) {
            parts.push_back(line.substr(at));
            break;
        }
        parts.push_back(line.substr(at, bar - at));
        at = bar + 1;
    }
    return parts;
}

bool DerivesFrom(const Runtime& r, Class* klass, const char* fullName) {
    auto& api = r.Functions();
    for (auto* current = klass; current != nullptr; current = api.il2cpp_class_get_parent(current)) {
        if (r.TypeName(api.il2cpp_class_get_type(current)) == fullName) return true;
    }
    return false;
}

// A field of an object by name, checked before it is read.
//
// The game writes as many bytes into the buffer as the field holds, so a
// field that is found by its name alone is only safe while its type is the
// one the buffer was made for. The name of the type is therefore part of the
// lookup, and so is the static flag. The names of the types are the ones the
// game's metadata gives them.
template <class T>
bool ReadField(const Runtime& r, Object* object, const char* name, const char* type, T& out) {
    if (!object) return false;
    auto& api = r.Functions();
    auto* field = r.FindField(api.il2cpp_object_get_class(object), name);
    if (!field || r.TypeName(api.il2cpp_field_get_type(field)) != type ||
        (api.il2cpp_field_get_flags(field) & 0x10u)) return false;
    api.il2cpp_field_get_value(object, field, &out);
    return true;
}

// The data of a thing of the game.
//
// The data is a field of a generic class, and the runtime knows it under
// the type it was given, which is not the type the class was written with.
// The value of the field is therefore read out of the object itself, and the
// name of the type of it is not compared. What the value is, is checked
// where it is used, by the class of the value and not by the type the field
// was declared with.
Object* ReadData(const Runtime& r, Object* entity) {
    auto& api = r.Functions();
    Require(entity != nullptr, "the entity of the game is not there");
    auto* field = r.FindField(api.il2cpp_object_get_class(entity), "data");
    Require(field != nullptr, "the data of the game is not there");
    Object* data{};
    api.il2cpp_field_get_value(entity, field, &data);
    Require(data != nullptr, "the data of the game is not there");
    return data;
}

// The identity the protocol of the game knows a monster by.  It is the uuid
// of the data of the entity behind the handle.
//
// The data of an entity is a field whose type is the kind of the entity, and
// the kind is a subclass of the data of the world.  The field is therefore
// read by what it may hold and not by the name of its type.
std::uint64_t ReadUuid(Metadata& m, const Runtime& r, Object* handle) {
    Root entity(r, m.Invoke(r, m.Member(r, handle, "get_entity", kEntity), handle));
    Require(entity.get() != nullptr, "the entity of the monster is not there");
    auto* value = ReadData(r, entity.get());
    auto& api = r.Functions();
    auto* kind = api.il2cpp_object_get_class(value);
    const auto kindName = r.TypeName(api.il2cpp_class_get_type(kind));
    Require(DerivesFrom(r, kind, "Lens.Gameplay.Modules.BigWorld.BaseData"),
            "the data of the monster is of the type " + kindName);
    auto* uuid = r.FindField(kind, "UUID");
    Require(uuid != nullptr, "the uuid of the monster is not there");
    const auto uuidType = r.TypeName(api.il2cpp_field_get_type(uuid));
    Require(uuidType == "System.UInt64", std::string("the uuid of the monster is of the type ") + uuidType);
    Require((api.il2cpp_field_get_flags(uuid) & 0x10u) == 0, "the uuid of the monster is not a field of the monster");
    std::uint64_t identity{};
    api.il2cpp_field_get_value(value, uuid, &identity);
    return identity;
}

// The place of a thing of the game.
//
// The place is a struct of the game, and the runtime keeps it in a box.  The
// three numbers of it are read by the names of its own fields, for the
// shape of it is told by the game and not written down here.
std::tuple<float, float, float> ReadVector3(const Runtime& r, Object* owner) {
    auto& api = r.Functions();
    auto* klass = api.il2cpp_object_get_class(owner);
    Require(klass != nullptr, "the thing of the game is not there");
    // The place is asked of the base of the class, for the methods of a class
    // are not the ones of its base.
    const Method* getter = nullptr;
    for (auto* current = klass; current && getter == nullptr;
         current = api.il2cpp_class_get_parent(current)) {
        void* iterator = nullptr;
        while (const auto* method = api.il2cpp_class_get_methods(current, &iterator)) {
            const char* name = api.il2cpp_method_get_name(method);
            if (!name || std::strcmp(name, "GetPosition") != 0) continue;
            if (api.il2cpp_method_get_param_count(method) != 0) continue;
            getter = method;
            break;
        }
    }
    Require(getter != nullptr, "the place of the game is not there");
    Object* raw{};
    Require(r.Invoke(getter, owner, nullptr, &raw), "the place of the game is not there");
    Root boxed(r, raw);
    Require(boxed.get() != nullptr, "the place of the game is not there");
    auto* boxedClass = api.il2cpp_object_get_class(boxed.get());
    Require(boxedClass != nullptr, "the shape of the place is not there");
    // The three numbers are read only when each field is a number of a
    // single precision, for the game writes as many bytes as the field holds.
    float x{};
    float y{};
    float z{};
    Require(ReadField(r, boxed.get(), "x", "System.Single", x) &&
            ReadField(r, boxed.get(), "y", "System.Single", y) &&
            ReadField(r, boxed.get(), "z", "System.Single", z),
            "the shape of the place is not there");
    return std::tuple<float, float, float>{x, y, z};
}

// The place of one monster, read from its own handle.
std::tuple<float, float, float> ReadPositionOf(Metadata& m, const Runtime& r, Object* handle) {
    Root entity(r, m.Invoke(r, m.Member(r, handle, "get_entity", kEntity), handle));
    Require(entity.get() != nullptr, "the entity of the monster is not there");
    return ReadVector3(r, ReadData(r, entity.get()));
}

// The identity of one live monster: the number the game gives the creature
// itself, the row of the table the creature is of, and the rarity it has right
// now.  Only a monster carries the three; another creature of the world has
// none of them, and asking it for them would read a member it does not have.
struct Identity final {
    std::int32_t entityId{};
    std::int32_t configId{};
    std::int32_t specialType{};
};

// Reads a number of thirty-two bits out of a getter of the game.  The name of
// the type the getter answers with is not trusted: every one of these getters
// answers with a number of that size, and the runtime may name it after an
// enum or after a type of its own.
bool ReadInt32(const Runtime& r, Object* object, const char* name, std::int32_t& out) {
    if (!object) return false;
    auto& api = r.Functions();
    const auto* method = r.FindMethod(api.il2cpp_object_get_class(object), name, 0);
    if (!method) return false;
    Object* boxed{};
    if (!r.Invoke(method, object, nullptr, &boxed) || !boxed) return false;
    Root guard(r, boxed);
    const auto* storage = api.il2cpp_object_unbox(boxed);
    if (!storage) return false;
    std::memcpy(&out, storage, sizeof(out));
    return true;
}

bool ReadIdentity(Metadata& m, const Runtime& r, Object* handle, Identity& out) {
    try {
        Root entity(r, m.Invoke(r, m.Member(r, handle, "get_entity", kEntity), handle));
        if (!entity.get()) return false;
        auto* data = ReadData(r, entity.get());
        if (!data) return false;
        // A word the game does not answer leaves the field zero, and the row is
        // then matched by the words that were read.
        bool any = false;
        if (ReadInt32(r, data, "get_entityId", out.entityId)) any = true;
        if (ReadInt32(r, data, "get_SpecialTypeParam", out.specialType)) any = true;
        try {
            Root unit(r, m.Invoke(r, m.Member(r, data, "get_BelongUnit", kEnemyUnit), data));
            if (unit.get() && ReadInt32(r, unit.get(), "GetConfigId", out.configId)) any = true;
        } catch (const std::exception&) {
            // The row of the table is not there: the other two words still say
            // which monster this is.
        }
        return any;
    } catch (const std::exception&) {
        return false;
    }
}

}  // namespace

// The state of the catch, as it is written down in the Lua of the game.
State ReadState(const Runtime& runtime, const Method* doString) {
    State state;
    const auto line = RunLua(runtime, doString, kCatchRead);
    if (line.empty()) return state;
    const auto parts = Split(line);
    if (parts.size() < 6) return state;
    state.stage = parts[0];
    state.key = parts[1];
    state.success = parts[2];
    state.guid = parts[3];
    state.uuid = parts[4];
    state.error = parts[5];
    return state;
}

// The monster that stands nearest to a point of the world, out of the ones
// that are alive right now.
//
// The monsters are read only when a catch is asked for, for the game does not
// answer for every monster and every answer it does not give is an error it
// writes down with a whole call stack.
bool FindNearestLive(Metadata& methods, const Runtime& runtime, float x, float y, float z, float range,
                     std::int32_t wantedEntityId, std::int32_t wantedConfigId,
                     std::int32_t wantedRarity, Live& out, bool& complete) {
    complete = true;
    try {
        auto* entities = methods.Find(runtime, kEntityManager);
        Root around(runtime, methods.Invoke(runtime, runtime.FindMethod(entities, "GetAllMonsters", 0)));
        if (!around.get()) return false;
        const auto count = methods.Value<std::int32_t>(runtime, around.get(), "get_Count", "System.Int32");
        const auto* item = methods.Member(runtime, around.get(), "get_Item", kEntityHandle,
                                          {"System.Int32"});
        if (!item) return false;
        // The monster of the row is looked for first, for the row that names a
        // creature names that one and no other.  A row of a group names no
        // creature, so the monster of the kind of the row is looked for, and
        // the one of its rarity when the row gives a rarity.
        Live exact{};
        float exactDistance = range;
        bool hasExact = false;
        Live kind{};
        float kindDistance = range;
        bool hasKind = false;
        // There are more monsters than the plugin reads: it says so, for the
        // monster of the row may be one of the ones that were not read.
        if (count > kScanLimit) complete = false;
        for (std::int32_t index = 0; index < count && index < kScanLimit; ++index) {
            void* args[]{&index};
            Root monster(runtime, methods.Invoke(runtime, item, around.get(), args));
            if (!monster.get()) continue;
            try {
                if (!methods.Value<bool>(runtime, monster.get(), "IsValid", "System.Boolean")) continue;
                Identity identity;
                const bool known = ReadIdentity(methods, runtime, monster.get(), identity);
                const bool isExact = known && wantedEntityId != 0 && identity.entityId == wantedEntityId;
                const bool isKind = known && !isExact && wantedConfigId != 0 &&
                    identity.configId == wantedConfigId &&
                    (wantedRarity <= 0 || identity.specialType == wantedRarity);
                const auto place = ReadPositionOf(methods, runtime, monster.get());
                const auto dx = std::get<0>(place) - x;
                const auto dy = std::get<1>(place) - y;
                const auto dz = std::get<2>(place) - z;
                const auto distance = static_cast<float>(std::sqrt(dx * dx + dy * dy + dz * dz));
                Live found{};
                found.uuid = ReadUuid(methods, runtime, monster.get());
                found.entityId = known ? identity.entityId : 0;
                found.configId = known ? identity.configId : 0;
                found.specialType = known ? identity.specialType : 0;
                found.x = std::get<0>(place);
                found.y = std::get<1>(place);
                found.z = std::get<2>(place);
                if (isExact) {
                    if (distance > exactDistance) continue;
                    exactDistance = distance;
                    exact = found;
                    hasExact = true;
                } else if (isKind) {
                    if (distance > kindDistance) continue;
                    kindDistance = distance;
                    kind = found;
                    hasKind = true;
                }
            } catch (const std::exception&) {
                continue;
            }
        }
        if (hasExact) {
            out = exact;
            return true;
        }
        if (hasKind) {
            out = kind;
            return true;
        }
        // No monster of the row is here, and no other monster is taken in its
        // place: a catch of another kind is worse than a catch that does not
        // happen.
        return false;
    } catch (const std::exception&) {
        return false;
    }
}

// Whether the game is loading a new area.  The player is sent to the place
// of a pet, and the game loads the area the pet stands in while it travels.
// The pet is only there when the loading is over.
bool IsLoading(Metadata& methods, const Runtime& runtime) {
    try {
        auto* flow = methods.Find(runtime, "Azur.Gameplay.Flows.GameFlow");
        const auto* method = methods.Resolve(runtime, flow, "get_inLoading", "System.Boolean", {}, true);
        Root value(runtime, methods.Invoke(runtime, method));
        if (!value.get()) return false;
        const auto* data = runtime.Functions().il2cpp_object_unbox(value.get());
        if (!data) return false;
        std::uint8_t loading{};
        std::memcpy(&loading, data, sizeof(loading));
        return loading != 0;
    } catch (const std::exception&) {
        // The game does not say whether it is loading.
        return false;
    }
}

// The item of the ball the player has chosen.
//
// The ball is read on its own, for the game does not answer for every
// question and one answer it does not give must not stop the reading of the
// rest.
std::uint32_t CurrentBall(Metadata& methods, const Runtime& runtime) {
    try {
        auto* world = methods.Find(runtime, kAzurWorld);
        const auto* getter = methods.Resolve(runtime, world, "get_PetCatchManagerMgr", kPetCatchManager,
                                             {}, true);
        Root manager(runtime, methods.Invoke(runtime, getter));
        if (!manager.get()) return 0;
        auto ball = methods.Value<std::uint32_t>(runtime, manager.get(), "GetCurrentCatchBallId",
                                                 "System.UInt32");
        if (ball == 0) {
            // The ball of the real time mode is the one of that mode.
            ball = methods.Value<std::uint32_t>(runtime, manager.get(), "get_RealTimeBallId",
                                                "System.UInt32");
        }
        return ball;
    } catch (const std::exception&) {
        // The game does not say which ball is chosen.
        return 0;
    }
}

// The period of the day, for the server wants it.
//
// The period is an enum of the game, and the runtime keeps every enum in the
// same four bytes.  The name of the type of it is not the name of an
// integer, so the value is read out of the box of it directly.
std::uint32_t CurrentPeriod(Metadata& methods, const Runtime& runtime) {
    try {
        auto* time = methods.Find(runtime, kGameTime);
        const auto* period = methods.Resolve(runtime, time, "GetServerPeriod",
                                             "Lens.Gameplay.Modules.Azur.ETimePeriod", {}, true);
        Root value(runtime, methods.Invoke(runtime, period));
        if (!value.get()) return 0;
        const auto* data = runtime.Functions().il2cpp_object_unbox(value.get());
        if (!data) return 0;
        std::int32_t result{};
        std::memcpy(&result, data, sizeof(result));
        return static_cast<std::uint32_t>(result);
    } catch (const std::exception&) {
        // The period of the day is not there.
        return 0;
    }
}

}  // namespace rarityscan::petcatch
