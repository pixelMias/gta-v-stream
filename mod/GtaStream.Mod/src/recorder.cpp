#include "recorder.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <iterator>

#include "log.h"
#include "natives.h"
#include "platform.h"

namespace {

constexpr const char* kOffFile = "GtaStream.recording.off";
constexpr const char* kOldFlagFile = "GtaStream.recording";   // until 8.12.: on only while this existed
constexpr const char* kDir = "GtaStream-Aufnahme";

Hash hashOf(const char* s) {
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

// Script names of the story missions and of the Strangers and Freaks (decompiled game scripts). The mission flag
// says "a mission runs", the running script says which one. A wrong name here only means it is never seen.
const char* kMissionScripts[] = {
    "prologue1", "armenian1", "armenian2", "armenian3", "franklin0", "franklin1", "franklin2", "lamar1",
    "family1", "family2", "family3", "family4", "family5", "family6", "lester1", "trevor1", "trevor2", "trevor3",
    "trevor4", "chinese1", "chinese2", "michael1", "michael2", "michael3", "michael4", "fbi1", "fbi2", "fbi3",
    "fbi4_intro", "fbi4_prep1", "fbi4_prep2", "fbi4_prep3", "fbi4_prep4", "fbi4_prep5", "fbi4", "fbi5a",
    "jewelry_setup1", "jewelry_prep1a", "jewelry_prep1b", "jewelry_prep2a", "jewelry_heist", "carsteal1",
    "carsteal2", "carsteal3", "carsteal4", "docks_setup", "docks_prep1", "docks_prep2b", "docks_heista",
    "docks_heistb", "rural_bank_setup", "rural_bank_prep1", "rural_bank_heist", "agency_heist1", "agency_prep1",
    "agency_heist2", "agency_heist3a", "agency_heist3b", "assassin_valet", "assassin_multi", "assassin_hooker",
    "assassin_bus", "assassin_construction", "exile1", "exile2", "exile3", "martin1", "solomon1", "solomon2",
    "solomon3", "finale_intro", "finale_heist_prepa", "finale_heist_prepb", "finale_heist_prepc",
    "finale_heist_prepd", "finale_heist_prepeamb", "finale_heist1", "finale_heist2_intro", "finale_heist2a",
    "finale_heist2b", "finalea", "finaleb", "finalec1", "finalec2", "finale_credits",
    // Strangers and Freaks, rampages
    "abigail1", "abigail2", "barry1", "barry2", "barry3", "barry3a", "barry3c", "barry4", "dreyfuss1",
    "epsilon1", "epsilon2", "epsilon3", "epsilon4", "epsilon5", "epsilon6", "epsilon7", "epsilon8", "extreme1",
    "extreme2", "extreme3", "extreme4", "fanatic1", "fanatic2", "fanatic3", "hao1", "hunting1", "hunting2",
    "josh1", "josh2", "josh3", "josh4", "maude1", "minute1", "minute2", "minute3", "mrsphilips1", "mrsphilips2",
    "nigel1", "nigel1a", "nigel1b", "nigel1c", "nigel1d", "nigel2", "nigel3", "omega1", "omega2", "paparazzo1",
    "paparazzo2", "paparazzo3", "paparazzo3a", "paparazzo3b", "paparazzo4", "tonya1", "tonya2", "tonya3",
    "tonya4", "tonya5", "thelastone", "rampage1", "rampage2", "rampage3", "rampage4", "rampage5",
};

// Controls worth knowing (input group 0). One bit each in held_.
struct Ctl { int id; const char* name; };
const Ctl kControls[] = {
    {21, "sprint"}, {22, "jump"}, {24, "attack"}, {25, "aim"}, {36, "duck"}, {44, "cover"}, {45, "reload"},
    {23, "enter"}, {71, "gas"}, {72, "brake"}, {76, "handbrake"}, {86, "horn"}, {75, "exit"}, {69, "car_attack"},
    {68, "car_aim"}, {28, "special"}, {140, "melee"}, {19, "switch"}, {27, "phone"}, {37, "weapon_wheel"},
    {0, "camera"}, {26, "look_back"},
};

const char* kWeapons[] = {
    "WEAPON_UNARMED", "WEAPON_KNIFE", "WEAPON_NIGHTSTICK", "WEAPON_HAMMER", "WEAPON_BAT", "WEAPON_GOLFCLUB",
    "WEAPON_CROWBAR", "WEAPON_PISTOL", "WEAPON_COMBATPISTOL", "WEAPON_APPISTOL", "WEAPON_PISTOL50",
    "WEAPON_STUNGUN", "WEAPON_MICROSMG", "WEAPON_SMG", "WEAPON_ASSAULTSMG", "WEAPON_ASSAULTRIFLE",
    "WEAPON_CARBINERIFLE", "WEAPON_ADVANCEDRIFLE", "WEAPON_MG", "WEAPON_COMBATMG", "WEAPON_PUMPSHOTGUN",
    "WEAPON_SAWNOFFSHOTGUN", "WEAPON_ASSAULTSHOTGUN", "WEAPON_BULLPUPSHOTGUN", "WEAPON_SNIPERRIFLE",
    "WEAPON_HEAVYSNIPER", "WEAPON_GRENADELAUNCHER", "WEAPON_RPG", "WEAPON_MINIGUN", "WEAPON_GRENADE",
    "WEAPON_STICKYBOMB", "WEAPON_SMOKEGRENADE", "WEAPON_BZGAS", "WEAPON_MOLOTOV", "WEAPON_FIREEXTINGUISHER",
    "WEAPON_PETROLCAN", "WEAPON_FLARE", "WEAPON_BALL", "WEAPON_PARACHUTE", "GADGET_PARACHUTE",
};

std::string weaponName(Hash h) {
    if (!h) return "";
    for (auto w : kWeapons) if (hashOf(w) == h) return std::string(w + 7);   // without "WEAPON_"
    char buf[16];
    std::snprintf(buf, sizeof buf, "%08X", static_cast<unsigned>(h));
    return buf;
}

std::string characterOf(unsigned model) {
    if (model == hashOf("player_zero")) return "michael";
    if (model == hashOf("player_one")) return "franklin";
    if (model == hashOf("player_two")) return "trevor";
    return "";
}

bool enemyBlip(int c) { return c == 1 || c == 6 || c == 49 || c == 59 || c == 75 || c == 76; }

double r1(float v) { return std::round(v * 10) / 10; }

std::string vehicleName(Vehicle v) {
    const char* n = nat::GET_DISPLAY_NAME_FROM_VEHICLE_MODEL(nat::GET_ENTITY_MODEL(v));
    return n ? n : "";
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------

void Recorder::load() {
    if (loaded_) return;
    loaded_ = true;
    std::error_code ec;
    enabled_ = !std::filesystem::exists(kOffFile, ec);
    std::filesystem::remove(kOldFlagFile, ec);
    logLine(enabled_ ? "Aufnahme läuft (Standard, F11 schaltet aus)" : "Aufnahme aus (GtaStream.recording.off vorhanden)");
}

void Recorder::setEnabled(bool on, const std::string& why) {
    loaded_ = true;
    if (on == enabled_) return;
    if (on) {
        std::remove(kOffFile);
        enabled_ = true;
        init_ = false;
        sessionWritten_ = false;
        logLine("Aufnahme an (" + why + ")");
    } else {
        close(why);
        if (FILE* f = std::fopen(kOffFile, "w")) { std::fprintf(f, "Aufnahme aus, F11 schaltet sie wieder an\n"); std::fclose(f); }
        enabled_ = false;
        logLine("Aufnahme aus (" + why + ")");
    }
}

void Recorder::close(const std::string& why) {
    if (!file_) return;
    json::Value d = json::Value::object();
    d.set("why", why);
    if (fight_.active) { Vector3 p = nat::GET_ENTITY_COORDS(nat::PLAYER_PED_ID(), TRUE); endFight(p.x, p.y, p.z, false); }
    write("stop", d);
    std::fclose(file_);
    file_ = nullptr;
}

void Recorder::openFile() {
    std::time_t t = std::time(nullptr);
    char day[16];
    std::strftime(day, sizeof day, "%Y-%m-%d", std::localtime(&t));
    if (file_ && fileDay_ == day) return;
    if (file_) std::fclose(file_);
    std::error_code ec;
    std::filesystem::create_directories(kDir, ec);
    fileDay_ = day;
    file_ = std::fopen((std::string(kDir) + "/" + day + ".jsonl").c_str(), "a");
    if (!file_) logLine("Aufnahme: Datei nicht zu öffnen");
}

void Recorder::write(const char* ev, json::Value data) {
    openFile();
    if (!file_) return;
    json::Value o = json::Value::object();
    o.set("t", static_cast<double>(epochMs()));
    o.set("ev", ev);
    if (!missionScript_.empty() && mission_) o.set("m", missionScript_);
    for (auto& kv : data.items()) o.set(kv.first, kv.second);
    std::string line = o.dump();
    std::fprintf(file_, "%s\n", line.c_str());
    std::fflush(file_);   // a crash of the game must not cost the last minutes
}

json::Value Recorder::posOf(float x, float y, float z) const {
    json::Value a = json::Value::array();
    a.push(r1(x)); a.push(r1(y)); a.push(r1(z));
    return a;
}

json::Value Recorder::here() const {
    Vector3 p = nat::GET_ENTITY_COORDS(nat::PLAYER_PED_ID(), TRUE);
    return posOf(p.x, p.y, p.z);
}

float Recorder::progress() const {
    float f = -1;
    if (!nat::STAT_GET_FLOAT(hashOf("TOTAL_PROGRESS_MADE"), &f, -1)) return -1;
    return f;
}

std::string Recorder::mainScript() const {
    // Story missions first (the list starts with them), side missions after.
    for (auto s : kMissionScripts)
        if (std::find(running_.begin(), running_.end(), s) != running_.end()) return s;
    return "";
}

void Recorder::session() {
    sessionWritten_ = true;
    Ped me = nat::PLAYER_PED_ID();
    json::Value d = json::Value::object();
    d.set("v", 1);
    d.set("gameVersion", shv::api().getGameVersion ? shv::api().getGameVersion() : -1);
    d.set("character", characterOf(nat::GET_ENTITY_MODEL(me)));
    d.set("pos", here());
    d.set("progress", r1(progress()));
    d.set("mission", nat::GET_MISSION_FLAG() != 0);
    d.set("subtitles", nat::IS_SUBTITLE_PREFERENCE_SWITCHED_ON() != 0);   // the dialogue text needs them on screen
    write("session", d);
}

void Recorder::mark() {
    if (!enabled_) return;
    json::Value d = json::Value::object();
    d.set("pos", here());
    write("mark", d);
    logLine("Aufnahme: Markierung");
}

// ---------------------------------------------------------------------------------------------------------------

void Recorder::frame(const RecContext& c) {
    if (!enabled_) return;
    Ped me = nat::PLAYER_PED_ID();
    for (size_t i = 0; i < std::size(kControls); i++)
        if (nat::IS_DISABLED_CONTROL_PRESSED(0, kControls[i].id)) held_ |= 1u << i;
    Hash w = nat::GET_SELECTED_PED_WEAPON(me);
    int ammo = w ? nat::GET_AMMO_IN_PED_WEAPON(me, w) : -1;
    if (w == ammoWeapon_ && lastAmmo_ >= 0 && ammo >= 0 && ammo < lastAmmo_ && lastAmmo_ - ammo <= 10) {
        shotsSecond_ += lastAmmo_ - ammo;
        shotsSample_ += lastAmmo_ - ammo;
    }
    ammoWeapon_ = w;
    lastAmmo_ = ammo;
    if (nat::IS_PED_JACKING(me)) jacking_ = true;

    uint64_t now = nowMs();
    if (!sessionWritten_) session();
    if (now - last250_ >= 250) { last250_ = now; every250(c, now); speech(); }
    if (now - lastScripts_ >= 2000) { lastScripts_ = now; scanScripts(now); }
    if (now - lastSecond_ >= 1000) { lastSecond_ = now; everySecond(c, now); }
    // Samples: every second in a mission, every 5 s in free roam.
    uint64_t period = mission_ ? 1000 : 5000;
    if (now - lastSample_ >= period) { lastSample_ = now; sample(c); }
}

void Recorder::scanScripts(uint64_t now) {
    std::vector<std::string> now_running;
    for (auto s : kMissionScripts)
        if (nat::GET_NUMBER_OF_THREADS_RUNNING_THE_SCRIPT_WITH_THIS_HASH(hashOf(s)) > 0) now_running.emplace_back(s);
    for (auto& s : now_running)
        if (std::find(running_.begin(), running_.end(), s) == running_.end()) {
            json::Value d = json::Value::object();
            d.set("script", s);
            write("script_start", d);
        }
    for (auto& s : running_)
        if (std::find(now_running.begin(), now_running.end(), s) == now_running.end()) {
            json::Value d = json::Value::object();
            d.set("script", s);
            write("script_end", d);
        }
    running_ = std::move(now_running);
    // The mission flag often rises before the script is known (or the other way round): name it once it is.
    if (mission_ && missionScript_.empty()) {
        missionScript_ = mainScript();
        if (!missionScript_.empty()) {
            int n = ++attempts_[missionScript_];
            json::Value d = json::Value::object();
            d.set("script", missionScript_);
            d.set("attempt", n);
            d.set("afterS", static_cast<double>((now - missionStart_) / 1000));
            write("mission_named", d);
        }
    }
}

/// During a scripted conversation: who is speaking (the three by name, others by model), once per line and speaker.
/// The subtitle text itself is not readable through natives; the studio host reads it from the screen.
void Recorder::speech() {
    bool conv = nat::IS_SCRIPTED_CONVERSATION_ONGOING() != 0;
    if (conv != conversation_) {
        write(conv ? "conversation_start" : "conversation_end");
        conversation_ = conv;
        speaker_.clear();
        speechLine_ = -2;
    }
    if (!conv) return;
    Ped me = nat::PLAYER_PED_ID();
    std::string who;
    if (nat::IS_ANY_SPEECH_PLAYING(me)) who = characterOf(nat::GET_ENTITY_MODEL(me));
    if (who.empty()) {
        Vector3 pos = nat::GET_ENTITY_COORDS(me, TRUE);
        static int peds[256];
        int n = shv::api().worldGetAllPeds ? shv::api().worldGetAllPeds(peds, 256) : 0;
        for (int i = 0; i < n && who.empty(); i++) {
            Ped p = peds[i];
            if (p == me || !nat::DOES_ENTITY_EXIST(p)) continue;
            Vector3 q = nat::GET_ENTITY_COORDS(p, TRUE);
            if (std::hypot(q.x - pos.x, q.y - pos.y) > 40.f || !nat::IS_ANY_SPEECH_PLAYING(p)) continue;
            unsigned m = nat::GET_ENTITY_MODEL(p);
            who = characterOf(m);
            if (who.empty()) { char buf[16]; std::snprintf(buf, sizeof buf, "%08X", m); who = buf; }
        }
    }
    int line = nat::GET_CURRENT_SCRIPTED_CONVERSATION_LINE();
    if (who.empty() || (who == speaker_ && line == speechLine_)) return;
    speaker_ = who;
    speechLine_ = line;
    json::Value d = json::Value::object();
    d.set("who", who);
    d.set("line", line);
    d.set("player", characterOf(nat::GET_ENTITY_MODEL(me)));
    write("speech", d);
}

void Recorder::missionStart(const RecContext& c, uint64_t now) {
    missionStart_ = now;
    deaths_ = 0;
    missionSeq_++;
    progressStart_ = progress();
    missionScript_ = mainScript();
    json::Value d = json::Value::object();
    d.set("seq", missionSeq_);
    d.set("pos", here());
    d.set("character", characterOf(nat::GET_ENTITY_MODEL(nat::PLAYER_PED_ID())));
    d.set("progress", r1(progressStart_));
    if (c.playTimeMs >= 0) d.set("playTimeMin", static_cast<double>(c.playTimeMs / 60000));
    if (!missionScript_.empty()) { d.set("script", missionScript_); d.set("attempt", ++attempts_[missionScript_]); }
    // Where the mission was started: the start blip seen last in free roam, if we stood next to it.
    Vector3 p = nat::GET_ENTITY_COORDS(nat::PLAYER_PED_ID(), TRUE);
    if (nextSeenAt_ && now - nextSeenAt_ < 30000 && std::hypot(p.x - nextX_, p.y - nextY_) < 150.f)
        d.set("startBlip", posOf(nextX_, nextY_, nextZ_));
    json::Value scripts = json::Value::array();
    for (auto& s : running_) scripts.push(s);
    d.set("scripts", scripts);
    write("mission_start", d);
}

void Recorder::missionEnd(const RecContext& c, const char* result) {
    json::Value d = json::Value::object();
    d.set("seq", missionSeq_);
    d.set("result", result);
    if (!endScript_.empty()) d.set("script", endScript_);
    d.set("durationS", static_cast<double>((missionEndAt_ - missionStart_) / 1000));
    d.set("deaths", deaths_);
    float p = progress();
    d.set("progress", r1(p));
    if (p >= 0 && progressStart_ >= 0) d.set("progressGain", std::round((p - progressStart_) * 100) / 100);
    if (c.playTimeMs >= 0) d.set("playTimeMin", static_cast<double>(c.playTimeMs / 60000));
    d.set("pos", here());
    write("mission_end", d);
    logLine(std::string("Aufnahme: Mission ") + (endScript_.empty() ? "?" : endScript_) + " " + result);
}

void Recorder::every250(const RecContext& c, uint64_t now) {
    Ped me = nat::PLAYER_PED_ID();
    Player pl = nat::PLAYER_ID();
    Vehicle veh = nat::IS_PED_IN_ANY_VEHICLE(me, FALSE) ? nat::GET_VEHICLE_PED_IS_IN(me, FALSE) : 0;
    bool mission = nat::GET_MISSION_FLAG() != 0;
    bool cutscene = nat::IS_CUTSCENE_PLAYING() != 0;
    bool dead = nat::IS_PLAYER_DEAD(pl) != 0;
    bool arrested = nat::IS_PLAYER_BEING_ARRESTED(pl, TRUE) != 0;
    bool help = nat::IS_HELP_MESSAGE_BEING_DISPLAYED() != 0;
    bool ringing = nat::IS_PED_RINGTONE_PLAYING(me) != 0;
    bool call = nat::IS_MOBILE_PHONE_CALL_ONGOING() != 0;
    bool control = nat::IS_PLAYER_CONTROL_ON(pl) != 0;
    bool loading = nat::GET_IS_LOADING_SCREEN_ACTIVE() != 0 || nat::IS_PLAYER_SWITCH_IN_PROGRESS() != 0 || nat::IS_SCREEN_FADED_OUT() != 0;
    int wanted = nat::GET_PLAYER_WANTED_LEVEL(pl);
    unsigned model = nat::GET_ENTITY_MODEL(me);
    bool waypoint = nat::IS_WAYPOINT_ACTIVE() != 0;
    float wx = 0, wy = 0;
    if (waypoint) {
        Blip b = nat::GET_FIRST_BLIP_INFO_ID(8);
        if (nat::DOES_BLIP_EXIST(b)) { Vector3 v = nat::GET_BLIP_COORDS(b); wx = v.x; wy = v.y; }
    }
    if (c.nextValid) { nextSeenAt_ = now; nextX_ = c.nextX; nextY_ = c.nextY; nextZ_ = c.nextZ; }

    if (!init_) {
        // First look after start or reload: take the state as it is, report only what changes afterwards.
        init_ = true;
        mission_ = mission; cutscene_ = cutscene; dead_ = dead; arrested_ = arrested; help_ = help;
        ringing_ = ringing; call_ = call; control_ = control; loading_ = loading; wanted_ = wanted;
        model_ = model; vehicle_ = veh; mode_ = c.mode; waypoint_ = waypoint; waypointX_ = wx; waypointY_ = wy;
        weapon_ = weaponName(nat::GET_SELECTED_PED_WEAPON(me));
        if (mission) { missionStart(c, now); }
        return;
    }

    // mission start and end; the result is known a few seconds later (fail screen, death)
    if (mission && !mission_) {
        if (missionEndAt_) { missionEnd(c, endFailed_ ? "failed" : "passed"); missionEndAt_ = 0; }
        missionStart(c, now);
    }
    if (!mission && mission_) {
        missionEndAt_ = now;
        endScript_ = missionScript_;
        endFailed_ = dead || arrested;
    }
    mission_ = mission;
    if (!mission) missionScript_.clear();
    if (missionEndAt_) {
        if (c.missionFailed || dead) endFailed_ = true;
        if (now - missionEndAt_ > 7000) { missionEnd(c, endFailed_ ? "failed" : "passed"); missionEndAt_ = 0; }
    }

    if (cutscene != cutscene_) {
        json::Value d = json::Value::object();
        if (cutscene) {
            cutsceneStart_ = now;
            cutsceneTotal_ = nat::GET_CUTSCENE_TOTAL_DURATION();
            d.set("pos", here());
            d.set("totalS", cutsceneTotal_ / 1000);
            write("cutscene_start", d);
        } else {
            int watched = static_cast<int>((now - cutsceneStart_) / 1000);
            d.set("watchedS", watched);
            d.set("totalS", cutsceneTotal_ / 1000);
            d.set("skipped", cutsceneTotal_ > 0 && watched * 1000 < cutsceneTotal_ - 3000);
            write("cutscene_end", d);
        }
        cutscene_ = cutscene;
    }
    if (dead && !dead_) { deaths_++; json::Value d = json::Value::object(); d.set("pos", here()); write("death", d); }
    dead_ = dead;
    if (arrested && !arrested_) { json::Value d = json::Value::object(); d.set("pos", here()); write("busted", d); }
    arrested_ = arrested;
    if (wanted != wanted_) { json::Value d = json::Value::object(); d.set("from", wanted_); d.set("to", wanted); write("wanted", d); wanted_ = wanted; }
    if (model != model_) { json::Value d = json::Value::object(); d.set("character", characterOf(model)); d.set("pos", here()); write("character", d); model_ = model; }
    if (help != help_) { if (help) write("help"); help_ = help; }
    if (ringing && !ringing_) write("phone_ringing");
    ringing_ = ringing;
    if (call != call_) { write(call ? "call_start" : "call_end"); call_ = call; }
    if (control != control_) { json::Value d = json::Value::object(); d.set("on", control); write("control", d); control_ = control; }
    if (loading != loading_) { json::Value d = json::Value::object(); d.set("on", loading); write("fade", d); loading_ = loading; }
    if (c.mode != mode_) { json::Value d = json::Value::object(); d.set("from", mode_); d.set("to", c.mode); write("mode", d); mode_ = c.mode; }
    if (waypoint != waypoint_ || (waypoint && std::hypot(wx - waypointX_, wy - waypointY_) > 20.f)) {
        json::Value d = json::Value::object();
        if (waypoint) d.set("pos", posOf(wx, wy, 0));
        write(waypoint ? "waypoint" : "waypoint_clear", d);
        waypoint_ = waypoint; waypointX_ = wx; waypointY_ = wy;
    }

    if (veh != vehicle_) {
        if (vehicle_) {
            json::Value d = json::Value::object();
            if (nat::DOES_ENTITY_EXIST(vehicle_)) d.set("model", vehicleName(vehicle_));
            d.set("pos", here());
            write("vehicle_exit", d);
        }
        if (veh) {
            json::Value d = json::Value::object();
            d.set("model", vehicleName(veh));
            d.set("class", nat::GET_VEHICLE_CLASS(veh));
            d.set("driver", nat::GET_PED_IN_VEHICLE_SEAT(veh, -1, FALSE) == me);
            d.set("jacked", jacking_);
            Blip b = nat::GET_BLIP_FROM_ENTITY(veh);
            if (b && nat::DOES_BLIP_EXIST(b)) d.set("blipColour", nat::GET_BLIP_COLOUR(b));   // a mission vehicle
            d.set("pos", here());
            write("vehicle_enter", d);
        }
        vehicle_ = veh;
        jacking_ = false;
    } else if (!veh && !nat::IS_PED_JACKING(me)) {
        jacking_ = false;
    }

    // Weapon: only once it stays selected for a second (scrolling through the wheel is no change).
    std::string w = weaponName(nat::GET_SELECTED_PED_WEAPON(me));
    if (w != pendingWeapon_) { pendingWeapon_ = w; pendingWeaponAt_ = now; }
    if (pendingWeapon_ != weapon_ && now - pendingWeaponAt_ > 1000) {
        json::Value d = json::Value::object();
        d.set("weapon", pendingWeapon_);
        d.set("from", weapon_);
        write("weapon", d);
        weapon_ = pendingWeapon_;
    }

    // Objective (from Game's blip search, every 2 s): a new entity, another kind, or the marker moved > 25 m.
    bool changed = c.objValid != objValid_ ||
                   (c.objValid && (c.objKind != objKind_ || c.objEntity != objEntity_ ||
                                   (!c.objEntity && std::hypot(c.objX - objX_, c.objY - objY_) > 25.f)));
    if (changed && (now - objAt_ > 1500 || !c.objValid != !objValid_)) {
        json::Value d = json::Value::object();
        if (c.objValid) {
            d.set("kind", c.objKind);
            d.set("pos", posOf(c.objX, c.objY, c.objZ));
            d.set("route", c.objRoute);
            Vector3 p = nat::GET_ENTITY_COORDS(me, TRUE);
            d.set("distM", std::round(std::hypot(c.objX - p.x, c.objY - p.y)));
            if (c.objEntity && nat::DOES_ENTITY_EXIST(c.objEntity)) {
                Hash m = nat::GET_ENTITY_MODEL(c.objEntity);
                if (nat::IS_ENTITY_A_VEHICLE(c.objEntity)) d.set("model", vehicleName(c.objEntity));
                else { char buf[16]; std::snprintf(buf, sizeof buf, "%08X", static_cast<unsigned>(m)); d.set("model", buf); }
                Blip b = nat::GET_BLIP_FROM_ENTITY(c.objEntity);
                if (b && nat::DOES_BLIP_EXIST(b)) d.set("blipColour", nat::GET_BLIP_COLOUR(b));
            }
        }
        write(c.objValid ? "objective" : "objective_clear", d);
        objValid_ = c.objValid; objKind_ = c.objKind; objX_ = c.objX; objY_ = c.objY; objEntity_ = c.objEntity;
        objAt_ = now;
    }
}

void Recorder::everySecond(const RecContext&, uint64_t now) {
    fightSecond(now);
}

void Recorder::fightSecond(uint64_t now) {
    Ped me = nat::PLAYER_PED_ID();
    Vehicle myVeh = nat::IS_PED_IN_ANY_VEHICLE(me, FALSE) ? nat::GET_VEHICLE_PED_IS_IN(me, FALSE) : 0;
    Vector3 pos = nat::GET_ENTITY_COORDS(me, TRUE);
    int fighting = 0;
    static int peds[256];
    int n = shv::api().worldGetAllPeds ? shv::api().worldGetAllPeds(peds, 256) : 0;
    for (int i = 0; i < n; i++) {
        Ped p = peds[i];
        if (p == me || !nat::DOES_ENTITY_EXIST(p) || nat::IS_PED_DEAD_OR_DYING(p, TRUE)) continue;
        Vector3 q = nat::GET_ENTITY_COORDS(p, TRUE);
        if (std::hypot(q.x - pos.x, q.y - pos.y) > 150.f) continue;
        bool inCombat = nat::IS_PED_IN_COMBAT(p, me) != 0;
        Blip b = nat::GET_BLIP_FROM_ENTITY(p);
        bool red = b && nat::DOES_BLIP_EXIST(b) && enemyBlip(nat::GET_BLIP_COLOUR(b));
        if (inCombat || red) enemies_[p] = now;
        if (inCombat) fighting++;
    }
    // Kills: an enemy we knew is dead now, and we (or our car) killed them.
    for (auto it = enemies_.begin(); it != enemies_.end();) {
        Ped p = it->first;
        if (!nat::DOES_ENTITY_EXIST(p)) { it = enemies_.erase(it); continue; }
        if (nat::IS_PED_DEAD_OR_DYING(p, TRUE)) {
            Entity src = nat::GET_PED_SOURCE_OF_DEATH(p);
            if (fight_.active && (src == me || (myVeh && src == myVeh))) fight_.kills++;
            it = enemies_.erase(it);
            continue;
        }
        if (now - it->second > 120000) { it = enemies_.erase(it); continue; }
        ++it;
    }

    int ha = std::max(0, nat::GET_ENTITY_HEALTH(me) - 100) + nat::GET_PED_ARMOUR(me);
    int lost = (healthArmor_ >= 0 && ha < healthArmor_ && !nat::IS_PLAYER_DEAD(nat::PLAYER_ID())) ? healthArmor_ - ha : 0;
    healthArmor_ = ha;
    int shots = shotsSecond_;
    shotsSecond_ = 0;

    bool active = fighting > 0 || shots > 0 || lost > 0;
    if (active) {
        if (!fight_.active) {
            fight_ = Fight{};
            fight_.active = true;
            fight_.start = now;
            fight_.x = pos.x; fight_.y = pos.y; fight_.z = pos.z;
            json::Value d = json::Value::object();
            d.set("pos", posOf(pos.x, pos.y, pos.z));
            d.set("enemies", fighting);
            d.set("inVehicle", myVeh != 0);
            write("fight_start", d);
        }
        fight_.lastActive = now;
    }
    if (!fight_.active) return;
    fight_.shots += shots;
    fight_.damage += lost;
    fight_.enemiesMax = std::max(fight_.enemiesMax, fighting);
    if (nat::IS_PED_IN_COVER(me, FALSE)) fight_.coverS++;
    if (nat::IS_PLAYER_FREE_AIMING(nat::PLAYER_ID())) fight_.aimS++;
    if (myVeh) fight_.vehicleS++;
    if (nat::IS_PED_IN_MELEE_COMBAT(me)) fight_.meleeS++;
    if (nat::GET_PED_STEALTH_MOVEMENT(me)) fight_.stealthS++;
    if (shots > 0) fight_.weapons.insert(weaponName(nat::GET_SELECTED_PED_WEAPON(me)));
    // Over after 8 s without shots, hits or anyone fighting us (or at once on death).
    if (now - fight_.lastActive >= 8000 || nat::IS_PLAYER_DEAD(nat::PLAYER_ID()))
        endFight(pos.x, pos.y, pos.z, nat::IS_PLAYER_DEAD(nat::PLAYER_ID()) != 0);
}

void Recorder::endFight(float x, float y, float z, bool died) {
    json::Value d = json::Value::object();
    d.set("durationS", static_cast<double>((fight_.lastActive - fight_.start) / 1000 + 1));
    d.set("start", posOf(fight_.x, fight_.y, fight_.z));
    d.set("pos", posOf(x, y, z));
    d.set("shots", fight_.shots);
    d.set("kills", fight_.kills);
    d.set("enemiesMax", fight_.enemiesMax);
    d.set("damage", fight_.damage);
    d.set("coverS", fight_.coverS);
    d.set("aimS", fight_.aimS);
    d.set("vehicleS", fight_.vehicleS);
    d.set("meleeS", fight_.meleeS);
    d.set("stealthS", fight_.stealthS);
    d.set("died", died);
    json::Value ws = json::Value::array();
    for (auto& w : fight_.weapons) ws.push(w);
    d.set("weapons", ws);
    write("fight_end", d);
    fight_.active = false;
}

void Recorder::sample(const RecContext& c) {
    Ped me = nat::PLAYER_PED_ID();
    Player pl = nat::PLAYER_ID();
    Vehicle veh = nat::IS_PED_IN_ANY_VEHICLE(me, FALSE) ? nat::GET_VEHICLE_PED_IS_IN(me, FALSE) : 0;
    Vector3 p = nat::GET_ENTITY_COORDS(me, TRUE);
    json::Value d = json::Value::object();
    d.set("pos", posOf(p.x, p.y, p.z));
    d.set("h", std::round(nat::GET_ENTITY_HEADING(me)));
    d.set("kmh", std::round(nat::GET_ENTITY_SPEED(veh ? veh : me) * 3.6f));
    if (veh) {
        d.set("veh", vehicleName(veh));
        if (nat::GET_PED_IN_VEHICLE_SEAT(veh, -1, FALSE) != me) d.set("passenger", true);
    }
    int maxHealth = std::max(1, nat::GET_ENTITY_MAX_HEALTH(me) - 100);
    d.set("hp", std::round(std::clamp((nat::GET_ENTITY_HEALTH(me) - 100) / static_cast<float>(maxHealth), 0.f, 1.f) * 100) / 100);
    if (int a = nat::GET_PED_ARMOUR(me)) d.set("armor", a);
    if (int w = nat::GET_PLAYER_WANTED_LEVEL(pl)) d.set("wanted", w);
    d.set("weapon", weaponName(nat::GET_SELECTED_PED_WEAPON(me)));
    std::string st;
    if (nat::IS_PED_SPRINTING(me)) st += 'S';
    if (nat::GET_PED_STEALTH_MOVEMENT(me)) st += 'K';
    if (nat::IS_PED_IN_COVER(me, FALSE)) st += 'C';
    if (nat::IS_PLAYER_FREE_AIMING(pl)) st += 'A';
    if (shotsSample_ > 0) st += 'F';
    if (nat::IS_PED_IN_MELEE_COMBAT(me)) st += 'M';
    if (nat::IS_PED_SWIMMING(me)) st += 'W';
    if (nat::IS_PED_CLIMBING(me)) st += 'L';
    if (nat::GET_PED_PARACHUTE_STATE(me) >= 1) st += 'P';
    if (nat::IS_PED_RAGDOLL(me)) st += 'R';
    if (nat::IS_PED_RELOADING(me)) st += 'N';
    if (nat::IS_SPECIAL_ABILITY_ACTIVE(pl, 0)) st += 'X';
    if (nat::IS_CUTSCENE_PLAYING()) st += 'Z';
    if (!nat::IS_PLAYER_CONTROL_ON(pl)) st += 'O';   // a script moves the figure
    if (!st.empty()) d.set("st", st);
    if (shotsSample_) d.set("shots", shotsSample_);
    json::Value in = json::Value::array();
    for (size_t i = 0; i < std::size(kControls); i++) if (held_ & (1u << i)) in.push(kControls[i].name);
    if (held_) d.set("in", in);
    if (c.objValid) {
        json::Value o = json::Value::array();
        o.push(c.objKind);
        o.push(std::round(std::hypot(c.objX - p.x, c.objY - p.y)));
        d.set("obj", o);
    }
    if (c.mode != "copilot") d.set("mode", c.mode);
    write("s", d);
    held_ = 0;
    shotsSample_ = 0;
}
