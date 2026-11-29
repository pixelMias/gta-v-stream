// Named destinations the AI player can pick (command goto, target.place). The protocol only carries the id; the
// coordinates stay in the mod, the only game-specific part. Coordinates are approximate street-level points: the
// long-range drive task finds the nearest road by itself. Extend freely, the studio host learns the list from hello.
#pragma once

struct Place {
    const char* id;
    const char* name;
    float x, y, z;
};

inline const Place kPlaces[] = {
    {"flughafen", "Flughafen Los Santos", -1034.6f, -2733.6f, 13.8f},
    {"pier", "Del Perro Pier", -1850.1f, -1231.7f, 13.0f},
    {"strand", "Strand von Vespucci", -1385.0f, -1390.0f, 4.5f},
    {"grove_street", "Grove Street", 105.0f, -1940.0f, 20.8f},
    {"legion_square", "Legion Square (Innenstadt)", 195.0f, -935.0f, 30.7f},
    {"maze_bank", "Maze Bank Tower", -66.0f, -802.0f, 44.2f},
    {"polizei", "Polizeirevier Mission Row", 425.1f, -979.5f, 30.7f},
    {"krankenhaus", "Pillbox-Krankenhaus", 298.0f, -584.0f, 43.3f},
    {"hafen", "Hafen von Los Santos", 1010.0f, -2900.0f, 5.9f},
    {"casino", "Diamond Casino", 924.0f, 46.0f, 81.1f},
    {"vinewood_sign", "Vinewood-Schriftzug", 711.4f, 1198.1f, 348.5f},
    {"observatorium", "Galileo-Observatorium", -425.0f, 1123.0f, 325.8f},
    {"michael", "Michaels Villa", -852.4f, 160.0f, 65.6f},
    {"franklin", "Franklins Haus", 7.9f, 548.1f, 175.5f},
    {"golfplatz", "Golfclub Los Santos", -1370.0f, 56.0f, 53.7f},
    {"mirror_park", "Mirror Park", 1070.0f, -650.0f, 57.0f},
    {"sandy_shores", "Sandy Shores", 1985.7f, 3812.2f, 32.2f},
    {"flugplatz_sandy", "Flugplatz Sandy Shores", 1747.0f, 3273.7f, 41.1f},
    {"grapeseed", "Grapeseed", 2440.0f, 4970.0f, 46.0f},
    {"paleto_bay", "Paleto Bay", -276.0f, 6226.0f, 31.0f},
    {"chiliad", "Mount Chiliad (Gipfel)", 501.8f, 5604.0f, 797.9f},
    {"fort_zancudo", "Fort Zancudo (Militärbasis)", -2047.4f, 3132.1f, 32.8f},
    {"chumash", "Chumash (Küste)", -3190.0f, 1100.0f, 20.0f},
};
