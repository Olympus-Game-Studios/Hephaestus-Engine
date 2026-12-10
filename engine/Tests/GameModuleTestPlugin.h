#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* Counters the C test game modules keep so the test can observe their lifecycle. */
typedef struct GameModuleTestStats {
    int begins;
    int updates;
    int ends;
    int mounted;
    int files;
    int scriptBytes;
    float lastDelta;
    int refusals;
    int refusedCalls;
    unsigned long long meshEntity;
    int badMeshRejected;
    int hullsAdded;
    int badHullRejected;
    int meshColliderAdded;
    int badMeshColliderRejected;
    unsigned long long sphereBody;
    int badSphereRejected;
    int meshUpdated;
    int meshRematerialed;
    int meshUpdateCountRejected;
    int viewModelSet;
    int meshDestroyed;
    int viewModelCleared;
    int viewModelOfNonMeshRejected;
    unsigned long long gunEntity;
    unsigned long long clearedEntity;
    int animPropertyRegistered;
    int animBuiltInRejected;
    float warpFactor;
    int imageDecoded;
    int badImageRejected;
} GameModuleTestStats;

GameModuleTestStats* TestGameModule_Stats(void);

#ifdef __cplusplus
}
#endif
