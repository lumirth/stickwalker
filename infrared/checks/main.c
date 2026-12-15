#include "draw.h"
#include "play.h"
#include "receiver.h"
#include "reference.h"
#include "sight.h"
#include "visit.h"
#include <stdlib.h>
#include <string.h>

void check_game(void);
void check_radio(void);
void check_physical(void);
void check_exchange(void);

int main(int argc, char **argv) {
    static const char *const studies[] = {
        [FIELD] = "--field",       [FRINGE] = "--fringe", [WEAK] = "--weak",
        [GLARE] = "--glare",       [REVISIT] = "--revisit",
        [DISTANCE] = "--distance", [BEARING] = "--bearing",
        [DOME] = "--dome",         [TILT] = "--tilt",     [SHADE] = "--shade",
    };
    if (argc == 11 || argc == 12) {
        unsigned first = atoi(argv[2]), count = atoi(argv[3]);
        const char *name = argv[1], *price = argv[4];
        Conditions scene = {.noise_mv = atof(argv[5]),
                            .lumped = atoi(argv[6]),
                            .edge_fc = atof(argv[7]),
                            .step_mv = atof(argv[8]),
                            .scheduled = strcmp(argv[9], "draw") != 0,
                            .stagger_ms = atof(argv[9]),
                            .moving = strcmp(argv[10], "still") != 0,
                            .turn_ms = atof(argv[10]),
                            .tip_mm = argc == 12 ? atof(argv[11]) : 0};
        for (unsigned i = 0; i < sizeof(studies) / sizeof(*studies); ++i) {
            if (!strcmp(name, studies[i])) {
                field(first, count, price, scene, i);
                return 0;
            }
        }
        bool mounted = !strcmp(name, "--twins");
        if (mounted || !strcmp(name, "--visits"))
            visits(first, mounted ? MEETING_POINTS : count, price, scene, mounted);
        else if (!strcmp(name, "--cards"))
            cards(first, price, scene);
        else if (!strcmp(name, "--trips"))
            trips(first, count, price, scene);
        else
            return 2;
        return 0;
    }
    if (argc == 7 && !strcmp(argv[1], "--diversity")) {
        diversity(atoi(argv[2]), atoi(argv[3]), argv[4], atof(argv[5]), atoi(argv[6]));
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "--socket")) {
        sockets(atoi(argv[2]), atoi(argv[3]));
        return 0;
    }
    if (argc == 4 && !strcmp(argv[1], "--sights")) {
        sights(atoi(argv[2]), atoi(argv[3]));
        return 0;
    }
    if (argc == 2) {
        const char *name = argv[1];
        if (!strcmp(name, "--aiming"))
            aiming();
        else if (!strcmp(name, "--match"))
            matches();
        else if (!strcmp(name, "--route"))
            route();
        else if (!strcmp(name, "--stability"))
            stability();
        else if (!strcmp(name, "--phase") || !strcmp(name, "--radio"))
            sensitivity(!strcmp(name, "--phase"));
        else if (!strcmp(name, "--game")) {
            check_game();
            check_meetings();
        } else if (!strcmp(name, "--turns"))
            turns();
        else if (!strcmp(name, "--standard"))
            standard(true);
        else
            return 2;
        return 0;
    }
    if (argc != 1)
        return 2;
    check_draws();
    check_radio();
    check_storage();
    standard(false);
    check_physical();
    check_exchange();
    return 0;
}
