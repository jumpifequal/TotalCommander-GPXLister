#include "../src/TrackTiming.h"
#include <cassert>

int main() {
    TrackTiming t;
    t.add(100, 110, 50);
    t.add(110, 115, 0);
    t.add(115, 125, 1);
    t.add(125, 90000, 2000);
    t.add(90000, 90008, 0);
    t.beginSegment();
    t.add(10, 21, 0);
    t.add(21, 31, 30);
    assert(t.skipped && t.elapsed == 54 && t.timedDistance == 81);
    assert(t.moving == 20 && t.movingDistance == 80);
    assert(t.stopped == 34 && t.longest == 15);
    assert(!TrackTiming::valid(0, 10, 5));
    assert(!TrackTiming::valid(20, 10, 5));
    assert(!TrackTiming::valid(10, 10, 0));
    assert(!TrackTiming::valid(10, 11, 1000));
    assert(TrackTiming::valid(10, 610, 0));
    assert(!TrackTiming::valid(10, 611, 0));
    TrackTiming configured;
    configured.add(10, 71, 20, 60);
    configured.add(71, 131, 20, 60);
    assert(configured.skipped && configured.elapsed == 60 && configured.timedDistance == 20);
}
