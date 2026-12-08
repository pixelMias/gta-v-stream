// The game side of the studio protocol (docs/mod-protokoll.md): reads the state, reports events, runs the AI
// player's high-level commands as engine tasks and starts or reverts the viewers' effects. Everything here runs on
// the script fiber; the Server only moves bytes.
#pragma once
#include <string>

#include "shv.h"
#include <vector>

#include "json.h"
#include "recorder.h"
#include "server.h"

class Game {
public:
    explicit Game(Server& server) : server_(server) {}
    /// Called when Script Hook V (re)starts the script, e.g. after loading a save: forget all game handles.
    void reset();
    /// Before the core DLL is unloaded: revert effects and remove what the mod spawned.
    void shutdown();
    /// One frame.
    void tick();

private:
    struct Task {
        std::string id, cmd, mode, style, place;
        float x = 0, y = 0, z = 0;
        float arriveDist = 0;
        uint64_t started = 0, timeoutMs = 0, stillSince = 0;
        int stuckCount = 0, hopSeconds = 0;
        bool longRoute = false;
        float hopX = 0, hopY = 0;
        int emptyHops = 0;   // hops "reached" without moving (road ends at the water): counts as stuck   // false: short 400 m hops first (long routes often never started, journal 30.11.)
        bool active = false;
        int startWanted = 0;
    };
    struct Effect {
        std::string id, effect, viewer;
        uint64_t endsAt = 0;
        int strength = 1;
    };
    struct Spawn {
        int handle = 0;
        int blip = 0;
        bool vehicle = false;
        uint64_t expires = 0;
        std::string effect;
    };
    /// The mission's current objective as the map shows it: GPS route, yellow marker, blue vehicle or person.
    struct Objective {
        bool valid = false;
        float x = 0, y = 0, z = 0;
        std::string kind;   // marker, vehicle, person
        int entity = 0;
        bool route = false;
    };
    struct Snapshot {
        bool failed = false;
        bool valid = false, dead = false, arrested = false, inVehicle = false, cutscene = false, mission = false, lowHealth = false;
        int wanted = 0;
        unsigned model = 0;
        std::string vehicleName;
    };

    // protocol
    void send(const std::string& type, json::Value body, const std::string& ref = "");
    void sendHello();
    void sendState();
    void event(const std::string& name, json::Value data = json::Value::object());
    void handle(const std::string& text);
    void ack(const std::string& ref, bool accepted, const std::string& reason = "");
    void result(const std::string& ref, const std::string& status, const std::string& reason = "");

    // safety
    std::string unsafeReason() const;

    // AI player commands
    void command(const std::string& id, const json::Value& body);
    std::string startTask(const std::string& id, const json::Value& body);
    void endTask(const std::string& status, const std::string& reason = "");
    void taskProgress();
    void defaultBehavior();
    void findObjective();
    bool missionDefault(Ped ped, Vehicle veh);
    long long playTimeMs();
    bool underJimmy(Ped ped, Vehicle veh, Vector3 me);
    bool waitingInTraffic(Ped ped, Vehicle veh);
    void applyTask();

    // effects
    std::string startEffect(const std::string& id, const std::string& name, int strength, uint64_t durationMs, const std::string& viewer);
    void effectFrame();
    void stopEffect(size_t index, const std::string& why);
    void stopAllEffects(const std::string& why);
    bool isActive(const std::string& effect) const;
    void revert(const std::string& effect);
    void spawnBountyHunters(int cars);
    void spawnAnomaly();
    void cleanupSpawns(bool all);

    // driver and mode
    void detectTakeover();
    void hotkeys();
    void setMode(const std::string& mode, const std::string& reason);
    void notify(const std::string& text);

    void detectEvents();
    void cutsceneSkipper();
    void answerPhone();
    int phoneFrames_ = 0, phonePresses_ = 0;
    uint64_t lastPhoneTry_ = 0;

    Server& server_;
    int seq_ = 0;
    int generation_ = -1;
    std::string mode_ = "autopilot";
    Task task_;
    std::vector<Effect> effects_;
    std::vector<Spawn> spawns_;
    std::vector<int> empVehicles_;
    Snapshot prev_;
    Objective objective_;
    Objective nextMission_;   // free roam: start blip of the next story mission (character colours 42/43/44)
    float defaultX_ = 0, defaultY_ = 0;
    std::string defaultKind_;
    uint64_t lastBlipDump_ = 0, objectiveSeen_ = 0;
    int defaultEntity_ = 0, followPerson_ = 0;
    uint64_t companionWaitSince_ = 0;
    float personLastDist_ = 0;
    // Cutscenes already seen (GtaStream.seen.txt): the second time the AI skips them, the first time viewers watch.
    std::vector<std::string> seenCutscenes_;
    bool seenLoaded_ = false;
    std::string cutsceneKey_;
    uint64_t cutsceneSince_ = 0;
    bool cutsceneSkipRequested_ = false, cutsceneSkipped_ = false;
    uint64_t lastWreckExit_ = 0;
    float trapX_ = 0, trapY_ = 0;
    int trapCount_ = 0, abandoned_ = 0;
    uint64_t missionEndedAt_ = 0, defendUntil_ = 0, reverseUntil_ = 0;
    int stallCount_ = 0;
    uint64_t fleePicked_ = 0;
    std::string hint_;          // from the objective line on screen ("wait", "exit"), read by the studio
    uint64_t hintUntil_ = 0, markerNearSince_ = 0, probeAt_ = 0;
    int probeIdx_ = 0;
    bool noControlLogged_ = false;
    uint64_t unarmedLogged_ = 0, lastDefendScan_ = 0, watchSince_ = 0, lastControlFix_ = 0;
    float watchX_ = 0, watchY_ = 0, lastPickupX_ = 0, lastPickupY_ = 0;
    // Combat and chase watchdog (6 s instead of waiting for the 15 s control reset)
    uint64_t combatWatchSince_ = 0, chaseProgressAt_ = 0, advanceUntil_ = 0, lastCombatTrace_ = 0, shootUntil_ = 0, noShotSince_ = 0;
    float combatWatchX_ = 0, combatWatchY_ = 0, chaseLastDist_ = 1e9f;
    int pickupTries_ = 0;
    std::vector<std::pair<float, float>> badPickups_;
    uint64_t badPickupsSince_ = 0, noGunSince_ = 0;
    bool hintDone_ = false;
    // Test bench: GtaStream.cmd in the game folder, read once a second and deleted (lines like "gunmen 3 25").
    void testCommands();
    void spawnGunmen(int n, float dist);
    bool inMission() const;
    bool testMission_ = false;
    bool modeLoaded_ = false;
    // Aim: the player ped's shots follow the gameplay camera, not the task (Matthias 1.12.: "zielt in die Mitte").
    // While fighting, the camera is turned onto the target every frame; shots and hits are counted for the trace.
    void aimFrame();
    int aimMode_ = 1;   // 0 off, 1 camera onto target
    int lastAmmo_ = -1, shots_ = 0, hits_ = 0, aimTarget_ = 0;
    float lastMiss_ = -1.f, camError_ = 0.f;
    // Real sight: a ray from the camera to chest or head, ignoring the figure. The engine LOS check said "visible"
    // for a gunman crouched behind a bus (test 2.12.), so the shots went into the bus.
    bool targetVisible_ = false;
    int aimBone_ = 24818;
    uint64_t lastSightCheck_ = 0, hiddenSince_ = 0, flankUntil_ = 0, lastRetarget_ = 0;
    bool boneVisible(Ped me, Ped t, int bone);
    void shootControl();
    bool flanking_ = false;
    int targetDrove_ = 0, lastObjectiveEntity_ = 0, shootDriver_ = 0;
    bool combatTarget(Ped p, Ped me);
    bool anyoneFighting(Ped me);
    uint64_t targetDroveAt_ = 0, lastChaseTrace_ = 0, chaseCarUntil_ = 0;
    int chaseCar_ = 0;
    // Reaching a parked objective vehicle on foot: 0 enter task, 1 nav mesh, 2 straight (pushes gates open), 3 climb
    int reachEntity_ = 0, reachStage_ = 0;
    // An unarmed mission target that has not noticed us ("Schalte den Gärtner aus", 3.12.): sneak up, shoot close.
    int stalking_ = 0;
    int stalkPhase_ = -1, takedownTries_ = 0;
    uint64_t takedownUntil_ = 0, sneakUntil_ = 0, punchUntil_ = 0, takedownHintUntil_ = 0;
    bool sneaking_ = false;
    // "climb" hint from the help box: walk at the objective, climb where he gets no further
    uint64_t climbAt_ = 0, climbSince_ = 0, climbWalk_ = 0, climbPicked_ = 0;
    int climbStep_ = 0;
    uint64_t towIssued_ = 0;
    int towStage_ = 0, towTries_ = 0, towLineTries_ = 0;
    float climbX_ = 0, climbY_ = 0, climbZ_ = 0;
    uint64_t stalkIssued_ = 0;
    // 5.12.: stood an hour 20 m from the gardener (nav mesh to a point behind him that he never reached). No metre
    // closer in 20 s: leave that ped alone for 90 s, so the mission default (climb, car) gets its turn.
    float stalkBestD_ = 1e9f;
    uint64_t stalkProgressAt_ = 0, stalkIgnoreUntil_ = 0, stalkWaitStart_ = 0;
    int stalkIgnore_ = 0;
    uint64_t reachAt_ = 0;
    float reachX_ = 0, reachY_ = 0;
    char blockKind_ = '-';
    float blockAt_ = 0, blockOf_ = 0;
    int bursts_ = 0;
    uint64_t lastShootCheck_ = 0, lastBurstLog_ = 0, lastCombatIssue_ = 0;
    void fleeFromPolice(Ped ped, Vehicle veh);
    int defendAgainst_ = 0;
    void defend();
    uint64_t defaultIssued_ = 0, slowSince_ = 0, stallSince_ = 0, trafficSince_ = 0;
    int objectiveTick_ = 0;
    uint64_t lastState_ = 0, lastSecond_ = 0, lastEmp_ = 0, lastAttacked_ = 0;
    uint64_t inputSince_ = 0, lastInput_ = 0, holdDefaultUntil_ = 0;
    bool defaultActive_ = false, defaultInVehicle_ = false, missionLogged_ = false;
    // play time from the game's stats (6.12.)
    uint64_t playTimeAt_ = 0;
    long long playTimeMs_ = -1;
    bool playTimeLogged_ = false;
    // Jimmy hanging from the yacht boom ("Vater & Sohn", 5.12.)
    uint64_t jimmyLastAt_ = 0, jimmyTrace_ = 0;
    float jimmyLastX_ = 0, jimmyLastY_ = 0, jimmyVx_ = 0, jimmyVy_ = 0;
    // Following the yellow GPS line of a mission route (5.12.): route type that worked, last point issued.
    bool gpsSteering_ = false, gpsLogged_ = false, gpsMissLogged_ = false;
    int gpsRouteType_ = 0;
    uint64_t gpsIssued_ = 0;
    int defaultWanted_ = 0;
    int airTicks_ = 0;
    bool keyDriver_ = false, keyPause_ = false, keyRecord_ = false, keyMark_ = false;
    // Recording Matthias' own playthrough (7.12.): while on, the human plays (copilot, no hand-back after 90 s).
    Recorder rec_;
    bool recModeApplied_ = false, recNotify_ = false;
    std::string beforePause_ = "copilot";
    void recordFrame();
    bool clockSaved_ = false;
    int savedH_ = 12, savedM_ = 0, savedS_ = 0;
};
