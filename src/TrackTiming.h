#pragma once
#include <cmath>

struct TrackTiming {
    double elapsed = 0, timedDistance = 0;
    double moving = 0, movingDistance = 0;
    double stopped = 0, longest = 0, currentStop = 0;
    bool skipped = false;

    static bool valid(double start, double end, double metres, int gapSeconds = 600) {
        const double dt = end - start;
        // A long recording gap cannot reliably distinguish a stop from a splice.
        return start > 0 && dt > 0 && dt <= gapSeconds && metres >= 0 &&
               std::isfinite(metres) && metres * 3.6 <= 150 * dt;
    }

    void beginSegment() { currentStop = 0; }

    void add(double start, double end, double metres, int gapSeconds = 600) {
        if (!valid(start, end, metres, gapSeconds)) {
            skipped = true;
            beginSegment();
            return;
        }
        const double dt = end - start;
        elapsed += dt;
        timedDistance += metres;
        if (metres * 3.6 >= dt) { // At least 1 km/h
            moving += dt;
            movingDistance += metres;
            currentStop = 0;
        } else {
            stopped += dt;
            currentStop += dt;
            if (currentStop > longest) longest = currentStop;
        }
    }
};
