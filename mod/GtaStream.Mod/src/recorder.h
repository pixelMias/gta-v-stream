// Recorder for Matthias' own playthrough (7.12.: 65 h of AI play gave 4.5 %, the story is 30-40 h for a human).
// While recording, the human plays and the mod writes what happens as JSON lines into GtaStream-Aufnahme/<date>.jsonl
// next to GTA5.exe: missions (script name, start, end, result), the route as samples, objectives, vehicles,
// weapons, fights, cutscenes, deaths. Later, mission plans for Viktor are built from it (tools/aufnahme.py).
// No key replays: positions, objectives and phases, so a plan survives traffic and chance.
// Always on (Matthias 8.12.: "damit ich es nicht vergessen kann"); F11 switches it off and on, off is remembered in
// GtaStream.recording.off in the game folder. F8 sets a mark. During conversations the speaker is noted (speech),
// the studio host adds the subtitle text (dialogues.jsonl), tools/aufnahme.py joins both.
#pragma once
#include <cstdint>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "json.h"
#include "shv.h"

/// What the recorder needs from Game each frame (its own state is private there).
struct RecContext {
    std::string mode;          // autopilot, copilot, pause: who drove
    bool missionFailed = false;
    long long playTimeMs = -1;
    bool objValid = false, objRoute = false;
    std::string objKind;
    float objX = 0, objY = 0, objZ = 0;
    int objEntity = 0;
    bool nextValid = false;    // free roam: start blip of the next story mission
    float nextX = 0, nextY = 0, nextZ = 0;
};

class Recorder {
public:
    /// Reads the switch once: on unless GtaStream.recording.off exists.
    void load();
    bool enabled() const { return enabled_; }
    void setEnabled(bool on, const std::string& why);
    /// F8: a mark in the recording ("hier war es schwierig").
    void mark();
    /// Every frame while enabled.
    void frame(const RecContext& c);
    /// Before unload: close an open fight and the file.
    void close(const std::string& why);

private:
    struct Fight {
        bool active = false;
        uint64_t start = 0, lastActive = 0;
        float x = 0, y = 0, z = 0;
        int shots = 0, kills = 0, enemiesMax = 0, damage = 0;
        int coverS = 0, aimS = 0, vehicleS = 0, meleeS = 0, stealthS = 0;
        std::set<std::string> weapons;
    };

    void write(const char* ev, json::Value data = json::Value::object());
    void openFile();
    void session();
    void every250(const RecContext& c, uint64_t now);
    void everySecond(const RecContext& c, uint64_t now);
    void sample(const RecContext& c);
    void scanScripts(uint64_t now);
    void speech();
    void fightSecond(uint64_t now);
    void endFight(float x, float y, float z, bool died);
    void missionStart(const RecContext& c, uint64_t now);
    void missionEnd(const RecContext& c, const char* result);
    json::Value posOf(float x, float y, float z) const;
    json::Value here() const;
    std::string mainScript() const;
    float progress() const;

    bool loaded_ = false, enabled_ = false, sessionWritten_ = false;
    FILE* file_ = nullptr;
    std::string fileDay_;
    uint64_t last250_ = 0, lastSecond_ = 0, lastSample_ = 0, lastScripts_ = 0;

    // inputs held since the last sample (bit per entry of the control table), shots by ammo drop
    uint32_t held_ = 0;
    Hash ammoWeapon_ = 0;
    int lastAmmo_ = -1, shotsSecond_ = 0, shotsSample_ = 0;
    bool jacking_ = false;

    // edges
    bool init_ = false, mission_ = false, cutscene_ = false, dead_ = false, arrested_ = false, help_ = false;
    bool ringing_ = false, call_ = false, control_ = true, loading_ = false, waypoint_ = false;
    int wanted_ = 0, vehicle_ = 0, healthArmor_ = -1;
    unsigned model_ = 0;
    std::string mode_, weapon_, pendingWeapon_;
    uint64_t pendingWeaponAt_ = 0;
    float waypointX_ = 0, waypointY_ = 0;

    // mission
    uint64_t missionStart_ = 0, missionEndAt_ = 0, cutsceneStart_ = 0;
    int cutsceneTotal_ = 0;
    int deaths_ = 0, missionSeq_ = 0;
    bool endFailed_ = false;
    float progressStart_ = -1;
    std::string missionScript_, endScript_;
    // conversation: who speaks now, line index
    bool conversation_ = false;
    std::string speaker_;
    int speechLine_ = -2;
    std::map<std::string, int> attempts_;
    std::vector<std::string> running_;   // known mission scripts running now
    uint64_t nextSeenAt_ = 0;
    float nextX_ = 0, nextY_ = 0, nextZ_ = 0;

    // objective
    bool objValid_ = false;
    std::string objKind_;
    float objX_ = 0, objY_ = 0;
    int objEntity_ = 0;
    uint64_t objAt_ = 0;

    Fight fight_;
    std::map<int, uint64_t> enemies_;   // peds that fought us or carry a red blip: handle -> last seen
};
