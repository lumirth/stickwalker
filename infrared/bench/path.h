#pragma once
#include "session.h"

typedef struct {
    bool complete;
    unsigned retries;
    double linked, elapsed, disconnected;
} Result;

extern const Trial facing;
enum { DS_POINTS = 12, MEETING_POINTS = 13 };
Trial placement(unsigned point);
void configure_endpoint(Endpoint *, Trial, unsigned side, unsigned sticks);
Path optical_path(Trial, unsigned side, unsigned sticks);
Path path_at(Trial, unsigned side, unsigned sticks, double us);
