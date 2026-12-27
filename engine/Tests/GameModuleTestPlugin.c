#include "../PluginAPI/GameModuleAPI.h"
#include "GameModuleTestPlugin.h"

#include <stdio.h>
#include <string.h>

static GameModuleTestStats g_Stats;

GameModuleTestStats* TestGameModule_Stats(void) {
    return &g_Stats;
}

typedef struct Session {
    const HPScriptHostAPI* host;
} Session;

static Session g_Session;

static void CountBytes(void* user, const void* data, size_t size) {
    (void)data;
    *(size_t*)user = size;
}

static void CheckPixels(void* user, uint32_t width, uint32_t height, const uint8_t* rgba) {
    /* The 2x1 BGRA image below, as RGBA. */
    *(int*)user = width == 2 && height == 1 && rgba[0] == 30 && rgba[2] == 10 && rgba[7] == 80;
}

static void DecodeImages(const HPScriptHostAPI* host) {
    /* A 2x1 32-bit BGRA DDS: a 128-byte header, then the pixels. */
    uint8_t dds[136] = {'D', 'D', 'S', ' ', 124};
    char error[256] = "";
    const uint8_t pixels[8] = {10, 20, 30, 40, 50, 60, 70, 80};
    dds[12] = 1;   /* height */
    dds[16] = 2;   /* width */
    dds[76] = 32;  /* pixel format size */
    dds[80] = 0x41; /* RGB with alpha */
    dds[88] = 32;  /* bits */
    dds[94] = 0xff; /* red mask 0x00ff0000 */
    dds[97] = 0xff; /* green mask 0x0000ff00 */
    dds[100] = 0xff; /* blue mask 0x000000ff */
    dds[107] = 0xff; /* alpha mask 0xff000000 */
    memcpy(dds + 128, pixels, sizeof pixels);
    host->imageDecode(host->host, dds, sizeof dds, CheckPixels, &g_Stats.imageDecoded, error, sizeof error);
    g_Stats.badImageRejected = host->imageDecode(host->host, "not an image", 12, CheckPixels, NULL, error, sizeof error) == 0 &&
                               error[0] != 0;
}

static int32_t GetWarp(void* user, HPEntityId entity, float values[4]) {
    (void)user;
    (void)entity;
    values[0] = g_Stats.warpFactor;
    return 1;
}

static int32_t SetWarp(void* user, HPEntityId entity, const float values[4]) {
    (void)user;
    (void)entity;
    g_Stats.warpFactor = values[0];
    return 1;
}

static int Near(float a, float b) {
    return a - b < 0.001f && b - a < 0.001f;
}

/* Two sections: the first one triangle at x 0..2, the second two triangles, at x 10..12 and 20..22; all in the
   plane y = 0, facing up. The entity is then moved up 2. */
static void Raycast(const HPScriptHostAPI* host) {
    static const HPMeshVertex first[3] = {
        {{0, 0, 0}, {0, 1, 0}, {1, 1, 1}, {0, 0}}, {{2, 0, 0}, {0, 1, 0}, {1, 1, 1}, {1, 0}}, {{0, 0, -1}, {0, 1, 0}, {1, 1, 1}, {0, 1}}};
    static const HPMeshVertex second[6] = {
        {{10, 0, 0}, {0, 1, 0}, {1, 1, 1}, {0, 0}}, {{12, 0, 0}, {0, 1, 0}, {1, 1, 1}, {1, 0}}, {{10, 0, -1}, {0, 1, 0}, {1, 1, 1}, {0, 1}},
        {{20, 0, 0}, {0, 1, 0}, {1, 1, 1}, {0, 0}}, {{22, 0, 0}, {0, 1, 0}, {1, 1, 1}, {1, 0}}, {{20, 0, -1}, {0, 1, 0}, {1, 1, 1}, {0, 1}}};
    static const uint32_t one[3] = {0, 1, 2};
    static const uint32_t two[6] = {0, 1, 2, 3, 4, 5};
    HPMeshSection sections[2] = {{sizeof(HPMeshSection), first, 3, one, 3, NULL}, {sizeof(HPMeshSection), second, 6, two, 6, NULL}};
    char error[256] = "";
    const HPEntityId panels = host->meshCreate(host->host, "Panels", sections, 2, error, sizeof error);
    const HPVec3 up = {0, 2, 0};
    const HPVec3 above = {0.5f, 5, -0.25f}, down = {0, -2, 0}; /* not unit length: meshRaycast normalises it */
    const HPVec3 aboveSecond = {20.5f, 5, -0.25f}, beside = {5, 5, -0.25f};
    HPVec3 origin, direction;
    HPMeshHit hit;
    memset(&hit, 0, sizeof hit);
    host->setPosition(host->host, panels, up);
    g_Stats.rayHit = host->meshRaycast(host->host, panels, above, down, 100, &hit) && Near(hit.point.x, 0.5f) &&
                     Near(hit.point.y, 2) && Near(hit.point.z, -0.25f) && Near(hit.normal.y, 1) && Near(hit.distance, 3) &&
                     hit.section == 0 && hit.triangle == 0 && Near(hit.uv[0], 0.25f) && Near(hit.uv[1], 0.25f) &&
                     Near(hit.barycentric[0], 0.25f) && Near(hit.barycentric[1], 0.25f);
    g_Stats.rayHitSection = host->meshRaycast(host->host, panels, aboveSecond, down, 100, &hit) && hit.section == 1 &&
                            hit.triangle == 1 && Near(hit.point.x, 20.5f);
    g_Stats.rayMissed = !host->meshRaycast(host->host, panels, above, down, 2.5f, &hit) &&
                        !host->meshRaycast(host->host, panels, beside, down, 100, &hit) &&
                        !host->meshRaycast(host->host, 12345, above, down, 100, &hit);
    {
        static const HPMeshVertex lowered[3] = { /* the first section moved down 1 in its own space */
            {{0, -1, 0}, {0, 1, 0}, {1, 1, 1}, {0, 0}}, {{2, -1, 0}, {0, 1, 0}, {1, 1, 1}, {1, 0}}, {{0, -1, -1}, {0, 1, 0}, {1, 1, 1}, {0, 1}}};
        sections[0].vertices = lowered;
        g_Stats.rayUpdated = host->meshUpdate(host->host, panels, sections, 2, error, sizeof error) &&
                             host->meshRaycast(host->host, panels, above, down, 100, &hit) && Near(hit.point.y, 1);
    }
    g_Stats.viewRayWithoutView = host->viewRay(host->host, 10, 10, &origin, &direction) == 0;
    host->destroyEntity(host->host, panels);
}

static void* BeginPlay(const HPScriptHostAPI* host) {
    char root[1024];
    char path[1200];
    char error[256] = "";
    size_t size = 0;
    g_Stats.begins++;
    g_Session.host = host;
    if (host->structSize < sizeof(HPScriptHostAPI) || !host->getProjectRoot ||
        host->getProjectRoot(host->host, root, sizeof root) > sizeof root) {
        return &g_Session;
    }
    {
        HPAnimatableProperty warp = {sizeof(HPAnimatableProperty), "Warp", "factor", "Warp Factor", HP_ANIM_FLOAT, NULL,
                                     1, 0.0f, 9.975f, GetWarp, SetWarp, NULL};
        HPAnimatableProperty position = warp;
        g_Stats.animPropertyRegistered = host->animationRegisterProperty(host->host, &warp);
        position.component = "Transform";
        position.path = "position";
        g_Stats.animBuiltInRejected = host->animationRegisterProperty(host->host, &position) == 0;
    }
    DecodeImages(host);
    snprintf(path, sizeof path, "%s/base.pk3", root);
    g_Stats.mounted = host->archiveMount(host->host, path, error, sizeof error);
    g_Stats.files = (int)host->archiveFileCount(host->host);
    if (host->archiveReadFile(host->host, "SCRIPTS/test.txt", CountBytes, &size, error, sizeof error)) {
        g_Stats.scriptBytes = (int)size;
    }
    {
        static const HPMeshVertex vertices[3] = {
            {{0, 0, 0}, {0, 1, 0}, {1, 1, 1}, {0, 0}},
            {{1, 0, 0}, {0, 1, 0}, {1, 1, 1}, {1, 0}},
            {{0, 0, -1}, {0, 1, 0}, {1, 1, 1}, {0, 1}}};
        static const uint32_t indices[3] = {0, 1, 2};
        static const uint32_t badIndices[3] = {0, 1, 3};
        HPMeshSection section = {sizeof(HPMeshSection), vertices, 3, indices, 3, "materials/floor.hematerial"};
        g_Stats.meshEntity = host->meshCreate(host->host, "Floor", &section, 1, error, sizeof error);
        section.indices = badIndices;
        g_Stats.badMeshRejected = host->meshCreate(host->host, "Bad", &section, 1, error, sizeof error) == 0 &&
                                  strstr(error, "index") != NULL;
        {
            HPMeshSection gun = {sizeof(HPMeshSection), vertices, 3, indices, 3, NULL};
            const HPEntityId cleared = host->meshCreate(host->host, "Holstered", &gun, 1, error, sizeof error);
            g_Stats.gunEntity = host->meshCreate(host->host, "Gun", &gun, 1, error, sizeof error);
            g_Stats.viewModelOfNonMeshRejected = host->meshSetViewModel(host->host, 12345, 1, error, sizeof error) == 0;
            g_Stats.viewModelCleared = host->meshSetViewModel(host->host, cleared, 1, error, sizeof error) &&
                                       host->meshSetViewModel(host->host, cleared, 0, error, sizeof error);
            g_Stats.clearedEntity = cleared;
            g_Stats.viewModelSet = host->meshSetViewModel(host->host, g_Stats.gunEntity, 1, error, sizeof error);
        }
        {
            static const HPMeshVertex moved[3] = {
                {{0, 0, 0}, {0, 1, 0}, {1, 1, 1}, {0, 0}},
                {{2, 0, 0}, {0, 1, 0}, {1, 1, 1}, {1, 0}},
                {{0, 0, -1}, {0, 1, 0}, {1, 1, 1}, {0, 1}}};
            HPMeshSection frame = {sizeof(HPMeshSection), moved, 3, indices, 3, NULL};
            HPMeshSection two[2] = {frame, frame};
            HPMeshSection walled = frame;
            walled.material = "materials/wall.hematerial";
            g_Stats.meshRematerialed = host->meshUpdate(host->host, g_Stats.meshEntity, &walled, 1, error, sizeof error);
            g_Stats.meshUpdated = host->meshUpdate(host->host, g_Stats.meshEntity, &frame, 1, error, sizeof error);
            g_Stats.meshUpdateCountRejected = host->meshUpdate(host->host, g_Stats.meshEntity, two, 2, error, sizeof error) == 0 &&
                                              strstr(error, "sections") != NULL;
        }
    }
    {
        static const float cube[] = {0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0, 0, 0, 1, 1, 0, 1, 0, 1, 1, 1, 1, 1,
                                     0, 0, 0, 1, 0, 0, 0, 1, 0};
        const uint32_t good[] = {8};
        const uint32_t bad[] = {8, 3};
        g_Stats.hullsAdded = host->colliderAddConvexHulls(host->host, g_Stats.meshEntity, cube, good, 1, error, sizeof error);
        g_Stats.badHullRejected = host->colliderAddConvexHulls(host->host, g_Stats.meshEntity, cube, bad, 2, error,
                                                               sizeof error) == 0 && strstr(error, "fewer than 4") != NULL;
        const uint32_t triangles[] = {0, 1, 2, 1, 3, 2};
        const uint32_t past[] = {0, 1, 9};
        g_Stats.meshColliderAdded = host->colliderAddMesh(host->host, g_Stats.meshEntity, cube, 4, triangles, 6, error, sizeof error);
        g_Stats.badMeshColliderRejected = host->colliderAddMesh(host->host, g_Stats.meshEntity, cube, 4, past, 3, error,
                                                                sizeof error) == 0 && strstr(error, "past the last") != NULL;
        {
            const HPVec3 at = {0, 5, 0}, moving = {2, 0, 0};
            g_Stats.sphereBody = host->bodyCreateSphere(host->host, "Grenade", at, moving, 0.1f, 0.5f, 0.6f, 0.4f, error, sizeof error);
            g_Stats.badSphereRejected = host->bodyCreateSphere(host->host, "Bad", at, moving, 0.0f, 1.0f, 0.5f, 0.5f, error,
                                                               sizeof error) == 0 && strstr(error, "radius") != NULL;
        }
    }
    Raycast(host);
    return &g_Session;
}

static void Update(void* session, float deltaTime) {
    (void)session;
    g_Stats.updates++;
    g_Stats.lastDelta = deltaTime;
    if (g_Session.host && (g_Stats.updates == 1 || g_Stats.updates == 2)) { /* hidden after the first update, back after the second */
        g_Session.host->setMeshVisible(g_Session.host->host, g_Stats.meshEntity, g_Stats.updates == 2);
    }
    if (g_Stats.updates == 3 && g_Session.host) {
        g_Stats.meshDestroyed = g_Session.host->destroyEntity(g_Session.host->host, g_Stats.meshEntity);
    }
}

static void EndPlay(void* session) {
    (void)session;
    g_Stats.ends++;
}

static void* RefuseToStart(const HPScriptHostAPI* host) {
    (void)host;
    g_Stats.refusals++;
    return NULL;
}

static void RefusedUpdate(void* session, float deltaTime) {
    (void)session;
    (void)deltaTime;
    g_Stats.refusedCalls++;
}

static void RefusedEnd(void* session) {
    (void)session;
    g_Stats.refusedCalls++;
}

static const HPGameModule g_Module = {
    sizeof(HPGameModule), HP_GAME_MODULE_API_VERSION, "com.test.gamemodule", "Test Game Module",
    BeginPlay, Update, EndPlay};

static const HPGameModule g_Refuser = {
    sizeof(HPGameModule), HP_GAME_MODULE_API_VERSION, "com.test.refuser", "Refusing Game Module",
    RefuseToStart, RefusedUpdate, RefusedEnd};

static const HPGameModule* const g_Modules[] = {&g_Module, &g_Refuser};

#if defined(_WIN32)
__declspec(dllexport)
#else
__attribute__((visibility("default")))
#endif
const HPGameModule* const* HP_GetGameModules(uint32_t hostApiVersion, uint32_t* count) {
    if (hostApiVersion != HP_GAME_MODULE_API_VERSION) {
        *count = 0;
        return NULL;
    }
    *count = 2;
    return g_Modules;
}
