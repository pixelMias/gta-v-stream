#include <filesystem>
#include <chrono>
#include "game.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

#include "log.h"
#include "natives.h"
#include "places.h"
#include "platform.h"

namespace {

constexpr const char* kAdapterVersion = "0.1.0";
constexpr size_t kMaxTimedEffects = 3;   // concept: at most 3 effects at once, the mod enforces it itself
constexpr size_t kMaxSpawned = 20;       // concept: at most 20 entities created by effects

/// Jenkins one-at-a-time, the hash GTA uses for names (same as GET_HASH_KEY, lower case).
Hash joaat(const char* s) {
    uint32_t h = 0;
    for (; *s; s++) {
        h += static_cast<uint8_t>(std::tolower(static_cast<unsigned char>(*s)));
        h += h << 10;
        h ^= h >> 6;
    }
    h += h << 3;
    h ^= h >> 11;
    h += h << 15;
    return h;
}

struct EffectInfo {
    const char* id;
    bool needsVehicle;
    bool timed;
    uint64_t defaultMs;
};

// Game-neutral ids from the EBS catalog (backend/GtaStream.Ebs/Economy/Catalog.cs).
const EffectInfo kEffects[] = {
    {"weather_storm", false, true, 180000}, {"time_midnight", false, true, 180000}, {"screen_trip", false, true, 30000},
    {"confetti", false, false, 0},          {"vehicle_pink", true, false, 0},       {"name_banner", false, false, 0},
    {"wanted_up", false, false, 0},         {"tyre_burst", true, false, 0},         {"engine_damage", true, false, 0},
    {"drunk", false, true, 45000},          {"emp", false, true, 20000},            {"bounty_hunters", false, false, 0},
    {"rocket_boost", true, false, 0},       {"riot", false, true, 45000},           {"ragdoll", false, false, 0},
    {"blackout", false, true, 60000},       {"moon_gravity", false, true, 60000},   {"slow_motion", false, true, 30000},
    {"tpose_anomaly", false, false, 0},     {"heal", false, false, 0},              {"vehicle_fix", true, false, 0},
    {"wanted_clear", false, false, 0},
};

const EffectInfo* findEffect(const std::string& id) {
    for (auto& e : kEffects) if (id == e.id) return &e;
    return nullptr;
}

const char* kCommands[] = {"goto", "enter_vehicle", "exit_vehicle", "wander", "flee", "fight", "idle", "stop"};

const Place* findPlace(const std::string& id) {
    for (auto& p : kPlaces) if (id == p.id) return &p;
    return nullptr;
}

const char* kWeathers[] = {"EXTRASUNNY", "CLEAR", "CLOUDS", "SMOG", "FOGGY", "OVERCAST", "RAIN", "THUNDER",
                           "CLEARING", "NEUTRAL", "SNOW", "BLIZZARD", "SNOWLIGHT", "XMAS", "HALLOWEEN"};

std::string weatherName(Hash h) {
    for (auto w : kWeathers) if (joaat(w) == h) { std::string s = w; for (auto& c : s) c = static_cast<char>(std::tolower(c)); return s; }
    return "";
}

std::string character(unsigned model) {
    if (model == joaat("player_zero")) return "michael";
    if (model == joaat("player_one")) return "franklin";
    if (model == joaat("player_two")) return "trevor";
    return "other";
}

/// Localized display text for a game label, or the label itself.
std::string label(const char* key) {
    if (!key || !*key) return "";
    const char* text = nat::GET_FILENAME_FOR_AUDIO_CONVERSATION(key);
    return text && *text && std::string(text) != "NULL" ? text : key;
}

// Driving styles of the engine's drive tasks (flag combinations used widely by script mods).
int drivingStyle(const std::string& style) {
    if (style == "careful") return 786475;      // stops for lights, avoids traffic, slower
    // reckless: steer around cars instead of queueing (4|8|16|32), no stop at lights, wrong lane allowed (512),
    // shortest path (262144). Without "stop before vehicles" (1) he rammed cars he could not pass right away
    // (Matthias 1.12.: "schießt oft hinten in andere Fahrzeuge ein"); with it plus swerving (4) he still overtakes.
    if (style == "reckless") return 1 | 4 | 8 | 16 | 32 | 512 | 262144;
    // chase: like reckless but without "stop before vehicles" (1): keep up with a truck through traffic (5.12., the
    // yacht in "Vater & Sohn" escaped while he queued behind cars)
    if (style == "chase") return 4 | 8 | 16 | 32 | 512 | 262144;
    return 786603;                              // normal
}
float cruiseSpeed(const std::string& style) {
    if (style == "careful") return 15.f;   // m/s, about 55 km/h
    if (style == "reckless") return 35.f;  // about 125 km/h
    return 22.f;                           // about 80 km/h
}

float dist2d(const Vector3& a, float x, float y) { return std::sqrt((a.x - x) * (a.x - x) + (a.y - y) * (a.y - y)); }

bool loadModel(Hash model, uint64_t timeoutMs = 2000) {
    if (!nat::IS_MODEL_VALID(model)) return false;
    nat::REQUEST_MODEL(model);
    uint64_t until = nowMs() + timeoutMs;
    while (!nat::HAS_MODEL_LOADED(model)) {
        if (nowMs() > until) return false;
        shv::wait(0);
    }
    return true;
}

bool loadAnimDict(const char* dict) {
    nat::REQUEST_ANIM_DICT(dict);
    uint64_t until = nowMs() + 2000;
    while (!nat::HAS_ANIM_DICT_LOADED(dict)) { if (nowMs() > until) return false; shv::wait(0); }
    return true;
}

bool loadPtfx(const char* asset) {
    nat::REQUEST_NAMED_PTFX_ASSET(asset);
    uint64_t until = nowMs() + 1500;
    while (!nat::HAS_NAMED_PTFX_ASSET_LOADED(asset)) { if (nowMs() > until) return false; shv::wait(0); }
    return true;
}

Vehicle currentVehicle(Ped ped) { return nat::IS_PED_IN_ANY_VEHICLE(ped, FALSE) ? nat::GET_VEHICLE_PED_IS_IN(ped, FALSE) : 0; }

constexpr Hash kUnarmed = 0xA2719263u;   // WEAPON_UNARMED

bool hasGun(Ped ped) {
    Hash best = nat::GET_BEST_PED_WEAPON(ped, FALSE);
    return best != 0 && best != kUnarmed;
}

/// A gun in the pocket but something else in hand (fists after the garage fight in "Rückführung", 1.12.): draw the
/// best one. True when it switched, so the caller re-issues the combat task with the gun.
bool ensureBestWeaponEquipped(Ped ped) {
    Hash best = nat::GET_BEST_PED_WEAPON(ped, FALSE);
    if (best == 0 || best == kUnarmed || nat::GET_SELECTED_PED_WEAPON(ped) == best) return false;
    nat::SET_CURRENT_PED_WEAPON(ped, best, TRUE);
    return true;
}

/// Blip colours of enemies. 49 is the darker red of the Vagos in "Rückführung" (Kampf-Spur 1.12.): without it the
/// gunman became the "person" objective and Viktor walked along beside him instead of shooting.
bool enemyColour(int c) { return c == 1 || c == 6 || c == 49 || c == 59 || c == 75 || c == 76; }

/// Lamar carries the same blip colour 49 as the Vagos in "Rückführung" (2.12.): never an enemy. Nor an animal with
/// a blip: in "Chop" (3.12.) the dog had colour 49 too, and Viktor sneaked up on him to knock him out instead of
/// following him to D, who got away. Animals that attack still count via "in combat" in defend().
bool isLamar(Entity e) {
    Hash m = nat::GET_ENTITY_MODEL(e);
    if (m == joaat("ig_lamardavis") || m == joaat("cs_lamardavis")) return true;
    return nat::IS_ENTITY_A_PED(e) && nat::GET_PED_TYPE(e) == 28;   // PED_TYPE_ANIMAL
}

bool redBlipOf(Ped p) {
    Blip b = nat::GET_BLIP_FROM_ENTITY(p);
    if (!b || !nat::DOES_BLIP_EXIST(b) || isLamar(p)) return false;
    return enemyColour(nat::GET_BLIP_COLOUR(b));
}

/// An enemy, not a companion: a person objective is often Lamar (blue blip, in combat with the Vagos too), so
/// "in combat" alone is not enough. Red blip or fighting the player.
/// Dead, dying, writhing on the floor or at 0 HP (Rückführung 2.12.: Vagos at 0/130 stayed targets for seconds).
/// Also lying flat and not ragdolling: the gardener knocked out in "Komplikationen" (3.12.) kept 101 HP and his red
/// blip, and Viktor stood over him for minutes. Head at pelvis height means lying.
bool downPed(Ped p) {
    if (!p || !nat::DOES_ENTITY_EXIST(p) || nat::IS_PED_DEAD_OR_DYING(p, TRUE) || nat::IS_PED_INJURED(p) || nat::GET_ENTITY_HEALTH(p) <= 0) return true;
    if (nat::IS_PED_RAGDOLL(p) || nat::IS_PED_IN_ANY_VEHICLE(p, FALSE)) return false;
    return nat::GET_PED_BONE_COORDS(p, 31086, 0.f, 0.f, 0.f).z - nat::GET_ENTITY_COORDS(p, TRUE).z < 0.2f;
}

bool hostilePed(Ped p, Ped me) {
    return p && p != me && nat::DOES_ENTITY_EXIST(p) && !isLamar(p) && !downPed(p) &&
           (redBlipOf(p) || nat::IS_PED_IN_COMBAT(p, me));
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// protocol

void Game::send(const std::string& type, json::Value body, const std::string& ref) {
    if (!server_.connected()) return;
    json::Value m = json::Value::object();
    m.set("v", 1);
    m.set("type", type);
    m.set("id", "m-" + std::to_string(++seq_));
    m.set("ts", static_cast<double>(epochMs()));
    if (!ref.empty()) m.set("ref", ref);
    m.set("body", std::move(body));
    server_.send(m.dump());
}

void Game::sendHello() {
    json::Value b = json::Value::object();
    b.set("game", "gtav");
    b.set("adapter", kAdapterVersion);
    b.set("gameVersion", shv::api().getGameVersion ? shv::api().getGameVersion() : -1);
    json::Value cmds = json::Value::array();
    for (auto c : kCommands) cmds.push(c);
    b.set("commands", cmds);
    json::Value effects = json::Value::array();
    json::Value needs = json::Value::object();
    for (auto& e : kEffects) {
        effects.push(e.id);
        if (e.needsVehicle) { json::Value r = json::Value::array(); r.push("in_vehicle"); needs.set(e.id, r); }
    }
    b.set("effects", effects);
    b.set("requires", needs);
    json::Value places = json::Value::array();
    for (auto& p : kPlaces) {
        json::Value o = json::Value::object();
        o.set("id", p.id);
        o.set("name", p.name);
        places.push(o);
    }
    b.set("places", places);
    json::Value modes = json::Value::array();
    modes.push("autopilot"); modes.push("copilot"); modes.push("pause");
    b.set("modes", modes);
    send("hello", b);
}

void Game::ack(const std::string& ref, bool accepted, const std::string& reason) {
    json::Value b = json::Value::object();
    b.set("accepted", accepted);
    if (!reason.empty()) b.set("reason", reason);
    send("ack", b, ref);
}

void Game::result(const std::string& ref, const std::string& status, const std::string& reason) {
    json::Value b = json::Value::object();
    b.set("status", status);
    if (!reason.empty()) b.set("reason", reason);
    send("result", b, ref);
}

void Game::event(const std::string& name, json::Value data) {
    json::Value b = json::Value::object();
    b.set("name", name);
    b.set("data", std::move(data));
    send("event", b);
    logLine("Ereignis " + name);
}

void Game::sendState() {
    Ped ped = nat::PLAYER_PED_ID();
    Player player = nat::PLAYER_ID();
    Vector3 pos = nat::GET_ENTITY_COORDS(ped, TRUE);
    Vehicle veh = currentVehicle(ped);
    int maxHealth = std::max(1, nat::GET_ENTITY_MAX_HEALTH(ped) - 100);   // peds die at 100
    float health = std::clamp((nat::GET_ENTITY_HEALTH(ped) - 100) / static_cast<float>(maxHealth), 0.f, 1.f);

    json::Value p = json::Value::object();
    json::Value posArr = json::Value::array();
    posArr.push(std::round(pos.x * 10) / 10); posArr.push(std::round(pos.y * 10) / 10); posArr.push(std::round(pos.z * 10) / 10);
    p.set("pos", posArr);
    p.set("heading", std::round(nat::GET_ENTITY_HEADING(ped)));
    p.set("speedKmh", std::round(nat::GET_ENTITY_SPEED(veh ? veh : ped) * 3.6f));
    p.set("health", std::round(health * 100) / 100);
    p.set("armor", std::round(nat::GET_PED_ARMOUR(ped)) / 100.0);
    p.set("wanted", nat::GET_PLAYER_WANTED_LEVEL(player));
    p.set("inVehicle", veh != 0);
    p.set("dead", nat::IS_PLAYER_DEAD(player) != 0);
    p.set("character", character(nat::GET_ENTITY_MODEL(ped)));
    if (long long ms = playTimeMs(); ms >= 0) p.set("playTimeMin", (double)(ms / 60000));
    p.set("armed", hasGun(ped));   // a gun anywhere in the inventory, not only in hand
    p.set("inCombat", nat::IS_PED_IN_COMBAT(ped, 0) != 0);
    // Sneaking up on an unarmed mission target, or the game asked to sneak: the studio must not offer "fight"
    // (5.12.: a fight against the gardener in "Komplikationen" failed the mission in 6 s).
    p.set("stealth", stalking_ != 0 || nowMs() < sneakUntil_);

    json::Value b = json::Value::object();
    b.set("player", p);
    if (veh) {
        json::Value v = json::Value::object();
        v.set("model", label(nat::GET_DISPLAY_NAME_FROM_VEHICLE_MODEL(nat::GET_ENTITY_MODEL(veh))));
        float engine = nat::GET_VEHICLE_ENGINE_HEALTH(veh), body = nat::GET_VEHICLE_BODY_HEALTH(veh);
        v.set("damage", std::round(std::clamp(1.f - (std::max(engine, 0.f) + std::max(body, 0.f)) / 2000.f, 0.f, 1.f) * 100) / 100);
        b.set("vehicle", v);
    } else {
        b.set("vehicle", nullptr);
    }

    json::Value w = json::Value::object();
    w.set("area", label(nat::GET_NAME_OF_ZONE(pos.x, pos.y, pos.z)));
    Hash street = 0, crossing = 0;
    nat::GET_STREET_NAME_AT_COORD(pos.x, pos.y, pos.z, &street, &crossing);
    const char* streetName = street ? nat::GET_STREET_NAME_FROM_HASH_KEY(street) : "";
    w.set("street", streetName ? streetName : "");
    char clock[8];
    std::snprintf(clock, sizeof clock, "%02d:%02d", nat::GET_CLOCK_HOURS(), nat::GET_CLOCK_MINUTES());
    w.set("time", clock);
    w.set("weather", weatherName(nat::GET_PREV_WEATHER_TYPE_HASH_NAME()));
    w.set("indoors", nat::GET_INTERIOR_FROM_ENTITY(ped) != 0);   // inside a building: the weather outside does not count
    b.set("world", w);

    json::Value f = json::Value::object();
    f.set("cutscene", nat::IS_CUTSCENE_PLAYING() != 0);
    f.set("loading", nat::GET_IS_LOADING_SCREEN_ACTIVE() != 0 || nat::IS_PLAYER_SWITCH_IN_PROGRESS() != 0 || nat::IS_SCREEN_FADED_OUT() != 0);
    f.set("mission", nat::GET_MISSION_FLAG() != 0);
    f.set("paused", nat::IS_PAUSE_MENU_ACTIVE() != 0);
    f.set("missionFailed", prev_.failed);
    f.set("help", nat::IS_HELP_MESSAGE_BEING_DISPLAYED() != 0);
    f.set("recording", rec_.enabled());   // own playthrough recorded: the studio host only collects the subtitles
    f.set("control", nat::IS_PLAYER_CONTROL_ON(nat::PLAYER_ID()) != 0);   // false: a mission script moves the figure   // tutorial/help box top left; the studio host reads it
    // Phone on screen without a call running: someone is calling (the AI never opens the phone itself).
    f.set("phoneRinging", nat::IS_PED_RINGTONE_PLAYING(nat::PLAYER_PED_ID()) != 0 && nat::IS_MOBILE_PHONE_CALL_ONGOING() == 0);
    b.set("flags", f);
    b.set("mode", mode_);

    json::Value eff = json::Value::array();
    uint64_t now = nowMs();
    for (auto& e : effects_) {
        json::Value o = json::Value::object();
        o.set("id", e.id);
        o.set("effect", e.effect);
        o.set("endsInMs", static_cast<double>(e.endsAt > now ? e.endsAt - now : 0));
        eff.push(o);
    }
    b.set("effects", eff);

    if (nextMission_.valid) {
        json::Value n = json::Value::object();
        n.set("distM", std::round(dist2d(pos, nextMission_.x, nextMission_.y)));
        b.set("nextMission", n);
    } else {
        b.set("nextMission", nullptr);
    }
    if (objective_.valid) {
        json::Value o = json::Value::object();
        o.set("kind", objective_.kind);
        o.set("route", objective_.route);
        if (objective_.kind == "person") { o.set("hostile", hostilePed(objective_.entity, ped)); o.set("armed", hasGun(objective_.entity)); }
        o.set("distM", std::round(dist2d(pos, objective_.x, objective_.y)));
        b.set("objective", o);
    } else {
        b.set("objective", nullptr);
    }
    if (task_.active) {
        json::Value t = json::Value::object();
        t.set("id", task_.id);
        t.set("cmd", task_.cmd);
        if (!task_.place.empty()) t.set("place", task_.place);
        if (task_.cmd == "goto") t.set("distM", std::round(dist2d(pos, task_.x, task_.y)));
        b.set("task", t);
    } else {
        b.set("task", nullptr);
    }
    send("state", b);
}

void Game::handle(const std::string& text) {
    json::Value m;
    if (!json::Value::parse(text, m) || !m.isObject()) { logLine("unlesbare Nachricht verworfen"); return; }
    std::string type = m["type"].asString();
    if (type == "ping") { send("pong", json::Value::object(), m["id"].asString()); return; }
    if (type == "command") { command(m["id"].asString(), m["body"]); return; }
    if (type == "hello") return;   // the studio host may introduce itself; nothing to do
    logLine("unbekannter Nachrichtentyp " + type);
}

std::string Game::unsafeReason() const {
    Player player = nat::PLAYER_ID();
    // Only a playing cutscene counts: missions preload the next one long before (e.g. "drive into the garage"),
    // and IS_CUTSCENE_ACTIVE is already true then, which froze the figure in front of the garage.
    if (nat::IS_CUTSCENE_PLAYING()) return "cutscene";
    if (nat::IS_PAUSE_MENU_ACTIVE()) return "paused";
    if (nat::GET_IS_LOADING_SCREEN_ACTIVE() || nat::IS_PLAYER_SWITCH_IN_PROGRESS() || nat::IS_SCREEN_FADED_OUT()) return "loading";
    if (nat::IS_PLAYER_DEAD(player) || !nat::IS_PLAYER_PLAYING(player)) return "player_dead";
    if (nat::IS_PLAYER_BEING_ARRESTED(player, TRUE)) return "player_busted";
    return "";
}

// ---------------------------------------------------------------------------------------------------------------
// commands

void Game::command(const std::string& id, const json::Value& body) {
    std::string cmd = body["cmd"].asString();
    if (id.empty() || cmd.empty()) { ack(id, false, "bad_command"); return; }

    if (cmd == "effect.start") {
        std::string effect = body["effect"].asString();
        int strength = std::clamp(body["strength"].asInt(1), 1, 10);
        uint64_t duration = static_cast<uint64_t>(std::max(0.0, body["durationMs"].asNumber(0)));
        std::string reason = startEffect(id, effect, strength, duration, body["viewer"].asString());
        if (!reason.empty()) { ack(id, false, reason); logLine("Effekt " + effect + " abgelehnt: " + reason); return; }
        ack(id, true);
        result(id, "done");
        return;
    }
    if (cmd == "effect.stop") {
        std::string effect = body["effect"].asString();
        ack(id, true);
        for (size_t i = effects_.size(); i-- > 0;) if (effects_[i].effect == effect) stopEffect(i, "stopped");
        result(id, "done");
        return;
    }
    if (cmd == "effect.stop_all") {
        ack(id, true);
        stopAllEffects("panic");
        result(id, "done");
        return;
    }
    if (cmd == "cutscene.skip") {
        if (!nat::IS_CUTSCENE_PLAYING()) { ack(id, false, "no_cutscene"); return; }
        ack(id, true);
        cutsceneSkipRequested_ = true;
        result(id, "done");
        return;
    }
    // The objective line at the bottom ("Warte auf Lamar.", "Steig aus.") as read by the studio: a short-lived hint
    // the mission default follows, because scripts cannot read that text.
    if (cmd == "mission.hint") {
        std::string action = body["action"].asString();
        if (action != "wait" && action != "exit" && action != "climb" && action != "sneak" && action != "detach" && action != "takedown") { ack(id, false, "bad_action"); return; }
        if (!nat::GET_MISSION_FLAG()) { ack(id, false, "no_mission"); return; }
        ack(id, true);
        double secs = body["seconds"].isNumber() ? body["seconds"].asNumber() : 20.0;
        // "Vermeide es, die Bewohner zu alarmieren" (Komplikationen 3.12.): lasts while inside, beside other hints.
        if (action == "sneak") {
            sneakUntil_ = nowMs() + (uint64_t)(std::min(std::max(secs, 10.0), 300.0) * 1000);
            ack(id, true);
            logLine("Hinweis: niemanden alarmieren, schleichen");
            result(id, "done");
            return;
        }
        // "Wenn du unbewaffnet bist, schleiche dich von hinten an einen Gegner an … bewusstlos zu schlagen": only now
        // is an unarmed person with a red blip a target (5.12.: the red dots in Michael's house are the family to
        // avoid; a takedown attempt on Jimmy in bed alarmed them all).
        if (action == "takedown") {
            takedownHintUntil_ = nowMs() + (uint64_t)(std::min(std::max(secs, 10.0), 180.0) * 1000);
            logLine("Hinweis: unbewaffnetes Ziel bewusstlos schlagen");
            result(id, "done");
            return;
        }
        hint_ = action;
        hintUntil_ = nowMs() + (uint64_t)(std::min(std::max(secs, 3.0), 45.0) * 1000);
        hintDone_ = false;
        logLine("Hinweis aus der Zielzeile: " + action);
        result(id, "done");
        return;
    }
    // Emergency: a mission script took the controls and never gave them back (Matthias 30.11.: no key works).
    if (cmd == "player.control_on") {
        ack(id, true);
        nat::SET_PLAYER_CONTROL(nat::PLAYER_ID(), TRUE, 0);
        logLine("Steuerung zurückgegeben (Studio)");
        result(id, "done");
        return;
    }
    if (cmd == "mode.set") {
        std::string mode = body["mode"].asString();
        if (mode != "autopilot" && mode != "copilot" && mode != "pause") { ack(id, false, "bad_mode"); return; }
        ack(id, true);
        setMode(mode, "studio");
        result(id, "done");
        return;
    }

    // AI player commands: only while the AI drives.
    bool known = false;
    for (auto c : kCommands) if (cmd == c) known = true;
    if (!known) { ack(id, false, "unknown_command"); return; }
    // Every refusal goes to the log, so "the AI does nothing" can be told apart from "nothing arrives".
    auto refuse = [&](const std::string& why) { ack(id, false, why); logLine("Befehl " + cmd + " abgelehnt: " + why); };
    if (mode_ == "copilot") { refuse("human_driving"); return; }
    if (mode_ == "pause") { refuse("director_pause"); return; }
    std::string unsafe = unsafeReason();
    if (!unsafe.empty()) { refuse(unsafe); return; }
    std::string reason = startTask(id, body);
    if (!reason.empty()) { refuse(reason); return; }
    ack(id, true);
    if (cmd == "stop") endTask("done");
}

std::string Game::startTask(const std::string& id, const json::Value& body) {
    Ped ped = nat::PLAYER_PED_ID();
    Vehicle veh = currentVehicle(ped);
    Task t;
    t.id = id;
    t.cmd = body["cmd"].asString();
    t.mode = body["mode"].asString(veh ? "drive" : "walk");
    t.style = body["style"].asString("normal");
    t.started = nowMs();
    t.timeoutMs = static_cast<uint64_t>(std::clamp(body["timeoutS"].asNumber(0), 0.0, 900.0) * 1000);
    t.startWanted = nat::GET_PLAYER_WANTED_LEVEL(nat::PLAYER_ID());

    if (t.cmd == "goto") {
        const json::Value& target = body["target"];
        std::string place = target["place"].asString(body["place"].asString());
        if (place == "waypoint") {
            if (!nat::IS_WAYPOINT_ACTIVE()) return "no_waypoint";
            Vector3 w = nat::GET_BLIP_INFO_ID_COORD(nat::GET_FIRST_BLIP_INFO_ID(8));
            t.x = w.x; t.y = w.y; t.z = w.z;
            float gz = 0;
            if (nat::GET_GROUND_Z_FOR_3D_COORD(w.x, w.y, 1000.f, &gz, FALSE, FALSE)) t.z = gz;
        } else if (place == "next_mission") {
            if (!nextMission_.valid) return "no_next_mission";
            t.x = nextMission_.x; t.y = nextMission_.y; t.z = nextMission_.z;
        } else if (place == "objective") {
            if (!objective_.valid) return "no_objective";
            // A moving person or vehicle (the biker, 2.12.): the mission default chases it with the right task; a
            // goto to where it was a second ago replaced the chase and let the bike escape.
            if (inMission() && objective_.entity && objective_.kind != "marker" && nat::DOES_ENTITY_EXIST(objective_.entity) &&
                nat::GET_ENTITY_SPEED(objective_.entity) > 2.f)
                return "objective_moving";
            // In autopilot the mission default already follows the objective, with more care than a plain goto
            // (reversing out, chasing, towing). Tonya's tow job 3.12.: a studio goto hung 5 minutes on the way to
            // the car, blocked the mission default, and the job's timer ran out.
            if (inMission() && objective_.valid && mode_ == "autopilot") return "mission_default";
            // An empty objective vehicle close by while we sit in a car (the bike in the house, 3.12.): the mission
            // default walks over to it; a drive there ends in front of the entrance.
            if (inMission() && veh && objective_.kind == "vehicle" && objective_.entity && nat::DOES_ENTITY_EXIST(objective_.entity) &&
                nat::GET_PED_IN_VEHICLE_SEAT(objective_.entity, -1, FALSE) == 0 &&
                dist2d(nat::GET_ENTITY_COORDS(ped, TRUE), objective_.x, objective_.y) < 80.f)
                return "objective_on_foot";
            t.x = objective_.x; t.y = objective_.y; t.z = objective_.z;
        } else if (!place.empty()) {
            const Place* p = findPlace(place);
            if (!p) return "unknown_place";
            t.x = p->x; t.y = p->y; t.z = p->z;
        } else if (target["pos"].isArray() && target["pos"].size() >= 2) {
            t.x = static_cast<float>(target["pos"].at(0).asNumber());
            t.y = static_cast<float>(target["pos"].at(1).asNumber());
            t.z = static_cast<float>(target["pos"].at(2).asNumber(0));
        } else {
            return "no_target";
        }
        t.place = place;
        if (t.mode == "drive" && !veh) return "not_in_vehicle";
        if (t.mode != "drive" && veh) t.mode = "drive";   // walking from inside a car makes no sense: drive
        // Journal: walking 2 km across town fails (the nav mesh only reaches a few hundred metres). Get a car first.
        if (!veh && place != "objective" && !(place == "next_mission" && dist2d(nat::GET_ENTITY_COORDS(ped, TRUE), t.x, t.y) < 300.f)) {
            Vector3 here = nat::GET_ENTITY_COORDS(ped, TRUE);
            if (dist2d(here, t.x, t.y) > 300.f) return "too_far_on_foot";
        }
        t.arriveDist = place == "next_mission" ? (t.mode == "drive" ? 8.f : 2.f) : place == "objective" ? (t.mode == "drive" ? 10.f : 2.5f) : t.mode == "drive" ? 30.f : 4.f;
        if (place == "objective" && t.mode == "walk") t.mode = "run";
        if (!t.timeoutMs) t.timeoutMs = 600000;
    } else if (t.cmd == "enter_vehicle") {
        if (veh) return "already_in_vehicle";
        // Journal 30.11.: walking up to a car 60 m away took longer than 20 s. Sprint, and allow 40 s.
        if (!t.timeoutMs) t.timeoutMs = 40000;
    } else if (t.cmd == "exit_vehicle") {
        if (!veh) return "not_in_vehicle";
        if (!t.timeoutMs) t.timeoutMs = 10000;
    } else if (t.cmd == "wander" || t.cmd == "flee") {
        if (!t.timeoutMs) t.timeoutMs = t.cmd == "flee" ? 60000 : 120000;
    } else if (t.cmd == "fight") {
        // Journal 30.11.: the AI ordered "fight" while badly hurt and died; below 70 % health the mod refuses.
        int maxHealth = std::max(1, nat::GET_ENTITY_MAX_HEALTH(ped) - 100);
        if (nat::GET_ENTITY_HEALTH(ped) - 100 < maxHealth * 7 / 10) return "too_hurt";
        // 3.12.: one mugger at 20:26, then "fight" every minute for 50 minutes with nobody there; the task blocked
        // the way to the next mission. Nobody fighting us within 60 m: refuse, so the AI player sees it.
        if (!inMission() && !anyoneFighting(ped)) return "no_enemy";
        if (!t.timeoutMs) t.timeoutMs = 30000;
    } else if (t.cmd == "idle") {
        t.timeoutMs = static_cast<uint64_t>(std::clamp(body["seconds"].asNumber(10), 2.0, 60.0) * 1000);
    }

    if (task_.active) endTask("replaced");
    task_ = t;
    task_.active = true;
    defaultActive_ = false;
    applyTask();
    logLine("Befehl " + t.cmd + (t.place.empty() ? "" : " " + t.place));
    return "";
}

/// Issues the engine task for the current command (again after being stuck).
void Game::applyTask() {
    Ped ped = nat::PLAYER_PED_ID();
    Vehicle veh = currentVehicle(ped);
    const Task& t = task_;
    if (t.cmd == "goto") {
        if (veh && !t.longRoute) {
            // Journal: long-range routes often never got going (0 km/h right after getting in). After being stuck,
            // drive a short hop of 400 m towards the target on the nearest road, then the long route again.
            Vector3 here = nat::GET_ENTITY_COORDS(ped, TRUE);
            float dx = t.x - here.x, dy = t.y - here.y, d = std::max(1.f, std::sqrt(dx * dx + dy * dy));
            float hx = here.x + dx / d * std::min(400.f, d), hy = here.y + dy / d * std::min(400.f, d);
            Vector3 node{};
            float heading = 0;
            if (nat::GET_CLOSEST_VEHICLE_NODE_WITH_HEADING(hx, hy, here.z, &node, &heading, 1, 3.f, 0.f)) { hx = node.x; hy = node.y; }
            nat::TASK_VEHICLE_DRIVE_TO_COORD(ped, veh, hx, hy, node.z, cruiseSpeed(t.style), 0, 0, drivingStyle(t.style), 15.f, 0.f);
            task_.hopX = hx;
            task_.hopY = hy;
        }
        else if (veh) nat::TASK_VEHICLE_DRIVE_TO_COORD_LONGRANGE(ped, veh, t.x, t.y, t.z, cruiseSpeed(t.style), drivingStyle(t.style), 20.f);
        else nat::TASK_FOLLOW_NAV_MESH_TO_COORD(ped, t.x, t.y, t.z, t.mode == "run" ? 2.f : 1.f, -1, 2.f, 0, 40000.f);
    } else if (t.cmd == "enter_vehicle") {
        static int handles[256];
        int n = shv::api().worldGetAllVehicles(handles, 256);
        Vector3 pos = nat::GET_ENTITY_COORDS(ped, TRUE);
        Vehicle best = 0;
        float bestDist = 80.f;
        if (objective_.valid && objective_.kind == "vehicle" && nat::IS_VEHICLE_DRIVEABLE(objective_.entity, FALSE) &&
            dist2d(nat::GET_ENTITY_COORDS(objective_.entity, TRUE), pos.x, pos.y) < 150.f)
            best = objective_.entity;   // the mission wants this car
        bool missionCar = best != 0;
        for (int i = 0; i < n && !missionCar; i++) {
            if (!nat::IS_VEHICLE_DRIVEABLE(handles[i], FALSE)) continue;
            if (nat::IS_ENTITY_DEAD(handles[i], FALSE)) continue;
            // Journal 30.11.: chasing cars that drive away ended in timeouts. Only parked or standing ones.
            if (nat::GET_ENTITY_SPEED(handles[i]) > 2.f) continue;
            // Journal 30.11.: jacking cars waiting at lights ended in fights with the owner (2 deaths). Empty only.
            if (nat::GET_PED_IN_VEHICLE_SEAT(handles[i], -1, FALSE) != 0) continue;
            if (handles[i] == abandoned_) continue;   // the car that got trapped
            if (nat::GET_INTERIOR_FROM_ENTITY(handles[i]) != 0) continue;   // showroom cars cannot leave the building
            Vector3 vp = nat::GET_ENTITY_COORDS(handles[i], TRUE);
            float d = dist2d(vp, pos.x, pos.y);
            if (d < bestDist && std::fabs(vp.z - pos.z) < 5.f) { best = handles[i]; bestDist = d; }
        }
        if (!best) { endTask("failed", "no_vehicle_near"); return; }
        nat::TASK_ENTER_VEHICLE(ped, best, 35000, -1, 3.f, 1, nullptr);
    } else if (t.cmd == "exit_vehicle") {
        nat::TASK_LEAVE_VEHICLE(ped, veh, 0);
    } else if (t.cmd == "wander") {
        if (veh) nat::TASK_VEHICLE_DRIVE_WANDER(ped, veh, cruiseSpeed(t.style), drivingStyle(t.style));
        else nat::TASK_WANDER_STANDARD(ped, 10.f, 10);
    } else if (t.cmd == "flee") {
        Vector3 pos = nat::GET_ENTITY_COORDS(ped, TRUE);
        if (veh) nat::TASK_VEHICLE_DRIVE_WANDER(ped, veh, 40.f, drivingStyle("reckless"));
        else nat::TASK_SMART_FLEE_COORD(ped, pos.x, pos.y, pos.z, 300.f, -1, FALSE, FALSE);
    } else if (t.cmd == "fight") {
        if (inMission()) {
            // In a mission "fight" means the targeted shoot-out of defend() (nearest red blip, gun drawn).
            defendUntil_ = 0;
            defend();
        } else {
            nat::TASK_COMBAT_HATED_TARGETS_AROUND_PED(ped, 60.f, 0);
        }
    } else if (t.cmd == "idle") {
        nat::CLEAR_PED_TASKS(ped);
        if (!veh) nat::TASK_START_SCENARIO_IN_PLACE(ped, "WORLD_HUMAN_SMOKING", 0, TRUE);
    } else if (t.cmd == "stop") {
        nat::CLEAR_PED_TASKS(ped);
        holdDefaultUntil_ = nowMs() + 10000;
    }
}

void Game::endTask(const std::string& status, const std::string& reason) {
    if (!task_.active) return;
    task_.active = false;
    result(task_.id, status, reason);
    if (status == "done" && task_.cmd == "goto") {
        json::Value d = json::Value::object();
        d.set("ref", task_.id);
        if (!task_.place.empty()) d.set("place", task_.place);
        event("arrived", d);
    } else if (status == "failed") {
        json::Value d = json::Value::object();
        d.set("ref", task_.id);
        d.set("cmd", task_.cmd);
        d.set("reason", reason);
        event("task_failed", d);
    }
    if (task_.cmd == "idle") nat::CLEAR_PED_TASKS(nat::PLAYER_PED_ID());
}

/// Once a second: is the running command done, failed or stuck?
void Game::taskProgress() {
    if (!task_.active) return;
    Ped ped = nat::PLAYER_PED_ID();
    Player player = nat::PLAYER_ID();
    Vehicle veh = currentVehicle(ped);
    uint64_t now = nowMs();
    if (nat::IS_PLAYER_DEAD(player)) { endTask("failed", "died"); return; }
    if (nat::IS_PLAYER_BEING_ARRESTED(player, TRUE)) { endTask("failed", "busted"); return; }
    Vector3 pos = nat::GET_ENTITY_COORDS(ped, TRUE);
    const std::string& c = task_.cmd;
    if (c == "goto") {
        if (task_.place == "objective") {
            if (!objective_.valid) { endTask("done", "objective_changed"); return; }   // reached or the mission moved on
            if (std::fabs(objective_.x - task_.x) + std::fabs(objective_.y - task_.y) > 10.f) {
                task_.x = objective_.x; task_.y = objective_.y; task_.z = objective_.z;
                applyTask();
            }
        }
        if (dist2d(pos, task_.x, task_.y) <= task_.arriveDist) { endTask("done"); return; }
        // Mission starts sit on pavements or in yards (Simeon's dealership): the last 120 m on foot.
        if (task_.place == "next_mission" && veh && dist2d(pos, task_.x, task_.y) < 120.f) {
            nat::TASK_LEAVE_VEHICLE(ped, veh, 0);
            task_.mode = "run";
            task_.arriveDist = 2.f;
            logLine("Missionsstart nah: letzte Meter zu Fuß");
            return;
        }
        if (task_.place == "next_mission" && !veh && task_.mode == "run") {
            if (!nat::IS_PED_IN_ANY_VEHICLE(ped, TRUE) && task_.stillSince == 0) { applyTask(); task_.stillSince = now; }
        } else if (task_.mode == "drive" && !veh) { endTask("failed", "vehicle_lost"); return; }
        if (veh && nat::IS_ENTITY_DEAD(veh, FALSE)) { endTask("failed", "vehicle_destroyed"); return; }
    } else if (c == "enter_vehicle") {
        if (veh) { endTask("done"); return; }
    } else if (c == "exit_vehicle") {
        if (!veh) { endTask("done"); return; }
    } else if (c == "fight" && inMission()) {
        // Mission fight runs through defend(); nobody to fight after 3 s: hand back to the mission default.
        if (now - task_.started > 3000 && !(defendAgainst_ && now < defendUntil_)) { endTask("done", "no_enemy"); return; }
    } else if (c == "fight") {
        if (now - task_.started > 3000 && !anyoneFighting(ped)) { endTask("done", "no_enemy"); return; }
    } else if (c == "flee") {
        if (task_.startWanted > 0 && nat::GET_PLAYER_WANTED_LEVEL(player) == 0) { endTask("done", "escaped"); return; }
    }
    if (task_.timeoutMs && now - task_.started >= task_.timeoutMs) {
        // Wandering, fleeing, fighting and idling simply run out; a trip that did not arrive has failed.
        if (c == "goto" || c == "enter_vehicle" || c == "exit_vehicle") endTask("failed", "timeout");
        else endTask("done");
        return;
    }
    // Stuck: a moving command without movement for 15 s. Retry once, then give up so the AI decides anew.
    bool moving = c == "goto" || (c == "wander" && veh) || (c == "flee" && veh);
    if (!moving) return;
    float speed = nat::GET_ENTITY_SPEED(veh ? veh : ped);
    bool forcedStuck = false;
    // A hop reached before the switch: the next hop, not a "stuck".
    // Journal 30.11. noon: at the port the next hop landed where the car already stood, and the endless re-hops
    // hid the standstill for 10 minutes. Hops "reached" while standing count; three of them = stuck.
    if (c == "goto" && !task_.longRoute && veh && task_.hopX != 0 && dist2d(nat::GET_ENTITY_COORDS(ped, TRUE), task_.hopX, task_.hopY) < 40.f) {
        if (speed < 1.f) task_.emptyHops++; else task_.emptyHops = 0;
        if (task_.emptyHops < 3) {
            task_.stillSince = 0;
            applyTask();
            return;
        }
        task_.emptyHops = 0;
        task_.stillSince = now - 30000;   // fall through to the stuck handling right away
        forcedStuck = true;
    }
    if (speed > 1.f) {
        task_.stillSince = 0;
        // After 20 s of driving on hops, switch to the long route (it knows the way better).
        if (c == "goto" && !task_.longRoute && veh && ++task_.hopSeconds > 20) { task_.longRoute = true; task_.hopSeconds = 0; applyTask(); }
        return;
    }
    if (!task_.stillSince) { task_.stillSince = now; return; }
    // Queue or red light: just wait. Not when the hops already ran empty (1.12.: the next hop lay where the car
    // stood, so it braked at a green light, and this check kept hiding it for minutes).
    if (!forcedStuck && waitingInTraffic(ped, veh)) { task_.stillSince = now; return; }
    // In a car 25 s: lights and traffic jams often hold it 15 s (journal 30.11.: many "stuck" in normal traffic).
    if (now - task_.stillSince < (veh ? 25000u : 15000u)) return;
    task_.stillSince = now;
    task_.stuckCount++;
    json::Value d = json::Value::object();
    d.set("ref", task_.id);
    d.set("cmd", c);
    event("stuck", d);
    // Journal 30.11. morning: 30 minutes stuck at the same spot in a fenced yard. Three times stuck within 60 m:
    // leave this car, walk off, and never take it again.
    Vector3 here = nat::GET_ENTITY_COORDS(ped, TRUE);
    if (dist2d(here, trapX_, trapY_) < 60.f) trapCount_++; else { trapCount_ = 1; trapX_ = here.x; trapY_ = here.y; }
    if (veh && trapCount_ >= 3) {
        trapCount_ = 0;
        abandoned_ = veh;
        endTask("failed", "trapped");
        nat::TASK_LEAVE_VEHICLE(ped, veh, 0);
        holdDefaultUntil_ = nowMs() + 4000;
        defaultActive_ = false;
        logLine("Sitzt in der Falle: lässt das Auto stehen");
        return;
    }
    if (task_.stuckCount >= 2) { endTask("failed", "stuck"); return; }
    task_.longRoute = false;
    task_.hopSeconds = 0;
    // Journal (night 29.11.): parked cars and driveways kept the drive task at 0 km/h. Back out first, then retry.
    if (veh) {
        nat::TASK_VEHICLE_TEMP_ACTION(ped, veh, 28, 1500);
        shv::wait(1500);
    }
    applyTask();
}

/// Standing still for a reason: red light, or a car right in front (queue, jam). Then waiting is right and backing up
/// makes no sense (Matthias 30.11.: "hinter einem Auto oder an der Ampel fährt er kurz rückwärts"). Pressed against
/// something (wall, fence, a car it rammed) is no waiting, and a "queue" that has not moved for 25 s is a parked car.
bool Game::waitingInTraffic(Ped ped, Vehicle veh) {
    if (!veh) return false;
    uint64_t now = nowMs();
    bool reason = false;
    if (nat::IS_VEHICLE_STOPPED_AT_TRAFFIC_LIGHTS(veh)) reason = true;
    else if (!nat::HAS_ENTITY_COLLIDED_WITH_ANYTHING(veh)) {
        Vector3 pos = nat::GET_ENTITY_COORDS(veh, TRUE);
        Vector3 fwd = nat::GET_ENTITY_FORWARD_VECTOR(veh);
        static int handles[256];
        int n = shv::api().worldGetAllVehicles(handles, 256);
        for (int i = 0; i < n && !reason; i++) {
            if (handles[i] == veh) continue;
            Vector3 p = nat::GET_ENTITY_COORDS(handles[i], TRUE);
            float dx = p.x - pos.x, dy = p.y - pos.y;
            float ahead = dx * fwd.x + dy * fwd.y;
            float side = std::fabs(dx * fwd.y - dy * fwd.x);
            if (ahead > 1.5f && ahead < 12.f && side < 2.5f && std::fabs(p.z - pos.z) < 3.f) reason = true;
        }
    }
    (void)ped;
    if (!reason) { trafficSince_ = 0; return false; }
    if (!trafficSince_) trafficSince_ = now;
    return now - trafficSince_ < 25000;
}

/// Hit back when someone attacks the figure (a car owner pulling it out, a gang member): only while the AI plays,
/// for up to 20 s or until the attacker is down; then the mission objective or the cruising takes over again.

void Game::defend() {
    bool mission = inMission();
    // A studio "fight" outside missions runs its own task; in a mission it uses this targeted one.
    if (mode_ != "autopilot" || (task_.active && task_.cmd == "fight" && !mission)) return;
    Ped ped = nat::PLAYER_PED_ID();
    if (nat::IS_PED_DEAD_OR_DYING(ped, TRUE)) return;
    // In a car the answer is driving away, not climbing out to fight (journal: 12 deaths that way).
    if (nat::IS_PED_IN_ANY_VEHICLE(ped, FALSE)) return;
    if (nowMs() < shootUntil_) return;   // a direct shoot task runs (see defaultBehavior): do not cancel it
    Ped buddy = (followPerson_ && nat::DOES_ENTITY_EXIST(followPerson_)) ? followPerson_ : 0;
    static int peds[256];
    int n = shv::api().worldGetAllPeds(peds, 256);
    Vector3 pos = nat::GET_ENTITY_COORDS(ped, TRUE);
    Ped attacker = 0;
    // Mission shoot-outs happen at range, and the gangsters may shoot at Lamar first (Rückführung, Matthias 30.11.).
    const float range = mission ? 60.f : 25.f;
    float best = range, bestScore = 1e9f;
    for (int i = 0; i < n; i++) {
        // Writhing on the floor counts as down: Matthias 1.12. saw Viktor keep shooting a Vago whose blip was gone.
        if (peds[i] == ped || peds[i] == buddy || downPed(peds[i])) continue;
        if (peds[i] == stalkIgnore_ && nowMs() < stalkIgnoreUntil_ && !nat::IS_PED_IN_COMBAT(peds[i], ped)) continue;
        // Enemies in a mission carry a red blip on the map right away (Matthias 30.11.), even before they shoot.
        Blip b = mission ? nat::GET_BLIP_FROM_ENTITY(peds[i]) : 0;
        bool redBlip = b && redBlipOf(peds[i]);
        if (!redBlip && !nat::IS_PED_IN_COMBAT(peds[i], ped) && !(mission && buddy && nat::IS_PED_IN_COMBAT(peds[i], buddy))) continue;
        int type = nat::GET_PED_TYPE(peds[i]);
        if (type == 6 || type == 27 || type == 29) continue;
        // An unarmed person is a target only if he fights us, is the one we are already after, or is the mission
        // objective itself. Red dots without a gun are people to avoid: the family in "Komplikationen", and the
        // gardener need not be knocked out at all (Matthias 5.12.); the takedown hint is only a tutorial.
        if (mission && !hasGun(peds[i]) && !nat::IS_PED_IN_COMBAT(peds[i], ped) && peds[i] != stalking_ &&
            !(objective_.valid && objective_.entity == peds[i])) continue;   // cop, SWAT, army: fighting them only ends in death
        float d = dist2d(nat::GET_ENTITY_COORDS(peds[i], TRUE), pos.x, pos.y);
        // In a mission prefer the gunman we can actually hit: one hidden behind cover counts 15 m further away
        // (test 2.12.: Viktor kept aiming at a crouched one while another stood in the open).
        if (d >= range) continue;
        float score = d;
        if (mission && d < bestScore && !boneVisible(ped, peds[i], 24818) && !boneVisible(ped, peds[i], 31086)) score += 15.f;
        if (score < bestScore) { bestScore = score; best = d; attacker = peds[i]; }
    }
    // The objective itself is the enemy (a person with a red blip, out of the scan range or not yet shooting):
    // go for it instead of standing there with "task: null" (Rückführung, leitfaden 1.12.).
    if (!attacker && mission && objective_.valid && objective_.kind == "person" && objective_.entity != buddy &&
        hostilePed(objective_.entity, ped) &&
        !(objective_.entity == stalkIgnore_ && nowMs() < stalkIgnoreUntil_)) {
        float od = dist2d(nat::GET_ENTITY_COORDS(objective_.entity, TRUE), pos.x, pos.y);
        if (od < 65.f) { attacker = objective_.entity; best = od; }
    }
    if (!attacker) return;
    bool fighting = nat::IS_PED_IN_COMBAT(ped, 0) != 0;
    // Matthias 1.12.: after the fist fight in the garage the Vagos drop a pistol, Viktor picked it up but kept
    // punching. A gun in the pocket and fists (or a worse weapon) in hand: draw it and start over with it.
    // An unarmed target ("Schalte den Gärtner aus", Komplikationen 3.12.): any shot alerted the house and failed the
    // mission, and walking straight at him from the front made him run at 9 m. The game's hint says: unarmed, sneak
    // up from behind, knock him out. So: fists, stealth, a point behind his back, takedown at arm's length; if he
    // notices and runs, chase him with fists, never the gun.
    if (mission && !hasGun(attacker)) {
        uint64_t now = nowMs();
        // 5.12.: inside Michael's house the mod started a takedown on someone 2 m away behind a wall ("Vermeide es,
        // die Bewohner zu alarmieren"). Only the gardener outside is to be knocked out: never stalk inside a
        // building, and only start on someone we can actually see (once started, a moment behind cover is fine).
        bool indoors = nat::GET_INTERIOR_FROM_ENTITY(ped) != 0;
        bool seen = boneVisible(ped, attacker, 31086) || boneVisible(ped, attacker, 24818);
        if (indoors || (stalking_ != attacker && !seen)) {
            if (stalking_) {
                logLine(indoors ? "Anschleichen: im Haus nie, Bewohner nicht alarmieren" : "Anschleichen: Ziel nicht zu sehen (Wand?), lässt es");
                stalking_ = 0;
                stalkPhase_ = -1;
                defendAgainst_ = 0;
                defendUntil_ = 0;
                takedownUntil_ = 0;
                nat::CLEAR_PED_TASKS(ped);
                defaultActive_ = false;
            }
            return;
        }
        defendAgainst_ = attacker;
        defendUntil_ = now + 6000;
        if (nat::GET_SELECTED_PED_WEAPON(ped) != kUnarmed) nat::SET_CURRENT_PED_WEAPON(ped, kUnarmed, TRUE);
        bool aware = nat::IS_PED_FLEEING(attacker) || nat::IS_PED_IN_COMBAT(attacker, ped);
        Vector3 tp = nat::GET_ENTITY_COORDS(attacker, TRUE);
        Vector3 fwd = nat::GET_ENTITY_FORWARD_VECTOR(attacker);
        float dx = pos.x - tp.x, dy = pos.y - tp.y;
        float d = std::max(0.01f, std::sqrt(dx * dx + dy * dy));
        bool behind = (dx * fwd.x + dy * fwd.y) / d < -0.3f;   // we stand in his back
        int phase = aware ? 3 : d < 2.6f ? 2 : (behind && d < 7.f) ? 1 : 0;
        if (stalking_ != attacker) logLine("Unbewaffnetes Ziel: schleicht sich mit Fäusten von hinten an (" + std::to_string((int)d) + " m)");
        if (phase != stalkPhase_ || stalking_ != attacker) {
            static const char* names[] = {"umgeht ihn nach hinten", "von hinten heran", "Takedown", "er hat ihn bemerkt: hinterher, Fäuste"};
            logLine(std::string("Anschleichen: ") + names[phase] + " (" + std::to_string((int)d) + " m)");
        }
        nat::SET_PED_STEALTH_MOVEMENT(ped, aware ? FALSE : TRUE, "DEFAULT_ACTION");
        bool changed = phase != stalkPhase_ || stalking_ != attacker;
        if (stalking_ != attacker) { stalkBestD_ = d; stalkProgressAt_ = now; }
        else if (d < stalkBestD_ - 1.f) { stalkBestD_ = d; stalkProgressAt_ = now; }
        // Going round him or creeping up (not the takedown, not the chase): no metre closer in 20 s means the point
        // behind him cannot be reached. Give up on him for 90 s instead of standing there (5.12., one hour).
        if (phase <= 1 && now - stalkProgressAt_ > 20000) {
            logLine("Anschleichen: seit 20 s nicht näher (" + std::to_string((int)d) + " m), lässt ihn 90 s in Ruhe");
            stalkIgnore_ = attacker;
            stalkIgnoreUntil_ = now + 90000;
            stalking_ = 0;
            stalkPhase_ = -1;
            defendAgainst_ = 0;
            defendUntil_ = 0;
            nat::CLEAR_PED_TASKS(ped);
            nat::SET_PED_STEALTH_MOVEMENT(ped, FALSE, "DEFAULT_ACTION");
            defaultActive_ = false;
            return;
        }
        stalking_ = attacker;
        stalkPhase_ = phase;
        if (phase == 2) {
            // 3.12.: stood 2 m behind the gardener for minutes. Face him, no task in the way, then the stealth takedown
            // as the help box says: hold aim (right mouse) and press R. 5.12.: R alone did nothing three times, and
            // the combat task that followed drew the pistol, the gardener ran and the mission failed. So: aim + R,
            // again and again, never the combat task against an unarmed target.
            if (changed) takedownTries_ = 0;
            if (changed || now - stalkIssued_ > 1500) {
                stalkIssued_ = now;
                defaultActive_ = false;
                takedownTries_++;
                nat::CLEAR_PED_TASKS(ped);
                nat::SET_ENTITY_HEADING(ped, std::atan2(-(tp.x - pos.x), tp.y - pos.y) * 57.2958f);
                takedownUntil_ = now + 1200;   // aim the whole time, R in the last 600 ms (see the frame loop)
            }
        } else if (phase == 3) {
            // He noticed us and runs: after him on foot, punch at arm's length. No TASK_COMBAT_PED: it draws the gun.
            if (d < 1.8f) {
                if (now - stalkIssued_ > 700) {
                    stalkIssued_ = now;
                    nat::SET_ENTITY_HEADING(ped, std::atan2(-(tp.x - pos.x), tp.y - pos.y) * 57.2958f);
                    punchUntil_ = now + 300;
                }
            } else if (changed || now - stalkIssued_ > 800) {
                stalkIssued_ = now;
                nat::TASK_FOLLOW_NAV_MESH_TO_COORD(ped, tp.x, tp.y, tp.z, 3.f, -1, 0.5f, 0, 40000.f);
            }
            defaultActive_ = false;
        } else if (phase == 0 && d < 10.f && now - stalkWaitStart_ < 40000) {
            // 5.12.: walking round him at 4–10 m crossed his view and he noticed us at 4 m. Closer than 10 m and not
            // in his back: stand still (crouched) until he turns away while working, at most 40 s, then go anyway.
            if (!stalkWaitStart_) {
                stalkWaitStart_ = now;
                nat::CLEAR_PED_TASKS(ped);
                logLine("Anschleichen: wartet, bis er den Rücken zudreht (" + std::to_string((int)d) + " m)");
            }
            stalkProgressAt_ = now;   // waiting is not being stuck
            defaultActive_ = false;
        } else if (changed || now - stalkIssued_ > 1000) {
            if (phase != 0 || d >= 12.f) stalkWaitStart_ = 0;   // behind him or far again: a new wait later is allowed
            // a point in his back: 4 m while going round him, 0.8 m once behind
            float back = phase == 0 ? 4.f : 0.8f;
            stalkIssued_ = now;
            nat::TASK_FOLLOW_NAV_MESH_TO_COORD(ped, tp.x - fwd.x * back, tp.y - fwd.y * back, tp.z, 1.f, -1, 0.3f, 0, 40000.f);
            defaultActive_ = false;
        }
        return;
    }
    if (stalking_) { stalking_ = 0; stalkPhase_ = -1; nat::SET_PED_STEALTH_MOVEMENT(ped, FALSE, "DEFAULT_ACTION"); }
    if (mission && ensureBestWeaponEquipped(ped)) {
        defendUntil_ = 0;   // re-issue the fight below with the gun
        fighting = false;
        logLine("Waffe in der Tasche: zieht sie sofort");
    }
    // Same attacker and the fight task still running: nothing to do. If the task ended (journal 1.12.: "defending"
    // but 0 km/h and taking hits), give it again; standing still right next to him also counts as ended.
    bool engaged = fighting && (best > 4.f || nat::GET_ENTITY_SPEED(ped) > 0.2f);
    if (attacker == defendAgainst_ && nowMs() < defendUntil_ && engaged) return;
    // Same target, still up, combat given less than 4 s ago: the player ped drops out of "in combat" between the
    // bursts of shootControl(); re-issuing every second (Rückführung 2.12.) only restarted its aim each time.
    if (mission && attacker == defendAgainst_ && nowMs() < defendUntil_ && !downPed(attacker) && nowMs() - lastCombatIssue_ < 4000) return;
    // Already fighting: a new nearest gunman must not restart the combat task (23:2x: re-issued every 2 s, which
    // pulled him out of cover each time; 36 deaths in an hour).
    if (mission && defendAgainst_ && nowMs() < defendUntil_ && fighting && !downPed(defendAgainst_) && !(mission && !redBlipOf(defendAgainst_) && attacker != defendAgainst_)) return;   // target down: next one
    if (mission) {
        // A story shoot-out is the objective itself: no running away. Without a gun, the objective marker usually
        // is the pistol on the floor ("Nimm die Waffe"), so the mission default walks there first.
        // IS_PED_ARMED only looks at the weapon in hand: after a control reset Franklin held his fists and ran for
        // pickups although a pistol was in his pocket (22:2x). Ask for the best weapon he carries instead.
        Hash bestWeapon = nat::GET_BEST_PED_WEAPON(ped, FALSE);
        if (bestWeapon == 0xA2719263u /* WEAPON_UNARMED */ || bestWeapon == 0) {
            uint64_t now = nowMs();
            // Matthias 1.12.: the garage starts with a fist fight. Someone right next to us: fists now, no gun hunt.
            if (best < 10.f) {
                defendAgainst_ = attacker;
                defendUntil_ = now + 15000;
                nat::TASK_COMBAT_PED(ped, attacker, 0, 16);
                defaultActive_ = false;
                logLine("Mission: Gegner direkt vor ihm, Faustkampf");
                event("defending");
                return;
            }
            if (now - unarmedLogged_ < 4000) return;
            unarmedLogged_ = now;
            // The gun on the floor is a pickup without a blip: run to the nearest one (dead gunmen drop theirs too).
            static int pickups[128];
            int np = shv::api().worldGetAllPickups ? shv::api().worldGetAllPickups(pickups, 128) : 0;
            float bestP = 35.f;
            Vector3 target{};
            bool found = false;
            for (int i = 0; i < np; i++) {
                Vector3 p = nat::GET_ENTITY_COORDS(pickups[i], TRUE);
                float d = dist2d(p, pos.x, pos.y);
                bool skip = false;
                for (auto& u : badPickups_) if (dist2d(p, u.first, u.second) < 1.f) skip = true;
                if (!skip && d < bestP && std::fabs(p.z - pos.z) < 4.f) { bestP = d; target = p; found = true; }
            }
            if (!noGunSince_) noGunSince_ = now;
            if (found && now - noGunSince_ > 300000 && attacker) found = false;   // 5 min of failed gun runs: go for him
            if (found) {
                // Crouched behind cover the figure ignored the walk task (30.11.): clear first. Still not one step
                // closer after three tries: that pickup cannot be reached (behind a fence), forget it.
                if (dist2d(pos, lastPickupX_, lastPickupY_) < 0.5f) {
                    nat::CLEAR_PED_TASKS(ped);
                    if (++pickupTries_ >= 3) { if (badPickups_.empty()) badPickupsSince_ = now; badPickups_.push_back({target.x, target.y}); pickupTries_ = 0; logLine("Waffe nicht erreichbar, nächste"); }
                } else {
                    pickupTries_ = 0;
                }
                lastPickupX_ = pos.x; lastPickupY_ = pos.y;
                nat::TASK_FOLLOW_NAV_MESH_TO_COORD(ped, target.x, target.y, target.z, 3.f, -1, 0.3f, 0, 40000.f);
                holdDefaultUntil_ = now + 4500;
                defaultActive_ = false;
                logLine("Schießerei ohne Waffe: rennt zur Waffe am Boden (" + std::to_string((int)bestP) + " m, Steuerung " +
                        (nat::IS_PLAYER_CONTROL_ON(nat::PLAYER_ID()) ? "an" : "aus") + ", Ziel " + std::to_string((int)target.x) + "/" +
                        std::to_string((int)target.y) + "/" + std::to_string((int)target.z) + ", ich " + std::to_string((int)pos.x) + "/" +
                        std::to_string((int)pos.y) + "/" + std::to_string((int)pos.z) + ")");
            } else {
                // 1.12. night: 40 minutes with an empty pistol and every pickup crossed off. Try them again every
                // 2 minutes, and a gunman close by gets fists meanwhile.
                if (!badPickups_.empty() && now - badPickupsSince_ > 120000) { badPickups_.clear(); logLine("Waffen am Boden: neuer Versuch"); }
                // Close: fists. Far but no gun anywhere for 5 minutes (1.12., 1.5 h deadlock with the last Vago
                // hidden somewhere): go for him anyway; a death at least restarts from the checkpoint.
                if (!noGunSince_) noGunSince_ = now;
                if (best < 8.f || now - noGunSince_ > 300000) {
                    defendAgainst_ = attacker;
                    defendUntil_ = now + 20000;
                    nat::TASK_COMBAT_PED(ped, attacker, 0, 16);
                    defaultActive_ = false;
                    logLine(best < 8.f ? "Schießerei ohne Waffe: Gegner ganz nah, Fäuste" :
                                         "Schießerei ohne Waffe seit 5 min: geht auf den letzten Gegner los (" + std::to_string((int)best) + " m)");
                } else {
                    logLine("Schießerei ohne Waffe: keine Waffe in der Nähe, bleibt beim Ziel");
                }
                return;
            }
            return;
        }
        noGunSince_ = 0;
        defendAgainst_ = attacker;
        defendUntil_ = nowMs() + 30000;
        nat::SET_CURRENT_PED_WEAPON(ped, bestWeapon, TRUE);
        nat::SET_PED_COMBAT_ATTRIBUTES(ped, 0, TRUE);    // use cover
        nat::SET_PED_COMBAT_ATTRIBUTES(ped, 46, TRUE);   // always fight
        nat::SET_PED_COMBAT_ABILITY(ped, 2);             // professional
        // defensive: hold cover instead of charging; after the watchdog found him frozen: advance
        nat::SET_PED_COMBAT_MOVEMENT(ped, nowMs() < advanceUntil_ ? 2 : 1);
        nat::SET_PED_COMBAT_RANGE(ped, 1);               // medium range
        nat::SET_PED_ACCURACY(ped, 75);
        // A concrete target: "hated targets around" left the player ped without a real enemy, he aimed at the
        // floor (Matthias 1.12.). The nearest gunman (red blip / in combat with us or Lamar) it is.
        nat::TASK_COMBAT_PED(ped, attacker, 0, 16);
        lastCombatIssue_ = nowMs();
        defaultActive_ = false;
        logLine("Schießerei in der Mission: zielt auf den nächsten Gegner (" + std::to_string((int)best) + " m)");
        event("defending");
        return;
    }
    defendAgainst_ = attacker;
    defendUntil_ = nowMs() + 20000;
    // Journal (night 29.11.): 7 deaths on foot, fist-fighting after jacking a car. Hurt: run instead of fighting.
    int maxHealth = std::max(1, nat::GET_ENTITY_MAX_HEALTH(ped) - 100);
    // Journal 30.11.: still 2 deaths an hour in fist fights at the beach; below 70 % he runs.
    if (nat::GET_ENTITY_HEALTH(ped) - 100 < maxHealth * 7 / 10) {
        nat::TASK_SMART_FLEE_PED(ped, attacker, 150.f, 20000, FALSE, TRUE);
        defaultActive_ = false;
        logLine("Angegriffen und verletzt: läuft weg");
        event("defending");
        return;
    }
    nat::TASK_COMBAT_PED(ped, attacker, 0, 16);
    defaultActive_ = false;
    logLine("Wehrt sich gegen Angreifer");
    event("defending");
}

/// Flight from the police: every 8 s a new target 700 m away, in the direction pointing away from the police cars
/// and officers nearby (their search circles on the minimap are around them), snapped to the nearest road, driven
/// at full speed. A cop ahead gets avoided because the direction always points away from all of them.
void Game::fleeFromPolice(Ped ped, Vehicle veh) {
    fleePicked_ = nowMs();
    Vector3 pos = nat::GET_ENTITY_COORDS(ped, TRUE);
    static int peds[256];
    int n = shv::api().worldGetAllPeds(peds, 256);
    float ax = 0, ay = 0;
    int cops = 0;
    for (int i = 0; i < n; i++) {
        int type = nat::GET_PED_TYPE(peds[i]);
        if (peds[i] == ped || (type != 6 && type != 27) || nat::IS_PED_DEAD_OR_DYING(peds[i], TRUE)) continue;
        Vector3 c = nat::GET_ENTITY_COORDS(peds[i], TRUE);
        float dx = pos.x - c.x, dy = pos.y - c.y, d = std::sqrt(dx * dx + dy * dy);
        if (d < 1.f || d > 400.f) continue;
        float w = 1.f / d;   // close ones count more
        ax += dx / d * w; ay += dy / d * w;
        cops++;
    }
    Vector3 fwd = nat::GET_ENTITY_FORWARD_VECTOR(veh);
    float dirX = fwd.x, dirY = fwd.y;
    if (cops > 0 && (ax != 0 || ay != 0)) {
        float len = std::sqrt(ax * ax + ay * ay);
        // Away from the police, but keep some of the current heading: a U-turn into them helps nobody.
        dirX = 0.7f * ax / len + 0.3f * fwd.x;
        dirY = 0.7f * ay / len + 0.3f * fwd.y;
        float l2 = std::sqrt(dirX * dirX + dirY * dirY);
        if (l2 > 0.01f) { dirX /= l2; dirY /= l2; }
    }
    float tx = pos.x + dirX * 700.f, ty = pos.y + dirY * 700.f;
    Vector3 node{};
    float heading = 0;
    if (nat::GET_CLOSEST_VEHICLE_NODE_WITH_HEADING(tx, ty, pos.z, &node, &heading, 1, 3.f, 0.f)) { tx = node.x; ty = node.y; }
    nat::SET_DRIVER_ABILITY(ped, 1.f);
    nat::SET_DRIVER_AGGRESSIVENESS(ped, 0.7f);
    // 45 m/s is the ceiling, not the speed: the drive task still brakes for junctions and bends on its own.
    nat::TASK_VEHICLE_DRIVE_TO_COORD_LONGRANGE(ped, veh, tx, ty, node.z, 45.f, drivingStyle("reckless"), 30.f);
}

/// Every 2 s: which blip is the mission objective? Scans the blips of all sprites (missions use many icons, not only
/// the standard dot). Rank: GPS route, then yellow, blue, green, then the waypoint; nearest within a rank. Blips on the
/// player or the player's own car do not count. In a mission without a result, the visible blips go to the log.
void Game::findObjective() {
    Objective best, nextBest;
    int bestRank = 99;
    float bestDist = 1e9f, nextBestDist = 1e9f;
    Ped ped = nat::PLAYER_PED_ID();
    Vehicle own = currentVehicle(ped);
    Vector3 pos = nat::GET_ENTITY_COORDS(ped, TRUE);
    bool mission = nat::GET_MISSION_FLAG() != 0;
    // In missions every 30 s when no objective is found; in free roam every 5 min, to learn the story-mission
    // start blips (letters for the characters) that Viktor should drive to next.
    bool dump = mission ? nowMs() - lastBlipDump_ > 30000 : nowMs() - lastBlipDump_ > 300000;
    std::string seen;
    int seenCount = 0;
    // Mission starts in the colour of the character we play (5.12.: since "Komplikationen" Michael is playable too,
    // and a start blip of the other character starts nothing for us). Unknown model: any of the three.
    std::string who = character(nat::GET_ENTITY_MODEL(ped));
    int myColour = who == "michael" ? 42 : who == "franklin" ? 43 : who == "trevor" ? 44 : 0;
    for (int sprite = 0; sprite < 900; sprite++) {
        int guard = 0;
        for (Blip b = nat::GET_FIRST_BLIP_INFO_ID(sprite); nat::DOES_BLIP_EXIST(b) && guard < 50; b = nat::GET_NEXT_BLIP_INFO_ID(sprite), guard++) {
            // No alpha check: flashing objective blips ("follow Lamar") report alpha 0 half of the time.
            int colour = nat::GET_BLIP_COLOUR(b);
            bool route = nat::DOES_BLIP_HAVE_GPS_ROUTE(b) != 0;
            Vector3 c = nat::GET_BLIP_COORDS(b);
            float d = dist2d(c, pos.x, pos.y);
            int type = nat::GET_BLIP_INFO_ID_TYPE(b);
            Entity e = (type == 1 || type == 2 || type == 3) ? nat::GET_BLIP_INFO_ID_ENTITY_INDEX(b) : 0;
            if (e && !nat::DOES_ENTITY_EXIST(e)) e = 0;
            if (e && (e == ped || e == own)) continue;
            if (e && own && nat::IS_ENTITY_A_PED(e) && nat::IS_PED_IN_ANY_VEHICLE(e, FALSE) && nat::GET_VEHICLE_PED_IS_IN(e, FALSE) == own) continue;
            if (dump && d < (mission ? 3000.f : 9000.f) && seenCount < 60 && (mission || (sprite != 71 && sprite != 72 && sprite != 110 && sprite != 135 && sprite != 225))) {
                seen += " [s" + std::to_string(sprite) + " c" + std::to_string(colour) + (route ? " route" : "") +
                        " t" + std::to_string(type) + " " + std::to_string(static_cast<int>(d)) + "m]";
                seenCount++;
            }
            // Free roam: story-mission starts are coordinate blips in the characters' colours (42 Michael, 43 Franklin,
            // 44 Trevor; seen 30.11.: Simeon's call added sprite 293 in colour 43; letters like S = Simeon). Only the
            // colour of the current character counts. Shops are plain white (0).
            // Sprite 66 is the "?" of the Strangers and Freaks side missions (5.12.: Viktor drove to Beverly and
            // looped in "Paparazzo", a chase whose target car has no blip): the story goes first.
            if (!mission && type == 4 && (myColour ? colour == myColour : (colour == 42 || colour == 43 || colour == 44)) && sprite != 8 && sprite != 66 &&
                (!nextBest.valid || d < nextBestDist)) {
                nextBest = Objective{};
                nextBest.valid = true;
                nextBest.x = c.x; nextBest.y = c.y; nextBest.z = c.z;
                nextBest.kind = "mission_start";
                nextBestDist = d;
            }
            // Blip colours: 5/60/66 yellow (go here), 3/38/42/54 blue (vehicle, person to reach), 2/25 green (ally).
            int rank = route ? 0
                     : !mission ? 99
                     : (colour == 5 || colour == 60 || colour == 66) ? 1
                     : (colour == 3 || colour == 38 || colour == 42 || colour == 54) ? 2
                     : (colour == 2 || colour == 25) ? 3
                     // A blip on a person or vehicle in a mission is someone to reach or follow (e.g. Lamar, colour 49),
                     // unless it is red: enemies are not an objective.
                     : (e && colour != 1 && colour != 6 && colour != 59 && colour != 75 && colour != 76) ? 3
                     : sprite == 8 ? 4 : 99;
            // ...but the Vagos carry 49 as well (Kampf-Spur 1.12.): a person in an enemy colour who is not Lamar is
            // an enemy for defend(), not an objective (2.12.: Viktor left the bike chase for a Vago on foot).
            if (!route && e && nat::IS_ENTITY_A_PED(e) && enemyColour(colour) && !isLamar(e)) continue;
            // A vehicle in an enemy colour with someone at the wheel (the biker, 2.12.) is the one to catch: it goes
            // before Lamar (rank 3, often nearer), or Viktor left the chase to walk with him.
            if (!route && e && rank == 3 && nat::IS_ENTITY_A_VEHICLE(e) && enemyColour(colour) &&
                nat::GET_PED_IN_VEHICLE_SEAT(e, -1, FALSE) != 0)
                rank = 2;
            if (rank == 99) continue;
            if (rank > bestRank || (rank == bestRank && d >= bestDist)) continue;
            bestRank = rank;
            bestDist = d;
            best = Objective{};
            best.valid = true;
            best.x = c.x; best.y = c.y; best.z = c.z;
            best.route = route;
            best.kind = "marker";
            if (e && nat::DOES_ENTITY_EXIST(e)) {
                best.entity = e;
                if (nat::IS_ENTITY_A_VEHICLE(e)) best.kind = "vehicle";
                else if (nat::IS_ENTITY_A_PED(e)) best.kind = "person";
            }
        }
    }
    // Second pass: people and cars around us that carry a blip. Some mission blips (Lamar) do not show up when
    // iterating by sprite, but GET_BLIP_FROM_ENTITY finds them.
    if (mission) {
        static int peds[256], cars[256];
        int np = shv::api().worldGetAllPeds(peds, 256), nv = shv::api().worldGetAllVehicles(cars, 256);
        for (int k = 0; k < np + nv; k++) {
            Entity e = k < np ? peds[k] : cars[k - np];
            if (e == ped || e == own) continue;
            if (k < np && own && nat::IS_PED_IN_ANY_VEHICLE(e, FALSE) && nat::GET_VEHICLE_PED_IS_IN(e, FALSE) == own) continue;   // passenger
            Blip b = nat::GET_BLIP_FROM_ENTITY(e);
            if (!b || !nat::DOES_BLIP_EXIST(b)) continue;
            int colour = nat::GET_BLIP_COLOUR(b);
            if (enemyColour(colour)) continue;   // enemies
            bool route = nat::DOES_BLIP_HAVE_GPS_ROUTE(b) != 0;
            int rank = route ? 0 : 2;
            Vector3 c = nat::GET_ENTITY_COORDS(e, TRUE);
            float d = dist2d(c, pos.x, pos.y);
            if (dump && seenCount < 25) { seen += " [ent c" + std::to_string(colour) + " " + std::to_string(static_cast<int>(d)) + "m]"; seenCount++; }
            if (d > 1500.f || rank > bestRank || (rank == bestRank && d >= bestDist)) continue;
            bestRank = rank;
            bestDist = d;
            best = Objective{};
            best.valid = true;
            best.x = c.x; best.y = c.y; best.z = c.z;
            best.route = route;
            best.entity = e;
            best.kind = k < np ? "person" : "vehicle";
        }
    }

    // Blips flicker or vanish for a moment (distance, mission stage). A person or vehicle we were following stays the
    // objective for up to 20 s while it still exists, so the figure does not stop and lose them.
    uint64_t now = nowMs();
    if (best.valid) objectiveSeen_ = now;
    else if (mission && objective_.valid && objective_.entity && nat::DOES_ENTITY_EXIST(objective_.entity) &&
             !nat::IS_ENTITY_DEAD(objective_.entity, FALSE) && now - objectiveSeen_ < 20000) {
        best = objective_;
        Vector3 c = nat::GET_ENTITY_COORDS(best.entity, TRUE);
        best.x = c.x; best.y = c.y; best.z = c.z;
    }
    // Last resort in a mission: the person we were told to follow before (Lamar). Their blip sometimes cannot be
    // read back, but the person is still the one to stay with until the mission names a new objective.
    if (!mission) followPerson_ = 0;
    else if (best.valid && best.kind == "person") followPerson_ = best.entity;
    else if (!best.valid && followPerson_ && nat::DOES_ENTITY_EXIST(followPerson_) && !nat::IS_ENTITY_DEAD(followPerson_, FALSE)) {
        Vector3 c = nat::GET_ENTITY_COORDS(followPerson_, TRUE);
        if (dist2d(c, pos.x, pos.y) < 1500.f) {
            best = Objective{};
            best.valid = true;
            best.x = c.x; best.y = c.y; best.z = c.z;
            best.entity = followPerson_;
            best.kind = "person";
        }
    }
    if (dump && (!best.valid || !mission)) {
        lastBlipDump_ = nowMs();
        logLine(std::string(mission ? "Mission, kein Ziel erkannt" : "Freies Spiel") + ". Blips in 3 km:" + (seen.empty() ? std::string(" keine") : seen));
    }
    // The fleeing vehicle stays the objective while it exists and someone drives it: its blip flickers at range
    // and Lamar (same colour, nearer) took over, Viktor left the car to walk with him (2.12.).
    if (mission && objective_.valid && objective_.kind == "vehicle" && objective_.entity && best.entity != objective_.entity &&
        (!best.valid || best.kind == "person") && !(best.valid && best.route) && nat::DOES_ENTITY_EXIST(objective_.entity) &&
        !nat::IS_ENTITY_DEAD(objective_.entity, FALSE) && nat::GET_PED_IN_VEHICLE_SEAT(objective_.entity, -1, FALSE) != 0 &&
        nat::GET_PED_IN_VEHICLE_SEAT(objective_.entity, -1, FALSE) != ped) {
        Blip vb = nat::GET_BLIP_FROM_ENTITY(objective_.entity);
        if (!vb || !nat::DOES_BLIP_EXIST(vb) || enemyColour(nat::GET_BLIP_COLOUR(vb))) {
            best = objective_;
            Vector3 c = nat::GET_ENTITY_COORDS(best.entity, TRUE);
            best.x = c.x; best.y = c.y; best.z = c.z;
        }
    }
    if (mission && best.valid && best.entity && best.entity != lastObjectiveEntity_) {
        Blip ob = nat::GET_BLIP_FROM_ENTITY(best.entity);
        char buf[200];
        std::snprintf(buf, sizeof buf, "Zielwechsel: %s #%d modell=%08X farbe=%d imAuto=%s feind=%s %dm route=%d",
                      best.kind.c_str(), best.entity, (unsigned)nat::GET_ENTITY_MODEL(best.entity),
                      (ob && nat::DOES_BLIP_EXIST(ob)) ? nat::GET_BLIP_COLOUR(ob) : -1,
                      nat::IS_ENTITY_A_PED(best.entity) && nat::IS_PED_IN_ANY_VEHICLE(best.entity, FALSE) ? "ja" : "nein",
                      nat::IS_ENTITY_A_PED(best.entity) && hostilePed(best.entity, ped) ? "ja" : "nein", (int)bestDist, best.route ? 1 : 0);
        logLine(buf);
    }
    lastObjectiveEntity_ = best.valid ? best.entity : 0;
    objective_ = best;
    nextMission_ = nextBest;
}

/// In a story mission: follow the objective like a player would. Returns false if there is none (dialogue, cutscene).
/// Total story play time from the game's own stats (Matthias 6.12.: "wie lange haben wir insgesamt gespielt").
/// Which stat holds it in single player is not documented: the overall one, else the three characters added up.
/// Read every 30 s; the first read logs all candidates so the log shows which one is real. -1: none readable.
long long Game::playTimeMs() {
    uint64_t now = nowMs();
    if (playTimeAt_ && now - playTimeAt_ < 30000) return playTimeMs_;
    playTimeAt_ = now;
    auto get = [](const char* name, long long& out) {
        int v = 0;
        if (!nat::STAT_GET_INT(joaat(name), &v, -1)) return false;
        out = (long long)(unsigned)v;
        return true;
    };
    long long total = -1, c[3] = {-1, -1, -1};
    bool hasTotal = get("TOTAL_PLAYING_TIME", total);
    const char* names[3] = {"SP0_TOTAL_PLAYING_TIME", "SP1_TOTAL_PLAYING_TIME", "SP2_TOTAL_PLAYING_TIME"};
    long long sum = 0; bool any = false;
    for (int i = 0; i < 3; i++) if (get(names[i], c[i])) { sum += c[i]; any = true; }
    if (!playTimeLogged_) {
        playTimeLogged_ = true;
        char buf[220];
        std::snprintf(buf, sizeof buf, "Spielzeit-Stats: gesamt=%lld min, Michael=%lld, Franklin=%lld, Trevor=%lld min",
                      hasTotal ? total / 60000 : -1, c[0] >= 0 ? c[0] / 60000 : -1, c[1] >= 0 ? c[1] / 60000 : -1,
                      c[2] >= 0 ? c[2] / 60000 : -1);
        logLine(buf);
    }
    playTimeMs_ = hasTotal && total > 0 ? total : any ? sum : -1;
    return playTimeMs_;
}

/// "Vater & Sohn" (Matthias 5.12., night test): Jimmy hangs from the yacht's swung-out boom over the road and has to
/// drop into the car: drive right under him at his speed. Jimmy is found by model, off the ground and not in a car.
/// His speed comes from his own movement (attached entities may report 0). Every second a "Jimmy-Spur" line, so the
/// next day shows what happened.
bool Game::underJimmy(Ped ped, Vehicle veh, Vector3 me) {
    static int peds[256];
    int n = shv::api().worldGetAllPeds(peds, 256);
    Ped jimmy = 0;
    for (int i = 0; i < n; i++) {
        Hash m = nat::GET_ENTITY_MODEL(peds[i]);
        if (m != joaat("ig_jimmydisanto") && m != joaat("cs_jimmydisanto")) continue;
        if (nat::IS_ENTITY_DEAD(peds[i], FALSE)) continue;
        jimmy = peds[i];
        break;
    }
    uint64_t now = nowMs();
    if (!jimmy) { jimmyLastAt_ = 0; return false; }
    Vector3 jp = nat::GET_ENTITY_COORDS(jimmy, TRUE);
    float d = dist2d(me, jp.x, jp.y);
    bool inCar = nat::IS_PED_IN_ANY_VEHICLE(jimmy, FALSE);
    float h = nat::GET_ENTITY_HEIGHT_ABOVE_GROUND(jimmy);
    // own speed estimate from the last sample
    if (jimmyLastAt_ && now - jimmyLastAt_ >= 250) {
        float dt = (now - jimmyLastAt_) / 1000.f;
        float vx = (jp.x - jimmyLastX_) / dt, vy = (jp.y - jimmyLastY_) / dt;
        jimmyVx_ = 0.6f * jimmyVx_ + 0.4f * vx; jimmyVy_ = 0.6f * jimmyVy_ + 0.4f * vy;
        jimmyLastAt_ = now; jimmyLastX_ = jp.x; jimmyLastY_ = jp.y;
    } else if (!jimmyLastAt_) {
        jimmyLastAt_ = now; jimmyLastX_ = jp.x; jimmyLastY_ = jp.y; jimmyVx_ = jimmyVy_ = 0.f;
    }
    float js = std::sqrt(jimmyVx_ * jimmyVx_ + jimmyVy_ * jimmyVy_);
    bool hanging = !inCar && h > 1.5f && d < 250.f && nat::IS_ENTITY_ATTACHED(jimmy);
    bool hangingLoose = !inCar && h > 2.5f && d < 250.f && js > 3.f;   // in case he is not "attached" but carried
    if (now - jimmyTrace_ > 1000 && d < 400.f && !inCar) {
        jimmyTrace_ = now;
        // where he is seen from the car: metres ahead and to the right (is the trailer in the way?)
        Vector3 vf = nat::GET_ENTITY_FORWARD_VECTOR(veh);
        float rx = jp.x - me.x, ry = jp.y - me.y;
        float ahead = rx * vf.x + ry * vf.y, right = rx * vf.y - ry * vf.x;
        char buf[240];
        std::snprintf(buf, sizeof buf, "Jimmy-Spur: %dm (%.0f vor, %.0f rechts), Höhe %.1f m, er %.0f km/h, ich %.0f km/h, imAuto=%s, angehängt=%s, %s",
                      (int)d, ahead, right, h, js * 3.6f, nat::GET_ENTITY_SPEED(veh) * 3.6f, inCar ? "ja" : "nein",
                      nat::IS_ENTITY_ATTACHED(jimmy) ? "ja" : "nein", (hanging || hangingLoose) ? "fährt drunter" : "nichts");
        logLine(buf);
    }
    if (!(hanging || hangingLoose)) return false;
    // Night 5./6.12., 26 tries: he got within 1-3 m several times but never stayed there. Driving "to" a point
    // close ahead makes the task brake on arrival (speeds jumped 117 → 41 km/h) and he fell back. Now: aim far ahead
    // along Jimmy's line, so the task never arrives, and set the speed every frame from how far ahead or behind
    // Jimmy we are: his speed plus a correction, slower once we are past him.
    float ux = 0.f, uy = 0.f;
    if (js > 2.f) { ux = jimmyVx_ / js; uy = jimmyVy_ / js; }
    else { Vector3 vf = nat::GET_ENTITY_FORWARD_VECTOR(veh); ux = vf.x; uy = vf.y; }
    float along = (jp.x - me.x) * ux + (jp.y - me.y) * uy;   // > 0: Jimmy is still ahead of us
    float speed = std::max(2.f, std::max(js, 5.f) + std::min(25.f, std::max(-6.f, along * 0.6f)));
    if (defaultActive_ && defaultEntity_ == jimmy && now - defaultIssued_ < 2000) {
        nat::SET_DRIVE_TASK_CRUISE_SPEED(ped, speed);
        return true;
    }
    float ax = jp.x + ux * 60.f, ay = jp.y + uy * 60.f;
    nat::SET_DRIVER_ABILITY(ped, 1.f);
    nat::SET_DRIVER_AGGRESSIVENESS(ped, 1.f);
    nat::TASK_VEHICLE_DRIVE_TO_COORD(ped, veh, ax, ay, me.z, speed, 0, 0, drivingStyle("chase"), 5.f, 0.f);
    if (defaultEntity_ != jimmy) logLine("Jimmy hängt über der Straße: fährt unter ihn");
    defaultIssued_ = now;
    defaultEntity_ = jimmy;
    gpsSteering_ = false;
    defaultActive_ = true; defaultInVehicle_ = true; defaultKind_ = "jimmy";
    return true;
}

bool Game::missionDefault(Ped ped, Vehicle veh) {
    const Objective& o = objective_;
    if (!hint_.empty()) {
        uint64_t now = nowMs();
        if (now >= hintUntil_) { hint_.clear(); defaultActive_ = false; }
        else if (hint_ == "wait") {   // "Warte auf Lamar": stand still, brake in a car
            if (!hintDone_) {
                if (veh) nat::TASK_VEHICLE_TEMP_ACTION(ped, veh, 6, (int)(hintUntil_ - now));
                else nat::CLEAR_PED_TASKS(ped);
                hintDone_ = true;
                defaultActive_ = false;
            }
            return true;
        } else if (hint_ == "exit") {   // "Steig aus": once, when slow enough, then the objective takes over on foot
            if (veh && !hintDone_ && nat::GET_ENTITY_SPEED(veh) < 4.f) {
                nat::TASK_LEAVE_VEHICLE(ped, veh, 0);
                hintDone_ = true;
                defaultActive_ = false;
                holdDefaultUntil_ = now + 3000;
                return true;
            }
            if (!veh) { hint_.clear(); defaultActive_ = false; }
            else if (hintDone_) return true;   // climbing out
        } else if (hint_ == "climb" && !veh && o.valid) {
            // "Drücke [Leertaste], um über das Auto auf das Dach zu klettern" (Komplikationen 3.12.): the blue car
            // is a step, not a ride. Walk at the objective; where he gets no further (at the car, at a wall), face
            // the objective and climb. Again every 2.5 s until the objective moves on or the hint runs out.
            Vector3 me = nat::GET_ENTITY_COORDS(ped, TRUE);
            // The car to climb is not the objective: a white estate car under the carport beside Michael's house
            // (walkthroughs, 3.12.), the objective is Jimmy's car in the garage. The nearest other parked vehicle
            // within 25 m is the step; without one, walk at the objective.
            // Field by field: Vector3 carries padding, so {o.x, o.y, o.z} put the height into y (5.12.: the climb
            // target jumped to ~90 m away whenever no step car was used).
            Vector3 c{};
            c.x = o.x; c.y = o.y; c.z = o.z;
            if (!climbStep_ || !nat::DOES_ENTITY_EXIST(climbStep_) || now - climbPicked_ > 10000) {
                climbPicked_ = now;
                climbStep_ = 0;
                static int hv[256];
                int nv = shv::api().worldGetAllVehicles(hv, 256);
                float bd = 25.f;
                for (int i = 0; i < nv; i++) {
                    if (hv[i] == o.entity || nat::GET_PED_IN_VEHICLE_SEAT(hv[i], -1, FALSE) != 0 || nat::GET_ENTITY_SPEED(hv[i]) > 1.f) continue;
                    float vd = dist2d(nat::GET_ENTITY_COORDS(hv[i], TRUE), me.x, me.y);
                    if (vd < bd) { bd = vd; climbStep_ = hv[i]; }
                }
            }
            if (climbStep_ && me.z - nat::GET_ENTITY_COORDS(climbStep_, TRUE).z < 1.f) c = nat::GET_ENTITY_COORDS(climbStep_, TRUE);
            float d = dist2d(me, c.x, c.y);
            if (dist2d(me, climbX_, climbY_) > 1.f || std::fabs(me.z - climbZ_) > 0.8f) { climbX_ = me.x; climbY_ = me.y; climbZ_ = me.z; climbSince_ = now; }
            bool stuck = now - climbSince_ > 2000;
            if ((d < 2.5f || stuck) && now - climbAt_ > 2500) {
                climbAt_ = now;
                climbSince_ = now;
                nat::SET_ENTITY_HEADING(ped, std::atan2(-(c.x - me.x), c.y - me.y) * 57.2958f);
                nat::TASK_CLIMB(ped, TRUE);
                defaultActive_ = false;
                // 5.12.: the distance flipped between ~90 m and ~10 m every 3 s; say which target was used.
                bool onStep = climbStep_ && c.x == nat::GET_ENTITY_COORDS(climbStep_, TRUE).x;
                logLine("Hinweis klettern: klettert (" + std::to_string((int)d) + " m zum " + (onStep ? "Trittauto #" + std::to_string(climbStep_) : "Missionsziel #" + std::to_string(o.entity)) +
                        ", Höhe " + std::to_string((int)me.z) + (stuck ? ", steckt" : "") + ")");
            } else if (now - climbAt_ > 2500 && now - climbWalk_ > 3000) {
                climbWalk_ = now;
                nat::TASK_FOLLOW_NAV_MESH_TO_COORD(ped, c.x, c.y, c.z, 1.f, -1, 1.f, 0, 40000.f);
                defaultActive_ = false;
            }
            return true;
        }
    }
    if (!veh && !stalking_) {
        bool sneak = nowMs() < sneakUntil_;
        if (sneak != sneaking_) { sneaking_ = sneak; nat::SET_PED_STEALTH_MOVEMENT(ped, sneak ? TRUE : FALSE, "DEFAULT_ACTION"); }
    }
    if (!o.valid) {
        if (!missionLogged_) { logLine("Story-Mission ohne Ziel auf der Karte: Figur wartet"); missionLogged_ = true; }
        return false;
    }
    missionLogged_ = false;
    bool inVehicle = veh != 0;
    Vector3 me = nat::GET_ENTITY_COORDS(ped, TRUE);
    // Companion (Lamar) close by but not yet in our car: wait for him instead of driving off (Matthias 30.11.:
    // Viktor drove away, ran back, drove away again). At most 25 s, then go anyway.
    if (inVehicle && followPerson_ && nat::DOES_ENTITY_EXIST(followPerson_) && !nat::IS_ENTITY_DEAD(followPerson_, FALSE) &&
        !(nat::IS_PED_IN_ANY_VEHICLE(followPerson_, FALSE) && nat::GET_VEHICLE_PED_IS_IN(followPerson_, FALSE) == veh) &&
        dist2d(nat::GET_ENTITY_COORDS(followPerson_, TRUE), me.x, me.y) < 30.f) {
        uint64_t now = nowMs();
        if (!companionWaitSince_) {
            companionWaitSince_ = now;
            nat::TASK_VEHICLE_TEMP_ACTION(ped, veh, 6, 25000);   // hold the brake while he gets in
            defaultActive_ = false;
            logLine("Wartet, bis der Begleiter eingestiegen ist");
        }
        if (now - companionWaitSince_ < 25000) return true;
    } else {
        companionWaitSince_ = 0;
    }
    float personDist = o.kind == "person" ? dist2d(me, o.x, o.y) : 0.f;
    bool walkingAway = personDist > 20.f && personDist > personLastDist_ + 1.f;
    personLastDist_ = personDist;
    bool moved = std::fabs(o.x - defaultX_) + std::fabs(o.y - defaultY_) > (o.kind == "marker" ? 15.f : 6.f);
    // In a car after a crash: standing for 3 s re-issues the task, whatever the objective.
    // At the drop-off with the car on the hook: set it down ("Halte [H] gedrückt, um das Fahrzeug abzusetzen",
    // 3.12.: stood there with the car until the job's timer ran out). On the hint, or standing at the marker.
    if (inVehicle && o.kind == "marker") {
        Hash tm = nat::GET_ENTITY_MODEL(veh);
        Entity hooked = (tm == joaat("towtruck") || tm == joaat("towtruck2")) ? nat::GET_ENTITY_ATTACHED_TO_TOW_TRUCK(veh) : 0;
        float md = dist2d(nat::GET_ENTITY_COORDS(ped, TRUE), o.x, o.y);
        bool hinted = hint_ == "detach" && nowMs() < hintUntil_;
        if (hooked && ((hinted && md < 40.f) || (md < 12.f && nat::GET_ENTITY_SPEED(veh) < 1.f))) {
            nat::DETACH_VEHICLE_FROM_TOW_TRUCK(veh, hooked);
            if (hinted) hint_.clear();
            logLine("Abschleppen: setzt das Auto am Ziel ab (" + std::to_string((int)md) + " m)");
        }
    }
    bool stalled = false;
    // Manoeuvring a tow truck onto the car is slow by nature: no stall handling (3.12.: "setzt zurück" every 5 s
    // pushed the truck 30 m away and finally made him get out).
    Hash vmodel = inVehicle ? nat::GET_ENTITY_MODEL(veh) : 0;
    bool towTruckNow = vmodel == joaat("towtruck") || vmodel == joaat("towtruck2");
    // also on the way with the car on the hook: reversing shook it off (3.12.)
    bool towing = towTruckNow && (o.kind == "vehicle" || nat::GET_ENTITY_ATTACHED_TO_TOW_TRUCK(veh) != 0);
    if (inVehicle && !towing) {
        uint64_t now = nowMs();
        if (nat::GET_ENTITY_SPEED(veh) >= 3.f) stallSince_ = 0;
        else if (!stallSince_) stallSince_ = now;
        if (now < reverseUntil_) return true;   // backing out of a dead end, the next task comes afterwards
        // Also right at a marker: a garage door only opens when the car rolls up to it again, so standing in front
        // of it means back off a little and drive up once more (Matthias, Franklin und Lamar).
        if (stallSince_ && waitingInTraffic(ped, veh)) stallSince_ = now;   // queue or red light: wait, no reversing
        stalled = stallSince_ && now - stallSince_ > 5000 &&
                  (o.kind == "marker" || dist2d(nat::GET_ENTITY_COORDS(ped, TRUE), o.x, o.y) > 15.f);
        if (stalled) {
            stallSince_ = now;
            Vector3 here = nat::GET_ENTITY_COORDS(ped, TRUE);
            if (dist2d(here, trapX_, trapY_) < 60.f) trapCount_++; else { trapCount_ = 1; trapX_ = here.x; trapY_ = here.y; }
            // never with a tow truck: it is the mission vehicle (3.12.: got out right after hooking the car)
            if (trapCount_ >= 5 && !towTruckNow) {   // 20 minutes in a showroom (30.11.): this car goes nowhere, leave it
                trapCount_ = 0;
                abandoned_ = veh;
                nat::TASK_LEAVE_VEHICLE(ped, veh, 0);
                defaultActive_ = false;
                logLine("Mission: Auto sitzt fest, steigt aus");
                return true;
            }
            // Wedged into a gap that is too narrow: reverse first (straight, then with a turn), then drive on.
            nat::TASK_VEHICLE_TEMP_ACTION(ped, veh, (stallCount_++ % 2) ? 13 : 28, 2000);
            reverseUntil_ = now + 1800;
            defaultActive_ = false;
            logLine("Steckt fest: setzt zurück");
            return true;
        }
    }
    // On foot at a marker that does not go away: the trigger wants us somewhere slightly different (in front of a
    // garage door instead of beside it: "Durchsuche die Garagen", Matthias 30.11.). Step around the marker, 1.8 m
    // out in a new direction every 4 s, until the objective moves on.
    if (!inVehicle && o.kind == "marker" && !moved && dist2d(me, o.x, o.y) < 3.5f) {
        uint64_t now = nowMs();
        if (!markerNearSince_) markerNearSince_ = now;
        if (now - markerNearSince_ > 5000 && now - probeAt_ > 4000) {
            probeAt_ = now;
            float a = (float)(probeIdx_++ % 6) * 1.0472f;   // 60° steps
            nat::TASK_FOLLOW_NAV_MESH_TO_COORD(ped, o.x + 1.8f * std::cos(a), o.y + 1.8f * std::sin(a), o.z, 1.f, -1, 0.3f, 0, 40000.f);
            if (probeIdx_ == 1) logLine("Am Marker passiert nichts: tastet sich drumherum");
        }
        if (now - markerNearSince_ > 5000) return true;
    } else if (inVehicle || o.kind != "marker" || moved || dist2d(me, o.x, o.y) > 6.f) {
        markerNearSince_ = 0;
        probeIdx_ = 0;
    }
    // The biker in "Rückführung" (2.12.) fell off and got back on several times; each time Viktor left the car to
    // follow on foot, needed a new car and lost him. Someone who drove in the last 20 s, or an enemy, is chased by car.
    if (o.kind == "person" && o.entity && nat::IS_PED_IN_ANY_VEHICLE(o.entity, FALSE)) { targetDroveAt_ = nowMs(); targetDrove_ = o.entity; }
    // Not Lamar: he leaves his car and climbs a fence on foot in the same mission (30.11.).
    bool lamar = o.kind == "person" && o.entity && isLamar(o.entity);
    bool chaseByCar = o.kind == "person" && o.entity && !lamar &&
                      ((targetDrove_ == o.entity && nowMs() - targetDroveAt_ < 20000) || hostilePed(o.entity, ped));
    bool following = inVehicle && o.entity && o.kind != "marker";
    // On foot to a parked objective vehicle that the enter task finds no way to (Jimmy's car behind Michael's gate,
    // "Komplikationen" 3.12.: stood still in front of the gate for minutes). No progress for 6 s: next approach.
    if (o.kind == "vehicle" && !inVehicle && o.entity && dist2d(me, o.x, o.y) < 80.f) {
        uint64_t now = nowMs();
        if (reachEntity_ != o.entity) { reachEntity_ = o.entity; reachStage_ = 0; reachAt_ = now; reachX_ = me.x; reachY_ = me.y; }
        if (dist2d(me, reachX_, reachY_) > 2.f) { reachX_ = me.x; reachY_ = me.y; reachAt_ = now; }
        else if (now - reachAt_ > 6000 && dist2d(me, o.x, o.y) > 4.f) {
            reachAt_ = now;
            reachStage_ = (reachStage_ + 1) % 4;
            defaultActive_ = false;
            static const char* names[] = {"Einsteigen", "Navmesh", "gerade drauf zu", "klettern"};
            logLine(std::string("Missionsfahrzeug nicht erreichbar (") + std::to_string((int)dist2d(me, o.x, o.y)) + " m): versucht " + names[reachStage_]);
        }
    } else {
        reachEntity_ = 0;
    }
    // Steering along the GPS line, or braking into a marker: a new task every 2.5 s.
    bool gpsDue = gpsSteering_ && inVehicle && nowMs() - gpsIssued_ > 2500;
    if (defaultActive_ && defaultInVehicle_ == inVehicle && defaultKind_ == o.kind && !moved && !stalled && !following && !gpsDue) return true;
    // Following someone who sits in a car while we are on foot: take the nearest other free car (Lamar waits in his
    // car for Franklin to get into the second one).
    Vehicle theirs = (o.kind == "person" && !inVehicle && nat::IS_PED_IN_ANY_VEHICLE(o.entity, FALSE)) ? nat::GET_VEHICLE_PED_IS_IN(o.entity, FALSE) : 0;
    // An enemy running away on foot and not caught up with for 6 s (or simply fast): a car, not a foot chase.
    // Only enemies: Lamar walking off over the fence is followed on foot (30.11.).
    uint64_t nowChase = nowMs();
    bool hostileTarget = o.kind == "person" && hostilePed(o.entity, ped);
    if (hostileTarget && !inVehicle) {
        if (!chaseProgressAt_ || personDist < chaseLastDist_ - 1.5f) { chaseLastDist_ = personDist; chaseProgressAt_ = nowChase; }
    } else {
        chaseProgressAt_ = 0;
        chaseLastDist_ = 1e9f;
    }
    if (!theirs && hostileTarget && !inVehicle && personDist > 18.f &&
        (nat::GET_ENTITY_SPEED(o.entity) > 4.5f || nowChase - chaseProgressAt_ > 6000)) {
        theirs = o.entity;
        if (!defaultActive_ || defaultEntity_ != o.entity) logLine("Gegner flieht: holt sich ein Fahrzeug");
    }
    // A target vehicle racing off (the biker in "Rückführung", Matthias 1.12.): chasing it on foot fails the
    // mission, so grab the nearest free car right away.
    // The objective vehicle in an enemy colour with a driver close by (the Vago jumping on the bike, 26 m, 2.12.):
    // with a gun, shoot him off it, the bike is then free to take. Getting a car first lost him every time.
    if (o.kind == "vehicle" && !inVehicle && o.entity && hasGun(ped)) {
        Ped driver = nat::GET_PED_IN_VEHICLE_SEAT(o.entity, -1, FALSE);
        Blip vb = nat::GET_BLIP_FROM_ENTITY(o.entity);
        float vd = dist2d(me, o.x, o.y);
        if (driver && driver != ped && !isLamar(driver) && !downPed(driver) && vb && nat::DOES_BLIP_EXIST(vb) &&
            enemyColour(nat::GET_BLIP_COLOUR(vb)) && vd < 50.f) {
            uint64_t now = nowMs();
            if (shootDriver_ != driver) logLine("Missionsziel-Fahrzeug mit Gegner am Steuer (" + std::to_string((int)vd) + " m): schießt ihn herunter");
            shootDriver_ = driver;
            ensureBestWeaponEquipped(ped);
            if (defendAgainst_ != driver || now >= defendUntil_) {
                defendAgainst_ = driver;
                defendUntil_ = now + 6000;
                if (now >= shootUntil_) nat::TASK_AIM_GUN_AT_ENTITY(ped, driver, 1500, TRUE);
            }
            defaultActive_ = false;
            return true;
        }
    }
    if (!theirs && o.kind == "vehicle" && !inVehicle && o.entity && nat::GET_ENTITY_SPEED(o.entity) > 4.f) theirs = o.entity;
    Vehicle spare = 0;
    if (theirs) {
        static int handles[256];
        int n = shv::api().worldGetAllVehicles(handles, 256);
        Vector3 pos = nat::GET_ENTITY_COORDS(ped, TRUE);
        float bestScore = 1e9f;
        // Keep the car once chosen (2.12.: switched between a 30 m and a 38 m car, 17 s to get in while the biker
        // got away), as long as it is still free and drivable.
        if (chaseCar_ && nowMs() < chaseCarUntil_ && chaseCar_ != theirs && nat::DOES_ENTITY_EXIST(chaseCar_) &&
            nat::IS_VEHICLE_DRIVEABLE(chaseCar_, FALSE) && nat::GET_PED_IN_VEHICLE_SEAT(chaseCar_, -1, FALSE) == 0)
            spare = chaseCar_;
        bool kept = spare != 0;
        for (int i = 0; i < n && !kept; i++) {
            if (handles[i] == theirs || !nat::IS_VEHICLE_DRIVEABLE(handles[i], FALSE)) continue;
            if (nat::GET_PED_IN_VEHICLE_SEAT(handles[i], -1, FALSE) != 0) continue;   // someone drives it
            float d = dist2d(nat::GET_ENTITY_COORDS(handles[i], TRUE), pos.x, pos.y);
            if (d >= 60.f) continue;
            // Fast ones count nearer: a motorbike or sports car 15 m further is worth it against a fleeing bike.
            float top = nat::GET_VEHICLE_ESTIMATED_MAX_SPEED(handles[i]);
            float score = d - std::clamp((top - 35.f) * 1.5f, 0.f, 20.f);
            if (score < bestScore) { bestScore = score; spare = handles[i]; }
        }
        if (spare && spare != chaseCar_) { chaseCar_ = spare; chaseCarUntil_ = nowMs() + 20000; }
    }
    if (spare) {
        if (defaultActive_ && defaultEntity_ == spare && !inVehicle) return true;
        nat::TASK_ENTER_VEHICLE(ped, spare, 20000, -1, 2.f, 1, nullptr);
        defaultEntity_ = spare;
        logLine("Missionsziel: sitzt im Auto, steige ins zweite Auto (" +
                std::to_string((int)dist2d(nat::GET_ENTITY_COORDS(spare, TRUE), me.x, me.y)) + " m entfernt)");
        defaultActive_ = true; defaultInVehicle_ = false; defaultKind_ = o.kind; defaultX_ = o.x; defaultY_ = o.y;
        return true;
    } else if (o.kind == "person" && o.entity && !nat::IS_PED_IN_ANY_VEHICLE(o.entity, FALSE) &&
               !(inVehicle && chaseByCar) && dist2d(me, o.x, o.y) < (inVehicle ? 60.f : 1e9f) &&
               // ...but only if he walks away from us; one coming towards the car wants to get in
               (!inVehicle || walkingAway)) {
        // Someone to follow who walks (Lamar over the fence in "Rückführung", Matthias 30.11.): out of the car,
        // and on foot right behind them; the engine's follow task climbs fences where the person climbs.
        if (inVehicle) {
            nat::TASK_LEAVE_VEHICLE(ped, veh, 0);
            defaultActive_ = false;
            logLine(std::string("Missionsziel geht zu Fuß: aussteigen und folgen (jagen=") + (chaseByCar ? "ja" : "nein") +
                    " feind=" + (hostilePed(o.entity, ped) ? "ja" : "nein") + " route=" + (o.route ? "ja" : "nein") + " #" + std::to_string(o.entity) + ")");
            return true;
        }
        if (defaultActive_ && defaultEntity_ == o.entity && !defaultInVehicle_) return true;
        nat::TASK_FOLLOW_TO_OFFSET_OF_ENTITY(ped, o.entity, 0.f, -1.5f, 0.f, 2.5f, -1, 1.5f, TRUE);
        defaultEntity_ = o.entity;
        logLine("Missionsziel: folgt zu Fuß");
    } else if (o.kind == "vehicle" && !inVehicle && nat::IS_VEHICLE_DRIVEABLE(o.entity, FALSE) && dist2d(me, o.x, o.y) < 80.f) {
        // No timeout: after 20 s the engine warps the ped into the car. Jimmy's car behind Michael's closed gate
        // ("Komplikationen", 3.12.): the warp skipped the mission's sneaking part and failed it, four times in a row.
        Vector3 vp = nat::GET_ENTITY_COORDS(o.entity, TRUE);
        int stage = dist2d(me, vp.x, vp.y) < 4.f ? 0 : reachStage_;
        if (stage == 0) nat::TASK_ENTER_VEHICLE(ped, o.entity, -1, -1, 2.f, 1, nullptr);
        else if (stage == 1) nat::TASK_FOLLOW_NAV_MESH_TO_COORD(ped, vp.x, vp.y, vp.z, 2.f, -1, 2.f, 0, 40000.f);
        else if (stage == 2) nat::TASK_GO_STRAIGHT_TO_COORD(ped, vp.x, vp.y, vp.z, 2.f, 8000, 0.f, 0.5f);
        else nat::TASK_CLIMB(ped, TRUE);
        defaultEntity_ = o.entity;
    } else if (inVehicle) {
        if (nat::GET_PED_IN_VEHICLE_SEAT(veh, -1, FALSE) != ped) return true;   // passenger: the mission drives
        if (underJimmy(ped, veh, me)) return true;
        // Someone to follow (Lamar racing ahead): the engine's follow task keeps up, issued once per target.
        Entity target = o.kind == "vehicle" ? o.entity
                      : o.kind == "person" && nat::IS_PED_IN_ANY_VEHICLE(o.entity, FALSE) ? nat::GET_VEHICLE_PED_IS_IN(o.entity, FALSE) : 0;
        // "Vater & Sohn" (5.12.): the yellow blip sits on the yacht, an object on a trailer behind a truck. As a plain
        // marker he drove to where it was and even braked; the truck left him behind in traffic. Follow what carries
        // it (object → trailer → truck), and a moving object without a vehicle under it by driving ahead of it.
        bool markerChase = false;
        if (!target && o.kind == "marker" && o.entity && nat::DOES_ENTITY_EXIST(o.entity) && !nat::IS_ENTITY_A_PED(o.entity)) {
            Entity root = o.entity;
            for (int i = 0; i < 4 && nat::IS_ENTITY_ATTACHED(root); i++) {
                Entity up = nat::GET_ENTITY_ATTACHED_TO(root);
                if (!up || up == root) break;
                root = up;
            }
            if (root != o.entity && nat::IS_ENTITY_A_VEHICLE(root) && root != veh) { target = root; markerChase = true; }
            else if (nat::GET_ENTITY_SPEED(o.entity) > 3.f) {
                uint64_t now = nowMs();
                if (defaultActive_ && defaultEntity_ == o.entity && now - defaultIssued_ < 1500) return true;
                Vector3 op = nat::GET_ENTITY_COORDS(o.entity, TRUE);
                Vector3 f = nat::GET_ENTITY_FORWARD_VECTOR(o.entity);
                float sp = nat::GET_ENTITY_SPEED(o.entity);
                nat::SET_DRIVER_ABILITY(ped, 1.f);
                nat::SET_DRIVER_AGGRESSIVENESS(ped, 1.f);
                nat::TASK_VEHICLE_DRIVE_TO_COORD(ped, veh, op.x + f.x * sp * 1.5f, op.y + f.y * sp * 1.5f, op.z,
                                                 sp + 10.f, 0, 0, drivingStyle("chase"), 5.f, 0.f);
                if (defaultEntity_ != o.entity) logLine("Missionsziel bewegt sich: fährt hinterher und überholt");
                defaultIssued_ = now;
                defaultEntity_ = o.entity;
                gpsSteering_ = false;
                defaultActive_ = true; defaultInVehicle_ = true; defaultKind_ = o.kind; defaultX_ = o.x; defaultY_ = o.y;
                return true;
            }
        }
        if (!target && chaseByCar) {
            // enemy / biker on foot for the moment: stay in the car and drive at him
            uint64_t now = nowMs();
            if (defaultActive_ && defaultEntity_ == o.entity && defaultInVehicle_ && now - defaultIssued_ < 4000) return true;
            nat::SET_DRIVER_ABILITY(ped, 1.f);
            nat::SET_DRIVER_AGGRESSIVENESS(ped, 1.f);
            nat::TASK_VEHICLE_CHASE(ped, o.entity);
            defaultIssued_ = now;
            if (!defaultActive_ || defaultEntity_ != o.entity) logLine("Missionsziel zu Fuß, aber Verfolgung: bleibt im Auto und jagt ihn");
            defaultEntity_ = o.entity;
            defaultActive_ = true; defaultInVehicle_ = true; defaultKind_ = o.kind; defaultX_ = o.x; defaultY_ = o.y;
            return true;
        }
        // The objective vehicle stands empty next to us (biker knocked off, "Schnapp dir das Motorrad", 2.12.):
        // out of the car and onto it.
        // 3.12.: the bike parked inside the house, 47 m away: escorting a parked vehicle meant driving back and forth
        // in front of the entrance for a minute. Up to 80 m on foot (the enter task walks around walls); further,
        // drive to where it stands instead of escorting it.
        bool parkedTarget = target && target != veh && o.kind == "vehicle" && nat::IS_ENTITY_A_VEHICLE(target) &&
                            nat::GET_PED_IN_VEHICLE_SEAT(target, -1, FALSE) == 0 && nat::GET_ENTITY_SPEED(target) < 2.f;
        // Tonya's tow truck ("Einen Gefallen im Schlepptau", 3.12.): the blue car is to be hooked, not taken. Getting
        // out for it and back into the truck went in circles. Reverse up to it, the hook catches by itself.
        Hash vm = nat::GET_ENTITY_MODEL(veh);
        bool towTruck = vm == joaat("towtruck") || vm == joaat("towtruck2");
        if (parkedTarget && towTruck) {
            uint64_t now = nowMs();
            if (nat::IS_VEHICLE_ATTACHED_TO_TOW_TRUCK(veh, target)) return true;   // hooked: the objective moves on
            Vector3 tp = nat::GET_ENTITY_COORDS(target, TRUE);
            float dx = me.x - tp.x, dy = me.y - tp.y, d = std::max(0.1f, std::sqrt(dx * dx + dy * dy));
            if (now - towIssued_ > 6000 || defaultEntity_ != target) {
                towIssued_ = now;
                defaultEntity_ = target;
                defaultActive_ = true; defaultInVehicle_ = true; defaultKind_ = o.kind; defaultX_ = o.x; defaultY_ = o.y;
                // The hook only catches the car's front or back: line up along the car's axis at the nearer end,
                // truck facing away, its centre ~6.3 m from the car's centre (half a car plus the truck's tail).
                Vector3 f = nat::GET_ENTITY_FORWARD_VECTOR(target);
                float end = (dx * f.x + dy * f.y) >= 0.f ? 1.f : -1.f;
                float px = tp.x + f.x * end * 6.3f, py = tp.y + f.y * end * 6.3f;
                float ax = tp.x + f.x * end * 14.f, ay = tp.y + f.y * end * 14.f;
                float heading = std::atan2(-(f.x * end), f.y * end) * 57.2958f;
                float toPark = dist2d(me, px, py);
                // the line-up point may be behind a fence or a wall (3.12.: circled at 11 m for half a minute):
                // after three tries within 20 m, park backwards from wherever he stands
                if (towStage_ == 0 && (d < 15.f || ++towLineTries_ > 3)) towStage_ = 1;
                if (towStage_ == 1) towLineTries_ = 0;
                if (toPark > 4.f && dist2d(me, ax, ay) > 5.f && towStage_ == 0) {
                    nat::TASK_VEHICLE_DRIVE_TO_COORD(ped, veh, ax, ay, tp.z, 8.f, 0, vm, drivingStyle("careful"), 2.f, 6.f);
                    logLine("Abschleppen: fährt in Linie mit dem Auto (" + std::to_string((int)d) + " m, " + (end > 0 ? "vorne" : "hinten") + ")");
                } else if (towStage_ == 1 && ((towTries_ >= 2 && toPark < 6.5f &&
                           std::fabs(std::remainder(nat::GET_ENTITY_HEADING(veh) - heading, 360.f)) < 35.f) ||
                           (towTries_ >= 5 && toPark < 10.f))) {
                    // 3.12. second try: the park task stopped 4-5 m short every time; facing the right way that
                    // close is good enough for the hook
                    // 3.12.: stood 2-3 m off the hook spot for a minute, the park task gets no closer. Close enough
                    // and in line: hook it the way the game's auto-hook does.
                    nat::ATTACH_VEHICLE_TO_TOW_TRUCK(veh, target, end > 0.f ? FALSE : TRUE, 0.f, 0.f, 0.f);
                    // raise the crane like a player does: a lowered one dropped the car on the first bend (3.12.)
                    nat::SET_VEHICLE_TOW_TRUCK_ARM_POSITION(veh, 1.f);
                    logLine("Abschleppen: hakt das Auto an (" + std::string(end > 0 ? "vorne" : "hinten") + ")");
                } else {
                    towStage_ = 1;
                    nat::TASK_VEHICLE_PARK(ped, veh, px, py, tp.z, heading, 2, 1.f, TRUE);
                    logLine("Abschleppen: setzt rückwärts an (" + std::to_string((int)toPark) + " m zur Hakenposition)");
                }
                if (++towTries_ > 8) { towTries_ = 0; towStage_ = 0; }   // start over from the line-up point
            }
            return true;
        }
        // In a mission vehicle of its own (blue blip): never leave it for another objective vehicle.
        Blip ownBlip = nat::GET_BLIP_FROM_ENTITY(veh);
        bool ownMissionCar = ownBlip && nat::DOES_BLIP_EXIST(ownBlip);
        if (parkedTarget && !ownMissionCar && dist2d(nat::GET_ENTITY_COORDS(target, TRUE), me.x, me.y) < 80.f && nat::IS_VEHICLE_DRIVEABLE(target, FALSE)) {
            nat::TASK_LEAVE_VEHICLE(ped, veh, 0);
            defaultActive_ = false;
            holdDefaultUntil_ = nowMs() + 1500;
            logLine("Missionsfahrzeug steht leer: steigt aus und holt es sich");
            return true;
        }
        if (target && target != veh && !parkedTarget) {
            // Again every 8 s, or after 3 s nearly standing (a crash knocks the engine task out of its rhythm).
            uint64_t now = nowMs();
            if (now - lastChaseTrace_ > 3000) {
                lastChaseTrace_ = now;
                char buf[160];
                std::snprintf(buf, sizeof buf, "Verfolgungs-Spur: %dm, ich %.0f km/h, Ziel %.0f km/h, Fahrer=%s",
                              (int)dist2d(nat::GET_ENTITY_COORDS(target, TRUE), me.x, me.y), nat::GET_ENTITY_SPEED(veh) * 3.6f,
                              nat::GET_ENTITY_SPEED(target) * 3.6f,
                              nat::IS_ENTITY_A_VEHICLE(target) && nat::GET_PED_IN_VEHICLE_SEAT(target, -1, FALSE) ? "ja" : "nein");
                logLine(buf);
            }
            bool slow = nat::GET_ENTITY_SPEED(veh) < 3.f;
            if (!slow) slowSince_ = 0; else if (!slowSince_) slowSince_ = now;
            if (markerChase) {
                // 5.12. first try: escort fell back from 65 m to 107 m behind the yacht truck and the yacht escaped.
                // Steer ourselves every second: to a point 8 m behind the trailer, faster than it the further back
                // we are, at its speed once close (Franklin has to climb over the bonnet onto the trailer).
                if (defaultActive_ && defaultEntity_ == target && now - defaultIssued_ < 1000) return true;
                Vector3 tp = nat::GET_ENTITY_COORDS(target, TRUE);
                Vector3 f = nat::GET_ENTITY_FORWARD_VECTOR(target);
                float back = 8.f + 6.f;   // half a trailer plus a gap
                float ax = tp.x - f.x * back, ay = tp.y - f.y * back;
                float gap = dist2d(me, ax, ay);
                float ts = nat::GET_ENTITY_SPEED(target);
                // night 5./6.12.: Jimmy's moment came with the car still 130 m back; close in as hard as for Jimmy
                float speed = gap < 12.f ? ts + 1.f : ts + std::min(25.f, gap / 2.f + 4.f);
                nat::SET_DRIVER_ABILITY(ped, 1.f);
                nat::SET_DRIVER_AGGRESSIVENESS(ped, 1.f);
                nat::TASK_VEHICLE_DRIVE_TO_COORD(ped, veh, ax, ay, tp.z, speed, 0, 0, drivingStyle("chase"), 2.f, 0.f);
                if (defaultEntity_ != target) logLine("Missionsziel hängt an einem Fahrzeug: fährt dicht dahinter und überholt");
                defaultIssued_ = now;
                slowSince_ = 0;
                defaultEntity_ = target;
                gpsSteering_ = false;
                defaultActive_ = true; defaultInVehicle_ = true; defaultKind_ = o.kind; defaultX_ = o.x; defaultY_ = o.y;
                return true;
            }
            bool close = dist2d(nat::GET_ENTITY_COORDS(target, TRUE), me.x, me.y) < 30.f;
            bool kick = (slowSince_ && now - slowSince_ > 3000) || now - defaultIssued_ > (close ? 3000u : 8000u);
            if (defaultActive_ && defaultEntity_ == target && defaultInVehicle_ && !kick) return true;
            nat::SET_DRIVER_ABILITY(ped, 1.f);
            // A fleeing enemy (the biker, blip in an enemy colour, or someone we must catch by car): a real chase.
            // Escort trailed behind and the bike was 480 m away after 10 s (2.12.).
            Ped driver = nat::IS_ENTITY_A_VEHICLE(target) ? nat::GET_PED_IN_VEHICLE_SEAT(target, -1, FALSE) : 0;
            Blip tb = nat::GET_BLIP_FROM_ENTITY(o.entity);
            bool fleeing = driver && driver != ped && !isLamar(driver) && !markerChase &&
                           ((tb && nat::DOES_BLIP_EXIST(tb) && enemyColour(nat::GET_BLIP_COLOUR(tb))) || chaseByCar || hostilePed(driver, ped));
            if (fleeing) {
                nat::SET_DRIVER_AGGRESSIVENESS(ped, 1.f);
                nat::TASK_VEHICLE_CHASE(ped, driver);
                // 2.12.: 9 m behind the biker at 127 km/h and nothing happened. Ram him (flags 1 and 2: aggressive
                // ramming), no "stay back" distance, and shoot from the car when close.
                nat::SET_TASK_VEHICLE_CHASE_BEHAVIOR_FLAG(ped, 1, TRUE);
                nat::SET_TASK_VEHICLE_CHASE_BEHAVIOR_FLAG(ped, 2, TRUE);
                nat::SET_TASK_VEHICLE_CHASE_IDEAL_PURSUIT_DISTANCE(ped, 0.f);
                if (dist2d(nat::GET_ENTITY_COORDS(target, TRUE), me.x, me.y) < 30.f && hasGun(ped))
                    nat::TASK_DRIVE_BY(ped, driver, 0, 0.f, 0.f, 0.f, 40.f, 100, TRUE, 0xC6EE6B4Cu);
                if (defaultEntity_ != target) logLine("Missionsziel flieht im Fahrzeug: Verfolgungsjagd");
            } else {
                nat::SET_DRIVER_AGGRESSIVENESS(ped, markerChase ? 1.f : 0.7f);
                // Escort, driving behind the target (mode -1): keeps up better than the follow task, which lost Lamar.
                // Behind the yacht truck he queued in traffic (5.12.): there the chase style, which overtakes.
                nat::TASK_VEHICLE_ESCORT(ped, veh, target, -1, 60.f, drivingStyle(markerChase ? "chase" : "reckless"), 6.f, 0, 20.f);
            }
            defaultIssued_ = now;
            slowSince_ = 0;
            defaultEntity_ = target;
            if (!defaultActive_ || defaultKind_ != o.kind) logLine("Missionsziel: folge Fahrzeug");
            defaultActive_ = true; defaultInVehicle_ = true; defaultKind_ = o.kind; defaultX_ = o.x; defaultY_ = o.y;
            return true;
        }
        defaultEntity_ = 0;
        nat::SET_DRIVER_ABILITY(ped, 1.f);
        nat::SET_DRIVER_AGGRESSIVENESS(ped, 0.7f);
        // Matthias 5.12.: he reached the yellow marker but not along the yellow GPS line. With a route on the map,
        // drive to a point ~150 m ahead on that line, renewed every 2.5 s (see gpsSteering_ above). Which route type
        // (0, 1, 2) holds the mission route is not documented: try them, keep the one that gives a sane point.
        Vector3 here = nat::GET_ENTITY_COORDS(ped, TRUE);
        gpsSteering_ = false;
        if (o.route && dist2d(here, o.x, o.y) > 200.f) {
            int order[3] = {gpsRouteType_, (gpsRouteType_ + 1) % 3, (gpsRouteType_ + 2) % 3};
            for (int t : order) {
                Vector3 p{};
                if (!nat::GET_POS_ALONG_GPS_TYPE_ROUTE(&p, TRUE, 150.f, t)) continue;
                float d = dist2d(here, p.x, p.y);
                if (d < 20.f || d > 400.f) continue;
                if (t != gpsRouteType_ || !gpsLogged_) {
                    logLine("GPS-Route: Typ " + std::to_string(t) + ", Punkt " + std::to_string((int)d) + " m voraus");
                    gpsLogged_ = true;
                }
                gpsRouteType_ = t;
                nat::TASK_VEHICLE_DRIVE_TO_COORD(ped, veh, p.x, p.y, p.z, 30.f, 0, 0, drivingStyle("reckless"), 10.f, 0.f);
                gpsSteering_ = true;
                gpsIssued_ = nowMs();
                break;
            }
            if (!gpsSteering_ && !gpsMissLogged_) { logLine("GPS-Route: kein Punkt gefunden, fährt frei zum Ziel"); gpsMissLogged_ = true; }
        }
        float left = dist2d(here, o.x, o.y);
        if (!gpsSteering_ && o.kind == "marker" && left <= 200.f && !(o.entity && nat::DOES_ENTITY_EXIST(o.entity))) {
            // 5.12.: at 30 m/s he shot past the marker at Pacific Bluffs. Brake on the way in: speed from the distance
            // left (25 m → 6 m/s, 150 m → 19 m/s), renewed every 2.5 s like the GPS steering.
            float speed = std::min(20.f, std::max(6.f, left / 8.f + 3.f));
            nat::TASK_VEHICLE_DRIVE_TO_COORD(ped, veh, o.x, o.y, o.z, speed, 0, 0, drivingStyle("normal"), 4.f, 0.f);
            gpsSteering_ = true;
            gpsIssued_ = nowMs();
        } else if (!gpsSteering_) {
            nat::TASK_VEHICLE_DRIVE_TO_COORD_LONGRANGE(ped, veh, o.x, o.y, o.z, 30.f, drivingStyle("reckless"), 8.f);
        }
    } else {
        // Far marker on foot (Rückführung: 1.2 km from the dealership, Franklin ran into a wall): take a car first.
        Vector3 here = nat::GET_ENTITY_COORDS(ped, TRUE);
        // Also a far objective vehicle (the tow truck 440 m away, 3.12.: the enter task does not walk that far).
        if ((o.kind == "marker" || o.kind == "vehicle") && dist2d(here, o.x, o.y) > 250.f) {
            static int handles[256];
            int n = shv::api().worldGetAllVehicles(handles, 256);
            Vehicle car = 0;
            float bestDist = 120.f;
            for (int i = 0; i < n; i++) {
                if (handles[i] == abandoned_ || !nat::IS_VEHICLE_DRIVEABLE(handles[i], FALSE)) continue;
                if (nat::GET_ENTITY_SPEED(handles[i]) > 2.f || nat::GET_PED_IN_VEHICLE_SEAT(handles[i], -1, FALSE) != 0) continue;
                if (nat::GET_INTERIOR_FROM_ENTITY(handles[i]) != 0) continue;   // showroom cars (Simeon's, 30.11.)
                float d = dist2d(nat::GET_ENTITY_COORDS(handles[i], TRUE), here.x, here.y);
                if (d < bestDist) { bestDist = d; car = handles[i]; }
            }
            if (car) {
                nat::TASK_ENTER_VEHICLE(ped, car, 30000, -1, 3.f, 1, nullptr);
                logLine("Missionsziel weit weg: holt sich ein Auto");
            } else {
                nat::TASK_WANDER_STANDARD(ped, 10.f, 10);   // out onto the street, cars come there
            }
        } else {
            nat::TASK_FOLLOW_NAV_MESH_TO_COORD(ped, o.x, o.y, o.z, 2.f, -1, o.kind == "person" ? 2.5f : 1.f, 0, 40000.f);
        }
    }
    if (!defaultActive_ || defaultKind_ != o.kind) logLine("Missionsziel: " + o.kind + (o.route ? " mit Route" : ""));
    defaultActive_ = true;
    defaultInVehicle_ = inVehicle;
    defaultKind_ = o.kind;
    defaultX_ = o.x;
    defaultY_ = o.y;
    return true;
}

/// Without a command the figure never stands still: it drives on or strolls around (concept, section 4a).
void Game::defaultBehavior() {
    // Watchdog (30.11. evening, twice): in a story mission the figure stood for minutes and neither our tasks nor
    // keys moved it, until SET_PLAYER_CONTROL(TRUE) freed it. On foot, autopilot, no cutscene, not moved 1 m in
    // 40 s: give the controls back, at most every 2 minutes.
    if (mode_ == "autopilot" && inMission() && unsafeReason().empty()) {
        Ped me = nat::PLAYER_PED_ID();
        uint64_t now = nowMs();
        Vector3 p = nat::GET_ENTITY_COORDS(me, TRUE);
        if (ensureBestWeaponEquipped(me) && (defendAgainst_ || nat::IS_PED_IN_COMBAT(me, 0))) { defendUntil_ = 0; defend(); }
        // Holding a position in cover during a shoot-out is no hang.
        bool fighting = (defendAgainst_ && now < defendUntil_) || nat::IS_PED_IN_COMBAT(me, 0);
        bool enemyObjective = objective_.valid && objective_.kind == "person" && hostilePed(objective_.entity, me);
        // Fast combat watchdog (leitfaden 1.12.): in a fight on foot and not 1.5 m moved for 6 s, while the target
        // is still up: push towards it (offensive when far) instead of waiting 15 s for the control reset.
        // Combat trace every 2 s (Matthias 1.12.: "zielt ins Leere, schießt in die Luft"): whom we ordered him to
        // fight, whom the engine actually targets, line of sight, height, and how many enemies are visible at all.
        if (fighting && !currentVehicle(me) && now - lastCombatTrace_ >= 2000) {
            lastCombatTrace_ = now;
            auto who = [&](Ped t) -> std::string {
                if (!t || !nat::DOES_ENTITY_EXIST(t)) return "keiner";
                Vector3 tp = nat::GET_ENTITY_COORDS(t, TRUE);
                char buf[320];
                Blip tb = nat::GET_BLIP_FROM_ENTITY(t);
                std::snprintf(buf, sizeof buf, "#%d %dm hoehe%+.1f sicht=%s blip=%d(farbe %d) auto=%s ragdoll=%s flieht=%s ziel=%s gegenMich=%s gegenLamar=%s typ=%d hp=%d/%d%s",
                              t, (int)dist2d(p, tp.x, tp.y), tp.z - p.z,
                              nat::HAS_ENTITY_CLEAR_LOS_TO_ENTITY(me, t, 17) ? "ja" : "nein",
                              (tb && nat::DOES_BLIP_EXIST(tb)) ? nat::GET_BLIP_SPRITE(tb) : -1,
                              (tb && nat::DOES_BLIP_EXIST(tb)) ? nat::GET_BLIP_COLOUR(tb) : -1,
                              nat::IS_PED_IN_ANY_VEHICLE(t, FALSE) ? "ja" : "nein", nat::IS_PED_RAGDOLL(t) ? "ja" : "nein",
                              nat::IS_PED_FLEEING(t) ? "ja" : "nein", t == objective_.entity ? "ja" : "nein",
                              nat::IS_PED_IN_COMBAT(t, me) ? "ja" : "nein",
                              (followPerson_ && nat::IS_PED_IN_COMBAT(t, followPerson_)) ? "ja" : "nein",
                              nat::GET_PED_TYPE(t), nat::GET_ENTITY_HEALTH(t), nat::GET_ENTITY_MAX_HEALTH(t),
                              nat::IS_PED_INJURED(t) ? " VERLETZT" : "");
                return buf;
            };
            Entity engineTarget = nat::GET_PED_TARGET_FROM_COMBAT_PED(me, 0);
            static int tracePeds[256];
            int tn = shv::api().worldGetAllPeds(tracePeds, 256), reds = 0, visible = 0;
            for (int i = 0; i < tn; i++) {
                if (tracePeds[i] == me || nat::IS_PED_DEAD_OR_DYING(tracePeds[i], TRUE) || !redBlipOf(tracePeds[i])) continue;
                reds++;
                if (nat::HAS_ENTITY_CLEAR_LOS_TO_ENTITY(me, tracePeds[i], 17)) visible++;
            }
            char mine[320];
            std::snprintf(mine, sizeof mine, "ich: kampf=%s schiesst=%s deckung=%s waffe=%08X muni=%d tempo=%.1f vorruecken=%s rote=%d sichtbar=%d | zielen=%d schuesse=%d treffer=%d einschlag=%.1fm kamerafehler=%.0f",
                          nat::IS_PED_IN_COMBAT(me, 0) ? "ja" : "nein", nat::IS_PED_SHOOTING(me) ? "ja" : "nein",
                          nat::IS_PED_IN_COVER(me, FALSE) ? "ja" : "nein", (unsigned)nat::GET_SELECTED_PED_WEAPON(me),
                          nat::GET_AMMO_IN_PED_WEAPON(me, nat::GET_SELECTED_PED_WEAPON(me)),
                          nat::GET_ENTITY_SPEED(me), now < advanceUntil_ ? "ja" : "nein", reds, visible,
                          aimMode_, shots_, hits_, lastMiss_, camError_);
            std::string sight = std::string(" frei=") + (targetVisible_ ? (aimBone_ == 31086 ? "kopf" : "brust") : "nein");
            if (!targetVisible_) {
                char b[64];
                std::snprintf(b, sizeof b, " block=%c %.1f/%.1fm", blockKind_, blockAt_, blockOf_);
                sight += b;
            }
            sight += " stoesse=" + std::to_string(bursts_);
            logLine(std::string("Kampf-Spur: befohlen ") + who(defendAgainst_) + " | Engine-Ziel " +
                    (engineTarget == defendAgainst_ ? "gleich" : who(engineTarget)) + " | " + mine + sight);
        }
        if (now < shootUntil_) {
            // a direct shoot / advance task runs: the 6 s watchdog neither fires nor resets (it used to reset here,
            // so it never fired while the fallback shot every 6 s)
        } else
        // not while sneaking up on an unarmed target: standing still behind him is the plan (3.12.)
        if ((fighting || enemyObjective) && !currentVehicle(me) && now >= shootUntil_ && !stalking_) {
            if (dist2d(p, combatWatchX_, combatWatchY_) > 1.5f) { combatWatchX_ = p.x; combatWatchY_ = p.y; combatWatchSince_ = now; }
            else if (now - combatWatchSince_ > 6000) {
                combatWatchSince_ = now;
                // defend() picked defendAgainst_ as an attacker (it may only be fighting Lamar, no red blip: 1.12.
                // garage, the watchdog then never fired). Alive and up is enough here.
                bool attackerUp = defendAgainst_ && !downPed(defendAgainst_);
                Ped target = attackerUp ? defendAgainst_ : enemyObjective ? objective_.entity : 0;
                if (target) {
                    Vector3 tp = nat::GET_ENTITY_COORDS(target, TRUE);
                    float dTarget = dist2d(p, tp.x, tp.y);
                    nat::SET_PED_COMBAT_MOVEMENT(me, dTarget > 12.f ? 2 : 1);   // 2 = advance, 1 = defensive
                    // defend() must not put him back into "hold cover" right away: advance for 15 s
                    if (dTarget > 12.f) advanceUntil_ = now + 15000;
                    nat::TASK_COMBAT_PED(me, target, 0, 16);
                    defendAgainst_ = target;
                    defendUntil_ = now + 20000;
                    defaultActive_ = false;
                    logLine("Kampf-Watchdog (6 s): rückt auf Ziel vor (" + std::to_string((int)dTarget) + " m)");
                } else {
                    defendUntil_ = 0;
                    defend();
                }
            }
        } else {
            combatWatchX_ = p.x; combatWatchY_ = p.y; combatWatchSince_ = now;
        }
        if (fighting || enemyObjective || currentVehicle(me) || dist2d(p, watchX_, watchY_) > 1.f) { watchX_ = p.x; watchY_ = p.y; watchSince_ = now; }
        else if (now - watchSince_ > 15000 && now - lastControlFix_ > 60000) {
            lastControlFix_ = now;
            watchSince_ = now;
            nat::SET_PLAYER_CONTROL(nat::PLAYER_ID(), TRUE, 0);
            defaultActive_ = false;
            logLine("Figur hängt seit 15 s: Steuerung zurückgesetzt");
        }
    } else {
        watchSince_ = nowMs();
        combatWatchSince_ = nowMs();
    }
    // Journal 30.11.: 30 minutes sitting in a wrecked car ("vehicle_destroyed" on every command). Get out of it.
    if (mode_ == "autopilot" && unsafeReason().empty()) {
        Ped me = nat::PLAYER_PED_ID();
        Vehicle wreck = currentVehicle(me);
        if (wreck && (nat::IS_ENTITY_DEAD(wreck, FALSE) || !nat::IS_VEHICLE_DRIVEABLE(wreck, FALSE)) && nowMs() - lastWreckExit_ > 10000) {
            lastWreckExit_ = nowMs();
            if (task_.active) endTask("failed", "vehicle_destroyed");
            nat::TASK_LEAVE_VEHICLE(me, wreck, 0);
            defaultActive_ = false;
            logLine("Auto kaputt: steigt aus");
            return;
        }
    }
    if (mode_ != "autopilot" || task_.active || nowMs() < holdDefaultUntil_) return;
    if (defendAgainst_ && nowMs() < defendUntil_ && nat::DOES_ENTITY_EXIST(defendAgainst_) &&
        !nat::IS_PED_DEAD_OR_DYING(defendAgainst_, TRUE)) return;   // still fighting back
    if (defendAgainst_) { defendAgainst_ = 0; defaultActive_ = false; }
    if (!unsafeReason().empty()) { defaultActive_ = false; return; }
    // The mission script has taken the controls (Franklin lifting a garage door, 30.11.): hands off, a task of ours
    // would break its animation and leave the game waiting for it forever.
    if (!nat::IS_PLAYER_CONTROL_ON(nat::PLAYER_ID())) {
        if (!noControlLogged_) { logLine("Spiel steuert die Figur selbst: KI wartet"); noControlLogged_ = true; }
        defaultActive_ = false;
        return;
    }
    noControlLogged_ = false;
    Ped ped = nat::PLAYER_PED_ID();
    Vehicle veh = currentVehicle(ped);
    if (testMission_) { defaultActive_ = false; return; }   // test bench: hold position, no objective
    if (inMission()) {   // story mission: follow its objective instead of cruising around
        if (nat::IS_PED_DEAD_OR_DYING(ped, TRUE)) return;
        // Wanted in a car: losing the police comes first (the mission usually asks for exactly that).
        // ...except during a chase: losing the cops let the biker escape (2.12., 132 m behind him at 140 km/h).
        bool chasing = objective_.valid && objective_.entity && objective_.kind != "marker" && nat::DOES_ENTITY_EXIST(objective_.entity) &&
                       nat::GET_ENTITY_SPEED(objective_.entity) > 4.f &&
                       (objective_.kind == "vehicle" ? nat::GET_PED_IN_VEHICLE_SEAT(objective_.entity, -1, FALSE) != 0 : !isLamar(objective_.entity));
        if (veh && !chasing && nat::GET_PLAYER_WANTED_LEVEL(nat::PLAYER_ID()) > 0 && nat::GET_PED_IN_VEHICLE_SEAT(veh, -1, FALSE) == ped) {
            // Starting off the road (behind a curb, in a yard), the wander task can hang: standing for 3 s means
            // reverse for a moment, next time full throttle (over the curb), then wander again.
            uint64_t now = nowMs();
            if (now < reverseUntil_) return;
            if (nat::GET_ENTITY_SPEED(veh) >= 3.f) stallSince_ = 0;
            else if (!stallSince_) stallSince_ = now;
            if (stallSince_ && waitingInTraffic(ped, veh)) stallSince_ = now;
            if (stallSince_ && now - stallSince_ > 4000) {
                stallSince_ = now;
                {
                    // reverse, full throttle, then reverse with the wheel turned (tight spots, parking bays)
                    static const int moves[] = {28, 32, 13, 32};
                    nat::TASK_VEHICLE_TEMP_ACTION(ped, veh, moves[stallCount_++ % 4], 1500);
                }
                reverseUntil_ = now + 1500;
                defaultActive_ = false;
                logLine("Flucht hängt: Vollgas oder zurück");
                return;
            }
            if (defaultKind_ != "flee" || !defaultActive_ || now - fleePicked_ > 8000) {
                if (defaultKind_ != "flee") logLine("Mission mit Fahndung: hängt erst die Polizei ab");
                fleeFromPolice(ped, veh);
                defaultActive_ = true; defaultInVehicle_ = true; defaultKind_ = "flee";
            }
            return;
        }
        if (defaultKind_ == "flee") defaultActive_ = false;
        missionDefault(ped, veh);
        return;
    }
    if (defaultKind_ != "") { defaultKind_ = ""; defaultActive_ = false; }   // mission over: back to cruising
    int wanted = nat::GET_PLAYER_WANTED_LEVEL(nat::PLAYER_ID());
    bool inVehicle = veh != 0;
    bool fleeing = wanted > 0;
    if (defaultActive_ && defaultInVehicle_ == inVehicle && (defaultWanted_ > 0) == fleeing) return;
    if (nat::IS_PED_DEAD_OR_DYING(ped, TRUE)) return;
    if (inVehicle) {
        if (nat::GET_PED_IN_VEHICLE_SEAT(veh, -1, FALSE) != ped) return;   // passenger: nothing to steer
        nat::TASK_VEHICLE_DRIVE_WANDER(ped, veh, fleeing ? 35.f : 20.f, drivingStyle(fleeing ? "reckless" : "normal"));
    } else {
        nat::TASK_WANDER_STANDARD(ped, 10.f, 10);
    }
    defaultActive_ = true;
    defaultInVehicle_ = inVehicle;
    defaultWanted_ = wanted;
}

// ---------------------------------------------------------------------------------------------------------------
// effects

bool Game::isActive(const std::string& effect) const {
    for (auto& e : effects_) if (e.effect == effect) return true;
    return false;
}

std::string Game::startEffect(const std::string& id, const std::string& name, int strength, uint64_t durationMs,
                              const std::string& viewer) {
    const EffectInfo* info = findEffect(name);
    if (!info) return "unsupported";
    std::string unsafe = unsafeReason();
    if (!unsafe.empty()) return unsafe;
    Ped ped = nat::PLAYER_PED_ID();
    Player player = nat::PLAYER_ID();
    Vehicle veh = currentVehicle(ped);
    if (info->needsVehicle && !veh) return "not_in_vehicle";
    uint64_t now = nowMs();

    if (info->timed) {
        uint64_t duration = durationMs ? durationMs : info->defaultMs;
        duration = std::min<uint64_t>(duration, 300000);
        for (auto& e : effects_) {
            if (e.effect == name) {   // the same effect again: run longer and stronger, no new slot
                e.endsAt = std::max(e.endsAt, now + duration);
                e.strength += strength;
                return "";
            }
        }
        if (effects_.size() >= kMaxTimedEffects) return "too_many_effects";
        bool clockEffect = name == "time_midnight" || name == "blackout";
        if (clockEffect && !isActive("time_midnight") && !isActive("blackout")) {
            savedH_ = nat::GET_CLOCK_HOURS(); savedM_ = nat::GET_CLOCK_MINUTES(); savedS_ = nat::GET_CLOCK_SECONDS();
            clockSaved_ = true;
        }
        if (name == "weather_storm") {
            nat::SET_OVERRIDE_WEATHER("THUNDER");
        } else if (name == "time_midnight") {
            nat::SET_CLOCK_TIME(0, 0, 0);
            nat::PAUSE_CLOCK(TRUE);
        } else if (name == "blackout") {
            nat::SET_CLOCK_TIME(1, 0, 0);
            nat::PAUSE_CLOCK(TRUE);
            nat::SET_ARTIFICIAL_LIGHTS_STATE(TRUE);
        } else if (name == "screen_trip") {
            nat::ANIMPOSTFX_PLAY("DrugsMichaelAliensFight", 0, TRUE);
        } else if (name == "drunk") {
            const char* clip = "move_m@drunk@verydrunk";
            nat::REQUEST_CLIP_SET(clip);
            uint64_t until = nowMs() + 1500;
            while (!nat::HAS_CLIP_SET_LOADED(clip) && nowMs() < until) shv::wait(0);
            nat::SET_PED_MOVEMENT_CLIPSET(ped, clip, 1.f);
            nat::SET_PED_IS_DRUNK(ped, TRUE);
            nat::SHAKE_GAMEPLAY_CAM("DRUNK_SHAKE", std::min(3.f, 1.f + 0.5f * (strength - 1)));
            nat::ANIMPOSTFX_PLAY("DrugsDrivingIn", 0, TRUE);
        } else if (name == "emp") {
            nat::ANIMPOSTFX_PLAY("Dont_tazeme_bro", 0, FALSE);
            empVehicles_.clear();
            lastEmp_ = 0;   // effectFrame switches the engines off right away
        } else if (name == "riot") {
            nat::SET_RIOT_MODE_ENABLED(TRUE);
        } else if (name == "moon_gravity") {
            nat::SET_GRAVITY_LEVEL(1);
        } else if (name == "slow_motion") {
            nat::SET_TIME_SCALE(0.4f);
        }
        Effect e;
        e.id = id;
        e.effect = name;
        e.viewer = viewer;
        e.endsAt = now + duration;
        e.strength = strength;
        effects_.push_back(e);
    } else {
        if (name == "confetti") {
            Vector3 p = nat::GET_ENTITY_COORDS(ped, TRUE);
            const char* asset = "scr_xs_celebration";
            const char* fx = "scr_xs_confetti_burst";
            if (!loadPtfx(asset)) { asset = "scr_rcbarry2"; fx = "scr_clown_appears"; if (!loadPtfx(asset)) return "effect_unavailable"; }
            for (int i = 0; i < std::min(strength, 3) + 1; i++) {
                nat::USE_PARTICLE_FX_ASSET(asset);
                nat::START_PARTICLE_FX_NON_LOOPED_AT_COORD(fx, p.x + (i % 2 ? 1.5f : -1.5f), p.y, p.z + 1.f, 0, 0, 0, 1.5f, FALSE, FALSE, FALSE);
            }
        } else if (name == "vehicle_pink") {
            nat::SET_VEHICLE_CUSTOM_PRIMARY_COLOUR(veh, 255, 20, 147);
            nat::SET_VEHICLE_CUSTOM_SECONDARY_COLOUR(veh, 255, 105, 180);
        } else if (name == "name_banner") {
            // Stream effect: the studio host shows the banner in the overlay; nothing happens in the game.
        } else if (name == "wanted_up") {
            int level = std::min(5, nat::GET_PLAYER_WANTED_LEVEL(player) + std::min(strength, 2));
            nat::SET_PLAYER_WANTED_LEVEL(player, level, FALSE);
            nat::SET_PLAYER_WANTED_LEVEL_NOW(player, FALSE);
        } else if (name == "tyre_burst") {
            static const int tyres[] = {0, 1, 4, 5};   // front left, front right, rear left, rear right
            nat::SET_VEHICLE_TYRES_CAN_BURST(veh, TRUE);
            int first = std::rand() % 4;
            for (int i = 0; i < std::min(strength, 4); i++) nat::SET_VEHICLE_TYRE_BURST(veh, tyres[(first + i) % 4], FALSE, 1000.f);
        } else if (name == "engine_damage") {
            nat::SET_VEHICLE_ENGINE_HEALTH(veh, strength >= 3 ? 0.f : strength == 2 ? 100.f : 200.f);   // < 300 smokes, 0 burns
        } else if (name == "rocket_boost") {
            float speed = nat::GET_ENTITY_SPEED(veh);
            nat::SET_VEHICLE_FORWARD_SPEED(veh, std::min(speed + 25.f + 10.f * (strength - 1), 70.f));
            nat::ANIMPOSTFX_PLAY("RaceTurbo", 0, FALSE);
        } else if (name == "ragdoll") {
            if (veh) nat::TASK_LEAVE_VEHICLE(ped, veh, 4160);   // jump out, wherever the car is going
            else nat::SET_PED_TO_RAGDOLL(ped, 3000, 3000, 0, FALSE, FALSE, FALSE);
            defaultActive_ = false;
        } else if (name == "bounty_hunters") {
            if (spawns_.size() + 3 > kMaxSpawned) return "too_many_objects";
            spawnBountyHunters(std::min(strength, 2));
        } else if (name == "tpose_anomaly") {
            if (spawns_.size() + 2 > kMaxSpawned) return "too_many_objects";
            spawnAnomaly();
        } else if (name == "heal") {
            nat::SET_ENTITY_HEALTH(ped, nat::GET_ENTITY_MAX_HEALTH(ped), 0, 0);
            nat::SET_PED_ARMOUR(ped, 100);
        } else if (name == "vehicle_fix") {
            nat::SET_VEHICLE_FIXED(veh);
            nat::SET_VEHICLE_DEFORMATION_FIXED(veh);
            nat::SET_VEHICLE_ENGINE_HEALTH(veh, 1000.f);
            nat::SET_VEHICLE_BODY_HEALTH(veh, 1000.f);
            nat::SET_VEHICLE_PETROL_TANK_HEALTH(veh, 1000.f);
            nat::SET_VEHICLE_DIRT_LEVEL(veh, 0.f);
            nat::SET_VEHICLE_ENGINE_ON(veh, TRUE, TRUE, FALSE);
        } else if (name == "wanted_clear") {
            nat::CLEAR_PLAYER_WANTED_LEVEL(player);
        }
    }
    json::Value d = json::Value::object();
    d.set("ref", id);
    d.set("effect", name);
    d.set("viewer", viewer);
    d.set("strength", strength);
    event("effect_started", d);
    logLine("Effekt " + name + " für " + viewer);
    return "";
}

/// Every frame: keep timed effects in place and revert the ones that ran out (also without a studio host).
void Game::effectFrame() {
    uint64_t now = nowMs();
    for (size_t i = effects_.size(); i-- > 0;)
        if (now >= effects_[i].endsAt) stopEffect(i, "ended");

    if (isActive("slow_motion")) nat::SET_TIME_SCALE(0.4f);
    if (isActive("time_midnight") && !isActive("blackout")) nat::SET_CLOCK_TIME(0, 0, 0);
    if (isActive("emp") && now - lastEmp_ >= 500) {
        lastEmp_ = now;
        static int handles[256];
        int n = shv::api().worldGetAllVehicles(handles, 256);
        Vector3 pos = nat::GET_ENTITY_COORDS(nat::PLAYER_PED_ID(), TRUE);
        for (int i = 0; i < n; i++) {
            Vector3 vp = nat::GET_ENTITY_COORDS(handles[i], FALSE);
            if (dist2d(vp, pos.x, pos.y) > 80.f) continue;
            nat::SET_VEHICLE_ENGINE_ON(handles[i], FALSE, TRUE, TRUE);
            if (empVehicles_.size() < 128 && std::find(empVehicles_.begin(), empVehicles_.end(), handles[i]) == empVehicles_.end())
                empVehicles_.push_back(handles[i]);
        }
    }
}

void Game::revert(const std::string& name) {
    Ped ped = nat::PLAYER_PED_ID();
    if (name == "weather_storm") {
        nat::CLEAR_OVERRIDE_WEATHER();
    } else if (name == "time_midnight" || name == "blackout") {
        if (name == "blackout") nat::SET_ARTIFICIAL_LIGHTS_STATE(FALSE);
        if (!isActive("time_midnight") && !isActive("blackout")) {
            if (clockSaved_) nat::SET_CLOCK_TIME(savedH_, savedM_, savedS_);
            clockSaved_ = false;
            nat::PAUSE_CLOCK(FALSE);
        }
    } else if (name == "screen_trip") {
        nat::ANIMPOSTFX_STOP("DrugsMichaelAliensFight");
    } else if (name == "drunk") {
        nat::RESET_PED_MOVEMENT_CLIPSET(ped, 1.f);
        nat::SET_PED_IS_DRUNK(ped, FALSE);
        nat::STOP_GAMEPLAY_CAM_SHAKING(TRUE);
        nat::ANIMPOSTFX_STOP("DrugsDrivingIn");
    } else if (name == "emp") {
        for (int v : empVehicles_)
            if (nat::DOES_ENTITY_EXIST(v)) nat::SET_VEHICLE_ENGINE_ON(v, TRUE, FALSE, FALSE);
        empVehicles_.clear();
    } else if (name == "riot") {
        nat::SET_RIOT_MODE_ENABLED(FALSE);
    } else if (name == "moon_gravity") {
        nat::SET_GRAVITY_LEVEL(0);
    } else if (name == "slow_motion") {
        nat::SET_TIME_SCALE(1.f);
    }
}

void Game::stopEffect(size_t index, const std::string& why) {
    Effect e = effects_[index];
    effects_.erase(effects_.begin() + static_cast<long>(index));
    revert(e.effect);
    json::Value d = json::Value::object();
    d.set("ref", e.id);
    d.set("effect", e.effect);
    d.set("why", why);
    event("effect_ended", d);
}

void Game::stopAllEffects(const std::string& why) {
    while (!effects_.empty()) stopEffect(effects_.size() - 1, why);
    cleanupSpawns(true);
}

void Game::spawnBountyHunters(int cars) {
    Ped player = nat::PLAYER_PED_ID();
    Hash carModel = joaat("granger"), pedModel = joaat("g_m_y_lost_01");
    if (!loadModel(carModel) || !loadModel(pedModel)) { logLine("Kopfgeldjäger: Modelle nicht geladen"); return; }
    Hash hates = joaat("HATES_PLAYER");
    for (int c = 0; c < cars; c++) {
        Vector3 behind = nat::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(player, c * 8.f, -70.f - c * 15.f, 0.f);
        Vector3 node{};
        float heading = 0;
        if (!nat::GET_CLOSEST_VEHICLE_NODE_WITH_HEADING(behind.x, behind.y, behind.z, &node, &heading, 1, 3.f, 0.f)) node = behind;
        Vehicle v = nat::CREATE_VEHICLE(carModel, node.x, node.y, node.z + 0.5f, heading, FALSE, FALSE, FALSE);
        if (!v) continue;
        Spawn sv;
        sv.handle = v; sv.vehicle = true; sv.expires = nowMs() + 150000; sv.effect = "bounty_hunters";
        spawns_.push_back(sv);
        for (int seat = -1; seat <= 0; seat++) {
            Ped p = nat::CREATE_PED_INSIDE_VEHICLE(v, 4, pedModel, seat, FALSE, FALSE);
            if (!p) continue;
            nat::SET_PED_RELATIONSHIP_GROUP_HASH(p, hates);
            nat::GIVE_WEAPON_TO_PED(p, joaat(seat < 0 ? "WEAPON_PISTOL" : "WEAPON_MICROSMG"), 250, FALSE, TRUE);
            nat::SET_PED_COMBAT_ATTRIBUTES(p, 46, TRUE);   // always fight
            nat::SET_PED_COMBAT_ATTRIBUTES(p, 3, FALSE);   // do not leave the vehicle
            nat::SET_PED_ACCURACY(p, 15);
            nat::SET_PED_KEEP_TASK(p, TRUE);
            if (seat < 0) {
                nat::SET_DRIVER_ABILITY(p, 1.f);
                nat::SET_DRIVER_AGGRESSIVENESS(p, 1.f);
                nat::TASK_VEHICLE_CHASE(p, player);
            } else {
                nat::TASK_COMBAT_PED(p, player, 0, 16);
            }
            Spawn sp;
            sp.handle = p; sp.expires = sv.expires; sp.effect = "bounty_hunters";
            sp.blip = nat::ADD_BLIP_FOR_ENTITY(p);
            nat::SET_BLIP_COLOUR(sp.blip, 1);
            spawns_.push_back(sp);
        }
    }
    nat::SET_MODEL_AS_NO_LONGER_NEEDED(carModel);
    nat::SET_MODEL_AS_NO_LONGER_NEEDED(pedModel);
}

void Game::spawnAnomaly() {
    Ped player = nat::PLAYER_PED_ID();
    bool inVehicle = currentVehicle(player) != 0;
    Vector3 at = nat::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(player, 0.f, inVehicle ? 35.f : 6.f, 0.f);
    float gz = at.z;
    nat::GET_GROUND_Z_FOR_3D_COORD(at.x, at.y, at.z + 10.f, &gz, FALSE, FALSE);
    Hash pedModel = joaat("a_m_y_hippy_01"), toiletModel = joaat("prop_ld_toilet_01");
    if (!loadModel(pedModel) || !loadModel(toiletModel)) { logLine("Anomalie: Modelle nicht geladen"); return; }
    Ped p = nat::CREATE_PED(4, pedModel, at.x, at.y, gz, nat::GET_ENTITY_HEADING(player) + 180.f, FALSE, FALSE);
    if (!p) return;
    nat::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(p, TRUE);
    nat::FREEZE_ENTITY_POSITION(p, TRUE);
    // Arms straight out to the sides, frozen: the yoga pose from the story comes closest to a T-pose.
    if (loadAnimDict("missfam5_yoga")) nat::TASK_PLAY_ANIM(p, "missfam5_yoga", "a2_pose", 8.f, -8.f, -1, 1, 0.f, FALSE, FALSE, FALSE);
    Object toilet = nat::CREATE_OBJECT(toiletModel, at.x, at.y, gz + 2.f, FALSE, FALSE, FALSE);
    if (toilet)
        nat::ATTACH_ENTITY_TO_ENTITY(toilet, p, nat::GET_PED_BONE_INDEX(p, 31086), 0.25f, 0.f, 0.f, 0.f, 90.f, 0.f,
                                     FALSE, FALSE, FALSE, FALSE, 2, TRUE, 0);
    uint64_t expires = nowMs() + 90000;
    Spawn sp;
    sp.handle = p; sp.expires = expires; sp.effect = "tpose_anomaly";
    spawns_.push_back(sp);
    if (toilet) {
        Spawn so;
        so.handle = toilet; so.expires = expires; so.effect = "tpose_anomaly";
        spawns_.push_back(so);
    }
    nat::SET_MODEL_AS_NO_LONGER_NEEDED(pedModel);
    nat::SET_MODEL_AS_NO_LONGER_NEEDED(toiletModel);
}

// ---------------------------------------------------------------------------------------------------------------
// test bench and aim

bool Game::inMission() const { return testMission_ || nat::GET_MISSION_FLAG() != 0; }

/// Gunmen like the Vagos in "Rückführung": on foot, pistol, dark red blip (colour 49), hostile, spread out in front.
void Game::spawnGunmen(int n, float dist) {
    Ped player = nat::PLAYER_PED_ID();
    Hash pedModel = joaat("g_m_y_mexgoon_01");
    if (!loadModel(pedModel)) { logLine("Test: Modell nicht geladen"); return; }
    Hash hates = joaat("HATES_PLAYER");
    for (int i = 0; i < n && spawns_.size() < kMaxSpawned; i++) {
        float side = (i - (n - 1) / 2.f) * 6.f;
        Vector3 at = nat::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(player, side, dist + (i % 2) * 4.f, 0.f);
        float gz = at.z;
        nat::GET_GROUND_Z_FOR_3D_COORD(at.x, at.y, at.z + 10.f, &gz, FALSE, FALSE);
        Ped p = nat::CREATE_PED(4, pedModel, at.x, at.y, gz, nat::GET_ENTITY_HEADING(player) + 180.f, FALSE, FALSE);
        if (!p) continue;
        nat::SET_PED_RELATIONSHIP_GROUP_HASH(p, hates);
        nat::GIVE_WEAPON_TO_PED(p, joaat("WEAPON_PISTOL"), 250, FALSE, TRUE);
        nat::SET_PED_COMBAT_ATTRIBUTES(p, 46, TRUE);
        nat::SET_PED_ACCURACY(p, 5);
        nat::SET_PED_KEEP_TASK(p, TRUE);
        nat::TASK_COMBAT_PED(p, player, 0, 16);
        Spawn sp;
        sp.handle = p; sp.expires = nowMs() + 180000; sp.effect = "test_gunmen";
        sp.blip = nat::ADD_BLIP_FOR_ENTITY(p);
        nat::SET_BLIP_COLOUR(sp.blip, 49);
        spawns_.push_back(sp);
    }
    nat::SET_MODEL_AS_NO_LONGER_NEEDED(pedModel);
    logLine("Test: " + std::to_string(n) + " Schützen in " + std::to_string((int)dist) + " m");
}

/// GtaStream.cmd next to GTA5.exe: one command per line, run once and the file deleted. For testing combat
/// without replaying a mission: "gunmen 3 25", "mission on|off", "aim 0|1", "god on|off", "arm", "clear", "heal".
void Game::testCommands() {
    FILE* f = std::fopen("GtaStream.cmd", "r");
    if (!f) return;
    char line[160];
    std::vector<std::string> lines;
    while (std::fgets(line, sizeof line, f)) lines.emplace_back(line);
    std::fclose(f);
    std::remove("GtaStream.cmd");
    Ped me = nat::PLAYER_PED_ID();
    for (auto& l : lines) {
        char word[32] = {0}, arg[32] = {0};
        float a = 0, b = 0;
        if (std::sscanf(l.c_str(), "%31s %31s", word, arg) < 1) continue;
        std::string w = word, s = arg;
        a = std::strtof(arg, nullptr);
        { char x[32]; if (std::sscanf(l.c_str(), "%*s %*s %31s", x) == 1) b = std::strtof(x, nullptr); }
        logLine("Test-Befehl: " + w + (s.empty() ? "" : " " + s));
        if (w == "gunmen") spawnGunmen(std::max(1, std::min((int)a, 6)), b > 0 ? b : 25.f);
        else if (w == "mission") testMission_ = s == "on";
        else if (w == "aim") aimMode_ = (int)a;
        else if (w == "god") { nat::SET_ENTITY_INVINCIBLE(me, s == "on", FALSE); nat::SET_PLAYER_INVINCIBLE(nat::PLAYER_ID(), s == "on"); }
        else if (w == "arm") { nat::GIVE_WEAPON_TO_PED(me, joaat("WEAPON_PISTOL"), 250, FALSE, TRUE); }
        else if (w == "clear") cleanupSpawns(true);
        else if (w == "heal") { nat::SET_ENTITY_HEALTH(me, nat::GET_ENTITY_MAX_HEALTH(me), 0, 0); nat::SET_PED_ARMOUR(me, 100); }
        else if (w == "autopilot") setMode("autopilot", "studio");
        else if (w == "record") { rec_.setEnabled(s == "on", "cmd"); if (s == "on" && mode_ == "autopilot") setMode("copilot", "recording"); }
        else if (w == "tp") {   // tp x y z
            float x = 0, y = 0, z = 0;
            int got = std::sscanf(l.c_str(), "%*s %f %f %f", &x, &y, &z);
            logLine("Test: tp " + std::to_string(got) + " Werte");
            if (got == 3) { nat::CLEAR_PED_TASKS_IMMEDIATELY(me); nat::SET_ENTITY_COORDS(me, x, y, z, FALSE, FALSE, FALSE, TRUE); }
        }
        else if (w == "police") { nat::SET_MAX_WANTED_LEVEL(s == "off" ? 0 : 5); nat::CLEAR_PLAYER_WANTED_LEVEL(nat::PLAYER_ID()); }
        else if (w == "out") { Vehicle v = currentVehicle(me); if (v) nat::TASK_LEAVE_VEHICLE(me, v, 16); }
        else if (w == "status" && !spawns_.empty()) {
            std::string g;
            Vector3 mp = nat::GET_ENTITY_COORDS(me, TRUE);
            for (auto& sp : spawns_) {
                if (sp.effect != "test_gunmen" || !nat::DOES_ENTITY_EXIST(sp.handle)) continue;
                Vector3 gp = nat::GET_ENTITY_COORDS(sp.handle, TRUE);
                g += " #" + std::to_string(sp.handle) + " hp=" + std::to_string(nat::GET_ENTITY_HEALTH(sp.handle)) + " " +
                     std::to_string((int)dist2d(gp, mp.x, mp.y)) + "m kampf=" + (nat::IS_PED_IN_COMBAT(sp.handle, me) ? "ja" : "nein");
            }
            logLine("Test-Schützen:" + (g.empty() ? std::string(" keine") : g));
        }
        if (w == "status")
            logLine(std::string("Test-Status: pos=") + std::to_string((int)nat::GET_ENTITY_COORDS(me, TRUE).x) + "/" +
                    std::to_string((int)nat::GET_ENTITY_COORDS(me, TRUE).y) + "/" + std::to_string((int)nat::GET_ENTITY_COORDS(me, TRUE).z) +
                    " mission=" + (nat::GET_MISSION_FLAG() ? "ja" : "nein") + " auto=" +
                    (currentVehicle(me) ? "ja" : "nein") + " begleiter=" + std::to_string(followPerson_) + " ziel=" +
                    (objective_.valid ? objective_.kind + "@" + std::to_string((int)objective_.x) + "/" + std::to_string((int)objective_.y) + "/" + std::to_string((int)objective_.z) : std::string("-")) + " modus=" + mode_ + " task=" + (task_.active ? task_.cmd : "-"));
    }
}

/// Every frame. Counts shots (ammo drops) and hits on the current target, and turns the gameplay camera onto it:
/// the player ped fires where the camera looks, whatever the combat task aims at.
void Game::aimFrame() {
    Ped me = nat::PLAYER_PED_ID();
    Hash w = nat::GET_SELECTED_PED_WEAPON(me);
    bool gun = w && w != kUnarmed;
    int ammo = gun ? nat::GET_AMMO_IN_PED_WEAPON(me, w) : -1;
    Ped t = (mode_ == "autopilot" && defendAgainst_ && !currentVehicle(me) && combatTarget(defendAgainst_, me)) ? defendAgainst_ : 0;
    if (t != aimTarget_) {
        aimTarget_ = t;
        if (t) nat::CLEAR_ENTITY_LAST_DAMAGE_ENTITY(t);
    }
    if (t && lastAmmo_ >= 0 && ammo >= 0 && ammo < lastAmmo_) {
        shots_ += lastAmmo_ - ammo;
        Vector3 hit{};
        if (nat::GET_PED_LAST_WEAPON_IMPACT_COORD(me, &hit)) {
            Vector3 tp = nat::GET_ENTITY_COORDS(t, TRUE);
            lastMiss_ = std::sqrt((hit.x - tp.x) * (hit.x - tp.x) + (hit.y - tp.y) * (hit.y - tp.y) + (hit.z - tp.z) * (hit.z - tp.z));
        }
    }
    lastAmmo_ = ammo;
    if (t && nat::HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY(t, me, TRUE)) {
        hits_++;
        nat::CLEAR_ENTITY_LAST_DAMAGE_ENTITY(t);
    }
    if (!t) { targetVisible_ = false; hiddenSince_ = 0; return; }
    uint64_t now = nowMs();
    if (now - lastSightCheck_ >= 150) {
        lastSightCheck_ = now;
        // Chest first (bigger), then head (peeking over cover), then pelvis (standing behind a low wall: no).
        targetVisible_ = false;
        for (int bone : {24818, 31086}) {
            if (boneVisible(me, t, bone)) { targetVisible_ = true; aimBone_ = bone; break; }
        }
        if (targetVisible_) hiddenSince_ = 0;
        else if (!hiddenSince_) hiddenSince_ = now;
    }
    if (!gun || aimMode_ == 0) return;
    Vector3 cam = nat::GET_GAMEPLAY_CAM_COORD();
    Vector3 aim = nat::GET_PED_BONE_COORDS(t, targetVisible_ ? aimBone_ : 24818, 0.f, 0.f, 0.f);
    float dx = aim.x - cam.x, dy = aim.y - cam.y, dz = aim.z - cam.z;
    constexpr float kDeg = 57.2957795f;
    float heading = std::atan2(-dx, dy) * kDeg;
    float pitch = std::atan2(dz, std::sqrt(dx * dx + dy * dy)) * kDeg;
    auto wrap = [](float a) { while (a > 180.f) a -= 360.f; while (a < -180.f) a += 360.f; return a; };
    Vector3 rot = nat::GET_GAMEPLAY_CAM_ROT(2);
    camError_ = std::fabs(wrap(heading - rot.z)) + std::fabs(pitch - rot.x);
    nat::SET_GAMEPLAY_CAM_RELATIVE_HEADING(wrap(heading - nat::GET_ENTITY_HEADING(me)));
    nat::SET_GAMEPLAY_CAM_RELATIVE_PITCH(pitch, 1.f);
}

/// Five times a second while fighting on foot in a mission: fire in short bursts whenever the target shows (the
/// combat task on the player ped hardly pulls the trigger: 7 shots in 45 s in the Rückführung garage, 2.12.),
/// switch to a gunman in the open when ours hides, and walk at a hidden one while aiming.
void Game::shootControl() {
    uint64_t now = nowMs();
    if (mode_ != "autopilot" || !inMission() || !unsafeReason().empty()) return;
    Ped me = nat::PLAYER_PED_ID();
    if (currentVehicle(me) || nat::IS_PED_DEAD_OR_DYING(me, TRUE)) return;
    bool fighting = (defendAgainst_ && now < defendUntil_) || nat::IS_PED_IN_COMBAT(me, 0);
    if (!fighting) { flanking_ = false; return; }
    Ped t = defendAgainst_ && combatTarget(defendAgainst_, me) ? defendAgainst_ : 0;
    if (t && t == stalking_) return;   // an unarmed target gets fists, never a burst (Komplikationen 3.12.)
    Hash w = nat::GET_SELECTED_PED_WEAPON(me);
    bool loaded = t && t == aimTarget_ && w != kUnarmed && nat::GET_AMMO_IN_PED_WEAPON(me, w) > 0;
    if (!loaded) { noShotSince_ = 0; return; }
    Vector3 p = nat::GET_ENTITY_COORDS(me, TRUE);
    float tDist = dist2d(nat::GET_ENTITY_COORDS(t, TRUE), p.x, p.y);
    // Point blank the sight ray is unreliable (camera behind the shoulder): just shoot.
    bool canShoot = targetVisible_ || tDist < 6.f;
    auto burst = [&](const char* why) {
        noShotSince_ = 0;
        flanking_ = false;
        shootUntil_ = now + 2000;
        nat::TASK_SHOOT_AT_ENTITY(me, t, 2000, 0xC6EE6B4Cu);   // FIRING_PATTERN_FULL_AUTO
        defaultActive_ = false;
        bursts_++;
        if (now - lastBurstLog_ > 5000) {
            lastBurstLog_ = now;
            logLine(std::string("Feuerstoß (") + why + ") auf #" + std::to_string(t) + ", " + std::to_string((int)tDist) + " m, Stöße bisher " + std::to_string(bursts_));
        }
    };
    if (now < shootUntil_) {
        // walking at a hidden gunman: he shows, shoot now instead of finishing the walk
        if (flanking_ && canShoot) burst("taucht auf");
        return;
    }
    if (canShoot) {
        if (nat::IS_PED_SHOOTING(me)) noShotSince_ = 0;
        else if (!noShotSince_) noShotSince_ = now;
        else if (now - noShotSince_ > 600) burst("frei");
        return;
    }
    noShotSince_ = 0;
    // Hidden for 1.5 s while another gunman stands in the open (test 2.12.: shot into a sand dune while two
    // others fired at him): switch to the visible one.
    if (hiddenSince_ && now - hiddenSince_ > 1500 && now - lastRetarget_ > 2500) {
        lastRetarget_ = now;
        static int scan[256];
        int sn = shv::api().worldGetAllPeds(scan, 256);
        Ped alt = 0;
        float altDist = 60.f;
        for (int i = 0; i < sn; i++) {
            Ped q = scan[i];
            if (q == t || q == followPerson_ || !hostilePed(q, me)) continue;
            float qd = dist2d(nat::GET_ENTITY_COORDS(q, TRUE), p.x, p.y);
            if (qd < altDist && (boneVisible(me, q, 24818) || boneVisible(me, q, 31086))) { altDist = qd; alt = q; }
        }
        if (alt) {
            defendAgainst_ = alt;
            defendUntil_ = now + 30000;
            nat::TASK_COMBAT_PED(me, alt, 0, 16);
            defaultActive_ = false;
            hiddenSince_ = 0;
            logLine("Ziel verdeckt: wechselt auf freien Gegner #" + std::to_string(alt) + " (" + std::to_string((int)altDist) + " m)");
            return;
        }
    }
    // Hidden behind cover for 3 s (test 2.12.: 50 shots into a bus): walk at him while aiming; the moment he
    // shows, the burst above takes over. Again every 5 s while he stays hidden.
    if (hiddenSince_ && now - hiddenSince_ > 3000 && now >= flankUntil_) {
        flankUntil_ = now + 5000;
        shootUntil_ = now + 4000;
        flanking_ = true;
        nat::TASK_GO_TO_ENTITY_WHILE_AIMING_AT_ENTITY(me, t, t, 2.f, TRUE, 4.f, 6.f, TRUE, FALSE, 0xC6EE6B4Cu);
        defaultActive_ = false;
        logLine("Gegner in Deckung: geht zielend auf ihn zu (#" + std::to_string(t) + ", " + std::to_string((int)tDist) + " m)");
    }
}

/// An enemy, or the biker we were told to shoot off his bike (no blip of his own, not "in combat" with us).
/// Someone within 60 m fighting us (or a red blip in a mission): there is something to fight.
bool Game::anyoneFighting(Ped me) {
    static int peds[256];
    int n = shv::api().worldGetAllPeds(peds, 256);
    Vector3 pos = nat::GET_ENTITY_COORDS(me, TRUE);
    for (int i = 0; i < n; i++) {
        if (peds[i] == me || downPed(peds[i])) continue;
        if (dist2d(nat::GET_ENTITY_COORDS(peds[i], TRUE), pos.x, pos.y) > 60.f) continue;
        if (nat::IS_PED_IN_COMBAT(peds[i], me) || hostilePed(peds[i], me)) return true;
    }
    return false;
}

bool Game::combatTarget(Ped p, Ped me) {
    return hostilePed(p, me) || (p && p == shootDriver_ && !downPed(p) && !isLamar(p));
}

bool Game::boneVisible(Ped me, Ped t, int bone) {
    Vector3 from = nat::GET_GAMEPLAY_CAM_COORD();
    Vector3 to = nat::GET_PED_BONE_COORDS(t, bone, 0.f, 0.f, 0.f);
    // 1 world, 2 vehicles, 16 objects; the figure itself is ignored (the camera looks over its shoulder).
    // Objects attached to someone (the guns in both hands, Rückführung 2.12.: "blocked" 0.5 m before every Vago
    // and 3 m in front of Viktor) do not count as cover: cast on from just behind them.
    Vector3 start = from;
    Entity ignore = me;
    BOOL hit = FALSE;
    Vector3 end{}, normal{};
    Entity what = 0;
    for (int pass = 0; pass < 3; pass++) {
        int h = nat::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE(start.x, start.y, start.z, to.x, to.y, to.z, 1 | 2 | 16, ignore, 7);
        hit = FALSE; what = 0;
        nat::GET_SHAPE_TEST_RESULT(h, &hit, &end, &normal, &what);
        if (!hit || what == t) return true;
        if (!what || nat::IS_ENTITY_A_PED(what) || nat::IS_ENTITY_A_VEHICLE(what) || !nat::IS_ENTITY_ATTACHED(what)) break;
        float rx = to.x - end.x, ry = to.y - end.y, rz = to.z - end.z;
        float len = std::sqrt(rx * rx + ry * ry + rz * rz);
        if (len < 0.3f) return true;
        start = end;
        start.x += rx / len * 0.15f; start.y += ry / len * 0.15f; start.z += rz / len * 0.15f;
        ignore = what;
    }
    // Hit something within half a metre of the bone: the target's own clothes/limbs or the edge of cover, count it.
    float dx = end.x - to.x, dy = end.y - to.y, dz = end.z - to.z;
    bool nearBone = dx * dx + dy * dy + dz * dz < 0.25f;
    if (!nearBone && bone == 24818) {   // for the trace: what blocks the chest, and how far before the target
        blockKind_ = !what ? 'w' : nat::IS_ENTITY_A_PED(what) ? 'p' : nat::IS_ENTITY_A_VEHICLE(what) ? 'v' : 'o';
        float fx = end.x - from.x, fy = end.y - from.y, fz = end.z - from.z;
        blockAt_ = std::sqrt(fx * fx + fy * fy + fz * fz);
        float tx = to.x - from.x, ty = to.y - from.y, tz = to.z - from.z;
        blockOf_ = std::sqrt(tx * tx + ty * ty + tz * tz);
    }
    return nearBone;
}

/// Spawned entities go back to the game after their time, or right away (all = true, on panic).
void Game::cleanupSpawns(bool all) {
    uint64_t now = nowMs();
    Vector3 pos = nat::GET_ENTITY_COORDS(nat::PLAYER_PED_ID(), TRUE);
    for (size_t i = spawns_.size(); i-- > 0;) {
        Spawn& s = spawns_[i];
        bool exists = nat::DOES_ENTITY_EXIST(s.handle);
        bool tooFar = exists && dist2d(nat::GET_ENTITY_COORDS(s.handle, FALSE), pos.x, pos.y) > 400.f;
        bool dead = exists && !s.vehicle && nat::IS_ENTITY_DEAD(s.handle, FALSE);
        if (!all && exists && now < s.expires && !tooFar && !dead) continue;
        if (s.blip && nat::DOES_BLIP_EXIST(s.blip)) nat::REMOVE_BLIP(&s.blip);
        if (exists) {
            int h = s.handle;
            if (s.effect == "tpose_anomaly" || s.effect == "test_gunmen") {
                nat::SET_ENTITY_AS_MISSION_ENTITY(h, TRUE, TRUE);
                nat::DELETE_ENTITY(&h);   // anomalies vanish, they are not part of the world
            } else if (s.vehicle) {
                nat::SET_VEHICLE_AS_NO_LONGER_NEEDED(&h);
            } else {
                nat::SET_PED_AS_NO_LONGER_NEEDED(&h);
            }
        }
        spawns_.erase(spawns_.begin() + static_cast<long>(i));
    }
}

// ---------------------------------------------------------------------------------------------------------------
// driver and mode

void Game::notify(const std::string& text) {
    nat::BEGIN_TEXT_COMMAND_THEFEED_POST("STRING");
    nat::ADD_TEXT_COMPONENT_SUBSTRING_PLAYER_NAME(text.c_str());
    nat::END_TEXT_COMMAND_THEFEED_POST_TICKER(FALSE, FALSE);
}

void Game::setMode(const std::string& mode, const std::string& reason) {
    if (mode == mode_) return;
    std::string from = mode_;
    mode_ = mode;
    if (FILE* f = std::fopen("GtaStream.mode", "w")) { std::fprintf(f, "%s\n", mode.c_str()); std::fclose(f); }
    Ped ped = nat::PLAYER_PED_ID();
    if (task_.active) endTask("cancelled", mode == "copilot" ? "human_driving" : "director_pause");
    defaultActive_ = false;
    inputSince_ = 0;
    lastInput_ = nowMs();
    if (mode != "autopilot") nat::CLEAR_PED_TASKS(ped);   // the human (or nobody) drives now; stays in the car
    notify(mode == "autopilot" ? "GtaStream: KI am Steuer" : mode == "copilot" ? "GtaStream: Mensch am Steuer" : "GtaStream: Regie-Pause");
    json::Value d = json::Value::object();
    d.set("from", from);
    d.set("mode", mode);
    d.set("reason", reason);
    event("mode_changed", d);
    logLine("Modus " + mode + " (" + reason + ")");
}

/// Steering or throttle for more than 1 s means a human took over. Back to the AI only with F9 (Matthias 7.12.:
/// "nicht automatisch, wenn ich nichts mache soll es manuell bleiben"), never after a time without input.
void Game::detectTakeover() {
    if (mode_ == "pause") return;
    Ped ped = nat::PLAYER_PED_ID();
    bool inVehicle = currentVehicle(ped) != 0;
    // Controls: 30/31 walk, 21 sprint, 22 jump, 24 attack; 59 steer, 71 throttle, 72 brake.
    static const int foot[] = {30, 31, 21, 22, 24};
    static const int car[] = {59, 71, 72};
    bool input = false;
    if (inVehicle) { for (int c : car) if (std::fabs(nat::GET_DISABLED_CONTROL_NORMAL(0, c)) > 0.3f) input = true; }
    else { for (int c : foot) if (std::fabs(nat::GET_DISABLED_CONTROL_NORMAL(0, c)) > 0.3f) input = true; }
    uint64_t now = nowMs();
    if (input) lastInput_ = now;
    if (mode_ == "autopilot") {
        if (!input) { inputSince_ = 0; return; }
        if (!inputSince_) inputSince_ = now;
        if (now - inputSince_ > 1000) setMode("copilot", "input");
    }
}

void Game::hotkeys() {
    bool driver = keyDown(kKeyToggleDriver), pause = keyDown(kKeyTogglePause);
    if (driver && !keyDriver_) setMode(mode_ == "autopilot" ? "copilot" : "autopilot", "hotkey");
    // F10 back from the pause returns to whoever had the wheel before it.
    if (pause && !keyPause_) {
        if (mode_ != "pause") beforePause_ = mode_;
        setMode(mode_ == "pause" ? beforePause_ : "pause", "hotkey");
    }
    keyDriver_ = driver;
    keyPause_ = pause;
    // F11 recording on/off, F8 a mark in the recording.
    bool record = keyDown(kKeyToggleRecord), markKey = keyDown(kKeyMark);
    if (record && !keyRecord_) {
        rec_.setEnabled(!rec_.enabled(), "hotkey");
        if (!rec_.enabled()) notify("GtaStream: Aufnahme aus (F11 schaltet wieder an)");
        if (rec_.enabled() && mode_ == "autopilot") setMode("copilot", "recording");
    }
    if (markKey && !keyMark_ && rec_.enabled()) { rec_.mark(); notify("GtaStream: Markierung gesetzt"); }
    keyRecord_ = record;
    keyMark_ = markKey;
}

// ---------------------------------------------------------------------------------------------------------------
// events and the frame

void Game::detectEvents() {
    Ped ped = nat::PLAYER_PED_ID();
    Player player = nat::PLAYER_ID();
    Vehicle veh = currentVehicle(ped);
    Snapshot s;
    s.valid = true;
    s.dead = nat::IS_PLAYER_DEAD(player) != 0;
    s.arrested = nat::IS_PLAYER_BEING_ARRESTED(player, TRUE) != 0;
    s.inVehicle = veh != 0;
    s.cutscene = nat::IS_CUTSCENE_PLAYING() != 0;
    s.mission = nat::GET_MISSION_FLAG() != 0;
    s.wanted = nat::GET_PLAYER_WANTED_LEVEL(player);
    // "Mission failed": the mission flag drops and the screen goes black for the fail message (a passed mission
    // shows its banner over the running game). Checked for 6 s after the mission ends.
    uint64_t nowFail = nowMs();
    if (prev_.valid && prev_.mission && !s.mission) missionEndedAt_ = nowFail;
    s.failed = prev_.failed;
    if (!s.mission && missionEndedAt_ && nowFail - missionEndedAt_ < 6000 && nat::IS_SCREEN_FADED_OUT()) s.failed = true;
    if (!s.mission && missionEndedAt_ && nowFail - missionEndedAt_ >= 2000 && nowFail - missionEndedAt_ < 2500)
        logLine(std::string("Missionsende, Bildschirm schwarz: ") + (nat::IS_SCREEN_FADED_OUT() ? "ja" : "nein"));
    if (s.mission || (missionEndedAt_ && nowFail - missionEndedAt_ > 60000 && !nat::IS_SCREEN_FADED_OUT())) s.failed = false;
    s.model = nat::GET_ENTITY_MODEL(ped);
    int maxHealth = std::max(1, nat::GET_ENTITY_MAX_HEALTH(ped) - 100);
    s.lowHealth = !s.dead && (nat::GET_ENTITY_HEALTH(ped) - 100) < 0.3f * maxHealth;
    if (veh) s.vehicleName = label(nat::GET_DISPLAY_NAME_FROM_VEHICLE_MODEL(nat::GET_ENTITY_MODEL(veh)));

    if (prev_.valid) {
        if (s.dead && !prev_.dead) {
            event("died");
            defaultActive_ = false;
        }
        if (s.arrested && !prev_.arrested) event("busted");
        if (s.failed && !prev_.failed) { event("mission_failed"); logLine("Mission fehlgeschlagen"); }
        if (s.wanted != prev_.wanted) {
            json::Value d = json::Value::object();
            d.set("from", prev_.wanted);
            d.set("to", s.wanted);
            event("wanted_changed", d);
        }
        if (s.lowHealth && !prev_.lowHealth) event("low_health");
        if (s.inVehicle != prev_.inVehicle) {
            json::Value d = json::Value::object();
            d.set("model", s.inVehicle ? s.vehicleName : prev_.vehicleName);
            event(s.inVehicle ? "vehicle_entered" : "vehicle_exited", d);
            defaultActive_ = false;
        }
        if (s.cutscene != prev_.cutscene) {
            event(s.cutscene ? "cutscene_started" : "cutscene_ended");
            // After a cutscene the old combat task is gone (journal 1.12.: "task: null", 0 km/h in the shoot-out).
            if (!s.cutscene && s.mission && mode_ == "autopilot") {
                defendAgainst_ = 0;
                defendUntil_ = 0;
                lastDefendScan_ = 0;
                defaultActive_ = false;
                ensureBestWeaponEquipped(ped);
                defend();
            }
        }
        if (s.mission != prev_.mission) { event(s.mission ? "mission_started" : "mission_ended"); badPickups_.clear(); }
        if (s.model != prev_.model) {
            json::Value d = json::Value::object();
            d.set("character", character(s.model));
            event("character_switched", d);
            defaultActive_ = false;
        }
    }
    uint64_t now = nowMs();
    if (!s.dead && nat::HAS_ENTITY_BEEN_DAMAGED_BY_ANY_PED(ped)) {
        nat::CLEAR_ENTITY_LAST_DAMAGE_ENTITY(ped);
        if (now - lastAttacked_ > 10000) { lastAttacked_ = now; event("attacked"); }
        defend();
    }
    // In a story mission the shoot-out often starts on Lamar, or from afar without a hit yet (Rückführung, 30.11.:
    // died without ever fighting back). Look for gunmen once a second, not only after taking damage.
    else if (!s.dead && (s.mission || testMission_) && now - lastDefendScan_ > 1000) {
        lastDefendScan_ = now;
        defend();
    }
    // A jump: the car is airborne for more than 1.5 s, reported when it lands.
    if (veh && nat::GET_ENTITY_HEIGHT_ABOVE_GROUND(veh) > 3.f) airTicks_++;
    else {
        if (airTicks_ >= 3) {
            json::Value d = json::Value::object();
            d.set("seconds", airTicks_ * 0.5);
            event("big_air", d);
        }
        airTicks_ = 0;
    }
    prev_ = s;
}

/// Every frame: name the running cutscene by where it plays and how long it is; one that was already watched gets
/// skipped after 3 s in autopilot (a repeated mission start bores the viewers). Also skips on request (cutscene.skip).
void Game::cutsceneSkipper() {
    if (!seenLoaded_) {
        seenLoaded_ = true;
        if (FILE* f = std::fopen("GtaStream.seen.txt", "r")) {
            char line[128];
            while (std::fgets(line, sizeof line, f)) {
                std::string k = line;
                while (!k.empty() && (k.back() == '\n' || k.back() == '\r')) k.pop_back();
                if (!k.empty()) seenCutscenes_.push_back(k);
            }
            std::fclose(f);
        }
    }
    if (!nat::IS_CUTSCENE_PLAYING()) {
        if (!cutsceneKey_.empty() && std::find(seenCutscenes_.begin(), seenCutscenes_.end(), cutsceneKey_) == seenCutscenes_.end()) {
            seenCutscenes_.push_back(cutsceneKey_);
            if (FILE* f = std::fopen("GtaStream.seen.txt", "a")) { std::fprintf(f, "%s\n", cutsceneKey_.c_str()); std::fclose(f); }
        }
        cutsceneKey_.clear();
        cutsceneSince_ = 0;
        cutsceneSkipRequested_ = false;
        cutsceneSkipped_ = false;
        return;
    }
    uint64_t now = nowMs();
    if (!cutsceneSince_) cutsceneSince_ = now;
    if (cutsceneKey_.empty() && now - cutsceneSince_ > 1000) {
        Vector3 p = nat::GET_ENTITY_COORDS(nat::PLAYER_PED_ID(), TRUE);
        int seconds = nat::GET_CUTSCENE_TOTAL_DURATION() / 1000;
        cutsceneKey_ = std::to_string(static_cast<int>(std::floor(p.x / 50))) + "," + std::to_string(static_cast<int>(std::floor(p.y / 50))) +
                       "," + std::to_string(seconds);
    }
    if (cutsceneKey_.empty() || cutsceneSkipped_ || now - cutsceneSince_ < 3000) return;
    bool seen = std::find(seenCutscenes_.begin(), seenCutscenes_.end(), cutsceneKey_) != seenCutscenes_.end();
    if (cutsceneSkipRequested_ || (seen && mode_ == "autopilot")) {
        nat::STOP_CUTSCENE(FALSE);
        logLine("Zwischensequenz übersprungen (" + cutsceneKey_ + (seen ? ", schon gesehen)" : ", auf Wunsch)"));
        json::Value d = json::Value::object();
        d.set("seen", seen);
        event("cutscene_skipped", d);
        cutsceneSkipped_ = true;   // ask once; if the game refuses, the cutscene simply plays on
        cutsceneSkipRequested_ = false;
    }
}

/// Incoming call while the AI plays: press the phone's select button from inside the game (X11 key presses do not
/// reach in-game controls, journal 30.11.). Pressed for 6 frames, released for 6, at most 4 times per ringing.
void Game::answerPhone() {
    // Only a real ringtone counts: "phone on screen" was also true for text messages and our own presses then
    // opened the contacts and dialled the airship rental (10:00).
    bool ringing = mode_ == "autopilot" && nat::IS_PED_RINGTONE_PLAYING(nat::PLAYER_PED_ID()) && !nat::IS_MOBILE_PHONE_CALL_ONGOING();
    if (!ringing) { phoneFrames_ = 0; phonePresses_ = 0; return; }
    // One try per call, at most every 60 s: INPUT_CELLPHONE_UP (172, arrow up) for 15 frames. Pressing on while the
    // phone was up dialled the first contact (airship rental) twice this morning.
    uint64_t now = nowMs();
    if (phonePresses_ >= 1 || now - lastPhoneTry_ < 60000) return;
    if (phoneFrames_++ < 15) {
        nat::SET_CONTROL_VALUE_NEXT_FRAME(0, 172, 1.f);
        nat::SET_CONTROL_VALUE_NEXT_FRAME(2, 172, 1.f);
        return;
    }
    phonePresses_ = 1;
    lastPhoneTry_ = now;
    logLine("Anruf: Abnehmen gedrückt (Pfeil hoch, 172)");
}

/// Every frame: the recorder of the human's own playthrough. While it is on, Viktor stays off the wheel (copilot);
/// F9 still hands over on purpose, then the samples say mode "autopilot".
void Game::recordFrame() {
    rec_.load();
    if (!rec_.enabled()) { recModeApplied_ = false; return; }
    if (!recModeApplied_) {
        recModeApplied_ = true;
        if (mode_ == "autopilot") setMode("copilot", "recording");
        recNotify_ = true;
    }
    // Shown once the screen is up (at game start the loading screen would hide it).
    if (recNotify_ && !nat::GET_IS_LOADING_SCREEN_ACTIVE() && !nat::IS_SCREEN_FADED_OUT() && !nat::IS_PLAYER_SWITCH_IN_PROGRESS()) {
        recNotify_ = false;
        notify("GtaStream: Aufnahme läuft (F11 schaltet aus)");
    }
    RecContext c;
    c.mode = mode_;
    c.missionFailed = prev_.failed;
    c.playTimeMs = playTimeMs();
    c.objValid = objective_.valid;
    c.objKind = objective_.kind;
    c.objX = objective_.x; c.objY = objective_.y; c.objZ = objective_.z;
    c.objEntity = objective_.entity;
    c.objRoute = objective_.route;
    c.nextValid = nextMission_.valid;
    c.nextX = nextMission_.x; c.nextY = nextMission_.y; c.nextZ = nextMission_.z;
    rec_.frame(c);
}

void Game::shutdown() {
    rec_.close("unload");
    stopAllEffects("unload");
    if (task_.active) endTask("cancelled", "reload");
}

void Game::reset() {
    task_ = Task{};
    effects_.clear();
    spawns_.clear();
    empVehicles_.clear();
    prev_ = Snapshot{};
    objective_ = Objective{};
    defaultKind_.clear();
    defaultActive_ = false;
    clockSaved_ = false;
    generation_ = -1;   // say hello again, the studio host learns the game restarted
    logLine("Skript gestartet");
}

void Game::tick() {
    uint64_t now = nowMs();
    // The mode survives a hot reload of the core (3.12.: Matthias drove, the reload put Viktor back at the wheel
    // inside Michael's house). Also across game restarts (7.12.): the AI only gets the wheel by F9, never by itself.
    if (!modeLoaded_) {
        modeLoaded_ = true;
        std::error_code ec;
        if (std::filesystem::exists("GtaStream.mode", ec)) {
            if (FILE* f = std::fopen("GtaStream.mode", "r")) {
                char buf[32] = {};
                if (std::fgets(buf, sizeof buf, f)) {
                    std::string m(buf);
                    while (!m.empty() && (m.back() == '\n' || m.back() == '\r')) m.pop_back();
                    if (m == "copilot" || m == "pause") { mode_ = m; logLine("Modus nach Neuladen: " + m); }
                }
                std::fclose(f);
            }
        }
    }
    if (server_.connected() && server_.generation() != generation_) {
        generation_ = server_.generation();
        sendHello();
    }
    std::string msg;
    for (int i = 0; i < 20 && server_.poll(msg); i++) handle(msg);

    hotkeys();
    detectTakeover();
    recordFrame();
    // Matthias 1.12.: working on the desktop, his mouse turned the camera (Viktor aimed into the void) and the wheel
    // put the pistol away. While the AI plays: no mouse look and no weapon switching by the player (aiming stays: it might also stop the combat task from aiming). Only for
    // one frame each, so it is lifted the moment F9 or steering hands over (the takeover reads disabled controls).
    if (mode_ == "autopilot") {
        static const int blocked[] = {1, 2, 3, 4, 5, 6, 12, 13, 14, 15, 16, 17, 37, 99, 100, 261, 262, 270, 271, 272, 273};
        for (int c : blocked) nat::DISABLE_CONTROL_ACTION(0, c, TRUE);
    }
    aimFrame();
    // Takedown: the player's melee key (R, INPUT_MELEE_ATTACK_LIGHT) held for a moment, like the help box says.
    // Stealth takedown: hold aim (INPUT_AIM 25) for the whole window and press R (INPUT_MELEE_ATTACK_LIGHT 140) in its
    // last 600 ms, like the help box says ("halte [Maus] gedrückt … drücke dann [R]"). A plain punch: R only.
    if (now < takedownUntil_) {
        nat::SET_CONTROL_VALUE_NEXT_FRAME(0, 25, 1.f);
        nat::SET_CONTROL_VALUE_NEXT_FRAME(2, 25, 1.f);
        if (takedownUntil_ - now < 600) { nat::SET_CONTROL_VALUE_NEXT_FRAME(0, 140, 1.f); nat::SET_CONTROL_VALUE_NEXT_FRAME(2, 140, 1.f); }
    }
    if (now < punchUntil_) { nat::SET_CONTROL_VALUE_NEXT_FRAME(0, 140, 1.f); nat::SET_CONTROL_VALUE_NEXT_FRAME(2, 140, 1.f); }
    // Sneaking up on an unarmed target: fists only, every frame (5.12.: a task drew the pistol and failed the mission).
    if (stalking_ && mode_ == "autopilot") {
        Ped me = nat::PLAYER_PED_ID();
        if (nat::GET_SELECTED_PED_WEAPON(me) != kUnarmed) nat::SET_CURRENT_PED_WEAPON(me, kUnarmed, TRUE);
    }
    effectFrame();
    cutsceneSkipper();
    // answerPhone() stays unused: injected controls did not take calls; the studio host presses Enter instead.

    if (now - lastShootCheck_ >= 200) {
        lastShootCheck_ = now;
        shootControl();
    }
    if (now - lastState_ >= 500) {
        lastState_ = now;
        detectEvents();
        sendState();
    }
    if (now - lastSecond_ >= 1000) {
        lastSecond_ = now;
        if (++objectiveTick_ % 2 == 0) findObjective();
        testCommands();
        taskProgress();
        defaultBehavior();
        cleanupSpawns(false);
    }
}
